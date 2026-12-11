// The shell lexer behind `rtk rewrite`: turns a command string into tokens with
// byte offsets, splits compound commands into segments, and refuses the
// constructs the permission gate cannot attest.
//
// Token values keep quote characters and backslash escapes literal, exactly as
// they stand in the input; `resolve_word_text` turns one into argv-ready text.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rtk::discover::lexer {

enum class PipeKind {
  /// Standard stdout pipeline (`|`).
  Stdout,
  /// Combined stdout-and-stderr pipeline (`|&`).
  StdoutAndStderr,
};

/// One of `Arg`, `Operator`, `Pipe(kind)`, `Redirect`, `Shellism`.
///
/// A C++ enum cannot carry a payload, so `Pipe(PipeKind)` is a tag plus a second
/// field. Two spellings, both used by the Rust call sites:
///
///   Rust                                 C++
///   tok.kind == TokenKind::Arg           tok.kind == TokenKind::Arg
///   matches!(tok.kind, TokenKind::Pipe(_))   tok.kind.is_pipe()
///   TokenKind::Pipe(PipeKind::Stdout)    TokenKind::Pipe(PipeKind::Stdout)
///   match tok.kind { TokenKind::Pipe(k) => k }   tok.kind.pipe_kind
///
/// `operator==` compares the payload too, as Rust's derived `PartialEq` does —
/// so test the bare tag with `is_pipe()`, never with `== TokenKind::Pipe(..)`.
struct TokenKind {
  enum class Tag : uint8_t { Arg, Operator, Pipe, Redirect, Shellism };

  Tag tag = Tag::Arg;
  PipeKind pipe_kind = PipeKind::Stdout;

  constexpr TokenKind() = default;
  constexpr TokenKind(Tag t) : tag(t) {}                             // NOLINT: enum-like use
  constexpr TokenKind(PipeKind k) : tag(Tag::Pipe), pipe_kind(k) {}  // NOLINT: Pipe(kind)
  static constexpr TokenKind Pipe(PipeKind k) { return TokenKind(k); }

  static const TokenKind Arg;
  static const TokenKind Operator;
  static const TokenKind Redirect;
  static const TokenKind Shellism;

  /// `matches!(kind, TokenKind::Pipe(_))`
  constexpr bool is_pipe() const { return tag == Tag::Pipe; }

  bool operator==(const TokenKind&) const = default;
};

inline constexpr TokenKind TokenKind::Arg{TokenKind::Tag::Arg};
inline constexpr TokenKind TokenKind::Operator{TokenKind::Tag::Operator};
inline constexpr TokenKind TokenKind::Redirect{TokenKind::Tag::Redirect};
inline constexpr TokenKind TokenKind::Shellism{TokenKind::Tag::Shellism};

struct ParsedToken {
  TokenKind kind = TokenKind::Arg;
  std::string value;
  size_t offset = 0;

  bool operator==(const ParsedToken&) const = default;
};

/// How `tokenize_inner` treats `\n`/`\r`.
enum class NewlineMode {
  /// Ordinary characters, no Operator tokens.
  None,
  /// `\n`, and the `\r` of a CRLF pair, are Operator boundaries; a lone
  /// `\r` stays glued to its word — real bash's behavior.
  Bash,
  /// Like `Bash`, but a lone `\r` is a boundary too. Only
  /// `split_for_permissions` uses this, to stay maximally conservative.
  Conservative,
};

std::vector<ParsedToken> tokenize(std::string_view input);

/// Like [`tokenize`] but emits a `\n` operator token for each newline that
/// sits outside quotes. Newlines inside quoted strings stay part of their
/// argument, so callers can use the emitted offsets as safe line-split points.
std::vector<ParsedToken> tokenize_with_newlines(std::string_view input);

/// Applies one character's effect on quote state, mirroring bash: only the
/// quote char that opened a span closes it. Shared by `tokenize_inner`,
/// `shell_split`, and [`QuoteScan`] so they can't drift.
std::optional<char32_t> advance_quote_state(std::optional<char32_t> quote, char32_t c);

/// Byte walker yielding `(offset, byte, in_single_before, in_double_before)`.
///
/// Quote state comes from the shared [`advance_quote_state`] rather than an
/// independently-maintained pair of bools, so it cannot drift from the lexer.
class QuoteScan {
 public:
  explicit QuoteScan(std::string_view s) : bytes_(s), i_(0), quote_(std::nullopt) {}

