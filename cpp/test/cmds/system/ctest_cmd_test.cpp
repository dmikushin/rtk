// Port of the #[cfg(test)] mod tests of src/cmds/system/ctest_cmd.rs.
#include "cmds/system/ctest_cmd.hpp"

#include "compat/str.hpp"
#include "support/fixture.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace ctest = rtk::cmds::system::ctest_cmd;

namespace {

std::vector<std::string> args_of(std::initializer_list<std::string_view> words) {
  std::vector<std::string> out;
  for (auto w : words) out.emplace_back(w);
  return out;
}

size_t count_tokens(std::string_view s) { return rtk::str::split_whitespace(s).size(); }

double savings_pct(std::string_view input, std::string_view output) {
  return 100.0 - (static_cast<double>(count_tokens(output)) /
                      static_cast<double>(count_tokens(input)) *
                  100.0);
}

/// Tee hints carry a per-run file path, so truncation tests compare
/// everything except those lines.
std::string without_tee_hints(std::string_view output) {
  std::vector<std::string_view> kept;
  for (auto line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim_start(line);
    if (!rtk::str::starts_with(trimmed, "[full output:") &&
        !rtk::str::starts_with(trimmed, "[see remaining:")) {
      kept.push_back(line);
    }
  }
  return rtk::str::join(kept, "\n");
}

struct FailedParts {
  std::string rendered;
  std::string full;
  bool truncated = false;
};

FailedParts failed_section_parts(std::string_view input) {
  const std::vector<std::string> lines = ctest::detail::build_logical_lines(input);
  ctest::ParsedTests parsed_tests = ctest::detail::parse_tests(lines);
  const ctest::LineSet framing_lines = ctest::detail::collect_framing_line_indices(
      lines, parsed_tests.tests, parsed_tests.result_lines);
  std::vector<const ctest::TestCase*> failed_tests;
  for (const auto& test : parsed_tests.tests) {
    if (ctest::is_failure(test)) failed_tests.push_back(&test);
  }
  ctest::FailedSection section =
      ctest::detail::build_failed_section(lines, failed_tests, framing_lines);
  return FailedParts{section.rendered, section.full, section.truncated};
}

}  // namespace

TEST(ctest_cmd, filters_all_pass_output_to_summary_and_slowest_tests) {
  const std::string output = R"(Test project /tmp/build
    Start 1: fast_case
1/3 Test #1: fast_case ........................   Passed    0.01 sec
    Start 2: slow_case
2/3 Test #2: slow_case ........................   Passed    1.20 sec
    Start 3: medium_case
3/3 Test #3: medium_case ......................   Passed    0.30 sec

100% tests passed, 0 tests failed out of 3

Total Test time (real) =   1.51 sec
)";

  const std::string filtered = ctest::filter_ctest_output(output);

  EXPECT_TRUE(rtk::str::contains(filtered, "ctest: 3/3 passed (1.51 sec)")) << filtered;
  EXPECT_TRUE(rtk::str::contains(filtered, "slow_case 1.20 sec")) << filtered;
  EXPECT_TRUE(rtk::str::contains(filtered, "medium_case 0.30 sec")) << filtered;
  EXPECT_FALSE(rtk::str::contains(filtered, "Start 1")) << filtered;
  EXPECT_FALSE(rtk::str::contains(filtered, "Test #1")) << filtered;
}

TEST(ctest_cmd, preserves_failure_output_and_drops_passing_noise) {
  const std::string output = R"(Test project /tmp/build
    Start 1: passing_case
1/2 Test #1: passing_case .....................   Passed    0.01 sec
    Start 2: failing_case
2/2 Test #2: failing_case .....................***Failed    0.02 sec
expected: 42
actual:   41

50% tests passed, 1 tests failed out of 2

Total Test time (real) =   0.03 sec

The following tests FAILED:
	  2 - failing_case (Failed)
Errors while running CTest
Use "--rerun-failed --output-on-failure" to re-run the failed cases verbosely.
)";

  const std::string filtered = ctest::filter_ctest_output(output);

  ASSERT_EQ(filtered,
            R"(ctest: 1/2 passed, 1 failed (0.03 sec)
failed:
  #2 failing_case (Failed, 0.02 sec)
    expected: 42
    actual:   41

Errors while running CTest
Use "--rerun-failed --output-on-failure" to re-run the failed cases verbosely.)");
}

