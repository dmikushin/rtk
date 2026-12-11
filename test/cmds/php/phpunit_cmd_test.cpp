// Tests for cmds/php/phpunit_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/php/phpunit_cmd.rs. Inputs, assertions and assertion messages
// are the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>
#include <string_view>

#include "cmds/php/phpunit_cmd.hpp"
#include "compat/str.hpp"

namespace {

using rtk::cmds::php::phpunit_cmd::detail::is_numbered_failure_heading;
using rtk::cmds::php::phpunit_cmd::filter_phpunit_output;

TEST(phpunit_cmd, test_numbered_failure_heading_anchored) {
  // Real PHPUnit failure headings match.
  EXPECT_TRUE(is_numbered_failure_heading("1) App\\Tests\\UserTest::testEmail"));
  EXPECT_TRUE(is_numbered_failure_heading("12) Foo::bar"));
  // Detail lines that merely start with a digit and contain ')' must not.
  EXPECT_FALSE(is_numbered_failure_heading("5 of 10 assertions passed in Foo::bar()"));
  EXPECT_FALSE(is_numbered_failure_heading("1)"));  // no method after ") "
  EXPECT_FALSE(is_numbered_failure_heading("Failed asserting that Array(3) is identical."));
}

const std::string REAL_PHPUNIT_FAILURE = R"(PHPUnit 10.5.0 by Sebastian Bergmann and contributors.

Runtime:       PHP 8.2.27 with Xdebug 3.3.1
Configuration: /var/www/html/phpunit.xml

........................................          40 / 40 (100%)
..................................................  80 / 80 (100%)
.F................................................  100 / 100 (100%)
..........                                         110 / 110 (100%)

Time: 00:01:23.456, Memory: 48.00 MB

There was 1 failure:

1) App\Tests\UserTest::testEmailValidation
Failed asserting that false is true.

#0 /var/www/html/src/User.php:142 (App\User::validate)
#1 /var/www/html/tests/UserTest.php:38 (App\Tests\UserTest::testEmailValidation)

FAILURES!
Tests: 110, Assertions: 340, Failures: 1.)";

const std::string REAL_PHPUNIT_SUCCESS = R"(PHPUnit 10.5.0 by Sebastian Bergmann and contributors.

Runtime:       PHP 8.2.0

.........                                          9 / 9 (100%)

Time: 00:00:00.234, Memory: 6.00 MB

OK (9 tests, 20 assertions))";

const std::string REAL_PHPUNIT_MULTIPLE_FAILURES = R"(PHPUnit 10.5.0 by Sebastian Bergmann and contributors.

FF.......                                         9 / 9 (100%)

Time: 00:00:00.234, Memory: 6.00 MB

There were 2 failures:

1) UserTest::testEmail
Failed asserting that false is true.

/home/user/tests/UserTest.php:42

2) OrderTest::testTotal
Failed asserting that 42 matches expected 100.

/home/user/tests/OrderTest.php:17

FAILURES!
Tests: 9, Assertions: 15, Failures: 2.)";

TEST(phpunit_cmd, test_phpunit_success) {
  const std::string result = filter_phpunit_output(REAL_PHPUNIT_SUCCESS);
  EXPECT_TRUE(rtk::str::contains(result, "PHPUnit")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "OK (9 tests, 20 assertions)")) << "got: " << result;
}

TEST(phpunit_cmd, test_phpunit_failure_captures_test_name) {
  const std::string result = filter_phpunit_output(REAL_PHPUNIT_FAILURE);
  EXPECT_TRUE(rtk::str::contains(result, "UserTest::testEmailValidation")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Failed asserting that false is true"))
      << "got: " << result;
}

TEST(phpunit_cmd, test_phpunit_failure_summary_counts) {
  const std::string result = filter_phpunit_output(REAL_PHPUNIT_FAILURE);
  EXPECT_TRUE(rtk::str::contains(result, "110 tests")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "340 assertions")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 failures")) << "got: " << result;
}

TEST(phpunit_cmd, test_phpunit_multiple_failures) {
  const std::string result = filter_phpunit_output(REAL_PHPUNIT_MULTIPLE_FAILURES);
  EXPECT_TRUE(rtk::str::contains(result, "UserTest::testEmail")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "OrderTest::testTotal")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "2 failures")) << "got: " << result;
}

TEST(phpunit_cmd, test_phpunit_ok_with_skipped) {
  const std::string output = R"(OK, but incomplete, skipped, or risky tests!
Tests: 5, Assertions: 10, Skipped: 2.)";
  const std::string result = filter_phpunit_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "5 tests")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "2 skipped")) << "got: " << result;
}

TEST(phpunit_cmd, test_phpunit_errors_summary) {
  const std::string output = R"(There was 1 error:

1) FooTest::testBar
RuntimeException: boom

ERRORS!
Tests: 1, Assertions: 0, Errors: 1.)";
  const std::string result = filter_phpunit_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "FooTest::testBar")) << "got: " << result;
  // Errors are now reported distinctly from failures.
  EXPECT_TRUE(rtk::str::contains(result, "0 failures, 1 errors")) << "got: " << result;
}

TEST(phpunit_cmd, test_phpunit_failure_truncation) {
  std::string output = "There were 15 failures:\n\n";
  for (size_t i = 1; i <= 15; ++i) {
    output += fmt::format("{}) Suite::test{}\nFailed asserting thing {}.\n\n", i, i, i);
  }
  output += "FAILURES!\nTests: 15, Assertions: 15, Failures: 15.\n";

  const std::string result = filter_phpunit_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "Suite::test1")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Suite::test10")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Suite::test11")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "+5 more failures")) << "got: " << result;
}

TEST(phpunit_cmd, test_phpunit_strips_ansi_colors) {
  // --colors=always wraps the result line; anchors must still match.
  const std::string colored = "\x1b[30;42mOK\x1b[0m \x1b[32m(9 tests, 20 assertions)\x1b[0m";
  const std::string result = filter_phpunit_output(colored);
  EXPECT_TRUE(rtk::str::contains(result, "OK (9 tests, 20 assertions)")) << "got: " << result;
}

TEST(phpunit_cmd, test_phpunit_empty_ok_fallback) {
  const std::string result = filter_phpunit_output("");
  EXPECT_EQ(result, "PHPUnit: ok");
}

TEST(phpunit_cmd, test_phpunit_only_summary_line) {
  const std::string result = filter_phpunit_output("Tests: 4, Assertions: 4.\n");
  EXPECT_TRUE(rtk::str::contains(result, "4 tests")) << "got: " << result;
}

TEST(phpunit_cmd, test_phpunit_compression) {
  const size_t raw_len = REAL_PHPUNIT_FAILURE.size();
  const size_t filtered_len = filter_phpunit_output(REAL_PHPUNIT_FAILURE).size();
  EXPECT_TRUE(filtered_len < raw_len / 2)
      << fmt::format("expected >50% reduction, raw={}, filtered={}", raw_len, filtered_len);
}

}  // namespace
