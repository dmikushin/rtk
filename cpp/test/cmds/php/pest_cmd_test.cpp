// Tests for cmds/php/pest_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/php/pest_cmd.rs. The Rust test calls the shared
// `filter_test_runner_output`, so it lands in the `pest_cmd` suite with the
// same name and the same assertion text.
#include <gtest/gtest.h>

#include <string>

#include "cmds/php/test_output.hpp"
#include "compat/str.hpp"

namespace {

using rtk::cmds::php::test_output::filter_test_runner_output;

TEST(pest_cmd, test_pest_filters_progress_noise) {
  const std::string output = "Pest 5.0.0\n.....\nPASS  Tests\\Unit\\ExampleTest\n";
  const std::string filtered = filter_test_runner_output(output);
  EXPECT_FALSE(rtk::str::contains(filtered, "Pest 5.0.0"));
  EXPECT_FALSE(rtk::str::contains(filtered, "....."));
  EXPECT_TRUE(rtk::str::contains(filtered, "PASS  Tests\\Unit\\ExampleTest"));
}

}  // namespace
