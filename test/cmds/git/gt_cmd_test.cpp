// Tests for cmds/git/gt_cmd.cpp, translated from the `#[cfg(test)] mod tests` of
// src/cmds/git/gt_cmd.rs. Inputs, assertions and assertion messages are the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>
#include <string_view>
#include <vector>

#include "cmds/git/gt_cmd.hpp"
#include "compat/str.hpp"

namespace {

namespace detail = rtk::cmds::git::gt_cmd::detail;

size_t count_tokens(std::string_view text) { return rtk::str::split_whitespace(text).size(); }

TEST(gt_cmd, test_filter_gt_log_exact_format) {
  const std::string input = R"(◉  abc1234 feat/add-auth 2d ago
│  feat(auth): add login endpoint
│
◉  def5678 feat/add-db 3d ago user@example.com
│  feat(db): add migration system
│
◉  ghi9012 main 5d ago admin@corp.io
│  chore: update dependencies
~
)";
  const std::string output = detail::filter_gt_log_entries(input);
  const std::string expected =
      "◉  abc1234 feat/add-auth 2d ago\n"
      "│  feat(auth): add login endpoint\n"
      "│\n"
      "◉  def5678 feat/add-db 3d ago\n"
      "│  feat(db): add migration system\n"
      "│\n"
      "◉  ghi9012 main 5d ago\n"
      "│  chore: update dependencies\n"
      "~";
  EXPECT_EQ(output, expected);
}

TEST(gt_cmd, test_filter_gt_submit_exact_format) {
  const std::string input =
      "Pushed branch feat/add-auth\n"
      "Created pull request #42 for feat/add-auth\n"
      "Pushed branch feat/add-db\n"
      "Updated pull request #40 for feat/add-db\n";
  const std::string output = detail::filter_gt_submit(input);
  const std::string expected =
      "pushed feat/add-auth, feat/add-db\n"
      "created PR #42 feat/add-auth\n"
      "updated PR #40 feat/add-db";
  EXPECT_EQ(output, expected);
}

TEST(gt_cmd, test_filter_gt_sync_exact_format) {
  const std::string input =
      "Synced with remote\n"
      "Deleted branch feat/merged-feature\n"
      "Deleted branch fix/old-hotfix\n";
  const std::string output = detail::filter_gt_sync(input);
  EXPECT_EQ(output, "ok sync: 1 synced, 2 deleted (feat/merged-feature, fix/old-hotfix)");
}

TEST(gt_cmd, test_filter_gt_restack_exact_format) {
  const std::string input =
      "Restacked branch feat/add-auth on main\n"
      "Restacked branch feat/add-db on feat/add-auth\n"
      "Restacked branch fix/parsing on feat/add-db\n";
  const std::string output = detail::filter_gt_restack(input);
  EXPECT_EQ(output, "ok restacked 3 branches");
}

TEST(gt_cmd, test_filter_gt_create_exact_format) {
  const std::string input = "Created branch feat/new-feature\n";
  const std::string output = detail::filter_gt_create(input);
  EXPECT_EQ(output, "ok created feat/new-feature");
}

TEST(gt_cmd, test_filter_gt_log_truncation) {
  std::string input;
  for (int i = 0; i < 20; ++i) {
    input += fmt::format("◉  hash{:02} branch-{} 1d ago dev@example.com\n│  commit message {}\n│\n",
                         i, i, i);
  }
  input += "~\n";

  const std::string output = detail::filter_gt_log_entries(input);
  EXPECT_TRUE(output.find("... +") != std::string::npos);
}

TEST(gt_cmd, test_filter_gt_log_empty) {
  EXPECT_EQ(detail::filter_gt_log_entries(""), "");
  EXPECT_EQ(detail::filter_gt_log_entries("  "), "");
}

TEST(gt_cmd, test_filter_gt_log_token_savings) {
  std::string input;
  for (int i = 0; i < 40; ++i) {
    input += fmt::format(
        "◉  hash{:02}abc feat/feature-{} {}d ago developer{}@longcompany.example.com\n"
        "│  feat(module-{}): implement feature {} with detailed description of changes\n│\n",
        i, i, i + 1, i, i, i);
  }
  input += "~\n";

  const std::string output = detail::filter_gt_log_entries(input);
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_TRUE(savings >= 60.0)
      << fmt::format("gt log filter: expected >=60% savings, got {:.1f}% ({} -> {} tokens)",
                     savings, input_tokens, output_tokens);
}

