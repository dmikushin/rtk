// Tests for cpp/src/cmds/dotnet/dotnet_cmd.cpp, translated from the
// `#[cfg(test)] mod tests` of src/cmds/dotnet/dotnet_cmd.rs.
// Inputs, assertions and assertion messages are the Rust ones.
//
// Two mappings differ from the Rust and are stated once here:
//  * `PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests")...` (the `format_fixture`
//    helper) is a path to a repository file. `rtk::test::fixture` returns a file's
//    *contents*, so `format_fixture` writes those contents into a test-local temp file
//    and hands back its path — the report parsers are the thing under test, and they
//    take a path either way.
//  * `stdins::set_mtime` in the Rust is `File::options().write(true).open(p)?
//    .set_modified(t)`. compat/fs has no `set_modified`, so the same effect is
//    `futimens` on the already-open descriptor.

#include "cmds/dotnet/dotnet_cmd.hpp"

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/runner.hpp"
#include "core/test_isolation.hpp"
#include "support/fixture.hpp"

#include <fcntl.h>
#include <sys/stat.h>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace rtk::cmds::dotnet::dotnet_cmd {

using binlog::BinlogIssue;
using binlog::BuildSummary;
using binlog::FailedTest;
using binlog::RestoreSummary;
using binlog::TestSummary;

namespace {

using rtk::core::arg_tokenizer::Token;
using rtk::core::arg_tokenizer::TokenKind;
using rtk::core::arg_tokenizer::ValueSpec;

std::vector<std::string> owned(const std::vector<std::string_view>& args) {
  std::vector<std::string> out;
  out.reserve(args.size());
  for (std::string_view a : args) out.emplace_back(a);
  return out;
}

/// `File::options().write(true).open(path)?.set_modified(time)` — see the file header.
void set_mtime(const rtk::Path& path, rtk::SystemTime time) {
  rtk::fs::OpenOptions options;
  options.write = true;
  rtk::fs::File file = options.open(path).expect("open for mtime");

  const int64_t ns = time.unix_nanos();
  struct timespec times[2];
  times[0].tv_sec = static_cast<time_t>(ns / 1000000000ll);
  times[0].tv_nsec = static_cast<long>(ns % 1000000000ll);
  times[1] = times[0];
  if (futimens(file.fd(), times) != 0) rtk::panic("set mtime");
}

std::vector<std::string> build_dotnet_args_for_test(std::string_view subcommand,
                                                    const std::vector<std::string>& args,
                                                    bool with_trx) {
  const rtk::Path binlog_path("/tmp/test.binlog");
  const std::optional<rtk::Path> trx_results_dir =
      with_trx ? std::optional<rtk::Path>(rtk::Path("/tmp/test results")) : std::nullopt;

  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  const detail::TestRunnerMode runner_mode =
      subcommand == "test" ? detail::detect_test_runner_mode(tokens)
                           : detail::TestRunnerMode::Classic;
  return detail::build_effective_dotnet_args(subcommand, args, tokens, binlog_path,
                                             trx_results_dir ? &*trx_results_dir : nullptr,
                                             runner_mode);
}

std::string trx_with_counts(size_t total, size_t passed, size_t failed) {
  return fmt::format(
      R"re(<?xml version="1.0" encoding="utf-8"?>
<TestRun xmlns="http://microsoft.com/schemas/VisualStudio/TeamTest/2010">
  <ResultSummary outcome="Completed">
    <Counters total="{}" executed="{}" passed="{}" failed="{}" error="0" />
  </ResultSummary>
</TestRun>)re",
      total, total, passed, failed);
}

/// The Rust `format_fixture(name)`: a path to `tests/fixtures/dotnet/<name>`, here a
/// temp file holding `rtk::test::fixture`'s contents. The `TempDir` must outlive the use.
class FormatFixture {
 public:
  explicit FormatFixture(const std::string& name)
      : dir_(rtk::core::test_isolation::tempdir()),
        path_(dir_.path().join(rtk::Path(name))) {
    rtk::fs::write(path_, rtk::test::fixture("tests/fixtures/dotnet/" + name))
        .expect("write fixture");
  }
  const rtk::Path& path() const { return path_; }

 private:
  rtk::core::test_isolation::TempDir dir_;
  rtk::PathBuf path_;
};

/// `tokenize_dotnet_args(&args)` with `args` owned here: the tokens' `text` views point
/// into it, so every use has to happen inside `body`. The Rust tests write the slice
/// inline (`tokenize_dotnet_args(&["--x".to_string()])`); this is that call with the
/// vector given a lifetime the tokens cannot outlive.
template <typename F>
auto with_dotnet_tokens(std::initializer_list<std::string_view> args, F&& body) {
  const std::vector<std::string> owned_args(args.begin(), args.end());
  return std::forward<F>(body)(detail::tokenize_dotnet_args(owned_args));
}

bool contains(const std::vector<std::string>& haystack, std::string_view needle) {
  return std::find(haystack.begin(), haystack.end(), needle) != haystack.end();
}

size_t count_equal(const std::vector<std::string>& haystack, std::string_view needle) {
  size_t n = 0;
  for (const std::string& s : haystack) {
    if (s == needle) n++;
  }
  return n;
}

