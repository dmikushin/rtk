// Tests for cpp/src/cmds/python/pytest_cmd.cpp, translated from the `#[cfg(test)] mod tests`
// block of src/cmds/python/pytest_cmd.rs.
#include "cmds/python/pytest_cmd.hpp"

#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "support/fixture.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using rtk::cmds::python::pytest_cmd::detail::PYTEST_GRAMMAR;
using rtk::cmds::python::pytest_cmd::detail::PYTEST_NO_TESTS;
using rtk::cmds::python::pytest_cmd::detail::PYTEST_SUMMARY_RE;
using rtk::cmds::python::pytest_cmd::detail::injected_args;
using rtk::cmds::python::pytest_cmd::detail::parse_duration;
using rtk::cmds::python::pytest_cmd::detail::parse_summary_line;
using rtk::cmds::python::pytest_cmd::filter_pytest_output;

std::vector<std::string> owned(const std::vector<std::string_view>& a) {
  std::vector<std::string> out;
  out.reserve(a.size());
  for (std::string_view s : a) out.emplace_back(s);
  return out;
}

TEST(pytest_cmd, test_filter_pytest_all_pass) {
  const std::string output = R"j(=== test session starts ===
platform darwin -- Python 3.11.0
collected 5 items

tests/test_foo.py .....                                            [100%]

=== 5 passed in 0.50s ===)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_TRUE(result.find("Pytest") != std::string::npos);
  EXPECT_TRUE(result.find("5 passed") != std::string::npos);
  EXPECT_EQ(result, "Pytest: 5 passed in 0.50s");
}

TEST(pytest_cmd, test_filter_pytest_with_failures) {
  const std::string output = R"j(=== test session starts ===
collected 5 items

tests/test_foo.py ..F..                                            [100%]

=== FAILURES ===
___ test_something ___

    def test_something():
>       assert False
E       assert False

tests/test_foo.py:10: AssertionError

=== short test summary info ===
FAILED tests/test_foo.py::test_something - assert False
=== 4 passed, 1 failed in 0.50s ===)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_TRUE(result.find("4 passed, 1 failed") != std::string::npos);
  EXPECT_TRUE(rtk::str::starts_with(result, "Pytest: 4 passed, 1 failed in 0.50s"));
  EXPECT_TRUE(result.find("test_something") != std::string::npos);
  EXPECT_TRUE(result.find("assert False") != std::string::npos);
}

TEST(pytest_cmd, test_filter_pytest_multiple_failures) {
  const std::string output = R"j(=== test session starts ===
collected 3 items

tests/test_foo.py FFF                                              [100%]

=== FAILURES ===
___ test_one ___
E   AssertionError: expected 5

___ test_two ___
E   ValueError: invalid value

=== short test summary info ===
FAILED tests/test_foo.py::test_one - AssertionError: expected 5
FAILED tests/test_foo.py::test_two - ValueError: invalid value
FAILED tests/test_foo.py::test_three - KeyError
=== 3 failed in 0.20s ===)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_TRUE(result.find("3 failed") != std::string::npos);
  EXPECT_TRUE(result.find("test_one") != std::string::npos);
  EXPECT_TRUE(result.find("test_two") != std::string::npos);
  EXPECT_TRUE(result.find("expected 5") != std::string::npos);
}

TEST(pytest_cmd, test_filter_pytest_no_tests) {
  const std::string output = R"j(=== test session starts ===
collected 0 items

=== no tests ran in 0.00s ===)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_TRUE(result.find("No tests collected") != std::string::npos);
}

TEST(pytest_cmd, test_parse_summary_line) {
  {
    const auto c = parse_summary_line("=== 5 passed in 0.50s ===");
    EXPECT_EQ(std::make_tuple(c.passed, c.failed, c.skipped),
              std::make_tuple(size_t{5}, size_t{0}, size_t{0}));
    ASSERT_TRUE(c.duration.has_value());
    EXPECT_EQ(*c.duration, "0.50s");
  }
  {
    const auto c = parse_summary_line("=== 4 passed, 1 failed in 0.50s ===");
    EXPECT_EQ(std::make_tuple(c.passed, c.failed, c.skipped),
              std::make_tuple(size_t{4}, size_t{1}, size_t{0}));
    ASSERT_TRUE(c.duration.has_value());
    EXPECT_EQ(*c.duration, "0.50s");
  }
  {
    const auto c = parse_summary_line("=== 3 passed, 1 failed, 2 skipped in 1.0s ===");
    EXPECT_EQ(std::make_tuple(c.passed, c.failed, c.skipped),
              std::make_tuple(size_t{3}, size_t{1}, size_t{2}));
    ASSERT_TRUE(c.duration.has_value());
    EXPECT_EQ(*c.duration, "1.0s");
  }
  {
    const auto c = parse_summary_line("=== 2 passed, 1 failed, 2 xfailed, 1 xpassed in 1.0s ===");
    EXPECT_EQ(std::make_tuple(c.passed, c.failed, c.xfailed, c.xpassed),
              std::make_tuple(size_t{2}, size_t{1}, size_t{2}, size_t{1}));
    ASSERT_TRUE(c.duration.has_value());
    EXPECT_EQ(*c.duration, "1.0s");
  }
}