TEST(ctest_cmd, reports_unparsed_failure_from_raw_trailer) {
  const std::string input = R"(Test project /tmp/build
    Start 1: broken
1/1 Test #1: broken ...........................***Failed

0% tests passed, 1 tests failed out of 1

The following tests FAILED:
	  1 - broken (Failed)
)";

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 0/1 passed, 1 failed
failed (unparsed, raw):
    1 - broken (Failed))");
}

TEST(ctest_cmd, omits_raw_failure_when_parsed_failures_cover_summary) {
  const std::string input = R"(Test project /tmp/build
    Start 1: broken
1/1 Test #1: broken ...........................***Failed    0.00 sec
REAL-EVIDENCE-broken

0% tests passed, 1 tests failed out of 1

The following tests FAILED:
	  1 - broken (Failed)
Errors while running CTest
)";

  const std::string filtered = ctest::filter_ctest_output(input);

  ASSERT_EQ(filtered,
            R"(ctest: 0/1 passed, 1 failed
failed:
  #1 broken (Failed, 0.00 sec)
    REAL-EVIDENCE-broken

Errors while running CTest)");
  EXPECT_FALSE(rtk::str::contains(filtered, "failed (unparsed, raw):"));
}

TEST(ctest_cmd, preserves_timeout_and_exception_failure_details) {
  const std::string output = R"(Test project /tmp/build
    Start 1: passing_case
1/3 Test #1: passing_case .....................   Passed    0.01 sec
    Start 2: timeout_case
2/3 Test #2: timeout_case .....................***Timeout   1.00 sec
timeout diagnostics
    Start 3: segfault_case
3/3 Test #3: segfault_case ....................***Exception: SegFault  0.02 sec
fatal signal details

33% tests passed, 2 tests failed out of 3

Total Test time (real) =   1.03 sec

The following tests FAILED:
	  2 - timeout_case (Timeout)
	  3 - segfault_case (SEGFAULT)
Errors while running CTest
)";

  const std::string filtered = ctest::filter_ctest_output(output);

  ASSERT_EQ(filtered,
            R"(ctest: 1/3 passed, 2 failed (1.03 sec)
failed:
  #2 timeout_case (Timeout, 1.00 sec)
    timeout diagnostics
  #3 segfault_case (Exception: SegFault, 0.02 sec)
    fatal signal details

Errors while running CTest)");
  EXPECT_FALSE(rtk::str::contains(filtered, "[full output:"));
  const FailedParts parts = failed_section_parts(output);
  EXPECT_FALSE(parts.truncated);
}

TEST(ctest_cmd, separates_disabled_tests_and_preserves_pre_result_diagnostics) {
  const std::string output = R"(Test project /tmp/build
    Start 1: passing_case
1/4 Test #1: passing_case .....................   Passed    0.00 sec
    Start 2: disabled_case
2/4 Test #2: disabled_case ....................***Not Run (Disabled)   0.00 sec
    Start 3: missing_case
Could not find executable missing-command
Looked in: Debug/missing-command
3/4 Test #3: missing_case .....................***Not Run   0.00 sec
    Start 4: timeout_case
4/4 Test #4: timeout_case .....................***Timeout   0.14 sec

33% tests passed, 2 tests failed out of 3

Total Test time (real) =   0.15 sec

The following tests did not run:
	  2 - disabled_case (Disabled)

The following tests FAILED:
	  3 - missing_case (Not Run)
	  4 - timeout_case (Timeout)
Unable to find executable: missing-command
Errors while running CTest
)";

  const std::string filtered = ctest::filter_ctest_output(output);

  ASSERT_EQ(filtered,
            R"(ctest: 1/3 passed, 2 failed, 1 disabled (0.15 sec)
failed:
  #3 missing_case (Not Run, 0.00 sec)
    Could not find executable missing-command
    Looked in: Debug/missing-command
  #4 timeout_case (Timeout, 0.14 sec)

Unable to find executable: missing-command
Errors while running CTest)");
}

TEST(ctest_cmd, summarizes_disabled_tests_without_counting_them_as_passed) {
  const std::string output = R"(Test project /tmp/build
    Start 1: passing_case
1/2 Test #1: passing_case .....................   Passed    0.01 sec
    Start 2: disabled_case
2/2 Test #2: disabled_case ....................***Not Run (Disabled)   0.00 sec

100% tests passed, 0 tests failed out of 1

Total Test time (real) =   0.01 sec
)";

  EXPECT_EQ(ctest::filter_ctest_output(output),
            "ctest: 1/1 passed, 1 disabled (0.01 sec)\nslowest:\n  passing_case 0.01 sec");
}

