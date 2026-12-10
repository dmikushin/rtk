// Port of src/core/runner.rs's `#[cfg(test)]` modules: guarded_output_tests,
// guard_stdout_tests, forwarded_stderr_tests, requests_help_tests, err_test_runner_tests.
#include "core/runner.hpp"

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/retriever.hpp"
#include "core/tee.hpp"
#include "core/test_isolation.hpp"
#include "core/user_dirs.hpp"
#include "support/fixture.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace rtk::core::runner {
namespace {

using namespace std::string_view_literals;

// Rust's `use super::*` reaches these module-private items; C++ keeps them in `detail`.
using detail::MAX_FORWARDED_STDERR_LINES;
using detail::MAX_RUNNER_FAILURES;

/// `{:?}` of a `&[&str]` in an assertion message: `["a", "b"]`.
std::string quoted_list(const std::vector<std::string>& items) {
  std::string out = "[";
  for (size_t i = 0; i < items.size(); i++) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(items[i]);
  }
  out += "]";
  return out;
}

// ---- guarded_output_tests ---------------------------------------------------

constexpr std::string_view HINT = "[full output: ~/.local/share/rtk/tee/1_go_test.log]";

/// Long enough that the guard keeps the filtered form, so a test about the
/// terminator is not really a test about the fallback.
std::string bulky_raw() {
  std::string s;
  for (int i = 0; i < 20; i++) s += "go: downloading example.com/module v1.2.3\n";
  return s;
}

const std::vector<std::string_view> NO_CLEAN = {};

/// The guard hands back the command's own output when the filtered form would cost
/// more, and that output is already newline-terminated: terminating it again is a
/// byte the command never emitted.
TEST(guarded_output, terminated_fallback_costs_exactly_the_command) {
  for (std::string_view raw : {"ok\n", "ok  ex\n", "PASS\n", "a\nb\n"}) {
    const std::string out =
        detail::guarded_output("a summary longer than the output it summarises", std::nullopt, raw,
                               NO_CLEAN);
    EXPECT_EQ(out, raw) << "guard fallback must emit the raw bytes unchanged";
  }
}

/// Most filters leave their last line unterminated and count on the printer for it.
TEST(guarded_output, unterminated_body_gains_one_newline) {
  EXPECT_EQ(detail::guarded_output("3 passed", std::nullopt, bulky_raw(), NO_CLEAN),
            "3 passed\n");
}

TEST(guarded_output, hint_is_terminated_once) {
  const std::string out = detail::guarded_output("3 passed", HINT, bulky_raw(), NO_CLEAN);
  EXPECT_EQ(out, std::string("3 passed\n") + std::string(HINT) + "\n");
}

TEST(guarded_output, already_terminated_hint_gains_nothing) {
  const std::string hint = std::string(HINT) + "\n";
  const std::string out = detail::guarded_output("3 passed", hint, bulky_raw(), NO_CLEAN);
  EXPECT_EQ(out, std::string("3 passed\n") + std::string(HINT) + "\n");
}

/// A filtered text that brings its own terminator is not given a blank line
/// before the hint.
TEST(guarded_output, terminated_body_and_hint_gain_no_blank_line) {
  const std::string out = detail::guarded_output("3 passed\n", HINT, bulky_raw(), NO_CLEAN);
  EXPECT_EQ(out, std::string("3 passed\n") + std::string(HINT) + "\n");
}

/// The join itself, on every shape a filtered text and a hint come in.
TEST(guarded_output, with_hint_joins_on_the_next_line) {
  EXPECT_EQ(with_hint("3 passed\n", HINT), std::string("3 passed\n") + std::string(HINT));
  EXPECT_EQ(with_hint("3 passed", HINT), std::string("3 passed\n") + std::string(HINT));
  EXPECT_EQ(with_hint("", HINT), std::string(HINT));
  EXPECT_EQ(with_hint("3 passed", std::nullopt), "3 passed");
  EXPECT_EQ(with_hint("3 passed\n", std::nullopt), "3 passed\n");
}

/// With nothing filtered to show, the hint alone is printed, without a blank line
/// above it.
TEST(guarded_output, empty_body_with_hint_prints_the_hint_alone) {
  const std::string out = detail::guarded_output("", HINT, bulky_raw(), NO_CLEAN);
  EXPECT_EQ(out, std::string(HINT) + "\n");
}

/// A body that ties with the command's output only because its terminator has not
/// been added yet outgrows that output the moment it is printed.
TEST(guarded_output, the_terminator_counts_toward_the_guard) {
  EXPECT_EQ(detail::guarded_output("abcdefgh", std::nullopt, "abc\ndef\n", NO_CLEAN),
            "abc\ndef\n");
}

/// The other side of the same scale: a command that left its own output unterminated
/// owes the printer the same byte, so it must not win a tie the filtered form loses
/// only for having been charged it alone.
TEST(guarded_output, an_unterminated_raw_is_weighed_terminated_too) {
  EXPECT_EQ(detail::guarded_output("abcdefgh", std::nullopt, "12345678", NO_CLEAN),
            "abcdefgh\n");
}

/// The empty form of a format rtk injected, like ruff's `[]`, is not what the user
/// asked for: the summary replaces it, terminated once.
TEST(guarded_output, an_injected_clean_output_shows_the_summary_terminated) {
  const std::string summary = "Ruff: No issues found";
  const std::vector<std::string_view> clean = {"[]"};
  EXPECT_EQ(detail::guarded_output(summary, std::nullopt, "[]\n", clean), summary + "\n");
}

/// A command that printed nothing must not gain a blank line.
TEST(guarded_output, empty_stays_empty) {
  EXPECT_EQ(detail::guarded_output("", std::nullopt, "", NO_CLEAN), "");
  EXPECT_EQ(detail::guarded_output("", std::nullopt, bulky_raw(), NO_CLEAN), "");
}

// ---- guard_stdout_tests -----------------------------------------------------

constexpr std::string_view SUMMARY = "Ruff: No issues found";

TEST(guard_stdout, an_injected_clean_output_shows_the_summary) {
  const std::vector<std::string_view> clean = {"[]"};
  EXPECT_EQ(detail::guard_stdout("[]\n", SUMMARY, clean), SUMMARY);
  EXPECT_EQ(detail::guard_stdout("[]\r\n", SUMMARY, clean), SUMMARY);
}

TEST(guard_stdout, any_other_short_output_still_goes_through_never_worse) {
  const std::vector<std::string_view> clean = {"[]"};
  EXPECT_EQ(detail::guard_stdout("{}\n", SUMMARY, clean), "{}\n");
  EXPECT_EQ(detail::guard_stdout("[ ]\n", SUMMARY, clean), "[ ]\n");
  EXPECT_EQ(detail::guard_stdout("[]\n", SUMMARY, NO_CLEAN), "[]\n");
}

// ---- forwarded_stderr_tests -------------------------------------------------

constexpr std::string_view FWD_HINT = "[full output: ~/.local/share/rtk/tee/1_go_test-stderr.log]";

std::string forward(std::string_view stderr, int32_t exit_code, std::string_view shown) {
  return detail::forwarded_stderr(stderr, exit_code, shown, [](std::string_view) {
    return std::optional<std::string>(std::string(FWD_HINT));
  });
}