/// `windows(2).any(|w| w == ["a", "b"])`, and `position` of such a window.
bool has_pair(const std::vector<std::string>& args, std::string_view first,
              std::string_view second) {
  for (size_t i = 0; i + 1 < args.size(); i++) {
    if (args[i] == first && args[i + 1] == second) return true;
  }
  return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// Usage routing
// ---------------------------------------------------------------------------

TEST(dotnet_cmd, dotnet_routes_a_usage_request_to_the_unfiltered_path) {
  const auto route = [](std::string_view sub, const std::vector<std::string_view>& a)
      -> std::optional<std::vector<std::string>> { return detail::help_forward(sub, owned(a)); };
  EXPECT_EQ(route("build", {"--help"}), (std::optional<std::vector<std::string>>{
                                            std::vector<std::string>{"build", "--help"}}));
  EXPECT_EQ(route("format", {"-?"}), (std::optional<std::vector<std::string>>{
                                         std::vector<std::string>{"format", "-?"}}));
  EXPECT_EQ(route("test", {"/?"}).has_value() ? 2 : 0, 2);
  EXPECT_EQ(route("build", {"-c", "Release"}), std::nullopt);
  EXPECT_EQ(route("test", {}), std::nullopt);
}

TEST(dotnet_cmd, forwarded_dotnet_args_keeps_the_subcommand_rtk_routed_on) {
  const auto argv = [](std::string_view sub, const std::vector<std::string_view>& a) {
    return detail::forwarded_dotnet_args(sub, owned(a));
  };
  EXPECT_EQ(argv("format", {"--help"}), (std::vector<std::string>{"format", "--help"}));
  EXPECT_EQ(argv("build", {"-?"}), (std::vector<std::string>{"build", "-?"}));
  EXPECT_EQ(argv("test", {"/?"}), (std::vector<std::string>{"test", "/?"}));
}

TEST(dotnet_cmd, dotnet_help_is_recognised_in_every_spelling) {
  const std::vector<std::vector<std::string_view>> forms = {
      {"build", "--help"}, {"build", "-h"}, {"build", "-?"}, {"build", "/?"}, {"test", "-?"},
  };
  for (const std::vector<std::string_view>& form : forms) {
    EXPECT_TRUE(rtk::core::runner::requests_help_args("dotnet", owned(form)));
  }
  EXPECT_FALSE(rtk::core::runner::requests_help_args("dotnet", owned({"build", "-c", "Release"})));
}

TEST(dotnet_cmd, test_has_binlog_arg_detects_variants) {
  EXPECT_TRUE(with_dotnet_tokens({"-bl:my.binlog"}, [&](std::span<const Token> ts_) { return detail::has_binlog_arg(ts_); }));
  EXPECT_TRUE(with_dotnet_tokens({"/bl"}, [&](std::span<const Token> ts_) { return detail::has_binlog_arg(ts_); }));
  EXPECT_FALSE(with_dotnet_tokens({"--configuration", "Release"}, [&](std::span<const Token> ts_) { return detail::has_binlog_arg(ts_); }));
  // `/r` is MSBuild's boolean restore, not dotnet's `-r <rid>`: if it swallowed the next
  // arg, RTK would inject a second -bl on top of the user's own.
  EXPECT_TRUE(with_dotnet_tokens({"/r", "-bl:my.binlog"}, [&](std::span<const Token> ts_) { return detail::has_binlog_arg(ts_); }));
}

TEST(dotnet_cmd, test_double_dash_only_flags_reject_single_dash_and_slash_spellings) {
  {
    const std::vector<std::string> args = {"-results-directory", "/tmp/out"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_FALSE(detail::has_results_directory_arg(tokens, detail::TestRunnerMode::Classic));
    EXPECT_EQ(detail::extract_results_directory_arg(tokens, detail::TestRunnerMode::Classic),
              std::nullopt);
  }
  {
    const std::vector<std::string> args = {"/results-directory", "/tmp/out"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_FALSE(detail::has_results_directory_arg(tokens, detail::TestRunnerMode::Classic));
  }
  EXPECT_FALSE(with_dotnet_tokens({"-report", "/tmp/r.json"}, [&](std::span<const Token> ts_) { return detail::has_report_arg(ts_); }));
  EXPECT_EQ(with_dotnet_tokens({"-report", "/tmp/r.json"}, [&](std::span<const Token> ts_) { return detail::extract_report_arg(ts_); }),
            std::nullopt);
  EXPECT_FALSE(with_dotnet_tokens({"-report-trx"}, [&](std::span<const Token> ts_) { return detail::has_report_trx_arg(ts_); }));
  EXPECT_FALSE(with_dotnet_tokens({"-verify-no-changes"}, [&](std::span<const Token> ts_) { return detail::has_verify_no_changes_arg(ts_); }));
  EXPECT_FALSE(with_dotnet_tokens({"-write"}, [&](std::span<const Token> ts_) { return detail::has_write_mode_override(ts_); }));

  // The canonical "--" forms still work.
  {
    const std::vector<std::string> args = {"--results-directory", "/tmp/out"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_TRUE(detail::has_results_directory_arg(tokens, detail::TestRunnerMode::Classic));
  }
}

// ---------------------------------------------------------------------------
// Output formatting
// ---------------------------------------------------------------------------

TEST(dotnet_cmd, test_format_build_output_includes_errors_and_warnings) {
  const BuildSummary summary{
      false,
      2,
      {BinlogIssue{"CS0103", "src/Program.cs", 42, 15, "The name 'foo' does not exist"}},
      {BinlogIssue{"CS0219", "src/Program.cs", 25, 10, "Variable 'x' is assigned but never used"}},
      std::optional<std::string>("00:00:04.20"),
  };

  const std::string output = detail::format_build_output(summary, rtk::Path("/tmp/build.binlog"));
  EXPECT_TRUE(rtk::str::contains(output, "dotnet build: 2 projects, 1 errors, 1 warnings"));
  EXPECT_TRUE(rtk::str::contains(output, "error CS0103"));
  EXPECT_TRUE(rtk::str::contains(output, "warning CS0219"));
}

TEST(dotnet_cmd, test_format_test_output_shows_failures) {
  const TestSummary summary{
      10,
      1,
      0,
      11,
      1,
      {FailedTest{"MyTests.ShouldFail", {"Assert.Equal failure"}}},
      std::optional<std::string>("1 s"),
  };

  const std::string output =
      detail::format_test_output(summary, {}, {}, rtk::Path("/tmp/test.binlog"));
  EXPECT_TRUE(rtk::str::contains(output, "10 passed, 1 failed"));
  EXPECT_TRUE(rtk::str::contains(output, "MyTests.ShouldFail"));
}

// Regression tests for issue #2501: on failing test runs the raw stdout was
// prepended in front of the filtered `Failed Tests:` section, duplicating every
// failure block (+65% vs raw). `test_needs_raw_fallback` must suppress the raw
// prepend when the structured section already carries failure detail, while
// keeping it when the filter couldn't capture the failures.

TEST(dotnet_cmd, test_needs_raw_fallback_false_when_failures_have_detail) {
  // Every reported failure was parsed and carries detail: the structured
  // section stands alone, so the raw prepend is dropped (issue #2501).
  std::vector<FailedTest> failed_tests;
  for (int i = 0; i < 5; i++) {
    failed_tests.push_back(
        FailedTest{fmt::format("MyTests.Case{}", i), {"Assert.True() Failure"}});
  }
  const TestSummary summary{
      717,
      5,
      0,
      722,
      1,
      failed_tests,
      std::optional<std::string>("2 s"),
  };
  EXPECT_FALSE(detail::test_needs_raw_fallback(summary));
}

TEST(dotnet_cmd, test_needs_raw_fallback_true_when_parsed_list_incomplete) {
  // summary.failed reports 5, but only 3 blocks were parsed (each with
  // detail). The 2 missing failures live only in raw stdout — keep the
  // fallback so they aren't silently dropped.
  const TestSummary summary{
      717,
      5,
      0,
      722,
      1,
      {
          FailedTest{"MyTests.One", {"Assert.True() Failure"}},
          FailedTest{"MyTests.Two", {"Assert.Equal() Failure"}},
          FailedTest{"MyTests.Three", {"Assert.Null() Failure"}},
      },
      std::optional<std::string>("2 s"),
  };
  EXPECT_TRUE(detail::test_needs_raw_fallback(summary));
}

TEST(dotnet_cmd, test_needs_raw_fallback_true_when_no_failures_parsed) {
  // Build failure / crash: command failed but nothing landed in failed_tests.
  TestSummary summary;
  summary.failed = 1;
  summary.total = 1;
  EXPECT_TRUE(detail::test_needs_raw_fallback(summary));
}

TEST(dotnet_cmd, test_needs_raw_fallback_true_when_a_failure_lacks_detail) {
  // Self-closing <UnitTestResult> with no <ErrorInfo>: name only, no detail.
  TestSummary summary;
  summary.failed = 1;
  summary.total = 1;
  summary.failed_tests = {FailedTest{"MyTests.NoDetail", {}}};
  EXPECT_TRUE(detail::test_needs_raw_fallback(summary));
}

TEST(dotnet_cmd, test_compose_failure_output_drops_raw_when_no_fallback_needed) {
  // The raw stdout contains the inline failure; the filtered section also
  // contains it. With needs_raw_fallback=false, the failure must appear once.
  const std::string raw_stdout = "  failed MyTests.HasRestriction\n    Assert.True() Failure";
  const std::string filtered =
      "Failed Tests:\n  MyTests.HasRestriction\n    Assert.True() Failure\n\nfail dotnet test: "
      "717 passed, 5 failed";
  const std::string output =
      detail::compose_failure_output(false, false, raw_stdout, "", filtered);

  EXPECT_EQ(output, filtered);
  EXPECT_EQ(rtk::str::matches_count(output, "HasRestriction"), 1u);
}

TEST(dotnet_cmd, test_compose_failure_output_prepends_raw_when_fallback_needed) {
  const std::string raw_stdout = "Build FAILED.\n  Program.cs(1,1): error CS1002";
  const std::string filtered = "fail dotnet test: 0 passed, 1 failed";
  // command_success=false, needs_raw_fallback=true → raw is prepended.
  const std::string output =
      detail::compose_failure_output(false, true, raw_stdout, "", filtered);

  EXPECT_TRUE(rtk::str::starts_with(output, "Build FAILED."));
  EXPECT_TRUE(rtk::str::ends_with(output, filtered));
}

TEST(dotnet_cmd, test_compose_failure_output_uses_stderr_when_stdout_empty) {
  const std::string filtered = "fail dotnet test: 0 passed, 1 failed";
  const std::string output =
      detail::compose_failure_output(false, true, "   ", "boom on stderr", filtered);

  EXPECT_TRUE(rtk::str::starts_with(output, "boom on stderr"));
  EXPECT_TRUE(rtk::str::ends_with(output, filtered));
}

TEST(dotnet_cmd, test_compose_failure_output_returns_filtered_on_success) {
  const std::string filtered = "ok dotnet test: 722 tests passed";
  const std::string output =
      detail::compose_failure_output(true, true, "ignored raw", "ignored", filtered);
  EXPECT_EQ(output, filtered);
}

TEST(dotnet_cmd, test_format_test_output_surfaces_warnings) {
  const TestSummary summary{
      940,
      0,
      7,
      947,
      1,
      {},
      std::optional<std::string>("1 s"),
  };

  const std::vector<BinlogIssue> warnings = {
      BinlogIssue{"", "/sdk/Microsoft.TestPlatform.targets", 48, 5, "Violators:"}};

  const std::string output =
      detail::format_test_output(summary, {}, warnings, rtk::Path("/tmp/test.binlog"));
  EXPECT_TRUE(rtk::str::contains(output, "940 tests passed, 1 warnings"));
  EXPECT_TRUE(rtk::str::contains(output, "Warnings:"));
  EXPECT_TRUE(rtk::str::contains(output, "Microsoft.TestPlatform.targets"));
}

TEST(dotnet_cmd, test_format_test_output_surfaces_errors) {
  const TestSummary summary{
      939,
      1,
      7,
      947,
      1,
      {},
      std::optional<std::string>("1 s"),
  };

  const std::vector<BinlogIssue> errors = {BinlogIssue{
      "TESTERROR",
      "/repo/MessageMapperTests.cs",
      135,
      0,
      "CreateInstance_should_initialize_interface_message_type_on_demand",
  }};

  const std::string output =
      detail::format_test_output(summary, errors, {}, rtk::Path("/tmp/test.binlog"));
  EXPECT_TRUE(rtk::str::contains(output, "Errors:"));
  EXPECT_TRUE(rtk::str::contains(output, "error TESTERROR"));
  EXPECT_TRUE(
      rtk::str::contains(output, "CreateInstance_should_initialize_interface_message_type_on_demand"));
}

TEST(dotnet_cmd, test_format_restore_output_success) {
  const RestoreSummary summary{3, 1, 0, std::optional<std::string>("00:00:01.10")};

  const std::string output =
      detail::format_restore_output(summary, {}, {}, rtk::Path("/tmp/restore.binlog"));
  EXPECT_TRUE(rtk::str::starts_with(output, "ok dotnet restore"));
  EXPECT_TRUE(rtk::str::contains(output, "3 projects"));
  EXPECT_TRUE(rtk::str::contains(output, "1 warnings"));
}

TEST(dotnet_cmd, test_format_restore_output_failure) {
  const RestoreSummary summary{2, 0, 1, std::optional<std::string>("00:00:01.00")};

  const std::string output =
      detail::format_restore_output(summary, {}, {}, rtk::Path("/tmp/restore.binlog"));
  EXPECT_TRUE(rtk::str::starts_with(output, "fail dotnet restore"));
  EXPECT_TRUE(rtk::str::contains(output, "1 errors"));
}

TEST(dotnet_cmd, test_format_restore_output_includes_error_details) {
  const RestoreSummary summary{2, 0, 1, std::optional<std::string>("00:00:01.00")};

  const std::vector<BinlogIssue> issues = {BinlogIssue{
      "NU1101",
      "/repo/src/App/App.csproj",
      0,
      0,
      "Unable to find package Foo.Bar",
  }};

  const std::string output =
      detail::format_restore_output(summary, issues, {}, rtk::Path("/tmp/restore.binlog"));
  EXPECT_TRUE(rtk::str::contains(output, "Errors:"));
  EXPECT_TRUE(rtk::str::contains(output, "error NU1101"));
  EXPECT_TRUE(rtk::str::contains(output, "Unable to find package Foo.Bar"));
}

TEST(dotnet_cmd, test_format_test_output_handles_binlog_only_without_counts) {
  const TestSummary summary{
      0,
      0,
      0,
      0,
      0,
      {},
      std::optional<std::string>("unknown"),
  };

  const std::string output =
      detail::format_test_output(summary, {}, {}, rtk::Path("/tmp/test.binlog"));
  EXPECT_TRUE(rtk::str::contains(output, "counts unavailable"));
}

// Regression tests for issue #1574: status line must be the final line so that
// consumers reading the tail of the stream (`| tail -N`, agent watch/monitor
// modes, bounded context windows) get a definitive `ok` / `fail` verdict.
// Mirrors native `dotnet`, which ends with `Build succeeded.` / `Build FAILED.`.

TEST(dotnet_cmd, test_format_build_output_status_line_is_last_for_tail_consumers) {
  const BuildSummary summary{
      true,
      1,
      {},
      {BinlogIssue{"CS0219", "src/Program.cs", 25, 10, "Variable assigned but never used"}},
      std::optional<std::string>("00:00:01.23"),
  };
  const std::string output = detail::format_build_output(summary, rtk::Path("/tmp/build.binlog"));
  const std::vector<std::string_view> lines = rtk::str::lines(output);
  ASSERT_FALSE(lines.empty()) << "output must not be empty";
  const std::string_view last_line = lines.back();
  EXPECT_TRUE(rtk::str::starts_with(last_line, "ok dotnet build:"))
      << "status line must be the last line for `| tail -N` consumers, got: "
      << rtk::str::debug(last_line);

  std::vector<std::string_view> last_5;
  for (size_t i = lines.size(); i > 0 && last_5.size() < 5; i--) last_5.push_back(lines[i - 1]);
  bool found = false;
  for (std::string_view l : last_5) {
    if (rtk::str::starts_with(l, "ok dotnet build:")) found = true;
  }
  EXPECT_TRUE(found) << "`tail -5` must include the status line";
}

TEST(dotnet_cmd, test_format_test_output_status_line_is_last_for_tail_consumers) {
  const TestSummary summary{
      940,
      0,
      7,
      947,
      1,
      {},
      std::optional<std::string>("1 s"),
  };
  const std::vector<BinlogIssue> warnings = {
      BinlogIssue{"", "/sdk/Microsoft.TestPlatform.targets", 48, 5, "Violators:"}};
  const std::string output =
      detail::format_test_output(summary, {}, warnings, rtk::Path("/tmp/test.binlog"));
  const std::vector<std::string_view> lines = rtk::str::lines(output);
  ASSERT_FALSE(lines.empty()) << "output must not be empty";
  EXPECT_TRUE(rtk::str::starts_with(lines.back(), "ok dotnet test:"))
      << "status line must be the last line, got: " << rtk::str::debug(lines.back());
}

TEST(dotnet_cmd, test_format_restore_output_status_line_is_last_for_tail_consumers) {
  const RestoreSummary summary{1, 0, 1, std::optional<std::string>("00:00:01.00")};
  const std::vector<BinlogIssue> issues = {BinlogIssue{
      "NU1101",
      "/repo/src/App/App.csproj",
      0,
      0,
      "Unable to find package Foo.Bar",
  }};
  const std::string output =
      detail::format_restore_output(summary, issues, {}, rtk::Path("/tmp/restore.binlog"));
  const std::vector<std::string_view> lines = rtk::str::lines(output);
  ASSERT_FALSE(lines.empty()) << "output must not be empty";
  EXPECT_TRUE(rtk::str::starts_with(lines.back(), "fail dotnet restore:"))
      << "status line must be the last line, got: " << rtk::str::debug(lines.back());
}

// ---------------------------------------------------------------------------
// Summary normalization and merging
// ---------------------------------------------------------------------------

TEST(dotnet_cmd, test_normalize_build_summary_sets_success_floor) {
  const BuildSummary summary{false, 0, {}, {}, std::nullopt};

  const BuildSummary normalized = detail::normalize_build_summary(summary, true);
  EXPECT_TRUE(normalized.succeeded);
  EXPECT_EQ(normalized.project_count, 1u);
}

TEST(dotnet_cmd, test_merge_build_summaries_keeps_structured_issues_when_present) {
  const BuildSummary binlog_summary{
      false,
      11,
      {BinlogIssue{"", "IDE0055", 0, 0, "Fix formatting"}},
      {},
      std::optional<std::string>("00:00:03.54"),
  };

  const BuildSummary raw_summary{
      false,
      2,
      {
          BinlogIssue{"IDE0055", "/repo/src/Behavior.cs", 13, 32, "Fix formatting"},
          BinlogIssue{"IDE0055", "/repo/src/Behavior.cs", 13, 41, "Fix formatting"},
      },
      {},
      std::optional<std::string>("00:00:03.54"),
  };

  const BuildSummary merged = detail::merge_build_summaries(binlog_summary, raw_summary);
  EXPECT_EQ(merged.project_count, 11u);
  EXPECT_EQ(merged.errors.size(), 1u);
  EXPECT_EQ(merged.errors[0].file, "IDE0055");
  EXPECT_EQ(merged.errors[0].line, 0u);
  EXPECT_EQ(merged.errors[0].column, 0u);
}

TEST(dotnet_cmd, test_merge_build_summaries_keeps_binlog_when_context_is_good) {
  const BuildSummary binlog_summary{
      false,
      2,
      {BinlogIssue{"CS0103", "src/Program.cs", 42, 15, "The name 'foo' does not exist"}},
      {},
      std::optional<std::string>("00:00:01.00"),
  };

  const BuildSummary raw_summary{
      false,
      2,
      {BinlogIssue{"CS0103", "", 0, 0, "Build error #1 (details omitted)"}},
      {},
      std::nullopt,
  };

  const BuildSummary merged = detail::merge_build_summaries(binlog_summary, raw_summary);
  EXPECT_EQ(merged.errors, binlog_summary.errors);
}

TEST(dotnet_cmd, test_normalize_test_summary_sets_failure_floor) {
  const TestSummary summary{0, 0, 0, 0, 0, {}, std::nullopt};

  const TestSummary normalized = detail::normalize_test_summary(summary, false);
  EXPECT_EQ(normalized.failed, 1u);
  EXPECT_EQ(normalized.total, 1u);
}

TEST(dotnet_cmd, test_merge_test_summaries_keeps_structured_counts_and_fills_failed_tests) {
  const TestSummary binlog_summary{
      939,
      1,
      8,
      948,
      1,
      {},
      std::optional<std::string>("unknown"),
  };

  const TestSummary raw_summary{
      939,
      1,
      7,
      947,
      0,
      {FailedTest{
          "MessageMapperTests.CreateInstance_should_initialize_interface_message_type_on_demand",
          {"Assert.That(messageInstance, Is.Null)"}}},
      std::optional<std::string>("1 s"),
  };

  const TestSummary merged = detail::merge_test_summaries(binlog_summary, raw_summary);
  EXPECT_EQ(merged.skipped, 8u);
  EXPECT_EQ(merged.total, 948u);
  EXPECT_EQ(merged.failed_tests.size(), 1u);
  EXPECT_TRUE(rtk::str::contains(merged.failed_tests[0].name, "CreateInstance_should_initialize"));
}

TEST(dotnet_cmd, test_normalize_restore_summary_sets_error_floor_on_failed_command) {
  const RestoreSummary summary{2, 0, 0, std::nullopt};

  const RestoreSummary normalized = detail::normalize_restore_summary(summary, false);
  EXPECT_EQ(normalized.errors, 1u);
}

TEST(dotnet_cmd, test_merge_restore_summaries_prefers_raw_error_count) {
  const RestoreSummary binlog_summary{2, 0, 0, std::optional<std::string>("unknown")};

  const RestoreSummary raw_summary{0, 0, 1, std::optional<std::string>("unknown")};

  const RestoreSummary merged = detail::merge_restore_summaries(binlog_summary, raw_summary);
  EXPECT_EQ(merged.errors, 1u);
  EXPECT_EQ(merged.restored_projects, 2u);
}

// ---------------------------------------------------------------------------
// Argument forwarding and injection
// ---------------------------------------------------------------------------

TEST(dotnet_cmd, test_forwarding_args_with_spaces) {
  const std::vector<std::string> args = {
      "--filter", "FullyQualifiedName~MyTests.Calculator*", "-c", "Release"};

  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  EXPECT_TRUE(contains(injected, "--filter"));
  EXPECT_TRUE(contains(injected, "FullyQualifiedName~MyTests.Calculator*"));
  EXPECT_TRUE(contains(injected, "-c"));
  EXPECT_TRUE(contains(injected, "Release"));
}

TEST(dotnet_cmd, test_forwarding_config_and_framework) {
  const std::vector<std::string> args = {"--configuration", "Release", "--framework", "net8.0"};

  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  EXPECT_TRUE(contains(injected, "--configuration"));
  EXPECT_TRUE(contains(injected, "Release"));
  EXPECT_TRUE(contains(injected, "--framework"));
  EXPECT_TRUE(contains(injected, "net8.0"));
}

TEST(dotnet_cmd, test_forwarding_project_file) {
  const std::vector<std::string> args = {"--project", "src/My App.Tests/My App.Tests.csproj"};

  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  EXPECT_TRUE(contains(injected, "--project"));
  EXPECT_TRUE(contains(injected, "src/My App.Tests/My App.Tests.csproj"));
}

TEST(dotnet_cmd, test_forwarding_no_build_and_no_restore) {
  const std::vector<std::string> args = {"--no-build", "--no-restore"};

  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  EXPECT_TRUE(contains(injected, "--no-build"));
  EXPECT_TRUE(contains(injected, "--no-restore"));
}

TEST(dotnet_cmd, test_user_verbose_override) {
  const std::vector<std::string> args = {"-v:detailed"};

  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  size_t verbose_count = 0;
  for (const std::string& a : injected) {
    if (rtk::str::starts_with(a, "-v:")) verbose_count++;
  }
  EXPECT_EQ(verbose_count, 1u);
  EXPECT_TRUE(contains(injected, "-v:detailed"));
  EXPECT_FALSE(contains(injected, "-v:minimal"));
}

TEST(dotnet_cmd, test_user_long_verbosity_override) {
  const std::vector<std::string> args = {"--verbosity", "detailed"};

  const std::vector<std::string> injected = build_dotnet_args_for_test("build", args, false);
  EXPECT_TRUE(contains(injected, "--verbosity"));
  EXPECT_TRUE(contains(injected, "detailed"));
  EXPECT_FALSE(contains(injected, "-v:minimal"));
}

TEST(dotnet_cmd, test_test_subcommand_does_not_inject_minimal_verbosity_by_default) {
  const std::vector<std::string> args;

  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  EXPECT_FALSE(contains(injected, "-v:minimal"));
}

TEST(dotnet_cmd, test_user_logger_override) {
  const std::vector<std::string> args = {"--logger", "console;verbosity=detailed"};

  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  EXPECT_TRUE(contains(injected, "--logger"));
  EXPECT_TRUE(contains(injected, "console;verbosity=detailed"));
  EXPECT_TRUE(contains(injected, "trx"));
  EXPECT_TRUE(contains(injected, "--results-directory"));
}

TEST(dotnet_cmd, test_trx_logger_and_results_directory_injected) {
  const std::vector<std::string> args;

  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  EXPECT_TRUE(contains(injected, "--logger"));
  EXPECT_TRUE(contains(injected, "trx"));
  EXPECT_TRUE(contains(injected, "--results-directory"));
  EXPECT_TRUE(contains(injected, "/tmp/test results"));
}

TEST(dotnet_cmd, test_user_trx_logger_does_not_duplicate) {
  const std::vector<std::string> args = {"--logger", "trx"};

  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  EXPECT_EQ(count_equal(injected, "trx"), 1u);
}

TEST(dotnet_cmd, test_discovery_detection_uses_only_dotnet_owned_bare_flags) {
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{
           {"--list-tests"},
           {"-t"},
           {"--LIST-TESTS"},
           {"-T"},
       }) {
    EXPECT_TRUE(detail::has_test_discovery_arg(detail::tokenize_dotnet_args(args)));
  }

  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{
           {"--t"},
           {"/t"},
           {"-list-tests"},
           {"--list-tests:true"},
           {"-t:true"},
           {"--filter", "-t"},
           {"--filter=-t"},
           {"--", "--list-tests"},
           {"--logger", "--list-tests"},
       }) {
    EXPECT_FALSE(detail::has_test_discovery_arg(detail::tokenize_dotnet_args(args)));
  }
}

TEST(dotnet_cmd, test_user_trx_logger_uses_native_default_results_directory) {
  const std::vector<std::string> args = {"--logger", "trx;LogFileName=rtk-user-report.trx"};

  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  const auto [dir, cleanup] =
      detail::resolve_trx_results_dir("test", tokens, detail::TestRunnerMode::Classic);
  EXPECT_EQ(dir, std::nullopt);
  EXPECT_FALSE(cleanup);
}

// ---------------------------------------------------------------------------
// Test runner mode detection
// ---------------------------------------------------------------------------

TEST(dotnet_cmd, test_runner_mode_probes_follow_scan_dir_not_the_process_cwd) {
  // All three probes have to start from scan_dir: while only the project scan did, a
  // developer working beneath a global.json decided the result and every tempdir
  // assertion in these tests was decorative.
  rtk::core::test_isolation::TempDir mtp_root = rtk::core::test_isolation::tempdir();
  rtk::fs::write(mtp_root.path().join(rtk::Path("global.json")),
                 R"re({"test":{"runner":"Microsoft.Testing.Platform"}})re")
      .expect("write global.json");
  const rtk::Path nested = mtp_root.path().join(rtk::Path("nested"));
  rtk::fs::create_dir(nested).expect("create nested");

  // `&[]`: a named empty vector, since the braced form is deleted (see the header).
  const std::vector<std::string> no_args;
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(no_args);
  EXPECT_EQ(detail::detect_test_runner_mode_in_dir(tokens, nested),
            detail::TestRunnerMode::MtpNative)
      << "a global.json above the scanned directory still counts";

  // A directory with no global.json above it is unaffected by wherever the process is.
  rtk::core::test_isolation::TempDir plain = rtk::core::test_isolation::tempdir();
  rtk::fs::write(plain.path().join(rtk::Path("Classic.Tests.csproj")),
                 R"re(<Project Sdk="Microsoft.NET.Sdk"></Project>)re")
      .expect("write csproj");
  EXPECT_EQ(detail::detect_test_runner_mode_in_dir(tokens, plain.path()),
            detail::TestRunnerMode::Classic);
}

TEST(dotnet_cmd, test_single_segment_absolute_project_is_a_path_not_a_switch) {
  // `/Other.csproj` tokenizes as a slash flag (structure alone can't tell it from an
  // MSBuild switch), and being missed from the explicit projects made RTK scan the cwd
  // and adopt an unrelated project's runner mode.
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  rtk::fs::write(temp_dir.path().join(rtk::Path("Root.csproj")),
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseMicrosoftTestingPlatformRunner>true</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  const std::vector<std::string> args = {"/Other.csproj"};
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  EXPECT_EQ(detail::detect_test_runner_mode_in_dir(tokens, temp_dir.path()),
            detail::TestRunnerMode::Classic)
      << "an explicit project must not fall back to scanning the cwd";

  // With no project named at all, scanning the directory is still right.
  const std::vector<std::string> no_args_either;
  const std::vector<Token> empty = detail::tokenize_dotnet_args(no_args_either);
  EXPECT_EQ(detail::detect_test_runner_mode_in_dir(empty, temp_dir.path()),
            detail::TestRunnerMode::MtpVsTestBridge);
}

TEST(dotnet_cmd, test_forwarded_args_do_not_suppress_injection) {
  // Everything past `--` goes to the test runner, not to dotnet, so a `--logger` there
  // is not the user asking dotnet for a logger -- RTK still has to inject its own.
  {
    const std::vector<std::string> args = {"--", "--logger", "trx"};
    const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
    size_t boundary = injected.size();
    for (size_t i = 0; i < injected.size(); i++) {
      if (injected[i] == "--") {
        boundary = i;
        break;
      }
    }
    EXPECT_LT(boundary, injected.size()) << "boundary";
    size_t logger = injected.size();
    for (size_t i = 0; i + 1 < injected.size(); i++) {
      if (injected[i] == "--logger" && injected[i + 1] == "trx") {
        logger = i;
        break;
      }
    }
    EXPECT_LT(logger, injected.size()) << "RTK's own logger";
    EXPECT_LT(logger, boundary);
  }

  {
    const std::vector<std::string> args = {"--", "--nologo"};
    const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
    size_t boundary = injected.size();
    for (size_t i = 0; i < injected.size(); i++) {
      if (injected[i] == "--") {
        boundary = i;
        break;
      }
    }
    EXPECT_LT(boundary, injected.size()) << "boundary";
    size_t nologo = injected.size();
    for (size_t i = 0; i < injected.size(); i++) {
      if (injected[i] == "-nologo") {
        nologo = i;
        break;
      }
    }
    EXPECT_LT(nologo, injected.size()) << "nologo";
    EXPECT_LT(nologo, boundary);
  }
}

TEST(dotnet_cmd, test_short_logger_alias_does_not_duplicate) {
  // `-l trx` is dotnet's documented short form of `--logger trx`; missing it injected a
  // second trx logger on top of the user's own.
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{{"-l", "trx"}, {"-l:trx"}}) {
    const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
    EXPECT_FALSE(has_pair(injected, "--logger", "trx"))
        << "must not inject a duplicate trx logger";
  }

  // MSBuild's `/l:` attaches a logger *assembly*, not VSTest's trx logger, so RTK's own
  // injection still has to happen.
  const std::vector<std::string> args = {"/l:trx"};
  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  EXPECT_TRUE(has_pair(injected, "--logger", "trx"))
      << "/l: is MSBuild's logger switch, not --logger";
}

TEST(dotnet_cmd, test_second_of_multiple_loggers_being_trx_does_not_duplicate) {
  // Regression: --logger can legitimately repeat (a documented VSTest pattern); a trx
  // logger that isn't the FIRST --logger occurrence must still be detected.
  const std::vector<std::string> args = {"--logger", "console;verbosity=normal", "--logger", "trx"};

  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  EXPECT_EQ(count_equal(injected, "trx"), 1u) << "must not inject a duplicate trx logger";
}

TEST(dotnet_cmd, test_user_results_directory_prevents_extra_injection) {
  const std::vector<std::string> args = {"--results-directory", "/custom/results"};

  const std::vector<std::string> injected = build_dotnet_args_for_test("test", args, true);
  EXPECT_FALSE(has_pair(injected, "--results-directory", "/tmp/test results"));
  EXPECT_TRUE(has_pair(injected, "--results-directory", "/custom/results"));
}

TEST(dotnet_cmd, test_scan_mtp_kind_detects_use_microsoft_testing_platform_runner) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MyProject.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseMicrosoftTestingPlatformRunner>true</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  EXPECT_EQ(detail::scan_mtp_kind_in_file(csproj), detail::MtpProjectKind::VsTestBridge);
}

TEST(dotnet_cmd, test_scan_mtp_kind_detects_use_testing_platform_runner) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MyProject.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseTestingPlatformRunner>true</UseTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  EXPECT_EQ(detail::scan_mtp_kind_in_file(csproj), detail::MtpProjectKind::VsTestBridge);
}

