// The shell lexer behind `rtk rewrite`: turns a command string into tokens with
// byte offsets, splits compound commands into segments, and refuses the
// constructs the permission gate cannot attest.
//
// Translated from src/discover/lexer.rs.
#include "discover/lexer.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "compat/str.hpp"

namespace rtk::discover::lexer {

namespace {

using rtk::str::sv;

// Private items the Rust file defines further down but uses above their
// definition; C++ needs them declared first. They keep their definition
// position below, in the Rust order.
void flush_arg(std::vector<ParsedToken>& tokens, std::string& current, size_t offset);
bool contains_substitution(std::string_view cmd);
bool contains_fish_only_construct(const std::vector<ParsedToken>& tokens);
bool disown_pair(const std::vector<ParsedToken>& tokens);

/// `current.chars().all(|ch| ch.is_ascii_digit())` for a non-empty word.
bool all_ascii_digits(std::string_view s) {
  for (char32_t c : rtk::str::chars(s)) {
    if (!rtk::str::is_ascii_digit(c)) return false;
  }
  return true;
}

}  // namespace

std::vector<ParsedToken> tokenize(std::string_view input) {
  return detail::tokenize_inner(input, NewlineMode::None);
}

/// Like [`tokenize`] but emits a `\n` operator token for each newline that
/// sits outside quotes. Newlines inside quoted strings stay part of their
/// argument, so callers can use the emitted offsets as safe line-split points.
std::vector<ParsedToken> tokenize_with_newlines(std::string_view input) {
  return detail::tokenize_inner(input, NewlineMode::Bash);
}

/// Applies one character's effect on quote state, mirroring bash: only the
/// quote char that opened a span closes it. Shared by `tokenize_inner`,
/// `shell_split`, and [`QuoteScan`] so they can't drift.
std::optional<char32_t> advance_quote_state(std::optional<char32_t> quote, char32_t c) {
  if (!quote.has_value()) {
    if (c == U'\'' || c == U'"') return std::optional<char32_t>(c);
    return quote;
  }
  if (c == *quote) return std::nullopt;
  return quote;
}

std::optional<std::tuple<size_t, uint8_t, bool, bool>> QuoteScan::next() {
  while (i_ < bytes_.size()) {
    size_t i = i_;
    uint8_t b = static_cast<uint8_t>(bytes_[i]);
    if (b == '\\' && quote_ != U'\'') {
      i_ += 2;
      continue;
    }
    auto item = std::tuple<size_t, uint8_t, bool, bool>(i, b, quote_ == U'\'', quote_ == U'"');
    if (b == '\'' || b == '"') {
      quote_ = advance_quote_state(quote_, static_cast<char32_t>(b));
    }
    i_ += 1;
    return item;
  }
  return std::nullopt;
}

bool ansi_c_quote_defeats_lexer(std::string_view cmd) {
  bool ansi_span = false;
  uint32_t backslash_run = 0;
  // The `$` must be one QuoteScan yielded: in `\$'...'` it was consumed as an
  // escape, so indexing the raw bytes would read a `$` that never opened a span.
  std::optional<uint8_t> prev_yielded;
  QuoteScan scan(cmd);
  while (auto item = scan.next()) {
    auto [offset, b, in_single, in_double] = *item;
    (void)offset;
    if (b == '\'' && !in_double) {
      if (!in_single) {
        ansi_span = prev_yielded == static_cast<uint8_t>('$');
        backslash_run = 0;
      } else if (ansi_span && backslash_run % 2 == 1) {
        return true;
      }
    } else if (in_single) {
      if (b == '\\') {
        backslash_run += 1;
      } else {
        backslash_run = 0;
      }
    }
    prev_yielded = b;
  }
  return false;
}

/// Bash's default `$IFS` is exactly space/tab/newline — not Rust's
/// `char::is_whitespace()`, which wrongly includes non-IFS Unicode
/// whitespace like NBSP. Shared with `permissions.rs::command_matches_pattern`.
bool is_word_boundary_whitespace(char32_t c) { return c == U' ' || c == U'\t' || c == U'\n'; }

/// True if `bytes[i..]` starts a CRLF pair. Shared by `tokenize_inner` and
/// `registry.rs::rewrite_multiline_block`'s raw-newline parity check.
bool is_crlf_at(std::string_view bytes, size_t i) {
  return i < bytes.size() && static_cast<uint8_t>(bytes[i]) == '\r' && i + 1 < bytes.size() &&
         static_cast<uint8_t>(bytes[i + 1]) == '\n';
}

namespace detail {

/// Merges `tokenize()` tokens that are directly adjacent in `cmd` (no gap)
/// into single words — e.g. `*.yml` tokenizes as `Shellism("*")` +
/// `Arg(".yml")` but is one bash word. For callers that only need "was there
/// a space here", not full shell-operator awareness.
std::vector<std::pair<std::string_view, size_t>> coalesce_words(
    std::string_view cmd, const std::vector<ParsedToken>& tokens) {
  std::vector<std::pair<std::string_view, size_t>> words;
  std::optional<size_t> run_start;
  size_t run_end = 0;

  for (const ParsedToken& tok : tokens) {
    if (run_start.has_value() && tok.offset != run_end) {
      words.emplace_back(rtk::str::slice(cmd, *run_start, run_end), *run_start);
      run_start.reset();
    }
    if (!run_start.has_value()) {
      run_start = tok.offset;
    }
    run_end = tok.offset + tok.value.size();
  }
  if (run_start.has_value()) {
    words.emplace_back(rtk::str::slice(cmd, *run_start, run_end), *run_start);
  }
  return words;
}

}  // namespace detail

/// A command's words (quote-aware, see [`coalesce_words`]) split from their byte offsets in
/// `cmd`. The words are *unresolved*: they are slices of `cmd` with quote characters and
/// backslash escapes still literal, so `--config "a path/x.yml"` yields the word
/// `"a path/x.yml"` with its quotes. A caller that reads a word as a value must put it through
/// [`resolve_word_text`] first; [`shell_split`] resolves but drops the offsets. Comparing an
/// unresolved word to a keyword matches only the unquoted spelling -- fine when the miss means
/// passthrough, not when it means a wrong rewrite.
///
/// Callers that hand the words to `core::arg_tokenizer` keep the offsets alongside:
/// `Token::source_index` indexes the slice that was tokenized, so add that slice's own start
/// offset before indexing `spans` -- tokenizing `&words[1..]` means `spans[source_index + 1]`.
std::pair<std::vector<std::string_view>, std::vector<size_t>> words_and_spans(std::string_view cmd) {
  std::vector<std::string_view> words;
  std::vector<size_t> spans;
  for (auto& [word, offset] : detail::coalesce_words(cmd, tokenize(cmd))) {
    words.push_back(word);
    spans.push_back(offset);
  }
  return {std::move(words), std::move(spans)};
}

namespace detail {

std::vector<ParsedToken> tokenize_inner(std::string_view input, NewlineMode newline_mode) {
  std::vector<ParsedToken> tokens;
  std::string current;
  size_t current_start = 0;
  size_t byte_pos = 0;
  // `input.chars().peekable()`: the chars with their byte offsets, walked by index.
  std::vector<std::pair<size_t, char32_t>> chars = rtk::str::char_indices(input);
  size_t char_pos = 0;
  auto peek = [&chars, &char_pos]() -> std::optional<char32_t> {
    if (char_pos >= chars.size()) return std::nullopt;
    return chars[char_pos].second;
  };
  auto next_char = [&chars, &char_pos]() -> std::optional<char32_t> {
    if (char_pos >= chars.size()) return std::nullopt;
    char32_t c = chars[char_pos].second;
    char_pos += 1;
    return c;
  };
  std::optional<char32_t> quote;
  bool escaped = false;

  while (auto c_opt = next_char()) {
    char32_t c = *c_opt;
    size_t char_len = rtk::str::len_utf8(c);

    if (escaped) {
      current.push_back('\\');
      current += rtk::str::from_char(c);
      byte_pos += char_len;
      escaped = false;
      continue;
    }
    if (c == U'\\' && quote != U'\'') {
      escaped = true;
      if (current.empty()) {
        current_start = byte_pos;
      }
      byte_pos += char_len;
      continue;
    }

    if (quote.has_value() || c == U'\'' || c == U'"') {
      if (!quote.has_value() && current.empty()) {
        current_start = byte_pos;
      }
      quote = advance_quote_state(quote, c);
      current += rtk::str::from_char(c);
      byte_pos += char_len;
      continue;
    }

    if (c == U'$') {
      flush_arg(tokens, current, current_start);
      size_t start = byte_pos;
      byte_pos += char_len;
      auto nc = peek();
      if (nc.has_value() && (rtk::str::is_ascii_alphabetic(*nc) || *nc == U'_')) {
        std::string name = "$";
        while (auto peeked = peek()) {
          char32_t nc2 = *peeked;
          if (!rtk::str::is_ascii_alphanumeric(nc2) && nc2 != U'_') {
            break;
          }
          next_char();
          byte_pos += rtk::str::len_utf8(nc2);
          name += rtk::str::from_char(nc2);
        }
        tokens.push_back(ParsedToken{TokenKind::Arg, name, start});
      } else {
        tokens.push_back(ParsedToken{TokenKind::Shellism, "$", start});
      }
      current_start = byte_pos;
    } else if (c == U'*' || c == U'?' || c == U'`' || c == U'(' || c == U')' || c == U'{' ||
               c == U'}' || c == U'!') {
      flush_arg(tokens, current, current_start);
      tokens.push_back(ParsedToken{TokenKind::Shellism, rtk::str::from_char(c), byte_pos});
      byte_pos += char_len;
      current_start = byte_pos;
    } else if (c == U'|') {
      flush_arg(tokens, current, current_start);
      size_t start = byte_pos;
      byte_pos += char_len;
      if (peek() == U'|') {
        next_char();
        byte_pos += 1;
        tokens.push_back(ParsedToken{TokenKind::Operator, "||", start});
      } else if (peek() == U'&') {
        next_char();
        byte_pos += 1;
        tokens.push_back(ParsedToken{TokenKind::Pipe(PipeKind::StdoutAndStderr), "|&", start});
      } else {
        tokens.push_back(ParsedToken{TokenKind::Pipe(PipeKind::Stdout), "|", start});
      }
      current_start = byte_pos;
    } else if (c == U';') {
      flush_arg(tokens, current, current_start);
      size_t start = byte_pos;
      std::string val = ";";
      byte_pos += char_len;
      // `;;`, `;&` and `;;&` are single `case` terminators. Split
      // apart, the second half reads as an empty command, and the
      // rewrite emits `; ;` or `; &` in its place — a syntax error,
      // or a background job where a fall-through was written.
      if (peek() == U';') {
        next_char();
        byte_pos += 1;
        val.push_back(';');
      }
      if (peek() == U'&') {
        next_char();
        byte_pos += 1;
        val.push_back('&');
      }
      tokens.push_back(ParsedToken{TokenKind::Operator, val, start});
      current_start = byte_pos;
    } else if (c == U'&') {
      flush_arg(tokens, current, current_start);
      size_t start = byte_pos;
      byte_pos += char_len;
      if (peek() == U'&') {
        next_char();
        byte_pos += 1;
        tokens.push_back(ParsedToken{TokenKind::Operator, "&&", start});
      } else if (peek() == U'>') {
        next_char();
        byte_pos += 1;
        std::string val = "&>";
        if (peek() == U'>') {
          next_char();
          byte_pos += 1;
          val.push_back('>');
        }
        tokens.push_back(ParsedToken{TokenKind::Redirect, val, start});
      } else {
        tokens.push_back(ParsedToken{TokenKind::Shellism, "&", start});
      }
      current_start = byte_pos;
    } else if (c == U'>') {
      std::optional<std::string> fd_prefix;
      if (!current.empty() && all_ascii_digits(current)) {
        fd_prefix = std::move(current);
        current.clear();
      } else {
        flush_arg(tokens, current, current_start);
      }
      size_t redir_start = fd_prefix.has_value() ? current_start : byte_pos;
      std::string val = fd_prefix.has_value() ? *fd_prefix : std::string();
      val.push_back('>');
      byte_pos += char_len;
      if (peek() == U'>') {
        next_char();
        byte_pos += 1;
        val.push_back('>');
      }
      if (peek() == U'&') {
        next_char();
        byte_pos += 1;
        val.push_back('&');
        while (auto peeked = peek()) {
          char32_t nc = *peeked;
          if (!rtk::str::is_ascii_digit(nc) && nc != U'-') {
            break;
          }
          next_char();
          val += rtk::str::from_char(nc);
          byte_pos += rtk::str::len_utf8(nc);
        }
      }
      tokens.push_back(ParsedToken{TokenKind::Redirect, val, redir_start});
      current_start = byte_pos;
    } else if (c == U'<') {
      // A leading fd number belongs to the redirect, as in the `>`
      // arm: left as its own word it reads as command text, and the
      // redirect behind it then looks like a trailing one.
      std::optional<std::string> fd_prefix;
      if (!current.empty() && all_ascii_digits(current)) {
        fd_prefix = std::move(current);
        current.clear();
      } else {
        flush_arg(tokens, current, current_start);
      }
      size_t start = fd_prefix.has_value() ? current_start : byte_pos;
      std::string val = fd_prefix.has_value() ? *fd_prefix : std::string();
      val.push_back('<');
      byte_pos += char_len;
      if (peek() == U'<') {
        next_char();
        byte_pos += 1;
        val.push_back('<');
      } else if (peek() == U'&') {
        // `<&N` is one redirection operator, as `>&N` is in the
        // `>` arm: split apart, its `&` reads as a background
        // operator and its `N` as a command.
        next_char();
        byte_pos += 1;
        val.push_back('&');
        while (auto peeked = peek()) {
          char32_t nc = *peeked;
          if (!rtk::str::is_ascii_digit(nc) && nc != U'-') {
            break;
          }
          next_char();
          byte_pos += 1;
          val += rtk::str::from_char(nc);
        }
      }
      tokens.push_back(ParsedToken{TokenKind::Redirect, val, start});
      current_start = byte_pos;
    } else if ((c == U'\n' || c == U'\r') && newline_mode != NewlineMode::None &&
               (c == U'\n' || newline_mode == NewlineMode::Conservative ||
                is_crlf_at(input, byte_pos))) {
      flush_arg(tokens, current, current_start);
      tokens.push_back(ParsedToken{TokenKind::Operator, "\n", byte_pos});
      byte_pos += char_len;
      current_start = byte_pos;
    } else if (is_word_boundary_whitespace(c)) {
      flush_arg(tokens, current, current_start);
      byte_pos += rtk::str::len_utf8(c);
      current_start = byte_pos;
    } else {
      if (current.empty()) {
        current_start = byte_pos;
      }
      current += rtk::str::from_char(c);
      byte_pos += char_len;
    }
  }

  if (escaped) {
    current.push_back('\\');
  }
  flush_arg(tokens, current, current_start);
  return tokens;
}

}  // namespace detail

namespace {

void flush_arg(std::vector<ParsedToken>& tokens, std::string& current, size_t offset) {
  if (!current.empty()) {
    tokens.push_back(ParsedToken{TokenKind::Arg, std::move(current), offset});
    current.clear();
  }
}

}  // namespace

/// True for constructs the permission gate can't decompose, so they must never
/// be auto-allowed: command/process substitution, quoting the lexer reads
/// differently from bash, a heredoc or herestring whatever its delimiter, or a
/// real file-target redirect (fd-dup like `2>&1` and `/dev/null` are exempt).
/// Separators and subshells are not flagged here.
bool contains_unattestable_construct(std::string_view cmd) {
  return contains_unattestable_construct_in(cmd, ShellDialect::Posix);
}

/// [`contains_unattestable_construct`] for a string whose dialect is known.
///
/// In fish, two more shapes carry meaning this lexer does not model: `(cmd)` is
/// command substitution rather than a subshell, and `and`, `or`, `end` and
/// friends are control flow rather than command names. Both are refused — but
/// only where the wrapper says the script is fish. Refusing them in bash would
/// drop the rewrite for every ordinary `(cd dir && cmd)` and every line that
/// merely contains an `if … fi` block.
bool contains_unattestable_construct_in(std::string_view cmd, ShellDialect dialect) {
  if (contains_substitution(cmd)) {
    return true;
  }
  // Segments are not evidence about what will run once quoting diverges.
  if (ansi_c_quote_defeats_lexer(cmd)) {
    return true;
  }
  // `&|` and `&!` are one operator to the shell that names itself. This
  // lexer reads them as a background `&` plus a pipe or a negation, and the
  // rewrite re-emits the two spaced — `cmd & | …`, `cmd & ! …` — which zsh
  // refuses to parse or silently turns into a different command. Bash has
  // neither operator (`a &| b` is a syntax error spaced or not), so the
  // Posix dialect keeps the rewrite it has always had.
  if (dialect != ShellDialect::Posix && opens_disown_pair(cmd)) {
    return true;
  }
  // The fish check needs newlines as boundaries, so a keyword opening a line
  // is at command position; the redirect scan below keeps the bash-shaped
  // tokens it has always used, where a newline is part of the word.
  if (dialect == ShellDialect::Fish &&
      contains_fish_only_construct(detail::tokenize_inner(cmd, NewlineMode::Conservative))) {
    return true;
  }
  std::vector<ParsedToken> tokens = tokenize(cmd);
  for (size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i].kind == TokenKind::Redirect && redirect_has_file_target(tokens, i)) {
      return true;
    }
  }
  return false;
}