std::string chatter(size_t lines_count) {
  std::string s;
  for (size_t i = 0; i < lines_count; i++) {
    s += fmt::format("go: downloading example.com/module-{} v1.2.3\n", i);
  }
  return s;
}

/// Long enough to clear the recovery store's floor, so a test about the cap is about the
/// cap rather than about that threshold.
std::string over_the_floor(size_t lines_count) {
  std::string raw = chatter(lines_count);
  EXPECT_TRUE(raw.size() >= rtk::core::tee::MIN_TEE_SIZE) << lines_count << " lines";
  return raw;
}

TEST(forwarded_stderr, a_successful_run_with_output_keeps_the_end_of_stderr) {
  // The signal in a chatty stderr sits after the chatter: resolution and downloads come
  // first, and what the tool has to say comes last.
  std::string raw = over_the_floor(150);
  raw += "go: warning: \"./...\" matched no packages\n";
  raw += "go: WARNING: module example.com/legacy is deprecated\n";

  const std::string out = forward(raw, 0, "ok  example.com/pkg  0.012s");
  EXPECT_TRUE(out.find("matched no packages") != std::string::npos) << out;
  EXPECT_TRUE(out.find("is deprecated") != std::string::npos) << out;
  EXPECT_TRUE(rtk::str::starts_with(out, "... (+142 earlier stderr lines not shown)\n"))
      << "the elision note comes before what it stands for: " << out;
  EXPECT_TRUE(out.find(FWD_HINT) != std::string::npos)
      << "the held-back lines must stay reachable: " << out;
  EXPECT_EQ(rtk::str::lines(out).size(), MAX_FORWARDED_STDERR_LINES + 2)
      << "note, kept lines, hint: " << out;
  EXPECT_TRUE(out.size() < raw.size() / 2) << "the cap must actually compress";
}

TEST(forwarded_stderr, a_failing_run_forwards_stderr_whole) {
  const std::string raw = over_the_floor(150);
  EXPECT_EQ(forward(raw, 1, "some stdout"), raw);
}

TEST(forwarded_stderr, an_empty_filtered_stdout_forwards_stderr_whole) {
  // golangci-lint's config errors land here: stdout is empty, so stderr IS the report.
  const std::string raw = over_the_floor(150);
  EXPECT_EQ(forward(raw, 0, ""), raw);
  EXPECT_EQ(forward(raw, 0, "   \n"), raw);
}

TEST(forwarded_stderr, a_short_stderr_is_forwarded_whole) {
  const std::string raw = chatter(MAX_FORWARDED_STDERR_LINES);
  EXPECT_EQ(forward(raw, 0, "stdout"), raw);
  const std::string one = "one warning\n";
  EXPECT_EQ(forward(one, 0, "stdout"), one);
  EXPECT_EQ(forward("", 0, "stdout"), "");
}

/// Under the recovery store's floor nothing is stored and nothing is capped, however many
/// lines it runs to.
TEST(forwarded_stderr, a_stderr_under_the_recovery_floor_is_forwarded_whole) {
  std::string raw;
  for (int i = 0; i < 40; i++) raw += fmt::format("w{}\n", i);
  EXPECT_TRUE(raw.size() < rtk::core::tee::MIN_TEE_SIZE);
  bool asked = false;
  const std::string out = detail::forwarded_stderr(raw, 0, "stdout", [&](std::string_view) {
    asked = true;
    return std::optional<std::string>(std::string(FWD_HINT));
  });
  EXPECT_EQ(out, raw);
  EXPECT_FALSE(asked) << "nothing may be written to the store for it";
}

/// A note and a hint cost bytes of their own. On a stderr just over the line cap they cost
/// more than the lines they replace, and rtk would emit more than the command it replaces.
TEST(forwarded_stderr, a_cap_that_would_not_shrink_the_output_is_not_applied) {
  for (size_t lines_count = MAX_FORWARDED_STDERR_LINES + 1; lines_count <= 30; lines_count++) {
    std::string raw;
    for (size_t i = 0; i < lines_count; i++) raw += fmt::format("w{}\n", i);
    const std::string out = forward(raw, 0, "stdout");
    EXPECT_TRUE(out.size() <= raw.size())
        << lines_count << " short lines: rtk emitted " << out.size() << " bytes for " << raw.size()
        << " of stderr";
  }
  // And it still caps once the lines are worth removing.
  const std::string raw = over_the_floor(40);
  EXPECT_TRUE(forward(raw, 0, "stdout").size() < raw.size());
}

/// No recovery store means no way to read what the cap held back, and a count of
/// unreachable lines is worse than the lines.
TEST(forwarded_stderr, without_a_recovery_hint_stderr_is_forwarded_whole) {
  const std::string raw = over_the_floor(150);
  EXPECT_EQ(detail::forwarded_stderr(
                raw, 0, "stdout",
                [](std::string_view) { return std::optional<std::string>(); }),
            raw);
}

TEST(forwarded_stderr, the_note_is_singular_for_one_held_back_line) {
  std::string raw = chatter(MAX_FORWARDED_STDERR_LINES + 1);
  for (int i = 0; i < 4; i++) {
    raw += "go: a long trailing warning that makes the cap worth applying\n";
  }
  const std::string out = forward(raw, 0, "stdout");
  EXPECT_TRUE(out.find("... (+5 earlier stderr lines not shown)") != std::string::npos) << out;

  std::string wide = chatter(MAX_FORWARDED_STDERR_LINES);
  wide = rtk::str::replace(wide, "module-0 v1.2.3", rtk::str::repeat("x", 400));
  const std::string raw2 = wide + "go: one more\n";
  const std::string out2 = forward(raw2, 0, "stdout");
  EXPECT_TRUE(out2.find("... (+1 earlier stderr line not shown)") != std::string::npos) << out2;
}

TEST(forwarded_stderr, capping_does_not_rewrite_crlf_line_endings) {
  // `str::lines()` drops the `\r` and nothing puts it back, so a re-joined cap would
  // change line endings for exactly the stderr that was long enough to cap.
  std::string raw;
  for (int i = 0; i < 60; i++) {
    raw += fmt::format("line {} with enough text to make capping worthwhile\r\n", i);
  }
  const std::string out = forward(raw, 0, "stdout");
  EXPECT_EQ(rtk::str::matches_count(out, "\r"), MAX_FORWARDED_STDERR_LINES)
      << "every forwarded line must keep its CRLF: " << rtk::str::debug(out);
}

TEST(forwarded_stderr, last_lines_offset_slices_on_a_line_boundary) {
  auto a = detail::last_lines_offset("a\nb\nc\n", 1);
  ASSERT_TRUE(a.has_value());
  EXPECT_EQ(a->first, 4u);
  EXPECT_EQ(a->second, 2u);
  EXPECT_EQ(rtk::str::slice("a\nb\nc\n", 4), "c\n");
  // An unterminated last line is still a line.
  auto b = detail::last_lines_offset("a\nb\nc", 1);
  ASSERT_TRUE(b.has_value());
  EXPECT_EQ(b->first, 4u);
  EXPECT_EQ(b->second, 2u);
  EXPECT_EQ(rtk::str::slice("a\nb\nc", 4), "c");
  // Nothing to skip.
  EXPECT_FALSE(detail::last_lines_offset("a\nb\n", 2).has_value());
  EXPECT_FALSE(detail::last_lines_offset("a\nb\n", 5).has_value());
  EXPECT_FALSE(detail::last_lines_offset("", 1).has_value());
}

