// Matches shell commands against known RTK rewrite rules to decide how to handle them.
//
// Translation of src/discover/registry.rs's production code (lines 1-2309), in the Rust file's
// order. That file's `#[cfg(test)] mod tests` is registry_test.cpp and registry_2_test.cpp.
//
// Two things about the layout are C++ rather than Rust. Rust's `fn` items are visible
// throughout a module and C++'s are not, and the rewrite path is mutually recursive
// (`rewrite_compound` → `emit_segment` → `rewrite_segment` → `rewrite_segment_inner` →
// `rewrite_shell_wrapper` → `rewrite_compound`), so the private functions are forward-declared
// in one block ahead of their definitions. And the env-prefix word scanner (`WordEnd`,
// `EnvWord`, `scan_word`, …) is defined before `split_env_prefix` instead of after it, because
// C++ needs a complete type and a declaration before the first use.
//
// Items private in Rust that this file's test module reaches through `use super::*` are
// declared in `discover/registry.hpp`'s `namespace detail`; they are defined in `detail` here.
// Every other private item stays in the unnamed namespace. `ROUTABLE_WRAPPER_PREFIXES`,
// `SHELL_KEYWORD_PREFIXES`, `PROCESS_WRAPPERS`, `SAFE_PIPE_CONSUMERS`, `MAX_PREFIX_DEPTH`,
// `ProcessWrapper`, `SafePipeConsumer`, `PipelineAnalysis` and `GolangciRunParts` are declared
// `inline constexpr`/as structs in the header, so they have no definition here.
#include "discover/registry.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cmds/go/golangci_cmd.hpp"
#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/toml_filter.hpp"
#include "core/utils.hpp"
#include "discover/lexer.hpp"
#include "discover/rules.hpp"
#include "discover/shell_wrapper.hpp"

// Three command filters this file borrows from have no C++ header yet:
// `cmds::rust::cargo_cmd::CargoCommand::parse`, `cmds::system::search::{Engine,
// is_bare_file_list}` and `cmds::git::git_cmd::ls_tree_folds`. `cmds/go/golangci_cmd.hpp`
// exists only for its flag table (see that file). Each block below takes effect the moment its
// header lands; until then Rust's own "no answer" branch is kept, and each call site says
// exactly what that changes.
#if __has_include("cmds/rust/cargo_cmd.hpp")
#include "cmds/rust/cargo_cmd.hpp"
#define RTK_REGISTRY_HAVE_CARGO_CMD 1
#endif
#if __has_include("cmds/system/search.hpp")
#include "cmds/system/search.hpp"
#define RTK_REGISTRY_HAVE_SEARCH 1
#endif
#if __has_include("cmds/git/git_cmd.hpp")
#include "cmds/git/git_cmd.hpp"
#define RTK_REGISTRY_HAVE_GIT_CMD 1
#endif

namespace rtk::discover::registry {

namespace {

using rtk::discover::lexer::ParsedToken;
using rtk::discover::lexer::PipeKind;
using rtk::discover::lexer::TokenKind;
using rtk::discover::rules::RtkRule;
using rtk::discover::rules::RtkStatus;
using rtk::str::sv;

/// Which stage of a compound command a segment is being rewritten as.
///
/// Rust: `enum RewriteContext { Normal, PipelineFinal, PipelineProducer }`, private, and no
/// test names it. Declared this early only because the forward declarations below take one.
enum class RewriteContext {
  Normal,
  PipelineFinal,
  PipelineProducer,
};

// ---- forward declarations ---------------------------------------------------------
//
// Rust declares an item anywhere in the module; C++ must declare it before the first use. The
// definitions follow in the Rust file's order.

std::optional<std::string> rewrite_single(std::string_view trimmed,
                                          const std::vector<ExcludePattern>& excluded,
                                          const std::vector<std::string>& transparent_prefixes);
std::optional<std::string> rewrite_multiline_block(
    std::string_view cmd, const std::vector<ExcludePattern>& excluded,
    const std::vector<std::string>& transparent_prefixes);
std::optional<std::string> rewrite_compound(
    std::string_view cmd, const std::vector<ExcludePattern>& excluded,
    const std::vector<std::string>& transparent_prefixes, size_t shell_wrapper_depth);
bool emit_segment(std::string& out, std::string_view cmd, size_t start, size_t end,
                  const std::vector<ExcludePattern>& excluded,
                  const std::vector<std::string>& transparent_prefixes, size_t shell_wrapper_depth);
std::optional<std::string> rewrite_segment(std::string_view seg,
                                           const std::vector<ExcludePattern>& excluded,
                                           const std::vector<std::string>& transparent_prefixes,
                                           size_t shell_wrapper_depth);
std::optional<std::string> rewrite_segment_inner(
    std::string_view seg, const std::vector<ExcludePattern>& excluded,
    const std::vector<std::string>& transparent_prefixes, RewriteContext context, size_t depth,
    size_t shell_wrapper_depth);
std::optional<std::string> rewrite_shell_wrapper(
    std::string_view command, const std::vector<ExcludePattern>& excluded,
    const std::vector<std::string>& transparent_prefixes, size_t shell_wrapper_depth);
bool is_excluded(std::string_view cmd, const std::vector<ExcludePattern>& excluded);
bool shell_wrapper_script_opts_out(std::string_view cmd,
                                   const std::vector<ExcludePattern>& excluded, size_t depth);
std::optional<std::pair<sv, sv>> strip_process_wrapper_prefix(std::string_view cmd);
std::optional<std::string> rewrite_line_range(std::string_view cmd);
std::optional<std::string> rewrite_pipeline_stage(
    std::string_view cmd, size_t stage_start, size_t stage_end, RewriteContext context,
    const std::vector<ExcludePattern>& excluded,
    const std::vector<std::string>& transparent_prefixes, size_t shell_wrapper_depth);
std::optional<std::string> rewrite_pipeline_final_stage(
    std::string_view cmd, size_t segment_start, const detail::PipelineAnalysis& analysis,
    const std::vector<ExcludePattern>& excluded,
    const std::vector<std::string>& transparent_prefixes, size_t shell_wrapper_depth);
std::optional<std::string> rewrite_command_part(const RtkRule& rule, std::string_view cmd_part);
std::string normalize_php_tool_command(std::string_view cmd);
std::string strip_pnpm_global_opts(std::string_view cmd);
bool matches_pnpm_rule(std::string_view cmd);
std::string normalize_cargo_command(std::string_view cmd);
std::optional<sv> strip_word_prefix(std::string_view cmd, std::string_view prefix);
sv prefix_gap(std::string_view cmd, std::string_view prefix, std::string_view rest);
std::optional<std::pair<sv, sv>> split_once_whitespace(std::string_view cmd);

const std::array<sv, 6> PHP_TOOL_NAMES = {"phpunit", "phpstan", "ecs", "pest", "paratest", "pint"};

const rtk::RegexSet& REGEX_SET() {
  static const rtk::RegexSet set = [] {
    std::vector<std::string> patterns;
    patterns.reserve(rules::RULES.size());
    for (const RtkRule& rule : rules::RULES) patterns.emplace_back(rule.pattern);
    return rtk::RegexSet::new_(patterns).expect("invalid regex patterns");
  }();
  return set;
}

const std::vector<rtk::Regex>& COMPILED() {
  static const std::vector<rtk::Regex> compiled = [] {
    std::vector<rtk::Regex> out;
    out.reserve(rules::RULES.size());
    for (const RtkRule& rule : rules::RULES) {
      out.push_back(rtk::Regex::new_(rule.pattern).expect("invalid regex"));
    }
    return out;
  }();
  return compiled;
}

/// One assignment word, in bash's own sense: a name of letters, digits and `_`
/// not starting with a digit, then `=` or `+=`, in any case. The value is
/// whatever the rest of the word is, since the word's end has already been
/// found — quotes included.
///
/// Anything else before the `=` makes the word a command: bash runs `1a=b`,
/// `foo-bar=x` and `"foo"=x` rather than assigning them.
const rtk::Regex& ENV_ASSIGN() {
  static const rtk::Regex re(R"(^[A-Za-z_][A-Za-z0-9_]*\+?=)");
  return re;
}

/// The assignment words the pattern this replaced recognised: uppercase names and `=`. A value
/// the scan cannot read ([`WordEnd::Guess`]) is read as that pattern read it for these, so a
/// line it rewrote is still rewritten, and left alone for the names only [`ENV_ASSIGN`] knows.
const rtk::Regex& UPPERCASE_ASSIGN() {
  static const rtk::Regex re(R"(^[A-Z_][A-Z0-9_]*=)");
  return re;
}

// Git global options that appear before the subcommand: -C <path>, -c <key=val>,
// --git-dir <dir>, --work-tree <dir>, and flag-only options (#163)
const rtk::Regex& GIT_GLOBAL_OPT() {
  static const rtk::Regex re(
      R"(^(?:(?:-C\s+\S+|-c\s+\S+|--git-dir(?:=\S+|\s+\S+)|--work-tree(?:=\S+|\s+\S+)|--no-pager|--no-optional-locks|--bare|--literal-pathspecs)\s+)+)");
  return re;
}

// Strip pnpm global options that precede the subcommand so `pnpm -r install`,
// `pnpm --filter @app install`, `pnpm -w list` route to the same rules as their
// bare forms. Only a fixed, known set is stripped — never an unknown `-x`, so a
// non-install flag-first command can't be mis-rewritten into a filter with savings.
const rtk::Regex& PNPM_GLOBAL_OPT() {
  static const rtk::Regex re(
      R"(^(?:(?:-r|--recursive|-w|--workspace-root|--filter(?:=\S+|\s+\S+)|-F(?:=\S+|\s+\S+))\s+)+)");
  return re;
}

// Issue #1362: each capture expects a SINGLE file argument (`\S+$`). Multi-file
// invocations like `head -3 a b c` fail to match so the segment is passed through
// to the native `head`/`tail` binary — which already handles multi-file with
// `==> name <==` banners that a single `rtk read` window cannot reproduce.
const rtk::Regex& HEAD_N() {
  static const rtk::Regex re(R"(^head\s+-(\d+)\s+(\S+)$)");
  return re;
}

const rtk::Regex& HEAD_LINES() {
  static const rtk::Regex re(R"(^head\s+--lines=(\d+)\s+(\S+)$)");
  return re;
}

// `-n N` and `--lines N` are the spellings `tail` already accepted below; `head`
// silently fell through to no rewrite at all without them.
const rtk::Regex& HEAD_N_SPACE() {
  static const rtk::Regex re(R"(^head\s+-n\s+(\d+)\s+(\S+)$)");
  return re;
}

const rtk::Regex& HEAD_LINES_SPACE() {
  static const rtk::Regex re(R"(^head\s+--lines\s+(\d+)\s+(\S+)$)");
  return re;
}

// Bare `head FILE` means ten lines, not the whole file. Restricted to a single
// operand: multi-file and optioned forms stay with the native binary.
const rtk::Regex& HEAD_BARE() {
  static const rtk::Regex re(R"(^head\s+(\S+)$)");
  return re;
}

/// Re-attach a trailing redirect to a rewritten head/tail command.
///
/// `head -n 1 f>out` strips to a suffix with no leading space, and these
/// rewrites end in a bare number, so plain concatenation yields
/// `--head-lines 1>out` — which the shell reads as an fd-1 redirect, leaving
/// `--head-lines` with no value. A separating space keeps the flag intact.
///
/// Deliberately not applied to the shared prefix rewrites: those keep the
/// original argument/redirect boundary, where inserting a space could split a
/// descriptor-duplication form such as `1>&2` and demote the descriptor number
/// into an argument.
std::string join_redirect_suffix(sv rewritten, sv redirect_suffix) {
  if (redirect_suffix.empty() ||
      rtk::str::is_whitespace(rtk::str::first_char(redirect_suffix).value())) {
    return fmt::format("{}{}", rewritten, redirect_suffix);
  } else {
    return fmt::format("{} {}", rewritten, redirect_suffix);
  }
}

/// Whether an operand is safe to hand to `rtk read` as one concrete file.
///
/// One whitespace-delimited token is not one shell operand: `*.rs`, `{a,b}` and
/// `$FILES` each expand to several at execution time, and `rtk read`
/// concatenates files where `head`/`tail` print `==> name <==` banners.
///
/// The token is raw shell source, not the argument the callee receives, so
/// character-class blocklists kept missing cases: `'--'` and `\--help` hide an
/// option behind a quote or backslash, and a leading `#` opens a comment that
/// swallows the flags this rewrite appends. Hence an allowlist: only characters
/// that cannot change the operand's word count or turn it into an option are
/// accepted, and anything else is left to the native binary. `~` is the one
/// shell-active character kept, because tilde expansion yields exactly one word
/// and the operand is passed through unchanged. Unicode alphanumerics stay
/// eligible so non-ASCII filenames still route.
///
/// The cost is deliberate: a quoted literal like `'literal*.txt'` also stays
/// native even though the quoting would prevent expansion. Losing a rewrite is
/// recoverable; changing what the user's command does is not.
bool is_single_file_operand(sv operand) {
  if (operand.empty() || rtk::str::starts_with(operand, U'-')) {
    return false;
  }
  for (const char32_t c : rtk::str::chars(operand)) {
    if (rtk::str::is_alphanumeric(c)) continue;
    switch (c) {
      case U'.':
      case U'_':
      case U'/':
      case U'-':
      case U'~':
      case U'+':
      case U'@':
      case U':':
      case U',':
      case U'=':
        continue;
      default:
        return false;
    }
  }
  return true;
}

const rtk::Regex& TAIL_N() {
  static const rtk::Regex re(R"(^tail\s+-(\d+)\s+(\S+)$)");
  return re;
}

const rtk::Regex& TAIL_N_SPACE() {
  static const rtk::Regex re(R"(^tail\s+-n\s+(\d+)\s+(\S+)$)");
  return re;
}

const rtk::Regex& TAIL_LINES_EQ() {
  static const rtk::Regex re(R"(^tail\s+--lines=(\d+)\s+(\S+)$)");
  return re;
}

const rtk::Regex& TAIL_LINES_SPACE() {
  static const rtk::Regex re(R"(^tail\s+--lines\s+(\d+)\s+(\S+)$)");
  return re;
}

/// Where a word ends, and whether the scan could tell.
///
/// Rust: `enum WordEnd { Known(usize), Guess(usize) }` — the same position either way, so the
/// two variants are a flag beside it.
struct WordEnd {
  bool known;
  size_t position;