TEST(pytest_cmd, test_filter_pytest_quiet_mode_preserves_duration) {
  const std::string output = "2 passed in 3.04s";

  EXPECT_EQ(filter_pytest_output(output), "Pytest: 2 passed in 3.04s");
}

TEST(pytest_cmd, test_filter_pytest_long_run_preserves_seconds_duration) {
  const std::string output = "2 passed in 65.12s (0:01:05)";

  EXPECT_EQ(filter_pytest_output(output), "Pytest: 2 passed in 65.12s");
}

TEST(pytest_cmd, test_parse_duration_rejects_tails_that_are_not_seconds) {
  const auto eq = [](std::optional<std::string> got, std::optional<std::string> want) {
    EXPECT_EQ(got, want);
  };
  eq(parse_duration("=== 2 passed in 0.50s ==="), std::make_optional(std::string("0.50s")));
  eq(parse_duration("2 passed in 65.12s (0:01:05)"), std::make_optional(std::string("65.12s")));
  eq(parse_duration("=== 2 passed ==="), std::nullopt);
  eq(parse_duration("2 passed in seconds"), std::nullopt);
  eq(parse_duration("2 passed in 0.50"), std::nullopt);
}

TEST(pytest_cmd, test_filter_pytest_duration_on_every_summary_shape) {
  // Wrapped long-run form with a warnings part before the duration.
  EXPECT_EQ(filter_pytest_output("=== 5 passed, 2 warnings in 65.12s (0:01:05) ==="),
            "Pytest: 5 passed in 65.12s");

  // Only-skipped run takes the multi-line emit path.
  EXPECT_EQ(filter_pytest_output("=== 3 skipped in 0.10s ==="),
            "Pytest: 0 passed, 0 failed, 3 skipped in 0.10s");

  // Quiet-mode failures line keeps its duration on the multi-line path too.
  EXPECT_EQ(filter_pytest_output("5 failed, 1698 passed, 2 skipped in 108.89s"),
            "Pytest: 1698 passed, 5 failed, 2 skipped in 108.89s");
}

TEST(pytest_cmd, test_filter_pytest_xfail_caps_and_tee_hint) {
  std::string lines = "=== test session starts ===\ncollected 30 items\n\n";
  lines += "test_x.py ";
  for (int i = 0; i < 15; i++) lines += 'x';
  lines += "\n\n=== short test summary info ===\n";
  for (int i = 0; i < 15; i++) {
    lines += fmt::format("XFAIL test_x.py::test_case_{} - known issue #{}\n", i, i);
  }
  lines += "=== 0 passed, 15 xfailed in 0.05s ===\n";

  const std::string result = filter_pytest_output(lines);
  std::string_view xfail_in_section;
  if (std::optional<std::pair<std::string_view, std::string_view>> split =
          rtk::str::split_once(result, "Expected-failure outcomes:")) {
    xfail_in_section = split->second;
  }
  size_t listed = 0;
  for (std::string_view l : rtk::str::lines(xfail_in_section)) {
    if (rtk::str::starts_with(rtk::str::trim(l), "XFAIL")) listed++;
  }
  EXPECT_TRUE(listed <= 10) << "MAX_XFAIL cap not enforced: listed " << listed;
  EXPECT_TRUE(result.find("… +5 more") != std::string::npos) << "missing '+N more': " << result;
}

TEST(pytest_cmd, test_filter_pytest_xfail_xpass) {
  const std::string output = R"j(=== test session starts ===
collected 5 items

test_math.py ..xxX                                                 [100%]

=== short test summary info ===
XFAIL test_math.py::test_division_by_zero - known bug in division
XFAIL test_math.py::test_float_precision - float precision issue — bug #42
XPASS test_math.py::test_unexpected_pass - this should fail but currently passes
=== 2 passed, 2 xfailed, 1 xpassed in 0.05s ===)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_TRUE(result.find("xfailed") != std::string::npos) << "got: " << result;
  EXPECT_TRUE(result.find("xpassed") != std::string::npos) << "got: " << result;
  EXPECT_TRUE(result.find("XPASS") != std::string::npos) << "got: " << result;
  EXPECT_TRUE(result.find("float precision") != std::string::npos) << "got: " << result;
  EXPECT_TRUE(result.find("test_division_by_zero") != std::string::npos) << "got: " << result;
}

