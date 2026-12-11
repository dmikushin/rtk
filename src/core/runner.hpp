// Port of src/core/runner.rs — the shared command execution skeleton for filter modules.
//
// Rust's `mut self` builder methods return the struct by value, so they are non-const
// members returning RunOptions here: `RunOptions::stdout_only().inherit_stdin()` chains
// exactly as it does in Rust. A closure parameter (`F: Fn(&str) -> String`) is
// `std::function<std::string(std::string_view)>`, which a lambda converts into.
//
// C++ cannot declare a data member and a member function under one name, and four of
// RunOptions' fields share their name with a builder method in Rust. The builder methods
// keep the Rust names — they are what call sites write — and those four fields carry a
// trailing underscore: `inherit_stdin_`, `no_trailing_newline_`, `clean_outputs_` and
// `unguarded_help_`. Only this module's own code reads the fields.
#pragma once

#include "compat/process.hpp"
#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/truncate.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::core::runner {

/// Compose `filtered` with an optional recovery `hint` and print it, or print `raw`
/// instead when the command's own output is estimated to cost fewer tokens. Both
/// sides are weighed as printed, each under its terminator, and a tie goes to the
/// composed form. Returns what was emitted so the caller tracks exactly that.
std::string emit_guarded(std::string_view filtered, std::optional<std::string_view> hint,
                         std::string_view raw);

/// `filtered` followed by the recovery `hint`, as [`emit_guarded`] composes them.
///
/// The hint goes on the line after the filtered text, whose own terminator is
/// reused rather than doubled; with no filtered text, the hint is the whole body.
///
/// Rust returns `Cow<'a, str>`, borrowed from `filtered` where there is no hint; the
/// std::string returned here is that same text, owned.
std::string with_hint(std::string_view filtered, std::optional<std::string_view> hint);

std::string print_with_hint(std::string_view filtered, std::string_view tee_raw,
                            std::string_view guard_raw, std::string_view tee_label,
                            int32_t exit_code);

/// Rust's `#[derive(Default)]` is reproduced by default member initialisers, so
/// `RunOptions{}` is `RunOptions::default()`.
///
/// The `'a` lifetime is gone: `clean_outputs` holds its own views.
struct RunOptions {
  std::optional<std::string_view> tee_label;
  bool filter_stdout_only = false;
  bool skip_filter_on_failure = false;
  /// Rust's field `no_trailing_newline`; `no_trailing_newline()` below is the builder.
  bool no_trailing_newline_ = false;
  /// Forward rtk's own stdin to the child process. Needed for commands that
  /// can read from a pipe (e.g. `cat file | rtk wc`); without it the child
  /// gets an empty stdin and reports zero.
  ///
  /// Rust's field `inherit_stdin`; `inherit_stdin()` below is the builder.
  bool inherit_stdin_ = false;
  /// What the tool prints on a clean run in the output format rtk injected, e.g. ruff's
  /// `[]`. See [`guard_stdout`]. Not consulted when `tee_label` is set.
  ///
  /// Rust's field `clean_outputs`; `clean_outputs(..)` below is the builder.
  std::vector<std::string_view> clean_outputs_;
  /// Rust's field `unguarded_help`; `unguarded_help()` below is the builder.
  bool unguarded_help_ = false;

  static RunOptions with_tee(std::string_view label);

  RunOptions unguarded_help();

  static RunOptions stdout_only();

  RunOptions tee(std::string_view label);

  RunOptions early_exit_on_failure();

  RunOptions no_trailing_newline();

  RunOptions inherit_stdin();

  RunOptions clean_outputs(const std::vector<std::string_view>& outputs);
};

/// Test-output ecosystem, chosen once at the boundary. Modules that know
/// their runner statically pass the variant directly; shell-string entry
/// points convert once via `detect`. Matching on the enum makes substring
/// co-firing ("cargo test" contains "go test") unrepresentable.
///
/// Rust declares this near the end of the file; C++ needs it before the private
/// helpers below mention it, so it is declared here.
enum class TestEcosystem {
  Cargo,
  Pytest,
  Jest,
  Go,
  Bun,
  Deno,
  Unknown,
};

/// Rust's `TestEcosystem::detect`: detect from a display or shell string. First match
/// wins; Cargo is checked before Go because "cargo test" contains "go test". An
/// associated function of a data-less enum, so it is a free function here.
TestEcosystem detect(std::string_view command);

