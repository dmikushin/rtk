// Tests for cmds/js/vitest_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/js/vitest_cmd.rs. Inputs, assertions and assertion messages are
// the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <optional>
#include <string>
#include <vector>

#include "cmds/js/vitest_cmd.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"
#include "parser/mod.hpp"
#include "parser/types.hpp"

namespace {

using rtk::cmds::js::vitest_cmd::detail::format_passthrough_output_with_limit;
using rtk::cmds::js::vitest_cmd::detail::format_test_output;
using rtk::cmds::js::vitest_cmd::detail::FormattedTestOutput;
using rtk::cmds::js::vitest_cmd::detail::jest_invocation;
using rtk::cmds::js::vitest_cmd::detail::render_test_output_with_hints;
using rtk::cmds::js::vitest_cmd::detail::vitest_invocation;
using rtk::cmds::js::vitest_cmd::VitestParser;

std::vector<std::string> args(const std::vector<std::string_view>& values) {
  std::vector<std::string> out;
  for (std::string_view value : values) out.emplace_back(value);
  return out;
}

TEST(vitest_cmd, test_vitest_invocation_runs_vitest) {
  const auto invocation = vitest_invocation(args({"src/a.test.ts"}));

  EXPECT_EQ(invocation.framework, "vitest");
}

TEST(vitest_cmd, test_jest_invocation_runs_jest_once_with_json_output) {
  const auto invocation = jest_invocation(args({"src/a.test.js"}));

  EXPECT_EQ(invocation.framework, "jest");
  EXPECT_EQ(invocation.args, args({"--no-watch", "--json", "src/a.test.js"}));
  EXPECT_FALSE(invocation.passthrough);
}

TEST(vitest_cmd, test_jest_invocation_drops_run_json_reporter_and_watch_args) {
  const auto invocation = jest_invocation(args(
      {"run", "--json", "--reporters=default", "--watch", "-t", "adds", "src/a.test.js"}));

  EXPECT_EQ(invocation.args, args({"--no-watch", "--json", "-t", "adds", "src/a.test.js"}));
}

TEST(vitest_cmd, test_jest_invocation_keeps_run_after_first_arg) {
  auto invocation = jest_invocation(args({"-t", "run", "src/ok.test.js"}));

  EXPECT_EQ(invocation.args, args({"--no-watch", "--json", "-t", "run", "src/ok.test.js"}));

  invocation = jest_invocation(args({"run", "-t", "run"}));

  EXPECT_EQ(invocation.args, args({"--no-watch", "--json", "-t", "run"}));

  // Only the raw first argument is checked, before skipped flags are removed.
  invocation = jest_invocation(args({"--watch", "run"}));

  EXPECT_EQ(invocation.args, args({"--no-watch", "--json", "run"}));

  // Only the first leading `run` is dropped, not every leading `run`.
  invocation = jest_invocation(args({"run", "run"}));

  EXPECT_EQ(invocation.args, args({"--no-watch", "--json", "run"}));
}

TEST(vitest_cmd, test_vitest_parser_json) {
  const std::string json = R"({
            "numTotalTests": 13,
            "numPassedTests": 13,
            "numFailedTests": 0,
            "numPendingTests": 0,
            "testResults": [],
            "startTime": 1000
        })";

  auto result = VitestParser::parse(json);
  EXPECT_EQ(result.tier(), 1);
  EXPECT_TRUE(result.is_ok());

  const auto data = result.unwrap();
  EXPECT_EQ(data.total, 13);
  EXPECT_EQ(data.passed, 13);
  EXPECT_EQ(data.failed, 0);
  EXPECT_EQ(data.duration_ms, std::nullopt);
}

TEST(vitest_cmd, test_vitest_parser_regex_fallback) {
  const std::string text = R"(
 Test Files  2 passed (2)
      Tests  13 passed (13)
   Duration  450ms
        )";

  auto result = VitestParser::parse(text);
  EXPECT_EQ(result.tier(), 2);  // Degraded
  EXPECT_TRUE(result.is_ok());

  const auto data = result.unwrap();
  EXPECT_EQ(data.passed, 13);
  EXPECT_EQ(data.failed, 0);
}

TEST(vitest_cmd, test_vitest_parser_passthrough) {
  const std::string invalid = "random output with no structure";
  auto result = VitestParser::parse(invalid);
  EXPECT_EQ(result.tier(), 3);  // Passthrough
  EXPECT_FALSE(result.is_ok());
}