TEST(pytest_cmd, test_filter_pytest_quiet_mode_failures) {
  // In -q mode, the final summary line has NO === wrapper
  // This was causing "No tests collected" to be reported incorrectly
  const std::string output = R"j(=== test session starts ===
platform linux -- Python 3.12.11, pytest-8.1.0
collected 1705 items

.......F.......

=== FAILURES ===
___ test_something ___

E   AssertionError: expected True

=== short test summary info ===
FAILED tests/test_foo.py::test_something - AssertionError
5 failed, 1698 passed, 2 skipped in 108.89s)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_FALSE(result.find("No tests collected") != std::string::npos)
      << "Should not report 'No tests collected' when tests ran. Got: " << result;
  EXPECT_TRUE(result.find("1698") != std::string::npos ||
              result.find("5 failed") != std::string::npos)
      << "Should show actual test counts. Got: " << result;
}

TEST(pytest_cmd, test_filter_pytest_summary_over_60s_with_clock) {
  // Once elapsed time passes 60s, pytest appends a parenthetical clock.
  const std::vector<std::string> long_runs = {
      "===== 40 passed in 65.12s (0:01:05) =====",
      "40 passed in 65.12s (0:01:05)",
  };
  const std::string short_ = filter_pytest_output("===== 40 passed in 0.12s =====");
  EXPECT_EQ(short_, "Pytest: 40 passed in 0.12s");
  EXPECT_EQ(filter_pytest_output("40 passed in 12s"), "Pytest: 40 passed in 12s");

  for (const std::string& line : long_runs) {
    const std::string result = filter_pytest_output(line);
    EXPECT_FALSE(result.find("No tests collected") != std::string::npos)
        << "summary over 60s was not recognized: " << line << " -> " << result;
    EXPECT_EQ(result, "Pytest: 40 passed in 65.12s")
        << "counts diverged for " << line << ": " << result;
  }

  const std::string not_a_summary = "see 40 passed in 65.12s (0:01:05) in the log";
  EXPECT_FALSE(PYTEST_SUMMARY_RE().is_match(not_a_summary))
      << "non-summary lines must still be rejected";
}

TEST(pytest_cmd, test_filter_pytest_uses_trailing_summary_not_traceback_source) {
  const std::string output = R"j(=== FAILURES ===
___ test_outer ___
--- Captured stdout call ---
1 passed in 0.01s
E   AssertionError: test_outer failed
=== short test summary info ===
FAILED test_outer - AssertionError
1 failed in 0.02s)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_TRUE(rtk::str::starts_with(result, "Pytest: 0 passed, 1 failed in 0.02s")) << result;
  EXPECT_TRUE(result.find("test_outer") != std::string::npos) << result;
}

TEST(pytest_cmd, test_filter_pytest_plugin_and_legacy_summaries) {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"2 passed, 3 subtests passed in 0.00s", "Pytest: 2 passed in 0.00s"},
      {"2 passed, 1 rerun in 0.01s", "Pytest: 2 passed in 0.01s"},
      {"===== 5 passed in 90000.00s (1 day, 1:00:00) =====", "Pytest: 5 passed in 90000.00s"},
      {"5 passed in 180000.00s (2 days, 2:00:00)", "Pytest: 5 passed in 180000.00s"},
      {"1 passed, 1 skipped, 1 xfailed in 0.01 seconds",
       "Pytest: 1 passed, 0 failed, 1 skipped, 1 xfailed in 0.01s"},
      {"2 failed, 1 passed, 2 subtests passed in 0.02s",
       "Pytest: 1 passed, 2 failed in 0.02s"},
  };
  for (const auto& [input, expected] : cases) {
    EXPECT_EQ(filter_pytest_output(input), expected) << input;
  }
}

TEST(pytest_cmd, test_filter_pytest_rejects_summary_fragments_without_final_result) {
  for (const std::string_view input :
       std::vector<std::string_view>{"=== FAILURES ===\n___ test_outer ___\nE + 2 passed in 0.01s",
                                     "2 passed in 0.01s, then 1 failed",
                                     "2 passed in 0.01s trailing junk", "40 passed",
                                     "40 passed in 65.12s (see log)"}) {
    EXPECT_EQ(filter_pytest_output(input), std::string(PYTEST_NO_TESTS)) << input;
  }
}

TEST(pytest_cmd, test_filter_pytest_only_skipped) {
  // If only skipped tests, should NOT say "No tests collected"
  const std::string output = R"j(=== test session starts ===
collected 3 items

=== 3 skipped in 0.10s ===)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_FALSE(result.find("No tests collected") != std::string::npos)
      << "Should not say 'No tests collected' when tests were skipped. Got: " << result;
}