  /// The position, whether the scan was sure of it or not.
  size_t end() const { return position; }
};

/// A blank between words of an env prefix: bash's word boundary, and a carriage return so that
/// a CRLF line ends a word too.
bool is_blank(uint8_t b) {
  return b == static_cast<uint8_t>('\r') ||
         rtk::discover::lexer::is_word_boundary_whitespace(static_cast<char32_t>(b));
}

size_t skip_blanks(sv s, size_t from) {
  size_t count = 0;
  while (from + count < s.size() && is_blank(static_cast<uint8_t>(s[from + count]))) ++count;
  return from + count;
}

/// Rust: `enum Quote { Double, Single, Ansi }`.
enum class Quote {
  Double,
  Single,
  /// `$'…'`: a backslash escapes in it, as it does in double quotes.
  Ansi,
};

/// The first blank that is not inside quotes, or `None` when the scan meets something it does
/// not read.
///
/// A quoted value is one word however many blanks it contains, which is the whole difficulty —
/// `D='# shellcheck disable=SC2034'` is an assignment, and the `shellcheck` within it is not a
/// command anybody ran. A backslash escapes inside double quotes and is literal inside single
/// ones, so `FOO="he said \"hi\""` is one word and `FOO='it\'` ends at the quote.
std::optional<size_t> scan_word(sv bytes, size_t start) {
  size_t i = start;
  std::optional<Quote> quote;
  // Whether the byte before is a `$` that is neither escaped nor half of `$$`.
  bool dollar = false;
  while (i < bytes.size()) {
    const uint8_t c = static_cast<uint8_t>(bytes[i]);
    const bool after_dollar = dollar;
    dollar = false;
    if (quote.has_value() && *quote == Quote::Double) {
      if (c == static_cast<uint8_t>('\\')) {
        i += 1;
      } else if (c == static_cast<uint8_t>('"')) {
        quote = std::nullopt;
      }
    } else if (quote.has_value()) {
      if (*quote == Quote::Ansi && c == static_cast<uint8_t>('\\')) {
        i += 1;
      } else if (c == static_cast<uint8_t>('\'')) {
        quote = std::nullopt;
      }
    } else {
      switch (c) {
        case static_cast<uint8_t>('\''):
          quote = after_dollar ? Quote::Ansi : Quote::Single;
          break;
        case static_cast<uint8_t>('"'):
          quote = Quote::Double;
          break;
        // A backslash before a newline is a continuation, which the rewrite joins
        // as a blank where bash joins nothing: where the word ends is not settled.
        case static_cast<uint8_t>('\\'):
          if (i + 1 < bytes.size() && (bytes[i + 1] == '\n' || bytes[i + 1] == '\r')) {
            return std::nullopt;
          }
          i += 1;
          break;
        case static_cast<uint8_t>('$'):
          dollar = !after_dollar;
          break;
        case static_cast<uint8_t>('('):
        case static_cast<uint8_t>('`'):
          return std::nullopt;
        case static_cast<uint8_t>('['):
        case static_cast<uint8_t>('{'):
          if (after_dollar) return std::nullopt;
          break;
        default:
          if (is_blank(c)) return i;
          break;
      }
    }
    i += 1;
  }
  if (!quote.has_value()) return bytes.size();
  return std::nullopt;
}

/// Where the word starting at `start` ends. Arrays, substitutions and expansions hold blanks
/// in ways reading them is the lexer's job, so a word with one in it is a [`WordEnd`] guess,
/// taken at the first blank as the pattern this replaced took it: a word that swallowed the
/// rest of the line would hide a command from a deny rule. The rewrite reads a guess that way
/// only for the names that pattern knew ([`UPPERCASE_ASSIGN`]); for a name this change adds,
/// such as `a=(git diff --stat)`, it finds no assignment and leaves the line alone.
WordEnd word_end_from(sv s, size_t start) {
  if (const std::optional<size_t> end = scan_word(s, start)) {
    return WordEnd{true, *end};
  }
  for (size_t i = start; i < s.size(); ++i) {
    if (is_blank(static_cast<uint8_t>(s[i]))) return WordEnd{false, i};
  }
  return WordEnd{false, s.size()};
}

/// One word of an env prefix.
struct EnvWord {
  sv text;
  /// Whether the scan was sure where the word ends.
  bool known;
  /// Where the next word starts: after the blanks that follow this one.
  size_t next;

  bool is_assignment() const;
};

/// The words of `s`, a quoted value being one word.
///
/// Rust: `fn env_words(s: &str) -> impl Iterator<Item = EnvWord<'_>>`, a pull iterator built on
/// `std::iter::from_fn`. C++ spells the same pull shape as a cursor, so `for word in
/// env_words(x)` becomes `for (EnvWords words(x); auto word = words.next();)`.
class EnvWords {
 public:
  explicit EnvWords(sv s) : s_(s), pos_(skip_blanks(s, 0)) {}

  std::optional<EnvWord> next() {
    if (pos_ >= s_.size()) return std::nullopt;
    const WordEnd found = word_end_from(s_, pos_);
    const size_t end = found.end();
    const EnvWord word{s_.substr(pos_, end - pos_), found.known, skip_blanks(s_, end)};
    pos_ = word.next;
    return word;
  }