TEST(ctest_cmd, passes_unknown_output_through) {
  const std::string output = "ctest custom output\nwith no recognizable summary\n";
  EXPECT_EQ(ctest::filter_ctest_output(output), std::string(rtk::str::trim(output)));
}

TEST(ctest_cmd, verbose_flags_passthrough) {
  EXPECT_TRUE(ctest::should_passthrough(args_of({"-V"})));
  EXPECT_TRUE(ctest::should_passthrough(args_of({"--show-only=json-v1"})));
  EXPECT_TRUE(ctest::should_passthrough(args_of({"--help-command"})));
  EXPECT_TRUE(ctest::should_passthrough(args_of({"/?"})));
  for (const char* dashboard_arg :
       {"-D", "-DExperimental", "--dashboard", "-M", "--test-model", "-T", "--test-action",
        "-S", "--script", "-SP", "--script-new-process", "--build-and-test"}) {
    EXPECT_TRUE(ctest::should_passthrough(args_of({dashboard_arg}))) << dashboard_arg;
  }
  EXPECT_FALSE(ctest::should_passthrough(args_of({"--output-on-failure"})));
}

TEST(ctest_cmd, the_test_action_stays_filtered_and_other_actions_do_not) {
  for (const auto& filtered :
       std::vector<std::vector<std::string>>{{"-T", "Test"},
                                             {"-T", "test"},
                                             {"--test-action", "Test"},
                                             {"--test-action=Test"},
                                             {"-M", "Nightly", "-T", "Test"},
                                             {"-T", "Test", "--output-on-failure"}}) {
    EXPECT_FALSE(ctest::should_passthrough(filtered))
        << rtk::str::join(filtered, " ") << " should be filtered";
  }

  for (const auto& passthrough :
       std::vector<std::vector<std::string>>{{"-T", "Coverage"},
                                             {"-T", "MemCheck"},
                                             {"--test-action", "Submit"},
                                             {"-T", "Test", "-T", "Coverage"},
                                             {"-M", "Nightly"},
                                             {"--test-model", "Continuous"}}) {
    EXPECT_TRUE(ctest::should_passthrough(passthrough))
        << rtk::str::join(passthrough, " ") << " should pass through";
  }
}

TEST(ctest_cmd, recognizes_only_the_exact_no_tests_line) {
  const std::string no_tests = "Test project /tmp/build\nNo tests were found!!!\n";
  const std::string diagnostic = "Test project /tmp/build\nERROR: No tests were found in setup\n";

  EXPECT_TRUE(ctest::looks_like_ctest_output(no_tests));
  EXPECT_FALSE(ctest::looks_like_ctest_output(diagnostic));
  EXPECT_EQ(ctest::filter_ctest_output(no_tests), "ctest: no tests found");
  EXPECT_EQ(ctest::filter_ctest_output(diagnostic), std::string(rtk::str::trim(diagnostic)));
}

TEST(ctest_cmd, parses_wrapped_regex_failure_fixture) {
  const std::string input =
      rtk::test::fixture("tests/fixtures/ctest_regex_fail_output_on_failure_raw.txt");

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 1/2 passed, 1 failed (0.01 sec)
failed:
  #4 regex_fail (Failed, 0.00 sec)
    Required regular expression not found. Regex=[expected-token]
    nope

Errors while running CTest)");
}

TEST(ctest_cmd, filters_stop_on_failure_fixture) {
  const std::string input = rtk::test::fixture("tests/fixtures/ctest_stop_on_failure_raw.txt");

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 1/2 passed, 1 failed (0.01 sec)
failed:
  #2 b_fail (Failed, 0.00 sec)
    REAL-EVIDENCE-b_fail-broke

Errors while running CTest)");
}

TEST(ctest_cmd, folds_long_wrapped_regex_result_fixture) {
  const std::string input = rtk::test::fixture("tests/fixtures/ctest_long_regex_list_raw.txt");

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 0/3 passed, 3 failed (0.01 sec)
failed:
  #2 b_fail (Failed, 0.00 sec)
    REAL-EVIDENCE-b_fail-broke
  #8 a_fail (Failed, 0.00 sec)
    Error regular expression found in output. Regex=[EVIDENCE]
    REAL FAILURE EVIDENCE for a_fail
    EVIDENCE
  #9 b_regex (Failed, 0.00 sec)
    Required regular expression not found. Regex=[r1 r2 r3 r4 r5 r6 r7 r8 r9 r10]
    hello from b_regex

Errors while running CTest)");
}