TEST(pytest_cmd, test_filter_pytest_fixture_error_is_reported) {
  // Real pytest 9.1.1 `-q --tb=short -rxX` output for a fixture that raises (#4426).
  const std::string output = R"j(E.                                                                       [100%]
==================================== ERRORS ====================================
___________________________ ERROR at setup of test_e ___________________________
test_e.py:3: in boom
    def boom(): raise RuntimeError("fixture")
E   RuntimeError: fixture
1 passed, 1 error in 0.02s)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_TRUE(rtk::str::starts_with(result, "Pytest: 1 passed, 0 failed, 1 error in 0.02s"))
      << "error count missing from summary: " << result;
  EXPECT_NE(result, "Pytest: 1 passed in 0.02s");
  EXPECT_TRUE(result.find("[ERROR] at setup of test_e") != std::string::npos)
      << "error block missing: " << result;
  EXPECT_TRUE(result.find("RuntimeError: fixture") != std::string::npos) << "got: " << result;
}

TEST(pytest_cmd, test_filter_pytest_errors_and_failures_together) {
  const std::string output = R"j(FEE.                                                                     [100%]
==================================== ERRORS ====================================
__________________________ ERROR at setup of test_one __________________________
test_x.py:5: in db
    raise ConnectionError("db down")
E   ConnectionError: db down
______________________ ERROR at teardown of test_two _______________________
test_x.py:11: in tmp
    os.remove(path)
E   FileNotFoundError: [Errno 2] No such file or directory: 'x'
=================================== FAILURES ===================================
__________________________________ test_bad ____________________________________
test_x.py:20: in test_bad
    assert 1 == 2
E   assert 1 == 2
1 failed, 1 passed, 2 errors in 0.05s)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_TRUE(rtk::str::starts_with(result, "Pytest: 1 passed, 1 failed, 2 errors in 0.05s"))
      << "got: " << result;
  EXPECT_TRUE(result.find("[ERROR] at setup of test_one") != std::string::npos)
      << "got: " << result;
  EXPECT_TRUE(result.find("[ERROR] at teardown of test_two") != std::string::npos)
      << "got: " << result;
  EXPECT_TRUE(result.find("[FAIL] test_bad") != std::string::npos) << "got: " << result;
  EXPECT_TRUE(result.find("ConnectionError: db down") != std::string::npos) << "got: " << result;
}

TEST(pytest_cmd, test_filter_pytest_collection_error_is_reported) {
  // `--continue-on-collection-errors`: other tests still run.
  const std::string output = R"j(.                                                                        [100%]
==================================== ERRORS ====================================
_______________________ ERROR collecting test_bad.py ________________________
test_bad.py:1: in <module>
    raise RuntimeError("boom at import")
E   RuntimeError: boom at import
1 passed, 1 error in 0.03s)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_TRUE(rtk::str::starts_with(result, "Pytest: 1 passed, 0 failed, 1 error in 0.03s"))
      << "got: " << result;
  EXPECT_TRUE(result.find("[ERROR] collecting test_bad.py") != std::string::npos)
      << "got: " << result;
  EXPECT_TRUE(result.find("boom at import") != std::string::npos) << "got: " << result;
}

TEST(pytest_cmd, test_filter_pytest_collection_import_error_keeps_message) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_collection_import_error_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 0 failed, 1 error in 0.04s\n"
            "\n"
            "Failures:\n"
            "1. [ERROR] collecting test_imp.py\n"
            "     ImportError while importing test module '/home/user/project/test_imp.py'.\n"
            "     test_imp.py:1: in <module>\n"
            "     E   ModuleNotFoundError: No module named 'nonexistent_module_xyz'");
}

TEST(pytest_cmd, test_filter_pytest_collection_syntax_error_keeps_location) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_collection_syntax_error_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 0 failed, 1 error in 0.08s\n"
            "\n"
            "Failures:\n"
            "1. [ERROR] collecting test_syn.py\n"
            "     /usr/lib/python3.13/ast.py:50: in parse\n"
            "     E     File \"/home/user/project/test_syn.py\", line 1\n"
            "     E       def test_x(:\n"
            "     E                  ^\n"
            "     E   SyntaxError: invalid syntax");
}

TEST(pytest_cmd, test_grammar_matches_its_table) {
  using namespace rtk::core::arg_tokenizer;
  const std::vector<std::string_view> tb_names = {"tb"};
  const std::vector<std::string_view> short_names = {"c", "k", "m", "o", "p", "r", "W"};
  const std::vector<TakesValueRow> rows = {
      TakesValueRow{TokenKind::Long, tb_names, ValueSpec::value()},
      TakesValueRow{TokenKind::Short, short_names, ValueSpec::value()},
  };
  assert_takes_value_table(PYTEST_GRAMMAR, rows);
}