namespace {

/// Fish's own syntax: bare `(…)` substitution anywhere, a control keyword at a
/// command boundary, or the `&|` pipe. Newlines are boundaries here, so a
/// keyword opening a line of a multi-line script is seen.
bool contains_fish_only_construct(const std::vector<ParsedToken>& tokens) {
  static const std::string_view FISH_CONTROL_KEYWORDS[] = {
      "and", "or",   "not",   "begin", "end",     "if",
      "else", "switch", "case", "for",  "while",  "function",
  };

  // `&|` pipes stdout and stderr in fish, and the rewrite would re-emit the
  // two spaced, which fish rejects outright — so leave the script alone.
  if (disown_pair(tokens)) {
    return true;
  }

  bool command_position = true;
  for (const ParsedToken& token : tokens) {
    if (token.kind == TokenKind::Shellism && (token.value == "(" || token.value == ")")) {
      return true;
    } else if (token.kind == TokenKind::Operator || token.kind.is_pipe()) {
      command_position = true;
    } else if (token.kind == TokenKind::Shellism && token.value == "&") {
      command_position = true;
    } else if (token.kind == TokenKind::Arg && command_position) {
      if (std::find(std::begin(FISH_CONTROL_KEYWORDS), std::end(FISH_CONTROL_KEYWORDS),
                    token.value) != std::end(FISH_CONTROL_KEYWORDS)) {
        return true;
      }
      command_position = false;
    }
  }

  return false;
}

}  // namespace

