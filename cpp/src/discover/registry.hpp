// Matches shell commands against known RTK rewrite rules to decide how to handle them.
#pragma once

// A tool's flag grammar lives with its filter, next to the `run` grammar defined as its superset,
// so discover borrows golangci-lint's table from `cmds` rather than moving it into `core`.
// (`cmds/go/golangci_cmd.hpp` is where `GOLANGCI_GLOBAL_GRAMMAR` gets its flags; only the
// `.cpp` names it, so it is included there.)

#include "compat/path.hpp"
#include "compat/regex.hpp"
#include "core/arg_tokenizer.hpp"
#include "discover/lexer.hpp"
#include "discover/rules.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::discover::registry {

// Rust: `enum Classification` — an enum with data, so a `std::variant` of structs named after
// its variants. `Classification::Ignored` is a unit variant, so it becomes the empty struct
// `Ignored` and is written `Classification::Ignored{}`; the other two are built from their
// fields, `Classification::Supported{..}` and `Classification::Unsupported{..}`. A Rust `match`
// on the value becomes `std::get_if` on `value`, through the three accessors below. Each variant
// struct converts to a `Classification` implicitly, so `Classification::Ignored{}` can stand
// wherever a `Classification` is expected, as the Rust variant does.

/// Result of classifying a command.
class Classification {
 public:
  struct Supported {
    std::string_view rtk_equivalent;
    std::string_view category;
    double estimated_savings_pct;
    rtk::discover::rules::RtkStatus status;

    bool operator==(const Supported&) const = default;
  };
  struct Unsupported {
    std::string base_command;

    bool operator==(const Unsupported&) const = default;
  };
  struct Ignored {
    bool operator==(const Ignored&) const = default;
  };

  using Value = std::variant<Supported, Unsupported, Ignored>;

  Classification(Supported v) : value(std::move(v)) {}    // NOLINT: Supported { .. }
  Classification(Unsupported v) : value(std::move(v)) {}  // NOLINT: Unsupported { .. }
  Classification(Ignored v) : value(std::move(v)) {}      // NOLINT: Ignored

  /// `if let Classification::Supported { rtk_equivalent, .. } = ..`
  const Supported* supported() const { return std::get_if<Supported>(&value); }
  const Unsupported* unsupported() const { return std::get_if<Unsupported>(&value); }
  const Ignored* ignored() const { return std::get_if<Ignored>(&value); }

#ifdef RTK_TEST
  /// `format!("{:?}", classification)`: the derive's output — `Supported { rtk_equivalent:
  /// "rtk git", category: "Git", estimated_savings_pct: 70.0, status: Existing }`,
  /// `Unsupported { base_command: "echo hello" }` or `Ignored`. Nothing in production prints
  /// it; the test module's failure messages do, so it lives behind `RTK_TEST`.
  std::string to_string_debug() const;
#endif

  Value value;

  /// `#[derive(PartialEq)]`. A free function rather than a member so that a bare variant
  /// (`Classification::Ignored{}`) converts on either side.
  friend bool operator==(const Classification&, const Classification&) = default;
};

/// Classify a single (already-split) command.
Classification classify_command(std::string_view cmd);

/// Quote-aware heredoc detection — `<<` inside quotes is not a heredoc.
bool has_heredoc(std::string_view cmd);

/// Whether one of the words of an env prefix is the `RTK_DISABLED=` assignment, or its
/// appending form `RTK_DISABLED+=`. By words, because the prefix can hold a whole quoted
/// value: `MSG='use RTK_DISABLED=1'` assigns `MSG` and disables nothing.
bool prefix_contains_rtk_disabled(std::string_view prefix_part);

/// Whether a word is the `RTK_DISABLED=` assignment or its appending form `RTK_DISABLED+=`.
bool is_rtk_disabled_word(std::string_view word);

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
std::pair<std::string_view, std::string_view> split_env_prefix(std::string_view cmd);

/// Strip RTK_DISABLED=X and other env prefixes, returns `(env_prefix, actual_command)`.
std::pair<std::string_view, std::string_view> strip_disabled_prefix(std::string_view cmd);

