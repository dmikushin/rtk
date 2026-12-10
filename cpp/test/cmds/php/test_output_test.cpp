// Tests for cmds/php/test_output.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/php/test_output.rs. Inputs, assertions and assertion messages
// are the Rust ones.
#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "cmds/php/test_output.hpp"
#include "compat/str.hpp"

namespace {

using rtk::cmds::php::test_output::filter_test_runner_output;

TEST(test_output, test_filters_phpunit_headers_and_progress) {
  const std::string output = "PHPUnit 12.2.0\n....\nOK (4 tests, 4 assertions)\n";
  const std::string filtered = filter_test_runner_output(output);
  EXPECT_FALSE(rtk::str::contains(filtered, "PHPUnit 12.2.0"));
  EXPECT_FALSE(rtk::str::contains(filtered, "...."));
  EXPECT_TRUE(rtk::str::contains(filtered, "OK (4 tests, 4 assertions)"));
}

TEST(test_output, test_keeps_failures) {
  const std::string output = "..F\nThere was 1 failure:\nFailed asserting true is false\n";
  const std::string filtered = filter_test_runner_output(output);
  EXPECT_TRUE(rtk::str::contains(filtered, "There was 1 failure"));
  EXPECT_TRUE(rtk::str::contains(filtered, "Failed asserting true is false"));
}

}  // namespace