/// True for the pair `&` opens when the next token is glued to it: `&|` in
/// fish and zsh, `&!` in zsh. Each is one operator to the shell that named
/// itself and two tokens to this lexer, so a rewrite that re-emits them
/// spaced hands that shell something it reads differently.
///
/// Every path that hands a rewritten script back to such a shell has to refuse
/// it: `shell_wrapper`'s `zsh -c`/`fish -c` cases.
bool opens_disown_pair(std::string_view cmd) {
  return disown_pair(detail::tokenize_inner(cmd, NewlineMode::Conservative));
}

namespace {

bool disown_pair(const std::vector<ParsedToken>& tokens) {
  // Byte just past a `&` token, so the pair is spotted by adjacency.
  std::optional<size_t> ampersand_end;
  for (const ParsedToken& token : tokens) {
    bool glued = ampersand_end == token.offset;
    bool pairs = false;
    if (token.kind.is_pipe()) {
      pairs = true;
    } else if (token.kind == TokenKind::Shellism) {
      pairs = token.value == "!";
    } else if (token.kind == TokenKind::Arg) {
      pairs = rtk::str::starts_with(token.value, U'!');
    }
    if (glued && pairs) {
      return true;
    }
    ampersand_end = (token.kind == TokenKind::Shellism && token.value == "&")
                        ? std::optional<size_t>(token.offset + token.value.size())
                        : std::nullopt;
  }
  return false;
}

/// Quote-aware: bash runs backtick/`$(...)` unquoted and inside double quotes,
/// but treats single-quoted text literally; `<(`/`>(` is unquoted-only.
bool contains_substitution(std::string_view cmd) {
  std::string_view bytes = cmd;
  bool in_single = false;
  bool in_double = false;
  size_t i = 0;
  while (i < bytes.size()) {
    uint8_t b = static_cast<uint8_t>(bytes[i]);
    if (b == '\\' && !in_single) {
      i += 2;
      continue;
    } else if (b == '\'' && !in_double) {
      in_single = !in_single;
    } else if (b == '"' && !in_single) {
      in_double = !in_double;
    } else if (b == '`' && !in_single) {
      return true;
    } else if (b == '$' && !in_single && i + 1 < bytes.size() &&
               static_cast<uint8_t>(bytes[i + 1]) == '(') {
      return true;
    } else if ((b == '<' || b == '>') && !in_single && !in_double && i + 1 < bytes.size() &&
               static_cast<uint8_t>(bytes[i + 1]) == '(') {
      return true;
    }
    i += 1;
  }
  return false;
}

}  // namespace

