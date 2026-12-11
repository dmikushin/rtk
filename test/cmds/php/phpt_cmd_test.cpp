// Tests for cmds/php/phpt_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/php/phpt_cmd.rs. Inputs, assertions and assertion messages are
// the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>
#include <string_view>
#include <vector>

#include "cmds/php/phpt_cmd.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"

namespace {

using rtk::cmds::php::phpt_cmd::detail::args_already_show_diff;
using rtk::cmds::php::phpt_cmd::filter_phpt_output;

std::vector<std::string> s(std::initializer_list<std::string_view> v) {
  std::vector<std::string> out;
  for (std::string_view a : v) out.emplace_back(a);
  return out;
}

TEST(phpt_cmd, test_show_diff_injection_ignores_unrelated_show_flags) {
  // Unrelated --show-* flags don't produce diffs, so they must not suppress
  // our injected --show-diff.
  EXPECT_FALSE(args_already_show_diff(s({"--show-slow", "1000", "ext/standard/"})));
  EXPECT_FALSE(args_already_show_diff(s({"ext/standard/"})));
  // The two flags that do produce diffs suppress the injection.
  EXPECT_TRUE(args_already_show_diff(s({"--show-diff"})));
  EXPECT_TRUE(args_already_show_diff(s({"--show-all", "-j8"})));
}

TEST(phpt_cmd, test_all_pass) {
  const std::string input =
      "=====================================================================\n"
      "PHP         : /usr/bin/php8.4\n"
      "PHP_SAPI    : cli\n"
      "PHP_VERSION : 8.4.20\n"
      "ZEND_VERSION: 4.4.20\n"
      "PHP_OS      : Linux - Linux host 6.6\n"
      "=====================================================================\n"
      "Running selected tests.\n"
      "TEST 1/3 [Zend/tests/a.phpt]\x1b[1;32mPASS\x1b[0m Test A [Zend/tests/a.phpt]\n"
      "TEST 2/3 [Zend/tests/b.phpt]\x1b[1;32mPASS\x1b[0m Test B [Zend/tests/b.phpt]\n"
      "TEST 3/3 [Zend/tests/c.phpt]\x1b[1;32mPASS\x1b[0m Test C [Zend/tests/c.phpt]\n"
      "=====================================================================\n"
      "Number of tests :    3              3\n"
      "Tests skipped   :    0 (  0.0%) --------\n"
      "Tests warned    :    0 (  0.0%) (  0.0%)\n"
      "Tests failed    :    0 (  0.0%) (  0.0%)\n"
      "Expected fail   :    0 (  0.0%) (  0.0%)\n"
      "Tests passed    :    3 (100.0%) (100.0%)\n"
      "---------------------------------------------------------------------\n"
      "Time taken      :   1.234 seconds\n"
      "=====================================================================\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "phpt: 3 passed")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "PHP 8.4.20")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "SAPI cli")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "OS Linux")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "(3 total, 1.2s)")) << "got: " << out;
  EXPECT_FALSE(rtk::str::contains(out, "FAILURES")) << "got: " << out;
}

TEST(phpt_cmd, test_single_failure_with_diff) {
  const std::string input =
      "=====================================================================\n"
      "PHP_SAPI    : cli\n"
      "PHP_VERSION : 8.4.20\n"
      "PHP_OS      : Linux\n"
      "=====================================================================\n"
      "Running selected tests.\n"
      "TEST 1/2 [Zend/tests/a.phpt]\x1b[1;32mPASS\x1b[0m Test A [Zend/tests/a.phpt]\n"
      "TEST 2/2 [Zend/tests/b.phpt]\n"
      "========DIFF========\n"
      "001- expected output\n"
      "001+ actual output\n"
      "========DONE========\n"
      "\x1b[1;31mFAIL\x1b[0m Bug #123 reproduces [Zend/tests/b.phpt]\n"
      "=====================================================================\n"
      "Number of tests :    2              2\n"
      "Tests skipped   :    0 (  0.0%) --------\n"
      "Tests failed    :    1 ( 50.0%) ( 50.0%)\n"
      "Tests passed    :    1 ( 50.0%) ( 50.0%)\n"
      "---------------------------------------------------------------------\n"
      "Time taken      :   0.500 seconds\n"
      "=====================================================================\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "1 passed, 1 failed")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "FAILURES (1):")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "Zend/tests/b.phpt")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "Bug #123 reproduces")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "001- expected output")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "001+ actual output")) << "got: " << out;
}

TEST(phpt_cmd, test_diff_truncation) {
  std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "=====================================================================\n"
      "TEST 1/1 [t.phpt]\n"
      "========DIFF========\n";
  for (size_t i = 1; i <= 20; ++i) {
    input += fmt::format("{:03}- line {}\n", i, i);
  }
  input += "========DONE========\n";
  input += "\x1b[1;31mFAIL\x1b[0m long [t.phpt]\n";
  input += "=====================================================================\n";
  input += "Number of tests :    1              1\n";
  input += "Tests failed    :    1\n";
  input += "Tests passed    :    0\n";

  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "001- line 1")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "006- line 6")) << "got: " << out;
  EXPECT_FALSE(rtk::str::contains(out, "007- line 7")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "+14 more diff lines")) << "got: " << out;
}