TEST(dotnet_cmd, test_is_mtp_project_file_returns_false_for_classic_vstest) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MyProject.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net9.0</TargetFramework>
  </PropertyGroup>
  <ItemGroup>
    <PackageReference Include="xunit" Version="2.9.0" />
  </ItemGroup>
</Project>)re")
      .expect("write csproj");

  EXPECT_EQ(detail::scan_mtp_kind_in_file(csproj), detail::MtpProjectKind::None);
}

TEST(dotnet_cmd, test_scan_mtp_kind_returns_none_when_value_is_false) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MyProject.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseMicrosoftTestingPlatformRunner>false</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  EXPECT_EQ(detail::scan_mtp_kind_in_file(csproj), detail::MtpProjectKind::None);
}

TEST(dotnet_cmd, test_scan_mtp_kind_detects_vstest_bridge) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MSTest.Tests.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TestingPlatformDotnetTestSupport>true</TestingPlatformDotnetTestSupport>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  EXPECT_EQ(detail::scan_mtp_kind_in_file(csproj), detail::MtpProjectKind::VsTestBridge);
}

TEST(dotnet_cmd, test_both_mtp_properties_in_same_file_still_vstest_bridge) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("Hybrid.Tests.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TestingPlatformDotnetTestSupport>true</TestingPlatformDotnetTestSupport>
    <UseMicrosoftTestingPlatformRunner>true</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  // All project-file properties → VsTestBridge; only global.json gives MtpNative
  EXPECT_EQ(detail::scan_mtp_kind_in_file(csproj), detail::MtpProjectKind::VsTestBridge);
}

