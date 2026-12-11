// Tests for cmds/ruby/rubocop_cmd.cpp, translated from the `#[cfg(test)] mod tests`
// of src/cmds/ruby/rubocop_cmd.rs. Inputs, assertions and assertion messages are
// the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>
#include <string_view>
#include <vector>

#include "cmds/ruby/rubocop_cmd.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"

namespace {

using rtk::cmds::ruby::rubocop_cmd::detail::compact_ruby_path;
using rtk::cmds::ruby::rubocop_cmd::detail::filter_rubocop_json;
using rtk::cmds::ruby::rubocop_cmd::detail::filter_rubocop_text;
using rtk::cmds::ruby::rubocop_cmd::detail::severity_rank;

std::string_view no_offenses_json() {
  return R"({
          "metadata": {"rubocop_version": "1.60.0"},
          "files": [],
          "summary": {
            "offense_count": 0,
            "target_file_count": 0,
            "inspected_file_count": 15
          }
        })";
}

std::string_view with_offenses_json() {
  return R"({
          "metadata": {"rubocop_version": "1.60.0"},
          "files": [
            {
              "path": "app/models/user.rb",
              "offenses": [
                {
                  "severity": "convention",
                  "message": "Trailing whitespace detected.",
                  "cop_name": "Layout/TrailingWhitespace",
                  "correctable": true,
                  "location": {"start_line": 10, "start_column": 5, "last_line": 10, "last_column": 8, "length": 3, "line": 10, "column": 5}
                },
                {
                  "severity": "convention",
                  "message": "Missing frozen string literal comment.",
                  "cop_name": "Style/FrozenStringLiteralComment",
                  "correctable": true,
                  "location": {"start_line": 1, "start_column": 1, "last_line": 1, "last_column": 1, "length": 1, "line": 1, "column": 1}
                },
                {
                  "severity": "warning",
                  "message": "Useless assignment to variable - `x`.",
                  "cop_name": "Lint/UselessAssignment",
                  "correctable": false,
                  "location": {"start_line": 25, "start_column": 5, "last_line": 25, "last_column": 6, "length": 1, "line": 25, "column": 5}
                }
              ]
            },
            {
              "path": "app/controllers/users_controller.rb",
              "offenses": [
                {
                  "severity": "convention",
                  "message": "Trailing whitespace detected.",
                  "cop_name": "Layout/TrailingWhitespace",
                  "correctable": true,
                  "location": {"start_line": 5, "start_column": 20, "last_line": 5, "last_column": 22, "length": 2, "line": 5, "column": 20}
                },
                {
                  "severity": "error",
                  "message": "Syntax error, unexpected end-of-input.",
                  "cop_name": "Lint/Syntax",
                  "correctable": false,
                  "location": {"start_line": 30, "start_column": 1, "last_line": 30, "last_column": 1, "length": 1, "line": 30, "column": 1}
                }
              ]
            }
          ],
          "summary": {
            "offense_count": 5,
            "target_file_count": 2,
            "inspected_file_count": 20
          }
        })";
}

}  // namespace

TEST(rubocop_cmd, test_filter_rubocop_no_offenses) {
  const std::string result = filter_rubocop_json(no_offenses_json());
  EXPECT_EQ(result, "ok ✓ rubocop (15 files)");
}

TEST(rubocop_cmd, test_filter_rubocop_with_offenses_per_file) {
  const std::string result = filter_rubocop_json(with_offenses_json());
  // Should show per-file offenses
  EXPECT_TRUE(rtk::str::contains(result, "5 offenses (20 files)"));
  // controllers file has error severity, should appear first
  EXPECT_TRUE(rtk::str::contains(result, "app/controllers/users_controller.rb"));
  EXPECT_TRUE(rtk::str::contains(result, "app/models/user.rb"));
  // Per-file offense format: :line CopName — message
  EXPECT_TRUE(rtk::str::contains(result, ":30 Lint/Syntax — Syntax error"));
  EXPECT_TRUE(rtk::str::contains(result, ":10 Layout/TrailingWhitespace — Trailing whitespace"));
  EXPECT_TRUE(rtk::str::contains(result, ":25 Lint/UselessAssignment — Useless assignment"));
}