namespace detail {

// test-visible: private in Rust
/// How one tool spells a request for its own usage.
struct HelpSpelling {
  bool short_h = false;
  const rtk::core::arg_tokenizer::Grammar* grammar = nullptr;
  bool past_boundary = false;
  std::vector<std::string_view> whole_arg;
};

// test-visible: private in Rust
/// The flags whose value can be spelled like a usage request: `cargo install --version`
/// names the version to install, and git's message and file flags take any text.
///
/// `&'static [Flag]` is `std::span<const FlagTable>`'s element type in C++: a grammar's table
/// list has to name the array it spans, so each Rust slice here is a named `constexpr` array and
/// the one-element list beside it is the table list `Grammar::new_` takes.
inline constexpr rtk::core::arg_tokenizer::Flag CARGO_INSTALL_FLAGS[] = {
    rtk::core::arg_tokenizer::Flag::long_("version").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
};
inline constexpr rtk::core::arg_tokenizer::FlagTable CARGO_INSTALL_FLAG_TABLES[] = {
    CARGO_INSTALL_FLAGS};
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Flag GIT_VALUE_FLAGS[] = {
    rtk::core::arg_tokenizer::Flag::pair("F", "file").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::pair("m", "message").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
};
inline constexpr rtk::core::arg_tokenizer::FlagTable GIT_VALUE_FLAG_TABLES[] = {GIT_VALUE_FLAGS};
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Grammar POSIX_BARE =
    rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix, {});
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Grammar MSBUILD_BARE =
    rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Msbuild, {});
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Grammar CARGO_INSTALL =
    rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix,
                                            CARGO_INSTALL_FLAG_TABLES);
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Grammar GIT =
    rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix,
                                            GIT_VALUE_FLAG_TABLES);

// test-visible: private in Rust
HelpSpelling help_spelling(std::string_view stem, std::optional<std::string_view> first);

// test-visible: private in Rust
/// The exact bytes `emit` writes: the guarded body, terminated.
///
/// Filters disagree on whether their last line already carries its terminator,
/// so it is supplied rather than assumed. Supplying one unconditionally costs a
/// byte the command never emitted whenever the body ends in a newline of its
/// own -- the shape every guard fallback takes, a command's output being
/// newline-terminated in the ordinary case. A command whose own output is
/// unterminated still gets the one newline a printed line needs; that byte is
/// the price of not gluing the next prompt to the output.
///
/// A body that is the empty string prints nothing at all. A filter with nothing
/// to report, like a command with nothing to say, should not cost a blank line.
std::string guarded_output(std::string_view filtered, std::optional<std::string_view> hint,
                           std::string_view raw,
                           const std::vector<std::string_view>& clean_outputs);

// test-visible: private in Rust
/// The stdout to show: `filtered`, unless it costs more tokens than `raw`.
///
/// A `raw` that is exactly one of `clean_outputs` is the empty form of a format rtk injected,
/// not output the user asked for, so the filter's summary is shown even though it is longer.
std::string_view guard_stdout(std::string_view raw, std::string_view filtered,
                              const std::vector<std::string_view>& clean_outputs);

// test-visible: private in Rust
/// How many stderr lines survive the cap. Warning-shaped data, so the warnings cap.
inline constexpr size_t MAX_FORWARDED_STDERR_LINES = rtk::core::truncate::CAP_WARNINGS;

// test-visible: private in Rust
/// Rust declares these three with the err/test runners at the end of the file; they live here
/// with the other caps that `extract_test_summary`'s tests read.
inline constexpr size_t MAX_RUNNER_FAILURES = rtk::core::truncate::CAP_WARNINGS;
// test-visible: private in Rust
inline constexpr size_t MAX_RUNNER_LINES = rtk::core::truncate::CAP_LIST;
// test-visible: private in Rust
/// Rows of bun's `--coverage` table. A wide repo prints one per file, so the
/// table is the one part of the summary that grows without bound.
inline constexpr size_t MAX_BUN_COVERAGE_ROWS = rtk::core::truncate::CAP_LIST;