TEST(dotnet_cmd, test_scan_mtp_kind_resolves_character_references) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MTP.Tests.csproj"));
  rtk::fs::write(csproj,
                 "<Project><PropertyGroup><UseMicrosoftTestingPlatformRunner>tru&#101;</"
                 "UseMicrosoftTestingPlatformRunner></PropertyGroup></Project>")
      .expect("write csproj");

  EXPECT_EQ(detail::scan_mtp_kind_in_file(csproj), detail::MtpProjectKind::VsTestBridge);
}

TEST(dotnet_cmd, test_scan_mtp_kind_reads_the_value_around_markup) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MTP.Tests.csproj"));
  struct Case {
    std::string property;
    detail::MtpProjectKind expected;
  };
  const std::vector<Case> cases = {
      {"<UseTestingPlatformRunner>true<!-- opt in --></UseTestingPlatformRunner>",
       detail::MtpProjectKind::VsTestBridge},
      {"<UseTestingPlatformRunner><![CDATA[true]]></UseTestingPlatformRunner>",
       detail::MtpProjectKind::VsTestBridge},
      {"<UseTestingPlatformRunner>true</UseTestingplatformRunner>",
       detail::MtpProjectKind::VsTestBridge},
      {"<Description>Tom & Jerry</Description><UseTestingPlatformRunner>true</"
       "UseTestingPlatformRunner>",
       detail::MtpProjectKind::VsTestBridge},
      {"<UseTestingPlatformRunner>tr<!-- x -->ue-ish</UseTestingPlatformRunner>",
       detail::MtpProjectKind::None},
      {"<UseTestingPlatformRunner>false</UseTestingPlatformRunner>",
       detail::MtpProjectKind::None},
      {"<UseTestingPlatformRunner>tr<X/>ue</UseTestingPlatformRunner>",
       detail::MtpProjectKind::None},
      {"<UseTestingPlatformRunner>true<X></X></UseTestingPlatformRunner>",
       detail::MtpProjectKind::None},
  };
  for (const Case& c : cases) {
    rtk::fs::write(csproj, fmt::format("<Project><PropertyGroup>{}</PropertyGroup></Project>",
                                       c.property))
        .expect("write csproj");
    EXPECT_EQ(detail::scan_mtp_kind_in_file(csproj), c.expected) << c.property;
  }

  // A file cut off right after the value ends at EOF, not on an end tag.
  rtk::fs::write(csproj, "<Project><PropertyGroup><UseTestingPlatformRunner>true")
      .expect("write csproj");
  EXPECT_EQ(detail::scan_mtp_kind_in_file(csproj), detail::MtpProjectKind::VsTestBridge);
}