/// `\n` is ASCII, so the offset lands on a char boundary whatever the bytes around it.
TEST(forwarded_stderr, a_non_ascii_stderr_is_sliced_without_panicking) {
  std::string raw;
  for (int i = 0; i < 60; i++) {
    raw += fmt::format("警告 {}: «déprécié» 🎌 with enough text to be worth capping\n", i);
  }
  const std::string out = forward(raw, 0, "stdout");
  EXPECT_TRUE(out.find("警告 59") != std::string::npos) << out;
  EXPECT_TRUE(out.size() < raw.size());
}

// ---- requests_help_tests ----------------------------------------------------

/// The rule itself, without a `Command`: `.semgrep.yml` forbids
/// `Command::new(<variable>)`, and the logic is the pure part anyway.
bool asks(std::string_view tool, const std::vector<std::string_view>& args) {
  std::vector<std::string> owned;
  owned.reserve(args.size());
  for (std::string_view a : args) owned.emplace_back(a);
  return requests_help_args(tool, owned);
}

TEST(requests_help, long_spellings_are_a_usage_request) {
  EXPECT_TRUE(asks("cargo", {"build", "--help"}));
  EXPECT_TRUE(asks("cargo", {"--version"}));
  EXPECT_FALSE(asks("cargo", {"build", "--release"}));
  EXPECT_FALSE(asks("cargo", {}));
}

TEST(requests_help, short_h_is_a_request_except_where_the_tool_defines_it) {
  EXPECT_TRUE(asks("cargo", {"build", "-h"}));
  EXPECT_TRUE(asks("go", {"vet", "-h"}));
  for (std::string_view tool : {"ls", "tree", "grep", "psql"}) {
    EXPECT_FALSE(asks(tool, {"-h"})) << tool << " -h is its own flag";
  }
  EXPECT_TRUE(asks("ls", {"--help"})) << "the long form is still help everywhere";
}

/// The adapter, once, with literal programs: `requests_help` must read the stem off
/// the program's path and the args off the `Command`.
TEST(requests_help, the_command_form_reads_the_program_stem_and_args) {
  rtk::Command cargo("/usr/bin/cargo");
  cargo.arg("-h");
  EXPECT_TRUE(requests_help(cargo));

  rtk::Command ls("/bin/ls");
  ls.arg("-h");
  EXPECT_FALSE(requests_help(ls)) << "-h belongs to ls";

  rtk::Command ls_long("/bin/ls");
  ls_long.arg("--help");
  EXPECT_TRUE(requests_help(ls_long));
}

TEST(requests_help, past_the_boundary_it_is_an_operand) {
  EXPECT_FALSE(asks("grep", {"--", "--help", "f.txt"}));
  EXPECT_TRUE(asks("grep", {"--help", "--", "f.txt"}));
}

TEST(requests_help, rtks_own_package_runner_prefix_is_not_the_boundary) {
  EXPECT_TRUE(asks("pnpm", {"exec", "--", "vitest", "--help"}));
  EXPECT_TRUE(asks("npx", {"--", "tsc", "--help"}));
  EXPECT_TRUE(asks("npx", {"--no-install", "--", "tsc", "-h"}));
  EXPECT_FALSE(asks("pnpm", {"exec", "--", "vitest", "run"}));
}

/// Every tool RTK wraps, crossed with every position a meta token can take. The
/// property is the boundary, not a table of answers: before `--` the token is a
/// request, past it the tool is being asked to match on it.
TEST(requests_help, fuzz_the_boundary_decides_and_position_does_not) {
  const std::vector<std::string_view> TOOLS = {"cargo", "git",   "go",     "npm",   "pnpm",
                                               "docker", "kubectl", "gh", "mvn",   "tsc",
                                               "pip",   "uv",    "dotnet", "rg",    "psql",
                                               "ls",    "tree",  "grep",   "find",  "wc"};
  const std::vector<std::vector<std::string_view>> BASES = {
      {},
      {"build"},
      {"-n", "1"},
      {"log", "--oneline", "-5"},
      {"a", "b", "c", "d"},
  };
  size_t checked = 0;
  for (std::string_view tool : TOOLS) {
    const bool short_is_help = detail::help_spelling(tool, std::nullopt).short_h;
    for (std::string_view meta : {"--help", "--version", "-h"}) {
      const bool expected = meta != "-h" || short_is_help;
      for (const auto& base : BASES) {
        for (size_t at = 0; at <= base.size(); at++) {
          // `argv.insert(at, meta.to_string())`
          std::vector<std::string> argv;
          argv.reserve(base.size() + 1);
          for (size_t i = 0; i < base.size(); i++) {
            if (i == at) argv.emplace_back(meta);
            argv.emplace_back(base[i]);
          }
          if (at >= base.size()) argv.emplace_back(meta);
          checked += 1;
          EXPECT_EQ(requests_help_args(tool, argv), expected)
              << tool << " " << quoted_list(argv);

          // The same tokens past the boundary are operands, never a request.
          std::vector<std::string> guarded;
          guarded.emplace_back("--");
          guarded.insert(guarded.end(), argv.begin(), argv.end());
          EXPECT_FALSE(requests_help_args(tool, guarded))
              << tool << " " << quoted_list(guarded) << " is past the boundary";
        }
      }
    }
  }
  EXPECT_TRUE(checked > 500) << "fuzz did not cover enough, got " << checked;
}

TEST(requests_help, a_forwarded_boundary_is_another_programs_argv) {
  // `cargo test -- --help` is libtest's usage; an integration case for it would
  // rebuild this crate's test binaries, so it is pinned here.
  EXPECT_TRUE(asks("cargo", {"test", "--", "--help"}));
  EXPECT_TRUE(asks("cargo", {"test", "--", "-h"}));
  EXPECT_TRUE(asks("uv", {"run", "--", "pytest", "--help"}));
  EXPECT_TRUE(asks("go", {"test", "--", "-h"}));
  EXPECT_TRUE(asks("npx", {"--no-install", "--", "tsc", "--help"}));

  // cargo build does not forward, so there the boundary still ends the scan.
  EXPECT_FALSE(asks("cargo", {"build", "--", "--help"}));
  EXPECT_FALSE(asks("grep", {"--", "--help", "f.txt"}));
  EXPECT_FALSE(asks("git", {"log", "--", "--help"}));
}

TEST(requests_help, help_grammars_match_their_tables) {
  using rtk::core::arg_tokenizer::assert_takes_value_table;
  using rtk::core::arg_tokenizer::TakesValueRow;
  using rtk::core::arg_tokenizer::TokenKind;
  using rtk::core::arg_tokenizer::ValueSpec;

  assert_takes_value_table(detail::POSIX_BARE, {});
  assert_takes_value_table(detail::MSBUILD_BARE, {});
  {
    const std::vector<TakesValueRow> rows = {
        {TokenKind::Long, {"version"}, ValueSpec::value()},
    };
    assert_takes_value_table(detail::CARGO_INSTALL, rows);
  }
  {
    const std::vector<TakesValueRow> rows = {
        {TokenKind::Short, {"F", "m"}, ValueSpec::value()},
        {TokenKind::Long, {"file", "message"}, ValueSpec::value()},
    };
    assert_takes_value_table(detail::GIT, rows);
  }
}

