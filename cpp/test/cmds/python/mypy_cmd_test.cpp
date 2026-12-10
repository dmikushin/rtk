// Tests for cpp/src/cmds/python/mypy_cmd.cpp, translated from the `#[cfg(test)] mod tests`
// block of src/cmds/python/mypy_cmd.rs.
#include "cmds/python/mypy_cmd.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <string>

namespace {

using rtk::cmds::python::mypy_cmd::filter_mypy_output;

TEST(mypy_cmd, test_filter_mypy_errors_grouped_by_file) {
  const std::string output =
      "src/server/auth.py:12: error: Incompatible return value type (got \"str\", expected "
      "\"int\")  [return-value]\n"
      "src/server/auth.py:15: error: Argument 1 has incompatible type \"int\"; expected "
      "\"str\"  [arg-type]\n"
      "src/models/user.py:8: error: Name \"foo\" is not defined  [name-defined]\n"
      "src/models/user.py:10: error: Incompatible types in assignment  [assignment]\n"
      "src/models/user.py:20: error: Missing return statement  [return]\n"
      "Found 5 errors in 2 files (checked 10 source files)\n";
  const std::string result = filter_mypy_output(output);
  EXPECT_TRUE(result.find("mypy: 5 errors in 2 files") != std::string::npos);
  // user.py has 3 errors, auth.py has 2 -- user.py should come first
  const size_t user_pos = result.find("user.py");
  ASSERT_TRUE(user_pos != std::string::npos);
  const size_t auth_pos = result.find("auth.py");
  ASSERT_TRUE(auth_pos != std::string::npos);
  EXPECT_LT(user_pos, auth_pos)
      << "user.py (3 errors) should appear before auth.py (2 errors)";
  EXPECT_TRUE(result.find("user.py (3 errors)") != std::string::npos);
  EXPECT_TRUE(result.find("auth.py (2 errors)") != std::string::npos);
}

TEST(mypy_cmd, test_filter_mypy_with_column_numbers) {
  const std::string output =
      "src/api.py:10:5: error: Incompatible return value type  [return-value]\n";
  const std::string result = filter_mypy_output(output);
  EXPECT_TRUE(result.find("L10:") != std::string::npos);
  EXPECT_TRUE(result.find("[return-value]") != std::string::npos);
  EXPECT_TRUE(result.find("Incompatible return value type") != std::string::npos);
}

TEST(mypy_cmd, test_filter_mypy_top_codes_summary) {
  const std::string output =
      "a.py:1: error: Error one  [return-value]\n"
      "a.py:2: error: Error two  [return-value]\n"
      "a.py:3: error: Error three  [return-value]\n"
      "b.py:1: error: Error four  [name-defined]\n"
      "c.py:1: error: Error five  [arg-type]\n"
      "Found 5 errors in 3 files\n";
  const std::string result = filter_mypy_output(output);
  EXPECT_TRUE(result.find("Top codes:") != std::string::npos);
  EXPECT_TRUE(result.find("return-value (3x)") != std::string::npos);
  EXPECT_TRUE(result.find("name-defined (1x)") != std::string::npos);
  EXPECT_TRUE(result.find("arg-type (1x)") != std::string::npos);
}

TEST(mypy_cmd, test_filter_mypy_single_code_no_summary) {
  const std::string output =
      "a.py:1: error: Error one  [return-value]\n"
      "a.py:2: error: Error two  [return-value]\n"
      "b.py:1: error: Error three  [return-value]\n"
      "Found 3 errors in 2 files\n";
  const std::string result = filter_mypy_output(output);
  EXPECT_FALSE(result.find("Top codes:") != std::string::npos)
      << "Top codes should not appear with only one distinct code";
}

TEST(mypy_cmd, test_filter_mypy_every_error_shown) {
  const std::string output =
      "src/api.py:10: error: Type \"str\" not assignable to \"int\"  [assignment]\n"
      "src/api.py:20: error: Missing return statement  [return]\n"
      "src/api.py:30: error: Name \"bar\" is not defined  [name-defined]\n";
  const std::string result = filter_mypy_output(output);
  EXPECT_TRUE(result.find("Type \"str\" not assignable to \"int\"") != std::string::npos);
  EXPECT_TRUE(result.find("Missing return statement") != std::string::npos);
  EXPECT_TRUE(result.find("Name \"bar\" is not defined") != std::string::npos);
  EXPECT_TRUE(result.find("L10:") != std::string::npos);
  EXPECT_TRUE(result.find("L20:") != std::string::npos);
  EXPECT_TRUE(result.find("L30:") != std::string::npos);
}

TEST(mypy_cmd, test_filter_mypy_note_continuation) {
  const std::string output =
      "src/app.py:10: error: Incompatible types in assignment  [assignment]\n"
      "src/app.py:10: note: Expected type \"int\"\n"
      "src/app.py:10: note: Got type \"str\"\n"
      "src/app.py:20: error: Missing return statement  [return]\n";
  const std::string result = filter_mypy_output(output);
  EXPECT_TRUE(result.find("Incompatible types in assignment") != std::string::npos);
  EXPECT_TRUE(result.find("Expected type \"int\"") != std::string::npos);
  EXPECT_TRUE(result.find("Got type \"str\"") != std::string::npos);
  EXPECT_TRUE(result.find("L10:") != std::string::npos);
  EXPECT_TRUE(result.find("L20:") != std::string::npos);
}

TEST(mypy_cmd, test_filter_mypy_fileless_errors) {
  const std::string output =
      "mypy: error: No module named 'nonexistent'\n"
      "src/api.py:10: error: Name \"foo\" is not defined  [name-defined]\n"
      "Found 1 error in 1 file\n";
  const std::string result = filter_mypy_output(output);
  // File-less error should appear verbatim before grouped output
  EXPECT_TRUE(result.find("mypy: error: No module named 'nonexistent'") != std::string::npos);
  EXPECT_TRUE(result.find("api.py (1 error") != std::string::npos);
  const size_t fileless_pos = result.find("No module named");
  const size_t grouped_pos = result.find("api.py");
  ASSERT_TRUE(fileless_pos != std::string::npos);
  ASSERT_TRUE(grouped_pos != std::string::npos);
  EXPECT_LT(fileless_pos, grouped_pos)
      << "File-less errors should appear before grouped file errors";
}

TEST(mypy_cmd, test_filter_mypy_no_errors) {
  const std::string output = "Success: no issues found in 5 source files\n";
  const std::string result = filter_mypy_output(output);
  EXPECT_EQ(result, "mypy: No issues found");
}

TEST(mypy_cmd, test_filter_mypy_no_file_limit) {
  std::string output;
  for (int i = 1; i <= 15; i++) {
    output += fmt::format("src/file{}.py:{}: error: Error in file {}.  [assignment]\n", i, i, i);
  }
  output += "Found 15 errors in 15 files\n";
  const std::string result = filter_mypy_output(output);
  EXPECT_TRUE(result.find("15 errors in 15 files") != std::string::npos);
  for (int i = 1; i <= 15; i++) {
    EXPECT_TRUE(result.find(fmt::format("file{}.py", i)) != std::string::npos)
        << "file" << i << ".py missing from output";
  }
}

}  // namespace