namespace detail {

/// Grammar that can open a command without being part of it, so it does not
/// count as command text: a redirect behind one is still a leading redirect.
bool is_grammar_word(std::string_view value) {
  return value == "{" || value == "}" || value == "!";
}

}  // namespace detail

/// True when a redirect names its target in the *next* word rather than inside
/// the operator.
///
/// `>&N`/`>&-` (and `N>&M`) duplicates or closes a descriptor, so the word
/// after it is an argument of the command. `<&` duplicates exactly as `>&`
/// does, and the tokenizer only folds digits or `-` after either, so neither
/// can name a file.
bool redirect_takes_operand(std::string_view value) {
  std::optional<size_t> pos = rtk::str::find(value, ">&");
  if (!pos.has_value()) pos = rtk::str::find(value, "<&");
  if (!pos.has_value()) {
    return true;
  }
  std::string_view tail = rtk::str::slice(value, *pos + 2);
  bool all_fd = !tail.empty();
  for (char32_t c : rtk::str::chars(tail)) {
    if (!rtk::str::is_ascii_digit(c) && c != U'-') {
      all_fd = false;
      break;
    }
  }
  return tail.empty() || !all_fd;
}

// A redirect that takes an operand names a file unless that operand is
// `/dev/null`; a bare `>&` before a word is `>word 2>&1` — a file target too.
// A heredoc or herestring also returns true, whatever its delimiter: its body
// is inline data that no caller can attest.
bool redirect_has_file_target(const std::vector<ParsedToken>& tokens, size_t i) {
  const std::string& value = tokens.at(i).value;
  // A heredoc operator arrives as `<<` with any fd digits folded in front
  // (`3<<`); the `-` of `<<-` stays in the next word, and a herestring `<<<`
  // arrives as `<<` then `<`. Its operand is a delimiter, so a delimiter
  // spelled `/dev/null` must not reach the exemption below.
  if (rtk::str::starts_with(
          rtk::str::trim_start_matches_if(
              value, [](char32_t ch) { return rtk::str::is_ascii_digit(ch); }),
          "<<")) {
    return true;
  }
  if (!redirect_takes_operand(value)) {
    return false;
  }
  if (i + 1 < tokens.size()) {
    const ParsedToken& next = tokens[i + 1];
    if (next.kind == TokenKind::Arg) {
      return next.value != "/dev/null";
    }
  }
  return true;
}

