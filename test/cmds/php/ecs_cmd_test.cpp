// Tests for cmds/php/ecs_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/php/ecs_cmd.rs. Inputs, assertions and assertion messages are
// the Rust ones.
#include <gtest/gtest.h>

#include <string>

#include "cmds/php/ecs_cmd.hpp"
#include "compat/str.hpp"

namespace {

using rtk::cmds::php::ecs_cmd::filter_ecs_output;

TEST(ecs_cmd, test_ecs_success_output) {
  EXPECT_EQ(filter_ecs_output("[OK] No errors found. Great job!"), "✓ ecs: no issues");
}

TEST(ecs_cmd, test_ecs_keeps_file_errors) {
  const std::string output = "src/Foo.php\n 10 | ERROR | Something bad\n";
  const std::string filtered = filter_ecs_output(output);
  EXPECT_TRUE(rtk::str::contains(filtered, "src/Foo.php"));
  EXPECT_TRUE(rtk::str::contains(filtered, "ERROR"));
}

}  // namespace