/// A flag that carries a value is naming something, not asking for usage.
TEST(requests_help, a_flags_value_names_something_a_value_on_help_still_asks) {
  EXPECT_FALSE(asks("cargo", {"install", "ripgrep", "--version", "1.2.3"}));
  EXPECT_FALSE(asks("cargo", {"install", "ripgrep", "--version=1.2.3"}));
  EXPECT_TRUE(asks("cargo", {"install", "--version"})) << "alone it still asks";
  EXPECT_FALSE(asks("cargo", {"-C", "dir", "install", "--version", "1.2.3"}));
  EXPECT_TRUE(asks("cargo", {"+stable", "install", "--help"}));
  EXPECT_TRUE(asks("cargo", {"build", "--help=never"}));
  EXPECT_TRUE(asks("prettier", {"--help=x"}));
  EXPECT_TRUE(asks("go", {"build", "--help=x"}));
}

/// Shapes that have made argument scanners panic: nothing, a bare boundary, repeated
/// boundaries, a lone dash, empty strings and non-UTF8.
TEST(requests_help, fuzz_odd_argv_never_panics) {
  const std::vector<std::vector<std::string_view>> ODD = {
      {},
      {"--"},
      {"--", "--"},
      {"-"},
      {""},
      {"", "--help"},
      {"--help="},
      {"-hh"},
      {"--HELP"},
      {"\xf0\x9f\x98\x80", "--help"},  // U+1F600
  };
  for (std::string_view tool : {"cargo", "ls", "grep", ""}) {
    for (const auto& argv : ODD) {
      std::vector<std::string> owned;
      for (std::string_view a : argv) owned.emplace_back(a);
      (void)requests_help_args(tool, owned);
    }
  }
  EXPECT_FALSE(requests_help_args("cargo", {"-hh"}));
  // Case matters; tools spell it lowercase.
  EXPECT_FALSE(requests_help_args("cargo", {"--HELP"}));
}

/// The regression this rule exists for: a single-dash long name and a `-D` property
/// both carry an `h`, and reading either as a request runs the command unfiltered.
TEST(requests_help, a_go_value_that_starts_with_a_slash_is_not_a_switch) {
  EXPECT_FALSE(asks("go", {"test", "-run", "/version"}));
  EXPECT_FALSE(asks("go", {"test", "-run", "/help", "./..."}));
  EXPECT_FALSE(asks("go", {"build", "-o", "/tmp/help"}));
  EXPECT_TRUE(asks("go", {"vet", "-help"}));
  EXPECT_TRUE(asks("go", {"test", "-h"}));
  EXPECT_TRUE(asks("dotnet", {"build", "/?"}));
}

TEST(requests_help, deno_hands_the_forwarded_region_to_the_test_scripts) {
  EXPECT_FALSE(asks("deno", {"test", "--", "--help"}));
  EXPECT_FALSE(asks("deno", {"run", "x.ts", "--", "--help"}));
  EXPECT_TRUE(asks("deno", {"test", "--help"}));
  EXPECT_TRUE(asks("deno", {"--version"}));
}

TEST(requests_help, a_letter_inside_another_flag_is_not_a_request) {
  EXPECT_FALSE(asks("find", {"src", "-maxdepth", "2", "-name", "mod.rs"}));
  EXPECT_FALSE(asks("find", {"src", "-ipath", "x"}));
  EXPECT_FALSE(asks("mvn", {"-Dhttp.proxyHost=proxy", "test"}));
  EXPECT_FALSE(asks("gradlew", {"-Dhttp.x=1", "tasks"}));
  EXPECT_FALSE(asks("cargo", {"build", "--features", "graph"}));
  // Still found when it is the argument.
  EXPECT_TRUE(asks("find", {"-h"}));
  EXPECT_TRUE(asks("cargo", {"build", "-h"}));
}

/// git's message and file flags carry a value: `git commit -m "--help"` is a message.
/// The git handler passes the arguments after the subcommand, as these do, so the rule
/// reads `-m` and `-F` this way on every subcommand.
TEST(requests_help, a_git_message_is_not_a_request) {
  EXPECT_FALSE(asks("git", {"-m", "--help"}));
  EXPECT_FALSE(asks("git", {"-am", "--help"}));
  EXPECT_FALSE(asks("git", {"-F", "--help"}));
  EXPECT_FALSE(asks("git", {"--message", "--help"}));
  EXPECT_FALSE(asks("git", {"--file", "--version"}));
  EXPECT_TRUE(asks("git", {"--help"}));
  EXPECT_TRUE(asks("git", {"-m", "x", "--help"}));
}

TEST(requests_help, a_cluster_is_not_the_flag) {
  EXPECT_FALSE(asks("ls", {"-lh"})) << "but -h is ls's own";
  EXPECT_FALSE(asks("cargo", {"-qh"})) << "inside a cluster the h is not the flag";
  EXPECT_TRUE(asks("git", {"log", "--help"}));
  EXPECT_FALSE(asks("git", {"log", "-5"}));
}

// ---- err_test_runner_tests --------------------------------------------------

TEST(err_test_runner, test_filter_errors) {
  const std::string output = "info: compiling\nerror: something failed\n  at line 10\ninfo: done";
  const std::string filtered = detail::filter_errors(output);
  EXPECT_TRUE(filtered.find("error") != std::string::npos);
  EXPECT_TRUE(filtered.find("info") == std::string::npos);
}

TEST(err_test_runner, test_extract_bun_test_failures) {
  const std::string raw =
      "bun test v1.1.0\nsrc/math.test.ts:\n✗ adds numbers [1ms]\n 3 pass\n 1 fail\nRan 4 tests "
      "across 1 file.";
  const std::string out = detail::extract_test_summary(raw, TestEcosystem::Bun);
  EXPECT_TRUE(out.find("[FAIL]") != std::string::npos) << "expected failure block, got: " << out;
  EXPECT_TRUE(out.find("adds numbers") != std::string::npos);
  EXPECT_TRUE(out.find("1 fail") != std::string::npos);
}

TEST(err_test_runner, test_extract_deno_test_failures) {
  const std::string raw =
      "running 2 tests\ntest add ... ok\ntest sub ... FAILED\nfailures:\n    sub\ntest result: "
      "FAILED. 1 passed; 1 failed; 0 ignored";
  const std::string out = detail::extract_test_summary(raw, TestEcosystem::Deno);
  EXPECT_TRUE(out.find("[FAIL]") != std::string::npos) << "expected failure block, got: " << out;
  EXPECT_TRUE(out.find("test result:") != std::string::npos);
}

size_t count_tokens(std::string_view s) {
  return rtk::str::split_whitespace(s).size();
}

TEST(err_test_runner, test_bun_module_load_error_survives_with_no_fail_marker) {
  // Bun prints no "(fail)" line when a test file cannot load, so the
  // diagnostic is the only thing that says why rtk is exiting non-zero.
  const std::string raw = rtk::test::fixture("tests/fixtures/bun_test_load_error_raw.txt");
  const std::string out = detail::extract_test_summary(raw, TestEcosystem::Bun);
  EXPECT_TRUE(out.find("[FAIL]") != std::string::npos) << out;
  EXPECT_TRUE(out.find("Cannot find module") != std::string::npos) << out;
  EXPECT_TRUE(out.find("0 pass") != std::string::npos) << out;
  EXPECT_TRUE(out.find("1 fail") != std::string::npos) << out;
}

