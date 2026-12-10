// Tests for cpp/src/cmds/scala/sbt_cmd.cpp, ported from `#[cfg(test)] mod tests` in
// src/cmds/scala/sbt_cmd.rs.
#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

#include "cmds/scala/sbt_cmd.hpp"
#include "compat/str.hpp"
#include "support/fixture.hpp"

using namespace rtk::cmds::scala::sbt_cmd;  // NOLINT: `use super::*;`
using namespace rtk::cmds::scala::sbt_cmd::detail;

namespace {

size_t count_tokens(std::string_view text) { return rtk::str::split_whitespace(text).size(); }

}  // namespace

// --- sbt test: all-pass ---

TEST(SbtCmd, test_filter_sbt_test_all_pass) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_pass.txt");
  const std::string output = filter_sbt_test(input);

  EXPECT_TRUE(rtk::str::starts_with(output, "sbt test:")) << "output: " << output;
  EXPECT_TRUE(rtk::str::contains(output, "30 passed"));
  EXPECT_TRUE(rtk::str::contains(output, "2 ignored"));
  EXPECT_TRUE(rtk::str::contains(output, "5 suites"));
  EXPECT_TRUE(rtk::str::contains(output, "5s"));
  EXPECT_FALSE(rtk::str::contains(output, '\n')) << "all-pass output should be a single line";
}

TEST(SbtCmd, test_filter_sbt_test_all_pass_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_pass.txt");
  const std::string output = filter_sbt_test(input);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(output)) / static_cast<double>(count_tokens(input)) * 100.0);
  EXPECT_GE(savings, 60.0) << fmt::format("sbt test (pass): expected >=60% savings, got {:.1f}%",
                                          savings);
}

// --- sbt test: ScalaTest failures ---

TEST(SbtCmd, test_filter_sbt_test_with_failures) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_fail.txt");
  const std::string output = filter_sbt_test(input);

  EXPECT_TRUE(rtk::str::contains(output, "15 passed")) << "output: " << output;
  EXPECT_TRUE(rtk::str::contains(output, "3 failed"));
  EXPECT_TRUE(rtk::str::contains(output, "[FAIL]"));
  // Detail lines from the fixture should appear
  EXPECT_TRUE(rtk::str::contains(output, "Expected ServiceException"))
      << "missing failure detail: " << output;
  EXPECT_TRUE(rtk::str::contains(output, "MyServiceSpec.scala:45"));
  EXPECT_TRUE(rtk::str::contains(output, "timed out"));
  EXPECT_TRUE(rtk::str::contains(output, "42 was not equal to 43"));
}

TEST(SbtCmd, test_filter_sbt_test_failures_no_noise) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_fail.txt");
  const std::string output = filter_sbt_test(input);

  // SBT boilerplate must be stripped
  EXPECT_FALSE(rtk::str::contains(output, "welcome to sbt"));
  EXPECT_FALSE(rtk::str::contains(output, "loading settings"));
  EXPECT_FALSE(rtk::str::contains(output, "TestsFailedException"));
  EXPECT_FALSE(rtk::str::contains(output, "Total time:"));
}

TEST(SbtCmd, test_filter_sbt_test_fail_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_fail.txt");
  const std::string output = filter_sbt_test(input);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(output)) / static_cast<double>(count_tokens(input)) * 100.0);
  EXPECT_GE(savings, 40.0) << fmt::format("sbt test (fail): expected >=40% savings, got {:.1f}%",
                                          savings);
}

// --- sbt test: Mockito Scala verification failures ---

TEST(SbtCmd, test_filter_sbt_test_mockito_failure_details) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_mockito_fail.txt");
  const std::string output = filter_sbt_test(input);

  EXPECT_TRUE(rtk::str::contains(output, "4 passed")) << "output: " << output;
  EXPECT_TRUE(rtk::str::contains(output, "2 failed"));
  // Mockito-specific detail lines must appear
  EXPECT_TRUE(rtk::str::contains(output, "WantedButNotInvoked"))
      << "missing Mockito detail: " << output;
  EXPECT_TRUE(rtk::str::contains(output, "Wanted but not invoked"));
  EXPECT_TRUE(rtk::str::contains(output, "TooManyActualInvocations"))
      << "missing second Mockito failure: " << output;
  // Pure JVM stack frames ("at com.example...") must be suppressed;
  // Mockito pointer lines ("-> at com.example...") may remain — they
  // carry the file:line reference that identifies the assertion site.
  for (const std::string_view line : rtk::str::lines(output)) {
    EXPECT_FALSE(rtk::str::starts_with(rtk::str::trim_start(line), "at com."))
        << "bare stack frame leaked into output: " << output;
  }
}

