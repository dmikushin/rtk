// Translation of src/core/arg_tokenizer/frozen.rs. The frozen copy stays verbatim: this file
// keeps the Rust control flow as written, including the nested `if`s the Rust file marks
// `#[allow(clippy::collapsible_if)]` for.
#include "support/arg_tokenizer_frozen.hpp"

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/str.hpp"

namespace rtk::test::arg_tokenizer_frozen {

std::optional<std::string_view> Token::value(std::span<const Token> tokens) const {
  if (kind == TokenKind::Positional) {
    // `linked` points the other way here -- at the flag that consumed this token, whose
    // *name* is not this token's value.
    return std::nullopt;
  }
  if (attached) return attached;
  // Indices address the vec this token came from; a caller holding a slice of it
  // (before_dashdash, `tokens[i + 1..]`) would otherwise index out of bounds, and a
  // panic in a filter is the one thing RTK must never do.
  if (!linked) return std::nullopt;
  if (*linked >= tokens.size()) return std::nullopt;
  return tokens[*linked].text;
}

bool Token::is_free_positional() const {
  return kind == TokenKind::Positional && !linked.has_value();
}

bool is_digit_run(std::string_view text) {
  if (text.empty()) return false;
  for (char byte : text) {
    if (!rtk::str::is_ascii_digit(static_cast<unsigned char>(byte))) return false;
  }
  return true;
}

namespace {

bool flag_name_matches(std::string_view text, std::string_view name, Dialect dialect) {
  switch (dialect) {
    case Dialect::Msbuild:
      return rtk::str::eq_ignore_ascii_case(text, name);
    case Dialect::Posix:
      return text == name;
  }
  return false;
}

bool is_attached_only(const Attachment& attachment) { return attachment.attached_only; }

}  // namespace

std::optional<size_t> dashdash_index(std::span<const Token> tokens) {
  for (size_t index = 0; index < tokens.size(); index++) {
    if (tokens[index].kind == TokenKind::DashDash) return index;
  }
  return std::nullopt;
}

std::span<const Token> before_dashdash(std::span<const Token> tokens) {
  if (const std::optional<size_t> index = dashdash_index(tokens)) {
    return tokens.first(*index);
  }
  return tokens;
}

size_t injection_point(std::span<const Token> tokens, size_t args_len) {
  if (const std::optional<size_t> index = dashdash_index(tokens)) {
    return tokens[*index].source_index;
  }
  return args_len;
}

bool has_dashdash(std::span<const Token> tokens) { return dashdash_index(tokens).has_value(); }

namespace {

bool is_double_dash_flag(const Token& t, Dialect dialect, std::string_view name) {
  return t.kind == TokenKind::Long && t.double_dash && flag_name_matches(t.text, name, dialect);
}

}  // namespace

bool has_flag(std::span<const Token> tokens, Dialect dialect, std::string_view name) {
  for (const Token& t : tokens) {
    if (t.kind == TokenKind::Long && flag_name_matches(t.text, name, dialect)) return true;
  }
  return false;
}

bool has_double_dash_flag(std::span<const Token> tokens, Dialect dialect,
                          std::string_view name) {
  for (const Token& t : tokens) {
    if (is_double_dash_flag(t, dialect, name)) return true;
  }
  return false;
}

std::optional<std::string_view> double_dash_flag_value(std::span<const Token> tokens,
                                                       Dialect dialect, std::string_view name) {
  for (const Token& t : tokens) {
    if (is_double_dash_flag(t, dialect, name)) return t.value(tokens);
  }
  return std::nullopt;
}

std::vector<std::string_view> double_dash_flag_values(std::span<const Token> tokens,
                                                      Dialect dialect,
                                                      std::string_view name) {
  std::vector<std::string_view> values;
  for (const Token& t : tokens) {
    if (!is_double_dash_flag(t, dialect, name)) continue;
    if (std::optional<std::string_view> value = t.value(tokens)) values.push_back(*value);
  }
  return values;
}

namespace {

enum class FlagPrefix {
  DashDash,
  Dash,
  Slash,
};

struct Scanner {
  std::vector<Token> tokens;
  std::span<const std::string_view> args;
  size_t i = 0;
  Dialect dialect = Dialect::Posix;
  bool emitted_dash_dash = false;
  const TakesValue* takes_value = nullptr;