TEST(err_test_runner, test_is_watch_mode_detects_the_forms_that_never_exit) {
  const std::vector<std::string> watched = {"--watch"};
  EXPECT_TRUE(is_watch_mode(watched));

  const std::vector<std::string> valued = {"--watch=src"};
  EXPECT_TRUE(is_watch_mode(valued));

  // A path or flag that merely starts with the same letters is not it.
  const std::vector<std::string> plain = {"--watchdog", "./watch", "-w"};
  EXPECT_FALSE(is_watch_mode(plain));

  EXPECT_FALSE(is_watch_mode({}));
}

TEST(err_test_runner, test_deno_output_fence_matches_every_variant) {
  EXPECT_EQ(detail::deno_output_fence("------- output -------"), std::optional<bool>(true));
  EXPECT_EQ(detail::deno_output_fence("----- output end -----"), std::optional<bool>(false));
  EXPECT_EQ(detail::deno_output_fence("------- post-test output -------"),
            std::optional<bool>(true));
  EXPECT_EQ(detail::deno_output_fence("----- post-test output end -----"),
            std::optional<bool>(false));
  EXPECT_EQ(detail::deno_output_fence("------- pre-test output -------"),
            std::optional<bool>(true));
  EXPECT_EQ(detail::deno_output_fence("error: nope"), std::nullopt);
  EXPECT_EQ(detail::deno_output_fence("-------"), std::nullopt);
}

/// One green run per runtime whose tests log the vocabulary the runner uses
/// for failures: bun's cross and an "error:" line with a stack, deno's
/// FAILURES and ERRORS headers inside its output fences. None of it is the
/// runner speaking, so none of it may reach the summary.
/// Exact output for each consolidated capture. The targeted assertions
/// above say why each element matters; this catches anything else moving.
TEST(err_test_runner, test_golden_output_for_each_runtime) {
  struct Case {
    TestEcosystem eco;
    std::string raw;
    std::string expected;
  };
  const std::vector<Case> cases = {
      {TestEcosystem::Bun, rtk::test::fixture("tests/fixtures/bun_test_green_raw.txt"),
       "SUMMARY:\n   3 pass\n   0 fail\n  Ran 3 tests across 1 file. [5.00ms]\n"},
      {TestEcosystem::Bun, rtk::test::fixture("tests/fixtures/bun_test_failures_raw.txt"),
       std::string(
           "[FAIL] FAILURES:\n"
           "  \u2717 t2 fails [0.13ms]\n"
           "  \u2717 t4 fails too [0.03ms]\n"
           "  \u2717 t5 throws [0.02ms]\n"
           "  \u2717 t6 times out [150.10ms]\n"
           "  error: expect(received).toBe(expected)\n"
           "  Expected: 3\n"
           "  Received: 2\n"
           "  at <anonymous> (/home/user/project/fails.test.ts:3:40)\n"
           "  error: expect(received).toBe(expected)\n"
           "  Expected: 4\n"
           "  Received: 3\n"
           "  at <anonymous> (/home/user/project/fails.test.ts:8:55)\n"
           "  error: boom: connection refused\n"
           "  at <anonymous> (/home/user/project/fails.test.ts:9:69)\n"
           "  error: Test \"t6 times out\" timed out after 150ms\n"
           "\n"
           "SUMMARY:\n"
           "   2 pass\n"
           "   1 skip\n"
           "   1 todo\n"
           "   4 fail\n"
           "  Ran 8 tests across 1 file. [157.00ms]\n")},
      {TestEcosystem::Deno, rtk::test::fixture("tests/fixtures/deno_test_green_raw.txt"),
       "SUMMARY:\n  ok | 2 passed | 0 failed (1ms)\n"},
      {TestEcosystem::Deno, rtk::test::fixture("tests/fixtures/deno_test_failures_raw.txt"),
       std::string(
           "[FAIL] FAILURES:\n"
           "  plain assertion => ./fails_test.ts:2:6\n"
           "  arrow in message => ./fails_test.ts:3:6\n"
           "  error: AssertionError: Values are not equal.\n"
           "  [Diff] Actual / Expected\n"
           "  -   1\n"
           "  +   2\n"
           "  error: AssertionError: Values are not equal: handler (a) => b must match\n"
           "  [Diff] Actual / Expected\n"
           "  -   x\n"
           "  +   y\n"
           "\n"
           "SUMMARY:\n"
           "  FAILED | 3 passed | 2 failed (15ms)\n")},
  };
  for (const auto& c : cases) {
    EXPECT_EQ(detail::extract_test_summary(c.raw, c.eco), c.expected)
        << "ecosystem " << static_cast<int>(c.eco);
  }
}

TEST(err_test_runner, test_a_green_run_is_never_reported_red) {
  struct Case {
    TestEcosystem eco;
    std::string raw;
    std::string_view ok_marker;
  };
  const std::vector<Case> cases = {
      {TestEcosystem::Bun, rtk::test::fixture("tests/fixtures/bun_test_green_raw.txt"), "0 fail"},
      {TestEcosystem::Deno, rtk::test::fixture("tests/fixtures/deno_test_green_raw.txt"),
       "0 failed"},
  };
  for (const auto& c : cases) {
    const std::string out = detail::extract_test_summary(c.raw, c.eco);
    const int eco = static_cast<int>(c.eco);
    EXPECT_TRUE(out.find("[FAIL]") == std::string::npos) << eco << ": " << out;
    EXPECT_TRUE(out.find(c.ok_marker) != std::string::npos) << eco << ": " << out;
    // Nothing a test logged may be quoted back as a diagnostic.
    for (std::string_view logged : {"optional dep", "legacy fixture header", "only a log line"}) {
      EXPECT_TRUE(out.find(logged) == std::string::npos)
          << eco << " leaked " << logged << ": " << out;
    }
  }
}

/// Lines of the coverage table in a raw bun run: from the header to the
/// blank line that closes it.
size_t coverage_table_lines(std::string_view raw) {
  const std::vector<std::string_view> lines = rtk::str::lines(raw);
  size_t i = 0;
  while (i < lines.size() && !detail::BUN_COVERAGE_HEADER().is_match(rtk::str::trim(lines[i]))) {
    i++;
  }
  size_t count = 0;
  while (i < lines.size() && !rtk::str::trim(lines[i]).empty()) {
    count++;
    i++;
  }
  return count;
}

/// Table lines in a filtered summary: the rows carry the column rule, and
/// the overflow notice and the counts never do.
size_t shown_table_lines(std::string_view out) {
  size_t count = 0;
  for (std::string_view l : rtk::str::lines(out)) {
    if (rtk::str::contains(l, '|')) count++;
  }
  return count;
}

/// The coverage table of a raw bun run, header to closing rule.
std::vector<std::string_view> coverage_table_of(std::string_view raw) {
  const std::vector<std::string_view> lines = rtk::str::lines(raw);
  size_t i = 0;
  while (i < lines.size() && !detail::BUN_COVERAGE_HEADER().is_match(rtk::str::trim(lines[i]))) {
    i++;
  }
  std::vector<std::string_view> table;
  while (i < lines.size() && !rtk::str::trim(lines[i]).empty()) {
    table.push_back(lines[i]);
    i++;
  }
  return table;
}