  bool balanced() const { return !quote_.has_value(); }

  /// `Iterator::next`: nullopt at the end, as Rust's `Iterator` does.
  std::optional<std::tuple<size_t, uint8_t, bool, bool>> next();

 private:
  std::string_view bytes_;
  size_t i_;
  std::optional<char32_t> quote_;
};

/// Only `\'` inside `$'…'` diverges: bash keeps the string open, the lexer
/// closes it (#3188). Every operator past that point yields no token, so the
/// whole line reads as one segment and whatever follows rides along unchecked.
bool ansi_c_quote_defeats_lexer(std::string_view cmd);

/// Bash's default `$IFS` is exactly space/tab/newline — not Rust's
/// `char::is_whitespace()`, which wrongly includes non-IFS Unicode
/// whitespace like NBSP. Shared with `permissions.rs::command_matches_pattern`.
bool is_word_boundary_whitespace(char32_t c);

/// True if `bytes[i..]` starts a CRLF pair. Shared by `tokenize_inner` and
/// `registry.rs::rewrite_multiline_block`'s raw-newline parity check.
bool is_crlf_at(std::string_view bytes, size_t i);

/// A command's words (quote-aware, see [`detail::coalesce_words`]) split from their byte offsets in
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
std::pair<std::vector<std::string_view>, std::vector<size_t>> words_and_spans(std::string_view cmd);

/// Which grammar a command string is written in.
///
/// RTK lexes a host's command string as bash — that is the tool the agent
/// called, and `is_word_boundary_whitespace`, `advance_quote_state` and
/// [`NewlineMode::Bash`] all model bash. The strings that are known to be
/// something else are the scripts inside a quoted `<shell> -c '…'` wrapper,
/// whose shell the wrapper itself names.
enum class ShellDialect {
  Posix,
  /// Bash-compatible for everything RTK reads except the pair `&` opens:
  /// `&|` and `&!` both background-and-disown in zsh, and this lexer reads
  /// them as two tokens.
  Zsh,
  Fish,
};

/// True for constructs the permission gate can't decompose, so they must never
/// be auto-allowed: command/process substitution, quoting the lexer reads
/// differently from bash, a heredoc or herestring whatever its delimiter, or a
/// real file-target redirect (fd-dup like `2>&1` and `/dev/null` are exempt).
/// Separators and subshells are not flagged here.
bool contains_unattestable_construct(std::string_view cmd);

/// [`contains_unattestable_construct`] for a string whose dialect is known.
///
/// In fish, two more shapes carry meaning this lexer does not model: `(cmd)` is
/// command substitution rather than a subshell, and `and`, `or`, `end` and
/// friends are control flow rather than command names. Both are refused — but
/// only where the wrapper says the script is fish. Refusing them in bash would
/// drop the rewrite for every ordinary `(cd dir && cmd)` and every line that
/// merely contains an `if … fi` block.
bool contains_unattestable_construct_in(std::string_view cmd, ShellDialect dialect);

/// True for the pair `&` opens when the next token is glued to it: `&|` in
/// fish and zsh, `&!` in zsh. Each is one operator to the shell that named
/// itself and two tokens to this lexer, so a rewrite that re-emits them
/// spaced hands that shell something it reads differently.
///
/// Every path that hands a rewritten script back to such a shell has to refuse
/// it: `shell_wrapper`'s `zsh -c`/`fish -c` cases.
bool opens_disown_pair(std::string_view cmd);

/// True when a redirect names its target in the *next* word rather than inside
/// the operator.
///
/// `>&N`/`>&-` (and `N>&M`) duplicates or closes a descriptor, so the word
/// after it is an argument of the command. `<&` duplicates exactly as `>&`
/// does, and the tokenizer only folds digits or `-` after either, so neither
/// can name a file.
bool redirect_takes_operand(std::string_view value);

// A redirect that takes an operand names a file unless that operand is
// `/dev/null`; a bare `>&` before a word is `>word 2>&1` — a file target too.
// A heredoc or herestring also returns true, whatever its delimiter: its body
// is inline data that no caller can attest.
bool redirect_has_file_target(const std::vector<ParsedToken>& tokens, size_t i);

