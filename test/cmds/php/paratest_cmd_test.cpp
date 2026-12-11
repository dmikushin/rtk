// Tests for cmds/php/paratest_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/php/paratest_cmd.rs. Inputs, assertions and assertion messages
// are the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>

#include "cmds/php/test_output.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"

namespace {

using rtk::cmds::php::test_output::filter_test_runner_output;

TEST(paratest_cmd, test_paratest_strips_banner_seed_and_progress) {
  // ParaTest prints its own banner and a "Random Seed:" line on top of
  // PHPUnit-style dot progress; only the result summary should survive.
  const std::string output =
      "ParaTest v7.3.0 upon PHPUnit 10.5.0 by Sebastian Bergmann and contributors.\n"
      "Random Seed:   1234567890\n"
      "..........                                        10 / 10 (100%)\n\n"
      "OK (10 tests, 25 assertions)\n";
  const std::string filtered = filter_test_runner_output(output);
  EXPECT_FALSE(rtk::str::contains(filtered, "ParaTest v7.3.0")) << "got: " << filtered;
  EXPECT_FALSE(rtk::str::contains(filtered, "Random Seed:")) << "got: " << filtered;
  EXPECT_FALSE(rtk::str::contains(filtered, "10 / 10 (100%)")) << "got: " << filtered;
  EXPECT_TRUE(rtk::str::contains(filtered, "OK (10 tests, 25 assertions)")) << "got: " << filtered;
}

TEST(paratest_cmd, test_paratest_keeps_failures) {
  const std::string output =
      "ParaTest v7.3.0 upon PHPUnit 10.5.0\n"
      "..F.\n"
      "There was 1 failure:\n"
      "1) App\\Tests\\UserTest::testEmail\n"
      "Failed asserting that false is true.\n";
  const std::string filtered = filter_test_runner_output(output);
  EXPECT_FALSE(rtk::str::contains(filtered, "ParaTest v7.3.0")) << "got: " << filtered;
  EXPECT_TRUE(rtk::str::contains(filtered, "App\\Tests\\UserTest::testEmail"))
      << "got: " << filtered;
  EXPECT_TRUE(rtk::str::contains(filtered, "Failed asserting that false is true."))
      << "got: " << filtered;
}

TEST(paratest_cmd, test_paratest_token_savings) {
  // A realistic passing run: banner + config + many parallel-worker
  // progress lines, collapsing to a one-line summary.
  std::string output =
      "ParaTest v7.3.0 upon PHPUnit 10.5.0 by Sebastian Bergmann and contributors.\n"
      "Runtime:       PHP 8.3.10\n"
      "Configuration: /var/www/html/phpunit.xml\n"
      "Random Seed:   1234567890\n\n";
  for (size_t i = 1; i <= 40; ++i) {
    output += fmt::format("..........................................  {} / 40 ({}%)\n", i, i * 100 / 40);
  }
  output += "\nOK (400 tests, 1200 assertions)\n";

  const std::string filtered = filter_test_runner_output(output);
  const double savings = 100.0 - (static_cast<double>(rtk::core::utils::count_tokens(filtered)) /
                                      static_cast<double>(rtk::core::utils::count_tokens(output)) *
                                  100.0);
  EXPECT_TRUE(savings >= 60.0) << fmt::format("expected >=60% savings, got {:.1f}%\n{}", savings,
                                              filtered);
}

}  // namespace