 private:
  sv s_;
  size_t pos_;
};

bool EnvWord::is_assignment() const {
  if (known) {
    return text == "env" || ENV_ASSIGN().is_match(text);
  }
  // The word's end is a guess, taken at the first blank as the pattern took it. A name
  // that pattern did not know is not an assignment here either, so `a=(git diff)`
  // stays a word and nothing in it is rewritten.
  return UPPERCASE_ASSIGN().is_match(text);
}

/// `cmd.splitn(3, char::is_whitespace)`, at most three pieces.
std::vector<sv> splitn_whitespace(sv cmd, size_t n) {
  std::vector<sv> parts;
  size_t start = 0;
  while (parts.size() + 1 < n) {
    const std::optional<size_t> pos = rtk::str::find_if(cmd.substr(start), rtk::str::is_whitespace);
    if (!pos.has_value()) break;
    parts.push_back(cmd.substr(start, *pos));
    const size_t char_len = rtk::str::decode_at(cmd, start + *pos).second;
    start = start + *pos + char_len;
  }
  parts.push_back(cmd.substr(start));
  return parts;
}

/// All the words of `s`, as `s.split_whitespace()` hands them out.
std::vector<sv> words_of(sv s) { return rtk::str::split_whitespace(s); }

/// Extract the base command (first word, or first two if it looks like a subcommand pattern).
sv extract_base_command(sv cmd) {
  const std::vector<sv> parts = splitn_whitespace(cmd, 3);
  switch (parts.size()) {
    case 0:
      return "";
    case 1:
      return parts[0];
    default: {
      const sv second = parts[1];
      // If the second token looks like a subcommand (no leading -)
      if (!rtk::str::starts_with(second, U'-') && !rtk::str::contains(second, "/") &&
          !rtk::str::contains(second, ".")) {
        // Return "cmd subcmd"
        size_t end = cmd.size();
        if (const std::optional<size_t> i = rtk::str::find_if(cmd, rtk::str::is_whitespace)) {
          const sv rest = cmd.substr(*i);
          const sv trimmed = rtk::str::trim_start(rest);
          if (const std::optional<size_t> j =
                  rtk::str::find_if(trimmed, rtk::str::is_whitespace)) {
            end = *i + (rest.size() - trimmed.size()) + *j;
          }
        }
        return cmd.substr(0, end);
      }
      return parts[0];
    }
  }
}

}  // namespace

/// Classify a single (already-split) command.
Classification classify_command(sv cmd) {
  const sv trimmed = rtk::str::trim(cmd);
  if (trimmed.empty()) {
    return Classification::Ignored{};
  }

  // Check ignored
  for (const sv exact : rules::IGNORED_EXACT) {
    if (trimmed == exact) {
      return Classification::Ignored{};
    }
  }
  for (const sv prefix : rules::IGNORED_PREFIXES) {
    if (rtk::str::starts_with(trimmed, prefix)) {
      return Classification::Ignored{};
    }
  }

  // Strip env prefixes (env VAR=val, VAR=val); sudo is left untouched (#146)
  const sv cmd_clean = split_env_prefix(trimmed).second;
  if (cmd_clean.empty()) {
    return Classification::Ignored{};
  }

  // Normalize absolute binary paths: /usr/bin/grep → grep (#485)
  std::string cmd_normalized = detail::strip_absolute_path(cmd_clean);
  // Strip git global options: git -C /tmp status → git status (#163)
  cmd_normalized = detail::strip_git_global_opts(cmd_normalized);
  // Normalize PHP tool paths: vendor/bin/phpunit, bin/phpunit, or composer
  // custom bin-dir → phpunit (so one rule matches every Composer layout).
  cmd_normalized = normalize_php_tool_command(cmd_normalized);
  // Strip golangci-lint global options before `run` so classify/rewrite stays
  // aligned with the runtime wrapper behavior.
  cmd_normalized = detail::strip_golangci_global_opts(cmd_normalized);
  // Strip pnpm global options (-r, --filter, -w) before the subcommand so
  // `pnpm -r install` classifies like `pnpm install` — but only adopt the
  // stripped form when it routes to the `rtk pnpm` rule itself. For the tool
  // rules reachable via `pnpm exec`/`pnpm run` (`pnpm -r exec vitest`,
  // `pnpm -r lint`, …) the rewrite matches the original flag-first text and
  // never fires, so classifying the stripped form there would report a
  // Supported saving the hook can't deliver — misleading `rtk discover` and
  // `rtk session`, which count `Supported` as covered. See #3275.
  const std::string cmd_pnpm_stripped = strip_pnpm_global_opts(cmd_normalized);
  if (cmd_pnpm_stripped != cmd_normalized && matches_pnpm_rule(cmd_pnpm_stripped)) {
    cmd_normalized = cmd_pnpm_stripped;
  }
  // Match on the canonical Cargo command, but emit the original shell text when rewriting.
  cmd_normalized = normalize_cargo_command(cmd_normalized);

  // Exclude cat/head/tail with redirect operators — these are writes, not reads (#315)
  if (rtk::str::starts_with(cmd_normalized, "cat ") ||
      rtk::str::starts_with(cmd_normalized, "head ") ||
      rtk::str::starts_with(cmd_normalized, "tail ")) {
    const std::vector<sv> words = words_of(cmd_normalized);
    bool has_redirect = false;
    for (size_t i = 1; i < words.size(); ++i) {
      const sv t = words[i];
      if (rtk::str::starts_with(t, U'>') || t == "<" || rtk::str::starts_with(t, ">>")) {
        has_redirect = true;
        break;
      }
    }
    if (has_redirect) {
      // `cmd_clean.split_whitespace().next().unwrap_or("cat")`. The guard above left at least
      // one word, so only the `unwrap_or` can never fire; it is kept as Rust has it.
      const sv base = words.empty() ? sv("cat") : words.front();
      return Classification::Unsupported{std::string(base)};
    }
  }

  // Fast check with RegexSet — take the last (most specific) match
  const std::vector<size_t> matches = REGEX_SET().matches(cmd_normalized);
  if (!matches.empty()) {
    const size_t idx = matches.back();
    const RtkRule& rule = rules::RULES[idx];

    // Extract subcommand for savings override and status detection
    const auto savings_and_status = [&]() -> std::pair<double, RtkStatus> {
      const std::optional<rtk::Captures> caps = COMPILED()[idx].captures(cmd_normalized);
      if (!caps.has_value()) return {rule.savings_pct, RtkStatus::Existing};
      const std::optional<rtk::Match> sub = caps->get(1);
      if (!sub.has_value()) return {rule.savings_pct, RtkStatus::Existing};
      // Collapse internal whitespace so a two-word capture ("pm  ls")
      // still matches its single-spaced key in the tables below.
      const std::string subcmd_owned =
          rtk::str::join(rtk::str::split_whitespace(sub->as_str()), " ");
      const sv subcmd = subcmd_owned;
      // Check if this subcommand has a special status
      RtkStatus status = RtkStatus::Existing;
      for (const auto& entry : rule.subcmd_status) {
        if (entry.first == subcmd) {
          status = entry.second;
          break;
        }
      }

      // A passthrough subcommand runs unfiltered, so it cannot save
      // anything. Deriving that from the status keeps the two from
      // drifting: a rule that marks a subcommand passthrough without
      // also zeroing its entry in `subcmd_savings` would otherwise
      // inherit the rule's headline percentage.
      if (status == RtkStatus::Passthrough) {
        return {0.0, status};
      }
      double savings = rule.savings_pct;
      for (const auto& entry : rule.subcmd_savings) {
        if (entry.first == subcmd) {
          savings = entry.second;
          break;
        }
      }
      return {savings, status};
    }();

    return Classification::Supported{rule.rtk_cmd, rule.category, savings_and_status.first,
                                      savings_and_status.second};
  }
  // Extract base command for unsupported
  const sv base = extract_base_command(cmd_normalized);
  if (base.empty()) {
    return Classification::Ignored{};
  }
  return Classification::Unsupported{std::string(base)};
}

/// Quote-aware heredoc detection — `<<` inside quotes is not a heredoc.
bool has_heredoc(sv cmd) {
  for (const ParsedToken& t : rtk::discover::lexer::tokenize(cmd)) {
    if (t.kind == TokenKind::Redirect && rtk::str::starts_with(t.value, "<<")) return true;
  }
  return false;
}

namespace {

/// Peel a leading `php` interpreter wrapper off a Composer-tool invocation
/// (`php vendor/bin/phpunit …` → `vendor/bin/phpunit …`) so the tool path
/// normalizes to its bare name. Only meaningful for the resolved tools, where
/// a `php` prefix is always the interpreter (never `php artisan`/`run-tests.php`).
sv strip_php_wrapper(sv cmd) {
  const std::optional<sv> rest = rtk::str::strip_prefix(cmd, "php ");
  if (!rest.has_value()) return cmd;
  return rtk::str::trim_start(*rest);
}

std::string normalize_php_tool_path(sv path) {
  std::string normalized = rtk::str::replace(rtk::str::trim(path), U'\\', "/");
  while (const std::optional<sv> stripped = rtk::str::strip_prefix(normalized, "./")) {
    normalized = std::string(*stripped);
  }

  if (const std::optional<std::pair<sv, sv>> split = rtk::str::rsplit_once(normalized, U'.')) {
    const sv ext = split->second;
    for (const sv candidate : {"bat", "cmd", "exe", "ps1"}) {
      if (rtk::str::eq_ignore_ascii_case(ext, candidate)) {
        normalized = std::string(split->first);
        break;
      }
    }
  }
  return normalized;
}

bool matches_php_tool_path(sv word, const rtk::Path& bin_dir, sv tool) {
  const std::string normalized_dir = normalize_php_tool_path(bin_dir.to_string_lossy());
  const std::string candidate = fmt::format("{}/{}", normalized_dir, tool);
  return word == candidate || rtk::str::ends_with(word, fmt::format("/{}", candidate));
}

std::optional<sv> normalize_php_tool_word(sv word, const std::vector<rtk::PathBuf>& bin_dirs) {
  const std::string normalized_word = normalize_php_tool_path(word);

  for (const sv tool : PHP_TOOL_NAMES) {
    if (normalized_word == tool) {
      return tool;
    }

    for (const rtk::PathBuf& bin_dir : bin_dirs) {
      if (matches_php_tool_path(normalized_word, bin_dir, tool)) {
        return tool;
      }
    }
  }

  return std::nullopt;
}

}  // namespace

namespace detail {

std::string normalize_php_tool_command_with_dirs(sv cmd, const std::vector<rtk::PathBuf>& bin_dirs) {
  const std::optional<size_t> first_space = rtk::str::find_if(cmd, rtk::str::is_whitespace);
  const sv first_word = first_space.has_value() ? cmd.substr(0, *first_space) : cmd;

  const std::optional<sv> tool = normalize_php_tool_word(first_word, bin_dirs);
  if (!tool.has_value()) {
    return std::string(cmd);
  }

  if (first_space.has_value()) {
    return fmt::format("{}{}", *tool, cmd.substr(*first_space));
  }
  return std::string(*tool);
}

/// Strip git global options before the subcommand (#163).
/// `git -C /tmp status` → `git status`, preserving the rest.
/// Returns the original string unchanged if not a git command.
std::string strip_git_global_opts(sv cmd) {
  // Only applies to commands starting with "git "
  if (!rtk::str::starts_with(cmd, "git ")) {
    return std::string(cmd);
  }
  const sv after_git = cmd.substr(4);  // skip "git "
  const std::string stripped = GIT_GLOBAL_OPT().replace_all(after_git, "");
  return fmt::format("git {}", rtk::str::trim(stripped));
}

/// Normalize absolute binary paths: `/usr/bin/grep -rn foo` → `grep -rn foo` (#485)
/// Only strips if the first word contains a `/` (Unix path).
std::string strip_absolute_path(sv cmd) {
  const std::optional<size_t> first_space = rtk::str::find(cmd, U' ');
  const sv first_word = first_space.has_value() ? cmd.substr(0, *first_space) : cmd;
  if (rtk::str::contains(first_word, "/")) {
    // Extract basename
    const std::vector<sv> parts = rtk::str::rsplit(first_word, U'/');
    const sv basename = parts.empty() ? first_word : parts.front();
    if (basename.empty()) {
      return std::string(cmd);
    }
    if (first_space.has_value()) {
      return fmt::format("{}{}", basename, cmd.substr(*first_space));
    }
    return std::string(basename);
  } else {
    return std::string(cmd);
  }
}

/// golangci-lint's global flag grammar, built from [`golangci_cmd::GLOBAL_FLAGS_CLAIMING_DASH_DASH`]
/// so the flag names live in one place. A value-taking flag also claims a literal `--`:
/// cobra/pflag reads `--config --` as the config path `--`, not as an end-of-options boundary
/// (2.13.1: "can't read viper config: open --").
const rtk::core::arg_tokenizer::Grammar& GOLANGCI_GLOBAL_GRAMMAR() {
  using rtk::core::arg_tokenizer::FlagTable;
  static const std::array<FlagTable, 1> tables = {
      cmds::go::golangci_cmd::GLOBAL_FLAGS_CLAIMING_DASH_DASH};
  static const rtk::core::arg_tokenizer::Grammar grammar =
      rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix, tables);
  return grammar;
}

/// Parse supported golangci-lint invocations with optional global flags before `run`.
///
/// The words come from the shell lexer (quote-aware, so `--config "a path/x.yml"` stays one
/// word) and are then classified by the shared tokenizer under golangci-lint's own global flag
/// grammar; `spans` maps the `run` token back to a byte offset in `cmd`.
///
/// Those words keep their quotes and escapes, so no flag's value is read here -- only the
/// `run` keyword is compared, and the segments are re-sliced out of `cmd` by offset.
std::optional<GolangciRunParts> parse_golangci_run_parts(sv cmd) {
  const auto [words, spans] = rtk::discover::lexer::words_and_spans(cmd);
  if (words.empty()) return std::nullopt;
  const sv binary = words.front();
  if (binary != "golangci-lint" && binary != "golangci") {
    return std::nullopt;
  }

  const std::vector<rtk::core::arg_tokenizer::Token> tokens =
      rtk::core::arg_tokenizer::tokenize_grammar(
          std::span<const sv>(words).subspan(1), GOLANGCI_GLOBAL_GRAMMAR());

  for (const rtk::core::arg_tokenizer::Token& token : tokens) {
    switch (token.kind) {
      case rtk::core::arg_tokenizer::TokenKind::DashDash:
        return std::nullopt;
      // A bare "-" is unrecognized-flag-like rather than a subcommand, matching
      // golangci_cmd::find_subcommand_index.
      case rtk::core::arg_tokenizer::TokenKind::Positional:
        if (token.is_free_positional() && token.text != "-") {
          if (token.text != "run") {
            return std::nullopt;
          }
          // `source_index` indexes `words[1..]`, `spans` indexes `words`. The globals
          // run from the first argument up to `run`, so they come out empty when `run`
          // is itself the first argument.
          if (token.source_index + 1 >= spans.size()) return std::nullopt;
          const size_t run_start = spans[token.source_index + 1];
          if (spans.size() < 2) return std::nullopt;
          const size_t args_start = spans[1];
          return GolangciRunParts{
              rtk::str::trim(rtk::str::get(cmd, args_start, run_start).value_or("")),
              rtk::str::trim(rtk::str::get(cmd, run_start).value_or("")),
          };
        }
        break;
      default:
        break;
    }
  }

  return std::nullopt;
}

/// Strip golangci-lint global options before the `run` subcommand.
/// `golangci-lint --color never run ./...` → `golangci-lint run ./...`
/// Returns the original string unchanged if this is not a supported compact `run` invocation.
std::string strip_golangci_global_opts(sv cmd) {
  const std::optional<GolangciRunParts> parts = parse_golangci_run_parts(cmd);
  if (parts.has_value()) return fmt::format("golangci-lint {}", parts->run_segment);
  return std::string(cmd);
}

}  // namespace detail

namespace {

std::string normalize_php_tool_command(sv cmd) {
  return detail::normalize_php_tool_command_with_dirs(cmd, rtk::core::utils::composer_bin_dirs());
}

std::string normalize_cargo_command(sv cmd) {
  // Bash blanks separate the command name; other whitespace can belong to it.
  // https://www.gnu.org/software/bash/manual/html_node/Definitions.html
  const std::optional<sv> tail = rtk::str::strip_prefix(cmd, "cargo");
  if (tail.has_value() &&
      (rtk::str::starts_with(*tail, U' ') || rtk::str::starts_with(*tail, U'\t'))) {
#ifdef RTK_REGISTRY_HAVE_CARGO_CMD
    const auto [raw_words, starts] = rtk::discover::lexer::words_and_spans(cmd);
    std::vector<std::string> words;
    words.reserve(raw_words.size() > 0 ? raw_words.size() - 1 : 0);
    for (size_t i = 1; i < raw_words.size(); ++i) {
      words.push_back(rtk::discover::lexer::resolve_word_text(raw_words[i]));
    }
    const std::optional<std::pair<cmds::rust::cargo_cmd::CargoCommand, size_t>> parsed =
        cmds::rust::cargo_cmd::CargoCommand::parse(words);
    if (parsed.has_value()) {
      // Preserve the raw suffix so argument-specific exclusions still see its
      // original quoting and spacing after the canonical command name.
      const sv word = raw_words[parsed->second + 1];
      const size_t offset = starts[parsed->second + 1];
      return fmt::format("cargo {}{}", parsed->first.as_str(), cmd.substr(offset + word.size()));
    }
#endif
    // `cmds::rust::cargo_cmd::CargoCommand::parse` has no C++ translation yet, so the
    // canonical-name normalization does not happen: `cargo +stable test` and
    // `cargo --locked test` keep their prefix words here, where Rust rewrites them to
    // `cargo test`. Every other branch of this function is Rust's.
  }
  return std::string(cmd);
}

/// Strip pnpm global options before the subcommand (mirror of `detail::strip_git_global_opts`).
/// `pnpm -r install` → `pnpm install`; `pnpm --filter @app list` → `pnpm list`.
/// Classification only — the rewrite re-emits the ORIGINAL command, so the stripped
/// flags are preserved (e.g. `pnpm -r install` → `rtk pnpm -r install`).
/// Returns the original string unchanged if not a pnpm command.
std::string strip_pnpm_global_opts(sv cmd) {
  // Require a single ASCII space after `pnpm` — the exact boundary the rewrite's
  // `strip_word_prefix` enforces — so classify and rewrite can never diverge on a
  // tab or other whitespace separator (that would resurrect the class of bug
  // #3275 closes: Supported on one side, un-rewritable on the other). Extra
  // spaces are still tolerated via `trim_start` (`pnpm  -r  install`), since
  // `PNPM_GLOBAL_OPT` is `^`-anchored and a leading space would skip the strip.
  if (!rtk::str::starts_with(cmd, "pnpm ")) {
    return std::string(cmd);
  }
  const sv after_pnpm = rtk::str::trim_start(cmd.substr(5));  // skip "pnpm ", then any extra spaces
  const std::string stripped = PNPM_GLOBAL_OPT().replace_all(after_pnpm, "");
  return fmt::format("pnpm {}", rtk::str::trim(stripped));
}

/// True when `cmd` (already normalized) routes to the `rtk pnpm` rule rather than
/// a tool rule reachable through `pnpm exec`/`pnpm run`. Gates the pnpm
/// global-option strip in `classify_command`: adopting the stripped form for a
/// tool rule would diverge from the rewrite, which matches the original
/// flag-first text and never fires there. See #3275.
bool matches_pnpm_rule(sv cmd) {
  const std::vector<size_t> matches = REGEX_SET().matches(cmd);
  if (matches.empty()) return false;
  return rules::RULES[matches.back()].rtk_cmd == "rtk pnpm";
}

/// The variable whose assignment bypasses the rewrite (#345).
constexpr sv RTK_DISABLED_NAME = "RTK_DISABLED";

}  // namespace

/// Whether a word is the `RTK_DISABLED=` assignment or its appending form `RTK_DISABLED+=`.
bool is_rtk_disabled_word(sv word) {
  const std::optional<sv> rest = rtk::str::strip_prefix(word, RTK_DISABLED_NAME);
  return rest.has_value() &&
         (rtk::str::starts_with(*rest, U'=') || rtk::str::starts_with(*rest, "+="));
}

/// Whether one of the words of an env prefix is the `RTK_DISABLED=` assignment, or its
/// appending form `RTK_DISABLED+=`. By words, because the prefix can hold a whole quoted
/// value: `MSG='use RTK_DISABLED=1'` assigns `MSG` and disables nothing.
bool prefix_contains_rtk_disabled(sv prefix_part) {
  for (EnvWords words(prefix_part); auto word = words.next();) {
    if (is_rtk_disabled_word(word->text)) return true;
  }
  return false;
}