TEST(SbtCmd, test_filter_sbt_test_mockito_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_mockito_fail.txt");
  const std::string output = filter_sbt_test(input);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(output)) / static_cast<double>(count_tokens(input)) * 100.0);
  EXPECT_GE(savings, 40.0) << fmt::format("sbt test (mockito): expected >=40% savings, got {:.1f}%",
                                          savings);
}

// --- sbt test: ScalaMock expectation failures ---

TEST(SbtCmd, test_filter_sbt_test_scalamock_failure_details) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_scalamock_fail.txt");
  const std::string output = filter_sbt_test(input);

  EXPECT_TRUE(rtk::str::contains(output, "5 passed")) << "output: " << output;
  EXPECT_TRUE(rtk::str::contains(output, "2 failed"));
  // ScalaMock-specific detail lines must appear
  EXPECT_TRUE(rtk::str::contains(output, "Unexpected call"))
      << "missing ScalaMock detail: " << output;
  EXPECT_TRUE(rtk::str::contains(output, "Unsatisfied expectation"));
}

TEST(SbtCmd, test_filter_sbt_test_scalamock_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_scalamock_fail.txt");
  const std::string output = filter_sbt_test(input);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(output)) / static_cast<double>(count_tokens(input)) * 100.0);
  EXPECT_GE(savings, 40.0) << fmt::format("sbt test (scalamock): expected >=40% savings, got {:.1f}%",
                                          savings);
}

// --- integration tests (it:test, IntegrationTest/test) ---

TEST(SbtCmd, test_filter_sbt_it_test_pass) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_it_test_pass.txt");
  const std::string output = filter_sbt_test(input);  // same filter as sbt test

  EXPECT_TRUE(rtk::str::starts_with(output, "sbt test:")) << "output: " << output;
  EXPECT_TRUE(rtk::str::contains(output, "5 passed"));
  EXPECT_TRUE(rtk::str::contains(output, "2 suites"));
  EXPECT_TRUE(rtk::str::contains(output, "18s"));
  EXPECT_FALSE(rtk::str::contains(output, '\n')) << "all-pass output should be a single line";
}

TEST(SbtCmd, test_is_integration_test_cmd) {
  EXPECT_TRUE(is_integration_test_cmd("it:test"));
  EXPECT_TRUE(is_integration_test_cmd("IntegrationTest/test"));
  EXPECT_TRUE(is_integration_test_cmd("integration-test/test"));
  EXPECT_TRUE(is_integration_test_cmd("e2e/test"));
  EXPECT_TRUE(is_integration_test_cmd("it:test"));
  EXPECT_FALSE(is_integration_test_cmd("test"));
  EXPECT_FALSE(is_integration_test_cmd("compile"));
  EXPECT_FALSE(is_integration_test_cmd("assembly"));
}

TEST(SbtCmd, test_is_test_task) {
  EXPECT_TRUE(is_test_task("testOnly"));
  EXPECT_TRUE(is_test_task("testQuick"));
  EXPECT_TRUE(is_test_task("Test/testOnly"));
  EXPECT_TRUE(is_test_task("core/testOnly"));
  EXPECT_TRUE(is_test_task("it:testOnly"));
  EXPECT_TRUE(is_test_task("testOnly com.example.MySpec"));
  EXPECT_TRUE(is_test_task("testOnly *CalcSpec"));
  EXPECT_TRUE(is_test_task("core/testOnly com.example.MySpec"));
  EXPECT_FALSE(is_test_task("test"));
  EXPECT_FALSE(is_test_task("Test/test"));
  EXPECT_FALSE(is_test_task("testOnlyFoo"));
  EXPECT_FALSE(is_test_task("compile"));
  EXPECT_FALSE(is_test_task("clean; testOnly com.example.MySpec"));
}

// --- sbt test: munit format ---

