// Tests for cmds/php/phpstan_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/php/phpstan_cmd.rs. Inputs, assertions and assertion messages
// are the Rust ones; `include_str!("../../../tests/fixtures/phpstan_raw.json")`
// is `rtk::test::fixture("tests/fixtures/phpstan_raw.json")`.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>
#include <string_view>
#include <vector>

#include "cmds/php/phpstan_cmd.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"
#include "support/fixture.hpp"

namespace {

using rtk::cmds::php::phpstan_cmd::detail::compact_php_path;
using rtk::cmds::php::phpstan_cmd::detail::detect_error_format;
using rtk::cmds::php::phpstan_cmd::detail::ErrorFormat;
using rtk::cmds::php::phpstan_cmd::detail::is_analyse_command;
using rtk::cmds::php::phpstan_cmd::filter_phpstan_json;
using rtk::cmds::php::phpstan_cmd::filter_phpstan_text;

std::string no_errors_json() {
  return R"({
          "totals": {"errors": 0, "file_errors": 0},
          "files": {},
          "errors": []
        })";
}

std::string with_errors_json() {
  return R"({
          "totals": {"errors": 5, "file_errors": 5},
          "files": {
            "app/Models/User.php": {
              "errors": 2,
              "messages": [
                {"message": "Property $id does not accept null.", "line": 10, "ignorable": true},
                {"message": "Call to undefined method Model::find().", "line": 25, "ignorable": false}
              ]
            },
            "app/Http/Controllers/UserController.php": {
              "errors": 2,
              "messages": [
                {"message": "Parameter $id of anonymous function has no typehint.", "line": 45, "ignorable": false},
                {"message": "Variable $user might not be defined.", "line": 67, "ignorable": false}
              ]
            },
            "app/Services/AuthService.php": {
              "errors": 1,
              "messages": [
                {"message": "Return type missing.", "line": 12, "ignorable": false}
              ]
            }
          },
          "errors": []
        })";
}

std::string large_json_for_truncation() {
  std::vector<std::string> files_json;

  // Create 12 files with varying error counts
  for (size_t i = 1; i <= 12; ++i) {
    const std::string filename = fmt::format("app/Models/Model{}.php", i);
    const size_t error_count = i <= 3 ? 10 : i % 5 + 1;

    std::vector<std::string> messages;
    for (size_t j = 1; j <= error_count; ++j) {
      messages.push_back(fmt::format(
          R"({{"message": "Error {} in file {}", "line": {}, "ignorable": false}})", j, i, j * 10));
    }

    files_json.push_back(fmt::format(R"("{}": {{"errors": {}, "messages": [{}]}})", filename,
                                     error_count, rtk::str::join(messages, ",")));
  }

  return fmt::format(R"({{"totals": {{"errors": 50, "file_errors": 50}}, "files": {{{}}}, "errors": []}})",
                     rtk::str::join(files_json, ","));
}

TEST(phpstan_cmd, test_filter_phpstan_json_no_errors) {
  const std::string result = filter_phpstan_json(no_errors_json());
  EXPECT_EQ(result, "phpstan: ok");
}

TEST(phpstan_cmd, test_filter_phpstan_file_errors_not_hidden) {
  // Real failing runs report errors=0 (no global errors) with the count
  // in file_errors. Gating "ok" on `errors` alone silently hid failures.
  const std::string json = R"({
          "totals": {"errors": 0, "file_errors": 2},
          "files": {
            "app/Models/User.php": {
              "errors": 2,
              "messages": [
                {"message": "Property $id does not accept null.", "line": 10, "ignorable": true},
                {"message": "Call to undefined method.", "line": 25, "ignorable": false}
              ]
            }
          },
          "errors": []
        })";
  const std::string result = filter_phpstan_json(json);
  EXPECT_TRUE(rtk::str::starts_with(result, "phpstan: 2 errors in 1 files")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Models/User.php (2 errors)")) << "got: " << result;
}

TEST(phpstan_cmd, test_filter_phpstan_json_with_errors) {
  const std::string result = filter_phpstan_json(with_errors_json());

  // Check summary line
  EXPECT_TRUE(rtk::str::contains(result, "5 errors in 3 files"));

  // Check file names are present (compacted to last two components)
  EXPECT_TRUE(rtk::str::contains(result, "Models/User.php"));
  EXPECT_TRUE(rtk::str::contains(result, "Controllers/UserController.php"));
  EXPECT_TRUE(rtk::str::contains(result, "Services/AuthService.php"));

  // Check line numbers and messages
  EXPECT_TRUE(rtk::str::contains(result, ":10 Property $id does not accept null."));
  EXPECT_TRUE(rtk::str::contains(result, ":25 Call to undefined method Model::find()."));
  EXPECT_TRUE(
      rtk::str::contains(result, ":45 Parameter $id of anonymous function has no typehint."));
}

TEST(phpstan_cmd, test_filter_phpstan_json_truncation) {
  const std::string result = filter_phpstan_json(large_json_for_truncation());

  // Should show max 10 files
  EXPECT_TRUE(rtk::str::contains(result, "+2 more files"));

  // Should not show all 12 files inline (paths compacted to last 2 components)
  const size_t file_count = rtk::str::matches_count(result, "Models/Model");
  EXPECT_EQ(file_count, 10u) << "Should show exactly 10 files";
}

TEST(phpstan_cmd, test_filter_phpstan_token_savings) {
  // Use the realistic fixture with many files, long paths, and JSON metadata
  // to verify the >=75% savings claim in rules.rs
  const std::string input = rtk::test::fixture("tests/fixtures/phpstan_raw.json");
  const std::string output = filter_phpstan_json(input);

  const size_t input_tokens = rtk::core::utils::count_tokens(input);
  const size_t output_tokens = rtk::core::utils::count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);

  EXPECT_TRUE(savings >= 60.0) << fmt::format(
      "PHPStan: expected >=60% savings, got {:.1f}% (in={}, out={})", savings, input_tokens,
      output_tokens);
}