TEST(phpt_cmd, test_multiple_failures_truncated) {
  std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "=====================================================================\n";
  for (size_t i = 1; i <= 25; ++i) {
    input += fmt::format("TEST {}/25 [t{}.phpt]\n", i, i);
    input += "========DIFF========\n";
    input += fmt::format("001- want {}\n", i);
    input += fmt::format("001+ got {}\n", i);
    input += "========DONE========\n";
    input += fmt::format("\x1b[1;31mFAIL\x1b[0m test {} [t{}.phpt]\n", i, i);
  }
  input += "=====================================================================\n";
  input += "Tests failed    :   25\n";
  input += "Tests passed    :    0\n";

  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "FAILURES (25):")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "t1.phpt")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "t20.phpt")) << "got: " << out;
  EXPECT_FALSE(rtk::str::contains(out, "t21.phpt")) << "truncated failures leaked: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "+5 more failures")) << "got: " << out;
}

TEST(phpt_cmd, test_skip_and_xfail) {
  const std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "=====================================================================\n"
      "TEST 1/3 [a.phpt]\x1b[1;32mPASS\x1b[0m A [a.phpt]\n"
      "TEST 2/3 [b.phpt]\x1b[1;33mSKIP\x1b[0m B [b.phpt] reason: Required extension missing: foo\n"
      "TEST 3/3 [c.phpt]\x1b[1;33mXFAIL\x1b[0m C expected fail [c.phpt]\n"
      "=====================================================================\n"
      "Number of tests :    3              2\n"
      "Tests skipped   :    1\n"
      "Tests failed    :    0\n"
      "Expected fail   :    1\n"
      "Tests passed    :    1\n"
      "---------------------------------------------------------------------\n"
      "Time taken      :   0.100 seconds\n"
      "=====================================================================\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "1 passed")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "1 skipped")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "1 xfail")) << "got: " << out;
  EXPECT_FALSE(rtk::str::contains(out, "FAILURES")) << "got: " << out;
}

TEST(phpt_cmd, test_bork_counts_as_failure) {
  const std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "=====================================================================\n"
      "TEST 1/1 [broken.phpt]\x1b[1;31mBORK\x1b[0m Broken test setup [broken.phpt]\n"
      "=====================================================================\n"
      "Tests borked    :    1\n"
      "Tests passed    :    0\n"
      "=====================================================================\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "1 bork")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "FAILURES (1):")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "broken.phpt")) << "got: " << out;
}

TEST(phpt_cmd, test_no_tests_ran) {
  const std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "=====================================================================\n"
      "No tests matched selector.\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "no tests ran")) << "got: " << out;
}

TEST(phpt_cmd, test_serial_run_progress_carriage_returns) {
  // Without -j, run-tests.php redraws the progress line: the status token
  // lands after a CR, not after the test bracket.
  const std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.6.0-dev\n"
      "PHP_SAPI    : cli\n"
      "PHP_OS      : Linux - Linux box 6.18.0 x86_64\n"
      "=====================================================================\n"
      "TEST 1/2 [bad.phpt]\rFAIL failing sample [bad.phpt] \nTEST 2/2 [good.phpt]\rPASS passing "
      "sample [good.phpt] \n"
      "=====================================================================\n"
      "Number of tests :     2                 2\n"
      "Tests failed    :     1 ( 50.0%) ( 50.0%)\n"
      "Tests passed    :     1 ( 50.0%) ( 50.0%)\n"
      "Time taken      : 0.025 seconds\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::starts_with(out, "phpt: 1 passed, 1 failed")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "FAILURES (1):")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "bad.phpt -- failing sample")) << "got: " << out;
  EXPECT_FALSE(rtk::str::contains(out, "unavailable")) << "got: " << out;
}

TEST(phpt_cmd, test_unparseable_output_passes_through) {
  // php itself failed before run-tests.php produced anything (wrong cwd).
  const std::string input = "Could not open input file: run-tests.php\n";
  EXPECT_EQ(filter_phpt_output(input), "Could not open input file: run-tests.php");
}