TEST(ctest_cmd, separates_skipped_tests_in_green_fixture) {
  const std::string input = rtk::test::fixture("tests/fixtures/ctest_green_skipped_raw.txt");

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 3/4 passed, 1 skipped, 1 disabled (0.45 sec)
skipped:
  skipped_case
slowest:
  pass_slow 0.31 sec
  pass_medium 0.12 sec
  pass_fast 0.00 sec)");
}

TEST(ctest_cmd, parses_repeat_until_pass_fixture) {
  const std::string input = rtk::test::fixture("tests/fixtures/ctest_repeat_until_pass_raw.txt");

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 2/2 passed (0.01 sec)
slowest:
  flaky_case 0.00 sec
  pass_fast 0.00 sec)");
}

TEST(ctest_cmd, rejects_nested_result_fixture_by_run_total) {
  const std::string input = rtk::test::fixture("tests/fixtures/ctest_nested_result_raw.txt");

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 1/3 passed, 2 failed (0.01 sec)
failed:
  #1 wrapper (Failed, 0.00 sec)
    delegating to inner suite
        Start 1: inner_case
    1/1 Test #1: inner_case ......................   Passed    0.02 sec
    100% tests passed, 0 tests failed out of 1
    ASSERT FAILED: wrapper post-check
  #2 wrapped_out (Failed, 0.00 sec)
    Test #99: phase begin
    L1
    L2
    L3
    L4
    L5
    L6
    phase done in 1.5 sec
    ASSERT FAILED: real

Errors while running CTest)");
}

TEST(ctest_cmd, nested_result_cannot_replace_outer_result_with_summary) {
  const std::string input = R"(Test project /tmp/build
    Start 1: wrapper
1/2 Test #1: wrapper ..........................***Failed    0.00 sec
delegating to inner suite
1/1 Test #1: inner_case .......................   Passed    0.02 sec
ASSERT FAILED: wrapper post-check
    Start 2: other
2/2 Test #2: other ............................   Passed    0.00 sec

50% tests passed, 1 tests failed out of 2

Total Test time (real) =   0.01 sec
)";

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 1/2 passed, 1 failed (0.01 sec)
failed:
  #1 wrapper (Failed, 0.00 sec)
    delegating to inner suite
    1/1 Test #1: inner_case .......................   Passed    0.02 sec
    ASSERT FAILED: wrapper post-check)");
}

TEST(ctest_cmd, first_counter_total_drops_nested_result_without_summary) {
  const std::string input = R"(Test project /tmp/build
    Start 1: wrapper
1/2 Test #1: wrapper ..........................***Failed    0.00 sec
delegating to inner suite
1/1 Test #1: inner_case .......................   Passed    0.02 sec
ASSERT FAILED: wrapper post-check
    Start 2: other
2/2 Test #2: other ............................   Passed    0.00 sec
)";

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 1/2 passed, 1 failed
failed:
  #1 wrapper (Failed, 0.00 sec)
    delegating to inner suite
    1/1 Test #1: inner_case .......................   Passed    0.02 sec
    ASSERT FAILED: wrapper post-check)");
}

TEST(ctest_cmd, first_counter_total_rejects_forwarded_suite_in_killed_run) {
  const std::string input = R"(Test project /tmp/build
    Start 1: outer
1/2 Test #1: outer ............................***Failed    0.00 sec
forwarding inner suite:
1/3 Test #1: inner_a ..........................   Passed    0.01 sec
2/3 Test #2: inner_b ..........................   Passed    0.01 sec
3/3 Test #3: inner_c ..........................   Passed    0.01 sec
    Start 2: other
2/2 Test #2: other ............................   Passed    0.00 sec
)";

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 1/2 passed, 1 failed
failed:
  #1 outer (Failed, 0.00 sec)
    forwarding inner suite:
    1/3 Test #1: inner_a ..........................   Passed    0.01 sec
    2/3 Test #2: inner_b ..........................   Passed    0.01 sec
    3/3 Test #3: inner_c ..........................   Passed    0.01 sec)");
}

TEST(ctest_cmd, folded_failure_lines_count_toward_the_physical_line_cap) {
  const std::string input = R"(Test project /tmp/build
    Start 1: failing_case
1/2 Test #1: failing_case .....................***Failed    0.00 sec
Test #99: phase begin
L1
L2
L3
L4
L5
L6
phase done in 1.5 sec
extra 1
extra 2
extra 3
    Start 2: passing_case
2/2 Test #2: passing_case .....................   Passed    0.00 sec

50% tests passed, 1 tests failed out of 2
)";

  const FailedParts parts = failed_section_parts(input);

  EXPECT_TRUE(parts.truncated);
  EXPECT_TRUE(rtk::str::contains(parts.rendered, "... +1 more lines"));
}