TEST(pytest_cmd, test_injected_args_follow_the_tb_style) {
  const auto args = [](const std::vector<std::string_view>& a) { return owned(a); };
  const auto expect = [](const std::vector<std::string_view>& got,
                         const std::vector<std::string_view>& want) {
    EXPECT_EQ(got, want);
  };

  expect(injected_args(args({})), {"--tb=short", "-q", "-rxX"});
  expect(injected_args(args({"--tb=no"})), {"-q", "-rfExX"});
  expect(injected_args(args({"--tb", "no"})), {"-q", "-rfExX"});
  expect(injected_args(args({"--tb=short", "-x", "--tb=no"})), {"-q", "-rfExX"});
  expect(injected_args(args({"--tb=line"})), {"-q", "-rxX"});
  expect(injected_args(args({"--tb=no", "--tb=long"})), {"-q", "-rxX"});
  expect(injected_args(args({"-k", "no"})), {"--tb=short", "-q", "-rxX"});
  expect(injected_args(args({"--", "--tb=no"})), {"--tb=short", "-q", "-rxX"});
  expect(injected_args(args({"--tb=no", "-rA"})), {"-q"});
  expect(injected_args(args({"--tb=no", "-qx"})), {"-rfExX"});
  expect(injected_args(args({"-xq"})), {"--tb=short", "-rxX"});
  expect(injected_args(args({"--quiet"})), {"--tb=short", "-rxX"});
  expect(injected_args(args({"-xrfE"})), {"--tb=short", "-q"});
  expect(injected_args(args({"-r", "fE"})), {"--tb=short", "-q"});
  expect(injected_args(args({"--report-chars=fE"})), {"--tb=short", "-q"});
  expect(injected_args(args({"-pno:cacheprovider"})), {"--tb=short", "-q", "-rxX"});
  for (std::string_view value_flag :
       {"-ktest_query", "-mquick", "-prerunfailures", "-Werror", "-cqa.ini",
        "-orequired_plugins=x"}) {
    expect(injected_args(args({value_flag})), {"--tb=short", "-q", "-rxX"});
  }
  expect(injected_args(args({"-rfEq"})), {"--tb=short", "-q"});
  expect(injected_args(args({"q", "r"})), {"--tb=short", "-q", "-rxX"});
  expect(injected_args(args({"--", "-q"})), {"--tb=short", "-q", "-rxX"});
}

TEST(pytest_cmd, test_filter_pytest_tb_no_keeps_short_summary_messages) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_tb_no_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 1 passed, 1 failed, 1 xfailed, 1 xpassed, 1 error in 0.01s\n"
            "\n"
            "Expected-failure outcomes:\n"
            "  XFAIL test_tbno.py::test_xf - ticket 7\n"
            "  XPASS test_tbno.py::test_xp - fixed upstream?\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_tbno.py::test_bad\n"
            "     AssertionError: wrong total\n"
            "2. [ERROR] test_tbno.py::test_db\n"
            "     ConnectionError: db down");
}

TEST(pytest_cmd, test_filter_pytest_deep_assertion_keeps_message) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_deep_assertion_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_deep\n"
            "     test_deep.py:2: in check\n"
            "     E   AssertionError: bad status\n"
            "     E   assert {'code': 500, 'body': 'err'} == {'code': 200, 'body': 'ok'}\n"
            "     … +2 more E lines\n"
            "     E     {'body': 'err'} != {'body': 'ok'}\n"
            "     E     Use -v to get more diff");
}

TEST(pytest_cmd, test_filter_pytest_dict_diff_keeps_location_and_message) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_dict_diff_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_dict\n"
            "     test_cases.py:2: in test_dict\n"
            "     E   AssertionError: assert {'a': 1, 'b': 2} == {'a': 1, 'b': 3}\n"
            "     E     Omitting 1 identical items, use -vv to show\n"
            "     … +1 more E line\n"
            "     E     {'b': 2} != {'b': 3}\n"
            "     E     Use -v to get more diff");
}

TEST(pytest_cmd, test_filter_pytest_tb_long_reads_only_column_zero_e_lines) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_tb_long_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 2 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_p\n"
            "     E       AssertionError: state drifted\n"
            "     E       assert {'b': 2} == {'b': 5}\n"
            "     … +1 more E line\n"
            "     E         {'b': 2} != {'b': 5}\n"
            "     E         Use -v to get more diff\n"
            "     test_long.py:4: AssertionError\n"
            "\n"
            "2. [FAIL] test_raise\n"
            "     >       raise ValueError(\"boom\")\n"
            "     E       ValueError: boom\n"
            "     test_long.py:8: ValueError");
}