TEST(dotnet_cmd, test_detect_mode_mtp_csproj_is_vstest_bridge_injects_report_trx) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MTP.Tests.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseMicrosoftTestingPlatformRunner>true</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  const std::vector<std::string> args = {csproj.display()};
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  EXPECT_EQ(detail::detect_test_runner_mode(tokens), detail::TestRunnerMode::MtpVsTestBridge);

  const rtk::Path binlog_path("/tmp/test.binlog");
  const std::vector<std::string> injected = detail::build_effective_dotnet_args(
      "test", args, tokens, binlog_path, nullptr, detail::detect_test_runner_mode(tokens));

  // MTP VsTestBridge → --report-trx injected after --, no VSTest --logger trx
  EXPECT_FALSE(contains(injected, "--logger"));
  EXPECT_TRUE(contains(injected, "--report-trx"));
  EXPECT_TRUE(contains(injected, "--"));
}

TEST(dotnet_cmd, test_detect_mode_vstest_bridge_injects_report_trx) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MSTest.Tests.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TestingPlatformDotnetTestSupport>true</TestingPlatformDotnetTestSupport>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  const std::vector<std::string> args = {csproj.display()};
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  EXPECT_EQ(detail::detect_test_runner_mode(tokens), detail::TestRunnerMode::MtpVsTestBridge);

  const rtk::Path binlog_path("/tmp/test.binlog");
  const std::vector<std::string> injected = detail::build_effective_dotnet_args(
      "test", args, tokens, binlog_path, nullptr, detail::detect_test_runner_mode(tokens));

  // --report-trx injected after --, --nologo supported in bridge mode
  EXPECT_FALSE(contains(injected, "--logger"));
  EXPECT_TRUE(contains(injected, "--report-trx"));
  EXPECT_TRUE(contains(injected, "--"));
  EXPECT_TRUE(contains(injected, "-nologo"));
}

TEST(dotnet_cmd, test_parse_global_json_mtp_mode_detects_mtp_native) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path global_json = temp_dir.path().join(rtk::Path("global.json"));
  rtk::fs::write(
      global_json,
      R"re({"sdk":{"version":"10.0.100"},"test":{"runner":"Microsoft.Testing.Platform"}})re")
      .expect("write global.json");

  EXPECT_TRUE(detail::parse_global_json_mtp_mode(global_json));
}

TEST(dotnet_cmd, test_vstest_bridge_injects_report_trx_after_separator) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MTP.Tests.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseMicrosoftTestingPlatformRunner>true</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  const std::vector<std::string> args = {csproj.display()};
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  EXPECT_EQ(detail::detect_test_runner_mode(tokens), detail::TestRunnerMode::MtpVsTestBridge);

  const rtk::Path binlog_path("/tmp/test.binlog");
  const std::vector<std::string> injected = detail::build_effective_dotnet_args(
      "test", args, tokens, binlog_path, nullptr, detail::detect_test_runner_mode(tokens));

  // VsTestBridge → inject -- --report-trx after user args
  EXPECT_TRUE(contains(injected, "--"));
  EXPECT_TRUE(contains(injected, "--report-trx"));
  size_t sep_pos = injected.size();
  for (size_t i = 0; i < injected.size(); i++) {
    if (injected[i] == "--") {
      sep_pos = i;
      break;
    }
  }
  size_t trx_pos = injected.size();
  for (size_t i = 0; i < injected.size(); i++) {
    if (injected[i] == "--report-trx") {
      trx_pos = i;
      break;
    }
  }
  EXPECT_LT(sep_pos, trx_pos);
  // No VSTest logger
  EXPECT_FALSE(contains(injected, "--logger"));
}