TEST(ctest_cmd, keeps_failure_output_that_mentions_no_tests_found) {
  const std::string input =
      rtk::test::fixture("tests/fixtures/ctest_discovery_fail_output_on_failure_raw.txt");

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 1/2 passed, 1 failed (0.01 sec)
failed:
  #11 discovery_fail (Failed, 0.00 sec)
    ERROR: No tests were found in the discovery phase
    assertion failed at bar.cpp:3

Errors while running CTest)");
}

TEST(ctest_cmd, rejects_spoofed_framing_and_uses_the_final_summary) {
  const std::string input = rtk::test::fixture("tests/fixtures/ctest_spoofed_framing_raw.txt");
  const std::string filtered = ctest::filter_ctest_output(input);

  EXPECT_EQ(filtered,
            R"(ctest: 1/3 passed, 2 failed (0.01 sec)
failed:
  #1 nested_out (Failed, 0.00 sec)
    setup ok
        Start 3: inner phase
    ASSERT FAILED: values differ
    expected 1 got 2
  #3 summary_spoof (Failed, 0.00 sec)
    running inner suite
    100% tests passed, 0 tests failed out of 1
    Total Test time (real) =   0.01 sec
    FAIL: outer check broke

Errors while running CTest)");
  EXPECT_FALSE(rtk::str::contains(filtered, "... +"));
  EXPECT_FALSE(rtk::str::contains(filtered, "[full output:"));
}

TEST(ctest_cmd, parallel_start_cluster_rejects_wrong_name_spoof) {
  const std::string output = R"(Test project /tmp/build
    Start 1: failing_case
    Start 2: passing_case
1/2 Test #1: failing_case .....................***Failed    0.01 sec
setup complete
    Start 2: inner phase
assertion failed after inner phase
2/2 Test #2: passing_case .....................   Passed    0.01 sec

50% tests passed, 1 tests failed out of 2

Total Test time (real) =   0.02 sec
)";

  const std::string filtered = ctest::filter_ctest_output(output);

  EXPECT_EQ(filtered,
            R"(ctest: 1/2 passed, 1 failed (0.02 sec)
failed:
  #1 failing_case (Failed, 0.01 sec)
    setup complete
        Start 2: inner phase
    assertion failed after inner phase)");
}

TEST(ctest_cmd, caps_noisy_failure_output_head_and_tail) {
  const std::string input =
      rtk::test::fixture("tests/fixtures/ctest_noisy_fail_output_on_failure_raw.txt");
  const std::string filtered = ctest::filter_ctest_output(input);

  ASSERT_EQ(without_tee_hints(filtered),
            R"(ctest: 1/2 passed, 1 failed (0.01 sec)
failed:
  #10 noisy_fail (Failed, 0.01 sec)
    noise line 1
    noise line 2
    ... +110 more lines
    noise line 113
    noise line 114
    noise line 115
    noise line 116
    noise line 117
    noise line 118
    noise line 119
    noise line 120

Errors while running CTest)");
  size_t hint_lines = 0;
  for (auto line : rtk::str::lines(filtered)) {
    if (rtk::str::starts_with(rtk::str::trim_start(line), "[full output:")) hint_lines += 1;
  }
  EXPECT_EQ(hint_lines, 1u);

  const FailedParts parts = failed_section_parts(input);
  EXPECT_TRUE(parts.truncated);
  size_t noise = 0;
  for (auto line : rtk::str::lines(parts.full)) {
    if (rtk::str::starts_with(rtk::str::trim_start(line), "noise line ")) noise += 1;
  }
  EXPECT_EQ(noise, 120u);
  EXPECT_FALSE(rtk::str::contains(parts.full, "... +"));
}

TEST(ctest_cmd, filters_mixed_fixture) {
  const std::string input = rtk::test::fixture("tests/fixtures/ctest_mixed_raw.txt");

  EXPECT_EQ(without_tee_hints(ctest::filter_ctest_output(input)),
            R"(ctest: 3/10 passed, 6 failed, 1 skipped, 1 disabled (1.52 sec)
failed:
  #4 regex_fail (Failed, 0.01 sec)
    Required regular expression not found. Regex=[expected-token]
  #7 missing_case (Not Run, 0.00 sec)
    Could not find executable missing-command
    Looked in the following places:
    ... +6 more lines
    MinSizeRel/missing-command
    MinSizeRel/missing-command
    RelWithDebInfo/missing-command
    RelWithDebInfo/missing-command
    Deployment/missing-command
    Deployment/missing-command
    Development/missing-command
    Development/missing-command
  #8 timeout_case (Timeout, 1.06 sec)
  #9 plain_fail (Failed, 0.00 sec)
  #10 noisy_fail (Failed, 0.00 sec)
  #11 discovery_fail (Failed, 0.00 sec)
skipped:
  skipped_case

Unable to find executable: missing-command
Errors while running CTest
Output from these tests are in: /tmp/build/Testing/Temporary/LastTest.log
Use "--rerun-failed --output-on-failure" to re-run the failed cases verbosely.)");
}

