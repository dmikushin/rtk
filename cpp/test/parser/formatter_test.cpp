// Tests for src/parser/formatter.rs.
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

#include "compat/str.hpp"
#include "parser/formatter.hpp"
#include "parser/types.hpp"

namespace {

using rtk::parser::formatter::FormatMode;
using rtk::parser::formatter::from_verbosity;
using rtk::parser::types::Dependency;
using rtk::parser::types::DependencyState;
using rtk::parser::types::TestFailure;
using rtk::parser::types::TestResult;

TestFailure make_failure(const std::string& name, const std::string& error) {
  TestFailure f;
  f.test_name = name;
  f.file_path = "tests/e2e.spec.ts";
  f.error_message = error;
  f.stack_trace = std::nullopt;
  return f;
}

TestResult make_result(size_t passed, std::vector<TestFailure> failures) {
  TestResult r;
  r.total = passed + failures.size();
  r.passed = passed;
  r.failed = failures.size();
  r.skipped = 0;
  r.duration_ms = 1500;
  r.failures = std::move(failures);
  return r;
}

Dependency make_dep(const std::string& name, const std::string& version,
                    std::optional<std::string> latest) {
  Dependency d;
  d.name = name;
  d.current_version = version;
  d.latest_version = std::move(latest);
  d.wanted_version = std::nullopt;
  d.dev_dependency = false;
  return d;
}

TEST(parser_formatter, test_dependency_state_plain_listing_shows_packages) {
  DependencyState state;
  state.total_packages = 2;
  state.outdated_count = 0;
  state.dependencies = {make_dep("react", "18.0.0", std::nullopt),
                        make_dep("typescript", "5.0.0", std::nullopt)};
  std::string out = state.format_compact();
  EXPECT_TRUE(rtk::str::contains(out, "react")) << "package name missing";
  EXPECT_TRUE(rtk::str::contains(out, "typescript")) << "package name missing";
  EXPECT_FALSE(rtk::str::contains(out, "up-to-date"))
      << "false positive: plain listing should not say up-to-date";
}

// RED: format_compact must show the full error message, not just 2 lines.
// Playwright errors contain the expected/received diff and call log starting
// at line 3+. Truncating to 2 lines leaves the agent with no debug info.
TEST(parser_formatter, test_compact_shows_full_error_message) {
  std::string error =
      "Error: expect(locator).toHaveText(expected)\n\nExpected: 'Submit'\nReceived: 'Loading'\n\n"
      "Call log:\n  - waiting for getByRole('button', { name: 'Submit' })";
  TestResult result = make_result(5, {make_failure("should click submit", error)});

  std::string output = result.format_compact();

  EXPECT_TRUE(rtk::str::contains(output, "Expected: 'Submit'"))
      << "format_compact must preserve expected/received diff\nGot:\n"
      << output;
  EXPECT_TRUE(rtk::str::contains(output, "Received: 'Loading'"))
      << "format_compact must preserve received value\nGot:\n"
      << output;
  EXPECT_TRUE(rtk::str::contains(output, "Call log:"))
      << "format_compact must preserve call log\nGot:\n"
      << output;
}

// RED: summary line stays compact regardless of failure detail
TEST(parser_formatter, test_compact_summary_line_is_concise) {
  TestResult result = make_result(28, {make_failure("test", "some error")});
  std::string output = result.format_compact();
  std::vector<std::string_view> lines = rtk::str::lines(output);
  std::string_view first_line = lines.empty() ? std::string_view() : lines[0];
  EXPECT_TRUE(rtk::str::contains(first_line, "28") && rtk::str::contains(first_line, "1"))
      << "First line must show pass/fail counts, got: " << first_line;
}

// RED: all-pass output stays compact (no failure detail bloat)
TEST(parser_formatter, test_compact_all_pass_is_one_line) {
  TestResult result = make_result(10, {});
  std::string output = result.format_compact();
  EXPECT_LE(rtk::str::lines(output).size(), 3u)
      << "All-pass output should be compact, got " << rtk::str::lines(output).size()
      << " lines:\n"
      << output;
}

// RED: error_message with only 1 line still works (no trailing noise)
TEST(parser_formatter, test_compact_single_line_error_no_trailing_noise) {
  TestResult result = make_result(0, {make_failure("should work", "Timeout exceeded")});
  std::string output = result.format_compact();
  EXPECT_TRUE(rtk::str::contains(output, "Timeout exceeded"))
      << "Single-line error must appear\nGot:\n"
      << output;
}

// Not in the Rust test module: FormatMode::from_verbosity and the provided
// `format(mode)` dispatch have no Rust test, but every other module calls them
// (pipe_cmd's vitest_wrapper, the *Parser impls), so they are covered here.
TEST(parser_formatter, from_verbosity_maps_modes) {
  EXPECT_EQ(from_verbosity(0), FormatMode::Compact);
  EXPECT_EQ(from_verbosity(1), FormatMode::Verbose);
  EXPECT_EQ(from_verbosity(2), FormatMode::Ultra);
  EXPECT_EQ(from_verbosity(9), FormatMode::Ultra);
}

TEST(parser_formatter, format_dispatch_matches_the_per_mode_methods) {
  TestResult result = make_result(3, {make_failure("x", "boom")});
  EXPECT_EQ(result.format(FormatMode::Compact), result.format_compact());
  EXPECT_EQ(result.format(FormatMode::Verbose), result.format_verbose());
  EXPECT_EQ(result.format(FormatMode::Ultra), result.format_ultra());
}

}  // namespace