TEST(dotnet_cmd, test_vstest_bridge_existing_separator_inserts_report_trx_after_it) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MTP.Tests.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseMicrosoftTestingPlatformRunner>true</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  const std::vector<std::string> args = {csproj.display(), "--", "--parallel"};
  const rtk::Path binlog_path("/tmp/test.binlog");
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  const std::vector<std::string> injected = detail::build_effective_dotnet_args(
      "test", args, tokens, binlog_path, nullptr, detail::detect_test_runner_mode(tokens));

  // --report-trx inserted right after existing --
  size_t sep_pos = injected.size();
  for (size_t i = 0; i < injected.size(); i++) {
    if (injected[i] == "--") {
      sep_pos = i;
      break;
    }
  }
  ASSERT_LT(sep_pos, injected.size());
  ASSERT_LT(sep_pos + 1, injected.size());
  EXPECT_EQ(injected[sep_pos + 1], "--report-trx");
  EXPECT_TRUE(contains(injected, "--parallel"));
}

TEST(dotnet_cmd, test_vstest_bridge_respects_existing_report_trx) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("MTP.Tests.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseMicrosoftTestingPlatformRunner>true</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  const std::vector<std::string> args = {csproj.display(), "--", "--report-trx"};
  const rtk::Path binlog_path("/tmp/test.binlog");
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  const std::vector<std::string> injected = detail::build_effective_dotnet_args(
      "test", args, tokens, binlog_path, nullptr, detail::detect_test_runner_mode(tokens));

  // Should not double-inject
  EXPECT_EQ(count_equal(injected, "--report-trx"), 1u);
}

TEST(dotnet_cmd, test_detect_mode_classic_csproj_injects_trx) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("Classic.Tests.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net9.0</TargetFramework>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  const std::vector<std::string> args = {csproj.display()};
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  EXPECT_EQ(detail::detect_test_runner_mode(tokens), detail::TestRunnerMode::Classic);

  const rtk::Path binlog_path("/tmp/test.binlog");
  const rtk::Path trx_dir("/tmp/test_results");
  const std::vector<std::string> injected = detail::build_effective_dotnet_args(
      "test", args, tokens, binlog_path, &trx_dir, detail::TestRunnerMode::Classic);
  EXPECT_TRUE(contains(injected, "--logger"));
  EXPECT_TRUE(contains(injected, "trx"));
}

TEST(dotnet_cmd, test_detect_mode_ignores_flag_value_ending_in_project_extension) {
  // A value-taking flag's own value (e.g. --results-directory's path) must not be misread
  // as an explicit project reference just because it ends in .csproj.
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("Real.Tests.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseMicrosoftTestingPlatformRunner>true</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  const std::vector<std::string> args = {"--results-directory", "/tmp/MyResults.csproj"};
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  EXPECT_EQ(detail::detect_test_runner_mode_in_dir(tokens, temp_dir.path()),
            detail::TestRunnerMode::MtpVsTestBridge)
      << "the flag value's fake .csproj suffix must not stop scan_dir from being scanned";
}

TEST(dotnet_cmd, test_detect_mode_ignores_filter_and_configuration_flag_values) {
  // --filter and -c/--configuration's own values must not be misread as an explicit
  // project reference either.
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("Real.Tests.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseMicrosoftTestingPlatformRunner>true</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  {
    const std::vector<std::string> args = {"--filter", "FullyQualifiedName~Foo.csproj"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_EQ(detail::detect_test_runner_mode_in_dir(tokens, temp_dir.path()),
              detail::TestRunnerMode::MtpVsTestBridge)
        << "--filter's value must not stop scan_dir from being scanned";
  }

  {
    const std::vector<std::string> args = {"-c", "Debug.csproj"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_EQ(detail::detect_test_runner_mode_in_dir(tokens, temp_dir.path()),
              detail::TestRunnerMode::MtpVsTestBridge)
        << "-c's value must not stop scan_dir from being scanned";
  }
}

TEST(dotnet_cmd, test_detect_mode_ignores_positional_after_double_dash) {
  // A VSTest/MTP filter expression after -- (a forwarding boundary, not end-of-options)
  // must not be treated as an explicit project reference just because it looks like one.
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path csproj = temp_dir.path().join(rtk::Path("Real.Tests.csproj"));
  rtk::fs::write(csproj,
                 R"re(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseMicrosoftTestingPlatformRunner>true</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)re")
      .expect("write csproj");

  const std::vector<std::string> args = {"--", "FullyQualifiedName~Foo.csproj"};
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  EXPECT_EQ(detail::detect_test_runner_mode_in_dir(tokens, temp_dir.path()),
            detail::TestRunnerMode::MtpVsTestBridge)
      << "a post-- filter expression must not stop scan_dir from being scanned";
}

TEST(dotnet_cmd, test_detect_mode_directory_build_props_vstest_bridge) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path props = temp_dir.path().join(rtk::Path("Directory.Build.props"));
  rtk::fs::write(props,
                 R"re(<Project>
  <PropertyGroup>
    <TestingPlatformDotnetTestSupport>true</TestingPlatformDotnetTestSupport>
  </PropertyGroup>
</Project>)re")
      .expect("write Directory.Build.props");

  EXPECT_EQ(detail::scan_mtp_kind_in_file(props), detail::MtpProjectKind::VsTestBridge);
}

TEST(dotnet_cmd, test_is_global_json_mtp_mode_detects_mtp_runner) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path global_json = temp_dir.path().join(rtk::Path("global.json"));
  rtk::fs::write(
      global_json,
      R"re({ "sdk": { "version": "10.0.100" }, "test": { "runner": "Microsoft.Testing.Platform" } })re")
      .expect("write global.json");

  EXPECT_TRUE(detail::parse_global_json_mtp_mode(global_json));
}

TEST(dotnet_cmd, test_is_global_json_mtp_mode_returns_false_for_vstest_runner) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path global_json = temp_dir.path().join(rtk::Path("global.json"));
  rtk::fs::write(global_json, R"re({ "sdk": { "version": "9.0.100" } })re")
      .expect("write global.json");

  EXPECT_FALSE(detail::parse_global_json_mtp_mode(global_json));
}

// ---------------------------------------------------------------------------
// TRX discovery and merging
// ---------------------------------------------------------------------------

TEST(dotnet_cmd, test_merge_test_summary_from_trx_uses_primary_and_cleans_file) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path primary = temp_dir.path().join(rtk::Path("primary.trx"));
  rtk::fs::write(primary, trx_with_counts(3, 3, 0)).expect("write primary trx");

  const TestSummary filled = detail::merge_test_summary_from_trx(
      TestSummary{}, &temp_dir.path(), std::nullopt, {}, rtk::SystemTime::now());

  EXPECT_EQ(filled.total, 3u);
  EXPECT_EQ(filled.passed, 3u);
  EXPECT_TRUE(primary.exists());
}

TEST(dotnet_cmd, test_merge_test_summary_from_trx_falls_back_to_testresults) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path fallback = temp_dir.path().join(rtk::Path("fallback.trx"));
  rtk::fs::write(fallback, trx_with_counts(2, 1, 1)).expect("write fallback trx");
  const rtk::Path missing_primary = temp_dir.path().join(rtk::Path("missing.trx"));

  const TestSummary filled = detail::merge_test_summary_from_trx(
      TestSummary{}, &missing_primary, fallback, {}, rtk::SystemTime::unix_epoch());

  EXPECT_EQ(filled.total, 2u);
  EXPECT_EQ(filled.failed, 1u);
  EXPECT_TRUE(fallback.exists());
}

TEST(dotnet_cmd, test_merge_test_summary_from_trx_returns_default_when_no_trx) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path missing = temp_dir.path().join(rtk::Path("missing.trx"));

  const TestSummary filled = detail::merge_test_summary_from_trx(
      TestSummary{}, &missing, std::nullopt, {}, rtk::SystemTime::now());
  EXPECT_EQ(filled.total, 0u);
}

TEST(dotnet_cmd, test_merge_test_summary_from_trx_ignores_stale_fallback_file) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path fallback = temp_dir.path().join(rtk::Path("fallback.trx"));
  rtk::fs::write(fallback, trx_with_counts(2, 1, 1)).expect("write fallback trx");
  // Force the fixture's mtime well before the cutoff rather than leaning on a
  // sleep: with write ordering as the only guarantee, filesystem mtime
  // granularity decides whether the file reads as stale.
  set_mtime(fallback, rtk::SystemTime::now() - rtk::Duration::from_secs(10));
  const rtk::SystemTime command_started_at = rtk::SystemTime::now();
  const rtk::Path missing_primary = temp_dir.path().join(rtk::Path("missing.trx"));

  const TestSummary filled = detail::merge_test_summary_from_trx(
      TestSummary{}, &missing_primary, fallback, {}, command_started_at);

  EXPECT_EQ(filled.total, 0u);
  EXPECT_TRUE(fallback.exists());
}