/// Split the leading `env` and `NAME=value` assignments off a command, as
/// `(prefix, command)`.
///
/// By words, because a quoted value is one word: `D='# shellcheck disable=SC2034'`
/// is an assignment whole, and the `shellcheck` inside it is not a command. A
/// pattern cannot hold that line — its alternation for the value backtracks into
/// the quotes as soon as the quoted form is not followed by a blank, which is
/// what happens at the end of a line or before a `;`, and the rewrite then edits
/// inside the literal (#3262).
///
/// An assignment with no command behind it is a statement of its own and sets a shell
/// variable, so a line that is nothing but assignments has no prefix: the whole of it comes
/// back as the command. That is the `RTK_DISABLED=1` of `RTK_DISABLED=1 && git status` once the
/// chain has been cut at the `&&`.
///
/// `sudo` is deliberately not stripped. `sudo rtk docker ps` fails at runtime
/// because `rtk` is not on root's `secure_path`, and where it is, it would run
/// rtk as root (#146).
std::pair<sv, sv> split_env_prefix(sv cmd) {
  const sv trimmed = rtk::str::trim(cmd);
  size_t pos = 0;
  for (EnvWords words(trimmed); auto word = words.next();) {
    if (!word->is_assignment()) break;
    // Where the command starts, not where the last assignment ends, so that
    // whoever puts the two back together need not know what separated them.
    pos = word->next;
  }
  if (pos == trimmed.size()) {
    return {sv(""), trimmed};
  }
  return {trimmed.substr(0, pos), rtk::str::trim(trimmed.substr(pos))};
}

/// Strip RTK_DISABLED=X and other env prefixes, returns `(env_prefix, actual_command)`.
std::pair<sv, sv> strip_disabled_prefix(sv cmd) { return split_env_prefix(cmd); }

namespace {

std::pair<sv, sv> strip_trailing_redirects(sv cmd) {
  const std::vector<ParsedToken> tokens = rtk::discover::lexer::tokenize(cmd);
  if (tokens.empty()) {
    return {cmd, sv("")};
  }

  size_t redir_boundary = tokens.size();
  size_t i = tokens.size();
  // Rust's `break` in the arms below leaves the walk; `stop` carries it.
  while (i > 0) {
    i -= 1;
    bool stop = false;
    switch (tokens[i].kind.tag) {
      case TokenKind::Tag::Redirect:
        redir_boundary = i;
        break;
      case TokenKind::Tag::Arg:
        if (i > 0 && tokens[i - 1].kind == TokenKind::Redirect) {
          redir_boundary = i - 1;
          i -= 1;
        } else {
          stop = true;
        }
        break;
      default:
        stop = true;
        break;
    }
    if (stop) break;
  }

  if (redir_boundary >= tokens.size()) {
    return {cmd, sv("")};
  }

  const size_t cut = tokens[redir_boundary].offset;
  const sv cmd_part = rtk::str::trim_end(cmd.substr(0, cut));
  const sv redir_part = cmd.substr(cmd_part.size());
  return {cmd_part, redir_part};
}

}  // namespace

/// Matches a bash line-continuation: a backslash immediately followed by
/// `\n` or `\r\n`, *plus* any horizontal whitespace on the line before AND
/// after the break. This is what bash already collapses to a single space
/// before executing the command — rtk's hook matcher needs to do the same
/// so commands authored across multiple lines still hit the rewrite rules.
/// Consuming the trailing whitespace prevents double spaces in cases like
/// `git diff \<NL>HEAD~1`.
const rtk::Regex& LINE_CONTINUATION_RE() {
  static const rtk::Regex re(R"((?m)[ \t\x0B\x0C]*\\\r?\n[ \t\x0B\x0C]*)");
  return re;
}

const rtk::Regex& BASH_JOIN_RE() {
  static const rtk::Regex re(R"(\\\r?\n)");
  return re;
}

/// Replace every bash line continuation with a single space, mirroring what
/// bash does before dispatching the command. Returns a borrowed `&str` when the
/// input contains no continuations, so the common fast path allocates nothing.
///
/// Rust returns `Cow<'_, str>`; no caller distinguishes the two variants (each only reads the
/// text), so the header hands back a `std::string` — see its comment.
std::string collapse_line_continuations(sv s) {
  return LINE_CONTINUATION_RE().replace_all(s, " ");
}

namespace {

/// Shell keywords that open or close a multi-line construct. A line inside a
/// loop, conditional, case arm, function body, or group is not an independent
/// command, so the whole block passes through untouched.
const std::array<sv, 19> BLOCK_KEYWORDS = {
    "for",   "while", "until", "if",   "then",     "else", "elif",
    "fi",    "do",    "done",  "case", "esac",     "select", "function",
    "coproc", "{",     "}",    "(",    ")",
};

bool is_block_keyword(sv word) {
  for (const sv keyword : BLOCK_KEYWORDS) {
    if (word == keyword) return true;
  }
  return false;
}

/// Byte offset where an unquoted `#` at the start of a word begins a trailing
/// comment, if any. The lexer has no comment state, so the independence checks
/// must ignore comment text themselves: `git log | # keep pipeline` continues
/// the pipeline across the newline even though the line ends in comment text.
std::optional<size_t> comment_start(sv line) {
  rtk::discover::lexer::QuoteScan scan(line);
  while (const auto found = scan.next()) {
    const auto [i, b, in_single, in_double] = *found;
    if (b != static_cast<uint8_t>('#') || in_single || in_double) continue;
    if (i == 0 || rtk::str::is_ascii_whitespace(static_cast<char32_t>(line[i - 1])) ||
        line[i - 1] == '|' || line[i - 1] == '&' || line[i - 1] == ';' || line[i - 1] == '(' ||
        line[i - 1] == ')') {
      return i;
    }
  }
  return std::nullopt;
}

/// Unquoted `(`/`)` or `{`/`}` that don't balance within the line: an array
/// literal (`arr=(one`), function body (`foo() {`), or group spans lines, so
/// the lines around it are not independent commands.
bool line_has_unbalanced_grouping(sv code) {
  int32_t paren = 0;
  int32_t brace = 0;
  rtk::discover::lexer::QuoteScan scan(code);
  while (const auto found = scan.next()) {
    const auto [i, b, in_single, in_double] = *found;
    (void)i;
    if (in_single || in_double) {
      continue;
    }
    switch (static_cast<char>(b)) {
      case '(':
        paren += 1;
        break;
      case ')':
        paren -= 1;
        break;
      case '{':
        brace += 1;
        break;
      case '}':
        brace -= 1;
        break;
      default:
        break;
    }
    if (paren < 0 || brace < 0) {
      return true;
    }
  }
  return paren != 0 || brace != 0;
}

/// Unquoted `[[` / `]]` words that don't balance within the line: bash allows
/// a conditional expression to span lines (`[[ -f a &&` / `-f b ]]`), so the
/// surrounding lines are not independent commands.
bool line_has_unbalanced_test_brackets(sv code) {
  int32_t depth = 0;
  rtk::discover::lexer::QuoteScan scan(code);
  while (const auto found = scan.next()) {
    const auto [i, b, in_single, in_double] = *found;
    if (in_single || in_double || (b != static_cast<uint8_t>('[') &&
                                   b != static_cast<uint8_t>(']'))) {
      continue;
    }
    const bool word_start =
        i == 0 || rtk::str::is_ascii_whitespace(static_cast<char32_t>(code[i - 1]));
    const bool word_end = i + 2 >= code.size() ||
                          rtk::str::is_ascii_whitespace(static_cast<char32_t>(code[i + 2]));
    if (i + 1 < code.size() && static_cast<uint8_t>(code[i + 1]) == b && word_start &&
        word_end) {
      depth += b == static_cast<uint8_t>('[') ? 1 : -1;
      if (depth < 0) {
        return true;
      }
    }
  }
  return depth != 0;
}

bool quotes_balanced(sv cmd) {
  rtk::discover::lexer::QuoteScan scan(cmd);
  while (scan.next().has_value()) {
  }
  return scan.balanced();
}

/// Rust: `enum LineRole { Passive, Independent, ContinuesNext, Unsafe }`.
enum class LineRole {
  Passive,
  Independent,
  ContinuesNext,
  Unsafe,
};

LineRole classify_line(sv line) {
  if (line.empty() || rtk::str::starts_with(line, U'#')) {
    return LineRole::Passive;
  }
  const std::optional<size_t> comment = comment_start(line);
  const sv code = comment.has_value() ? rtk::str::trim_end(line.substr(0, *comment)) : line;
  const std::vector<sv> words = rtk::str::split_whitespace(code);
  const sv first = words.empty() ? sv("") : words.front();
  if (is_block_keyword(first)) {
    return LineRole::Unsafe;
  }
  const std::array<sv, 4> CONTINUATION_OPS = {"&&", "||", "|&", "|"};
  const auto starts_with_op = [&](bool from_end) {
    for (const sv op : CONTINUATION_OPS) {
      if (from_end ? rtk::str::ends_with(code, op) : rtk::str::starts_with(code, op)) return true;
    }
    return false;
  };
  if (starts_with_op(false) || rtk::str::starts_with(code, "((") ||
      rtk::str::ends_with(code, "))") || line_has_unbalanced_grouping(code) ||
      line_has_unbalanced_test_brackets(code)) {
    return LineRole::Unsafe;
  }
  if (starts_with_op(true)) {
    // An operator behind a trailing comment can't be joined textually:
    // the comment-blind tokenizer would read the comment as command words.
    return comment.has_value() ? LineRole::Unsafe : LineRole::ContinuesNext;
  }
  return LineRole::Independent;
}

}  // namespace