/// Replace every bash line continuation with a single space, mirroring what
/// bash does before dispatching the command. Returns a borrowed `&str` when the
/// input contains no continuations, so the common fast path allocates nothing.
///
/// Rust's return type is `std::borrow::Cow<'_, str>`; no caller looks at which variant it got
/// (they all only read the text), so it is a `std::string` here.
std::string collapse_line_continuations(std::string_view s);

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
std::optional<std::string> rewrite_command(std::string_view cmd,
                                           const std::vector<std::string>& excluded,
                                           const std::vector<std::string>& transparent_prefixes);

// Defined below, in the Rust file's order: `rewrite_command_precompiled` names it before
// `enum ExcludePattern` spells it out.
struct ExcludePattern;

/// Core of `rewrite_command`, taking already-compiled exclude patterns and
/// already-normalized transparent prefixes so a caller checking many commands
/// against the same config in a loop can compile once and reuse — instead of
/// recompiling `exclude_commands` regexes on every single call. `rewrite_command`
/// itself is the right entry point for a one-off check (real hook invocations,
/// `rtk rewrite`, tests).
std::optional<std::string> rewrite_command_precompiled(
    std::string_view cmd,
    const std::vector<ExcludePattern>& compiled,
    const std::vector<std::string>& normalized_prefixes);

/// Rust: `enum ExcludePattern { Regex(Regex), Prefix(String) }` — an enum with data, so a
/// `std::variant` of structs named after its variants; a `match` on it is `std::get_if` on
/// `value`.
struct ExcludePattern {
  struct Regex {
    rtk::Regex value;
  };
  struct Prefix {
    std::string value;
  };

  std::variant<Regex, Prefix> value;
};

std::vector<ExcludePattern> compile_exclude_patterns(const std::vector<std::string>& patterns);

std::vector<std::string> normalize_transparent_prefixes(const std::vector<std::string>& prefixes);

// ---------------------------------------------------------------------------
// test-visible: private in Rust. The file's own test module reaches these through
// `use super::*`, so they are declared here.
namespace detail {

/// test-visible: private in Rust.
///
/// Rust: `struct GolangciRunParts<'a> { global_segment: &'a str, run_segment: &'a str }` — the
/// two halves of a supported golangci-lint `run` invocation, sliced out of the command by byte
/// offset: the global flags before `run`, and `run` onwards.
struct GolangciRunParts {
  std::string_view global_segment;
  std::string_view run_segment;
};

/// test-visible: private in Rust.
///
/// `normalize_php_tool_command` with the Composer bin directories passed in rather than read
/// from `core::utils::composer_bin_dirs`.
std::string normalize_php_tool_command_with_dirs(std::string_view cmd,
                                                 const std::vector<rtk::PathBuf>& bin_dirs);

/// Strip git global options before the subcommand (#163).
/// `git -C /tmp status` → `git status`, preserving the rest.
/// Returns the original string unchanged if not a git command.
///
/// test-visible: private in Rust.
std::string strip_git_global_opts(std::string_view cmd);

/// Strip golangci-lint global options before the `run` subcommand.
/// `golangci-lint --color never run ./...` → `golangci-lint run ./...`
/// Returns the original string unchanged if this is not a supported compact `run` invocation.
///
/// test-visible: private in Rust.
std::string strip_golangci_global_opts(std::string_view cmd);

/// golangci-lint's global flag grammar, built from [`golangci_cmd::GLOBAL_FLAGS_CLAIMING_DASH_DASH`]
/// so the flag names live in one place. A value-taking flag also claims a literal `--`:
/// cobra/pflag reads `--config --` as the config path `--`, not as an end-of-options boundary
/// (2.13.1: "can't read viper config: open --").
///
/// Rust spells this `const GOLANGCI_GLOBAL_GRAMMAR: Grammar = Grammar::new(..)`. A `Grammar`
/// holds a table of `Flag`s built by the `const fn` `global_flags`; the mirrored table is not
/// literal, so the constant becomes a function returning the one grammar, initialised on first
/// use from golangci-lint's own table. Read `GOLANGCI_GLOBAL_GRAMMAR()` where Rust reads the
/// constant.
///
/// test-visible: private in Rust.
const rtk::core::arg_tokenizer::Grammar& GOLANGCI_GLOBAL_GRAMMAR();

/// Parse supported golangci-lint invocations with optional global flags before `run`.
///
/// The words come from the shell lexer (quote-aware, so `--config "a path/x.yml"` stays one
/// word) and are then classified by the shared tokenizer under golangci-lint's own global flag
/// grammar; `spans` maps the `run` token back to a byte offset in `cmd`.
///
/// Those words keep their quotes and escapes, so no flag's value is read here -- only the
/// `run` keyword is compared, and the segments are re-sliced out of `cmd` by offset.
///
/// test-visible: private in Rust.
std::optional<GolangciRunParts> parse_golangci_run_parts(std::string_view cmd);

/// Normalize absolute binary paths: `/usr/bin/grep -rn foo` → `grep -rn foo` (#485)
/// Only strips if the first word contains a `/` (Unix path).
///
/// test-visible: private in Rust.
std::string strip_absolute_path(std::string_view cmd);

/// Pipeline boundaries used to rewrite its final stage.
///
/// test-visible: private in Rust.
struct PipelineAnalysis {
  size_t end_offset;
  std::optional<size_t> next_clause_offset;
  std::optional<size_t> final_stage_start;
  bool all_consumers_safe;