  void push_atomic_flag(std::string_view rest, FlagPrefix prefix);
  bool link_next_value(size_t flag_index, size_t value_index, ValueSpec spec);
};

Token token(TokenKind kind, std::string_view text, size_t source_index, FlagPrefix prefix) {
  Token t;
  t.kind = kind;
  t.text = text;
  t.attached = std::nullopt;
  t.linked = std::nullopt;
  t.source_index = source_index;
  t.double_dash = prefix == FlagPrefix::DashDash;
  t.slash = prefix == FlagPrefix::Slash;
  return t;
}

Token positional(std::string_view text, size_t source_index) {
  return token(TokenKind::Positional, text, source_index, FlagPrefix::Dash);
}

std::pair<std::string_view, std::optional<std::string_view>> split_attached(std::string_view s,
                                                                           Dialect dialect) {
  std::optional<size_t> sep_pos;
  switch (dialect) {
    case Dialect::Posix:
      sep_pos = rtk::str::find(s, '=');
      break;
    case Dialect::Msbuild: {
      // `s.find(['=', ':'])`
      const std::optional<size_t> eq = rtk::str::find(s, '=');
      const std::optional<size_t> colon = rtk::str::find(s, ':');
      if (eq.has_value() && colon.has_value()) sep_pos = std::min(*eq, *colon);
      else if (eq.has_value()) sep_pos = eq;
      else sep_pos = colon;
      break;
    }
  }
  if (!sep_pos) return {s, std::nullopt};
  const size_t pos = *sep_pos;
  return {rtk::str::slice(s, 0, pos), rtk::str::slice(s, pos + 1)};
}

void Scanner::push_atomic_flag(std::string_view rest, FlagPrefix prefix) {
  const auto [name, attached] = split_attached(rest, dialect);
  const size_t flag_index = tokens.size();
  const size_t source_index = i;
  Token t = token(TokenKind::Long, name, source_index, prefix);
  t.attached = attached;
  tokens.push_back(t);
  i += 1;

  if (!attached.has_value() && prefix != FlagPrefix::Slash) {
    // `solo_only` cannot apply here: a Long flag is always the whole argument.
    if (const std::optional<ValueSpec> spec = (*takes_value)(TokenKind::Long, name)) {
      if (!is_attached_only(spec->attachment) &&
          link_next_value(flag_index, i, *spec)) {
        i += 1;
      }
    }
  }
}

bool Scanner::link_next_value(size_t flag_index, size_t value_index, ValueSpec spec) {
  if (value_index >= args.size()) return false;
  const std::string_view next = args[value_index];
  if (next == "--" && !emitted_dash_dash && !spec.claims_dash_dash) return false;
  const size_t token_index = tokens.size();
  Token t = positional(next, value_index);
  t.linked = flag_index;
  tokens.push_back(t);
  tokens[flag_index].linked = token_index;
  return true;
}

std::vector<Token> tokenize_scan(std::span<const std::string_view> args, Dialect dialect,
                                 const TakesValue& takes_value) {
  Scanner scanner;
  scanner.tokens.reserve(args.size());
  scanner.args = args;
  scanner.i = 0;
  scanner.dialect = dialect;
  scanner.emitted_dash_dash = false;
  scanner.takes_value = &takes_value;

  while (scanner.i < scanner.args.size()) {
    const std::string_view arg = scanner.args[scanner.i];

    // Posix stops classifying at `--`; Msbuild's `--` is a forwarding boundary, so it keeps
    // classifying flags past it (see TokenKind::DashDash).
    if (scanner.emitted_dash_dash && scanner.dialect == Dialect::Posix) {
      scanner.tokens.push_back(positional(arg, scanner.i));
      scanner.i += 1;
      continue;
    }

    if (arg == "--") {
      if (scanner.emitted_dash_dash) {
        // A second (or later) literal "--" is never itself the boundary — it's just
        // ordinary text at this point, in both dialects.
        scanner.tokens.push_back(positional(arg, scanner.i));
      } else {
        scanner.tokens.push_back(token(TokenKind::DashDash, "", scanner.i, FlagPrefix::Dash));
        scanner.emitted_dash_dash = true;
      }
      scanner.i += 1;
      continue;
    }

    if (const std::optional<std::string_view> rest = rtk::str::strip_prefix(arg, "--")) {
      scanner.push_atomic_flag(*rest, FlagPrefix::DashDash);
      continue;
    }

    if (scanner.dialect == Dialect::Msbuild) {
      if (const std::optional<std::string_view> rest = rtk::str::strip_prefix(arg, '/')) {
        // A real MSBuild switch name never contains another '/' -- without this guard,
        // an absolute Unix path would misclassify as a Long flag (e.g. "tmp/results").
        // KNOWN LIMITATION: a single-segment path (`/app`) is indistinguishable from a
        // genuine switch by structure alone; this pure function has no I/O to resolve it
        // the way real MSBuild does (a filesystem check), but the impact is narrow --
        // only the loose flag lookup ([`has_flag`]) is affected.
        // `rest.split(['=', ':']).next().unwrap_or(rest)`: the first piece of a split on
        // either separator, or the whole string when neither occurs.
        const std::optional<size_t> eq = rtk::str::find(*rest, '=');
        const std::optional<size_t> colon = rtk::str::find(*rest, ':');
        std::optional<size_t> sep;
        if (eq.has_value() && colon.has_value()) sep = std::min(*eq, *colon);
        else if (eq.has_value()) sep = eq;
        else sep = colon;
        const std::string_view name_part =
            sep ? rtk::str::slice(*rest, 0, *sep) : *rest;
        if (!rest->empty() && rtk::str::find(name_part, '/') == std::nullopt) {
          scanner.push_atomic_flag(*rest, FlagPrefix::Slash);
          continue;
        }
      }
      if (arg.size() > 1 && arg.front() == '-') {
        scanner.push_atomic_flag(rtk::str::slice(arg, 1), FlagPrefix::Dash);
        continue;
      }
    } else if (arg.size() > 1 && arg.front() == '-') {
      const std::string_view cluster = rtk::str::slice(arg, 1);

      if (is_digit_run(cluster)) {
        scanner.tokens.push_back(
            token(TokenKind::Short, cluster, scanner.i, FlagPrefix::Dash));
        scanner.i += 1;
        continue;
      }

      bool consumed_next = false;
      const size_t source_index = scanner.i;

      for (const auto& [offset, ch] : rtk::str::char_indices(cluster)) {
        const size_t char_len = rtk::str::len_utf8(ch);
        const std::string_view char_text = rtk::str::slice(cluster, offset, offset + char_len);
        const size_t flag_index = scanner.tokens.size();
        scanner.tokens.push_back(
            token(TokenKind::Short, char_text, source_index, FlagPrefix::Dash));

        if (const std::optional<ValueSpec> spec = (*scanner.takes_value)(TokenKind::Short,
                                                                       char_text)) {
          const std::string_view remainder = rtk::str::slice(cluster, offset + char_len);
          if (!remainder.empty()) {
            scanner.tokens[flag_index].attached = remainder;
          } else {
            // is_solo: offset == 0 with an empty remainder means this char is the
            // *entire* cluster (the arg was e.g. just "-n"); a later offset, or any
            // remainder, means it's genuinely clustered with something else.
            const bool is_solo = offset == 0;
            bool takes_separate;
            if (is_attached_only(spec->attachment)) {
              takes_separate = false;
            } else {
              takes_separate = !spec->attachment.solo_only || is_solo;
            }
            if (takes_separate) {
              consumed_next = scanner.link_next_value(flag_index, source_index + 1, *spec);
            }
          }
          break;
        }
      }

      scanner.i += consumed_next ? 2 : 1;
      continue;
    }

    scanner.tokens.push_back(positional(arg, scanner.i));
    scanner.i += 1;
  }

  return scanner.tokens;
}

}  // namespace

std::vector<Token> tokenize_slice(std::span<const std::string_view> args) {
  return tokenize_scan(args, Dialect::Posix, [](TokenKind, std::string_view) {
    return std::optional<ValueSpec>();
  });
}

std::vector<Token> tokenize_grammar_slice(std::span<const std::string_view> args,
                                          const TakesValue& takes_value, Dialect dialect) {
  return tokenize_scan(args, dialect, takes_value);
}

}  // namespace rtk::test::arg_tokenizer_frozen