namespace {

/// Rewrite each line of a multi-line block independently (issue #1243).
///
/// Split points are the newline tokens the quote-aware lexer emits, so a
/// newline inside a quoted string (e.g. a multi-line commit message) never
/// becomes a boundary. Lines continued by a trailing `&&`/`||`/`|`/`|&` are
/// joined and rewritten as one logical command through the single-line path —
/// joining is not byte-preserving: separators inside a joined unit collapse
/// to single spaces (see `test_blank_line_inside_continuation_joins`);
/// any line [`classify_line`] marks unsafe passes the whole block through.
/// Blank lines and comment lines are preserved verbatim, as is indentation
/// and the original separator bytes (`\n` vs `\r\n`).
///
/// If any newline byte was swallowed by quote state, the block passes through
/// untouched. The lexer has no comment awareness, so an apostrophe in a `#`
/// comment opens quote state and hides the rest of the block — rewriting (or
/// prefixing) such a block would act on lines no permission verdict was
/// computed for. Passthrough hands the original command to the agent's native
/// permission handling instead. Genuine quoted newlines (multi-line commit
/// messages) also land here; forgoing that rewrite is the safe trade.
std::optional<std::string> rewrite_multiline_block(
    sv cmd, const std::vector<ExcludePattern>& excluded,
    const std::vector<std::string>& transparent_prefixes) {
  std::vector<size_t> newline_offsets;
  for (const ParsedToken& t : rtk::discover::lexer::tokenize_with_newlines(cmd)) {
    if (t.kind == TokenKind::Operator && t.value == "\n") {
      newline_offsets.push_back(t.offset);
    }
  }

  if (rtk::discover::lexer::ansi_c_quote_defeats_lexer(cmd)) {
    return std::nullopt;
  }

  // The lexer emits a newline token for each `\n` and for the `\r` of a CRLF
  // pair (CRLF = two tokens), but NOT for a lone `\r` (a bare CR is not a
  // separator). Count exactly that set here, so the parity check flags only
  // newlines the lexer swallowed via quote state — never a lone CR.
  size_t raw_breaks = 0;
  for (size_t i = 0; i < cmd.size(); ++i) {
    if (cmd[i] == '\n' || rtk::discover::lexer::is_crlf_at(cmd, i)) ++raw_breaks;
  }
  if (raw_breaks != newline_offsets.size()) {
    // Every newline swallowed by quote state with quotes balanced at EOF
    // is one logical command (a multi-line commit message), not a hidden
    // extra line; rewrite it whole, as develop always did (#3319 fuzz).
    if (newline_offsets.empty() && quotes_balanced(cmd)) {
      return rewrite_single(cmd, excluded, transparent_prefixes);
    }
    return std::nullopt;
  }

  std::vector<std::pair<size_t, sv>> segments;
  segments.reserve(newline_offsets.size() + 1);
  size_t start = 0;
  for (const size_t off : newline_offsets) {
    segments.emplace_back(start, cmd.substr(start, off - start));
    start = off + 1;
  }
  segments.emplace_back(start, cmd.substr(start));

  std::vector<LineRole> roles;
  roles.reserve(segments.size());
  for (const auto& segment : segments) {
    roles.push_back(classify_line(rtk::str::trim(segment.second)));
  }
  for (const LineRole role : roles) {
    if (role == LineRole::Unsafe) {
      return std::nullopt;
    }
  }

  bool any_changed = false;
  std::string result;
  result.reserve(cmd.size() + 32);
  size_t i = 0;
  while (i < segments.size()) {
    if (i > 0) {
      const size_t off = newline_offsets[i - 1];
      result.append(cmd.substr(off, 1));
    }
    const size_t seg_off = segments[i].first;
    const sv seg = segments[i].second;

    if (roles[i] == LineRole::Passive) {
      result.append(seg);
      i += 1;
      continue;
    }

    size_t end = i;
    while (roles[end] == LineRole::ContinuesNext) {
      size_t next = end + 1;
      while (next < segments.size() && rtk::str::trim(segments[next].second).empty()) {
        next += 1;
      }
      if (next >= segments.size()) {
        break;
      }
      if (roles[next] == LineRole::Passive) {
        // Comment line inside a continuation: the comment-blind
        // tokenizer would join it as command words (#3188 review).
        return std::nullopt;
      }
      end = next;
    }

    // A joined unit is rebuilt through the single-line path: interior
    // newlines and blank lines collapse to single spaces, not preserved.
    const sv unit = [&]() -> sv {
      if (end == i) return seg;
      const size_t last_off = segments[end].first;
      const sv last_seg = segments[end].second;
      return cmd.substr(seg_off, last_off + last_seg.size() - seg_off);
    }();
    const sv line = rtk::str::trim(unit);
    const std::optional<std::string> rewritten =
        rewrite_single(line, excluded, transparent_prefixes);
    if (rewritten.has_value() && *rewritten != line) {
      any_changed = true;
      const sv indent = unit.substr(0, unit.size() - rtk::str::trim_start(unit).size());
      result.append(indent);
      result.append(*rewritten);
      result.append(unit.substr(indent.size() + line.size()));
    } else {
      result.append(unit);
    }
    i = end + 1;
  }

  if (any_changed) return result;
  return std::nullopt;
}

/// Rewrite one logical command line (no unquoted newlines).
std::optional<std::string> rewrite_single(std::string_view trimmed,
                                          const std::vector<ExcludePattern>& excluded,
                                          const std::vector<std::string>& transparent_prefixes) {
  // Simple (non-compound) already-RTK command — return as-is.
  // For compound commands that start with "rtk" (e.g. "rtk git add . && cargo test"),
  // fall through to rewrite_compound so the remaining segments get rewritten.
  const bool has_compound = rtk::str::contains(trimmed, "&&") ||
                            rtk::str::contains(trimmed, "||") ||
                            rtk::str::contains(trimmed, U';') ||
                            rtk::str::contains(trimmed, U'|') || rtk::str::contains(trimmed, " & ");
  if (!has_compound && (rtk::str::starts_with(trimmed, "rtk ") || trimmed == "rtk")) {
    return std::string(trimmed);
  }

  return rewrite_compound(trimmed, excluded, transparent_prefixes, 0);
}

/// Segment of a pipeline: `analyze_pipeline`'s view of one `a | b | c` run. Rust's own
/// `PipelineAnalysis` is declared in the header's `detail` namespace (the module's test module
/// reads every field), so the analysis type is `detail::PipelineAnalysis` throughout.

/// Whether a pipe consumer leaves the producer's text intact: one of
/// [`SAFE_PIPE_CONSUMERS`], reading the arguments `shell_split` gives it, with no flag that
/// changes what it does.
bool arg_matches_unsafe_flag(const detail::SafePipeConsumer& consumer, sv arg) {
  if (const std::optional<sv> rest = rtk::str::strip_prefix(arg, "--")) {
    const std::optional<std::pair<sv, sv>> split = rtk::str::split_once(*rest, U'=');
    const sv name = split.has_value() ? split->first : *rest;
    if (name.empty()) return false;
    for (const sv flag : consumer.unsafe_flags) {
      const std::optional<sv> full = rtk::str::strip_prefix(flag, "--");
      if (full.has_value() && rtk::str::starts_with(*full, name)) return true;
    }
    return false;
  }
  const std::optional<sv> rest = rtk::str::strip_prefix(arg, U'-');
  if (!rest.has_value()) return false;
  for (const char32_t c : rtk::str::chars(*rest)) {
    for (const char32_t flag_char : consumer.unsafe_flag_chars) {
      if (c == flag_char) return true;
    }
  }
  return false;
}

bool is_safe_pipe_consumer(sv stage) {
  const std::vector<std::string> words = rtk::discover::lexer::shell_split(stage);
  if (words.empty()) return false;
  const std::string& head = words.front();
  const detail::SafePipeConsumer* consumer = nullptr;
  for (const detail::SafePipeConsumer& candidate : detail::SAFE_PIPE_CONSUMERS) {
    if (candidate.name == head) {
      consumer = &candidate;
      break;
    }
  }
  if (consumer == nullptr) return false;
  for (size_t i = 1; i < words.size(); ++i) {
    if (arg_matches_unsafe_flag(*consumer, words[i])) return false;
  }
  return true;
}

}  // namespace

namespace detail {

PipelineAnalysis analyze_pipeline(std::string_view cmd,
                                  const std::vector<rtk::discover::lexer::ParsedToken>& tokens,
                                  size_t segment_start, size_t first_pipe_offset) {
  std::optional<size_t> next_clause_offset;
  for (const ParsedToken& token : tokens) {
    if (token.offset > first_pipe_offset &&
        (token.kind == TokenKind::Operator ||
         (token.kind == TokenKind::Shellism && token.value == "&"))) {
      next_clause_offset = token.offset;
      break;
    }
  }
  const size_t end_offset = next_clause_offset.value_or(cmd.size());

  size_t stage_start = segment_start;
  std::optional<size_t> final_stage_start;
  bool has_supported_structure = true;
  bool consumers_all_safe = true;

  for (size_t i = 0; i < tokens.size(); ++i) {
    const ParsedToken& token = tokens[i];
    if (token.offset >= end_offset) {
      break;
    }
    if (token.offset < first_pipe_offset) {
      continue;
    }
    if (token.kind == TokenKind::Redirect) {
      if (rtk::discover::lexer::redirect_has_file_target(tokens, i)) {
        consumers_all_safe = false;
      }
      continue;
    }
    if (!token.kind.is_pipe()) {
      continue;
    }
    const PipeKind kind = token.kind.pipe_kind;

    if (rtk::str::trim(cmd.substr(stage_start, token.offset - stage_start)).empty() ||
        kind == PipeKind::StdoutAndStderr) {
      has_supported_structure = false;
    }
    if (token.offset > first_pipe_offset &&
        !is_safe_pipe_consumer(rtk::str::trim(cmd.substr(stage_start, token.offset - stage_start)))) {
      consumers_all_safe = false;
    }

    stage_start = token.offset + token.value.size();
    final_stage_start = stage_start;
  }

  if (rtk::str::trim(cmd.substr(stage_start, end_offset - stage_start)).empty()) {
    has_supported_structure = false;
  } else if (!is_safe_pipe_consumer(rtk::str::trim(cmd.substr(stage_start, end_offset - stage_start)))) {
    consumers_all_safe = false;
  }

  return PipelineAnalysis{
      end_offset,
      next_clause_offset,
      has_supported_structure ? final_stage_start : std::optional<size_t>(),
      has_supported_structure && consumers_all_safe,
  };
}

}  // namespace detail