TEST(pytest_cmd, test_filter_pytest_warnings_summary_is_not_a_location) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_failure_with_warning_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 1 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_total\n"
            "     test_warn.py:9: in test_total\n"
            "     E   AssertionError: totals differ\n"
            "     E   assert [0, 1, 2, 3, 4] == [1, 2, 3, 4, 5]\n"
            "     E     At index 0 diff: 0 != 1\n"
            "     E     Use -v to get more diff");
}

TEST(pytest_cmd, test_filter_pytest_config_warning_is_not_a_location) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_config_warning_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_bad\n"
            "     test_w.py:6: in test_bad\n"
            "     E   AssertionError: assert 1 == 2\n"
            "     E    +  where 1 = helper({'k': 1})");
}

TEST(pytest_cmd, test_filter_pytest_location_is_not_an_e_line) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_lint_location_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_lint\n"
            "     test_lint.py:6: in test_lint\n"
            "     E   AssertionError: assert ['foo.py:3: E...ine too long'] == []\n"
            "     E     Left contains one more item: 'foo.py:3: E501 line too long'\n"
            "     E     Use -v to get more diff");
}

TEST(pytest_cmd, test_filter_pytest_captured_e_line_is_not_an_error_line) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_captured_e_line_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_noisy\n"
            "     test_cap.py:3: in test_noisy\n"
            "     E   AssertionError: Captured total mismatch\n"
            "     E   assert 1 == 2");
}

TEST(pytest_cmd, test_filter_pytest_tb_long_locals_keeps_the_failing_frame) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_tb_long_locals_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_loc\n"
            "     >       check(seen)\n"
            "     E       assert 2 == 3\n"
            "     test_loc.py:3: AssertionError");
}

TEST(pytest_cmd, test_filter_pytest_missing_fixture_keeps_location) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_missing_fixture_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 0 failed, 1 error in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [ERROR] at setup of test_fx\n"
            "     E       fixture 'missing_fixture' not found\n"
            "     >       available fixtures: capfd, capfdbinary, caplog, capsys, capsysbinary, "
            "capteesys, doctest_...\n"
            "     /home/user/project/test_fx.py:1");
}

TEST(pytest_cmd, test_filter_pytest_helper_module_keeps_the_test_frame) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_helper_module_raise_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.02s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_frames\n"
            "     test_lib.py:5: in test_frames\n"
            "     mylib/checks.py:3: in assert_frame_equal\n"
            "     E   AssertionError: DataFrame are different\n"
            "     E   DataFrame shape mismatch\n"
            "     E   [left]:  (3, 2)\n"
            "     E   [right]: (3, 4)");
}

TEST(pytest_cmd, test_filter_pytest_tb_long_helper_module_keeps_the_test_frame) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_tb_long_helper_module_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_get\n"
            "     test_key.py:5:\n"
            "     E       KeyError: 'b'\n"
            "     mylib/store.py:2: KeyError");
}

TEST(pytest_cmd, test_filter_pytest_locals_named_e_are_not_error_lines) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_tb_long_locals_named_e_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.02s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_p\n"
            "     E       AssertionError: state drifted\n"
            "     E       assert {'b': 2} == {'b': 5}\n"
            "     … +1 more E line\n"
            "     E         {'b': 2} != {'b': 5}\n"
            "     E         Use -v to get more diff\n"
            "     test_le.py:4: AssertionError");
}

TEST(pytest_cmd, test_filter_pytest_equals_run_diff_line_is_an_error_line) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_rst_heading_diff_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_rst\n"
            "     test_rst.py:2: in test_rst\n"
            "     E   AssertionError: assert '=====\\nbody a\\n' == '=====\\nbody b\\n'\n"
            "     E       =====\n"
            "     … +2 more E lines\n"
            "     E     + body a\n"
            "     E     ?      ^");
}

TEST(pytest_cmd, test_filter_pytest_every_captured_section_is_cut) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_two_captured_sections_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.02s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_two\n"
            "     test_tc.py:9: in test_two\n"
            "     E   AssertionError: two captured sections\n"
            "     E   assert 0");
}

TEST(pytest_cmd, test_filter_pytest_captured_e_lines_do_not_count_against_the_diff) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_captured_dict_diff_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_td\n"
            "     test_td.py:7: in test_td\n"
            "     E   AssertionError: assert {'a': 1, 'b': 2} == {'a': 1, 'b': 3}\n"
            "     E     Omitting 1 identical items, use -vv to show\n"
            "     … +1 more E line\n"
            "     E     {'b': 2} != {'b': 3}\n"
            "     E     Use -v to get more diff");
}