TEST(phpt_cmd, test_failed_test_summary_block_is_not_mistaken_for_status) {
  // run-tests.php emits a FAILED TEST SUMMARY block at the very end that
  // lists failing tests in `description [path]` form with no status tag.
  // Our regex must ignore those lines to avoid double-counting.
  const std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "=====================================================================\n"
      "TEST 1/2 [a.phpt]\x1b[1;32mPASS\x1b[0m A [a.phpt]\n"
      "TEST 2/2 [b.phpt]\n"
      "========DIFF========\n"
      "001- a\n"
      "001+ b\n"
      "========DONE========\n"
      "\x1b[1;31mFAIL\x1b[0m Real failure [b.phpt]\n"
      "=====================================================================\n"
      "Number of tests :    2              2\n"
      "Tests failed    :    1\n"
      "Tests passed    :    1\n"
      "=====================================================================\n"
      "\n"
      "=====================================================================\n"
      "FAILED TEST SUMMARY\n"
      "---------------------------------------------------------------------\n"
      "Real failure [b.phpt]\n"
      "=====================================================================\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "FAILURES (1):")) << "got: " << out;
  // Must not double-count the failure.
  EXPECT_FALSE(rtk::str::contains(out, "FAILURES (2):")) << "got: " << out;
}

TEST(phpt_cmd, test_ansi_stripping) {
  const std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "=====================================================================\n"
      "TEST 1/1 [a.phpt]\x1b[1;32mPASS\x1b[0m description [a.phpt]\n"
      "=====================================================================\n"
      "Tests passed    :    1\n"
      "=====================================================================\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_FALSE(rtk::str::contains(out, '\x1b')) << "ansi leaked: " << rtk::str::debug(out);
}

TEST(phpt_cmd, test_compression_ratio_on_large_pass_run) {
  // Synthesize an all-pass run and confirm the filter collapses it heavily.
  std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "PHP_SAPI    : cli\n"
      "PHP_OS      : Linux\n"
      "=====================================================================\n";
  for (size_t i = 1; i <= 1000; ++i) {
    input += fmt::format(
        "TEST {}/1000 [tests/file_{}.phpt]\x1b[1;32mPASS\x1b[0m description line for test {} "
        "[tests/file_{}.phpt]\n",
        i, i, i, i);
  }
  input += "=====================================================================\n";
  input += "Number of tests :  1000              1000\n";
  input += "Tests passed    :  1000\n";
  input += "Time taken      :   1.0 seconds\n";
  input += "=====================================================================\n";

  const std::string out = filter_phpt_output(input);
  const double ratio = static_cast<double>(out.size()) / static_cast<double>(input.size());
  EXPECT_TRUE(ratio < 0.01) << fmt::format("expected >99% reduction, ratio={:.4f}", ratio);
}

TEST(phpt_cmd, test_phpt_token_savings) {
  // A realistic run: mostly passing with a handful of failures + diffs,
  // which is the worst case for savings (diffs are the only kept payload).
  std::string input =
      "=====================================================================\n"
      "PHP_SAPI    : cli\n"
      "PHP_VERSION : 8.4.20\n"
      "PHP_OS      : Linux\n"
      "=====================================================================\n"
      "Running selected tests.\n";
  for (size_t i = 1; i <= 100; ++i) {
    if (i % 25 == 0) {
      input += fmt::format("TEST {}/100 [tests/f{}.phpt]\n", i, i);
      input += "========DIFF========\n";
      input += fmt::format("001- expected value {}\n", i);
      input += fmt::format("001+ actual value {}\n", i);
      input += "========DONE========\n";
      input += fmt::format("\x1b[1;31mFAIL\x1b[0m regression in feature {} [tests/f{}.phpt]\n", i,
                           i);
    } else {
      input += fmt::format(
          "TEST {}/100 [tests/f{}.phpt]\x1b[1;32mPASS\x1b[0m feature {} works [tests/f{}.phpt]\n",
          i, i, i, i);
    }
  }
  input += "=====================================================================\n";
  input += "Number of tests :  100              100\n";
  input += "Tests failed    :    4\n";
  input += "Tests passed    :   96\n";
  input += "Time taken      :   3.0 seconds\n";
  input += "=====================================================================\n";

  const std::string out = filter_phpt_output(input);
  const double savings =
      100.0 - (static_cast<double>(rtk::core::utils::count_tokens(out)) /
               static_cast<double>(rtk::core::utils::count_tokens(input)) * 100.0);
  EXPECT_TRUE(savings >= 60.0) << fmt::format("expected >=60% savings, got {:.1f}%\n{}", savings,
                                              out);
}

TEST(phpt_cmd, test_env_with_os_kernel_trim) {
  const std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "PHP_OS      : Linux - Linux LAPTOP 6.6.87-microsoft-standard-WSL2 #1 SMP PREEMPT_DYNAMIC "
      "x86_64\n"
      "=====================================================================\n"
      "TEST 1/1 [a.phpt]\x1b[1;32mPASS\x1b[0m A [a.phpt]\n"
      "=====================================================================\n"
      "Tests passed    :    1\n"
      "=====================================================================\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "OS Linux\n") || rtk::str::ends_with(out, "OS Linux"))
      << "got: " << out;
  EXPECT_FALSE(rtk::str::contains(out, "PREEMPT_DYNAMIC")) << "got: " << out;
}