namespace {

std::optional<std::string> rewrite_pipeline_stage(std::string_view cmd, size_t stage_start,
                                                  size_t stage_end, RewriteContext context,
                                                  const std::vector<ExcludePattern>& excluded,
                                                  const std::vector<std::string>& transparent_prefixes,
                                                  size_t shell_wrapper_depth) {
  const sv stage = rtk::str::trim(cmd.substr(stage_start, stage_end - stage_start));

  const std::optional<std::string> rewritten =
      rewrite_segment_inner(stage, excluded, transparent_prefixes, context, 0, shell_wrapper_depth);
  if (rewritten.has_value() && *rewritten != stage) return rewritten;
  return std::nullopt;
}

std::optional<std::string> rewrite_pipeline_final_stage(
    std::string_view cmd, size_t segment_start, const detail::PipelineAnalysis& analysis,
    const std::vector<ExcludePattern>& excluded,
    const std::vector<std::string>& transparent_prefixes, size_t shell_wrapper_depth) {
  if (!analysis.final_stage_start.has_value()) return std::nullopt;
  const size_t final_stage_start = *analysis.final_stage_start;

  const std::optional<std::string> rewritten = rewrite_pipeline_stage(
      cmd, final_stage_start, analysis.end_offset, RewriteContext::PipelineFinal, excluded,
      transparent_prefixes, shell_wrapper_depth);
  if (!rewritten.has_value()) return std::nullopt;
  // The earlier stages and the `|` between them are the author's text,
  // not this rewrite's to respace. The gap after the `|` sits inside the
  // final stage's own range, which the rewrite returns trimmed.
  const sv head = cmd.substr(segment_start, final_stage_start - segment_start);
  const sv stage = cmd.substr(final_stage_start, analysis.end_offset - final_stage_start);
  const sv lead = stage.substr(0, stage.size() - rtk::str::trim_start(stage).size());
  return fmt::format("{}{}{}", rtk::str::trim_start(head), lead, *rewritten);
}

// #3171
std::optional<std::string> rewrite_pipeline_producer(
    std::string_view cmd, size_t segment_start, size_t first_pipe_offset,
    const detail::PipelineAnalysis& analysis, const std::vector<ExcludePattern>& excluded,
    const std::vector<std::string>& transparent_prefixes, size_t shell_wrapper_depth) {
  if (!analysis.all_consumers_safe) {
    return std::nullopt;
  }

  const std::optional<std::string> rewritten = rewrite_pipeline_stage(
      cmd, segment_start, first_pipe_offset, RewriteContext::PipelineProducer, excluded,
      transparent_prefixes, shell_wrapper_depth);
  if (!rewritten.has_value()) return std::nullopt;
  // The gap between the producer and the `|` sits in neither piece:
  // the rewrite is trimmed and the tail starts at the pipe itself.
  const sv producer = cmd.substr(segment_start, first_pipe_offset - segment_start);
  const sv gap = producer.substr(rtk::str::trim_end(producer).size());
  const sv tail = cmd.substr(first_pipe_offset, analysis.end_offset - first_pipe_offset);
  return fmt::format("{}{}{}", *rewritten, gap, rtk::str::trim_end(tail));
}

/// Rewrite a compound command (with `&&`, `||`, `;`, `|`) by rewriting each
/// segment. Standalone `(`/`)` isn't a segment boundary, and redirects are
/// preserved verbatim rather than truncated.
/// Rewrite the command occupying `cmd[start..end]`, keeping the whitespace
/// that surrounds it inside that range.
///
/// The rewrite replaces a command, not the text around it. Emitting the gaps
/// from the source rather than rebuilding them is what keeps `echo 1;;esac`
/// and `a  &&  b` intact: an operator's own spacing is nobody's to normalise.
bool emit_segment(std::string& out, std::string_view cmd, size_t start, size_t end,
                  const std::vector<ExcludePattern>& excluded,
                  const std::vector<std::string>& transparent_prefixes,
                  size_t shell_wrapper_depth) {
  const sv raw = cmd.substr(start, end - start);
  const sv trimmed = rtk::str::trim(raw);
  const size_t lead = raw.size() - rtk::str::trim_start(raw).size();

  out.append(raw.substr(0, lead));
  std::optional<std::string> rewritten =
      rewrite_segment(trimmed, excluded, transparent_prefixes, shell_wrapper_depth);
  if (!rewritten.has_value()) rewritten = std::string(trimmed);
  out.append(*rewritten);
  out.append(raw.substr(lead + trimmed.size()));
  return *rewritten != trimmed;
}

std::optional<std::string> rewrite_compound(std::string_view cmd,
                                            const std::vector<ExcludePattern>& excluded,
                                            const std::vector<std::string>& transparent_prefixes,
                                            size_t shell_wrapper_depth) {
  const std::vector<ParsedToken> tokens = rtk::discover::lexer::tokenize(cmd);
  bool has_pipe = false;
  for (const ParsedToken& token : tokens) {
    if (token.kind.is_pipe()) {
      has_pipe = true;
      break;
    }
  }
  bool has_opaque_grouping = false;
  for (const ParsedToken& token : tokens) {
    if (token.kind == TokenKind::Shellism &&
        (token.value == "(" || token.value == ")" || token.value == "{" || token.value == "}")) {
      has_opaque_grouping = true;
      break;
    }
  }
  if (has_pipe && has_opaque_grouping) {
    return std::nullopt;
  }

  std::string result;
  result.reserve(cmd.size() + 32);
  bool any_changed = false;
  size_t seg_start = 0;

  for (const ParsedToken& tok : tokens) {
    if (tok.offset < seg_start) {
      continue;
    }
    if (tok.kind == TokenKind::Operator) {
      any_changed |= emit_segment(result, cmd, seg_start, tok.offset, excluded,
                                  transparent_prefixes, shell_wrapper_depth);
      seg_start = tok.offset + tok.value.size();
      result.append(cmd.substr(tok.offset, seg_start - tok.offset));
    } else if (tok.kind.is_pipe()) {
      const detail::PipelineAnalysis analysis =
          detail::analyze_pipeline(cmd, tokens, seg_start, tok.offset);
      // The pipeline rewriters work on trimmed text, so the gap on
      // either side is emitted here rather than rebuilt by them.
      const sv raw_pipeline = cmd.substr(seg_start, analysis.end_offset - seg_start);
      const size_t lead = raw_pipeline.size() - rtk::str::trim_start(raw_pipeline).size();
      const sv pipeline = rtk::str::trim(raw_pipeline);
      result.append(raw_pipeline.substr(0, lead));
      std::optional<std::string> rewritten_pipeline = rewrite_pipeline_final_stage(
          cmd, seg_start, analysis, excluded, transparent_prefixes, shell_wrapper_depth);
      if (!rewritten_pipeline.has_value()) {
        rewritten_pipeline = rewrite_pipeline_producer(cmd, seg_start, tok.offset, analysis,
                                                       excluded, transparent_prefixes,
                                                       shell_wrapper_depth);
      }

      if (rewritten_pipeline.has_value()) {
        any_changed = true;
        result.append(*rewritten_pipeline);
      } else {
        result.append(pipeline);
      }
      result.append(raw_pipeline.substr(lead + pipeline.size()));

      if (analysis.next_clause_offset.has_value()) {
        seg_start = *analysis.next_clause_offset;
        continue;
      } else {
        if (any_changed) return result;
        return std::nullopt;
      }
    } else if (tok.kind == TokenKind::Shellism && tok.value == "&") {
      any_changed |= emit_segment(result, cmd, seg_start, tok.offset, excluded,
                                  transparent_prefixes, shell_wrapper_depth);
      seg_start = tok.offset + tok.value.size();
      result.append(cmd.substr(tok.offset, seg_start - tok.offset));
    }
  }

  any_changed |= emit_segment(result, cmd, seg_start, cmd.size(), excluded, transparent_prefixes,
                              shell_wrapper_depth);

  if (any_changed) return result;
  return std::nullopt;
}

std::optional<std::string> rewrite_line_range(sv cmd) {
  for (const rtk::Regex* re : {&HEAD_N(), &HEAD_LINES(), &HEAD_N_SPACE(), &HEAD_LINES_SPACE()}) {
    if (const std::optional<rtk::Captures> caps = re->captures(cmd)) {
      const std::optional<rtk::Match> n = caps->get(1);
      if (!n.has_value()) return std::nullopt;
      const std::optional<rtk::Match> file = caps->get(2);
      if (!file.has_value()) return std::nullopt;
      if (is_single_file_operand(file->as_str())) {
        return fmt::format("rtk read {} --head-lines {}", file->as_str(), n->as_str());
      }
      return std::nullopt;
    }
  }
  if (const std::optional<rtk::Captures> caps = HEAD_BARE().captures(cmd)) {
    const std::optional<rtk::Match> file = caps->get(1);
    if (!file.has_value()) return std::nullopt;
    if (is_single_file_operand(file->as_str())) {
      return fmt::format("rtk read {} --head-lines 10", file->as_str());
    }
  }
  if (rtk::str::starts_with(cmd, "head")) {
    return std::nullopt;
  }
  for (const rtk::Regex* re : {&TAIL_N(), &TAIL_N_SPACE(), &TAIL_LINES_EQ(), &TAIL_LINES_SPACE()}) {
    if (const std::optional<rtk::Captures> caps = re->captures(cmd)) {
      const std::optional<rtk::Match> n = caps->get(1);
      if (!n.has_value()) return std::nullopt;
      const std::optional<rtk::Match> file = caps->get(2);
      if (!file.has_value()) return std::nullopt;
      if (is_single_file_operand(file->as_str())) {
        return fmt::format("rtk read {} --tail-lines {}", file->as_str(), n->as_str());
      }
      return std::nullopt;
    }
  }
  return std::nullopt;
}

/// Strip a command prefix with word-boundary check.
/// Returns the remainder of the command after the prefix, or `None` if no match.
std::optional<sv> strip_word_prefix(std::string_view cmd, std::string_view prefix) {
  if (cmd == prefix) {
    return sv("");
  } else if (cmd.size() > prefix.size() && rtk::str::starts_with(cmd, prefix) &&
             static_cast<uint8_t>(cmd[prefix.size()]) == static_cast<uint8_t>(' ')) {
    return rtk::str::trim_start(cmd.substr(prefix.size() + 1));
  } else {
    return std::nullopt;
  }
}

/// `cmd.split_once(char::is_whitespace)`: the text before the first whitespace char and the
/// text after it.
std::optional<std::pair<sv, sv>> split_once_whitespace(std::string_view cmd) {
  const std::optional<size_t> pos = rtk::str::find_if(cmd, rtk::str::is_whitespace);
  if (!pos.has_value()) return std::nullopt;
  const size_t char_len = rtk::str::decode_at(cmd, *pos).second;
  return std::pair<sv, sv>{cmd.substr(0, *pos), cmd.substr(*pos + char_len)};
}

/// The whitespace `strip_word_prefix` skipped between `prefix` and `rest`.
///
/// It trims the remainder so the inner command can be matched, and rejoining
/// with a single space would respace text the author wrote: `uv run  ls` is
/// one gap, not one space.
sv prefix_gap(std::string_view cmd, std::string_view prefix, std::string_view rest) {
  return cmd.substr(prefix.size(), cmd.size() - rest.size() - prefix.size());
}

/// Every built-in transparent wrapper, paired with whether it may fall through.
/// Derived from the two lists above so they cannot drift apart.
std::vector<std::pair<sv, bool>> builtin_transparent_prefixes() {
  std::vector<std::pair<sv, bool>> out;
  out.reserve(detail::ROUTABLE_WRAPPER_PREFIXES.size() + detail::SHELL_KEYWORD_PREFIXES.size());
  for (const sv prefix : detail::ROUTABLE_WRAPPER_PREFIXES) out.emplace_back(prefix, true);
  for (const sv prefix : detail::SHELL_KEYWORD_PREFIXES) out.emplace_back(prefix, false);
  return out;
}

/// A wrapper's script may be rewritten, but a script inside that script may not.
constexpr size_t MAX_SHELL_WRAPPER_DEPTH = 1;

sv command_basename(sv command) {
  const std::vector<sv> parts = rtk::str::rsplit(command, U'/');
  return parts.empty() ? command : parts.front();
}

std::optional<const ParsedToken*> arg_token(const std::vector<ParsedToken>& tokens, size_t idx) {
  if (idx >= tokens.size()) return std::nullopt;
  if (!(tokens[idx].kind == TokenKind::Arg)) return std::nullopt;
  return &tokens[idx];
}

bool is_numeric_option(sv arg) {
  std::optional<sv> digits = rtk::str::strip_prefix(arg, U'-');
  if (!digits.has_value()) digits = rtk::str::strip_prefix(arg, U'+');
  if (!digits.has_value()) return false;
  if (digits->empty()) return false;
  for (const char32_t c : rtk::str::chars(*digits)) {
    if (!rtk::str::is_ascii_digit(c)) return false;
  }
  return true;
}

bool takes_attached_value(const detail::ProcessWrapper& wrapper, sv arg) {
  if (const std::optional<std::pair<sv, sv>> split = rtk::str::split_once(arg, U'=')) {
    for (const sv opt : wrapper.value_opts) {
      if (opt == split->first) return true;
    }
    return false;
  }
  for (const sv opt : wrapper.attached_opts) {
    if (arg.size() > opt.size() && rtk::str::starts_with(arg, opt)) return true;
  }
  return false;
}

std::optional<const ParsedToken*> wrapper_inner_command(const detail::ProcessWrapper& wrapper,
                                                        const std::vector<ParsedToken>& tokens) {
  size_t idx = 1;
  bool options_done = false;
  size_t positionals = wrapper.positionals;

  while (true) {
    const std::optional<const ParsedToken*> token = arg_token(tokens, idx);
    if (!token.has_value()) return std::nullopt;
    const sv arg = (*token)->value;

    if (!options_done && arg == "--") {
      options_done = true;
      idx += 1;
      continue;
    }
    if (!options_done && wrapper.numeric_opts && is_numeric_option(arg)) {
      idx += 1;
      continue;
    }
    if (!options_done && rtk::str::starts_with(arg, U'-') && arg != "-") {
      bool is_flag_opt = false;
      for (const sv flag : wrapper.flag_opts) {
        if (flag == arg) {
          is_flag_opt = true;
          break;
        }
      }
      if (is_flag_opt || takes_attached_value(wrapper, arg)) {
        idx += 1;
        continue;
      }
      bool is_value_opt = false;
      for (const sv value_opt : wrapper.value_opts) {
        if (value_opt == arg) {
          is_value_opt = true;
          break;
        }
      }
      if (is_value_opt) {
        if (!arg_token(tokens, idx + 1).has_value()) return std::nullopt;
        idx += 2;
        continue;
      }
      return std::nullopt;
    }
    if (positionals > 0) {
      positionals -= 1;
      idx += 1;
      continue;
    }
    return *token;
  }
}

size_t inner_index(const std::vector<ParsedToken>& tokens, const ParsedToken* inner) {
  for (size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i].offset == inner->offset) return i;
  }
  return tokens.size();
}

/// Peel one wrapper from any of `tables` off the front of `cmd`, giving
/// `(wrapper text, wrapped command)`; `cmd` is tokenized once.
///
/// Rust: `fn strip_wrapper_prefix_from_any<'a>(tables: &[&[ProcessWrapper]], cmd: &'a str)`.
/// The only caller passes `&[PROCESS_WRAPPERS]`, so the table list is spelled as one span of
/// spans here.
std::optional<std::pair<sv, sv>> strip_wrapper_prefix_from_any(
    const std::vector<std::span<const detail::ProcessWrapper>>& tables, std::string_view cmd) {
  const std::vector<ParsedToken> tokens = rtk::discover::lexer::tokenize(cmd);
  if (tokens.empty()) return std::nullopt;
  if (!(tokens.front().kind == TokenKind::Arg)) {
    return std::nullopt;
  }
  const sv basename = command_basename(tokens.front().value);
  const detail::ProcessWrapper* wrapper = nullptr;
  for (const auto& table : tables) {
    for (const detail::ProcessWrapper& candidate : table) {
      if (candidate.name == basename) {
        wrapper = &candidate;
        break;
      }
    }
    if (wrapper != nullptr) break;
  }
  if (wrapper == nullptr) return std::nullopt;
  const std::optional<const ParsedToken*> inner_opt = wrapper_inner_command(*wrapper, tokens);
  if (!inner_opt.has_value()) return std::nullopt;
  const ParsedToken* inner = *inner_opt;
  const size_t inner_idx = inner_index(tokens, inner);
  for (size_t i = 0; i < inner_idx; ++i) {
    if (tokens[i].value == "rtk") {
      return std::nullopt;
    }
  }
  const sv prefix = rtk::str::trim_end(cmd.substr(0, inner->offset));
  const sv rest = rtk::str::trim_start(cmd.substr(inner->offset));
  if (prefix.empty() || rest.empty()) {
    return std::nullopt;
  }
  return std::pair<sv, sv>{prefix, rest};
}

std::optional<std::pair<sv, sv>> strip_process_wrapper_prefix(std::string_view cmd) {
  const std::vector<std::span<const detail::ProcessWrapper>> tables = {detail::PROCESS_WRAPPERS};
  return strip_wrapper_prefix_from_any(tables, cmd);
}

/// True when `cmd` is a `git ls-tree` whose arguments rtk folds, using the classifier's
/// git global-option pattern.
bool git_ls_tree_folds(sv cmd) {
  const std::optional<std::pair<sv, sv>> split = split_once_whitespace(cmd);
  if (!split.has_value()) {
    return false;
  }
  const sv args = split->second;
  const std::string normalized = GIT_GLOBAL_OPT().replace_all(rtk::str::trim_start(args), "");
  const std::vector<std::string> words = rtk::discover::lexer::shell_split(normalized);
  if (words.empty() || words.front() != "ls-tree") {
    return false;
  }
#ifdef RTK_REGISTRY_HAVE_GIT_CMD
  const std::vector<std::string> ls_tree_args(words.begin() + 1, words.end());
  return rtk::cmds::git::git_cmd::ls_tree_folds(ls_tree_args);
#else
  // `cmds::git::git_cmd::ls_tree_folds` has no C++ translation yet. Rust asks it which
  // `git ls-tree` argument lists rtk folds into one line per directory run; with no answer
  // available the predicate reports "not folded", which is the permissive side: a producer
  // stage that Rust would leave raw may be rewritten here.
  return false;
#endif
}

/// A folded file list (`-l`/`-L`/`--files`) carries its shared prefix in a header line, so a
/// display consumer that keeps only some lines (`tail`) would return tails with no prefix.
/// A folded `git ls-tree` path list puts many paths on one line, so `head -5` or `cat` would
/// no longer see git's lines either.
bool producer_output_is_line_faithful(sv rtk_cmd, sv cmd) {
#ifdef RTK_REGISTRY_HAVE_SEARCH
  rtk::cmds::system::search::Engine engine;
  if (rtk_cmd == "rtk grep") {
    engine = rtk::cmds::system::search::Engine::Grep;
  } else if (rtk_cmd == "rtk rg") {
    engine = rtk::cmds::system::search::Engine::Rg;
  } else if (rtk_cmd == "rtk git") {
    return !git_ls_tree_folds(cmd);
  } else {
    return true;
  }
  std::vector<std::string> args;
  const std::vector<std::string> words = rtk::discover::lexer::shell_split(cmd);
  for (size_t i = 1; i < words.size(); ++i) args.push_back(words[i]);
  return !rtk::cmds::system::search::is_bare_file_list(engine, args);
#else
  // `cmds::system::search::{Engine, is_bare_file_list}` has no C++ translation yet, so the
  // `rtk grep`/`rtk rg` branch cannot answer. The `rtk git` case below does not need it and
  // stays exact.
  if (rtk_cmd == "rtk git") {
    return !git_ls_tree_folds(cmd);
  }
  if (rtk_cmd == "rtk grep" || rtk_cmd == "rtk rg") {
    // Rust returns `!is_bare_file_list(engine, &args)`. `is_bare_file_list` is false for
    // every invocation, so this answers `true`: a bare file list that Rust keeps raw may be
    // rewritten here.
    return true;
  }
  return true;
#endif
}

}  // namespace