TEST(gt_cmd, test_filter_gt_log_long) {
  const std::string input = R"(◉  abc1234 feat/add-auth
│  Author: Dev User <dev@example.com>
│  Date: 2026-02-25 10:30:00 -0800
│
│  feat(auth): add login endpoint with OAuth2 support
│  and session management for web clients
│
◉  def5678 feat/add-db
│  Author: Other Dev <other@example.com>
│  Date: 2026-02-24 14:00:00 -0800
│
│  feat(db): add migration system
~
)";

  const std::string output = detail::filter_gt_log_entries(input);
  EXPECT_TRUE(output.find("abc1234") != std::string::npos);
  EXPECT_FALSE(output.find("dev@example.com") != std::string::npos);
  EXPECT_FALSE(output.find("other@example.com") != std::string::npos);
}

TEST(gt_cmd, test_filter_gt_submit_empty) { EXPECT_EQ(detail::filter_gt_submit(""), ""); }

TEST(gt_cmd, test_filter_gt_submit_with_urls) {
  const std::string input =
      "Created pull request #42 for feat/add-auth: https://github.com/org/repo/pull/42\n";
  const std::string output = detail::filter_gt_submit(input);
  EXPECT_TRUE(output.find("PR #42") != std::string::npos);
  EXPECT_TRUE(output.find("feat/add-auth") != std::string::npos);
  EXPECT_TRUE(output.find("https://github.com/org/repo/pull/42") != std::string::npos);
}

TEST(gt_cmd, test_filter_gt_submit_token_savings) {
  const std::string input = R"(
  ✅  Pushing to remote...
  Enumerating objects: 15, done.
  Counting objects: 100% (15/15), done.
  Delta compression using up to 10 threads
  Compressing objects: 100% (8/8), done.
  Writing objects: 100% (10/10), 2.50 KiB | 2.50 MiB/s, done.
  Total 10 (delta 5), reused 0 (delta 0), pack-reused 0
  Pushed branch feat/add-auth to origin
  Creating pull request for feat/add-auth...
  Created pull request #42 for feat/add-auth: https://github.com/org/repo/pull/42
  ✅  Pushing to remote...
  Enumerating objects: 8, done.
  Counting objects: 100% (8/8), done.
  Delta compression using up to 10 threads
  Compressing objects: 100% (4/4), done.
  Writing objects: 100% (5/5), 1.20 KiB | 1.20 MiB/s, done.
  Total 5 (delta 3), reused 0 (delta 0), pack-reused 0
  Pushed branch feat/add-db to origin
  Updating pull request for feat/add-db...
  Updated pull request #40 for feat/add-db: https://github.com/org/repo/pull/40
  ✅  Pushing to remote...
  Enumerating objects: 5, done.
  Counting objects: 100% (5/5), done.
  Delta compression using up to 10 threads
  Compressing objects: 100% (3/3), done.
  Writing objects: 100% (3/3), 890 bytes | 890.00 KiB/s, done.
  Total 3 (delta 2), reused 0 (delta 0), pack-reused 0
  Pushed branch fix/parsing to origin
  All branches submitted successfully!
)";

  const std::string output = detail::filter_gt_submit(input);
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_TRUE(savings >= 60.0)
      << fmt::format("gt submit filter: expected >=60% savings, got {:.1f}% ({} -> {} tokens)",
                     savings, input_tokens, output_tokens);
}

TEST(gt_cmd, test_filter_gt_sync) {
  const std::string input =
      "Synced with remote\n"
      "Deleted branch feat/merged-feature\n"
      "Deleted branch fix/old-hotfix\n";

  const std::string output = detail::filter_gt_sync(input);
  EXPECT_TRUE(output.find("ok sync") != std::string::npos);
  EXPECT_TRUE(output.find("synced") != std::string::npos);
  EXPECT_TRUE(output.find("deleted") != std::string::npos);
}

TEST(gt_cmd, test_filter_gt_sync_empty) { EXPECT_EQ(detail::filter_gt_sync(""), ""); }

TEST(gt_cmd, test_filter_gt_sync_no_deletes) {
  const std::string input = "Synced with remote\n";
  const std::string output = detail::filter_gt_sync(input);
  EXPECT_TRUE(output.find("ok sync") != std::string::npos);
  EXPECT_TRUE(output.find("synced") != std::string::npos);
  EXPECT_FALSE(output.find("deleted") != std::string::npos);
}

TEST(gt_cmd, test_filter_gt_restack) {
  const std::string input =
      "Restacked branch feat/add-auth on main\n"
      "Restacked branch feat/add-db on feat/add-auth\n"
      "Restacked branch fix/parsing on feat/add-db\n";

  const std::string output = detail::filter_gt_restack(input);
  EXPECT_TRUE(output.find("ok restacked") != std::string::npos);
  EXPECT_TRUE(output.find("3 branches") != std::string::npos);
}