namespace {

void push_segment(std::vector<Segment>& out, std::string_view input, size_t start, size_t end) {
  std::string_view raw = rtk::str::slice(input, start, end);
  std::string_view text = rtk::str::trim(raw);
  if (text.empty()) {
    return;
  }
  size_t lead = raw.size() - rtk::str::trim_start(raw).size();
  out.push_back(Segment{text, start + lead, start + lead + text.size()});
}

}  // namespace

/// Split a compound command into the commands it runs, under `policy`.
///
/// Offsets are relative to `cmd.trim()`, which is what every caller matches
/// against.
std::vector<Segment> segment(std::string_view cmd, Policy policy) {
  std::string_view trimmed = rtk::str::trim(cmd);
  if (trimmed.empty()) {
    return {};
  }

  std::vector<ParsedToken> tokens = detail::tokenize_inner(trimmed, policy.newline);
  std::vector<Segment> out;
  size_t seg_start = 0;
  std::optional<size_t> seg_end;
  bool seg_has_text = false;

  size_t i = 0;
  while (i < tokens.size()) {
    const ParsedToken& tok = tokens[i];
    bool is_boundary =
        (tok.kind == TokenKind::Operator || tok.kind.is_pipe()) ||
        (tok.kind == TokenKind::Shellism && policy.group_boundaries &&
         (tok.value == "&" || tok.value == "(" || tok.value == ")"));

    if (is_boundary) {
      size_t end = seg_end.has_value() ? *seg_end : tok.offset;
      seg_end.reset();
      push_segment(out, trimmed, seg_start, end);
      if (policy.stop_at_pipe && tok.kind.is_pipe()) {
        return out;
      }
      seg_start = tok.offset + tok.value.size();
      seg_has_text = false;
    } else if (tok.kind == TokenKind::Redirect && policy.redirects != RedirectPolicy::Keep) {
      if (!seg_has_text) {
        // A redirect before the command word is stepped over instead of
        // truncating the segment at it, together with the operand
        // attached to the operator: the tokens that follow it with no
        // gap, up to a boundary. `>$HOME/x` is several tokens but one
        // word, and in `>a|rm -rf /` the `|` starts the next command
        // rather than continuing the filename. A token after a gap
        // belongs to the segment.
        size_t end = tok.offset + tok.value.size();
        size_t next = i + 1;
        while (next < tokens.size()) {
          const ParsedToken& part = tokens[next];
          bool ends_operand = part.kind == TokenKind::Operator || part.kind.is_pipe() ||
                              part.kind == TokenKind::Shellism;
          if (part.offset != end || ends_operand) {
            break;
          }
          end = part.offset + part.value.size();
          next += 1;
        }
        seg_start = end;
        i = next;
        continue;
      } else if (policy.redirects == RedirectPolicy::Excise && !seg_end.has_value()) {
        seg_end = tok.offset;
      }
    } else if (tok.kind == TokenKind::Arg ||
               (tok.kind == TokenKind::Shellism && !detail::is_grammar_word(tok.value))) {
      seg_has_text = true;
    }

    i += 1;
  }

  size_t end = seg_end.has_value() ? *seg_end : trimmed.size();
  push_segment(out, trimmed, seg_start, end);
  return out;
}