TEST(dotnet_cmd, test_merge_test_summary_from_trx_ignores_stale_reported_paths_and_uses_fallback) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path fallback = temp_dir.path().join(rtk::Path("fallback.trx"));
  rtk::fs::write(fallback, trx_with_counts(2, 1, 1)).expect("write fallback trx");
  const rtk::Path stale_report = temp_dir.path().join(rtk::Path("stale.trx"));
  rtk::fs::write(stale_report, trx_with_counts(9, 9, 0)).expect("write stale report");
  set_mtime(stale_report, rtk::SystemTime::now() - rtk::Duration::from_secs(10));
  const rtk::Path missing_report = temp_dir.path().join(rtk::Path("missing.trx"));
  const rtk::SystemTime command_started_at = rtk::SystemTime::now();
  set_mtime(fallback, command_started_at + rtk::Duration::from_secs(1));

  const TestSummary filled = detail::merge_test_summary_from_trx(
      TestSummary{}, nullptr, fallback, {stale_report, missing_report}, command_started_at);

  EXPECT_EQ(filled.total, 2u);
  EXPECT_EQ(filled.failed, 1u);
  EXPECT_TRUE(fallback.exists());
}

TEST(dotnet_cmd, test_parse_reported_trx_files_counts_a_project_whose_filter_matched_nothing) {
  // `--filter` that matches only one project of a solution: dotnet still writes and
  // reports a zero-test TRX for the other project.
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path empty = temp_dir.path().join(rtk::Path("empty.trx"));
  const rtk::Path ran = temp_dir.path().join(rtk::Path("ran.trx"));
  rtk::fs::write(empty, trx_with_counts(0, 0, 0)).expect("write empty trx");
  rtk::fs::write(ran, trx_with_counts(2, 1, 1)).expect("write ran trx");

  const TestSummary summary =
      rtk::expect(detail::parse_reported_trx_files({empty, ran}, rtk::SystemTime::unix_epoch()),
                  "both reports parse");

  EXPECT_EQ(summary.project_count, 2u);
  EXPECT_EQ(summary.total, 2u);
  EXPECT_EQ(summary.passed, 1u);
  EXPECT_EQ(summary.failed, 1u);
}

TEST(dotnet_cmd, test_find_reported_trx_paths_scans_adjacent_markers_and_deduplicates) {
  const std::vector<rtk::PathBuf> paths = detail::find_reported_trx_paths(
      "Results File: /tmp/first.trxResults File: /tmp/second.trx\n"
      "             Results File: /tmp/first.trx\n"
      "             Results File: /tmp/ignored.txt\n"
      "             Results File: C:\\a b\\third.trx\r\n");

  EXPECT_EQ(paths, (std::vector<rtk::PathBuf>{
                       rtk::PathBuf("/tmp/first.trx"),
                       rtk::PathBuf("/tmp/second.trx"),
                       rtk::PathBuf("C:\\a b\\third.trx"),
                   }));
}

TEST(dotnet_cmd, test_merge_test_summary_from_trx_keeps_larger_existing_counts) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path primary = temp_dir.path().join(rtk::Path("primary.trx"));
  rtk::fs::write(primary, trx_with_counts(5, 4, 1)).expect("write primary trx");

  const TestSummary existing{
      10,
      2,
      0,
      12,
      1,
      {},
      std::optional<std::string>("1 s"),
  };

  const TestSummary merged = detail::merge_test_summary_from_trx(
      existing, &temp_dir.path(), std::nullopt, {}, rtk::SystemTime::now());
  EXPECT_EQ(merged.total, 12u);
  EXPECT_EQ(merged.passed, 10u);
  EXPECT_EQ(merged.failed, 2u);
}

TEST(dotnet_cmd, test_merge_test_summary_from_trx_overrides_smaller_existing_counts) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path primary = temp_dir.path().join(rtk::Path("primary.trx"));
  rtk::fs::write(primary, trx_with_counts(12, 10, 2)).expect("write primary trx");

  const TestSummary existing{
      4,
      1,
      0,
      5,
      1,
      {},
      std::optional<std::string>("1 s"),
  };

  const TestSummary merged = detail::merge_test_summary_from_trx(
      existing, &temp_dir.path(), std::nullopt, {}, rtk::SystemTime::now());
  EXPECT_EQ(merged.total, 12u);
  EXPECT_EQ(merged.passed, 10u);
  EXPECT_EQ(merged.failed, 2u);
}

TEST(dotnet_cmd, test_merge_test_summary_from_trx_uses_larger_project_count) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path trx_a = temp_dir.path().join(rtk::Path("a.trx"));
  const rtk::Path trx_b = temp_dir.path().join(rtk::Path("b.trx"));
  rtk::fs::write(trx_a, trx_with_counts(2, 2, 0)).expect("write first trx");
  rtk::fs::write(trx_b, trx_with_counts(3, 3, 0)).expect("write second trx");

  const TestSummary existing{
      5,
      0,
      0,
      5,
      1,
      {},
      std::optional<std::string>("1 s"),
  };

  const TestSummary merged = detail::merge_test_summary_from_trx(
      existing, &temp_dir.path(), std::nullopt, {}, rtk::SystemTime::now());
  EXPECT_EQ(merged.project_count, 2u);
}