TEST(vitest_cmd, test_strip_ansi) {
  const std::string input = "\x1b[32m✓\x1b[0m test passed";
  const std::string output = rtk::core::utils::strip_ansi(input);
  EXPECT_EQ(output, "✓ test passed");
  EXPECT_FALSE(rtk::str::contains(output, "\x1b"));
}

TEST(vitest_cmd, test_vitest_parser_with_pnpm_prefix) {
  const std::string input = R"(
Scope: all 6 workspace projects
 WARN  deprecated inflight@1.0.6: This module is not supported

{"numTotalTests": 13, "numPassedTests": 13, "numFailedTests": 0, "numPendingTests": 0, "testResults": [], "startTime": 1000}
)";
  auto result = VitestParser::parse(input);
  EXPECT_EQ(result.tier(), 1) << "Should succeed with Tier 1 (full parse)";
  EXPECT_TRUE(result.is_ok());

  const auto data = result.unwrap();
  EXPECT_EQ(data.total, 13);
  EXPECT_EQ(data.passed, 13);
  EXPECT_EQ(data.failed, 0);
}

TEST(vitest_cmd, test_vitest_parser_with_dotenv_prefix) {
  const std::string input =
      R"([dotenv] Loading environment variables from .env
[dotenv] Injected 5 variables

{"numTotalTests": 5, "numPassedTests": 4, "numFailedTests": 1, "numPendingTests": 0, "testResults": [], "startTime": 2000}
)";
  auto result = VitestParser::parse(input);
  EXPECT_EQ(result.tier(), 1) << "Should succeed with Tier 1 (full parse)";
  EXPECT_TRUE(result.is_ok());

  const auto data = result.unwrap();
  EXPECT_EQ(data.total, 5);
  EXPECT_EQ(data.passed, 4);
  EXPECT_EQ(data.failed, 1);
  EXPECT_EQ(data.duration_ms, std::nullopt);
}

TEST(vitest_cmd, test_vitest_parser_with_nested_json) {
  const std::string input =
      R"(prefix text
{"numTotalTests": 2, "numPassedTests": 2, "numFailedTests": 0, "numPendingTests": 0, "testResults": [{"name": "test.js", "assertionResults": [{"fullName": "nested test", "status": "passed", "failureMessages": []}]}], "startTime": 1000}
)";
  auto result = VitestParser::parse(input);
  EXPECT_EQ(result.tier(), 1) << "Should succeed with Tier 1 (full parse)";
  EXPECT_TRUE(result.is_ok());

  const auto data = result.unwrap();
  EXPECT_EQ(data.total, 2);
  EXPECT_EQ(data.passed, 2);
}

TEST(vitest_cmd, test_vitest_effective_args_inject_json_reporter_by_default) {
  const auto effective = vitest_invocation(args({"run", "constants.test.ts", "--watch"}));

  EXPECT_FALSE(effective.passthrough);
  EXPECT_EQ(effective.args, args({"run", "--reporter=json", "constants.test.ts"}));
}

TEST(vitest_cmd, test_vitest_effective_args_preserve_explicit_reporter_equals) {
  const auto effective = vitest_invocation(args({"constants.test.ts", "--reporter=verbose"}));

  EXPECT_TRUE(effective.passthrough);
  EXPECT_EQ(effective.args, args({"run", "constants.test.ts", "--reporter=verbose"}));
}

TEST(vitest_cmd, test_vitest_effective_args_preserve_explicit_reporter_value) {
  const auto effective =
      vitest_invocation(args({"run", "constants.test.ts", "--reporter", "verbose"}));

  EXPECT_TRUE(effective.passthrough);
  EXPECT_EQ(effective.args, args({"run", "constants.test.ts", "--reporter", "verbose"}));
}

TEST(vitest_cmd, test_vitest_explicit_reporter_keeps_verbose_output) {
  const std::string output = R"(
 ✓ constants/publicPaths.test.ts > public paths > keeps docs path
 ✓ constants/publicPaths.test.ts > public paths > keeps app path

 Test Files  1 passed (1)
      Tests  2 passed (2)
   Duration  450ms
)";

  const auto filtered = format_test_output("vitest", output, output, true, 0);

  EXPECT_TRUE(rtk::str::contains(filtered.text, "keeps docs path"));
  EXPECT_TRUE(rtk::str::contains(filtered.text, "keeps app path"));
  EXPECT_TRUE(rtk::str::contains(filtered.text, "Tests  2 passed"));
  EXPECT_FALSE(filtered.truncated);
}