/// Split a shell command on operators (`&&`, `||`, `;`, and the `case`
/// terminators `;;`, `;&`, `;;&`) and optionally pipes
/// (`|`), quote-aware. `stop_at_pipe: true` returns only segments before the
/// first `|` (rewrite's left-side-only case); `false` splits through pipes
/// too (permission checking, every segment validated).
///
/// For classification only — this never splits on background `&`/`( ... )`
/// or truncates at a redirect, so it must not be repurposed for
/// permission/security decisions.
std::vector<std::string_view> split_on_operators(std::string_view cmd, bool stop_at_pipe) {
  std::vector<std::string_view> out;
  for (const Segment& s : segment(cmd, Policy::CLASSIFY.stopping_at_pipe(stop_at_pipe))) {
    out.push_back(s.text);
  }
  return out;
}

#ifdef RTK_TEST
std::string strip_quotes(std::string_view s) {
  std::vector<char32_t> chars = rtk::str::chars(s);
  if (chars.size() >= 2 &&
      ((chars[0] == U'"' && chars[chars.size() - 1] == U'"') ||
       (chars[0] == U'\'' && chars[chars.size() - 1] == U'\''))) {
    std::string out;
    for (size_t i = 1; i + 1 < chars.size(); ++i) {
      out += rtk::str::from_char(chars[i]);
    }
    return out;
  }
  return std::string(s);
}
#endif