namespace detail {

/// Checks whether grep or rg reads patterns from a file.
bool search_uses_pattern_file(sv cmd) {
  const std::vector<std::string> words = rtk::discover::lexer::shell_split(cmd);
  for (size_t i = 1; i < words.size(); ++i) {
    const std::string& arg = words[i];
    if (arg == "--") break;
    if (arg == "--file" || rtk::str::starts_with(arg, "--file=")) return true;
    const std::optional<sv> flags = rtk::str::strip_prefix(arg, U'-');
    if (flags.has_value() && !rtk::str::starts_with(*flags, U'-') &&
        rtk::str::contains(*flags, U'f')) {
      return true;
    }
  }
  return false;
}

}  // namespace detail

namespace {

bool pipeline_command_is_safe(sv rtk_cmd, sv cmd) {
  const bool matched = rtk_cmd == "rtk grep" || rtk_cmd == "rtk rg";
  return !matched || !detail::search_uses_pattern_file(cmd);
}

std::optional<std::string> rewrite_shell_wrapper(std::string_view command,
                                                 const std::vector<ExcludePattern>& excluded,
                                                 const std::vector<std::string>& transparent_prefixes,
                                                 size_t shell_wrapper_depth) {
  const std::optional<rtk::discover::shell_wrapper::ShellWrapper> wrapper =
      rtk::discover::shell_wrapper::parse_shell_wrapper(command);
  if (!wrapper.has_value()) return std::nullopt;
  const std::optional<sv> script_opt = wrapper->script(command);
  if (!script_opt.has_value()) return std::nullopt;
  const sv script = *script_opt;
  if (rtk::str::contains(script, U'\n') || rtk::str::contains(script, U'\r') ||
      has_heredoc(script) || rtk::str::contains(script, "$((") ||
      // The wrapper names the shell, so the script is checked under that
      // shell's grammar: fish's `(cmd)` substitution and `and`/`or`/`end`
      // control flow defer here, where bash's subshells and keywords do not.
      rtk::discover::lexer::contains_unattestable_construct_in(script, wrapper->dialect())) {
    return std::nullopt;
  }

  const std::optional<std::string> rewritten =
      rewrite_compound(script, excluded, transparent_prefixes, shell_wrapper_depth + 1);
  if (!rewritten.has_value()) return std::nullopt;
  return wrapper->replace_script(command, *rewritten);
}

bool is_excluded(std::string_view cmd, const std::vector<ExcludePattern>& excluded) {
  for (const ExcludePattern& pattern : excluded) {
    if (const auto* re = std::get_if<ExcludePattern::Regex>(&pattern.value)) {
      if (re->value.is_match(cmd)) return true;
    } else if (const auto* prefix = std::get_if<ExcludePattern::Prefix>(&pattern.value)) {
      if (rtk::str::starts_with(cmd, prefix->value)) return true;
    }
  }
  return false;
}

/// Whether `cmd` is a quoted shell wrapper whose script runs a command the
/// user opted out of, through an `RTK_DISABLED=` prefix or `exclude_commands`.
/// A routable wrapper must not fall through to its own filter then, since that
/// filter would see the opted-out command's output anyway. Nested quoted
/// shells are inspected too, up to `MAX_PREFIX_DEPTH`. Refs: #4704.
bool shell_wrapper_script_opts_out(std::string_view cmd,
                                   const std::vector<ExcludePattern>& excluded, size_t depth) {
  if (depth >= detail::MAX_PREFIX_DEPTH) {
    return false;
  }
  const std::optional<rtk::discover::shell_wrapper::ShellWrapper> wrapper =
      rtk::discover::shell_wrapper::parse_shell_wrapper(cmd);
  if (!wrapper.has_value()) {
    return false;
  }
  const std::optional<sv> script_opt = wrapper->script(cmd);
  if (!script_opt.has_value()) {
    return false;
  }
  for (const sv raw_seg : rtk::discover::lexer::split_on_operators(*script_opt, false)) {
    sv seg = raw_seg;
    while (true) {
      const std::pair<sv, sv> env_split = strip_disabled_prefix(seg);
      const sv env_prefix = env_split.first;
      const sv rest = env_split.second;
      if (prefix_contains_rtk_disabled(env_prefix) || is_excluded(rest, excluded)) {
        return true;
      }
      const std::optional<std::pair<sv, sv>> wrapped = strip_process_wrapper_prefix(rest);
      if (wrapped.has_value()) {
        seg = wrapped->second;
        continue;
      }
      if (shell_wrapper_script_opts_out(rest, excluded, depth + 1)) return true;
      break;
    }
  }
  return false;
}

/// The tool-name portion of a matched rewrite prefix: the shortest token-suffix of
/// `prefix` that is itself a rewrite prefix of the same rule. That peels the wrapper
/// (`npx`, `pnpm exec`, `python3 -m`, `bundle exec`) while keeping a subcommand the
/// rule treats as part of the tool, so `golangci-lint run` and `next build` survive
/// intact instead of collapsing to `run` and `build`.
sv tool_portion(sv prefix, const RtkRule& rule) {
  sv best = prefix;
  sv rest = prefix;
  while (const std::optional<size_t> pos = rtk::str::find(rest, U' ')) {
    rest = rest.substr(*pos + 1);
    for (const sv candidate : rule.rewrite_prefixes) {
      if (candidate == rest) {
        best = rest;
        break;
      }
    }
  }
  return best;
}

/// Rewrite a command into the spelling `exclude_commands` is written against.
///
/// An entry names a tool, but the command may spell it with a wrapper
/// (`npx playwright test`), an interpreter (`python3 -m pytest tests/`) or a path
/// (`vendor/bin/phpunit tests/`). Peeling that spelling down to the tool lets one entry
/// cover every form. The arguments are kept, so an anchored pattern still means what it
/// says: `"^ls$"` excludes a bare `ls` without swallowing `ls -la`.
/// Canonical `<tool> <args>` form of a Composer-resolved PHP tool invocation, peeling
/// the `php` wrapper and its ini flags, a leading `./`, and a vendor/composer bin dir.
/// `None` when `rtk_cmd` is not one of those tools.
///
/// `normalize_php_tool_command` only strips `./` for paths that resolve to a Composer
/// tool, so a plain `./bin/<tool>` would otherwise survive and miss the prefix match.
std::optional<std::string> php_tool_form(sv cmd, sv rtk_cmd) {
  const std::optional<sv> tool = rtk::str::strip_prefix(rtk_cmd, "rtk ");
  if (!tool.has_value()) return std::nullopt;
  bool is_php_tool = false;
  for (const sv name : PHP_TOOL_NAMES) {
    if (name == *tool) {
      is_php_tool = true;
      break;
    }
  }
  if (!is_php_tool) return std::nullopt;
  sv unwrapped = strip_php_wrapper(cmd);
  const std::optional<sv> without_dot = rtk::str::strip_prefix(unwrapped, "./");
  unwrapped = without_dot.value_or(unwrapped);
  return normalize_php_tool_command(unwrapped);
}

std::string tool_form(sv cmd_clean, sv rtk_equivalent) {
  // Same normalization the rewrite path applies, so the exclusion sees the tool
  // whichever way it was spelled — including `php vendor/bin/phpunit`.
  const std::optional<std::string> php_form = php_tool_form(cmd_clean, rtk_equivalent);
  const std::string normalized =
      detail::strip_absolute_path(php_form.value_or(std::string(cmd_clean)));
  if (rtk_equivalent == "rtk cargo") {
    return normalize_cargo_command(normalized);
  }
  for (const RtkRule& rule : rules::RULES) {
    if (rule.rtk_cmd != rtk_equivalent) continue;
    for (const sv prefix : rule.rewrite_prefixes) {
      const std::optional<sv> found = strip_word_prefix(normalized, prefix);
      if (!found.has_value()) continue;
      // No rewrite prefix carries a path outside its first token, and that
      // token is already a basename here, so `tool_portion` needs no strip.
      const sv tool = tool_portion(prefix, rule);
      if (found->empty()) {
        return std::string(tool);
      }
      return fmt::format("{} {}", tool, *found);
    }
    break;
  }
  return normalized;
}

/// Rewrite the command part of a segment (trailing redirects already split
/// off) with `rule`, or `None` when this rule does not rewrite it.
std::optional<std::string> rewrite_command_part(const RtkRule& rule, std::string_view cmd_part) {
  const std::optional<sv> cargo_tail = rtk::str::strip_prefix(cmd_part, "cargo");
  if (rule.rtk_cmd == "rtk cargo" && cargo_tail.has_value() &&
      (rtk::str::starts_with(*cargo_tail, U' ') || rtk::str::starts_with(*cargo_tail, U'\t'))) {
    return fmt::format("rtk {}", cmd_part);
  }
  if (rule.rtk_cmd == "rtk golangci-lint run") {
    const std::optional<detail::GolangciRunParts> parts = detail::parse_golangci_run_parts(cmd_part);
    if (parts.has_value()) {
      const std::string rewritten =
          parts->global_segment.empty()
              ? fmt::format("rtk golangci-lint {}", parts->run_segment)
              : fmt::format("rtk golangci-lint {} {}", parts->global_segment, parts->run_segment);
      return rewritten;
    }
  }

  // #196: gh with --json/--jq/--template produces structured output that
  // rtk gh would corrupt — skip rewrite so the caller gets raw JSON.
  if (rule.rtk_cmd == "rtk gh") {
    const std::string args_lower = rtk::str::to_lowercase(cmd_part);
    if (rtk::str::contains(args_lower, "--json") || rtk::str::contains(args_lower, "--jq") ||
        rtk::str::contains(args_lower, "--template")) {
      return std::nullopt;
    }
  }

  // For the Composer-resolved php tools, normalize the leading invocation
  // (php wrapper + ini flags, ./, vendor/bin, composer bin-dir) exactly as
  // classify_command does, so a small canonical prefix list matches every
  // invocation form instead of enumerating each literal spelling.
  std::string php_normalized;
  sv strip_target = cmd_part;
  if (const std::optional<std::string> normalized = php_tool_form(cmd_part, rule.rtk_cmd)) {
    php_normalized = *normalized;
    strip_target = php_normalized;
  }

  // Try each rewrite prefix (longest first) with word-boundary check
  for (const sv prefix : rule.rewrite_prefixes) {
    const std::optional<sv> found = strip_word_prefix(strip_target, prefix);
    if (found.has_value()) {
      if (found->empty()) {
        return std::string(rule.rtk_cmd);
      }
      return fmt::format("{} {}", rule.rtk_cmd, *found);
    }
  }

  return std::nullopt;
}

std::optional<std::string> rewrite_segment(std::string_view seg,
                                           const std::vector<ExcludePattern>& excluded,
                                           const std::vector<std::string>& transparent_prefixes,
                                           size_t shell_wrapper_depth) {
  return rewrite_segment_inner(seg, excluded, transparent_prefixes, RewriteContext::Normal, 0,
                               shell_wrapper_depth);
}

std::optional<std::string> rewrite_segment_inner(
    std::string_view seg, const std::vector<ExcludePattern>& excluded,
    const std::vector<std::string>& transparent_prefixes, RewriteContext context, size_t depth,
    size_t shell_wrapper_depth) {
  const sv trimmed = rtk::str::trim(seg);
  if (trimmed.empty()) {
    return std::nullopt;
  }

  // Reached at any prefix depth, so a wrapper behind a transparent prefix
  // (`direnv exec . bash -c '…'`) is still seen. `shell_wrapper_depth` is the
  // only recursion bound that matters here.
  if (shell_wrapper_depth < MAX_SHELL_WRAPPER_DEPTH) {
    const std::optional<std::string> rewritten =
        rewrite_shell_wrapper(trimmed, excluded, transparent_prefixes, shell_wrapper_depth);
    if (rewritten.has_value()) return rewritten;
  }

  if (depth >= detail::MAX_PREFIX_DEPTH) {
    return std::nullopt;
  }

  const std::pair<sv, sv> env_split = strip_disabled_prefix(trimmed);
  const sv env_prefix = env_split.first;
  const sv rest_after_env = env_split.second;
  if (!env_prefix.empty()) {
    // #345: RTK_DISABLED=1 in env prefix → skip rewrite entirely
    // #508: warn on stderr so agents learn to stop overusing it. Only when a command
    // follows: `RTK_DISABLED=1; git status` assigns a shell variable, and the command
    // behind the `;` is rewritten.
    if (prefix_contains_rtk_disabled(env_prefix)) {
      rtk::io::eprintln(
          "[rtk] RTK_DISABLED=1 detected — skipping filter for this command. "
          "Remove RTK_DISABLED=1 to restore token savings.");
      return std::nullopt;
    }
    const std::optional<std::string> rewritten = rewrite_segment_inner(
        rest_after_env, excluded, transparent_prefixes, context, depth + 1, shell_wrapper_depth);
    if (!rewritten.has_value()) return std::nullopt;
    return fmt::format("{}{}", env_prefix, *rewritten);
  }

  for (const auto& [prefix, routable] : builtin_transparent_prefixes()) {
    const std::optional<sv> rest = strip_word_prefix(trimmed, prefix);
    if (rest.has_value()) {
      if (rest->empty()) {
        return std::nullopt;
      }
      const std::optional<std::string> rewritten = rewrite_segment_inner(
          *rest, excluded, transparent_prefixes, context, depth + 1, shell_wrapper_depth);
      if (rewritten.has_value()) {
        return fmt::format("{}{}{}", prefix, prefix_gap(trimmed, prefix, *rest), *rewritten);
      }
      // #2768: falling through re-tests the full prefixed string, which is
      // only valid when the wrapper is itself a routable command.
      if (!routable) {
        return std::nullopt;
      }
      // The inner command may have been dropped because it is excluded.
      // Re-testing the wrapped form would route it through the wrapper's
      // own filter, defeating the exclusion.
      if (is_excluded(split_env_prefix(*rest).second, excluded) ||
          shell_wrapper_script_opts_out(*rest, excluded, 0)) {
        return std::nullopt;
      }
      break;
    }
  }

  // #2375
  const std::optional<std::pair<sv, sv>> wrapper = strip_process_wrapper_prefix(trimmed);
  if (wrapper.has_value()) {
    const std::optional<std::string> rewritten =
        rewrite_segment_inner(wrapper->second, excluded, transparent_prefixes, context, depth + 1,
                              shell_wrapper_depth);
    if (!rewritten.has_value()) return std::nullopt;
    return fmt::format("{}{}{}", wrapper->first,
                       prefix_gap(trimmed, wrapper->first, wrapper->second), *rewritten);
  }

  // User-configured wrapper prefixes (e.g. `docker exec mycontainer`). These
  // never fall through: an unmatched inner command drops the rewrite.
  for (const std::string& prefix : transparent_prefixes) {
    const std::optional<sv> rest = strip_word_prefix(trimmed, prefix);
    if (rest.has_value()) {
      if (rest->empty()) {
        return std::nullopt;
      }
      const std::optional<std::string> rewritten =
          rewrite_segment_inner(*rest, excluded, transparent_prefixes, context, depth + 1,
                                shell_wrapper_depth);
      if (!rewritten.has_value()) return std::nullopt;
      return fmt::format("{}{}{}", prefix, prefix_gap(trimmed, prefix, *rest), *rewritten);
    }
  }

  // Strip trailing stderr/stdout redirects before matching (#530)
  // e.g. "git status 2>&1" → match "git status", re-append " 2>&1"
  const std::pair<sv, sv> redirect_split = strip_trailing_redirects(trimmed);
  const sv cmd_part = redirect_split.first;
  const sv redirect_suffix = redirect_split.second;

  // Already RTK — pass through unchanged
  if (rtk::str::starts_with(cmd_part, "rtk ") || cmd_part == "rtk") {
    return std::string(trimmed);
  }

  if (context == RewriteContext::Normal &&
      (rtk::str::starts_with(cmd_part, "head ") || rtk::str::starts_with(cmd_part, "tail "))) {
    // head/tail rewrite to `rtk read`, so honour exclude_commands here too:
    // this branch returns before the checks below. Any env prefix has already
    // been peeled by strip_disabled_prefix above.
    if (is_excluded(cmd_part, excluded)) {
      return std::nullopt;
    }
    const std::optional<std::string> range = rewrite_line_range(cmd_part);
    if (!range.has_value()) return std::nullopt;
    return join_redirect_suffix(*range, redirect_suffix);
  }

  // Most cat flags (-v, -A, -e, -t, -s, -b, --show-all, etc.) have different
  // semantics than rtk read or no equivalent at all. Only `-n` (line numbers)
  // maps correctly to `rtk read -n`. Skip rewrite for any other flag.
  if (const std::optional<sv> cmd_args = rtk::str::strip_prefix(cmd_part, "cat ")) {
    const sv args = rtk::str::trim_start(*cmd_args);
    if (rtk::str::starts_with(args, U'-') && !rtk::str::starts_with(args, "-n ") &&
        !rtk::str::starts_with(args, "-n\t")) {
      return std::nullopt;
    }
  }

  // Use classify_command for correct ignore/prefix handling
  const Classification classification = classify_command(cmd_part);
  sv rtk_equivalent;
  if (const Classification::Supported* supported = classification.supported()) {
    rtk_equivalent = supported->rtk_equivalent;
    const sv cmd_clean = split_env_prefix(cmd_part).second;
    if (!excluded.empty() &&
        (is_excluded(cmd_clean, excluded) ||
         is_excluded(tool_form(cmd_clean, rtk_equivalent), excluded))) {
      return std::nullopt;
    }
  } else if (classification.unsupported() != nullptr) {
    // TOML-only commands: consult the registry so the hook filters them too (#2179).
    if (context != RewriteContext::Normal) {
      return std::nullopt;
    }
    if (rtk::core::toml_filter::toml_disabled()) {
      return std::nullopt;
    }
    const std::string normalized = detail::strip_absolute_path(rtk::str::trim(cmd_part));
    if (is_excluded(normalized, excluded)) {
      return std::nullopt;
    }
    const std::vector<sv> normalized_words = words_of(normalized);
    const sv base = normalized_words.empty() ? sv("") : normalized_words.front();
    if (rtk::core::toml_filter::is_rtk_reserved_command(base)) {
      return std::nullopt;
    }
    if (rtk::core::toml_filter::command_matches_filter(normalized)) {
      return fmt::format("rtk {}{}", cmd_part, redirect_suffix);
    }
    return std::nullopt;
  } else {
    return std::nullopt;
  }

  // Find the matching rule (rtk_cmd values are unique across all rules)
  const RtkRule* rule = nullptr;
  for (const RtkRule& candidate : rules::RULES) {
    if (candidate.rtk_cmd == rtk_equivalent) {
      rule = &candidate;
      break;
    }
  }
  if (rule == nullptr) return std::nullopt;
  if (context == RewriteContext::PipelineFinal &&
      (!rule->pipeline_safety.final_safe() ||
       !pipeline_command_is_safe(rule->rtk_cmd, cmd_part))) {
    return std::nullopt;
  }
  // #3171
  if (context == RewriteContext::PipelineProducer &&
      (!rule->pipeline_safety.producer_safe() ||
       !pipeline_command_is_safe(rule->rtk_cmd, cmd_part) ||
       !producer_output_is_line_faithful(rule->rtk_cmd, cmd_part))) {
    return std::nullopt;
  }

  // The trailing redirect is the shell's, not the tool's: every rewrite of a
  // supported command re-attaches it here, once, exactly as typed.
  const std::optional<std::string> rewritten = rewrite_command_part(*rule, cmd_part);
  if (!rewritten.has_value()) return std::nullopt;
  return fmt::format("{}{}", *rewritten, redirect_suffix);
}

}  // namespace