  bool operator==(const PipelineAnalysis&) const = default;
};

/// test-visible: private in Rust.
PipelineAnalysis analyze_pipeline(std::string_view cmd,
                                  const std::vector<rtk::discover::lexer::ParsedToken>& tokens,
                                  size_t segment_start,
                                  size_t first_pipe_offset);

/// Transparent wrappers that RULES can also match as a whole string, so an
/// unfiltered inner command falls through instead of dropping the rewrite.
///
/// test-visible: private in Rust.
inline const std::vector<std::string_view> ROUTABLE_WRAPPER_PREFIXES = {"uv run"};

/// Shell keywords that wrap a command without changing which one runs. They are
/// not spawnable, so they must never fall through: `rtk exec foo` cannot run.
///
/// test-visible: private in Rust.
inline const std::vector<std::string_view> SHELL_KEYWORD_PREFIXES = {
    "noglob", "command", "builtin", "exec", "nocorrect"};

/// test-visible: private in Rust.
struct ProcessWrapper {
  std::string_view name;
  std::vector<std::string_view> value_opts;
  std::vector<std::string_view> flag_opts;
  std::vector<std::string_view> attached_opts;
  size_t positionals;
  bool numeric_opts;
};

/// test-visible: private in Rust.
inline const std::vector<ProcessWrapper> PROCESS_WRAPPERS = {
    ProcessWrapper{
        "timeout",
        {"-s", "-k", "--signal", "--kill-after"},
        {"--preserve-status", "--foreground", "-v", "--verbose"},
        {"-s", "-k"},
        1,
        false,
    },
    ProcessWrapper{
        "time",
        {"-f", "-o", "--format", "--output"},
        {
            "-p",
            "-a",
            "-v",
            "--append",
            "--verbose",
            "--portability",
            "--quiet",
        },
        {"-f", "-o"},
        0,
        false,
    },
    ProcessWrapper{
        "nice",
        {"-n", "--adjustment"},
        {},
        {"-n"},
        0,
        true,
    },
    ProcessWrapper{
        "nohup",
        {},
        {},
        {},
        0,
        false,
    },
};

/// test-visible: private in Rust.
struct SafePipeConsumer {
  std::string_view name;
  std::vector<std::string_view> unsafe_flags;
  std::vector<char32_t> unsafe_flag_chars;
};

/// test-visible: private in Rust.
inline const std::vector<SafePipeConsumer> SAFE_PIPE_CONSUMERS = {
    SafePipeConsumer{
        "cat",
        {},
        {},
    },
    SafePipeConsumer{
        "head",
        {},
        {},
    },
    // #3171: only non-following tail is display-only
    SafePipeConsumer{
        "tail",
        {"--follow"},
        {'f', 'F'},
    },
};

/// test-visible: private in Rust.
inline constexpr size_t MAX_PREFIX_DEPTH = 10;

/// Checks whether grep or rg reads patterns from a file.
///
/// test-visible: private in Rust.
bool search_uses_pattern_file(std::string_view cmd);

}  // namespace detail

}  // namespace rtk::discover::registry