TEST(gt_cmd, test_filter_gt_restack_empty) { EXPECT_EQ(detail::filter_gt_restack(""), ""); }

TEST(gt_cmd, test_filter_gt_create) {
  const std::string input = "Created branch feat/new-feature\n";
  const std::string output = detail::filter_gt_create(input);
  EXPECT_EQ(output, "ok created feat/new-feature");
}

TEST(gt_cmd, test_filter_gt_create_empty) { EXPECT_EQ(detail::filter_gt_create(""), ""); }

TEST(gt_cmd, test_filter_gt_create_no_branch_name) {
  const std::string input = "Some unexpected output\n";
  const std::string output = detail::filter_gt_create(input);
  EXPECT_TRUE(output.rfind("ok created", 0) == 0);
}

TEST(gt_cmd, test_is_graph_node) {
  EXPECT_TRUE(detail::is_graph_node("◉  abc1234 main"));
  EXPECT_TRUE(detail::is_graph_node("○  def5678 feat/x"));
  EXPECT_TRUE(detail::is_graph_node("@  ghi9012 (current)"));
  EXPECT_TRUE(detail::is_graph_node("*  jkl3456 branch"));
  EXPECT_TRUE(detail::is_graph_node("│ ◉  nested node"));
  EXPECT_FALSE(detail::is_graph_node("│  just a message line"));
  EXPECT_FALSE(detail::is_graph_node("~"));
}

TEST(gt_cmd, test_extract_branch_name) {
  EXPECT_EQ(detail::extract_branch_name("Created branch feat/new-feature"), "feat/new-feature");
  EXPECT_EQ(detail::extract_branch_name("Pushed branch fix/bug-123"), "fix/bug-123");
  EXPECT_EQ(detail::extract_branch_name("Pushed branch feat/auth+session"), "feat/auth+session");
  EXPECT_EQ(detail::extract_branch_name("Created branch user@fix"), "user@fix");
  EXPECT_EQ(detail::extract_branch_name("no branch here"), "");
}

TEST(gt_cmd, test_filter_gt_log_pre_stripped_input) {
  const std::string input = "◉  abc1234 feat/x 1d ago user@test.com\n│  message\n~\n";
  const std::string output = detail::filter_gt_log_entries(input);
  EXPECT_TRUE(output.find("abc1234") != std::string::npos);
  EXPECT_FALSE(output.find("user@test.com") != std::string::npos);
}

TEST(gt_cmd, test_filter_gt_sync_token_savings) {
  const std::string input = R"(
  ✅ Syncing with remote...
  Pulling latest changes from main...
  Successfully pulled 5 new commits
  Synced branch feat/add-auth with remote
  Synced branch feat/add-db with remote
  Branch feat/merged-feature has been merged
  Deleted branch feat/merged-feature
  Branch fix/old-hotfix has been merged
  Deleted branch fix/old-hotfix
  All branches synced!
)";

  const std::string output = detail::filter_gt_sync(input);
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_TRUE(savings >= 60.0)
      << fmt::format("gt sync filter: expected >=60% savings, got {:.1f}% ({} -> {} tokens)",
                     savings, input_tokens, output_tokens);
}

TEST(gt_cmd, test_filter_gt_create_token_savings) {
  const std::string input = R"(
  ✅ Creating new branch...
  Checking out from feat/add-auth...
  Created branch feat/new-feature from feat/add-auth
  Tracking branch set up to follow feat/add-auth
  Branch feat/new-feature is ready for development
)";

  const std::string output = detail::filter_gt_create(input);
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_TRUE(savings >= 60.0)
      << fmt::format("gt create filter: expected >=60% savings, got {:.1f}% ({} -> {} tokens)",
                     savings, input_tokens, output_tokens);
}

TEST(gt_cmd, test_filter_gt_restack_token_savings) {
  const std::string input = R"(
  ✅ Restacking branches...
  Restacked branch feat/add-auth on top of main
  Successfully rebased feat/add-auth (3 commits)
  Restacked branch feat/add-db on top of feat/add-auth
  Successfully rebased feat/add-db (2 commits)
  Restacked branch fix/parsing on top of feat/add-db
  Successfully rebased fix/parsing (1 commit)
  All branches restacked!
)";

  const std::string output = detail::filter_gt_restack(input);
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_TRUE(savings >= 60.0)
      << fmt::format("gt restack filter: expected >=60% savings, got {:.1f}%", savings);
}

}  // namespace