TEST(ctest_cmd, filters_parallel_fixture_without_cross_test_attribution) {
  const std::string input =
      rtk::test::fixture("tests/fixtures/ctest_parallel_output_on_failure_raw.txt");

  EXPECT_EQ(without_tee_hints(ctest::filter_ctest_output(input)),
            R"(ctest: 3/10 passed, 6 failed, 1 skipped, 1 disabled (1.09 sec)
failed:
  #10 discovery_fail (Failed, 0.00 sec)
    ERROR: No tests were found in the discovery phase
    assertion failed at bar.cpp:3
  #11 flaky_case (Failed, 0.01 sec)
    first try
  #4 regex_fail (Failed, 0.00 sec)
    Required regular expression not found. Regex=[expected-token]
    nope
  #7 missing_case (Not Run, 0.00 sec)
    Could not find executable missing-command
    Looked in the following places:
    ... +6 more lines
    MinSizeRel/missing-command
    MinSizeRel/missing-command
    RelWithDebInfo/missing-command
    RelWithDebInfo/missing-command
    Deployment/missing-command
    Deployment/missing-command
    Development/missing-command
    Development/missing-command
  #9 plain_fail (Failed, 0.00 sec)
    assertion failed at foo.cpp:12
  #8 timeout_case (Timeout, 1.08 sec)
skipped:
  skipped_case

Unable to find executable: missing-command
Errors while running CTest)");
}

TEST(ctest_cmd, rejects_a_forwarded_summary_from_a_killed_run) {
  const std::string input =
      rtk::test::fixture("tests/fixtures/ctest_killed_forwarded_suite_raw.txt");

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 0/1 passed, 1 failed (0.02 sec)
failed:
  #1 wrapper (Failed, 0.02 sec)
    Test project /tmp/inner/build
        Start 1: inner_a
    1/3 Test #1: inner_a ..........................   Passed    0.00 sec
        Start 2: inner_b
    2/3 Test #2: inner_b ..........................   Passed    0.01 sec
        Start 3: inner_c
    3/3 Test #3: inner_c ..........................   Passed    0.01 sec)");
}

TEST(ctest_cmd, rejects_a_forwarded_summary_smaller_than_the_run) {
  const std::string input =
      rtk::test::fixture("tests/fixtures/ctest_killed_smaller_forwarded_suite_raw.txt");

  EXPECT_EQ(ctest::filter_ctest_output(input),
            R"(ctest: 0/1 passed, 1 failed (0.02 sec)
failed:
  #1 wrapper (Failed, 0.02 sec)
    Test project /tmp/inner/build
        Start 1: inner_a
    1/3 Test #1: inner_a ..........................   Passed    0.01 sec
        Start 2: inner_b
    2/3 Test #2: inner_b ..........................   Passed    0.01 sec
        Start 3: inner_c
    3/3 Test #3: inner_c ..........................   Passed    0.00 sec)");
}

TEST(ctest_cmd, keeps_a_bracket_that_belongs_to_the_regex_reason) {
  const std::string input = R"(Test project /tmp/build
    Start 1: bracket
1/1 Test #1: bracket ..........................***Failed  Required regular expression not found. Regex=[zzz[0-9 ]end
]  0.01 sec

0% tests passed, 1 tests failed out of 1

Total Test time (real) =   0.01 sec
)";

  EXPECT_TRUE(rtk::str::contains(ctest::filter_ctest_output(input), "Regex=[zzz[0-9 ]end]"));
}

TEST(ctest_cmd, keeps_the_error_trailer_when_no_tests_ran) {
  const std::string input = R"(Test project /tmp/build
No tests were found!!!
Errors while running CTest
)";

  EXPECT_EQ(ctest::filter_ctest_output(input),
            "ctest: no tests found\nErrors while running CTest");
}