/// The table lines of a filtered summary, with the two-space indent the
/// summary adds stripped back off, ready to compare with bun's own.
std::vector<std::string_view> shown_table_of(std::string_view out) {
  std::vector<std::string_view> table;
  for (std::string_view l : rtk::str::lines(out)) {
    if (rtk::str::contains(l, '|')) {
      table.push_back(rtk::str::strip_prefix(l, "  ").value_or(l));
    }
  }
  return table;
}

/// `--bail` aborts the run, and bun prints no count lines when it does.
/// Without the notice the summary reads as a complete run of however many
/// tests happened to execute before the abort.
TEST(err_test_runner, test_bun_bail_notice_survives) {
  const std::string out = detail::extract_test_summary(
      rtk::test::fixture("tests/fixtures/bun_test_bail_raw.txt"), TestEcosystem::Bun);
  EXPECT_TRUE(out.find("Bailed out after 1 failure") != std::string::npos) << out;
  EXPECT_TRUE(out.find("Ran 2 tests") != std::string::npos) << out;
  EXPECT_TRUE(out.find("wrong sum") != std::string::npos) << out;
}

/// The coverage table is the answer to `--coverage`; dropping it means the
/// flag silently does nothing.
TEST(err_test_runner, test_bun_coverage_table_survives) {
  const std::string out = detail::extract_test_summary(
      rtk::test::fixture("tests/fixtures/bun_test_coverage_raw.txt"), TestEcosystem::Bun);
  EXPECT_TRUE(out.find("% Funcs") != std::string::npos && out.find("% Lines") != std::string::npos)
      << out;
  EXPECT_TRUE(out.find("All files") != std::string::npos) << out;
  EXPECT_TRUE(out.find("src/math.ts") != std::string::npos) << out;
  // Column alignment is the table; the rows go through untrimmed.
  EXPECT_TRUE(out.find("-------------|---------|") != std::string::npos) << out;
  // The counts still come through alongside it
  EXPECT_TRUE(out.find("2 fail") != std::string::npos) << out;
  // A table this small is under the cap, so nothing is announced as dropped.
  EXPECT_TRUE(out.find("more files") == std::string::npos) << out;
}

/// Bun sorts the table by path, so a plain head of it keeps whichever files
/// come first alphabetically. This run is 40 covered files plus `src/zeta.ts`
/// at 50% funcs, last in the sort: the row the flag was passed for.
TEST(err_test_runner, test_bun_coverage_table_is_capped_and_keeps_the_gap) {
  const std::string raw = rtk::test::fixture("tests/fixtures/bun_test_coverage_wide_raw.txt");
  const std::string out = detail::extract_test_summary(raw, TestEcosystem::Bun);

  const size_t table_lines = coverage_table_lines(raw);
  EXPECT_TRUE(table_lines > detail::MAX_BUN_COVERAGE_ROWS) << "fixture under the cap";

  // Exactly the cap is shown: one fewer or three more both have to fail.
  EXPECT_EQ(shown_table_lines(out), detail::MAX_BUN_COVERAGE_ROWS) << "cap not held:\n" << out;
  // The notice appears once, and accounts for every line not shown.
  EXPECT_EQ(rtk::str::matches_count(out, "more files"), 1u) << out;
  EXPECT_TRUE(out.find(fmt::format("... +{} more files",
                                   table_lines - detail::MAX_BUN_COVERAGE_ROWS)) !=
              std::string::npos)
      << out;
  // The structure and the gap row survive; covered files give way to it.
  EXPECT_TRUE(out.find("% Funcs") != std::string::npos) << out;
  EXPECT_TRUE(out.find("All files    |   98.78") != std::string::npos) << out;
  EXPECT_TRUE(out.find("src/zeta.ts |   50.00 |   33.33 | 5-8") != std::string::npos) << out;
  EXPECT_TRUE(out.find("src/f39.ts") == std::string::npos) << out;
  // And the counts outside the table are untouched by any of it.
  EXPECT_TRUE(out.find("41 pass") != std::string::npos) << out;
  EXPECT_TRUE(out.find("Ran 41 tests") != std::string::npos) << out;
}

/// A 16-file project is exactly 20 table lines, which is the cap: the
/// table is whole, so there is nothing to announce.
TEST(err_test_runner, test_bun_coverage_table_at_the_cap_announces_nothing) {
  const std::string raw = rtk::test::fixture("tests/fixtures/bun_test_coverage_at_cap_raw.txt");
  EXPECT_EQ(coverage_table_lines(raw), detail::MAX_BUN_COVERAGE_ROWS) << "fixture";

  const std::string out = detail::extract_test_summary(raw, TestEcosystem::Bun);
  EXPECT_EQ(shown_table_of(out), coverage_table_of(raw)) << out;
  EXPECT_TRUE(out.find("more files") == std::string::npos) << "nothing was dropped:\n" << out;
}

/// When every row reports a gap there is nothing cheaper to drop, so the
/// cap falls back to bun's own order. The structure still comes first:
/// both rules and the aggregate are what make the rest readable.
TEST(err_test_runner, test_bun_coverage_cap_keeps_bun_order_when_every_row_has_a_gap) {
  const std::string raw =
      rtk::test::fixture("tests/fixtures/bun_test_coverage_all_partial_raw.txt");
  const std::vector<std::string_view> table = coverage_table_of(raw);
  EXPECT_TRUE(table.size() > detail::MAX_BUN_COVERAGE_ROWS) << "fixture under the cap";

  const std::string out = detail::extract_test_summary(raw, TestEcosystem::Bun);

  // Bun's first 19 lines, then the closing rule it printed last.
  std::vector<std::string_view> expected(table.begin(),
                                         table.begin() + (detail::MAX_BUN_COVERAGE_ROWS - 1));
  expected.push_back(table[table.size() - 1]);
  EXPECT_EQ(shown_table_of(out), expected) << out;

  EXPECT_EQ(rtk::str::matches_count(out, "more files"), 1u) << out;
  EXPECT_TRUE(out.find(fmt::format("... +{} more files",
                                   table.size() - detail::MAX_BUN_COVERAGE_ROWS)) !=
              std::string::npos)
      << out;
}