/// Turns a coalesced word's raw text (quotes/escapes still literal, as
/// `tokenize()` preserves them) into argv-ready text: quote chars that
/// open/close a span are stripped, backslash escapes resolved.
std::string resolve_word_text(std::string_view raw) {
  std::string result;
  std::vector<std::pair<size_t, char32_t>> chars = rtk::str::char_indices(raw);
  size_t pos = 0;
  std::optional<char32_t> quote;

  while (pos < chars.size()) {
    char32_t c = chars[pos].second;
    pos += 1;
    if (c == U'\\' && quote == U'"') {
      // Inside double quotes bash only lets `\` escape `$`, `` ` ``, `"`,
      // `\` or a newline; before anything else it is a literal character.
      // That is what keeps a quoted Windows path (`"C:\Program Files"`)
      // intact instead of eating its separators.
      std::optional<char32_t> peeked =
          pos < chars.size() ? std::optional<char32_t>(chars[pos].second) : std::nullopt;
      if (peeked.has_value() && (*peeked == U'$' || *peeked == U'`' || *peeked == U'"' ||
                                 *peeked == U'\\' || *peeked == U'\n')) {
        if (pos < chars.size()) {
          result += rtk::str::from_char(chars[pos].second);
          pos += 1;
        }
      } else {
        result.push_back('\\');
      }
    } else if (c == U'\\' && !quote.has_value()) {
      if (pos < chars.size()) {
        result += rtk::str::from_char(chars[pos].second);
        pos += 1;
      }
    } else if (c == U'\'' || c == U'"') {
      // advance_quote_state leaves `quote` unchanged when `c` is the
      // "wrong" quote char for the current span (e.g. a `'` while
      // inside `"..."`) — that's literal text, not a toggle.
      std::optional<char32_t> new_quote = advance_quote_state(quote, c);
      if (new_quote == quote) {
        result += rtk::str::from_char(c);
      } else {
        quote = new_quote;
      }
    } else {
      result += rtk::str::from_char(c);
    }
  }

  return result;
}

/// Quote-aware split of a single shell command into argv-ready words: quotes
/// stripped, backslash escapes resolved — for callers that hand the result
/// straight to `Command::new`/exec or compare it against literal words
/// (`hooks/mod.rs::is_claude_hook_command`, `rtk bypass` arg-splitting).
std::vector<std::string> shell_split(std::string_view input) {
  std::vector<std::string> out;
  for (auto& [raw, offset] : detail::coalesce_words(input, tokenize(input))) {
    (void)offset;
    out.push_back(resolve_word_text(raw));
  }
  return out;
}