TEST(ctest_cmd, reports_a_clean_empty_run_without_an_error_trailer) {
  const std::string input = "Test project /tmp/build\nNo tests were found!!!\n";

  EXPECT_EQ(ctest::filter_ctest_output(input), "ctest: no tests found");
}

TEST(ctest_cmd, detects_ctest_output_behind_a_dashboard_preamble) {
  const std::string input = R"(Cannot find file: /tmp/build/DartConfiguration.tcl
Cannot find file: /tmp/build/DartConfiguration.tcl
Test project /tmp/build
    Start 1: a_pass
1/1 Test #1: a_pass ...........................   Passed    0.01 sec

100% tests passed, 0 tests failed out of 1

Total Test time (real) =   0.01 sec
)";

  EXPECT_TRUE(ctest::looks_like_ctest_output(input));
}

TEST(ctest_cmd, detects_ctest_output_behind_the_internal_directory_preamble) {
  const std::string input = R"(Internal ctest changing into directory: /tmp/build
Test project /tmp/build
    Start 1: a_pass
1/1 Test #1: a_pass ...........................   Passed    0.01 sec
)";

  EXPECT_TRUE(ctest::looks_like_ctest_output(input));
}

TEST(ctest_cmd, rejects_a_banner_buried_past_the_preamble_window) {
  std::string input;
  for (size_t line = 1; line <= ctest::MAX_DETECT_PREAMBLE_LINES + 1; ++line) {
    input += fmt::format("unrelated preamble {}\n", line);
  }
  input += "Test project /tmp/build\n1/1 Test #1: a ................   Passed    0.01 sec\n";

  EXPECT_FALSE(ctest::looks_like_ctest_output(input));
}

TEST(ctest_cmd, rejects_a_banner_without_any_result_line) {
  const std::string input = R"(Cannot find file: /tmp/build/DartConfiguration.tcl
Test project /tmp/build
some unrelated tail
)";

  EXPECT_FALSE(ctest::looks_like_ctest_output(input));
}

TEST(ctest_cmd, caps_failed_test_entries_with_one_complete_section_tee) {
  std::string input = "Test project /tmp/build\n";
  for (size_t number = 1; number <= 25; ++number) {
    input += fmt::format(
        "    Start {}: failing_{}\n{}/25 Test #{}: failing_{} ................***Failed    "
        "0.00 sec\n",
        number, number, number, number, number);
    for (size_t detail = 1; detail <= 30; ++detail) {
      input += fmt::format("detail {}.{}\n", number, detail);
    }
  }
  input += "\n0% tests passed, 25 tests failed out of 25\n\nTotal Test time (real) =   0.01 sec\n";

  const std::string filtered = ctest::filter_ctest_output(input);
  const FailedParts parts = failed_section_parts(input);
  EXPECT_TRUE(parts.truncated);

  size_t entry_lines = 0;
  for (auto line : rtk::str::lines(filtered)) {
    if (rtk::str::starts_with(line, "  #")) entry_lines += 1;
  }
  EXPECT_EQ(entry_lines, ctest::MAX_FAILED_BLOCK_ENTRIES);
  EXPECT_TRUE(rtk::str::contains(filtered, "  ... +10 more failed"));
  size_t hints = 0;
  for (auto line : rtk::str::lines(filtered)) {
    if (rtk::str::starts_with(rtk::str::trim_start(line), "[full output:")) hints += 1;
  }
  EXPECT_EQ(hints, 1u);
  // The hint is appended by the tee step, never by the pure builder.
  EXPECT_TRUE(rtk::str::contains(parts.rendered, "  ... +10 more failed"));
  EXPECT_FALSE(rtk::str::contains(parts.rendered, "[full output:"));
  size_t full_entries = 0;
  for (auto line : rtk::str::lines(parts.full)) {
    if (rtk::str::starts_with(line, "  #")) full_entries += 1;
  }
  EXPECT_EQ(full_entries, 25u);
  size_t full_details = 0;
  for (auto line : rtk::str::lines(parts.full)) {
    if (rtk::str::starts_with(rtk::str::trim_start(line), "detail ")) full_details += 1;
  }
  EXPECT_EQ(full_details, 25u * 30u);
  EXPECT_TRUE(rtk::str::contains(parts.full, "detail 25.30"));
  EXPECT_FALSE(rtk::str::contains(parts.full, "... +"));
}