TEST(rubocop_cmd, test_filter_rubocop_severity_ordering) {
  const std::string result = filter_rubocop_json(with_offenses_json());
  // File with error should come before file with only convention/warning
  const std::optional<size_t> ctrl_pos = rtk::str::find(result, "users_controller.rb");
  const std::optional<size_t> model_pos = rtk::str::find(result, "app/models/user.rb");
  ASSERT_TRUE(ctrl_pos.has_value());
  ASSERT_TRUE(model_pos.has_value());
  EXPECT_TRUE(*ctrl_pos < *model_pos) << "Error-file should appear before convention-file";

  // Within users_controller.rb, error should come before convention
  const std::optional<size_t> error_pos = rtk::str::find(result, ":30 Lint/Syntax");
  const std::optional<size_t> conv_pos = rtk::str::find(result, ":5 Layout/TrailingWhitespace");
  ASSERT_TRUE(error_pos.has_value());
  ASSERT_TRUE(conv_pos.has_value());
  EXPECT_TRUE(*error_pos < *conv_pos) << "Error offense should appear before convention";
}

TEST(rubocop_cmd, test_filter_rubocop_within_file_line_ordering) {
  const std::string result = filter_rubocop_json(with_offenses_json());
  // Within user.rb, warning (line 25) should come before conventions (line 1, 10)
  const std::optional<size_t> warning_pos = rtk::str::find(result, ":25 Lint/UselessAssignment");
  const std::optional<size_t> conv1_pos = rtk::str::find(result, ":1 Style/FrozenStringLiteralComment");
  ASSERT_TRUE(warning_pos.has_value());
  ASSERT_TRUE(conv1_pos.has_value());
  EXPECT_TRUE(*warning_pos < *conv1_pos)
      << "Warning should come before convention within same file";
}

TEST(rubocop_cmd, test_filter_rubocop_correctable_hint) {
  const std::string result = filter_rubocop_json(with_offenses_json());
  EXPECT_TRUE(rtk::str::contains(result, "3 correctable"));
  EXPECT_TRUE(rtk::str::contains(result, "rubocop -A"));
}

TEST(rubocop_cmd, test_filter_rubocop_text_fallback) {
  const std::string_view text = R"(Inspecting 10 files
..........

10 files inspected, no offenses detected)";
  const std::string result = filter_rubocop_text(text);
  EXPECT_EQ(result, "ok ✓ rubocop (10 files)");
}

TEST(rubocop_cmd, test_filter_rubocop_text_autocorrect) {
  const std::string_view text = R"(Inspecting 15 files
...C..CC.......

15 files inspected, 3 offenses detected, 3 offenses autocorrected)";
  const std::string result = filter_rubocop_text(text);
  EXPECT_EQ(result, "ok ✓ rubocop -A (15 files, 3 autocorrected)");
}

TEST(rubocop_cmd, test_filter_rubocop_empty_output) {
  const std::string result = filter_rubocop_json("");
  EXPECT_EQ(result, "RuboCop: No output");
}

TEST(rubocop_cmd, test_filter_rubocop_invalid_json_falls_back) {
  const std::string_view garbage = "some ruby warning\n{broken json";
  const std::string result = filter_rubocop_json(garbage);
  EXPECT_TRUE(!result.empty()) << "should not panic on invalid JSON";
}

TEST(rubocop_cmd, test_compact_ruby_path) {
  EXPECT_EQ(compact_ruby_path("/home/user/project/app/models/user.rb"), "app/models/user.rb");
  EXPECT_EQ(compact_ruby_path("app/controllers/users_controller.rb"),
            "app/controllers/users_controller.rb");
  EXPECT_EQ(compact_ruby_path("/project/spec/models/user_spec.rb"), "spec/models/user_spec.rb");
  EXPECT_EQ(compact_ruby_path("lib/tasks/deploy.rake"), "lib/tasks/deploy.rake");
}