/// Reads back what a recovery hint names, the way a caller following it
/// would: the recall entry, or the file the tee branch wrote.
std::string follow_recovery_hint(std::string_view out) {
  std::optional<std::string_view> hint;
  for (std::string_view l : rtk::str::lines(out)) {
    if (rtk::str::contains(l, "rtk recall ") || rtk::str::contains(l, "tail -n +1 ")) {
      hint = l;
      break;
    }
  }
  if (!hint.has_value()) {
    rtk::panic(fmt::format("no recovery hint for the hidden rows:\n{}", out));
  }

  const std::vector<std::string_view> recall = rtk::str::split(*hint, "rtk recall ");
  if (recall.size() > 1) {
    const std::string hash(rtk::str::trim(rtk::str::trim_end_matches(recall[1], ']')));
    // `#[cfg(test)]`, and private in Rust: `use super::*` reached it the same way.
    auto content = rtk::core::retriever::detail::recalled_content(hash);
    if (!content.has_value()) {
      rtk::panic(fmt::format("the hint names recall entry {}, which is gone", hash));
    }
    return *content;
  }

  const std::vector<std::string_view> tail_parts = rtk::str::split(*hint, "tail -n +1 ");
  if (tail_parts.size() <= 1) {
    rtk::panic(fmt::format("unreadable hint: {}", *hint));
  }
  // Tee mode prints the path under `~`, which is the test's own root here.
  std::string_view shown = rtk::str::trim(rtk::str::trim_end_matches(tail_parts[1], ']'));
  shown = rtk::str::trim_matches(shown, '"');
  rtk::PathBuf path;
  if (auto tail = rtk::str::strip_prefix(shown, "~/"); tail.has_value()) {
    auto home = rtk::core::user_dirs::home();
    if (!home.has_value()) {
      rtk::panic(fmt::format("no home to resolve {} against", shown));
    }
    path = home->join(rtk::Path(*tail));
  } else if (auto tail2 = rtk::str::strip_prefix(shown, "$HOME/"); tail2.has_value()) {
    auto home = rtk::core::user_dirs::home();
    if (!home.has_value()) {
      rtk::panic(fmt::format("no home to resolve {} against", shown));
    }
    path = home->join(rtk::Path(*tail2));
  } else {
    path = rtk::PathBuf(std::string(shown));
  }
  auto text = rtk::fs::read_to_string(path);
  if (text.is_err()) {
    rtk::panic(fmt::format("the hint names {}, which did not open: {}", path.display(),
                           std::move(text).error().to_string()));
  }
  return std::move(text).value();
}

/// Following the hint has to return the dropped rows themselves, all of
/// them and in order. Which mode is active decides what the hint names, so
/// the test follows whichever one it got.
TEST(err_test_runner, test_bun_hidden_coverage_rows_are_recoverable) {
  const std::string raw = rtk::test::fixture("tests/fixtures/bun_test_coverage_wide_raw.txt");
  const std::vector<std::string_view> table = coverage_table_of(raw);

  // A root of its own: the entry this writes is the one it reads back.
  auto home = rtk::core::test_isolation::tempdir();
  std::string out;
  std::string recovered;
  std::tie(out, recovered) = rtk::core::test_isolation::with_root(home.path(), [&]() {
    std::string summarized = detail::extract_test_summary(raw, TestEcosystem::Bun);
    std::string read_back = follow_recovery_hint(summarized);
    return std::make_pair(std::move(summarized), std::move(read_back));
  });

  const std::vector<std::string_view> shown = shown_table_of(out);
  std::vector<std::string_view> hidden;
  for (std::string_view l : table) {
    bool is_shown = false;
    for (std::string_view s : shown) {
      if (s == l) {
        is_shown = true;
        break;
      }
    }
    if (!is_shown) hidden.push_back(l);
  }
  EXPECT_EQ(hidden.size(), table.size() - detail::MAX_BUN_COVERAGE_ROWS)
      << "the cap dropped something other than what it announced:\n" << out;

  EXPECT_EQ(rtk::str::lines(recovered), hidden)
      << "what the hint returns is not the rows that were dropped";
}

/// A source frame with `||` in it must not read as a table row: that is
/// what tracking the table by header rather than by column count buys.
TEST(err_test_runner, test_bun_source_frame_with_pipes_is_not_coverage) {
  const std::string raw = std::string(
      "bun test v1.3.14 (0d9b296a)\n"
      "\n"
      "app.test.ts:\n"
      "3 | const name = user.name || user.nick || \"anon\";\n"
      "                            ^\n"
      "error: expect(received).toBe(expected)\n"
      "Expected: \"anon\"\n"
      "Received: \"nick\"\n"
      "      at <anonymous> (/home/user/project/app.test.ts:3:20)\n"
      "(fail) resolves the name [0.21ms]\n"
      "\n"
      " 0 pass\n"
      " 1 fail\n"
      "Ran 1 tests across 1 file. [8.00ms]\n");
  const std::string out = detail::extract_test_summary(raw, TestEcosystem::Bun);
  EXPECT_TRUE(out.find("resolves the name") != std::string::npos) << out;
  EXPECT_TRUE(out.find("Expected: \"anon\"") != std::string::npos) << out;
  EXPECT_TRUE(out.find("Received: \"nick\"") != std::string::npos) << out;
  EXPECT_TRUE(out.find("% Funcs") == std::string::npos) << "no table here:\n" << out;
}

/// Snapshot reporting: the "+1 added" line and the count variant that
/// replaces the plain expect() line.
TEST(err_test_runner, test_bun_snapshot_lines_survive) {
  const std::string added = detail::extract_test_summary(
      rtk::test::fixture("tests/fixtures/bun_test_snapshot_raw.txt"), TestEcosystem::Bun);
  EXPECT_TRUE(added.find("snapshots: +1 added") != std::string::npos) << added;

  const std::string counted = detail::extract_test_summary(
      rtk::test::fixture("tests/fixtures/bun_test_coverage_raw.txt"), TestEcosystem::Bun);
  EXPECT_TRUE(counted.find("1 snapshots,") != std::string::npos) << counted;
  // The same mixed run carries skip and todo alongside the snapshot line.
  EXPECT_TRUE(added.find("1 skip") != std::string::npos) << added;
  EXPECT_TRUE(added.find("1 todo") != std::string::npos) << added;
}

/// A run killed mid-flight (SIGKILL) prints the banner and nothing else:
/// no counts, no markers. The raw-tail fallback has to surface that, or an
/// aborted run reads as a silent success.
TEST(err_test_runner, test_bun_killed_run_is_not_reported_as_a_pass) {
  const std::string out = detail::extract_test_summary(
      rtk::test::fixture("tests/fixtures/bun_test_crash_raw.txt"), TestEcosystem::Bun);
  EXPECT_TRUE(out.find("bun test v1.3.14") != std::string::npos) << out;
  EXPECT_TRUE(out.find("pass") == std::string::npos) << out;
  EXPECT_TRUE(out.find("SUMMARY:") == std::string::npos) << out;
}

/// 40 failures in one run: the cap keeps ten and counts the rest, and the
/// footer still says how many tests actually ran.
TEST(err_test_runner, test_bun_failure_cap_counts_what_it_drops) {
  const std::string raw = rtk::test::fixture("tests/fixtures/bun_test_many_failures_raw.txt");
  const std::string out = detail::extract_test_summary(raw, TestEcosystem::Bun);
  EXPECT_TRUE(out.find("(fail) case 0") != std::string::npos) << out;
  EXPECT_TRUE(out.find(fmt::format("+{} more failures", 40 - detail::MAX_RUNNER_FAILURES)) !=
              std::string::npos)
      << out;
  EXPECT_TRUE(out.find("40 fail") != std::string::npos) << out;
  EXPECT_TRUE(out.find("Ran 40 tests") != std::string::npos) << out;

  const double savings =
      100.0 - (static_cast<double>(count_tokens(out)) / static_cast<double>(count_tokens(raw)) *
               100.0);
  EXPECT_TRUE(savings >= 60.0) << "got " << fmt::format("{:.1f}", savings) << "%";
}

