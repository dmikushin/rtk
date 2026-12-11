// Tests for cmds/js/prettier_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/js/prettier_cmd.rs. Inputs and assertions are the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>

#include "cmds/js/prettier_cmd.hpp"
#include "compat/str.hpp"

namespace {

using rtk::cmds::js::prettier_cmd::filter_prettier_output;

TEST(prettier_cmd, test_filter_all_formatted) {
  const std::string output = R"(
Checking formatting...
All matched files use Prettier code style!
        )";
  const std::string result = filter_prettier_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "Prettier"));
  EXPECT_TRUE(rtk::str::contains(result, "All files formatted correctly"));
}

TEST(prettier_cmd, test_filter_files_need_formatting) {
  const std::string output = R"(
Checking formatting...
src/components/ui/button.tsx
src/lib/auth/session.ts
src/pages/dashboard.tsx
Code style issues found in the above file(s). Forgot to run Prettier?
        )";
  const std::string result = filter_prettier_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "3 files need formatting"));
  EXPECT_TRUE(rtk::str::contains(result, "button.tsx"));
  EXPECT_TRUE(rtk::str::contains(result, "session.ts"));
}

TEST(prettier_cmd, test_filter_many_files) {
  std::string output = "Checking formatting...\n";
  for (int i = 0; i < 15; i++) {
    output += fmt::format("src/file{}.ts\n", i);
  }
  const std::string result = filter_prettier_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "15 files need formatting"));
  EXPECT_TRUE(rtk::str::contains(result, "... +5 more files"));
}

// --- #221: empty output should not say "All files formatted" ---

TEST(prettier_cmd, test_filter_empty_output) {
  const std::string result = filter_prettier_output("");
  EXPECT_TRUE(rtk::str::contains(result, "Error"));
  EXPECT_FALSE(rtk::str::contains(result, "All files formatted"));
}

TEST(prettier_cmd, test_filter_whitespace_only_output) {
  const std::string result = filter_prettier_output("   \n\n  ");
  EXPECT_TRUE(rtk::str::contains(result, "Error"));
  EXPECT_FALSE(rtk::str::contains(result, "All files formatted"));
}

}  // namespace