TEST(ctest_cmd, caps_unparsed_raw_failed_entries_with_recovery_hint) {
  std::string input =
      "Test project /tmp/build\n\n0% tests passed, 25 tests failed out of 25\n\nThe following "
      "tests FAILED:\n";
  for (size_t number = 1; number <= 25; ++number) {
    input += fmt::format("\t  {} - broken_{} (Failed)\n", number, number);
  }

  const std::string filtered = ctest::filter_ctest_output(input);

  size_t entries = 0;
  for (auto line : rtk::str::lines(filtered)) {
    if (rtk::str::starts_with(line, "    ")) {
      std::string_view rest = line.substr(4);
      if (!rest.empty() && rest[0] >= '0' && rest[0] <= '9') entries += 1;
    }
  }
  EXPECT_EQ(entries, ctest::MAX_FAILED_LIST_LINES);
  EXPECT_TRUE(rtk::str::contains(filtered, "    ... +5 more failed"));
  size_t hints = 0;
  for (auto line : rtk::str::lines(filtered)) {
    std::string_view t = rtk::str::trim_start(line);
    if (rtk::str::starts_with(t, "[see remaining:") || rtk::str::starts_with(t, "[+")) hints += 1;
  }
  EXPECT_EQ(hints, 1u);
}

TEST(ctest_cmd, caps_skipped_test_entries_with_recovery_hint) {
  std::string input = "Test project /tmp/build\n";
  for (size_t number = 1; number <= 25; ++number) {
    input += fmt::format(
        "    Start {}: skipped_{}\n{}/25 Test #{}: skipped_{} ................***Skipped   "
        "0.00 sec\n",
        number, number, number, number, number);
  }
  input += "\n100% tests passed, 0 tests failed out of 25\n\nTotal Test time (real) =   0.01 sec\n";

  const std::string filtered = ctest::filter_ctest_output(input);

  size_t listed = 0;
  for (auto line : rtk::str::lines(filtered)) {
    if (rtk::str::starts_with(line, "  skipped_")) listed += 1;
  }
  EXPECT_EQ(listed, ctest::MAX_FAILED_LIST_LINES);
  EXPECT_TRUE(rtk::str::contains(filtered, "  ... +5 more skipped"));
  EXPECT_TRUE(rtk::str::contains(filtered, "  [see remaining:") ||
              rtk::str::contains(filtered, "  [+"));
}

TEST(ctest_cmd, noisy_fixture_saves_at_least_sixty_percent) {
  const std::string input =
      rtk::test::fixture("tests/fixtures/ctest_noisy_fail_output_on_failure_raw.txt");
  const double savings = savings_pct(input, ctest::filter_ctest_output(input));

  EXPECT_GE(savings, 60.0) << "ctest noisy failure: expected >=60% savings";
}

TEST(ctest_cmd, green_skipped_fixture_saves_at_least_sixty_percent) {
  const std::string input = rtk::test::fixture("tests/fixtures/ctest_green_skipped_raw.txt");
  const double savings = savings_pct(input, ctest::filter_ctest_output(input));

  EXPECT_GE(savings, 60.0) << "ctest green skipped: expected >=60% savings";
}

TEST(ctest_cmd, repeat_result_replaces_the_earlier_state_in_place) {
  const std::string output = R"(1/1 Test #12: flaky_case .......................***Failed    0.00 sec
    Test #12: flaky_case .......................   Passed    0.00 sec
)";

  const std::vector<ctest::TestCase> tests =
      ctest::detail::parse_tests(ctest::detail::build_logical_lines(output)).tests;

  ASSERT_EQ(tests.size(), 1u);
  EXPECT_EQ(tests[0].number, 12u);
  EXPECT_EQ(tests[0].status, "Passed");
}

TEST(ctest_cmd, leaves_unterminated_wrapped_result_unjoined_and_parses_following_test) {
  std::string output =
      "Test project /tmp/build\n    Start 1: malformed_case\n1/2 Test #1: malformed_case "
      "...................***Failed  wrapped reason\n";
  for (size_t index = 1; index <= 9; ++index) {
    output += fmt::format("continuation {}\n", index);
  }
  output +=
      "    Start 2: following_case\n2/2 Test #2: following_case ...................   Passed    "
      "0.01 sec\n\n50% tests passed, 1 tests failed out of 2\n\nTotal Test time (real) =   0.01 "
      "sec\n";

  const std::vector<ctest::TestCase> tests =
      ctest::detail::parse_tests(ctest::detail::build_logical_lines(output)).tests;

  ASSERT_EQ(tests.size(), 1u);
  EXPECT_EQ(tests[0].name, "following_case");
  EXPECT_EQ(ctest::filter_ctest_output(output), "ctest: 1/2 passed, 1 failed (0.01 sec)");
}