TEST(vitest_cmd, test_vitest_explicit_reporter_truncated_output_adds_recovery_hint) {
  const std::string output =
      fmt::format("{}\n Test Files  1 passed (1)\n      Tests  80 passed (80)\n",
                  rtk::str::repeat(
                      " ✓ constants/publicPaths.test.ts > public paths > keeps verbose case\n", 80));

  const auto filtered = format_passthrough_output_with_limit(output, 200);
  const std::string rendered = render_test_output_with_hints(
      filtered, output, "vitest_run", 0,
      [&output](std::string_view raw, std::string_view label) -> std::optional<std::string> {
        EXPECT_EQ(raw, output);
        EXPECT_EQ(label, "vitest_run");
        return std::string("[full output: /tmp/vitest_run.log]");
      },
      [](std::string_view, std::string_view, int32_t) -> std::optional<std::string> {
        return std::string("[full output: wrong-path.log]");
      });

  EXPECT_TRUE(filtered.truncated);
  EXPECT_TRUE(rtk::str::contains(rendered, "[RTK:PASSTHROUGH] Output truncated"));
  EXPECT_TRUE(rtk::str::contains(rendered, "[full output: /tmp/vitest_run.log]"));
  EXPECT_FALSE(rtk::str::contains(rendered, "wrong-path.log"));
}

// --- Tier 3 (Passthrough) content-loss + tracking regression tests ---

TEST(vitest_cmd, test_genuine_parse_failure_with_stdout_marks_parse_failure_and_keeps_content) {
  const std::string stdout_ = "random output with no structure that fails all parse tiers";
  const std::string combined = stdout_;

  const auto filtered = format_test_output("vitest", stdout_, combined, false, 0);

  EXPECT_TRUE(filtered.is_parse_failure);
  EXPECT_TRUE(rtk::str::contains(filtered.text, "random output with no structure"));
}

TEST(vitest_cmd, test_genuine_parse_failure_empty_stdout_uses_combined_stderr) {
  // Regression: previously format_passthrough_output(stdout) was called
  // with an empty stdout, producing empty/near-empty output even though
  // stderr (part of `combined`) had real failure content.
  const std::string stdout_ = "";
  const std::string combined = "Error: could not resolve entry module 'src/index.ts'";

  const auto filtered = format_test_output("vitest", stdout_, combined, false, 0);

  EXPECT_TRUE(filtered.is_parse_failure);
  EXPECT_TRUE(rtk::str::contains(filtered.text, "Error: could not resolve entry module"));
}

TEST(vitest_cmd, test_explicit_passthrough_requested_is_not_a_parse_failure) {
  const std::string output = " ✓ some.test.ts > case\n Tests  1 passed (1)\n";

  const auto filtered = format_test_output("vitest", output, output, true, 0);

  EXPECT_FALSE(filtered.is_parse_failure);
  EXPECT_TRUE(rtk::str::contains(filtered.text, "Tests  1 passed"));
}

TEST(vitest_cmd, test_full_json_parse_is_not_a_parse_failure) {
  const std::string json = R"({
            "numTotalTests": 1,
            "numPassedTests": 1,
            "numFailedTests": 0,
            "numPendingTests": 0,
            "testResults": [],
            "startTime": 1000
        })";

  const auto filtered = format_test_output("vitest", json, json, false, 0);

  EXPECT_FALSE(filtered.is_parse_failure);
}

TEST(vitest_cmd, test_degraded_regex_fallback_is_not_a_parse_failure) {
  const std::string text = R"(
 Test Files  1 passed (1)
      Tests  5 passed (5)
   Duration  10ms
        )";

  const auto filtered = format_test_output("vitest", text, text, false, 0);

  EXPECT_FALSE(filtered.is_parse_failure);
}

/// The hint goes on the line after the report, reusing the report's own terminator,
/// and stands alone when there is no report.
TEST(vitest_cmd, test_vitest_hint_joins_without_a_blank_line) {
  const auto render = [](const std::string& text) {
    return render_test_output_with_hints(
        FormattedTestOutput::new_(text), "raw", "vitest_run", 1,
        [](std::string_view, std::string_view) -> std::optional<std::string> { return std::nullopt; },
        [](std::string_view, std::string_view, int32_t) -> std::optional<std::string> {
          return std::string("[full output: vitest_run.log]");
        });
  };

  EXPECT_EQ(render("Tests: 1 failed\n"), "Tests: 1 failed\n[full output: vitest_run.log]");
  EXPECT_EQ(render(""), "[full output: vitest_run.log]");
}

}  // namespace
