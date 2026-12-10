// Tests for cmds/php/php_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/php/php_cmd.rs. Inputs, assertions and assertion messages are
// the Rust ones.
#include <gtest/gtest.h>

#include <string>

#include "cmds/php/php_cmd.hpp"
#include "compat/str.hpp"

namespace {

using rtk::cmds::php::php_cmd::detail::filter_php_lint_output;

TEST(php_cmd, test_php_lint_summary) {
  const std::string out = "No syntax errors detected in app/Http/Controller.php\n";
  EXPECT_EQ(filter_php_lint_output(out), "ok app/Http/Controller.php");
}

TEST(php_cmd, test_php_lint_error_preserved) {
  const std::string out =
      "Errors parsing app/Foo.php\nParse error: syntax error, unexpected ')' in app/Foo.php on line 10\n";
  const std::string filtered = filter_php_lint_output(out);
  EXPECT_TRUE(rtk::str::contains(filtered, "Errors parsing app/Foo.php"));
  EXPECT_TRUE(rtk::str::contains(filtered, "Parse error"));
}

}  // namespace