TEST(SbtCmd, test_filter_sbt_test_munit_pass) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_munit_pass.txt");
  const std::string output = filter_sbt_test(input);

  EXPECT_TRUE(rtk::str::starts_with(output, "sbt test:")) << "output: " << output;
  EXPECT_TRUE(rtk::str::contains(output, "12 passed")) << "output: " << output;
  EXPECT_FALSE(rtk::str::contains(output, '\n')) << "all-pass output should be a single line";
  EXPECT_FALSE(rtk::str::contains(output, "parse error")) << "output: " << output;
}

TEST(SbtCmd, test_filter_sbt_test_munit_fail) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_munit_fail.txt");
  const std::string output = filter_sbt_test(input);

  EXPECT_TRUE(rtk::str::contains(output, "8 passed")) << "output: " << output;
  EXPECT_TRUE(rtk::str::contains(output, "2 failed")) << "output: " << output;
  EXPECT_TRUE(rtk::str::contains(output, "[FAIL]")) << "output: " << output;
  EXPECT_FALSE(rtk::str::contains(output, "parse error")) << "output: " << output;
}

TEST(SbtCmd, test_filter_sbt_test_munit_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_test_munit_pass.txt");
  const std::string output = filter_sbt_test(input);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(output)) / static_cast<double>(count_tokens(input)) * 100.0);
  EXPECT_GE(savings, 60.0) << fmt::format("sbt test (munit): expected >=60% savings, got {:.1f}%",
                                          savings);
}

// --- sbt compile ---

TEST(SbtCmd, test_filter_sbt_compile_success) {
  const std::string input =
      "[info] loading settings for project root from build.sbt ...\n"
      "[info] Compiling 15 Scala sources to /target/scala-2.13/classes ...\n"
      "[success] Total time: 12 s, completed Jan 15, 2025";
  const std::string output = filter_sbt_compile(input);

  EXPECT_TRUE(rtk::str::contains(output, "sbt compile:"));
  EXPECT_TRUE(rtk::str::contains(output, "15 sources"));
  EXPECT_TRUE(rtk::str::contains(output, "12s"));
}

TEST(SbtCmd, test_filter_sbt_compile_errors) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_compile_error.txt");
  const std::string output = filter_sbt_compile(input);

  EXPECT_TRUE(rtk::str::contains(output, "sbt compile:"));
  EXPECT_TRUE(rtk::str::contains(output, "errors"));
  EXPECT_TRUE(rtk::str::contains(output, "type mismatch"));
  EXPECT_TRUE(rtk::str::contains(output, "not found: value"));
}

TEST(SbtCmd, test_filter_sbt_compile_error_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/sbt/sbt_compile_error.txt");
  const std::string output = filter_sbt_compile(input);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(output)) / static_cast<double>(count_tokens(input)) * 100.0);
  EXPECT_GE(savings, 30.0) << fmt::format("sbt compile (error): expected >=30% savings, got {:.1f}%",
                                          savings);
}

// --- sbt run ---

TEST(SbtCmd, test_filter_sbt_run_strips_noise) {
  const std::string input =
      "[info] welcome to sbt 1.9.7\n"
      "[info] loading settings for project root from build.sbt ...\n"
      "[info] set current project to myapp\n"
      "[info] running com.example.Main\n"
      "[info] Hello, World!\n"
      "[info] Server started on port 8080\n"
      "[success] Total time: 3 s, completed Jan 15, 2025";
  const std::string output = filter_sbt_run(input);

  EXPECT_TRUE(rtk::str::contains(output, "Hello, World!"));
  EXPECT_TRUE(rtk::str::contains(output, "Server started on port 8080"));
  EXPECT_FALSE(rtk::str::contains(output, "welcome to sbt"));
  EXPECT_FALSE(rtk::str::contains(output, "loading settings"));
  EXPECT_FALSE(rtk::str::contains(output, "set current project"));
  EXPECT_FALSE(rtk::str::contains(output, "running com.example"));
  EXPECT_FALSE(rtk::str::contains(output, "Total time:"));
}

// --- edge cases ---

TEST(SbtCmd, test_filter_sbt_test_empty_input) {
  // Empty command output must produce empty filtered output (guard::never_worse
  // invariant): RTK never emits tokens the underlying command didn't.
  EXPECT_TRUE(filter_sbt_test("").empty());
}

TEST(SbtCmd, test_filter_sbt_compile_empty_input) { EXPECT_TRUE(filter_sbt_compile("").empty()); }

TEST(SbtCmd, test_filter_sbt_run_empty_input) { EXPECT_TRUE(filter_sbt_run("").empty()); }