// test-visible: private in Rust
/// The stderr a stdout-only filter forwards.
///
/// Whole, whenever stderr is the report: the command failed, or the filter had nothing to show
/// for stdout. Those are the cases stderr forwarding exists for -- a golangci-lint config
/// error leaves stdout empty, and dropping its stderr left the user with no output at all.
///
/// Capped otherwise, because on a run that succeeded and reported on stdout, stderr is as
/// often progress chatter -- `go: downloading …` once per module on a cold cache -- and
/// forwarding all of it verbatim leaves rtk emitting as much as the command it stands in
/// front of.
///
/// The cap keeps the END. A tool resolves and downloads before it builds, so its chatter comes
/// first and anything it has to say -- a deprecation warning, "matched no packages" -- comes
/// after: a cap on the head keeps the noise and drops exactly the lines worth forwarding.
///
/// Three things make it give up and forward the lot. A stderr below the recovery store's own
/// floor, which is not worth a stored file and the eviction that comes with it. `recovery_hint`
/// returning `None`, meaning there is no store to point at, and a count of lines nobody can
/// read is worse than the lines (`curl_cmd` declines the same way). And a result that is not
/// actually smaller, since the note and the hint cost bytes of their own -- rtk emits no more
/// than the command it stands in front of, on either stream.
///
/// Rust returns `Cow::Borrowed(stderr)` where it does not cap; the std::string returned here
/// carries those same bytes.
std::string forwarded_stderr(
    std::string_view stderr_, int32_t exit_code, std::string_view shown_stdout,
    const std::function<std::optional<std::string>(std::string_view)>& recovery_hint);

// test-visible: private in Rust
/// Where `text`'s last `n` lines begin, as a byte offset, and how many lines that skips.
/// `None` when it has no more than `n`.
///
/// A byte offset rather than `lines().collect()` and a re-join: `str::lines` drops the `\r` of
/// a CRLF ending and nothing puts it back, so re-joining would rewrite the line endings of a
/// stderr that happened to be long enough to cap. It also reads none of the lines it skips.
/// `\n` is ASCII, so the offset is always a char boundary.
std::optional<std::pair<size_t, size_t>> last_lines_offset(std::string_view text, size_t n);

#ifdef RTK_TEST
// test-visible: private in Rust
std::string filter_errors(std::string_view output);
#endif

// test-visible: private in Rust
/// Which lines belong to a real failure rather than to the test's own stdout; see the
/// `BlockPolicy`, `FailureBlocks`, `Close`, `Section`, `BUN_POLICY` and `DENO_POLICY` in the
/// implementation.
std::string extract_test_summary(std::string_view output, TestEcosystem eco);

// test-visible: private in Rust
/// Deno fences output it did not write between rules: "------- output -------"
/// around a test's own stdout, "------- pre-test output -------" around what a
/// module printed while loading. Returns whether the rule opens a fence.
std::optional<bool> deno_output_fence(std::string_view trimmed);

// test-visible: private in Rust
/// True for bun's summary count lines: " 6 pass", " 4 fail", " 2 skip", " 1 todo",
/// " 1 error".
/// Anchored on the exact two-token shape so echoed source lines never match.
bool is_bun_count_line(std::string_view trimmed);

// test-visible: private in Rust
/// Header of the `--coverage` table, "File | % Funcs | % Lines | Uncovered Line #s".
/// The table is tracked from this fixed header rather than by counting column
/// separators: a source frame containing `||` would read as a row otherwise.
/// (`static BUN_COVERAGE_HEADER: LazyLock<Regex>`.)
const rtk::Regex& BUN_COVERAGE_HEADER();

}  // namespace detail

using CaptureFilter = std::function<std::string(std::string_view)>;
using ExitAwareCaptureFilter = std::function<std::string(std::string_view, int32_t)>;

/// Rust: `pub enum RunMode<'a>` — `Filtered(CaptureFilter<'a>)`,
/// `FilteredWithExit(ExitAwareCaptureFilter<'a>)`, `Streamed(Box<dyn StreamFilter + 'a>)`,
/// `Passthrough`. A tagged class: the static functions carry the Rust variant names.
class RunMode {
 public:
  enum class Tag {
    Filtered,
    FilteredWithExit,
    Streamed,
    Passthrough,
  };

  static RunMode Filtered(CaptureFilter filter_fn);
  static RunMode FilteredWithExit(ExitAwareCaptureFilter filter_fn);
  static RunMode Streamed(std::unique_ptr<rtk::core::stream::StreamFilter> filter);
  static RunMode Passthrough();

  RunMode(RunMode&&) noexcept = default;
  RunMode& operator=(RunMode&&) noexcept = default;

