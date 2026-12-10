// Tests for cmds/git/gh_cmd.cpp, translated from the `#[cfg(test)] mod tests` of
// src/cmds/git/gh_cmd.rs. Inputs, assertions and assertion messages are the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>
#include <string_view>
#include <vector>

#include "cmds/git/gh_cmd.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/utils.hpp"

namespace {

using rtk::core::arg_tokenizer::assert_takes_value_table;
using rtk::core::arg_tokenizer::TakesValueRow;
using rtk::core::arg_tokenizer::TokenKind;
using rtk::core::arg_tokenizer::ValueSpec;
using rtk::core::utils::ok_confirmation;
using rtk::core::utils::truncate;

namespace gh = rtk::cmds::git::gh_cmd;
namespace detail = rtk::cmds::git::gh_cmd::detail;

/// `serde_json::json!`: the literal is written as JSON text and parsed, so a malformed one
/// fails loudly, as a `json!` macro error would.
rtk::json::Value json_of(std::string_view raw) {
  return rtk::json::from_str(raw).expect("valid JSON literal");
}

/// Rust's `Vec<String>` literals at the call sites below.
std::vector<std::string> args_of(std::initializer_list<std::string> items) {
  return std::vector<std::string>(items);
}

TEST(gh_cmd, test_grammars_match_their_tables) {
  {
    const TakesValueRow rows[] = {
        {TokenKind::Long, {"jq", "json", "repo", "template"}, detail::GH_VALUE},
        {TokenKind::Short, {"q", "R", "t"}, detail::GH_VALUE},
    };
    assert_takes_value_table(detail::VIEW_GRAMMAR, rows);
  }
  {
    const TakesValueRow rows[] = {
        {TokenKind::Long, {"interval", "jq", "json", "repo", "template"}, detail::GH_VALUE},
        {TokenKind::Short, {"i", "q", "R", "t"}, detail::GH_VALUE},
    };
    assert_takes_value_table(detail::PR_CHECKS_GRAMMAR, rows);
  }
  {
    const TakesValueRow rows[] = {
        {TokenKind::Long, {"attempt", "job", "jq", "json", "repo", "template"}, detail::GH_VALUE},
        {TokenKind::Short, {"a", "j", "q", "R", "t"}, detail::GH_VALUE},
    };
    assert_takes_value_table(detail::RUN_VIEW_GRAMMAR, rows);
  }
  {
    const TakesValueRow rows[] = {
        {TokenKind::Long, {"attach", "body", "body-file", "repo"}, detail::GH_VALUE},
        {TokenKind::Short, {"b", "F", "R"}, detail::GH_VALUE},
    };
    assert_takes_value_table(detail::PR_COMMENT_GRAMMAR, rows);
  }
  {
    const TakesValueRow rows[] = {
        {TokenKind::Long,
         {"add-assignee", "add-label", "add-project", "add-reviewer", "attach", "base", "body",
          "body-file", "milestone", "remove-assignee", "remove-label", "remove-project",
          "remove-reviewer", "repo", "title"},
         detail::GH_VALUE},
        {TokenKind::Short, {"B", "b", "F", "m", "R", "t"}, detail::GH_VALUE},
    };
    assert_takes_value_table(detail::PR_EDIT_GRAMMAR, rows);
  }
}

TEST(gh_cmd, test_truncate) {
  EXPECT_EQ(truncate("short", 10), "short");
  EXPECT_EQ(truncate("this is a very long string", 15), "this is a ve...");
}

TEST(gh_cmd, test_truncate_multibyte_utf8) {
  // Emoji: 🚀 = 4 bytes, 1 char
  EXPECT_EQ(truncate("🚀🎉🔥abc", 6), "🚀🎉🔥abc");  // 6 chars, fits
  EXPECT_EQ(truncate("🚀🎉🔥abcdef", 8), "🚀🎉🔥ab...");  // 10 chars > 8
  // Edge case: all multibyte
  EXPECT_EQ(truncate("🚀🎉🔥🌟🎯", 5), "🚀🎉🔥🌟🎯");  // exact fit
  EXPECT_EQ(truncate("🚀🎉🔥🌟🎯x", 5), "🚀🎉...");  // 6 chars > 5
}

TEST(gh_cmd, test_truncate_empty_and_short) {
  EXPECT_EQ(truncate("", 10), "");
  EXPECT_EQ(truncate("ab", 10), "ab");
  EXPECT_EQ(truncate("abc", 3), "abc");  // exact fit
}

TEST(gh_cmd, test_ok_confirmation_pr_create) {
  const std::string result = ok_confirmation("created", "#42 https://github.com/foo/bar/pull/42");
  EXPECT_TRUE(result.find("ok created") != std::string::npos);
  EXPECT_TRUE(result.find("#42") != std::string::npos);
}

TEST(gh_cmd, test_ok_confirmation_pr_merge) {
  const std::string result = ok_confirmation("merged", "#42");
  EXPECT_EQ(result, "ok merged #42");
}

TEST(gh_cmd, test_ok_confirmation_pr_comment) {
  const std::string result = ok_confirmation("commented", "#42");
  EXPECT_EQ(result, "ok commented #42");
}

TEST(gh_cmd, test_ok_confirmation_pr_edit) {
  const std::string result = ok_confirmation("edited", "#42");
  EXPECT_EQ(result, "ok edited #42");
}

TEST(gh_cmd, test_has_json_flag_present) {
  EXPECT_TRUE(detail::has_json_flag({"view", "--json", "number,url"}));
}

TEST(gh_cmd, test_has_json_flag_absent) {
  EXPECT_FALSE(detail::has_json_flag({"view", "42"}));
}

TEST(gh_cmd, test_split_identifier_simple) {
  const std::vector<std::string> args = {"123"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("123"));
  EXPECT_TRUE(extra.empty());
}

TEST(gh_cmd, test_split_identifier_with_repo_flag_after) {
  // gh issue view 185 -R rtk-ai/rtk
  const std::vector<std::string> args = {"185", "-R", "rtk-ai/rtk"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("185"));
  EXPECT_EQ(extra, args_of({"-R", "rtk-ai/rtk"}));
}

TEST(gh_cmd, test_split_identifier_with_repo_flag_before) {
  // gh issue view -R rtk-ai/rtk 185
  const std::vector<std::string> args = {"-R", "rtk-ai/rtk", "185"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("185"));
  EXPECT_EQ(extra, args_of({"-R", "rtk-ai/rtk"}));
}

TEST(gh_cmd, test_split_identifier_with_long_repo_flag) {
  const std::vector<std::string> args = {"42", "--repo", "owner/repo"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("42"));
  EXPECT_EQ(extra, args_of({"--repo", "owner/repo"}));
}

// --- format_pr_checks tests ---

TEST(gh_cmd, test_format_pr_checks_counts_each_watch_snapshot_once) {
  const std::string output =
      "Analyze (actions)\tpass\t42s\thttps://example.com/actions\n"
      "Analyze (rust)\tpass\t2m\thttps://example.com/rust\n"
      "Analyze (actions)\tpass\t42s\thttps://example.com/actions\n"
      "Analyze (rust)\tpass\t2m\thttps://example.com/rust\n";

  const std::string result = detail::format_pr_checks(output);

  EXPECT_TRUE(result.find("Passed: 2") != std::string::npos);
  EXPECT_FALSE(result.find("Passed: 4") != std::string::npos);
}

TEST(gh_cmd, test_format_pr_checks_uses_final_status_for_each_check) {
  const std::string output =
      "Lint\tpending\t0\thttps://example.com/lint\n"
      "Unit tests\tfail\t1m\thttps://example.com/unit\n"
      "Lint\tpass\t30s\thttps://example.com/lint\n"
      "Unit tests\tfail\t1m\thttps://example.com/unit\n";

  const std::string result = detail::format_pr_checks(output);

  EXPECT_TRUE(result.find("Passed: 1") != std::string::npos);
  EXPECT_TRUE(result.find("Failed: 1") != std::string::npos);
  EXPECT_FALSE(result.find("Pending:") != std::string::npos);
  EXPECT_TRUE(result.find("Unit tests\tfail") != std::string::npos);
}

TEST(gh_cmd, test_format_pr_checks_keeps_same_name_checks_with_different_links) {
  const std::string output =
      "build\tpass\t1m\thttps://example.com/workflow-a\n"
      "build\tfail\t1m\thttps://example.com/workflow-b\n";

  const std::string result = detail::format_pr_checks(output);

  EXPECT_TRUE(result.find("Passed: 1") != std::string::npos);
  EXPECT_TRUE(result.find("Failed: 1") != std::string::npos);
}

/// Rows exactly as `gh` prints them when stdout is a pipe: five tab-separated
/// fields, the fifth (the description) usually empty. Captured from
/// `gh pr checks --watch` against a run that was still going, so the pending
/// rows here are the shape a real transition arrives in.
TEST(gh_cmd, test_format_pr_checks_handles_real_gh_row_shape) {
  const std::string output =
      "test (macos-latest)\tpending\t0\thttps://example.com/job/1\t\n"
      "clippy\tpass\t28s\thttps://example.com/job/2\t\n"
      "license/cla\tpass\t0\thttps://cla.example.com/pr/1\tContributor License Agreement is signed.\n"
      "test (macos-latest)\tpass\t3m1s\thttps://example.com/job/1\t\n"
      "clippy\tpass\t28s\thttps://example.com/job/2\t\n"
      "license/cla\tpass\t0\thttps://cla.example.com/pr/1\tContributor License Agreement is signed.\n";

  const std::string result = detail::format_pr_checks(output);

  EXPECT_TRUE(result.find("Passed: 3") != std::string::npos) << "got:\n" << result;
  EXPECT_FALSE(result.find("Pending:") != std::string::npos) << "got:\n" << result;
}

TEST(gh_cmd, test_split_identifier_empty) {
  const std::vector<std::string> args;
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_FALSE(id.has_value());
  EXPECT_TRUE(extra.empty());
}

TEST(gh_cmd, test_split_identifier_only_flags) {
  // Regression: `gh pr view -R rtk-ai/rtk` previously triggered "PR number required".
  const std::vector<std::string> args = {"-R", "rtk-ai/rtk"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_FALSE(id.has_value());
  EXPECT_EQ(extra, args_of({"-R", "rtk-ai/rtk"}));
}

TEST(gh_cmd, test_split_identifier_with_web_flag) {
  const std::vector<std::string> args = {"123", "--web"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("123"));
  EXPECT_EQ(extra, args_of({"--web"}));
}

TEST(gh_cmd, test_run_view_passthrough_log_failed) {
  EXPECT_TRUE(detail::should_passthrough_run_view({"--log-failed"}));
}

TEST(gh_cmd, test_run_view_passthrough_log) {
  EXPECT_TRUE(detail::should_passthrough_run_view({"--log"}));
}

TEST(gh_cmd, test_run_view_passthrough_json) {
  EXPECT_TRUE(detail::should_passthrough_run_view({"--json", "jobs"}));
}

TEST(gh_cmd, test_run_view_no_passthrough_empty) {
  EXPECT_FALSE(detail::should_passthrough_run_view({}));
}

TEST(gh_cmd, test_format_run_view_with_id) {
  const std::string output = detail::format_run_view("", "12345");
  EXPECT_EQ(output.rfind("Workflow Run #12345\n", 0), 0u);
}

TEST(gh_cmd, test_format_run_view_without_id) {
  // `gh run view` with no arg opens an interactive picker — the captured run id
  // is empty, so the header must not render an empty `#`.
  const std::string output = detail::format_run_view("", "");
  EXPECT_EQ(output.rfind("Workflow Run\n", 0), 0u);
  EXPECT_FALSE(output.find("#\n") != std::string::npos);
}

TEST(gh_cmd, test_run_view_no_passthrough_other_flags) {
  EXPECT_FALSE(detail::should_passthrough_run_view({"--web"}));
}

TEST(gh_cmd, test_split_identifier_with_job_flag_after) {
  // gh run view 12345 --job 67890
  const std::vector<std::string> args = {"12345", "--job", "67890"};
  const auto [id, extra] = detail::split_identifier(args, detail::RUN_VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("12345"));
  EXPECT_EQ(extra, args_of({"--job", "67890"}));
}

TEST(gh_cmd, test_split_identifier_with_job_flag_before) {
  // gh run view --job 67890 12345
  const std::vector<std::string> args = {"--job", "67890", "12345"};
  const auto [id, extra] = detail::split_identifier(args, detail::RUN_VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("12345"));
  EXPECT_EQ(extra, args_of({"--job", "67890"}));
}

TEST(gh_cmd, test_split_identifier_with_job_and_log_failed) {
  // gh run view --log-failed --job 67890 12345
  const std::vector<std::string> args = {"--log-failed", "--job", "67890", "12345"};
  const auto [id, extra] = detail::split_identifier(args, detail::RUN_VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("12345"));
  EXPECT_EQ(extra, args_of({"--log-failed", "--job", "67890"}));
}

TEST(gh_cmd, test_split_identifier_with_attempt_flag) {
  // gh run view 12345 --attempt 3
  const std::vector<std::string> args = {"12345", "--attempt", "3"};
  const auto [id, extra] = detail::split_identifier(args, detail::RUN_VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("12345"));
  EXPECT_EQ(extra, args_of({"--attempt", "3"}));
}

// --- regressions: a flag's value is never the identifier ---

TEST(gh_cmd, test_pr_checks_interval_value_is_not_the_pr_number) {
  // gh pr checks -i 30 / --interval 30
  for (const std::string flag : {"-i", "--interval"}) {
    const std::vector<std::string> args = {flag, "30"};
    const auto [id, extra] = detail::split_identifier(args, detail::PR_CHECKS_GRAMMAR);
    EXPECT_FALSE(id.has_value()) << flag << " swallowed its value as the PR number";
    EXPECT_EQ(extra, args_of({flag, "30"}));
  }
}

TEST(gh_cmd, test_run_view_short_job_and_attempt_values_are_not_the_run_id) {
  // gh run view -j 12345 / -a 2
  for (const auto& [flag, value] : std::vector<std::pair<std::string, std::string>>{
           {"-j", "12345"}, {"-a", "2"}}) {
    const std::vector<std::string> args = {flag, value};
    const auto [id, extra] = detail::split_identifier(args, detail::RUN_VIEW_GRAMMAR);
    EXPECT_FALSE(id.has_value()) << flag << " swallowed its value as the run id";
    EXPECT_EQ(extra, args_of({flag, value}));
  }
}

TEST(gh_cmd, test_run_view_clustered_job_takes_the_next_arg) {
  // gh run view -vj 12345 — pflag lets a value-taking shorthand sit inside a cluster.
  const std::vector<std::string> args = {"-vj", "12345"};
  const auto [id, _] = detail::split_identifier(args, detail::RUN_VIEW_GRAMMAR);
  EXPECT_FALSE(id.has_value());
}

TEST(gh_cmd, test_pr_checks_inherits_the_json_flags) {
  // gh 2.46's `pr checks` had no JSON flags; 2.100's has all three.
  const std::vector<std::string> args = {"-q", ".[0].name"};
  const auto [id, _] = detail::split_identifier(args, detail::PR_CHECKS_GRAMMAR);
  EXPECT_FALSE(id.has_value());
}

TEST(gh_cmd, test_pr_action_attach_value_is_not_the_pr_number) {
  const std::vector<std::string> args = {"--attach", "shot.png#alt"};
  for (const auto* grammar : {&detail::PR_COMMENT_GRAMMAR, &detail::PR_EDIT_GRAMMAR}) {
    EXPECT_EQ(detail::action_target(args, *grammar), "");
  }
}

TEST(gh_cmd, test_view_identifier_past_double_dash) {
  // gh pr view -- 42 views PR 42: `--` ends flag parsing, not positional parsing.
  const std::vector<std::string> args = {"--", "42"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("42"));
  EXPECT_EQ(extra, args_of({"--"}));
}

TEST(gh_cmd, test_view_jq_expression_is_not_the_identifier) {
  // gh pr view -q .number
  const std::vector<std::string> args = {"-q", ".number"};
  const auto [id, _] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_FALSE(id.has_value());
}

TEST(gh_cmd, test_pr_edit_label_is_not_the_pr_number) {
  // gh pr edit --add-label bug previously confirmed "ok edited #bug".
  const std::vector<std::string> args = {"--add-label", "bug"};
  EXPECT_EQ(ok_confirmation("edited", detail::action_target(args, detail::PR_EDIT_GRAMMAR)),
            "ok edited");
}

TEST(gh_cmd, test_pr_edit_keeps_explicit_pr_number) {
  const std::vector<std::string> args = {"42", "--add-label", "bug"};
  EXPECT_EQ(ok_confirmation("edited", detail::action_target(args, detail::PR_EDIT_GRAMMAR)),
            "ok edited #42");
}

TEST(gh_cmd, test_pr_comment_body_is_not_the_pr_number) {
  // gh pr comment -b "hello" previously confirmed "ok commented #hello".
  const std::vector<std::string> args = {"-b", "hello"};
  EXPECT_EQ(ok_confirmation("commented", detail::action_target(args, detail::PR_COMMENT_GRAMMAR)),
            "ok commented");
}

// --- should_passthrough_pr_view tests ---

TEST(gh_cmd, test_should_passthrough_pr_view_json) {
  EXPECT_TRUE(detail::should_passthrough_pr_view({"--json", "body,comments"}));
}

TEST(gh_cmd, test_should_passthrough_pr_view_jq) {
  EXPECT_TRUE(detail::should_passthrough_pr_view({"--jq", ".body"}));
}

TEST(gh_cmd, test_should_passthrough_pr_view_web) {
  EXPECT_TRUE(detail::should_passthrough_pr_view({"--web"}));
}

TEST(gh_cmd, test_should_passthrough_pr_view_default) {
  EXPECT_FALSE(detail::should_passthrough_pr_view({}));
}

TEST(gh_cmd, test_should_passthrough_pr_view_comments) {
  EXPECT_TRUE(detail::should_passthrough_pr_view({"--comments"}));
}

TEST(gh_cmd, test_should_passthrough_pr_status_help) {
  EXPECT_TRUE(detail::should_passthrough_pr_status({"--help"}));
  EXPECT_TRUE(detail::should_passthrough_pr_status({"-h"}));
}

TEST(gh_cmd, test_should_passthrough_pr_status_output_transform_flags) {
  EXPECT_TRUE(detail::should_passthrough_pr_status({"--web"}));
  EXPECT_TRUE(detail::should_passthrough_pr_status({"--jq", ".currentBranch"}));
  EXPECT_TRUE(detail::should_passthrough_pr_status({"--template", "{{.currentBranch.title}}"}));
}

TEST(gh_cmd, test_should_passthrough_pr_status_repo_flag_stays_filtered) {
  EXPECT_FALSE(detail::should_passthrough_pr_status({"-R", "owner/repo"}));
}

TEST(gh_cmd, test_pr_status_json_fields_excludes_current_branch) {
  const std::string_view fields = detail::pr_status_json_fields();
  EXPECT_EQ(fields.find("currentBranch"), std::string_view::npos);
  EXPECT_TRUE(fields.find("number") != std::string_view::npos);
  EXPECT_TRUE(fields.find("title") != std::string_view::npos);
  EXPECT_TRUE(fields.find("reviewDecision") != std::string_view::npos);
  EXPECT_TRUE(fields.find("statusCheckRollup") != std::string_view::npos);
}

TEST(gh_cmd, test_format_pr_status_includes_current_branch_summary) {
  const rtk::json::Value json = json_of(R"({
            "currentBranch": {
                "number": 934,
                "title": "fix wrappers for standardization and exit codes",
                "reviewDecision": "CHANGES_REQUESTED",
                "statusCheckRollup": [
                    {"conclusion": "SUCCESS"},
                    {"state": "SUCCESS"},
                    {"conclusion": "FAILURE"}
                ]
            },
            "createdBy": []
        })");

  const std::string result = detail::format_pr_status(json);
  EXPECT_TRUE(result.find("Current Branch") != std::string::npos);
  EXPECT_TRUE(result.find("#934") != std::string::npos);
  EXPECT_TRUE(result.find("CHANGES_REQUESTED") != std::string::npos);
  EXPECT_TRUE(result.find("checks 2/3") != std::string::npos);
  EXPECT_TRUE(result.find("fail 1") != std::string::npos);
}

// --- should_passthrough_issue_view tests ---

TEST(gh_cmd, test_should_passthrough_issue_view_comments) {
  EXPECT_TRUE(detail::should_passthrough_issue_view({"--comments"}));
}

TEST(gh_cmd, test_should_passthrough_issue_view_json) {
  EXPECT_TRUE(detail::should_passthrough_issue_view({"--json", "body,comments"}));
}

TEST(gh_cmd, test_should_passthrough_issue_view_jq) {
  EXPECT_TRUE(detail::should_passthrough_issue_view({"--jq", ".body"}));
}

TEST(gh_cmd, test_should_passthrough_issue_view_web) {
  EXPECT_TRUE(detail::should_passthrough_issue_view({"--web"}));
}

TEST(gh_cmd, test_should_passthrough_issue_view_default) {
  EXPECT_FALSE(detail::should_passthrough_issue_view({}));
}

// --- has_non_diff_format_flag tests ---

TEST(gh_cmd, test_non_diff_format_flag_name_only) {
  EXPECT_TRUE(detail::has_non_diff_format_flag({"--name-only"}));
}

TEST(gh_cmd, test_non_diff_format_flag_stat) {
  EXPECT_TRUE(detail::has_non_diff_format_flag({"--stat"}));
}

TEST(gh_cmd, test_non_diff_format_flag_name_status) {
  EXPECT_TRUE(detail::has_non_diff_format_flag({"--name-status"}));
}

TEST(gh_cmd, test_non_diff_format_flag_numstat) {
  EXPECT_TRUE(detail::has_non_diff_format_flag({"--numstat"}));
}

TEST(gh_cmd, test_non_diff_format_flag_shortstat) {
  EXPECT_TRUE(detail::has_non_diff_format_flag({"--shortstat"}));
}

TEST(gh_cmd, test_has_non_diff_format_flag_patch) {
  // `--patch` yields an mbox, which compact_diff has no business parsing.
  EXPECT_TRUE(detail::has_non_diff_format_flag({"--patch"}));
}

TEST(gh_cmd, test_non_diff_format_flag_absent) {
  EXPECT_FALSE(detail::has_non_diff_format_flag({}));
}

TEST(gh_cmd, test_non_diff_format_flag_regular_args) {
  EXPECT_FALSE(detail::has_non_diff_format_flag({"123", "--color=always"}));
}

// --- filter_markdown_body tests ---

TEST(gh_cmd, test_filter_markdown_body_html_comment_single_line) {
  const std::string input = "Hello\n<!-- this is a comment -->\nWorld";
  const std::string result = detail::filter_markdown_body(input);
  EXPECT_FALSE(result.find("<!--") != std::string::npos);
  EXPECT_TRUE(result.find("Hello") != std::string::npos);
  EXPECT_TRUE(result.find("World") != std::string::npos);
}

TEST(gh_cmd, test_filter_markdown_body_html_comment_multiline) {
  const std::string input = "Before\n<!--\nmultiline\ncomment\n-->\nAfter";
  const std::string result = detail::filter_markdown_body(input);
  EXPECT_FALSE(result.find("<!--") != std::string::npos);
  EXPECT_FALSE(result.find("multiline") != std::string::npos);
  EXPECT_TRUE(result.find("Before") != std::string::npos);
  EXPECT_TRUE(result.find("After") != std::string::npos);
}

TEST(gh_cmd, test_filter_markdown_body_badge_lines) {
  const std::string input =
      "# Title\n[![CI](https://img.shields.io/badge.svg)](https://github.com/actions)\nSome text";
  const std::string result = detail::filter_markdown_body(input);
  EXPECT_FALSE(result.find("shields.io") != std::string::npos);
  EXPECT_TRUE(result.find("# Title") != std::string::npos);
  EXPECT_TRUE(result.find("Some text") != std::string::npos);
}

TEST(gh_cmd, test_filter_markdown_body_image_only_lines) {
  const std::string input = "# Title\n![screenshot](https://example.com/img.png)\nSome text";
  const std::string result = detail::filter_markdown_body(input);
  EXPECT_FALSE(result.find("![screenshot]") != std::string::npos);
  EXPECT_TRUE(result.find("# Title") != std::string::npos);
  EXPECT_TRUE(result.find("Some text") != std::string::npos);
}

TEST(gh_cmd, test_filter_markdown_body_horizontal_rules) {
  const std::string input = "Section 1\n---\nSection 2\n***\nSection 3\n___\nEnd";
  const std::string result = detail::filter_markdown_body(input);
  EXPECT_FALSE(result.find("---") != std::string::npos);
  EXPECT_FALSE(result.find("***") != std::string::npos);
  EXPECT_FALSE(result.find("___") != std::string::npos);
  EXPECT_TRUE(result.find("Section 1") != std::string::npos);
  EXPECT_TRUE(result.find("Section 2") != std::string::npos);
  EXPECT_TRUE(result.find("Section 3") != std::string::npos);
}

TEST(gh_cmd, test_filter_markdown_body_blank_lines_collapse) {
  const std::string input = "Line 1\n\n\n\n\nLine 2";
  const std::string result = detail::filter_markdown_body(input);
  // Should collapse to at most one blank line (2 newlines)
  EXPECT_FALSE(result.find("\n\n\n") != std::string::npos);
  EXPECT_TRUE(result.find("Line 1") != std::string::npos);
  EXPECT_TRUE(result.find("Line 2") != std::string::npos);
}

TEST(gh_cmd, test_filter_markdown_body_code_block_preserved) {
  const std::string input =
      "Text before\n```python\n<!-- not a comment -->\n![not an image](url)\n---\n```\nText after";
  const std::string result = detail::filter_markdown_body(input);
  // Content inside code block should be preserved
  EXPECT_TRUE(result.find("<!-- not a comment -->") != std::string::npos);
  EXPECT_TRUE(result.find("![not an image](url)") != std::string::npos);
  EXPECT_TRUE(result.find("---") != std::string::npos);
  EXPECT_TRUE(result.find("Text before") != std::string::npos);
  EXPECT_TRUE(result.find("Text after") != std::string::npos);
}

TEST(gh_cmd, test_filter_markdown_body_empty) {
  EXPECT_EQ(detail::filter_markdown_body(""), "");
}

TEST(gh_cmd, test_filter_markdown_body_meaningful_content_preserved) {
  const std::string input =
      "## Summary\n- Item 1\n- Item 2\n\n[Link](https://example.com)\n\n| Col1 | Col2 |\n| --- | "
      "--- |\n| a | b |";
  const std::string result = detail::filter_markdown_body(input);
  EXPECT_TRUE(result.find("## Summary") != std::string::npos);
  EXPECT_TRUE(result.find("- Item 1") != std::string::npos);
  EXPECT_TRUE(result.find("- Item 2") != std::string::npos);
  EXPECT_TRUE(result.find("[Link](https://example.com)") != std::string::npos);
  EXPECT_TRUE(result.find("| Col1 | Col2 |") != std::string::npos);
}

TEST(gh_cmd, test_filter_markdown_body_token_savings) {
  // Realistic PR body with noise
  const std::string input = R"(<!-- This PR template is auto-generated -->
<!-- Please fill in the following sections -->

## Summary

Added smart markdown filtering for gh issue/pr view commands.

[![CI](https://img.shields.io/github/actions/workflow/status/rtk-ai/rtk/ci.yml)](https://github.com/rtk-ai/rtk/actions)
[![Coverage](https://img.shields.io/codecov/c/github/rtk-ai/rtk)](https://codecov.io/gh/rtk-ai/rtk)

![screenshot](https://user-images.githubusercontent.com/123/screenshot.png)

---

## Changes

- Filter HTML comments
- Filter badge lines
- Filter image-only lines
- Collapse blank lines

***

## Test Plan

- [x] Unit tests added
- [x] Snapshot tests pass
- [ ] Manual testing

___

<!-- Do not edit below this line -->
<!-- Auto-generated footer -->)";

  const std::string result = detail::filter_markdown_body(input);

  const auto count_tokens = [](std::string_view text) { return rtk::str::split_whitespace(text).size(); };

  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(result);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);

  EXPECT_TRUE(savings >= 30.0)
      << fmt::format("Expected ≥30% savings, got {:.1f}% (input: {} tokens, output: {} tokens)",
                     savings, input_tokens, output_tokens);

  // Verify meaningful content preserved
  EXPECT_TRUE(result.find("## Summary") != std::string::npos);
  EXPECT_TRUE(result.find("## Changes") != std::string::npos);
  EXPECT_TRUE(result.find("## Test Plan") != std::string::npos);
  EXPECT_TRUE(result.find("Filter HTML comments") != std::string::npos);
}

TEST(gh_cmd, test_format_pr_view_body_badges_only_shows_fallback_note) {
  // PR body that filter_markdown_body would strip entirely:
  // HTML comments, badge links, image-only lines, horizontal rules.
  const std::string body =
      "<!-- Auto-generated by bot -->\n"
      "[![CI](https://shields.io/badge.svg)](https://ci.example.com)\n"
      "![screenshot](https://example.com/img.png)\n"
      "---\n";
  const rtk::json::Value json = json_of(R"({
            "number": 42,
            "title": "Test PR",
            "state": "OPEN",
            "author": { "login": "octocat" },
            "url": "https://github.com/foo/bar/pull/42",
            "mergeable": "MERGEABLE",
            "body": ""
        })");
  rtk::json::Value with_body = json;
  with_body["body"] = body;
  const std::string out = detail::format_pr_view(with_body);
  EXPECT_TRUE(out.find("(body contained only badges/images/comments)") != std::string::npos)
      << "expected fallback note when body filters to empty, got:\n" << out;
}

TEST(gh_cmd, test_format_pr_view_body_with_content_no_fallback_note) {
  // Sanity check: real content should NOT trigger the fallback note.
  const rtk::json::Value json = json_of(R"({
            "number": 42,
            "title": "Test PR",
            "state": "OPEN",
            "author": { "login": "octocat" },
            "url": "https://github.com/foo/bar/pull/42",
            "mergeable": "MERGEABLE",
            "body": "## Summary\nFix the thing.\n"
        })");
  const std::string out = detail::format_pr_view(json);
  EXPECT_FALSE(out.find("(body contained only badges/images/comments)") != std::string::npos)
      << "fallback note should not fire when body has real content, got:\n" << out;
  EXPECT_TRUE(out.find("## Summary") != std::string::npos);
  EXPECT_TRUE(out.find("Fix the thing.") != std::string::npos);
}

TEST(gh_cmd, test_format_pr_view_empty_body_no_fallback_note) {
  // Empty body should not trigger the note either (nothing to flag).
  const rtk::json::Value json = json_of(R"({
            "number": 42,
            "title": "Test PR",
            "state": "OPEN",
            "author": { "login": "octocat" },
            "url": "https://github.com/foo/bar/pull/42",
            "mergeable": "MERGEABLE",
            "body": ""
        })");
  const std::string out = detail::format_pr_view(json);
  EXPECT_FALSE(out.find("(body contained only badges/images/comments)") != std::string::npos);
}

TEST(gh_cmd, test_format_issue_view_body_badges_only_shows_fallback_note) {
  const std::string body =
      "<!-- Auto-generated -->\n"
      "[![status](https://shields.io/s.svg)](https://example.com)\n";
  const rtk::json::Value json = json_of(R"({
            "number": 99,
            "title": "Test Issue",
            "state": "OPEN",
            "author": { "login": "octocat" },
            "url": "https://github.com/foo/bar/issues/99",
            "body": ""
        })");
  rtk::json::Value with_body = json;
  with_body["body"] = body;
  const std::string out = detail::format_issue_view(with_body);
  EXPECT_TRUE(out.find("(body contained only badges/images/comments)") != std::string::npos)
      << "expected fallback note when issue body filters to empty, got:\n" << out;
}

}  // namespace