/// How a policy treats redirect tokens.
enum class RedirectPolicy {
  /// Ordinary text: the segment keeps the redirect and its operand.
  Keep,
  /// The command is what matters, not its plumbing: a redirect before any
  /// command text is stepped over, and one after it ends the segment.
  Excise,
};

/// What counts as the end of a segment, and what the segment keeps.
///
/// The permission gate, analytics classification and the rewrite each need a
/// different answer, and the gate's must be the most conservative — a segment
/// it never sees is a command its rules never check. Naming the differences
/// here keeps them chosen rather than emergent.
struct Policy {
  NewlineMode newline = NewlineMode::None;
  /// `&`, `(` and `)` end a segment.
  bool group_boundaries = false;
  RedirectPolicy redirects = RedirectPolicy::Keep;
  bool stop_at_pipe = false;

  /// Classification only, never a security decision.
  static const Policy CLASSIFY;

  constexpr Policy stopping_at_pipe(bool stop_at_pipe_) const {
    Policy r = *this;
    r.stop_at_pipe = stop_at_pipe_;
    return r;
  }
};

inline constexpr Policy Policy::CLASSIFY{
    NewlineMode::None, false, RedirectPolicy::Keep, false};

/// One command's text within a compound command, with the byte range it came
/// from so a caller can splice around it rather than rebuild it.
struct Segment {
  std::string_view text;
  size_t start = 0;
  size_t end = 0;

  bool operator==(const Segment&) const = default;
};

/// Split a compound command into the commands it runs, under `policy`.
///
/// Offsets are relative to `cmd.trim()`, which is what every caller matches
/// against.
std::vector<Segment> segment(std::string_view cmd, Policy policy);

/// Split a shell command on operators (`&&`, `||`, `;`, and the `case`
/// terminators `;;`, `;&`, `;;&`) and optionally pipes
/// (`|`), quote-aware. `stop_at_pipe: true` returns only segments before the
/// first `|` (rewrite's left-side-only case); `false` splits through pipes
/// too (permission checking, every segment validated).
///
/// For classification only — this never splits on background `&`/`( ... )`
/// or truncates at a redirect, so it must not be repurposed for
/// permission/security decisions.
std::vector<std::string_view> split_on_operators(std::string_view cmd, bool stop_at_pipe);

#ifdef RTK_TEST
std::string strip_quotes(std::string_view s);
#endif

/// Turns a coalesced word's raw text (quotes/escapes still literal, as
/// `tokenize()` preserves them) into argv-ready text: quote chars that
/// open/close a span are stripped, backslash escapes resolved.
// `pub(super)` in Rust: `discover::registry` calls it, nothing outside does.
std::string resolve_word_text(std::string_view raw);

/// Quote-aware split of a single shell command into argv-ready words: quotes
/// stripped, backslash escapes resolved — for callers that hand the result
/// straight to `Command::new`/exec or compare it against literal words
/// (`hooks/mod.rs::is_claude_hook_command`, `rtk bypass` arg-splitting).
std::vector<std::string> shell_split(std::string_view input);

/// Private items the module's own test modules reach through `use super::*`.
namespace detail {

// test-visible: private in Rust
std::vector<ParsedToken> tokenize_inner(std::string_view input, NewlineMode newline_mode);

// test-visible: private in Rust (`legacy_segmenters` calls it)
/// Grammar that can open a command without being part of it, so it does not
/// count as command text: a redirect behind one is still a leading redirect.
bool is_grammar_word(std::string_view value);

// test-visible: private in Rust
/// Merges `tokenize()` tokens that are directly adjacent in `cmd` (no gap)
/// into single words — e.g. `*.yml` tokenizes as `Shellism("*")` +
/// `Arg(".yml")` but is one bash word. For callers that only need "was there
/// a space here", not full shell-operator awareness.
std::vector<std::pair<std::string_view, size_t>> coalesce_words(std::string_view cmd,
                                                                const std::vector<ParsedToken>& tokens);

}  // namespace detail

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

std::vector<std::string_view> split_for_permissions_legacy(std::string_view cmd);
std::vector<std::string_view> split_on_operators_legacy(std::string_view cmd, bool stop_at_pipe);

}  // namespace legacy_segmenters
#endif

}  // namespace rtk::discover::lexer