  Tag tag() const { return tag_; }
  /// The payload of `Filtered`, or nullptr for another variant.
  CaptureFilter* filtered() { return filtered_ ? &*filtered_ : nullptr; }
  /// The payload of `FilteredWithExit`, or nullptr for another variant.
  ExitAwareCaptureFilter* filtered_with_exit() {
    return filtered_with_exit_ ? &*filtered_with_exit_ : nullptr;
  }
  /// The payload of `Streamed`, or nullptr for another variant.
  rtk::core::stream::StreamFilter* streamed() { return streamed_.get(); }
  /// Moves the payload out — Rust's `RunMode::Streamed(filter)` in a `match`.
  std::unique_ptr<rtk::core::stream::StreamFilter> take_streamed() {
    return std::move(streamed_);
  }

  RunMode(const RunMode&) = delete;
  RunMode& operator=(const RunMode&) = delete;

 private:
  RunMode() = default;
  Tag tag_ = Tag::Passthrough;
  std::optional<CaptureFilter> filtered_;
  std::optional<ExitAwareCaptureFilter> filtered_with_exit_;
  std::unique_ptr<rtk::core::stream::StreamFilter> streamed_;
};

rtk::Result<int32_t> run(rtk::Command cmd, std::string_view tool_name,
                         std::string_view args_display, RunMode mode, RunOptions opts);

rtk::Result<int32_t> run_filtered(rtk::Command cmd, std::string_view tool_name,
                                  std::string_view args_display, const CaptureFilter& filter_fn,
                                  RunOptions opts);

rtk::Result<int32_t> run_filtered_with_exit(rtk::Command cmd, std::string_view tool_name,
                                            std::string_view args_display,
                                            const ExitAwareCaptureFilter& filter_fn,
                                            RunOptions opts);

rtk::Result<int32_t> run_passthrough(std::string_view tool,
                                     const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_streamed(rtk::Command cmd, std::string_view tool_name,
                                  std::string_view args_display,
                                  std::unique_ptr<rtk::core::stream::StreamFilter> filter,
                                  RunOptions opts);

// Ecosystem-agnostic err/test command runners. Used by cargo, bun, deno, and the
// shell-string wrappers in cmds::rust::runner.

/// Run a prebuilt command (no shell) and filter output to show only errors/warnings.
/// `display` is used only for logging, tee keys, and tracking, never executed.
///
/// `tool` is the command the user actually ran. It keys tracking and the tee
/// slug, so passing a real name keeps `rtk gain --history` showing invocations
/// that exist and stops recovery files colliding across ecosystems.
rtk::Result<int32_t> run_err_cmd(rtk::Command cmd, std::string_view tool,
                                 std::string_view display, std::string_view tee_label,
                                 uint8_t verbose);

/// Render a program that could not be run through the err filter's own failure
/// path.
///
/// The interposed shell used to produce this: `[FAIL] Command failed (exit
/// code: 127)` over its `command not found` line, or 126 over `Permission
/// denied`. Direct execution answers for the program itself, so RTK renders it
/// instead of bailing out with an `anyhow` chain on stderr.
int32_t run_err_unrunnable(std::string_view tool, std::string_view display,
                           const rtk::core::shell::Unrunnable& outcome, uint8_t verbose);

/// [`run_err_unrunnable`] for the test runner, rendered by the test summarizer.
int32_t run_test_unrunnable(std::string_view tool, std::string_view display,
                            const rtk::core::shell::Unrunnable& outcome, TestEcosystem eco,
                            uint8_t verbose);

/// Watch mode never exits, and the filtered runners buffer the whole stream
/// until the child does, so a watched run prints nothing at all and loses the
/// buffer on Ctrl-C. Callers send these through unfiltered instead.
bool is_watch_mode(const std::vector<std::string>& args);

/// Run a prebuilt test command (no shell), showing only failures.
/// `display` is used only for logging and tracking, never executed.
rtk::Result<int32_t> run_test_cmd(rtk::Command cmd, std::string_view tool,
                                  std::string_view display, std::string_view tee_label,
                                  TestEcosystem eco, uint8_t verbose,
                                  bool caller_named_command);

/// True when `cmd` asks the tool for its usage. Reads the program's stem and its argv; it
/// never runs anything.
bool requests_help(const rtk::Command& cmd);

/// Same rule, for a filter that runs the child itself rather than through [`run`].
bool requests_help_args(std::string_view tool, const std::vector<std::string>& args);

}  // namespace rtk::core::runner