TEST(rubocop_cmd, test_filter_rubocop_caps_offenses_per_file) {
  // File with 7 offenses should show 5 + overflow
  const std::string_view json = R"({
          "metadata": {"rubocop_version": "1.60.0"},
          "files": [
            {
              "path": "app/models/big.rb",
              "offenses": [
                {"severity": "convention", "message": "msg1", "cop_name": "Cop/A", "correctable": false, "location": {"start_line": 1, "start_column": 1}},
                {"severity": "convention", "message": "msg2", "cop_name": "Cop/B", "correctable": false, "location": {"start_line": 2, "start_column": 1}},
                {"severity": "convention", "message": "msg3", "cop_name": "Cop/C", "correctable": false, "location": {"start_line": 3, "start_column": 1}},
                {"severity": "convention", "message": "msg4", "cop_name": "Cop/D", "correctable": false, "location": {"start_line": 4, "start_column": 1}},
                {"severity": "convention", "message": "msg5", "cop_name": "Cop/E", "correctable": false, "location": {"start_line": 5, "start_column": 1}},
                {"severity": "convention", "message": "msg6", "cop_name": "Cop/F", "correctable": false, "location": {"start_line": 6, "start_column": 1}},
                {"severity": "convention", "message": "msg7", "cop_name": "Cop/G", "correctable": false, "location": {"start_line": 7, "start_column": 1}}
              ]
            }
          ],
          "summary": {"offense_count": 7, "target_file_count": 1, "inspected_file_count": 5}
        })";
  const std::string result = filter_rubocop_json(json);
  EXPECT_TRUE(rtk::str::contains(result, ":5 Cop/E")) << "should show 5th offense";
  EXPECT_TRUE(!rtk::str::contains(result, ":6 Cop/F")) << "should not show 6th inline";
  EXPECT_TRUE(rtk::str::contains(result, "… +2 more")) << "should show overflow";
}

TEST(rubocop_cmd, test_filter_rubocop_text_bundler_error) {
  const std::string_view text = "Bundler::GemNotFound: Could not find gem 'rubocop' in any sources.";
  const std::string result = filter_rubocop_text(text);
  EXPECT_TRUE(rtk::str::starts_with(result, "RuboCop error:"))
      << "should detect Bundler error: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "GemNotFound"));
}

TEST(rubocop_cmd, test_filter_rubocop_text_load_error) {
  const std::string_view text =
      "/usr/lib/ruby/3.2.0/rubygems.rb:250: cannot load such file -- rubocop (LoadError)";
  const std::string result = filter_rubocop_text(text);
  EXPECT_TRUE(rtk::str::starts_with(result, "RuboCop error:"))
      << "should detect load error: " << result;
}

TEST(rubocop_cmd, test_filter_rubocop_text_with_offenses) {
  const std::string_view text = R"(Inspecting 5 files
..C..

5 files inspected, 1 offense detected)";
  const std::string result = filter_rubocop_text(text);
  EXPECT_EQ(result, "RuboCop: 5 files inspected, 1 offense detected");
}

TEST(rubocop_cmd, test_severity_rank) {
  EXPECT_TRUE(severity_rank("error") < severity_rank("warning"));
  EXPECT_TRUE(severity_rank("warning") < severity_rank("convention"));
  EXPECT_TRUE(severity_rank("fatal") < severity_rank("warning"));
}

TEST(rubocop_cmd, test_token_savings) {
  const std::string_view input = with_offenses_json();
  const std::string output = filter_rubocop_json(input);

  const size_t input_tokens = rtk::core::utils::count_tokens(input);
  const size_t output_tokens = rtk::core::utils::count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);

  EXPECT_TRUE(savings >= 60.0) << fmt::format(
      "RuboCop: expected ≥60% savings, got {:.1f}% (in={}, out={})", savings, input_tokens,
      output_tokens);
}

// ── ANSI handling test ──────────────────────────────────────────────────

TEST(rubocop_cmd, test_filter_rubocop_json_with_ansi_prefix) {
  // ANSI codes before JSON should trigger fallback, not panic
  const std::string_view input = "\x1b[33mWarning: something\x1b[0m\n{\"broken\": true}";
  const std::string result = filter_rubocop_json(input);
  EXPECT_TRUE(!result.empty()) << "should not panic on ANSI-prefixed JSON";
}

// ── 10-file cap test (Issue 12) ─────────────────────────────────────────

TEST(rubocop_cmd, test_filter_rubocop_caps_at_ten_files) {
  // Build JSON with 12 files, each having 1 offense
  std::vector<std::string> files_json;
  for (int i = 1; i <= 12; ++i) {
    files_json.push_back(fmt::format(
        R"({{"path": "app/models/model_{}.rb", "offenses": [{{"severity": "convention", "message": "msg{}", "cop_name": "Cop/X{}", "correctable": false, "location": {{"start_line": 1, "start_column": 1}}}}]}})",
        i, i, i));
  }
  const std::string json = fmt::format(
      R"({{"metadata": {{"rubocop_version": "1.60.0"}}, "files": [{}], "summary": {{"offense_count": 12, "target_file_count": 12, "inspected_file_count": 12}}}})",
      rtk::str::join(files_json, ","));
  const std::string result = filter_rubocop_json(json);
  EXPECT_TRUE(rtk::str::contains(result, "… +2 more files"))
      << "should show +2 more files overflow: " << result;
}