TEST(phpt_cmd, test_summary_counts_override_scanned) {
  // If summary and scanned disagree (truncated capture), we prefer summary.
  const std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "=====================================================================\n"
      "TEST 1/100 [a.phpt]\x1b[1;32mPASS\x1b[0m A [a.phpt]\n"
      "=====================================================================\n"
      "Number of tests :  100              100\n"
      "Tests failed    :   10\n"
      "Tests passed    :   90\n"
      "=====================================================================\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "90 passed")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "10 failed")) << "got: " << out;
  // No diffs captured but count was overridden from summary.
  EXPECT_TRUE(rtk::str::contains(out, "(100 total")) << "got: " << out;
}

TEST(phpt_cmd, test_broken_without_captured_failures_still_reports) {
  // Summary says tests failed, but the per-test lines were truncated out
  // of the capture, so `failures` is empty. We must still emit a FAILURES
  // header (with a note) instead of silently dropping it.
  const std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "=====================================================================\n"
      "Number of tests :  100              100\n"
      "Tests failed    :   10\n"
      "Tests passed    :   90\n"
      "=====================================================================\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "FAILURES (10):")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "per-test details unavailable")) << "got: " << out;
}

TEST(phpt_cmd, test_xleak_is_expected_not_failure) {
  // XLEAK (expected leak, valgrind runs) is reported under "Expected leak"
  // by run-tests.php and must not count toward failures.
  const std::string input =
      "=====================================================================\n"
      "PHP_VERSION : 8.4.20\n"
      "=====================================================================\n"
      "TEST 1/2 [a.phpt]\x1b[1;32mPASS\x1b[0m A [a.phpt]\n"
      "TEST 2/2 [b.phpt]\x1b[1;33mXLEAK\x1b[0m Known leak [b.phpt]\n"
      "=====================================================================\n"
      "Number of tests :    2              2\n"
      "Tests leaked    :    0\n"
      "Expected leak   :    1\n"
      "Tests passed    :    1\n"
      "=====================================================================\n";
  const std::string out = filter_phpt_output(input);
  EXPECT_TRUE(rtk::str::contains(out, "1 xleaked")) << "got: " << out;
  EXPECT_FALSE(rtk::str::contains(out, "FAILURES")) << "got: " << out;
}

TEST(phpt_cmd, test_mixed_run) {
  // Full end-to-end fixture of a representative run: pass, skip, xfail,
  // and a failure with a diff. Guards the exact output format.
  const std::string input =
      "=====================================================================\n"
      "PHP         : /usr/bin/php8.4\n"
      "PHP_SAPI    : cli\n"
      "PHP_VERSION : 8.4.20\n"
      "ZEND_VERSION: 4.4.20\n"
      "PHP_OS      : Linux - Linux host 6.6\n"
      "=====================================================================\n"
      "Running selected tests.\n"
      "TEST 1/4 [Zend/tests/a.phpt]\x1b[1;32mPASS\x1b[0m Test A [Zend/tests/a.phpt]\n"
      "TEST 2/4 [Zend/tests/b.phpt]\x1b[1;33mSKIP\x1b[0m Test B [Zend/tests/b.phpt] reason: "
      "missing ext\n"
      "TEST 3/4 [Zend/tests/c.phpt]\x1b[1;33mXFAIL\x1b[0m Test C [Zend/tests/c.phpt]\n"
      "TEST 4/4 [Zend/tests/d.phpt]\n"
      "========DIFF========\n"
      "001- int(1)\n"
      "001+ int(2)\n"
      "========DONE========\n"
      "\x1b[1;31mFAIL\x1b[0m Bug #123 [Zend/tests/d.phpt]\n"
      "=====================================================================\n"
      "Number of tests :    4              4\n"
      "Tests skipped   :    1\n"
      "Tests warned    :    0\n"
      "Tests failed    :    1\n"
      "Expected fail   :    1\n"
      "Tests passed    :    1\n"
      "---------------------------------------------------------------------\n"
      "Time taken      :   2.500 seconds\n"
      "=====================================================================\n";
  const std::string expected =
      "phpt: 1 passed, 1 failed, 1 skipped, 1 xfailed  (4 total, 2.5s)\n"
      "PHP 8.4.20  SAPI cli  OS Linux\n"
      "\n"
      "FAILURES (1):\n"
      "  Zend/tests/d.phpt -- Bug #123\n"
      "    001- int(1)\n"
      "    001+ int(2)";

  const std::string out = filter_phpt_output(input);
  EXPECT_EQ(out, expected) << "got: " << out;
}

}  // namespace
