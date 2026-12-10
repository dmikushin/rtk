// Tests for cmds/git/glab_cmd.cpp, translated from the `#[cfg(test)] mod tests` of
// src/cmds/git/glab_cmd.rs. Inputs, assertions and assertion messages are the Rust ones.
// `include_str!("../../../tests/fixtures/x")` is `rtk::test::fixture("tests/fixtures/x")`.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>
#include <string_view>
#include <vector>

#include "cmds/git/glab_cmd.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/utils.hpp"
#include "support/fixture.hpp"

namespace {

using rtk::core::arg_tokenizer::assert_takes_value_table;
using rtk::core::arg_tokenizer::TakesValueRow;
using rtk::core::arg_tokenizer::TokenKind;
using rtk::core::utils::ok_confirmation;

namespace glab = rtk::cmds::git::glab_cmd;
namespace detail = rtk::cmds::git::glab_cmd::detail;

rtk::json::Value parse_fixture(std::string_view raw) {
  return rtk::json::from_str(raw).expect("valid JSON fixture");
}

size_t count_tokens(std::string_view text) { return rtk::str::split_whitespace(text).size(); }

/// Rust's `Vec<String>` literals at the call sites below.
std::vector<std::string> args_of(std::initializer_list<std::string> items) {
  return std::vector<std::string>(items);
}

TEST(glab_cmd, test_state_icon_opened) { EXPECT_EQ(detail::state_icon("opened"), "[open]"); }

TEST(glab_cmd, test_state_icon_merged) { EXPECT_EQ(detail::state_icon("merged"), "[merged]"); }

TEST(glab_cmd, test_state_icon_closed) { EXPECT_EQ(detail::state_icon("closed"), "[closed]"); }

TEST(glab_cmd, test_pipeline_icon_success) {
  EXPECT_EQ(detail::pipeline_icon("success"), "[ok]");
}

TEST(glab_cmd, test_pipeline_icon_failed) { EXPECT_EQ(detail::pipeline_icon("failed"), "[fail]"); }

TEST(glab_cmd, test_pipeline_icon_running) {
  EXPECT_EQ(detail::pipeline_icon("running"), "[run]");
}

TEST(glab_cmd, test_extract_mr_number_from_url) {
  const std::string url = "https://gitlab.example.com/group/project/-/merge_requests/42";
  EXPECT_EQ(detail::extract_mr_number(url), std::optional<std::string>("42"));
}

TEST(glab_cmd, test_extract_mr_number_no_match) {
  EXPECT_EQ(detail::extract_mr_number("not a url"), std::nullopt);
}

TEST(glab_cmd, test_filter_markdown_body_empty) {
  EXPECT_EQ(detail::filter_markdown_body(""), "");
}

TEST(glab_cmd, test_filter_markdown_body_html_comments) {
  const std::string input = "Hello\n<!-- comment -->\nWorld";
  const std::string result = detail::filter_markdown_body(input);
  EXPECT_FALSE(result.find("<!--") != std::string::npos);
  EXPECT_TRUE(result.find("Hello") != std::string::npos);
  EXPECT_TRUE(result.find("World") != std::string::npos);
}

TEST(glab_cmd, test_filter_markdown_body_code_block_preserved) {
  const std::string input = "Text\n```\n<!-- not stripped -->\n```\nAfter";
  const std::string result = detail::filter_markdown_body(input);
  EXPECT_TRUE(result.find("<!-- not stripped -->") != std::string::npos);
  EXPECT_TRUE(result.find("Text") != std::string::npos);
  EXPECT_TRUE(result.find("After") != std::string::npos);
}

TEST(glab_cmd, test_filter_markdown_body_blank_lines_collapse) {
  const std::string input = "Line 1\n\n\n\n\nLine 2";
  const std::string result = detail::filter_markdown_body(input);
  EXPECT_FALSE(result.find("\n\n\n") != std::string::npos);
  EXPECT_TRUE(result.find("Line 1") != std::string::npos);
  EXPECT_TRUE(result.find("Line 2") != std::string::npos);
}

TEST(glab_cmd, test_filter_markdown_body_badges_removed) {
  const std::string input =
      "# Title\n[![CI](https://img.shields.io/badge.svg)](https://github.com/actions)\nText";
  const std::string result = detail::filter_markdown_body(input);
  EXPECT_FALSE(result.find("shields.io") != std::string::npos);
  EXPECT_TRUE(result.find("# Title") != std::string::npos);
  EXPECT_TRUE(result.find("Text") != std::string::npos);
}

TEST(glab_cmd, test_filter_markdown_body_meaningful_content_preserved) {
  const std::string input = "## Summary\n- Item 1\n- Item 2\n\n[Link](https://example.com)";
  const std::string result = detail::filter_markdown_body(input);
  EXPECT_TRUE(result.find("## Summary") != std::string::npos);
  EXPECT_TRUE(result.find("- Item 1") != std::string::npos);
  EXPECT_TRUE(result.find("[Link](https://example.com)") != std::string::npos);
}

TEST(glab_cmd, test_ok_confirmation_mr_create) {
  const std::string result =
      ok_confirmation("created", "!42 https://gitlab.example.com/-/merge_requests/42");
  EXPECT_TRUE(result.find("ok created") != std::string::npos);
  EXPECT_TRUE(result.find("!42") != std::string::npos);
}

TEST(glab_cmd, test_ok_confirmation_mr_merge) {
  const std::string result = ok_confirmation("merged", "!42");
  EXPECT_EQ(result, "ok merged !42");
}

TEST(glab_cmd, test_ok_confirmation_mr_approve) {
  const std::string result = ok_confirmation("approved", "!42");
  EXPECT_EQ(result, "ok approved !42");
}

TEST(glab_cmd, test_mr_list_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/glab_mr_list_raw.json");
  const std::string output = detail::format_mr_list(parse_fixture(input));
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_TRUE(savings >= 60.0)
      << fmt::format("MR list: expected >=60% savings, got {:.1f}% ({} -> {} tokens)", savings,
                     input_tokens, output_tokens);
}

TEST(glab_cmd, test_mr_list_format) {
  const std::string input = rtk::test::fixture("tests/fixtures/glab_mr_list_raw.json");
  const std::string output = detail::format_mr_list(parse_fixture(input));
  EXPECT_TRUE(output.find("Merge Requests") != std::string::npos);
  EXPECT_TRUE(output.find("!314") != std::string::npos);
  EXPECT_TRUE(output.find("[open]") != std::string::npos);    // opened
  EXPECT_TRUE(output.find("[merged]") != std::string::npos);  // merged
  EXPECT_TRUE(output.find("[closed]") != std::string::npos);  // closed
}

TEST(glab_cmd, test_issue_list_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/glab_issue_list_raw.json");
  const std::string output = detail::format_issue_list(parse_fixture(input));
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_TRUE(savings >= 60.0)
      << fmt::format("Issue list: expected >=60% savings, got {:.1f}% ({} -> {} tokens)", savings,
                     input_tokens, output_tokens);
}

TEST(glab_cmd, test_issue_list_format) {
  const std::string input = rtk::test::fixture("tests/fixtures/glab_issue_list_raw.json");
  const std::string output = detail::format_issue_list(parse_fixture(input));
  EXPECT_TRUE(output.find("Issues") != std::string::npos);
  EXPECT_TRUE(output.find("#156") != std::string::npos);
  EXPECT_TRUE(output.find("[open]") != std::string::npos);    // opened
  EXPECT_TRUE(output.find("[closed]") != std::string::npos);  // closed
}

TEST(glab_cmd, test_format_mr_list_non_array_returns_empty) {
  // Non-array JSON (e.g. error object) returns empty — run_glab_json then
  // falls back to raw stdout through its JSON parse branch.
  const std::string output = detail::format_mr_list(rtk::json::Value(rtk::json::Value::object()));
  EXPECT_TRUE(output.empty());
}

TEST(glab_cmd, test_format_issue_list_non_array_returns_empty) {
  const std::string output = detail::format_issue_list(rtk::json::Value(rtk::json::Value::object()));
  EXPECT_TRUE(output.empty());
}

TEST(glab_cmd, test_grammars_match_their_tables) {
  {
    const TakesValueRow rows[] = {
        {TokenKind::Long, {"group", "jq", "output", "page", "per-page", "repo"}, detail::GLAB_VALUE},
        {TokenKind::Short, {"F", "g", "P", "p", "R"}, detail::GLAB_VALUE},
    };
    assert_takes_value_table(detail::VIEW_GRAMMAR, rows);
  }
  {
    const TakesValueRow rows[] = {
        {TokenKind::Long, {"group", "message", "repo", "sha", "squash-message"}, detail::GLAB_VALUE},
        {TokenKind::Short, {"g", "m", "R"}, detail::GLAB_VALUE},
    };
    assert_takes_value_table(detail::MR_MERGE_GRAMMAR, rows);
  }
  {
    const TakesValueRow rows[] = {
        {TokenKind::Long, {"group", "repo", "sha"}, detail::GLAB_VALUE},
        {TokenKind::Short, {"g", "R", "s"}, detail::GLAB_VALUE},
    };
    assert_takes_value_table(detail::MR_APPROVE_GRAMMAR, rows);
  }
  {
    const TakesValueRow rows[] = {
        {TokenKind::Long, {"group", "message", "repo"}, detail::GLAB_VALUE},
        {TokenKind::Short, {"g", "m", "R"}, detail::GLAB_VALUE},
    };
    assert_takes_value_table(detail::MR_NOTE_GRAMMAR, rows);
  }
  {
    const TakesValueRow rows[] = {
        {TokenKind::Long,
         {"assignee", "attach", "description", "description-file", "group", "label", "milestone",
          "repo", "reviewer", "target-branch", "title", "unlabel"},
         detail::GLAB_VALUE},
        {TokenKind::Short, {"a", "d", "g", "l", "m", "R", "t", "u"}, detail::GLAB_VALUE},
    };
    assert_takes_value_table(detail::MR_UPDATE_GRAMMAR, rows);
  }
}

TEST(glab_cmd, test_split_identifier_simple) {
  const std::vector<std::string> args = {"42"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("42"));
  EXPECT_TRUE(extra.empty());
}

TEST(glab_cmd, test_split_identifier_with_repo_flag_before) {
  // glab mr view -R group/project 42
  const std::vector<std::string> args = {"-R", "group/project", "42"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("42"));
  EXPECT_EQ(extra, args_of({"-R", "group/project"}));
}

TEST(glab_cmd, test_split_identifier_with_repo_flag_after) {
  // glab mr view 42 -R group/project
  const std::vector<std::string> args = {"42", "-R", "group/project"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("42"));
  EXPECT_EQ(extra, args_of({"-R", "group/project"}));
}

TEST(glab_cmd, test_split_identifier_with_group_flag) {
  const std::vector<std::string> args = {"-g", "mygroup", "7"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("7"));
  EXPECT_EQ(extra, args_of({"-g", "mygroup"}));
}

TEST(glab_cmd, test_split_identifier_empty_yields_no_id) {
  // `glab mr view` (no args) must surface as (None, []) so the caller
  // hands the request to glab, which resolves the current branch's MR.
  const std::vector<std::string> args;
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_FALSE(id.has_value());
  EXPECT_TRUE(extra.empty());
}

TEST(glab_cmd, test_split_identifier_only_flags_preserves_flags) {
  // Regression: `glab mr view -R group/project` previously triggered
  // "MR number required". Now flags must round-trip into `extra`.
  const std::vector<std::string> args = {"-R", "group/project"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_FALSE(id.has_value());
  EXPECT_EQ(extra, args_of({"-R", "group/project"}));
}

// ── regressions: a flag's value is never the identifier ─────────────

TEST(glab_cmd, test_view_pagination_values_are_not_the_identifier) {
  for (const std::string flag : {"-p", "--page", "-P", "--per-page"}) {
    const std::vector<std::string> args = {flag, "2"};
    const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
    EXPECT_FALSE(id.has_value()) << flag << " swallowed its value as the id";
    EXPECT_EQ(extra, args_of({flag, "2"}));
  }
}

TEST(glab_cmd, test_view_jq_expression_is_not_the_identifier) {
  const std::vector<std::string> args = {"--jq", ".iid"};
  const auto [id, _] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_FALSE(id.has_value());
}

TEST(glab_cmd, test_view_identifier_past_double_dash) {
  // `glab mr view -- 42` views MR 42: `--` ends flag parsing, not positional parsing.
  const std::vector<std::string> args = {"--", "42"};
  const auto [id, extra] = detail::split_identifier(args, detail::VIEW_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("42"));
  EXPECT_EQ(extra, args_of({"--"}));
}

TEST(glab_cmd, test_mr_merge_message_is_not_the_mr_number) {
  // glab mr merge -m "ship it" previously confirmed "ok merged !ship it".
  for (const std::string flag : {"-m", "--message", "--squash-message"}) {
    const std::vector<std::string> args = {flag, "ship it"};
    const auto [id, _] = detail::split_identifier(args, detail::MR_MERGE_GRAMMAR);
    EXPECT_FALSE(id.has_value()) << flag << " swallowed its value as the MR number";
  }
}

TEST(glab_cmd, test_mr_merge_squash_is_boolean_but_approve_sha_is_not) {
  // -s is --squash on merge and --sha on approve: one shared table would break one of them.
  const std::vector<std::string> args = {"-s", "42"};
  EXPECT_EQ(detail::split_identifier(args, detail::MR_MERGE_GRAMMAR).first,
            std::optional<std::string>("42"));
  EXPECT_FALSE(detail::split_identifier(args, detail::MR_APPROVE_GRAMMAR).first.has_value());
}

TEST(glab_cmd, test_mr_update_label_is_not_the_mr_number) {
  // glab mr update --add a label: -l/-t/-a values are not identifiers.
  for (const std::string flag : {"-l", "--label", "-t", "--title", "-a", "--assignee"}) {
    const std::vector<std::string> args = {flag, "bug"};
    const auto [id, _] = detail::split_identifier(args, detail::MR_UPDATE_GRAMMAR);
    EXPECT_FALSE(id.has_value()) << flag << " swallowed its value as the MR number";
  }
}

TEST(glab_cmd, test_mr_update_keeps_an_explicit_mr_number) {
  const std::vector<std::string> args = {"--label", "bug", "42"};
  const auto [id, _] = detail::split_identifier(args, detail::MR_UPDATE_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("42"));
}

TEST(glab_cmd, test_mr_note_message_is_not_the_mr_number) {
  const std::vector<std::string> args = {"-m", "looks good"};
  const auto [id, _] = detail::split_identifier(args, detail::MR_NOTE_GRAMMAR);
  EXPECT_FALSE(id.has_value());
}

TEST(glab_cmd, test_split_glab_region_rejects_a_leading_boundary) {
  const std::vector<std::string> region = {"--", "mr", "view"};
  EXPECT_FALSE(detail::split_glab_region(region).has_value());

  const std::vector<std::string> region2 = {"mr", "view", "42"};
  const std::optional<std::pair<std::string, std::vector<std::string>>> split =
      detail::split_glab_region(region2);
  ASSERT_TRUE(split.has_value()) << "leading positional";
  EXPECT_EQ(split->first, "mr");
  EXPECT_EQ(split->second, args_of({"view", "42"}));
}

// ── has_output_flag tests ───────────────────────────────────────────

TEST(glab_cmd, test_has_output_flag_json) { EXPECT_TRUE(detail::has_output_flag({"--json"})); }

TEST(glab_cmd, test_has_output_flag_format) {
  EXPECT_TRUE(detail::has_output_flag({"-F", "json"}));
  EXPECT_TRUE(detail::has_output_flag({"--output", "text"}));
}

TEST(glab_cmd, test_has_output_flag_none) {
  EXPECT_FALSE(detail::has_output_flag({"mr", "list"}));
}

// ── should_passthrough_view tests ───────────────────────────────────

TEST(glab_cmd, test_should_passthrough_view_web) {
  EXPECT_TRUE(detail::should_passthrough_view({"--web"}));
}

TEST(glab_cmd, test_should_passthrough_view_comments) {
  EXPECT_TRUE(detail::should_passthrough_view({"--comments"}));
}

TEST(glab_cmd, test_should_passthrough_view_output) {
  EXPECT_TRUE(detail::should_passthrough_view({"-F", "json"}));
}

TEST(glab_cmd, test_should_passthrough_view_default) {
  EXPECT_FALSE(detail::should_passthrough_view({}));
}

// ── mr_action identifier extraction ─────────────────────────────────

TEST(glab_cmd, test_split_identifier_with_message_flag) {
  // glab mr note -m "comment" 42 — number should be 42, not "comment"
  const std::vector<std::string> args = {"-m", "comment", "42"};
  const auto [id, extra] = detail::split_identifier(args, detail::MR_NOTE_GRAMMAR);
  EXPECT_EQ(id, std::optional<std::string>("42"));
  EXPECT_EQ(extra, args_of({"-m", "comment"}));
}

// ── release list tests ──────────────────────────────────────────────

TEST(glab_cmd, test_format_release_list) {
  const std::string input = rtk::test::fixture("tests/fixtures/glab_release_list_raw.txt");
  const std::optional<std::string> output = detail::format_release_list(input);
  ASSERT_TRUE(output.has_value());
  EXPECT_EQ(output->rfind("Releases\n", 0), 0u);
  EXPECT_TRUE(output->find("v3.2.1") != std::string::npos);
  EXPECT_TRUE(output->find("about 2 days ago") != std::string::npos);
}

TEST(glab_cmd, test_format_release_list_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/glab_release_list_raw.txt");
  const std::optional<std::string> output = detail::format_release_list(input);
  ASSERT_TRUE(output.has_value());
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(*output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  // Release list text is already compact (tab-separated); savings are modest.
  EXPECT_TRUE(savings >= 20.0)
      << fmt::format("Release list: expected >=20% savings, got {:.1f}% ({} -> {} tokens)",
                     savings, input_tokens, output_tokens);
}

TEST(glab_cmd, test_format_release_list_empty) {
  const std::string input = "No releases available on owner/repo.\nName\tTag\tCreated\n";
  EXPECT_FALSE(detail::format_release_list(input).has_value());
}

TEST(glab_cmd, test_format_release_list_name_differs_from_tag) {
  const std::string input = "Showing 1 releases\n\nName\tTag\tCreated\nMy Release\tv1.0.0\t2 days ago\n";
  const std::optional<std::string> output = detail::format_release_list(input);
  ASSERT_TRUE(output.has_value());
  EXPECT_TRUE(output->find("My Release [v1.0.0]") != std::string::npos);
}

// ── ci trace tests ──────────────────────────────────────────────────

TEST(glab_cmd, test_filter_ci_trace_strips_boilerplate) {
  const std::string input = rtk::test::fixture("tests/fixtures/glab_ci_trace_raw.txt");
  const std::string output = detail::filter_ci_trace(input);
  // Runner boilerplate stripped
  EXPECT_FALSE(output.find("Running with gitlab-runner") != std::string::npos);
  EXPECT_FALSE(output.find("Using Docker executor") != std::string::npos);
  EXPECT_FALSE(output.find("Fetching changes with git") != std::string::npos);
  EXPECT_FALSE(output.find("Checking out") != std::string::npos);
  EXPECT_FALSE(output.find("Uploading artifacts") != std::string::npos);
  // Build output preserved
  EXPECT_TRUE(output.find("npm ci") != std::string::npos);
  EXPECT_TRUE(output.find("npm run build") != std::string::npos);
  EXPECT_TRUE(output.find("npm test") != std::string::npos);
  // Test results preserved
  EXPECT_TRUE(output.find("FAIL") != std::string::npos);
  EXPECT_TRUE(output.find("AssertionError") != std::string::npos);
  // Final error line preserved
  EXPECT_TRUE(output.find("Job failed") != std::string::npos);
}

TEST(glab_cmd, test_filter_ci_trace_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/glab_ci_trace_raw.txt");
  const std::string output = detail::filter_ci_trace(input);
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  // CI trace preserves build output; savings come from stripping boilerplate.
  EXPECT_TRUE(savings >= 30.0)
      << fmt::format("CI trace: expected >=30% savings, got {:.1f}% ({} -> {} tokens)", savings,
                     input_tokens, output_tokens);
}

// ── release view tests ──────────────────────────────────────────────

TEST(glab_cmd, test_filter_release_view_strips_sources) {
  const std::string input = rtk::test::fixture("tests/fixtures/glab_release_view_raw.txt");
  const std::string output = detail::filter_release_view(input);
  // SOURCES section stripped
  EXPECT_FALSE(output.find("SOURCES") != std::string::npos);
  EXPECT_FALSE(output.find("toolkit-v2.0.0.zip") != std::string::npos);
  EXPECT_FALSE(output.find("toolkit-v2.0.0.tar.gz") != std::string::npos);
  // Content preserved
  EXPECT_TRUE(output.find("Test Release v2.0") != std::string::npos);
  EXPECT_TRUE(output.find("Added widget support") != std::string::npos);
  EXPECT_TRUE(output.find("@alice_dev @bob_dev") != std::string::npos);
  // Noise stripped
  EXPECT_FALSE(output.find("--------") != std::string::npos);
  EXPECT_FALSE(output.find("Image:") != std::string::npos);
  EXPECT_FALSE(output.find("<!-- internal") != std::string::npos);
  // Footer preserved
  EXPECT_TRUE(output.find("View this release") != std::string::npos);
}

TEST(glab_cmd, test_filter_release_view_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/glab_release_view_raw.txt");
  const std::string output = detail::filter_release_view(input);
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  // Release view is already short; savings come from stripping SOURCES URLs and noise.
  EXPECT_TRUE(savings >= 20.0)
      << fmt::format("Release view: expected >=20% savings, got {:.1f}% ({} -> {} tokens)",
                     savings, input_tokens, output_tokens);
}

// ── Edge cases ────────────────────────────────────────────────────────

TEST(glab_cmd, test_format_mr_list_empty_array) {
  const std::string output = detail::format_mr_list(parse_fixture("[]"));
  EXPECT_EQ(output, "No Merge Requests\n");
}

TEST(glab_cmd, test_format_issue_list_empty_array) {
  const std::string output = detail::format_issue_list(parse_fixture("[]"));
  EXPECT_EQ(output, "No Issues\n");
}

TEST(glab_cmd, test_format_ci_list_empty_array) {
  const std::string output = detail::format_ci_list(parse_fixture("[]"));
  EXPECT_EQ(output, "No Pipelines\n");
}

TEST(glab_cmd, test_format_mr_view_null_nested_fields) {
  // Defensive: if the GitLab API omits or nulls out nested fields,
  // formatters must render placeholders without panicking.
  const rtk::json::Value json = parse_fixture(
      R"({"iid":42,"title":"Edge","state":"opened","author":null,"web_url":"","merge_status":"unknown","description":null})");
  const std::string output = detail::format_mr_view(json);
  EXPECT_TRUE(output.find("MR !42: Edge") != std::string::npos);
  EXPECT_TRUE(output.find("???") != std::string::npos);  // author fallback
}

TEST(glab_cmd, test_format_issue_view_missing_description) {
  const rtk::json::Value json = parse_fixture(
      R"({"iid":10,"title":"X","state":"closed","author":{"username":"u"},"web_url":"http://e","description":null})");
  const std::string output = detail::format_issue_view(json);
  EXPECT_TRUE(output.find("[closed] Issue #10: X") != std::string::npos);
  EXPECT_TRUE(output.find("Author: @u") != std::string::npos);
  // No "Description:" section when null
  EXPECT_FALSE(output.find("Description:") != std::string::npos);
}

TEST(glab_cmd, test_format_ci_status_non_english_fallback) {
  // Non-English locale output with no recognized keyword must fall back to raw.
  const std::string raw = "Le pipeline est en cours d'exécution\n";
  const std::string output = detail::format_ci_status(raw);
  // format_ci_status returns raw when no keywords match
  EXPECT_EQ(output, raw);
}

TEST(glab_cmd, test_filter_release_view_no_sources_section) {
  const std::string input = "# Release 1.0\n\nJust a simple changelog entry.\n";
  const std::string output = detail::filter_release_view(input);
  EXPECT_TRUE(output.find("Release 1.0") != std::string::npos);
  EXPECT_TRUE(output.find("changelog entry") != std::string::npos);
}

// ── mr_view enrichment (branches / labels / reviewers) ───────────────

const std::string MR_VIEW_FULL = R"({
        "iid": 42,
        "title": "feat: widget",
        "state": "opened",
        "author": {"username": "alice_dev"},
        "web_url": "https://gitlab.example.com/acme/toolkit/-/merge_requests/42",
        "merge_status": "can_be_merged",
        "source_branch": "feat/widget",
        "target_branch": "main",
        "labels": ["enhancement", "cli"],
        "reviewers": [{"username": "bob_review"}, {"username": "carol_review"}],
        "head_pipeline": {"status": "success"},
        "description": null
    })";

TEST(glab_cmd, test_format_mr_view_branches) {
  const std::string output = detail::format_mr_view(parse_fixture(MR_VIEW_FULL));
  EXPECT_TRUE(output.find("feat/widget -> main") != std::string::npos)
      << "expected branches line, got:\n" << output;
}

TEST(glab_cmd, test_format_mr_view_labels) {
  const std::string output = detail::format_mr_view(parse_fixture(MR_VIEW_FULL));
  EXPECT_TRUE(output.find("Labels: enhancement, cli") != std::string::npos)
      << "expected labels line, got:\n" << output;
}

TEST(glab_cmd, test_format_mr_view_reviewers) {
  const std::string output = detail::format_mr_view(parse_fixture(MR_VIEW_FULL));
  EXPECT_TRUE(output.find("Reviewers: @bob_review, @carol_review") != std::string::npos)
      << "expected reviewers line, got:\n" << output;
}

TEST(glab_cmd, test_format_mr_view_no_labels_no_reviewers) {
  const rtk::json::Value json = parse_fixture(R"({
                "iid":1, "title":"X", "state":"opened",
                "author":{"username":"u1"}, "web_url":"",
                "merge_status":"can_be_merged",
                "source_branch":"a", "target_branch":"b",
                "labels":[], "reviewers":[], "description":null
            })");
  const std::string output = detail::format_mr_view(json);
  EXPECT_FALSE(output.find("Labels:") != std::string::npos);
  EXPECT_FALSE(output.find("Reviewers:") != std::string::npos);
  // branches line still present
  EXPECT_TRUE(output.find("a -> b") != std::string::npos);
}

TEST(glab_cmd, test_format_mr_view_mergeable_text_tag) {
  const std::string output = detail::format_mr_view(parse_fixture(MR_VIEW_FULL));
  // merge_status="can_be_merged" -> "[ok]" (text tag, no emoji)
  EXPECT_TRUE(output.find("opened | [ok]") != std::string::npos)
      << "expected text-tag mergeable indicator, got:\n" << output;
  // And no emoji anywhere in the rendered output
  for (const char32_t emoji : {U'✅', U'❌', U'✓', U'✗'}) {
    EXPECT_FALSE(rtk::str::contains(output, emoji));
  }
}

}  // namespace