TEST(dotnet_cmd, test_has_results_directory_arg_detects_variants) {
  {
    const std::vector<std::string> args = {"--results-directory", "/tmp/trx"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_TRUE(detail::has_results_directory_arg(tokens, detail::TestRunnerMode::Classic));
  }
  {
    const std::vector<std::string> args = {"--results-directory=/tmp/trx"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_TRUE(detail::has_results_directory_arg(tokens, detail::TestRunnerMode::Classic));
  }
  {
    const std::vector<std::string> args = {"--logger", "trx"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_FALSE(detail::has_results_directory_arg(tokens, detail::TestRunnerMode::Classic));
  }
}

TEST(dotnet_cmd, test_extract_results_directory_arg_detects_variants) {
  {
    const std::vector<std::string> args = {"--results-directory", "/tmp/r1"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_EQ(detail::extract_results_directory_arg(tokens, detail::TestRunnerMode::Classic),
              std::optional<rtk::PathBuf>(rtk::PathBuf("/tmp/r1")));
  }
  {
    const std::vector<std::string> args = {"--results-directory=/tmp/r2"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_EQ(detail::extract_results_directory_arg(tokens, detail::TestRunnerMode::Classic),
              std::optional<rtk::PathBuf>(rtk::PathBuf("/tmp/r2")));
  }
}

TEST(dotnet_cmd, test_resolve_trx_results_dir_user_directory_is_not_marked_for_cleanup) {
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{
           {"--results-directory", "/custom/results"},
           {"--results-directory", "/custom/results", "--logger", "trx"},
       }) {
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    const auto [dir, cleanup] =
        detail::resolve_trx_results_dir("test", tokens, detail::TestRunnerMode::Classic);
    EXPECT_EQ(dir, std::optional<rtk::PathBuf>(rtk::PathBuf("/custom/results")));
    EXPECT_FALSE(cleanup);
  }
}

TEST(dotnet_cmd, test_results_directory_past_the_boundary_is_the_apps_in_classic_mode) {
  // Verified against the real SDK 9: with `dotnet test -- --results-directory X`, a
  // Classic/VSTest run writes its TRX to ./TestResults and the flag reaches the test app
  // instead. Reading it as dotnet's own suppressed RTK's injection and left that TRX
  // behind in the user's project, unclaimed and never cleaned up.
  const std::vector<std::string> args = {"--", "--results-directory", "/tmp/rd2"};
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);

  EXPECT_FALSE(detail::has_results_directory_arg(tokens, detail::TestRunnerMode::Classic));
  EXPECT_EQ(detail::extract_results_directory_arg(tokens, detail::TestRunnerMode::Classic),
            std::nullopt);
  const auto [dir, cleanup] =
      detail::resolve_trx_results_dir("test", tokens, detail::TestRunnerMode::Classic);
  EXPECT_TRUE(cleanup) << "RTK's own temp dir, so RTK cleans it up";
  EXPECT_NE(dir, std::optional<rtk::PathBuf>(rtk::PathBuf("/tmp/rd2")));

  // The bridge runner really does read its own copy from past the `--`.
  EXPECT_TRUE(detail::has_results_directory_arg(tokens, detail::TestRunnerMode::MtpVsTestBridge));
  EXPECT_EQ(detail::extract_results_directory_arg(tokens, detail::TestRunnerMode::MtpVsTestBridge),
            std::optional<rtk::PathBuf>(rtk::PathBuf("/tmp/rd2")));

  // Before the boundary it is dotnet's own flag in every mode.
  const std::vector<std::string> own_args = {"--results-directory", "/tmp/rd1"};
  const std::vector<Token> own = detail::tokenize_dotnet_args(own_args);
  for (detail::TestRunnerMode mode :
       {detail::TestRunnerMode::Classic, detail::TestRunnerMode::MtpVsTestBridge}) {
    EXPECT_TRUE(detail::has_results_directory_arg(own, mode));
  }
}

TEST(dotnet_cmd, test_resolve_trx_results_dir_generated_directory_is_marked_for_cleanup) {
  const std::vector<std::string> args;

  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  const auto [dir, cleanup] =
      detail::resolve_trx_results_dir("test", tokens, detail::TestRunnerMode::Classic);
  EXPECT_TRUE(dir.has_value());
  EXPECT_TRUE(cleanup);
}

// ---------------------------------------------------------------------------
// Format report handling
// ---------------------------------------------------------------------------

TEST(dotnet_cmd, test_format_all_formatted) {
  const FormatFixture fixture("format_success.json");
  const dotnet_format_report::FormatSummary summary =
      dotnet_format_report::parse_format_report(fixture.path()).expect("parse format report");

  const std::string output = detail::format_dotnet_format_output(summary, true);
  EXPECT_TRUE(rtk::str::contains(output, "ok dotnet format: 2 files formatted correctly"));
}

TEST(dotnet_cmd, test_format_needs_formatting) {
  const FormatFixture fixture("format_changes.json");
  const dotnet_format_report::FormatSummary summary =
      dotnet_format_report::parse_format_report(fixture.path()).expect("parse format report");

  const std::string output = detail::format_dotnet_format_output(summary, true);
  EXPECT_TRUE(rtk::str::contains(output, "Format: 2 files need formatting"));
  EXPECT_TRUE(rtk::str::contains(output, "src/Program.cs (line 42, col 17, WHITESPACE)"));
  EXPECT_TRUE(rtk::str::contains(output, "Run `dotnet format` to apply fixes"));
}

TEST(dotnet_cmd, test_format_temp_file_cleanup) {
  const std::vector<std::string> args;
  const auto [report_path, cleanup] = detail::resolve_format_report_path(detail::tokenize_dotnet_args(args));
  ASSERT_TRUE(report_path.has_value()) << "report path";

  EXPECT_TRUE(cleanup);
  rtk::fs::write(*report_path, "[]").expect("write temp report");
  detail::cleanup_temp_file(*report_path);
  EXPECT_FALSE(report_path->exists());
}

TEST(dotnet_cmd, test_format_user_report_arg_no_cleanup) {
  const std::vector<std::string> args = {"--report", "/tmp/user-format-report.json"};

  const auto [report_path, cleanup] = detail::resolve_format_report_path(detail::tokenize_dotnet_args(args));
  EXPECT_EQ(report_path, std::optional<rtk::PathBuf>(rtk::PathBuf("/tmp/user-format-report.json")));
  EXPECT_FALSE(cleanup);
}

TEST(dotnet_cmd, test_format_preserves_positional_project_argument_order) {
  const std::vector<std::string> args = {"src/App/App.csproj"};

  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  const rtk::Path report_path("/tmp/report.json");
  const std::vector<std::string> effective =
      detail::build_effective_dotnet_format_args(args, tokens, &report_path);
  ASSERT_FALSE(effective.empty());
  EXPECT_EQ(effective.front(), "src/App/App.csproj");
}

TEST(dotnet_cmd, test_format_injects_before_the_users_double_dash) {
  // dotnet parks everything past `--` in UnparsedTokens, so an injected
  // `--verify-no-changes` after the boundary never applies -- format would rewrite the
  // tree while RTK reported check mode.
  const std::vector<std::string> args = {"--", "./src"};

  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  const rtk::Path report_path("/tmp/report.json");
  const std::vector<std::string> effective =
      detail::build_effective_dotnet_format_args(args, tokens, &report_path);

  size_t boundary = effective.size();
  for (size_t i = 0; i < effective.size(); i++) {
    if (effective[i] == "--") {
      boundary = i;
      break;
    }
  }
  ASSERT_LT(boundary, effective.size()) << "boundary";
  size_t verify = effective.size();
  for (size_t i = 0; i < effective.size(); i++) {
    if (effective[i] == "--verify-no-changes") {
      verify = i;
      break;
    }
  }
  ASSERT_LT(verify, effective.size()) << "check mode";
  size_t report = effective.size();
  for (size_t i = 0; i < effective.size(); i++) {
    if (effective[i] == "--report") {
      report = i;
      break;
    }
  }
  ASSERT_LT(report, effective.size()) << "report";
  EXPECT_LT(verify, boundary);
  EXPECT_LT(report, boundary);
}

TEST(dotnet_cmd, test_write_override_detection_and_stripping_agree_on_attached_values) {
  // Detection must agree with stripping: an attached-value spelling ("--write=true") isn't
  // recognized as the --write pseudo-flag at all, so it passes through untouched instead
  // of being silently swallowed while RTK's own injection still fires.
  {
    const std::vector<std::string> args = {"--write=true"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_FALSE(detail::has_write_mode_override(tokens));

    const std::vector<std::string> effective =
        detail::build_effective_dotnet_format_args(args, tokens, nullptr);
    EXPECT_TRUE(contains(effective, "--write=true"))
        << "an unrecognized flag must pass through untouched, not be silently dropped";
    // Since it wasn't recognized as an override, RTK still defaults to its own safe
    // check-only mode.
    EXPECT_TRUE(contains(effective, "--verify-no-changes"));
  }

  {
    // The bare boolean form still works as documented.
    const std::vector<std::string> args = {"--write"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_TRUE(detail::has_write_mode_override(tokens));
    const std::vector<std::string> effective =
        detail::build_effective_dotnet_format_args(args, tokens, nullptr);
    EXPECT_FALSE(contains(effective, "--write"));
    EXPECT_FALSE(contains(effective, "--verify-no-changes"));
  }
}

TEST(dotnet_cmd, test_has_nologo_arg_rejects_attached_value) {
  // -nologo is a pure boolean switch; a broken "-nologo:true" spelling must not be read as
  // "already present" (real dotnet rejects it with "MSB1002: This switch does not take any
  // parameters").
  {
    const std::vector<std::string> args = {"-nologo:true"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_FALSE(detail::has_nologo_arg(tokens));
  }

  // The bare boolean form (in any of its interchangeable legacy MSBuild spellings) still
  // matches as documented.
  for (std::string_view spelling : {std::string_view("-nologo"), std::string_view("--nologo"),
                                    std::string_view("/nologo")}) {
    const std::vector<std::string> args = {std::string(spelling)};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_TRUE(detail::has_nologo_arg(tokens)) << spelling << " should be recognized";
  }
}

TEST(dotnet_cmd, test_has_report_trx_arg_rejects_attached_value) {
  // Same class as --write/--nologo above: a broken attached-value spelling must not be
  // read as "already present".
  {
    const std::vector<std::string> args = {"--report-trx:true"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_FALSE(detail::has_report_trx_arg(tokens));
  }

  {
    const std::vector<std::string> args = {"--report-trx=true"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_FALSE(detail::has_report_trx_arg(tokens));
  }

  // The bare boolean form still matches as documented.
  {
    const std::vector<std::string> args = {"--report-trx"};
    const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
    EXPECT_TRUE(detail::has_report_trx_arg(tokens));
  }
}

TEST(dotnet_cmd, test_format_report_summary_ignores_stale_report_file) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path report = temp_dir.path().join(rtk::Path("report.json"));
  rtk::fs::write(report, "[]").expect("write report");

  const rtk::SystemTime command_started_at =
      rtk::expect(rtk::SystemTime::now().checked_add(rtk::Duration::from_secs(2)), "future timestamp");
  const std::string raw = "RAW OUTPUT";

  const std::string output = detail::format_report_summary_or_raw(&report, true, raw, command_started_at);
  EXPECT_EQ(output, raw);
}

TEST(dotnet_cmd, test_format_report_summary_uses_fresh_report_file) {
  const FormatFixture fixture("format_success.json");
  const std::string raw = "RAW OUTPUT";

  const std::string output =
      detail::format_report_summary_or_raw(&fixture.path(), true, raw, rtk::SystemTime::unix_epoch());
  EXPECT_TRUE(rtk::str::contains(output, "ok dotnet format: 2 files formatted correctly"));
}

TEST(dotnet_cmd, test_cleanup_temp_file_removes_existing_file) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path temp_file = temp_dir.path().join(rtk::Path("temp.binlog"));
  rtk::fs::write(temp_file, "content").expect("write temp file");

  detail::cleanup_temp_file(temp_file);

  EXPECT_FALSE(temp_file.exists());
}

TEST(dotnet_cmd, test_cleanup_temp_file_ignores_missing_file) {
  rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path missing_file = temp_dir.path().join(rtk::Path("missing.binlog"));

  detail::cleanup_temp_file(missing_file);

  EXPECT_FALSE(missing_file.exists());
}

TEST(dotnet_cmd, test_dotnet_grammar_matches_its_table) {
  rtk::core::arg_tokenizer::assert_takes_value_table(
      detail::DOTNET_GRAMMAR,
      std::vector<rtk::core::arg_tokenizer::TakesValueRow>{
          rtk::core::arg_tokenizer::TakesValueRow{
              TokenKind::Long,
              {"a", "arch", "c", "configuration", "f", "filter", "framework", "l", "logger", "os",
               "r", "report", "results-directory", "runtime",
               // The MSBuild dialect folds ASCII case.
               "A", "Configuration", "Logger", "RESULTS-DIRECTORY"},
              std::optional<ValueSpec>(ValueSpec::value()),
          },
      });
}

}  // namespace rtk::cmds::dotnet::dotnet_cmd