TEST(pytest_cmd, test_filter_pytest_durations_are_not_a_location) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_durations_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 1 passed, 1 failed in 0.05s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_slow\n"
            "     test_du.py:6: in test_slow\n"
            "     E   AssertionError: slow fail\n"
            "     E   assert 1 == 2");
}

TEST(pytest_cmd, test_filter_pytest_tb_native_fills_context_lines) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_tb_native_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 2 failed, 1 error in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [ERROR] at setup of test_setup\n"
            "     raise ConnectionError('db down')\n"
            "     ConnectionError: db down\n"
            "\n"
            "2. [FAIL] test_a\n"
            "     assert 1 + 1 == 3\n"
            "     AssertionError: assert (1 + 1) == 3\n"
            "\n"
            "3. [FAIL] test_b\n"
            "     assert 'a' == 'b', 'inner mismatch'\n"
            "     AssertionError: inner mismatch\n"
            "     assert 'a' == 'b'");
}

TEST(pytest_cmd, test_filter_pytest_single_e_raise_keeps_the_source_line) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_single_e_raise_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_raise\n"
            "     test_r.py:2: in test_raise\n"
            "     raise ValueError(\"boom\")\n"
            "     E   ValueError: boom");
}

TEST(pytest_cmd, test_filter_pytest_indented_e_source_is_not_an_error_line) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_tb_long_indented_e_source_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_q\n"
            "     E       AssertionError: list drifted\n"
            "     E       assert [1, 2] == [3]\n"
            "     … +1 more E line\n"
            "     E         Left contains one more item: 2\n"
            "     E         Use -v to get more diff\n"
            "     test_ep.py:4: AssertionError");
}

TEST(pytest_cmd, test_filter_pytest_error_line_is_never_the_location) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_helper_module_lint_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_l\n"
            "     test_hl.py:5: in test_l\n"
            "     mylib/lint.py:3: in check\n"
            "     E   AssertionError: ['foo.py:3: E501 line too long']");
}

TEST(pytest_cmd, test_filter_pytest_setup_error_keeps_the_fixture_frame) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_conftest_setup_error_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 0 failed, 1 error in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [ERROR] at setup of test_uses_db\n"
            "     conftest.py:7: in db\n"
            "     mylib/db.py:2: in connect\n"
            "     E   ConnectionError: db down\n"
            "     E   retry in 5s\n"
            "     E   host: db.internal");
}

TEST(pytest_cmd, test_filter_pytest_tb_native_ignores_captured_log_frames) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_tb_native_captured_log_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_logged\n"
            "     assert 0, \"native failure\"\n"
            "     AssertionError: native failure\n"
            "     assert 0");
}

TEST(pytest_cmd, test_filter_pytest_tb_line_compares_frame_files) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_tb_line_two_locations_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 2 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "     E   assert 1 == 2\n"
            "     E   AssertionError: assert ['foo.py:3: E...ine too long'] == []\n"
            "     /home/user/project/test_tl.py:10: AssertionError: assert ['foo.py:3: "
            "E...ine too long'] == []");
}

TEST(pytest_cmd, test_filter_pytest_shortened_header_starts_a_block) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_long_param_id_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 2 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_first\n"
            "     test_lm.py:5: in test_first\n"
            "     E   AssertionError: first test message\n"
            "     E   assert {'a': 1, 'b': 2} == {'a': 1, 'b': 3}\n"
            "     … +2 more E lines\n"
            "     E     {'b': 2} != {'b': 3}\n"
            "     E     Use -v to get more diff\n"
            "\n"
            "2. [FAIL] test_second_with_a_long_parametrized_id[" +
            std::string(80, 'x') + "]\n"
            "     test_lm.py:10: in test_second_with_a_long_parametrized_id\n"
            "     E   RuntimeError: second test message\n"
            "     E   second detail one\n"
            "     E   second detail two");
}

TEST(pytest_cmd, test_filter_pytest_source_line_is_never_a_frame) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_source_line_with_location_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_b\n"
            "     test_sl.py:5: in test_b\n"
            "     helpers.py:2: in boom\n"
            "     E   RuntimeError: see app.py:12 for details\n"
            "     E   second line\n"
            "     E   third line");
}

TEST(pytest_cmd, test_filter_pytest_tb_long_source_and_args_are_never_frames) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_tb_long_source_line_with_location_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_load\n"
            "     test_sr.py:6:\n"
            "     E       ValueError: bad config\n"
            "     E       line two\n"
            "     E       line three\n"
            "     mylib/conf.py:2: ValueError");
}

TEST(pytest_cmd, test_filter_pytest_locals_are_never_frames) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_tb_long_locals_with_location_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_load\n"
            "     test_sr.py:6:\n"
            "     E       ValueError: bad config\n"
            "     E       line two\n"
            "     E       line three\n"
            "     mylib/conf.py:2: ValueError");
}