TEST(phpstan_cmd, test_filter_phpstan_empty_input) {
  const std::string result = filter_phpstan_json("");
  EXPECT_EQ(result, "PHPStan: No output");
}

TEST(phpstan_cmd, test_filter_phpstan_malformed_json) {
  const std::string garbage = "some php warning\n{broken json";
  const std::string result = filter_phpstan_json(garbage);
  EXPECT_FALSE(result.empty()) << "should not panic on invalid JSON";
}

TEST(phpstan_cmd, test_compact_php_path) {
  EXPECT_EQ(compact_php_path("/var/www/project/app/Models/User.php"), "Models/User.php");
  EXPECT_EQ(compact_php_path("app/Http/Controllers/UserController.php"),
            "Controllers/UserController.php");
  EXPECT_EQ(compact_php_path("/home/user/project/src/Service.php"), "src/Service.php");
  EXPECT_EQ(compact_php_path("tests/Unit/UserTest.php"), "Unit/UserTest.php");
}

TEST(phpstan_cmd, test_filter_phpstan_text_fallback) {
  const std::string text = R"(PHPStan analysis complete
[OK] No errors found)";
  const std::string result = filter_phpstan_text(text);
  EXPECT_EQ(result, "phpstan: ok");
}

TEST(phpstan_cmd, test_filter_phpstan_text_with_errors) {
  const std::string text = R"(PHPStan analysis complete

Found 5 errors in 3 files)";
  const std::string result = filter_phpstan_text(text);
  EXPECT_TRUE(rtk::str::starts_with(result, "PHPStan:")) << "should have PHPStan: prefix";
  EXPECT_TRUE(rtk::str::contains(result, "5 errors")) << "should contain error count";
  EXPECT_TRUE(rtk::str::contains(result, "3 files")) << "should contain file count";
}

TEST(phpstan_cmd, test_filter_phpstan_text_not_found_in_analysis_not_swallowed) {
  // "not found" appears in real analysis messages. The text fallback must
  // report the summary, not mistake it for a missing-binary shell error.
  const std::string text = R"(Note: Using configuration file phpstan.neon.

 ------ -----------------------------------------------
  Line   app/Foo.php
 ------ -----------------------------------------------
  10     Class 'NotFoundHttpException' not found.
  25     Method 'findById' not found in class 'UserRepository'.
 ------ -----------------------------------------------

 [ERROR] Found 2 errors
)";
  const std::string result = filter_phpstan_text(text);
  EXPECT_EQ(result, "PHPStan: [ERROR] Found 2 errors");
}

std::vector<std::string> args(std::initializer_list<std::string_view> s) {
  std::vector<std::string> out;
  for (std::string_view a : s) out.emplace_back(a);
  return out;
}

TEST(phpstan_cmd, test_is_analyse_detects_subcommand_after_global_flag) {
  // Regression: `phpstan -c phpstan.neon analyse src/` must be filtered.
  EXPECT_TRUE(is_analyse_command(args({"-c", "phpstan.neon", "analyse", "src/"})));
  EXPECT_TRUE(is_analyse_command(args({"analyze", "src/"})));
  EXPECT_FALSE(is_analyse_command(args({"--version"})));
  EXPECT_FALSE(is_analyse_command(args({"clear-result-cache"})));
}

TEST(phpstan_cmd, test_detect_error_format) {
  EXPECT_EQ(detect_error_format(args({"analyse", "src/"})), ErrorFormat::Unspecified);
  EXPECT_EQ(detect_error_format(args({"analyse", "--error-format", "json"})), ErrorFormat::Json);
  EXPECT_EQ(detect_error_format(args({"analyse", "--error-format=json"})), ErrorFormat::Json);
  EXPECT_EQ(detect_error_format(args({"analyse", "--error-format", "table"})), ErrorFormat::Custom);
  EXPECT_EQ(detect_error_format(args({"analyse", "--error-format=table"})), ErrorFormat::Custom);
}

TEST(phpstan_cmd, test_filter_phpstan_text_strips_ansi) {
  const std::string text = "\x1b[32m [OK] No errors\x1b[0m";
  EXPECT_EQ(filter_phpstan_text(text), "phpstan: ok");
}

TEST(phpstan_cmd, test_filter_phpstan_text_error_summary_case_insensitive) {
  // phpstan prints "[ERROR] Found N errors" — capital F and no " in ",
  // so the summary must be matched case-insensitively (regression guard).
  const std::string text = " ------\n  42   problem\n ------\n\n [ERROR] Found 2 errors\n";
  const std::string result = filter_phpstan_text(text);
  EXPECT_EQ(result, "PHPStan: [ERROR] Found 2 errors");
}

TEST(phpstan_cmd, test_filter_phpstan_fixture_structure) {
  // Verify output structure on the realistic fixture (14 files, 47 errors)
  const std::string input = rtk::test::fixture("tests/fixtures/phpstan_raw.json");
  const std::string output = filter_phpstan_json(input);

  EXPECT_TRUE(rtk::str::contains(output, "47 errors in 14 files"));
  // Files are sorted by error count descending — User.php has 6, comes first
  EXPECT_TRUE(rtk::str::contains(output, "Models/User.php (6 errors)"));
  // 14 files -> only 10 shown, 4 more
  EXPECT_TRUE(rtk::str::contains(output, "+4 more files"));
}

}  // namespace