#ifdef RTK_TEST
/// The hand-rolled segmenters `segment()` replaced, kept so the differential
/// test can prove the replacement changed nothing.
///
/// **Do not edit this module.** It is an oracle, not code: its value is
/// that it is what shipped before the refactor. Tidying it, or "keeping it
/// in sync" with `segment()`, leaves the test passing while it stops
/// proving anything. Delete it outright when the refactor is old enough
/// that the comparison no longer earns its keep.
namespace legacy_segmenters {

std::vector<std::string_view> split_for_permissions_legacy(std::string_view cmd) {
  std::string_view trimmed = rtk::str::trim(cmd);
  if (trimmed.empty()) {
    return {};
  }

  std::vector<ParsedToken> tokens = detail::tokenize_inner(trimmed, NewlineMode::Conservative);
  std::vector<std::string_view> results;
  size_t seg_start = 0;
  std::optional<size_t> seg_end;
  bool seg_has_text = false;

  size_t i = 0;
  while (i < tokens.size()) {
    const ParsedToken& tok = tokens[i];
    bool is_boundary = (tok.kind == TokenKind::Operator || tok.kind.is_pipe()) ||
                       (tok.kind == TokenKind::Shellism &&
                        (tok.value == "&" || tok.value == "(" || tok.value == ")"));

    if (is_boundary) {
      size_t end = seg_end.has_value() ? *seg_end : tok.offset;
      seg_end.reset();
      std::string_view segment = rtk::str::trim(rtk::str::slice(trimmed, seg_start, end));
      if (!segment.empty()) {
        results.push_back(segment);
      }
      seg_start = tok.offset + tok.value.size();
      seg_has_text = false;
    } else if (tok.kind == TokenKind::Redirect) {
      if (!seg_has_text) {
        // A redirect may precede the command it applies to, and that
        // command still has to reach the deny rules, so step over the
        // redirect instead of truncating the segment at it.
        //
        // The operand runs to the first gap or boundary. `>$HOME/x` is
        // several tokens but one word, and a boundary ends the operand
        // even with no gap — in `>a|rm -rf /` the `|` starts the next
        // command rather than continuing the filename.
        size_t end = tok.offset + tok.value.size();
        size_t next = i + 1;
        while (next < tokens.size()) {
          const ParsedToken& part = tokens[next];
          bool ends_operand = part.kind == TokenKind::Operator || part.kind.is_pipe() ||
                              part.kind == TokenKind::Shellism;
          if (part.offset != end || ends_operand) {
            break;
          }
          end = part.offset + part.value.size();
          next += 1;
        }
        seg_start = end;
        i = next;
        continue;
      } else if (!seg_end.has_value()) {
        seg_end = tok.offset;
      }
    } else if (tok.kind == TokenKind::Arg ||
               (tok.kind == TokenKind::Shellism && !detail::is_grammar_word(tok.value))) {
      seg_has_text = true;
    }

    i += 1;
  }

  size_t end = seg_end.has_value() ? *seg_end : trimmed.size();
  std::string_view tail = rtk::str::trim(rtk::str::slice(trimmed, seg_start, end));
  if (!tail.empty()) {
    results.push_back(tail);
  }

  return results;
}

std::vector<std::string_view> split_on_operators_legacy(std::string_view cmd, bool stop_at_pipe) {
  std::string_view trimmed = rtk::str::trim(cmd);
  if (trimmed.empty()) {
    return {};
  }

  std::vector<ParsedToken> tokens = tokenize(trimmed);
  std::vector<std::string_view> results;
  size_t seg_start = 0;

  for (const ParsedToken& tok : tokens) {
    if (tok.kind == TokenKind::Operator) {
      std::string_view segment = rtk::str::trim(rtk::str::slice(trimmed, seg_start, tok.offset));
      if (!segment.empty()) {
        results.push_back(segment);
      }
      seg_start = tok.offset + tok.value.size();
    } else if (tok.kind.is_pipe()) {
      std::string_view segment = rtk::str::trim(rtk::str::slice(trimmed, seg_start, tok.offset));
      if (!segment.empty()) {
        results.push_back(segment);
      }
      if (stop_at_pipe) {
        return results;
      }
      seg_start = tok.offset + tok.value.size();
    }
  }

  std::string_view tail = rtk::str::trim(rtk::str::slice(trimmed, seg_start));
  if (!tail.empty()) {
    results.push_back(tail);
  }

  return results;
}

}  // namespace legacy_segmenters
#endif

}  // namespace rtk::discover::lexer