std::optional<std::string> rewrite_command(std::string_view cmd,
                                           const std::vector<std::string>& excluded,
                                           const std::vector<std::string>& transparent_prefixes) {
  const std::vector<ExcludePattern> compiled = compile_exclude_patterns(excluded);
  const std::vector<std::string> normalized_prefixes =
      normalize_transparent_prefixes(transparent_prefixes);
  return rewrite_command_precompiled(cmd, compiled, normalized_prefixes);
}

/// Returns `None` if the command is unsupported or ignored (hook should pass through).
///
/// Handles compound commands (`&&`, `||`, `;`, `;;`, `;&`, `;;&`) by rewriting each segment independently.
/// For pipelines, preserves intermediate stages and only rewrites a pipeline-safe final stage,
/// then continues rewriting segments after subsequent `&&`/`||`/`;` operators.
/// Also strips user-configured transparent wrapper prefixes
/// (`[hooks].transparent_prefixes` in `config.toml`) before routing.
///
/// A transparent prefix is a wrapper command that doesn't change *what* is
/// being run, only *how* it's run — e.g. `docker exec mycontainer`,
/// `direnv exec .`, `poetry run`, or `bundle exec`. Stripping it lets the inner
/// command match a filter; the prefix is then re-prepended to the rewrite. The
/// built-in [`ROUTABLE_WRAPPER_PREFIXES`] and [`SHELL_KEYWORD_PREFIXES`] are
/// always applied in addition to user-configured prefixes.
///
/// Matching is strict: a configured prefix `"foo bar"` matches a command that
/// starts with `"foo bar "` (or strictly equals `"foo bar"`), not anything
/// else. Matching is literal, not pattern-based: configure the exact concrete
/// prefix you use.
///
/// Core of `rewrite_command`, taking already-compiled exclude patterns and
/// already-normalized transparent prefixes so a caller checking many commands
/// against the same config in a loop can compile once and reuse — instead of
/// recompiling `exclude_commands` regexes on every single call. `rewrite_command`
/// itself is the right entry point for a one-off check (real hook invocations,
/// `rtk rewrite`, tests).
std::optional<std::string> rewrite_command_precompiled(
    std::string_view cmd, const std::vector<ExcludePattern>& compiled,
    const std::vector<std::string>& normalized_prefixes) {
  // Bash joins `\<NL>` with nothing, so `<<` or `$((` can arrive split across
  // a continuation; the space-join below would erase them (#3188 review).
  if (rtk::str::contains(cmd, U'\\')) {
    const std::string joined = BASH_JOIN_RE().replace_all(cmd, "");
    if (has_heredoc(joined) || rtk::str::contains(joined, "$((")) {
      return std::nullopt;
    }
  }

  // Bash line continuations (`\<NL>`, `\<CRLF>`) and the leading whitespace that
  // follows are syntactically equivalent to a single space, but `cmd.trim()` does
  // not unwrap them so a leading backslash-newline used to defeat the whole matcher.
  // Normalize first, then trim. See issue #1564.
  const std::string normalized = collapse_line_continuations(cmd);
  const sv trimmed = rtk::str::trim(normalized);
  if (trimmed.empty()) {
    return std::nullopt;
  }

  if (has_heredoc(trimmed) || rtk::str::contains(trimmed, "$((")) {
    return std::nullopt;
  }

  if (rtk::str::contains(trimmed, U'\n')) {
    return rewrite_multiline_block(trimmed, compiled, normalized_prefixes);
  }

  return rewrite_single(trimmed, compiled, normalized_prefixes);
}


std::vector<ExcludePattern> compile_exclude_patterns(const std::vector<std::string>& patterns) {
  std::vector<ExcludePattern> out;
  out.reserve(patterns.size());
  for (const std::string& pattern : patterns) {
    const sv trimmed = rtk::str::trim(pattern);
    if (trimmed.empty() || trimmed == "^") {
      rtk::io::eprintln("rtk: warning: ignoring trivial exclude_commands pattern '{}'", pattern);
      continue;
    }
    const std::string anchored =
        rtk::str::starts_with(trimmed, U'^')
            ? std::string(trimmed)
            : fmt::format(R"(^{}($|\s))", rtk::regex_escape(trimmed));
    rtk::Result<rtk::Regex> compiled = rtk::Regex::new_(anchored);
    if (compiled.is_ok()) {
      out.push_back(ExcludePattern{ExcludePattern::Regex{std::move(compiled.value())}});
    } else {
      // Rust prints the regex crate's own error (`{e}`); `Regex::new_` carries PCRE2's text.
      rtk::io::eprintln("rtk: warning: invalid exclude_commands pattern '{}': {}", pattern,
                        compiled.error().to_string());
      out.push_back(ExcludePattern{ExcludePattern::Prefix{std::string(trimmed)}});
    }
  }
  return out;
}

std::vector<std::string> normalize_transparent_prefixes(const std::vector<std::string>& prefixes) {
  std::vector<std::string> normalized;
  normalized.reserve(prefixes.size());
  for (const std::string& prefix : prefixes) {
    const sv trimmed = rtk::str::trim(prefix);
    if (trimmed.empty()) continue;
    normalized.emplace_back(trimmed);
  }

  // Match longer wrappers first so `docker exec mycontainer` wins over `docker`.
  // Rust: `normalized.sort_by(|a, b| b.len().cmp(&a.len()).then_with(|| a.cmp(b)))`, then
  // `dedup()` — so this is a stable sort by descending length, then ascending text.
  std::stable_sort(normalized.begin(), normalized.end(),
                   [](const std::string& a, const std::string& b) {
                     if (a.size() != b.size()) return a.size() > b.size();
                     return a < b;
                   });
  normalized.erase(std::unique(normalized.begin(), normalized.end()), normalized.end());
  return normalized;
}

#ifdef RTK_TEST
namespace {

/// `{:?}` of an `f64`, as Rust's `Debug` prints it: the shortest round-tripping form, and,
/// unlike `Display`, with a `.0` on an integral value (`70.0`, not `70`).
std::string debug_f64(double value) {
  const std::string shown = rtk::str::display_f64(value);
  if (std::isnan(value) || std::isinf(value)) return shown;
  if (shown.find('.') == std::string::npos) return shown + ".0";
  return shown;
}

/// `{:?}` of `RtkStatus`: the bare variant name.
std::string debug_status(RtkStatus status) {
  switch (status) {
    case RtkStatus::Existing:
      return "Existing";
    case RtkStatus::Passthrough:
      return "Passthrough";
  }
  return "";
}

}  // namespace

std::string Classification::to_string_debug() const {
  if (const auto* supported = std::get_if<Supported>(&value)) {
    return fmt::format(
        "Supported {{ rtk_equivalent: {}, category: {}, estimated_savings_pct: {}, status: {} }}",
        rtk::str::debug(supported->rtk_equivalent), rtk::str::debug(supported->category),
        debug_f64(supported->estimated_savings_pct), debug_status(supported->status));
  }
  if (const auto* unsupported = std::get_if<Unsupported>(&value)) {
    return fmt::format("Unsupported {{ base_command: {} }}",
                       rtk::str::debug(unsupported->base_command));
  }
  return "Ignored";
}
#endif

}  // namespace rtk::discover::registry
