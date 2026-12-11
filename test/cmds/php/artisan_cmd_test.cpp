// Tests for cmds/php/artisan_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/php/artisan_cmd.rs. Inputs, assertions and assertion messages
// are the Rust ones.
#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "cmds/php/artisan_cmd.hpp"
#include "cmds/php/utils.hpp"
#include "compat/str.hpp"

namespace {

using rtk::cmds::php::artisan_cmd::filter_artisan_output;
using rtk::cmds::php::artisan_cmd::filter_artisan_test_output;
using rtk::cmds::php::utils::PhpTestRunner;

TEST(artisan_cmd, test_artisan_cleanup) {
  const std::string out =
      "\x1b[32mEnvironment .....\x1b[0m\n\u2502 Laravel Version \u2502 13.0.0 \u2502\n\n\n";
  const std::string filtered = filter_artisan_output(out);
  EXPECT_FALSE(rtk::str::contains(filtered, "\x1b"));
  EXPECT_FALSE(rtk::str::contains(filtered, "\u2502"));
  EXPECT_TRUE(rtk::str::contains(filtered, "Environment .."));
}

TEST(artisan_cmd, test_artisan_test_prefers_runner_filter) {
  const std::string output = "PHPUnit 12.2.0\n....\nOK (4 tests, 4 assertions)\n";
  const std::string filtered = filter_artisan_test_output(output, PhpTestRunner::Phpunit);
  EXPECT_FALSE(rtk::str::contains(filtered, "PHPUnit 12.2.0"));
  EXPECT_TRUE(rtk::str::contains(filtered, "OK (4 tests, 4 assertions)"));
}

}  // namespace