TEST(pytest_cmd, test_filter_pytest_test_named_collecting_keeps_the_test_frame) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_test_named_collecting_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_collecting_metrics\n"
            "     test_metrics.py:5: in test_collecting_metrics\n"
            "     mylib/metrics.py:3: in collect\n"
            "     E   ValueError: no samples\n"
            "     E   source: metrics\n"
            "     E   window: 5m");
}

TEST(pytest_cmd, test_filter_pytest_source_comment_is_never_a_frame) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_tb_short_source_comment_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_comment\n"
            "     test_cm.py:10: in test_comment\n"
            "     mylib/conf.py:2: in fail\n"
            "     E   ValueError: bad config\n"
            "     E   line two\n"
            "     E   line three");
}

TEST(pytest_cmd, test_filter_pytest_tb_long_source_comment_is_never_a_frame) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_tb_long_source_comment_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_comment\n"
            "     test_cm.py:10:\n"
            "     E       ValueError: bad config\n"
            "     E       line two\n"
            "     E       line three\n"
            "     mylib/conf.py:2: ValueError");
}

TEST(pytest_cmd, test_filter_pytest_captured_underscore_lines_are_not_headers) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_captured_underscore_lines_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 2 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_dunder\n"
            "     test_du5.py:7: in test_dunder\n"
            "     E   AssertionError: dunder fail\n"
            "     E   assert {'a': 1} == {'a': 2}\n"
            "     … +1 more E line\n"
            "     E     {'a': 1} != {'a': 2}\n"
            "     E     Use -v to get more diff\n"
            "\n"
            "2. [FAIL] test_after\n"
            "     test_du5.py:11: in test_after\n"
            "     E   AssertionError: after dunder\n"
            "     E   assert 0");
}

TEST(pytest_cmd, test_filter_pytest_locals_repr_is_never_a_frame) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_tb_long_locals_frame_repr_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_loc\n"
            "     E       ValueError: helper boom\n"
            "     E       l2\n"
            "     E       l3\n"
            "     test_dlo.py:7: ValueError");
}

TEST(pytest_cmd, test_filter_pytest_dir_with_spaces_keeps_location) {
  const std::string output = rtk::test::fixture("tests/fixtures/pytest_dir_with_spaces_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 1 failed in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [FAIL] test_sp\n"
            "     bob's dir/test_sp.py:2: in test_sp\n"
            "     E   AssertionError: spaced dir\n"
            "     E   assert {'a': 1} == {'a': 2}\n"
            "     … +1 more E line\n"
            "     E     {'a': 1} != {'a': 2}\n"
            "     E     Use -v to get more diff");
}

TEST(pytest_cmd, test_filter_pytest_tb_line_closes_the_error_block) {
  const std::string output =
      rtk::test::fixture("tests/fixtures/pytest_tb_line_setup_error_raw.txt");

  EXPECT_EQ(filter_pytest_output(output),
            "Pytest: 0 passed, 2 failed, 1 error in 0.01s\n"
            "\n"
            "Failures:\n"
            "1. [ERROR] at setup of test_setup_err\n"
            "     E   ConnectionError: db down\n"
            "\n"
            "     E   assert (1 + 1) == 3\n"
            "     E   AssertionError: inner mismatch\n"
            "     /home/user/project/test_mixed.py:18: AssertionError: inner mismatch");
}

TEST(pytest_cmd, test_filter_pytest_error_short_summary_line) {
  // With `-rE`/`-ra` pytest also prints an `ERROR <nodeid> - <msg>` line.
  const std::string output = R"j(=== short test summary info ===
ERROR test_e.py::test_e - RuntimeError: fixture
=== 1 passed, 1 error in 0.02s ===)j";

  const std::string result = filter_pytest_output(output);
  EXPECT_TRUE(result.find("[ERROR] test_e.py::test_e") != std::string::npos)
      << "got: " << result;
  EXPECT_TRUE(result.find("RuntimeError: fixture") != std::string::npos) << "got: " << result;
}

TEST(pytest_cmd, test_parse_summary_line_errors) {
  {
    const auto c = parse_summary_line("1 passed, 1 error in 0.02s");
    EXPECT_EQ(std::make_tuple(c.passed, c.failed, c.errors),
              std::make_tuple(size_t{1}, size_t{0}, size_t{1}));
  }
  {
    const auto c = parse_summary_line("=== 1 failed, 3 passed, 2 errors in 0.05s ===");
    EXPECT_EQ(std::make_tuple(c.passed, c.failed, c.errors),
              std::make_tuple(size_t{3}, size_t{1}, size_t{2}));
  }
}

}  // namespace