/// One red run per runtime carrying every failure shape at once.
TEST(err_test_runner, test_a_red_run_keeps_each_failure_and_its_reason) {
  const std::string bun = detail::extract_test_summary(
      rtk::test::fixture("tests/fixtures/bun_test_failures_raw.txt"), TestEcosystem::Bun);
  EXPECT_TRUE(bun.find("[FAIL]") != std::string::npos) << bun;
  // Assertion failures: marker, expected/received, and the frame locating it.
  EXPECT_TRUE(bun.find("t2 fails") != std::string::npos) << bun;
  EXPECT_TRUE(bun.find("Expected: 3") != std::string::npos) << bun;
  EXPECT_TRUE(bun.find("Received: 2") != std::string::npos) << bun;
  EXPECT_TRUE(bun.find("fails.test.ts:3:40") != std::string::npos) << bun;
  // A thrown error, and a timeout, which carries no frame at all.
  EXPECT_TRUE(bun.find("boom: connection refused") != std::string::npos) << bun;
  EXPECT_TRUE(bun.find("timed out after 150ms") != std::string::npos) << bun;
  // Counts, including skip and todo.
  EXPECT_TRUE(bun.find("4 fail") != std::string::npos) << bun;
  EXPECT_TRUE(bun.find("1 skip") != std::string::npos) << bun;
  EXPECT_TRUE(bun.find("1 todo") != std::string::npos) << bun;
  // Echoed source context, and a line a passing test logged between two
  // real failures, both stay out.
  EXPECT_TRUE(bun.find("test(\"t1 passes\"") == std::string::npos) << bun;
  EXPECT_TRUE(bun.find("logged between real failures") == std::string::npos) << bun;

  const std::string deno = detail::extract_test_summary(
      rtk::test::fixture("tests/fixtures/deno_test_failures_raw.txt"), TestEcosystem::Deno);
  EXPECT_TRUE(deno.find("[FAIL]") != std::string::npos) << deno;
  EXPECT_TRUE(deno.find("AssertionError") != std::string::npos) << deno;
  EXPECT_TRUE(deno.find("[Diff]") != std::string::npos) << deno;
  // An arrow inside an assertion message must not read as an entry header
  // and end the diagnostic it belongs to.
  EXPECT_TRUE(deno.find("handler (a) => b must match") != std::string::npos) << deno;
  EXPECT_TRUE(deno.find("-   x") != std::string::npos) << deno;
  EXPECT_TRUE(deno.find("+   y") != std::string::npos) << deno;
  EXPECT_TRUE(deno.find("2 failed") != std::string::npos) << deno;
}

TEST(err_test_runner, test_red_run_savings_on_either_runtime) {
  struct Case {
    TestEcosystem eco;
    std::string raw;
  };
  const std::vector<Case> cases = {
      {TestEcosystem::Bun, rtk::test::fixture("tests/fixtures/bun_test_failures_raw.txt")},
      {TestEcosystem::Deno, rtk::test::fixture("tests/fixtures/deno_test_failures_raw.txt")},
  };
  for (const auto& c : cases) {
    const std::string out = detail::extract_test_summary(c.raw, c.eco);
    const double savings = 100.0 - (static_cast<double>(count_tokens(out)) /
                                    static_cast<double>(count_tokens(c.raw)) * 100.0);
    EXPECT_TRUE(savings >= 20.0)
        << static_cast<int>(c.eco) << ": got " << fmt::format("{:.1f}", savings) << "%";
  }
}

TEST(err_test_runner, test_deno_typecheck_error_keeps_its_code_and_location) {
  // A type error aborts the run before any test executes: deno prints no
  // FAILURES section and no "error:"-introduced diagnostic, so the TS code
  // and the frame under it are all there is to report.
  const std::string raw = rtk::test::fixture("tests/fixtures/deno_test_typecheck_raw.txt");
  const std::string out = detail::extract_test_summary(raw, TestEcosystem::Deno);
  EXPECT_TRUE(out.find("TS2322 [ERROR]") != std::string::npos) << out;
  EXPECT_TRUE(out.find("typ_test.ts:1:7") != std::string::npos) << out;
  // The echoed source and its caret stay out, as they do for bun.
  EXPECT_TRUE(out.find("const n: number") == std::string::npos) << out;
}

TEST(err_test_runner, test_consecutive_stack_free_failures_do_not_merge) {
  // Deno leak failures carry no "at " frame, so nothing but the next
  // entry header closes the block.
  const std::string raw = rtk::test::fixture("tests/fixtures/deno_test_twoleak_raw.txt");
  const std::string out = detail::extract_test_summary(raw, TestEcosystem::Deno);
  EXPECT_EQ(rtk::str::matches_count(out, "t3 leaks =>"), 1u) << out;
  EXPECT_TRUE(out.find("FAILED | 1 passed | 2 failed") != std::string::npos) << out;
  EXPECT_TRUE(out.find("error: Test failed") == std::string::npos) << out;
}

TEST(err_test_runner, test_module_load_error_survives_on_either_runtime) {
  // Bun reports counts and no failure marker, deno reports neither, so
  // the two reach the user by different paths. Both must say why.
  const std::string bun = detail::extract_test_summary(
      rtk::test::fixture("tests/fixtures/bun_test_load_error_raw.txt"), TestEcosystem::Bun);
  EXPECT_TRUE(bun.find("Cannot find module") != std::string::npos) << bun;
  const std::string deno = detail::extract_test_summary(
      rtk::test::fixture("tests/fixtures/deno_test_load_error_raw.txt"), TestEcosystem::Deno);
  EXPECT_TRUE(deno.find("Module not found") != std::string::npos) << deno;
}

TEST(err_test_runner, test_ecosystem_detect_first_match_wins) {
  // "cargo test" contains "go test" as a substring; the enum makes
  // that co-firing unrepresentable.
  EXPECT_EQ(detect("cargo test --all"), TestEcosystem::Cargo);
  EXPECT_EQ(detect("go test ./..."), TestEcosystem::Go);
  EXPECT_EQ(detect("bun test"), TestEcosystem::Bun);
  EXPECT_EQ(detect("deno test --allow-read"), TestEcosystem::Deno);
  EXPECT_EQ(detect("pytest -x"), TestEcosystem::Pytest);
  EXPECT_EQ(detect("npm test"), TestEcosystem::Jest);
  EXPECT_EQ(detect("make check"), TestEcosystem::Unknown);
}

TEST(err_test_runner, test_bun_count_line_anchoring) {
  EXPECT_TRUE(detail::is_bun_count_line("6 pass"));
  EXPECT_TRUE(detail::is_bun_count_line("0 fail"));
  EXPECT_TRUE(detail::is_bun_count_line("1 skip"));
  EXPECT_TRUE(detail::is_bun_count_line("1 todo"));
  // Echoed source naming a test "fails"/"passes" must not match.
  EXPECT_FALSE(detail::is_bun_count_line(
      "3 | test(\"t2 fails\", () => { expect(1 + 1).toBe(3); });"));
  EXPECT_FALSE(detail::is_bun_count_line("pass"));
  EXPECT_FALSE(detail::is_bun_count_line("6 passing"));
  EXPECT_FALSE(detail::is_bun_count_line("x fail"));
  EXPECT_FALSE(detail::is_bun_count_line("10 expect() calls"));
}

}  // namespace
}  // namespace rtk::core::runner
