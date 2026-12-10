// Tests for cmds/git/git_cmd.cpp — the SECOND half of the `#[cfg(test)] mod tests` of
// src/cmds/git/git_cmd.rs, from `test_filter_stash_list` (Rust line 6534, the first
// `#[test]` at or after line 6500) to the end of the file. One TEST(git_cmd,
// <rust_test_name>) per `#[test]`, in the Rust file's order, with the same inputs and the
// same assertions. The helper functions the module's top defines and both halves use
// (`owned`, `show_args_want_raw_shape`, `diff_args_want_raw_shape`) come from
// cmds/git/git_cmd_test_helpers.hpp; the ones only this half uses are defined here, in the
// Rust file's order, right before the first test that reaches them.
#include <gtest/gtest.h>

#include <fmt/format.h>
#include <fmt/ranges.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "cmds/git/git_cmd.hpp"
#include "cmds/git/git_cmd_test_helpers.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/stream.hpp"
#include "core/test_isolation.hpp"
#include "discover/rules.hpp"
#include "support/fixture.hpp"
#include "text/lib.hpp"

namespace rtk::cmds::git::git_cmd {
namespace {

namespace arg = rtk::core::arg_tokenizer;

using arg::Flag;
using arg::Grammar;
using arg::Token;
using arg::TokenKind;

/// `s.contains(pat)`, spelled out because `std::string::contains` is C++23.
bool has(std::string_view s, std::string_view pat) {
  return s.find(pat) != std::string_view::npos;
}

/// `format!("{v:?}")` for a `Vec<String>`-shaped slice of `&str`: `["a", "b"]`.
std::string debug_args(const std::vector<std::string>& v) {
  std::string out = "[";
  for (size_t i = 0; i < v.size(); i++) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(v[i]);
  }
  out += "]";
  return out;
}

/// `format!("{v:?}")` for the `&[&str]` rows the tests below spell inline.
template <typename Range>
std::string debug_args(const Range& v) {
  std::string out = "[";
  bool first = true;
  for (const auto& item : v) {
    if (!first) out += ", ";
    first = false;
    out += rtk::str::debug(std::string_view(item));
  }
  out += "]";
  return out;
}

TEST(git_cmd, test_filter_stash_list) {
  const std::string output =
      "stash@{0}: WIP on main: abc1234 fix login\nstash@{1}: On feature: def5678 wip\n";
  const std::string result = detail::filter_stash_list(output);
  EXPECT_TRUE(has(result, "stash@{0}: abc1234 fix login"));
  EXPECT_TRUE(has(result, "stash@{1}: def5678 wip"));
}

TEST(git_cmd, test_parse_stash_stat_strips_decorations) {
  const std::string raw =
      " del.md   |   2 --\n keep.md  |   5 ++++-\n logo.bin | Bin 0 -> 1024 bytes\n "
      "new.rs   |  40 ++++++++\n 4 files changed, 44 insertions(+), 3 deletions(-)\n";
  const auto [files, summary] = detail::parse_stash_stat(raw);
  EXPECT_EQ(files, (std::vector<std::string>{"del.md 2 -", "keep.md 5 +-", "logo.bin (binary)",
                                             "new.rs 40 +"}));
  EXPECT_EQ(summary, "4 files changed, 44 insertions(+), 3 deletions(-)");
}

TEST(git_cmd, test_parse_stash_stat_collapsed_bar) {
  const auto [files, unused_summary] = detail::parse_stash_stat(" .claude/CLAUDE.md | 234 +-\n");
  (void)unused_summary;
  EXPECT_EQ(files, (std::vector<std::string>{".claude/CLAUDE.md 234 +-"}));
}

TEST(git_cmd, test_compact_stash_stat_passthrough_numstat) {
  const std::string raw = "0\t1\tdel.md\n3\t2\tkeep.md\n1\t0\tn1.rs\n";
  EXPECT_EQ(detail::compact_stash_stat(raw), "0\t1\tdel.md\n3\t2\tkeep.md\n1\t0\tn1.rs");
}

TEST(git_cmd, test_compact_stash_stat_passthrough_name_only) {
  const std::string raw = "del.md\nkeep.md\nn1.rs\n";
  EXPECT_EQ(detail::compact_stash_stat(raw), "del.md\nkeep.md\nn1.rs");
}

TEST(git_cmd, test_compress_stat_summary_variants) {
  EXPECT_EQ(detail::compress_stat_summary("4 files changed, 60 insertions(+), 313 deletions(-)"),
            "4 changed 60 + 313 -");
  EXPECT_EQ(detail::compress_stat_summary("1 file changed, 1 insertion(+)"), "1 changed 1 +");
  EXPECT_EQ(detail::compress_stat_summary("1 file changed, 1 deletion(-)"), "1 changed 1 -");
  EXPECT_EQ(detail::compress_stat_summary("2 files changed, 4 insertions(+), 1 deletion(-)"),
            "2 changed 4 + 1 -");
}

TEST(git_cmd, test_compact_stash_stat_compresses_summary) {
  const std::string raw = " a.txt | 2 ++\n 1 file changed, 2 insertions(+)\n";
  EXPECT_EQ(detail::compact_stash_stat(raw), "a.txt 2 +\n1 changed 2 +");
}

TEST(git_cmd, test_parse_stash_stat_last_pipe_is_separator) {
  const auto [files, unused_summary] = detail::parse_stash_stat(" weird|name.txt | 3 +++\n");
  (void)unused_summary;
  EXPECT_EQ(files, (std::vector<std::string>{"weird|name.txt 3 +"}));
}

TEST(git_cmd, test_parse_stash_stat_strips_ansi) {
  const auto [files, unused_summary] = detail::parse_stash_stat(" a.txt | 2 \x1b[32m++\x1b[m\n");
  (void)unused_summary;
  EXPECT_EQ(files, (std::vector<std::string>{"a.txt 2 +"}));
}

TEST(git_cmd, test_parse_stash_stat_empty) {
  const auto [files, summary] = detail::parse_stash_stat("");
  EXPECT_TRUE(files.empty());
  EXPECT_TRUE(summary.empty());
}

TEST(git_cmd, test_parse_stash_stat_unicode_and_malformed_never_panic) {
  (void)detail::parse_stash_stat("not a diffstat at all");
  (void)detail::parse_stash_stat("| | |");
  const auto [files, unused_summary] = detail::parse_stash_stat(" 日本語.md | 5 +++--\n");
  (void)unused_summary;
  EXPECT_EQ(files, (std::vector<std::string>{"日本語.md 5 +-"}));
}

TEST(git_cmd, test_parse_stash_stat_savings) {
  const std::string raw =
      " CONTRIBUTING.md | 305 "
      "----------------------------------------------------------\n "
      "README.md       |  28 ++++--\n logo.bin        | Bin 0 -> 2048 bytes\n "
      "newfeature.rs   |  40 ++++++++\n "
      "4 files changed, 60 insertions(+), 313 deletions(-)\n";
  const auto [files, summary] = detail::parse_stash_stat(raw);
  const std::string compact = fmt::format("{}\n{}", fmt::join(files, "\n"), summary);
  const double savings =
      100.0 - (static_cast<double>(rtk::text::estimate_tokens(compact)) /
                   static_cast<double>(rtk::text::estimate_tokens(raw)) *
               100.0);
  EXPECT_TRUE(savings >= 40.0) << fmt::format("expected >=40% savings, got {:.1f}%", savings);
}

TEST(git_cmd, test_run_stash_list_propagates_failure) {
  auto dir = rtk::core::test_isolation::tempdir();
  const std::vector<std::string> global = {"-C", dir.path().to_string_lossy()};
  const int32_t code =
      detail::run_stash(std::optional<std::string_view>("list"), {}, 0, global)
          .expect("run_stash list");
  EXPECT_NE(code, 0) << "git stash list failure must propagate";
}

TEST(git_cmd, test_run_stash_show_propagates_failure) {
  auto dir = rtk::core::test_isolation::tempdir();
  const std::vector<std::string> global = {"-C", dir.path().to_string_lossy()};
  const int32_t code =
      detail::run_stash(std::optional<std::string_view>("show"), {}, 0, global)
          .expect("run_stash show");
  EXPECT_NE(code, 0) << "git stash show failure must propagate";
}

TEST(git_cmd, test_filter_worktree_list) {
  const std::string output =
      "/home/user/project  abc1234 [main]\n/home/user/worktrees/feat  def5678 [feature]\n";
  const std::string result = detail::filter_worktree_list(output);
  EXPECT_TRUE(has(result, "abc1234"));
  EXPECT_TRUE(has(result, "[main]"));
  EXPECT_TRUE(has(result, "[feature]"));
}

TEST(git_cmd, test_run_worktree_list_propagates_failure) {
  // #2497: `git worktree list` outside a repo exits non-zero; rtk must not
  // report success (empty output + exit 0).
  auto dir = rtk::core::test_isolation::tempdir();
  const std::vector<std::string> global = {"-C", dir.path().to_string_lossy()};
  const int32_t code = detail::run_worktree({}, 0, global).expect("run_worktree");
  EXPECT_NE(code, 0) << "git worktree list failure must propagate";
}

TEST(git_cmd, test_worktree_asked_for_report) {
  const auto report = [](const std::vector<std::string>& args) {
    return detail::worktree_asked_for_report(arg::tokenize_grammar(args, detail::WORKTREE_GRAMMAR));
  };
  // `add` writes two progress lines that "ok" exists to replace, and has no --dry-run or
  // --verbose of its own.
  EXPECT_FALSE(report({"add", "/tmp/w", "-b", "topic"}));
  EXPECT_FALSE(report({"prune"}));
  EXPECT_FALSE(report({"remove", "/tmp/w"}));
  for (const std::vector<std::string>& spelling : std::vector<std::vector<std::string>>{
           {"prune", "-n"},
           {"prune", "--dry-run"},
           {"prune", "-v"},
           {"prune", "--verbose"},
           {"prune", "-nv"},
       }) {
    EXPECT_TRUE(report(spelling)) << debug_args(spelling) << " asks for a report";
  }
  // A worktree path spelled like the flag is a path, not a request.
  EXPECT_FALSE(report({"remove", "--", "-n"}));
}

TEST(git_cmd, test_format_status_output_clean) {
  const std::string porcelain = "## main...origin/main\n";
  const std::string result = format_status_output(porcelain);
  EXPECT_EQ(result, "* main...origin/main\nclean — nothing to commit");
}

TEST(git_cmd, test_extract_state_header_clean_returns_none) {
  const std::string raw =
      "On branch main\nYour branch is up to date with 'origin/main'.\n\nnothing to commit, "
      "working tree clean\n";
  EXPECT_FALSE(detail::extract_state_header(raw).has_value());
}

TEST(git_cmd, test_extract_state_header_no_state_with_changes_returns_none) {
  const std::string raw =
      "On branch main\nChanges not staged for commit:\n  (use \"git add <file>...\" to update "
      "what will be committed)\n\tmodified:   src/main.rs\n\nno changes added to commit\n";
  EXPECT_FALSE(detail::extract_state_header(raw).has_value());
}

TEST(git_cmd, test_extract_state_header_editing_while_rebasing) {
  const std::string raw =
      "On branch feature\n\ninteractive rebase in progress; onto abc1234\nLast command done (1 "
      "command done):\n   edit abc123 some message\nNo commands remaining.\nYou are currently "
      "editing a commit while rebasing branch 'feature' on 'abc1234'.\n  (use \"git commit "
      "--amend\" to amend the current commit)\n  (use \"git rebase --continue\" once you are "
      "satisfied with your changes)\n\nnothing to commit, working tree clean\n";
  const std::optional<std::string> out = detail::extract_state_header(raw);
  ASSERT_TRUE(out.has_value()) << "state expected";
  EXPECT_EQ(*out, "rebase in progress");
}

TEST(git_cmd, test_extract_state_header_merge_unresolved) {
  const std::string raw =
      "On branch main\nYou have unmerged paths.\n  (fix conflicts and run \"git commit\")\n  "
      "(use \"git merge --abort\" to abort the merge)\n\nUnmerged paths:\n\tboth modified:   "
      "src/main.rs\n";
  const std::optional<std::string> out = detail::extract_state_header(raw);
  ASSERT_TRUE(out.has_value()) << "state expected";
  EXPECT_EQ(*out, "merge in progress. unresolved conflicts");
}

TEST(git_cmd, test_extract_state_header_cherry_pick) {
  const std::string raw =
      "On branch main\n\nYou are currently cherry-picking commit abc1234.\n  (fix conflicts and "
      "run \"git cherry-pick --continue\")\n  (use \"git cherry-pick --abort\" to cancel the "
      "cherry-pick operation)\n\nnothing to commit, working tree clean\n";
  const std::optional<std::string> out = detail::extract_state_header(raw);
  ASSERT_TRUE(out.has_value()) << "state expected";
  EXPECT_EQ(*out, "cherry-pick in progress");
}

TEST(git_cmd, test_extract_state_header_bisect) {
  const std::string raw =
      "On branch main\n\nYou are currently bisecting, started from branch 'main'.\n  (use \"git "
      "bisect reset\" to get back to the original branch)\n\nnothing to commit, working tree "
      "clean\n";
  const std::optional<std::string> out = detail::extract_state_header(raw);
  ASSERT_TRUE(out.has_value()) << "state expected";
  EXPECT_EQ(*out, "bisect in progress");
}

TEST(git_cmd, test_extract_state_header_revert) {
  const std::string raw =
      "On branch main\n\nYou are currently reverting commit abc1234.\n  (fix conflicts and run "
      "\"git revert --continue\")\n  (use \"git revert --abort\" to cancel the revert "
      "operation)\n\nnothing to commit, working tree clean\n";
  const std::optional<std::string> out = detail::extract_state_header(raw);
  ASSERT_TRUE(out.has_value()) << "state expected";
  EXPECT_EQ(*out, "revert in progress");
}

TEST(git_cmd, test_extract_state_header_merge_in_middle) {
  const std::string raw =
      "On branch main\n\nAll conflicts fixed but you are still merging.\n  (use \"git commit\" "
      "to conclude merge)\n\nChanges to be committed:\n\tmodified:   src/main.rs\n";
  const std::optional<std::string> out = detail::extract_state_header(raw);
  ASSERT_TRUE(out.has_value()) << "state expected";
  EXPECT_EQ(*out, "merge in progress. no conflicts");
}

TEST(git_cmd, test_extract_state_header_am_session) {
  const std::string raw =
      "On branch main\n\nYou are in the middle of an am session.\n  (use \"git am --continue\" "
      "to continue)\n  (use \"git am --abort\" to restore the original branch)\n\nnothing to "
      "commit, working tree clean\n";
  const std::optional<std::string> out = detail::extract_state_header(raw);
  ASSERT_TRUE(out.has_value()) << "state expected";
  EXPECT_EQ(*out, "am session in progress");
}

TEST(git_cmd, test_extract_state_header_sparse_checkout) {
  const std::string raw =
      "On branch main\n\nYou are in a sparse checkout with 17% of tracked files present.\n\n"
      "nothing to commit, working tree clean\n";
  const std::optional<std::string> out = detail::extract_state_header(raw);
  ASSERT_TRUE(out.has_value()) << "state expected";
  EXPECT_EQ(*out, "sparse checkout enabled");
}

TEST(git_cmd, test_format_status_output_preserves_nested_untracked_paths) {
  const std::string porcelain = "## main\n?? tmp/c.txt\n?? tmp/nested/d.txt\n";
  const std::string result = format_status_output(porcelain);
  EXPECT_TRUE(has(result, "* main"));
  EXPECT_TRUE(has(result, "?? tmp/c.txt"));
  EXPECT_TRUE(has(result, "?? tmp/nested/d.txt"));
  bool collapses = false;
  for (const std::string_view line : rtk::str::lines(result)) {
    if (line == "?? tmp/") collapses = true;
  }
  EXPECT_FALSE(collapses) << "Nested untracked files must not collapse back to a directory "
                             "marker:\n"
                          << result;
}

TEST(git_cmd, test_format_status_output_mixed_changes) {
  const std::string porcelain =
      "## main\n"
      "M  staged.rs\n"
      " M modified.rs\n"
      "A  added.rs\n"
      "?? untracked.txt\n";
  const std::string result = format_status_output(porcelain);
  EXPECT_TRUE(has(result, "* main"));
  EXPECT_TRUE(has(result, "M  staged.rs"));
  EXPECT_TRUE(has(result, " M modified.rs"));
  EXPECT_TRUE(has(result, "A  added.rs"));
  EXPECT_TRUE(has(result, "?? untracked.txt"));
  EXPECT_FALSE(has(result, "Staged"));
  EXPECT_FALSE(has(result, "Modified"));
  EXPECT_FALSE(has(result, "Untracked"));
}

TEST(git_cmd, test_format_status_output_preserves_rename_and_conflict_lines) {
  const std::string porcelain =
      "## main\nR  old.rs -> new.rs\nUU conflict.rs\nMM mixed.rs\n";
  const std::string result = format_status_output(porcelain);
  EXPECT_TRUE(has(result, "* main"));
  EXPECT_TRUE(has(result, "R  old.rs -> new.rs"));
  EXPECT_TRUE(has(result, "UU conflict.rs"));
  EXPECT_TRUE(has(result, "MM mixed.rs"));
  EXPECT_FALSE(has(result, "conflicts:"));
}

TEST(git_cmd, test_run_passthrough_accepts_args) {
  // Test that run_passthrough compiles and has correct signature
  const std::vector<std::string> args = {"tag", "--list"};
  (void)args;
  // Compile-time verification that the function exists with correct signature
}

// `text.split_whitespace().count()`, as the savings tests below count tokens.
size_t count_tokens(std::string_view text) { return rtk::str::split_whitespace(text).size(); }

TEST(git_cmd, test_filter_log_output) {
  const std::string output =
      "abc1234 This is a commit message (2 days ago) <author>\n\n---END---\ndef5678 Another "
      "commit (1 week ago) <other>\n\n---END---\n";
  const std::string result = filter_log_output(output, 10, false);
  EXPECT_TRUE(has(result, "abc1234"));
  EXPECT_TRUE(has(result, "def5678"));
  EXPECT_EQ(rtk::str::lines(result).size(), 2u);
}

TEST(git_cmd, test_filter_log_output_with_body) {
  // Commit with body: first non-trailer body line should appear indented
  const std::string output =
      "abc1234 feat: add feature (2 days ago) <author>\nBREAKING CHANGE: removed old "
      "API\nSigned-off-by: Author <a@b.com>\n---END---\ndef5678 fix: typo (1 day ago) "
      "<other>\n\n---END---\n";
  const std::string result = filter_log_output(output, 10, false);
  EXPECT_TRUE(has(result, "abc1234"));
  EXPECT_TRUE(has(result, "BREAKING CHANGE: removed old API"));
  EXPECT_FALSE(has(result, "Signed-off-by:"));
  // def5678 has no body — just header
  EXPECT_TRUE(has(result, "def5678"));
  // 3 lines: header1, body1 indented, header2
  EXPECT_EQ(rtk::str::lines(result).size(), 3u);
}

TEST(git_cmd, test_filter_log_output_skips_trailers) {
  // Body with only trailers should not produce a body line
  const std::string output =
      "abc1234 chore: bump (1 day ago) <bot>\nSigned-off-by: Bot <bot@ci>\nCo-authored-by: "
      "Human <h@b>\n---END---\n";
  const std::string result = filter_log_output(output, 10, false);
  EXPECT_TRUE(has(result, "abc1234"));
  EXPECT_FALSE(has(result, "Signed-off-by:"));
  EXPECT_FALSE(has(result, "Co-authored-by:"));
  EXPECT_EQ(rtk::str::lines(result).size(), 1u);
}

TEST(git_cmd, test_filter_log_output_truncate_long) {
  const std::string long_line =
      "abc1234 " + std::string(100, 'x') + " (2 days ago) <author>";
  const std::string result = filter_log_output(long_line, 10, false);
  EXPECT_TRUE(rtk::str::char_count(result) < rtk::str::char_count(long_line));
  EXPECT_TRUE(has(result, "..."));
  EXPECT_TRUE(rtk::str::char_count(result) <= 80);
}

TEST(git_cmd, test_filter_log_output_cap_lines) {
  std::vector<std::string> parts;
  for (int i = 0; i < 20; i++) {
    parts.push_back(fmt::format("hash{} message {} (1 day ago) <author>\n\n---END---", i, i));
  }
  const std::string output = fmt::format("{}", fmt::join(parts, "\n"));
  const std::string result = filter_log_output(output, 5, false);
  EXPECT_EQ(rtk::str::lines(result).size(), 5u);
}

TEST(git_cmd, test_filter_log_output_user_limit_no_cap) {
  // When user explicitly passes -N, all N lines should be returned (no re-truncation)
  std::vector<std::string> parts;
  for (int i = 0; i < 20; i++) {
    parts.push_back(fmt::format("hash{} message {} (1 day ago) <author>\n\n---END---", i, i));
  }
  const std::string output = fmt::format("{}", fmt::join(parts, "\n"));
  const std::string result = filter_log_output(output, 20, true);
  EXPECT_EQ(rtk::str::lines(result).size(), 20u) << "User's -20 should return all 20 lines";
}

TEST(git_cmd, test_filter_log_output_user_limit_wider_truncation) {
  // When user explicitly passes -N, lines up to 120 chars should NOT be truncated
  const std::string line_90_chars =
      fmt::format("abc1234 {} (2 days ago) <author>", std::string(60, 'x'));
  EXPECT_TRUE(rtk::str::char_count(line_90_chars) > 80);
  EXPECT_TRUE(rtk::str::char_count(line_90_chars) < 120);

  const std::string result_default = filter_log_output(line_90_chars, 10, false);
  const std::string result_user = filter_log_output(line_90_chars, 10, true);

  // Default truncates at 80 chars
  EXPECT_TRUE(has(result_default, "...")) << "Default should truncate at 80 chars";
  // User-set limit uses wider threshold (120 chars)
  EXPECT_FALSE(has(result_user, "...")) << "User limit should not truncate 90-char line";
}

TEST(git_cmd, test_parse_user_limit_combined) {
  const std::vector<std::string> args = {"-20"};
  EXPECT_EQ(detail::parse_user_limit(args), std::optional<size_t>(20));
}

TEST(git_cmd, test_parse_user_limit_n_space) {
  const std::vector<std::string> args = {"-n", "15"};
  EXPECT_EQ(detail::parse_user_limit(args), std::optional<size_t>(15));
}

TEST(git_cmd, test_parse_user_limit_max_count_eq) {
  const std::vector<std::string> args = {"--max-count=30"};
  EXPECT_EQ(detail::parse_user_limit(args), std::optional<size_t>(30));
}

TEST(git_cmd, test_parse_user_limit_max_count_space) {
  const std::vector<std::string> args = {"--max-count", "25"};
  EXPECT_EQ(detail::parse_user_limit(args), std::optional<size_t>(25));
}

TEST(git_cmd, test_parse_user_limit_none) {
  const std::vector<std::string> args = {"--oneline"};
  EXPECT_EQ(detail::parse_user_limit(args), std::nullopt);
}

TEST(git_cmd, test_parse_user_limit_malformed_combined_digit_run) {
  // "-5x" isn't a valid git log limit (real git rejects it outright), but the digit-run
  // rule only looks at the leading run and parses 5 anyway -- harmless since run_log bails
  // out on git's own failure before ever using this value.
  const std::vector<std::string> args = {"-5x"};
  EXPECT_EQ(detail::parse_user_limit(args), std::optional<size_t>(5));
}

TEST(git_cmd, test_patch_log_flags_request_raw_output) {
  for (const std::string_view flag :
       {"-p", "-u", "--patch", "--patch-with-raw", "--patch-with-stat"}) {
    const std::vector<std::string> args = {std::string(flag)};
    EXPECT_TRUE(detail::requests_raw_log_output(args)) << flag << " should pass through";
  }
}

TEST(git_cmd, test_line_log_routes_raw_under_log_and_show) {
  // `git log -L 1,2:f` prints each commit that touches lines 1-2 of `f` with its patch of
  // that range (git 2.53), which a one-line-per-commit log cannot represent.
  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
           {"-L", "1,2:f"},
           {"-L1,2:f"},
           {"-L", ":main:src/main.rs"},
           {"-wL", "1,2:f"},
       }) {
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    bool has_line_log = false;
    for (const Token& t : tokens) {
      if (t.is(detail::LINE_LOG)) has_line_log = true;
    }
    EXPECT_TRUE(has_line_log) << debug_args(args);
    bool has_free_positional = false;
    for (const Token& t : tokens) {
      if (t.is_free_positional()) has_free_positional = true;
    }
    EXPECT_FALSE(has_free_positional) << debug_args(args) << ": the range is -L's value";
    EXPECT_TRUE(detail::requests_raw_log_output(args)) << "log " << debug_args(args);
    EXPECT_TRUE(show_args_want_raw_shape(args)) << "show " << debug_args(args);
  }
  // Past `--` it is a path.
  EXPECT_FALSE(detail::requests_raw_log_output({"--", "-L"}));
}

TEST(git_cmd, test_patch_flag_after_pathspec_separator_is_ignored) {
  // `git log -- -p` means "show history for a path literally named -p",
  // not "show patches" — the flag lookalike appears after `--`.
  const std::vector<std::string> args = {"--", "-p"};
  EXPECT_FALSE(detail::requests_raw_log_output(args))
      << "-p after -- is a pathspec, not a patch flag, and should stay on the filtered path";
}

TEST(git_cmd, test_non_patch_log_flags_remain_filtered) {
  for (const std::string_view flag : {"--no-patch", "--oneline", "--format=%H"}) {
    const std::vector<std::string> args = {std::string(flag)};
    EXPECT_FALSE(detail::requests_raw_log_output(args))
        << flag << " should remain on the filtered log path";
  }
}

TEST(git_cmd, test_diff_shape_flags_request_raw_output) {
  // These change the shape of git's raw output (diffstat, name lists)
  // the same way -p does — RTK's injected --pretty=format markers
  // can't coexist with them, so they must stay on the raw path too.
  for (const std::string_view flag :
       {"--dirstat", "--dirstat=files", "--name-only", "--name-status", "--numstat", "--raw",
        "--shortstat", "--stat", "--stat=80", "--summary"}) {
    const std::vector<std::string> args = {std::string(flag)};
    EXPECT_TRUE(detail::requests_raw_log_output(args))
        << flag << " changes output shape and should request raw output";
  }
}

TEST(git_cmd, test_stat_parameters_and_dirstat_synonyms_take_the_raw_route) {
  const std::vector<std::vector<std::string>> raw_everywhere = {
      {"--stat-width=60"},      {"--stat-width", "60"},
      {"--stat-count=1"},       {"--stat-name-width=10"},
      {"--stat-graph-width=10"}, {"--dirstat-by-file"},
      {"--dirstat-by-file=10"}, {"--cumulative"},
  };
  for (const std::vector<std::string>& args : raw_everywhere) {
    EXPECT_TRUE(detail::requests_raw_log_output(args)) << "log " << debug_args(args);
    EXPECT_TRUE(show_args_want_raw_shape(args)) << "show " << debug_args(args);
    EXPECT_TRUE(diff_args_want_raw_shape(args)) << "diff " << debug_args(args);
  }

  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{{"-z"},
                                                                                    {"-1z"}}) {
    EXPECT_FALSE(detail::requests_raw_log_output(args)) << "log " << debug_args(args);
    EXPECT_TRUE(show_args_want_raw_shape(args)) << "show " << debug_args(args);
    EXPECT_TRUE(diff_args_want_raw_shape(args)) << "diff " << debug_args(args);
  }

  const std::vector<std::string> dd = {"--dd"};
  EXPECT_TRUE(detail::requests_raw_log_output(dd));
  EXPECT_FALSE(show_args_want_raw_shape(dd));
  EXPECT_FALSE(diff_args_want_raw_shape(dd));

  // A value, not the flag: `--grep --cumulative` searches messages for the string.
  const std::vector<std::string> grep_cumulative = {"--grep", "--cumulative"};
  EXPECT_FALSE(detail::requests_raw_log_output(grep_cumulative));
}

TEST(git_cmd, test_output_indicators_are_raw_for_show_and_diff_only) {
  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
           {"--output-indicator-new=X"},
           {"--output-indicator-old", "Y"},
           {"--output-indicator-context=Z"},
       }) {
    EXPECT_FALSE(detail::requests_raw_log_output(args)) << "log " << debug_args(args);
    EXPECT_TRUE(show_args_want_raw_shape(args)) << "show " << debug_args(args);
    EXPECT_TRUE(diff_args_want_raw_shape(args)) << "diff " << debug_args(args);
  }
}

TEST(git_cmd, a_short_h_asks_for_usage_but_a_value_or_pathspec_does_not) {
  const std::vector<std::vector<std::string>> cases = {
      {"-hp"}, {"-p", "-h"}, {"-p"}, {"--grep", "-h"}, {"--grep=-h"}, {"-p", "--", "-h"},
  };
  const bool expected[6] = {true, true, false, false, false, false};
  for (size_t i = 0; i < cases.size(); i++) {
    EXPECT_EQ(detail::asks_for_usage(detail::tokenize_log_args(cases[i])), expected[i])
        << debug_args(cases[i]);
  }
}

TEST(git_cmd, test_diff_show_raw_shape_excludes_patch_flags) {
  for (const std::string_view flag : {"--patch", "-p", "-u"}) {
    const std::vector<std::string> args = {std::string(flag)};
    EXPECT_TRUE(!show_args_want_raw_shape(args) &&
                !diff_args_want_raw_shape(args))
        << flag << " must stay on diff/show's compact path, not the raw passthrough path";
  }
}

TEST(git_cmd, show_raw_shapes_share_no_flag_with_the_patch_arms) {
  for (const Flag* flag :
       {&detail::DD, &detail::DIFF_MERGES, &detail::PATCH, &detail::PATCH_U, &detail::UNIFIED}) {
    bool found = false;
    for (const Flag& shape : detail::SHOW_RAW_SHAPES) {
      if (shape == *flag) found = true;
    }
    EXPECT_FALSE(found) << flag->to_string_debug();
  }
}

TEST(git_cmd, test_diff_show_raw_shape_still_includes_other_shape_flags) {
  for (const std::string_view flag :
       {"--dirstat", "--name-only", "--name-status", "--numstat", "--patch-with-raw",
        "--patch-with-stat", "--raw", "--shortstat", "--stat", "--summary"}) {
    const std::vector<std::string> args = {std::string(flag)};
    EXPECT_TRUE(show_args_want_raw_shape(args) && diff_args_want_raw_shape(args))
        << flag << " changes output shape and should still request the raw passthrough path";
  }
}

TEST(git_cmd, test_diff_shape_flag_as_value_of_grep_is_not_misdetected) {
  // `git log --grep --stat` searches for the literal string
  // "--stat"; git consumes it as --grep's value, not the --stat flag.
  const std::vector<std::string> args = {"--grep", "--stat"};
  EXPECT_FALSE(detail::requests_raw_log_output(args))
      << "--stat as the value of --grep should stay on the filtered path";
}

TEST(git_cmd, test_patch_flag_as_value_of_grep_is_not_misdetected) {
  // `git log --grep -p` searches commit messages for the literal
  // string "-p"; git does not treat it as the patch flag.
  for (const std::string_view opt :
       {"--author", "--committer", "--diff-algorithm", "--diff-filter", "--grep", "-G", "-S"}) {
    const std::vector<std::string> args = {std::string(opt), "-p"};
    EXPECT_FALSE(detail::requests_raw_log_output(args))
        << "-p as the value of " << opt << " should stay on the filtered path";
  }
}

TEST(git_cmd, test_patch_flag_still_detected_after_value_taking_option) {
  // The value-taking option consumes only its own value token;
  // a genuine -p later in the args still triggers the raw path.
  const std::vector<std::string> args = {"--grep", "fix", "-p"};
  EXPECT_TRUE(detail::requests_raw_log_output(args))
      << "a real -p after --grep's value should still request raw output";
}

TEST(git_cmd, test_optional_value_options_do_not_consume_next_token) {
  // These options only take an attached value (-U3, --unified=3, --expand-tabs=4,
  // --max-parents=2); a bare separate token after them is not their value.
  for (const std::string_view opt :
       {"-U", "--unified", "--expand-tabs", "--max-parents", "--min-parents"}) {
    const std::vector<std::string> args = {std::string(opt), "-p"};
    EXPECT_TRUE(detail::requests_raw_log_output(args))
        << "a real -p after " << opt << " should still request raw output";
  }
}

TEST(git_cmd, test_glued_diff_shape_short_flag_is_not_misread_as_a_limit) {
  // -M/-C/-B/-U take only an attached optional numeric value ("-M50"); the "50" must not
  // decompose into a stray digit-run token misread as a "-5" limit flag.
  for (const std::string_view glued : {"-M50", "-C5", "-B10", "-U3"}) {
    const std::vector<std::string> args = {std::string(glued)};
    EXPECT_EQ(detail::parse_user_limit(args), std::nullopt)
        << glued << " must not be misread as a commit-count limit";
  }
}

TEST(git_cmd, test_clustered_short_flag_does_not_consume_separate_value) {
  // `-n 2` consumes the separate "2", but clustered with another short flag (`-cn 2`),
  // -n's value is only the (empty) remainder of the same arg, never the next token.
  {
    const std::vector<std::string> args = {"-cn", "2"};
    EXPECT_EQ(detail::parse_user_limit(args), std::nullopt)
        << "-n clustered with -c must not consume \"2\" as its value";
  }
  // The bare, standalone form must still work as documented.
  const std::vector<std::string> args = {"-n", "2"};
  EXPECT_EQ(detail::parse_user_limit(args), std::optional<size_t>(2));
}

TEST(git_cmd, test_rename_limit_takes_its_value_inside_a_cluster) {
  // `-l` is the rename limit and takes the next argument wherever it sits in a cluster.
  // git 2.53 runs `git log -p -wl 100` and `git show -wl 100` with 100 as the limit, and
  // a 100 read as a pathspec would get RTK's own flags spliced in front of it. After
  // `-c`, `-m` or `-t` git reads the 100 as a revision and exits 128, which RTK passes
  // on; RTK does not model that split.
  {
    const std::vector<std::string> args = {"-wl", "100"};
    const std::vector<Token> log = detail::tokenize_log_args(args);
    const std::vector<Token> diff = detail::tokenize_diff_args(args);
    for (const std::vector<Token>* tokens : {&log, &diff}) {
      EXPECT_EQ((*tokens)[1].text, "l");
      EXPECT_EQ((*tokens)[1].value(*tokens), std::optional<std::string_view>("100"));
      EXPECT_FALSE((*tokens)[2].is_free_positional());
    }
  }

  // Options git's own completion helper lists as value-taking that RTK had missed: their
  // values were read as free positionals, which is what the project-path and pathspec
  // logic keys on.
  for (const std::string_view opt :
       {"ignore-matching-lines", "stat-graph-width", "max-age", "min-age"}) {
    const std::vector<std::string> args = {fmt::format("--{}", opt), "x", "HEAD"};
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    EXPECT_EQ(tokens[0].value(tokens), std::optional<std::string_view>("x"))
        << " --" << opt;
    EXPECT_FALSE(tokens[1].is_free_positional())
        << "--" << opt << "'s value must not read as a positional";
  }
}

TEST(git_cmd, test_patch_shape_removal_keeps_the_rest_of_a_cluster) {
  // Every short flag in `-pl` shares one source_index, so dropping the whole arg took
  // `-l` with it and left its `100` behind as a bogus revision.
  const auto rebuild = [](const std::vector<std::string>& args) -> std::vector<std::string> {
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    return detail::args_without_patch_shape(args, tokens);
  };

  EXPECT_EQ(rebuild({"-pl", "100"}), (std::vector<std::string>{"-l", "100"}));
  EXPECT_EQ(rebuild({"-pw"}), (std::vector<std::string>{"-w"}));
  EXPECT_EQ(rebuild({"-wU2"}), (std::vector<std::string>{"-w"}));
  EXPECT_EQ(rebuild({"-p"}), (std::vector<std::string>{}));
  // Nothing to strip: flags and positionals pass through untouched.
  EXPECT_EQ(rebuild({"-w", "HEAD~1", "f.txt"}),
            (std::vector<std::string>{"-w", "HEAD~1", "f.txt"}));
  EXPECT_EQ(rebuild({"--author", "-p"}), (std::vector<std::string>{"--author", "-p"}));
}

TEST(git_cmd, test_stat_step_retokenizes_after_dropping_oneline) {
  // The stat step drops `--oneline` and then strips patch-shape flags. Both steps read
  // token indices, and the first shifts them, so the second must re-tokenize or it
  // deletes the argument that inherited the patch flag's index -- here the revision.
  const std::vector<std::string> args = {"--oneline", "-p", "deadbee"};
  const std::vector<Token> tokens = detail::tokenize_log_args(args);
  const std::vector<std::string> stat_args = detail::args_without_oneline(args, tokens);
  EXPECT_EQ(stat_args, (std::vector<std::string>{"-p", "deadbee"}));

  const std::vector<Token> stat_tokens = detail::tokenize_log_args(stat_args);
  EXPECT_EQ(detail::args_without_patch_shape(stat_args, stat_tokens),
            (std::vector<std::string>{"deadbee"}))
      << "the revision must survive; only the patch flag is dropped";
  EXPECT_EQ(detail::args_without_patch_shape(stat_args, tokens), (std::vector<std::string>{"-p"}))
      << "stale indices invert the result: revision dropped, patch flag kept";
}

TEST(git_cmd, test_diff_header_drops_the_users_patch_flags) {
  // git takes the last shape flag and accepts options after a revision, so a `-p`
  // written there outranks RTK's header flags wherever they are placed -- the header
  // then carried the whole patch and RTK printed it again, compacted.
  {
    const std::vector<std::string> args = {"HEAD~1", "-p"};
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    EXPECT_EQ(detail::args_without_patch_shape(args, tokens), (std::vector<std::string>{"HEAD~1"}));
  }

  for (const std::string_view flag :
       {"-p", "-u", "--patch", "-U5", "-W", "--function-context"}) {
    const std::vector<std::string> args = {std::string(flag)};
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    EXPECT_TRUE(detail::args_without_patch_shape(args, tokens).empty()) << flag;
  }
  // A flag that only tunes the diff must survive into the header.
  {
    const std::vector<std::string> args = {"-w"};
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    EXPECT_EQ(detail::args_without_patch_shape(args, tokens), (std::vector<std::string>{"-w"}));
  }
}

TEST(git_cmd, test_suppression_flags_are_raw_for_diff_but_compact_for_show) {
  // `-s` asks diff for no body (nothing to compact) but asks show for the commit
  // summary, which is exactly what the compact form prints.
  for (const std::string_view flag : {"-s", "--no-patch"}) {
    const std::vector<std::string> args = {std::string(flag)};
    const std::vector<Token> diff = detail::tokenize_diff_args(args);
    EXPECT_TRUE(detail::suppresses_diff_body(diff)) << flag;
    const std::vector<Token> show = detail::tokenize_log_args(args);
    EXPECT_FALSE(show_args_want_raw_shape(args))
        << flag << " must stay on show's compact path";
    EXPECT_TRUE(detail::body_is_suppressed(show)) << flag;
  }
  // --check replaces the body with a whitespace report in both.
  const std::vector<std::string> check = {"--check"};
  EXPECT_TRUE(show_args_want_raw_shape(check));
  EXPECT_TRUE(diff_args_want_raw_shape(check));
}

TEST(git_cmd, test_quiet_is_raw_for_diff_but_compact_for_show) {
  // git 2.53: `git diff --quiet` prints nothing and exits 1 on a difference, so it takes
  // the raw route for its exit code. `git show --quiet` exits 0 and prints the commit
  // header, as `-s`/`--no-patch` do.
  const std::vector<std::string> args = {"--quiet"};
  const std::vector<Token> diff = detail::tokenize_diff_args(args);
  EXPECT_TRUE(diff_args_want_raw_shape(args)) << "diff needs the exit code";
  EXPECT_TRUE(detail::suppresses_diff_body(diff));
  const std::vector<Token> show = detail::tokenize_log_args(args);
  EXPECT_FALSE(show_args_want_raw_shape(args))
      << "show's --quiet renders as the compact summary";
  EXPECT_TRUE(detail::body_is_suppressed(show));
}

TEST(git_cmd, test_dash_q_is_quiet_for_log_and_show_but_not_for_diff) {
  // `git log -h` and `git show -h` list `-q, --[no-]quiet  suppress diff output`;
  // `git diff -h` lists no `-q`, and `git diff -q` prints the patch and exits 0 (git 2.53).
  EXPECT_EQ(detail::LOG_GRAMMAR.flag(TokenKind::Short, "q"),
            detail::LOG_GRAMMAR.flag(TokenKind::Long, "quiet"))
      << "-q and --quiet are one flag under log and show";
  EXPECT_EQ(detail::DIFF_GRAMMAR.flag(TokenKind::Short, "q"), nullptr);

  // `git show -q` prints the commit header and no diffstat, as `git show --quiet` does.
  const std::vector<std::string> args = {"-q"};
  const std::vector<Token> show = detail::tokenize_log_args(args);
  EXPECT_FALSE(show_args_want_raw_shape(args));
  EXPECT_TRUE(detail::body_is_suppressed(show));

  // Under diff `-q` suppresses nothing and takes no raw route.
  const std::vector<Token> diff = detail::tokenize_diff_args(args);
  EXPECT_FALSE(detail::suppresses_diff_body(diff));
  EXPECT_FALSE(diff_args_want_raw_shape(args));
}

TEST(git_cmd, test_raw_log_passthrough_keeps_rtks_default_limit) {
  const auto built = [](const std::vector<std::string>& args) -> std::vector<std::string> {
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    EXPECT_TRUE(detail::requests_raw_log_output(args)) << debug_args(args) << " must route raw";
    return detail::raw_log_passthrough_args(args, detail::raw_log_is_capped(tokens));
  };

  // The limit precedes every user argument. git rejects an option that follows a
  // positional -- "fatal: -10 option must come before non-option arguments" -- and a
  // pathspec needs no `--` to be a positional, so anchoring on the boundary is not enough.
  EXPECT_EQ(built({"-p"}), (std::vector<std::string>{"log", "-10", "-p"}));
  EXPECT_EQ(built({"-p", "src/main.rs"}), (std::vector<std::string>{"log", "-10", "-p", "src/main.rs"}))
      << "a bare pathspec still has to come after the limit";
  EXPECT_EQ(built({"--stat", "--", "src/main.rs"}),
            (std::vector<std::string>{"log", "-10", "--stat", "--", "src/main.rs"}));

  // A limit the user set is left alone, in every spelling has_limit_flag knows.
  const std::vector<std::vector<std::string>> limits = {
      {"-5"}, {"-n", "5"}, {"--max-count=5"}};
  for (const std::vector<std::string>& limit : limits) {
    std::vector<std::string> args = {"-p"};
    args.insert(args.end(), limit.begin(), limit.end());
    const std::vector<std::string> got = built(args);
    bool carries_default = false;
    for (const std::string& arg : got) {
      if (arg == detail::DEFAULT_LOG_LIMIT_ARG) carries_default = true;
    }
    EXPECT_FALSE(carries_default)
        << debug_args(args) << " already names a limit, got " << debug_args(got);
  }
}

TEST(git_cmd, test_show_keeps_compacting_under_oneline) {
  const auto gate = [](const std::vector<std::string>& args) {
    return detail::show_wants_format(detail::tokenize_log_args(args));
  };
  // The user's own format displaces RTK's summary entirely: nothing to compact around.
  EXPECT_TRUE(gate({"--pretty=format:%H"}));
  EXPECT_TRUE(gate({"--format=%H"}));
  // `--oneline` only outranks RTK's own one-line summary. Compaction stays on, or one
  // display flag turns the whole command into a raw passthrough.
  EXPECT_FALSE(gate({"--oneline"}));
  EXPECT_FALSE(gate({}));
}

TEST(git_cmd, test_body_suppression_follows_gits_last_flag_wins) {
  // git 2.53: `git show -s -p` prints the diff, `git show -p -s` does not. Taking the
  // suppressors order-independently swallowed a patch the user asked for last.
  // `-q`/`--quiet` is not in the last-wins group: git show ignores it for shape
  // whenever a patch is requested, from either side, and honours it only when nothing
  // else asked for output. Every row measured against git 2.53.
  const std::vector<std::pair<std::vector<std::string>, bool>> cases = {
      {{"-s"}, true},
      {{"--no-patch"}, true},
      {{"--quiet"}, true},
      {{"-q"}, true},
      {{"-q", "-p"}, false},
      {{"-p", "-q"}, false},
      {{"-q", "-s", "-p"}, false},
      {{"-s", "-p"}, false},
      {{"-p", "-s"}, true},
      {{"--no-patch", "--patch"}, false},
      {{"--patch", "--no-patch"}, true},
      {{"--quiet", "-p"}, false},
      {{"-p", "--quiet"}, false},
      {{"--quiet", "-U0"}, false},
      {{"-U0", "--quiet"}, false},
      {{"--quiet", "-s", "-p"}, false},
      {{"-p", "-s", "--quiet"}, true},
  };
  for (const auto& [args, expected] : cases) {
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    EXPECT_EQ(detail::body_is_suppressed(tokens), expected) << debug_args(args);
  }
}

TEST(git_cmd, test_raw_log_limit_leaves_an_explicitly_bounded_walk_alone) {
  const auto built = [](const std::vector<std::string>& args) {
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    const std::vector<std::string> got =
        detail::raw_log_passthrough_args(args, detail::raw_log_is_capped(tokens));
    for (const std::string& arg : got) {
      if (arg == detail::DEFAULT_LOG_LIMIT_ARG) return true;
    }
    return false;
  };
  // A revision range is an exact bound the user chose; capping it takes away what they
  // asked for -- `git log -p HEAD~15..HEAD` came back with 10 of the 15.
  EXPECT_FALSE(built({"-p", "HEAD~15..HEAD"}));
  EXPECT_FALSE(built({"-p", "HEAD~3...HEAD"}));
  EXPECT_FALSE(built({"-p", "origin/main..HEAD"}));
  // Unbounded still gets the limit, or a patch request prints the whole history.
  EXPECT_TRUE(built({"-p"}));
  EXPECT_TRUE(built({"-p", "HEAD"}));
  // A relative pathspec is not a range.
  EXPECT_TRUE(built({"-p", "../sibling"}));
  EXPECT_TRUE(built({"-p", "./a..b"}));
  // And an explicit limit still wins over both.
  EXPECT_FALSE(built({"-p", "-5"}));
}

TEST(git_cmd, test_line_prefix_takes_the_raw_route) {
  // It prefixes every output line, `diff --git` and `@@` markers included, so the
  // compaction parses nothing and printed a diffstat over an empty `Changes:` section.
  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
           {"--line-prefix=XX"},
           {"--line-prefix", "XX"},
           // git takes the next token as the value, so a following flag is the prefix text.
           {"--line-prefix", "--stat"},
       }) {
    EXPECT_TRUE(detail::requests_raw_log_output(args)) << debug_args(args) << " on log";
    EXPECT_TRUE(diff_args_want_raw_shape(args)) << debug_args(args) << " on diff";
  }
}

TEST(git_cmd, test_diff_merges_routes_by_the_format_it_names) {
  // Verified against git 2.53 on a conflict-resolved merge: every format but off/none
  // emits a patch, and only the combined ones use the two `@@@` marker columns.
  const auto route = [](const std::vector<std::string>& args) {
    return std::pair<bool, bool>(detail::requests_raw_log_output(args),
                                 show_args_want_raw_shape(args));
  };

  for (const std::string_view fmt : {"c", "cc", "combined", "dense-combined"}) {
    // Combined: raw for both -- compact_diff reads the two marker columns as one.
    EXPECT_EQ(route({fmt::format("--diff-merges={}", fmt)}), (std::pair<bool, bool>(true, true)))
        << "=" << fmt;
    // git takes the value as the next token too, and that spelling must route alike.
    EXPECT_EQ(route({"--diff-merges", std::string(fmt)}), (std::pair<bool, bool>(true, true)))
        << "separate " << fmt;
  }

  for (const std::string_view fmt :
       {"1", "first-parent", "m", "on", "r", "remerge", "separate"}) {
    // A single-column patch: log still cannot represent one, show's default already is
    // one, so the two subcommands disagree here on purpose.
    EXPECT_EQ(route({fmt::format("--diff-merges={}", fmt)}),
              (std::pair<bool, bool>(true, false)))
        << "=" << fmt;
    EXPECT_EQ(route({"--diff-merges", std::string(fmt)}), (std::pair<bool, bool>(true, false)))
        << "separate " << fmt;
  }

  for (const std::string_view fmt : {"none", "off"}) {
    // No patch at all, so nothing to escape the compact path for.
    EXPECT_EQ(route({fmt::format("--diff-merges={}", fmt)}),
              (std::pair<bool, bool>(false, false)))
        << "=" << fmt;
    EXPECT_EQ(route({"--diff-merges", std::string(fmt)}), (std::pair<bool, bool>(false, false)))
        << "separate " << fmt;
  }

  // No value is a git error either way; RTK must not read it as a patch request.
  EXPECT_EQ(route({"--diff-merges"}), (std::pair<bool, bool>(false, false)));
}

TEST(git_cmd, test_combined_diff_short_flag_is_raw_for_show_like_its_long_form) {
  // `-c` is `--cc`'s combined-diff form, not a redundant patch request: compact_diff
  // reads a combined diff's two marker columns as one, so `git show -c <merge>` came
  // back as `+54 -8` against git's own 156 insertions / 0 deletions.
  for (const std::string_view flag : {"-c", "--cc"}) {
    const std::vector<std::string> args = {std::string(flag)};
    EXPECT_TRUE(show_args_want_raw_shape(args)) << flag << " must take show's raw route";
    EXPECT_TRUE(diff_args_want_raw_shape(args)) << flag << " for diff too";
  }
  // The other short flags stay on the compact path: they only restate the default.
  for (const std::string_view flag : {"-p", "-u", "-U3"}) {
    const std::vector<std::string> args = {std::string(flag)};
    EXPECT_FALSE(show_args_want_raw_shape(args)) << flag;
  }
}

TEST(git_cmd, test_log_output_flags_are_not_a_patch_request) {
  // Neither changes `git log`'s output at all (byte-identical to plain `git log`
  // against git 2.53), so routing them raw skipped RTK's own -10 and printed the
  // entire history.
  for (const std::string_view flag : {"--exit-code", "-q", "--quiet"}) {
    const std::vector<std::string> args = {std::string(flag)};
    EXPECT_FALSE(detail::requests_raw_log_output(args))
        << flag << " leaves git log's output unchanged, so it has no shape to escape to";
  }
}

TEST(git_cmd, test_stat_header_flags_land_before_the_users_pathspec_boundary) {
  // `--no-patch --stat` after the user's `--` would be pathspecs, not options.
  {
    const std::vector<std::string> args = {"--", "src/"};
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    EXPECT_EQ(arg::injection_point(tokens, args.size()), 0u);
  }

  const std::vector<std::string> args = {"-p"};
  const std::vector<Token> tokens = detail::tokenize_log_args(args);
  EXPECT_EQ(arg::injection_point(tokens, args.size()), 1u);
}

TEST(git_cmd, test_blob_show_detection_ignores_flag_values_and_pathspecs) {
  // Only a free positional before `--` can name a blob: `--author 'a:b'` is that flag's
  // value and `-- a:b` is a pathspec, and neither should force raw passthrough.
  const auto blob = [](const std::vector<std::string>& args) -> bool {
    // The grammar run_show reads (`LOG_GRAMMAR`), where a clustered `-l` takes its
    // value.
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    for (const Token& t : arg::before_dashdash(tokens)) {
      if (t.is_free_positional() && detail::is_blob_show_arg(t.text)) return true;
    }
    return false;
  };

  EXPECT_TRUE(blob({"HEAD:src/main.rs"}));
  EXPECT_FALSE(blob({"--author", "a:b", "HEAD"}));
  EXPECT_FALSE(blob({"--", "a:b"}));
  EXPECT_FALSE(blob({"--pretty=format:%h"}));
}

TEST(git_cmd, test_status_compact_path_survives_a_bare_double_dash) {
  // `git status --` selects no pathspec, so it is `git status` -- and must keep the
  // compact porcelain path rather than falling through to git's prose output. The
  // separator has to be ignored wherever it sits, not only when it is the only token.
  EXPECT_TRUE(detail::uses_compact_status_path({}));
  EXPECT_TRUE(detail::uses_compact_status_path({"--"}));
  EXPECT_TRUE(detail::uses_compact_status_path({"-sb", "--"}));
  EXPECT_TRUE(detail::uses_compact_status_path({"-s", "-b", "--"}));
  EXPECT_TRUE(detail::uses_compact_status_path({"-sb"}));
  EXPECT_TRUE(detail::uses_compact_status_path({"-b"}));
  // A real pathspec still passes through.
  EXPECT_FALSE(detail::uses_compact_status_path({"--", "f.txt"}));
}

TEST(git_cmd, test_split_stash_region_keeps_the_boundary_out_of_the_subcommand) {
  // `git stash -- -p` is a pathspec, not interactive patch mode: the restored region
  // starts at the boundary, so nothing is taken as the subcommand.
  {
    const auto [subcommand, rest] = detail::split_stash_region({"--", "-p"});
    EXPECT_FALSE(subcommand.has_value());
    EXPECT_EQ(rest, (std::vector<std::string>{"--", "-p"}));
  }
  {
    const auto [subcommand, rest] = detail::split_stash_region({"show", "-p"});
    EXPECT_EQ(subcommand, std::optional<std::string>("show"));
    EXPECT_EQ(rest, (std::vector<std::string>{"-p"}));
  }
  {
    const auto [subcommand, rest] = detail::split_stash_region({"push", "--", "file.txt"});
    EXPECT_EQ(subcommand, std::optional<std::string>("push"));
    EXPECT_EQ(rest, (std::vector<std::string>{"--", "file.txt"}));
  }
  {
    const auto [subcommand, rest] = detail::split_stash_region({"-p"});
    EXPECT_FALSE(subcommand.has_value());
    EXPECT_EQ(rest, (std::vector<std::string>{"-p"}));
  }
}

TEST(git_cmd, test_stash_show_wants_patch_ignores_dash_p_pathspec_after_double_dash) {
  const auto wants_patch = [](const std::vector<std::string>& args) {
    return detail::stash_show_wants_patch(detail::tokenize_stash_show_args(args));
  };
  // A pathspec literally named "-p" after `--` must not be mistaken for the flag.
  EXPECT_FALSE(wants_patch({"--", "-p"}));
  EXPECT_TRUE(wants_patch({"-p"}));
  EXPECT_TRUE(wants_patch({"--patch"}));
}

TEST(git_cmd, test_stash_show_value_options_take_the_next_flag) {
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{{"--author", "-p"}, {"--grep", "-p"}}) {
    EXPECT_FALSE(detail::stash_show_wants_patch(detail::tokenize_stash_show_args(args)))
        << debug_args(args);
  }
  {
    const std::vector<std::string> args = {"--author", "--word-diff"};
    EXPECT_FALSE(detail::emits_word_diff(detail::tokenize_stash_show_args(args)));
  }
  const std::vector<std::string> args = {"--word-diff"};
  EXPECT_TRUE(detail::emits_word_diff(detail::tokenize_stash_show_args(args)));
}

TEST(git_cmd, test_stash_show_reads_dash_u_as_include_untracked) {
  const Flag* untracked = detail::STASH_SHOW_GRAMMAR.flag(TokenKind::Short, "u");
  ASSERT_TRUE(untracked != nullptr);
  EXPECT_EQ(untracked, detail::STASH_SHOW_GRAMMAR.flag(TokenKind::Long, "include-untracked"));

  const auto wants_patch = [](const std::vector<std::string>& args) {
    return detail::stash_show_wants_patch(detail::tokenize_stash_show_args(args));
  };
  EXPECT_FALSE(wants_patch({"-u"}));
  EXPECT_TRUE(wants_patch({"-u", "-p"}));
  EXPECT_TRUE(wants_patch({"-up"}));
}

TEST(git_cmd, test_has_limit_flag_ignores_a_clustered_n_with_no_captured_value) {
  // A clustered "n" with no captured value (e.g. "-cn") must not count as a limit.
  {
    const std::vector<std::string> args = {"-cn", "2"};
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    EXPECT_FALSE(detail::has_limit_flag(tokens));
  }
  // The bare, standalone form still counts.
  {
    const std::vector<std::string> args = {"-n", "2"};
    const std::vector<Token> tokens = detail::tokenize_log_args(args);
    EXPECT_TRUE(detail::has_limit_flag(tokens));
  }
  // `--max-count` counts in every spelling, `-N` too; `-n` is its short spelling.
  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
           {"--max-count"}, {"--max-count=3"}, {"-20"}, {"-n3"}}) {
    EXPECT_TRUE(detail::has_limit_flag(detail::tokenize_log_args(args))) << debug_args(args);
  }
  EXPECT_EQ(detail::LOG_GRAMMAR.flag(TokenKind::Short, "n"),
            detail::LOG_GRAMMAR.flag(TokenKind::Long, "max-count"));
}

TEST(git_cmd, filtered_probe_puts_rtks_no_merges_ahead_of_every_user_argument) {
  // Two failures ride on the position, not on the presence. Behind a bare pathspec git
  // refuses the whole command -- "option '--no-merges' must come before non-option
  // arguments" -- and the probe reports nothing. Behind a `--` it does not error at
  // all: git reads it as a second pathspec, and the probe quietly measures a walk with
  // the merges still in it.
  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
           {"f.txt"}, {"--", "f.txt"}, {"--oneline", "f.txt"}}) {
    const std::vector<std::string> built = detail::filtered_probe_args(args, false);
    EXPECT_EQ(built.empty() ? std::optional<std::string>() : std::optional<std::string>(built[0]),
              std::optional<std::string>("--no-merges"))
        << debug_args(args) << " must carry RTK's --no-merges first, got " << debug_args(built);
    const std::vector<std::string> tail(built.begin() + 1, built.end());
    EXPECT_EQ(tail, args) << debug_args(args) << " must be forwarded intact";
  }
}

TEST(git_cmd, filtered_probe_leaves_no_merges_out_when_the_user_asked_for_merges) {
  const std::vector<std::string> args = {"--merges"};
  EXPECT_EQ(detail::filtered_probe_args(args, true), args);
}

TEST(git_cmd, log_wants_merges_holds_rtks_no_merges_back_for_every_merge_choice) {
  const auto wants = [](const std::vector<std::string>& args) {
    return detail::log_wants_merges(detail::tokenize_log_args(args));
  };
  // The user already chose: merges only, merges never, or at least two parents.
  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
           {"--merges"}, {"--min-parents=2"}, {"--min-parents=3"}, {"--no-merges"}}) {
    EXPECT_TRUE(wants(args)) << debug_args(args);
  }
  // `--min-parents=1` does not ask for merges, so RTK's `--no-merges` still applies.
  EXPECT_FALSE(wants({"--min-parents=1"}));
  EXPECT_FALSE(wants({"--oneline"}));
}

// --- the commit-window helpers the Rust module defines at this point ---
//
// `super::LOG_ENTRY_START` and `super::LOG_ENTRY_MARKER` are the production constants.

/// What `%m` prints for a commit of a plain walk.
constexpr char32_t SIDE_MARK = '>';

/// The opening RTK's format gives a commit: the control character, a mark, the full object
/// name and a space.
std::string opening_marked(char32_t mark, std::string_view name) {
  return std::string(rtk::str::from_char(detail::LOG_ENTRY_START)) + rtk::str::from_char(mark) +
         std::string(name) + " ";
}

std::string opening(size_t n) { return opening_marked(SIDE_MARK, fmt::format("{:040x}", n)); }

/// A commit as git prints it in RTK's format, without its opening.
std::string block(size_t n, std::string_view body) {
  return fmt::format("abc{} subject (1 day ago) <a>\n{}\n{}", n, body, detail::LOG_ENTRY_MARKER);
}

std::string entry(size_t n, std::string_view body) { return opening(n) + block(n, body); }

TEST(git_cmd, the_window_ends_where_the_commits_within_the_limit_end) {
  // RTK asks git for one commit past its limit and never renders it, so counting it on
  // the raw side of the ledger would credit RTK with compressing its own request.
  const auto run = [](size_t commits) {
    std::vector<std::string> parts;
    for (size_t n = 0; n < commits; n++) parts.push_back(entry(n, ""));
    return fmt::format("{}", fmt::join(parts, "\n"));
  };
  const std::string walk = run(3);
  const std::string overfetched = fmt::format("{}\n{}", walk, entry(3, ""));
  std::vector<std::string> blocks;
  for (size_t n = 0; n < 3; n++) blocks.push_back(block(n, ""));
  const std::string shown = fmt::format("{}", fmt::join(blocks, "\n"));

  {
    const detail::LogWindow window = detail::entries_window(overfetched, 3, false);
    EXPECT_TRUE(window.past);
    EXPECT_EQ(window.shown, shown);
  }
  // A walk that ended on its own is left whole.
  {
    const detail::LogWindow window = detail::entries_window(walk, 3, false);
    EXPECT_FALSE(window.past);
    EXPECT_EQ(window.shown, shown);
  }
  {
    const detail::LogWindow window = detail::entries_window("", 3, false);
    EXPECT_FALSE(window.past);
    EXPECT_EQ(window.shown, "");
  }
}

TEST(git_cmd, a_oneline_run_is_cut_at_its_limit_th_line) {
  const std::string run = "aaaa111 one\nbbbb222 two\ncccc333 three\n";
  {
    const std::optional<detail::LogWindow> window = detail::oneline_window(run, 2);
    ASSERT_TRUE(window.has_value()) << "every line is a commit's";
    EXPECT_TRUE(window->past);
    EXPECT_EQ(window->shown, "aaaa111 one\nbbbb222 two\n");
  }
  for (const size_t limit : {3u, 4u}) {
    const std::optional<detail::LogWindow> window = detail::oneline_window(run, limit);
    ASSERT_TRUE(window.has_value()) << "every line is a commit's";
    EXPECT_FALSE(window->past) << limit;
    EXPECT_EQ(window->shown, run) << limit;
  }
  {
    const std::optional<detail::LogWindow> window = detail::oneline_window("", 2);
    ASSERT_TRUE(window.has_value()) << "an empty run";
    EXPECT_FALSE(window->past);
    EXPECT_EQ(window->shown, "");
  }
  // A line that is not a commit's leaves the lines uncounted.
  EXPECT_FALSE(detail::oneline_window("aaaa111 one\n    a note\nbbbb222 two\n", 1).has_value());
}

TEST(git_cmd, a_oneline_entry_is_an_object_name_then_the_rest_of_the_line) {
  const std::vector<std::string> entries = {
      "aaaa111 subject\n",
      "aaaa111\n",
      "aaaa111",
      "aaaa111\trefs/heads/main subject\n",
      "aaaa111 (HEAD -> main) subject\r\n",
      "aaaa111\r\n",
      "^ aaaa111 outside the range\n",
      "\x1b[33maaaa111\x1b[m subject\n",
      "< aaaa111 left side\n",
      "> aaaa111 right side\n",
      "= aaaa111 patch-equivalent\n",
      "+ aaaa111 not equivalent\n",
  };
  for (const std::string& line : entries) {
    EXPECT_TRUE(detail::is_oneline_entry(line)) << rtk::str::debug(line);
  }
  const std::vector<std::string> others = {
      "aaa subject\n",
      "aaaa111x subject\n",
      "    Notes:\n",
      "| aaaa111 subject\n",
      "<aaaa111 subject\n",
      std::string("aaaa111 one") + std::string(1, '\0') + "bbbb222 two" + std::string(1, '\0'),
      "\n",
      "",
      fmt::format("{} subject\n", std::string(detail::SHA256_NAME_LEN + 1, 'a')),
  };
  for (const std::string& line : others) {
    EXPECT_FALSE(detail::is_oneline_entry(line)) << rtk::str::debug(line);
  }
}

TEST(git_cmd, only_a_run_of_one_line_per_commit_is_read_by_its_lines) {
  const auto reads = [](const std::vector<std::string>& args) {
    return detail::prints_one_line_per_commit(detail::tokenize_log_args(args));
  };
  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
           {"--oneline"},
           {"--pretty=oneline"},
           {"--format=oneline"},
           {"--pretty=format:%h", "--oneline"},
           {"--oneline", "--", "--graph"},
           {"--oneline", "--decorate", "--left-right"},
           {"--oneline", "-m", "--merges"},
       }) {
    EXPECT_TRUE(reads(args)) << debug_args(args);
  }
  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
           {},
           {"--pretty=short"},
           {"--oneline", "--pretty=format:%h"},
           {"--oneline", "--graph"},
           {"--oneline", "--notes"},
           {"--oneline", "--notes=review"},
           {"--oneline", "--show-notes"},
           {"--oneline", "--standard-notes"},
           {"--oneline", "--show-notes-by-default"},
           {"--oneline", "-z"},
           {"--oneline", "-pz"},
           {"--oneline", "-L1,3:f.txt"},
           {"--oneline", "-L", "1,3:f.txt"},
           {"--oneline", "--dd"},
           {"--oneline", "--stat-count=1"},
           {"--oneline", "--stat-width=60"},
           {"--oneline", "--stat-name-width=20"},
           {"--oneline", "--stat-graph-width=10"},
           {"--oneline", "-X"},
           {"--oneline", "--dirstat-by-file"},
           {"--oneline", "--cumulative"},
       }) {
    EXPECT_FALSE(reads(args)) << debug_args(args);
  }
}

TEST(git_cmd, text_after_a_commits_marker_is_not_a_commit) {
  // `--dirstat`, `--stat-count` and the like print after a commit's marker. Only an
  // opening starts a commit, and the text belongs to the commit it follows: the window
  // ends where the next one opens, and not at the marker.
  const auto dirstat_entry = [](size_t n) { return fmt::format("{}\n 100.0% d/\n", entry(n, "")); };
  std::vector<std::string> parts;
  for (size_t n = 0; n < 3; n++) parts.push_back(dirstat_entry(n));
  const std::string three = fmt::format("{}", fmt::join(parts, "\n"));
  EXPECT_FALSE(detail::entries_window(three, 3, false).past);
  const std::string walk = fmt::format("{}\n{}", three, dirstat_entry(3));
  const detail::LogWindow window = detail::entries_window(walk, 3, false);
  EXPECT_TRUE(window.past);
  const std::string tail = fmt::format("{}\n 100.0% d/\n", detail::LOG_ENTRY_MARKER);
  EXPECT_TRUE(rtk::str::ends_with(window.shown, std::string_view(tail)))
      << rtk::str::debug(window.shown);
  EXPECT_FALSE(has(window.shown, "abc3"));
}

TEST(git_cmd, a_message_quoting_the_marker_is_a_cut_only_when_the_render_drops_a_commit) {
  // The quoted marker splits one commit across two blocks, which pushes the commits after
  // it out of the window. Quoted by the last commit it costs nothing; quoted before it,
  // the last commit is one the render really does drop.
  const auto quoted_entry = [](size_t n, std::string_view body) {
    return fmt::format("{}\n", entry(n, body));
  };
  std::string quoting_last;
  std::string quoting_middle;
  for (size_t n = 0; n < 3; n++) {
    quoting_last += quoted_entry(n, n == 2 ? detail::LOG_ENTRY_MARKER : "");
    quoting_middle += quoted_entry(n, n == 1 ? detail::LOG_ENTRY_MARKER : "");
  }
  EXPECT_FALSE(detail::entries_window(quoting_last, 3, false).past);
  EXPECT_TRUE(detail::entries_window(quoting_middle, 3, false).past);
}

TEST(git_cmd, the_character_that_opens_a_commit_is_content_anywhere_else) {
  // A file's lines come out of `-L` and a message's out of `%b`, so either can hold the
  // opening character. Only the whole opening, at the start of a record between a marker
  // and the commit it opens, is one: it is the only thing stripped, and the only thing
  // that can be a commit past the limit.
  const auto body_entry = [](size_t n, std::string_view body) {
    return fmt::format("{}\n", entry(n, body));
  };
  const auto run = [&body_entry](size_t commits, std::string_view patch) {
    std::string out;
    for (size_t n = 0; n < commits; n++) out += body_entry(n, "");
    out += patch;
    return out;
  };
  const std::string side = rtk::str::from_char(SIDE_MARK);
  for (const bool graph : {false, true}) {
    // In the middle of a line.
    {
      const std::string patch = "\n+v1" + std::string(1, '\x01') + "x\n";
      const detail::LogWindow window = detail::entries_window(run(3, patch), 3, graph);
      EXPECT_FALSE(window.past) << "content after the last commit forged a cut";
      EXPECT_TRUE(has(window.shown, "+v1" + std::string(1, '\x01') + "x"))
          << rtk::str::debug(window.shown);
      EXPECT_TRUE(detail::entries_window(run(4, patch), 3, graph).past);
    }

    // At the start of a line a patch keeps: a context line, a removed one.
    {
      const std::string patch = "\n \x01" "a\n-\x01" "b\n+\x01" "c\n";
      const detail::LogWindow window = detail::entries_window(run(3, patch), 3, graph);
      EXPECT_FALSE(window.past) << "graph " << graph << ": " << rtk::str::debug(window.shown);
      EXPECT_TRUE(rtk::str::ends_with(window.shown, std::string_view(patch)))
          << rtk::str::debug(window.shown);
      const detail::LogWindow past_window = detail::entries_window(run(4, patch), 3, graph);
      EXPECT_TRUE(past_window.past);
      EXPECT_FALSE(has(past_window.shown, "abc3")) << rtk::str::debug(past_window.shown);
    }

    // Something that reads like an opening up to its object name.
    const std::string one = std::string(1, '\x01');
    for (const std::string& forged : std::vector<std::string>{
             one + side + std::string(39, 'a') + " x\n",
             one + side + std::string(41, 'a') + " x\n",
             one + side + std::string(40, 'A') + " x\n",
             one + side + std::string(40, 'a') + "x\n",
             one + "?" + std::string(40, 'a') + " x\n",
             one + side + std::string(63, 'a') + " x\n",
             one + std::string(40, 'a') + " x\n",
             one + "abc9 s\n",
         }) {
      const detail::LogWindow window = detail::entries_window(run(3, forged), 3, graph);
      EXPECT_FALSE(window.past) << "graph " << graph << ": " << rtk::str::debug(forged);
      EXPECT_TRUE(rtk::str::ends_with(window.shown, std::string_view(forged)))
          << rtk::str::debug(forged);
    }
  }

  // In a message, in the middle of a line or at the start of one.
  const std::string message_body = "line\x01" "x\n\x01" "second";
  {
    std::string walk;
    for (size_t n = 0; n < 3; n++) walk += body_entry(n, message_body);
    const detail::LogWindow window = detail::entries_window(walk, 3, false);
    EXPECT_FALSE(window.past);
    EXPECT_EQ(rtk::str::matches_count(window.shown, "\x01"), 6u);
    EXPECT_FALSE(has(window.shown, opening(0)));
  }

  // A whole opening quoted by a message belongs to the message: it is not stripped and
  // it is not a commit.
  {
    const std::string quoted = opening(9) + "quoted";
    for (const bool graph : {false, true}) {
      std::string walk;
      for (size_t n = 0; n < 3; n++) walk += body_entry(n, quoted);
      const detail::LogWindow window = detail::entries_window(walk, 3, graph);
      EXPECT_FALSE(window.past);
      EXPECT_EQ(rtk::str::matches_count(window.shown, quoted), 3u)
          << rtk::str::debug(window.shown);
    }
  }

  // A line that holds a whole opening, behind the rails the walk does not draw, is
  // content too; it takes the rails of `--graph` to be a commit.
  {
    const std::string railed = " " + opening(9) + "abc9 s\n";
    const detail::LogWindow window = detail::entries_window(run(3, railed), 3, false);
    EXPECT_FALSE(window.past);
    EXPECT_TRUE(rtk::str::ends_with(window.shown, std::string_view(railed)));
    EXPECT_TRUE(detail::entries_window(run(3, railed), 3, true).past);
  }
}

TEST(git_cmd, the_opening_survives_graph_rails_colour_and_nul_separators) {
  const std::string name(40, 'e');
  const auto open = [&name](char32_t mark) { return opening_marked(mark, name); };
  // `--graph` puts its rails ahead of every line, the opening's too.
  {
    const std::string graphed = fmt::format("* {}abc0 s\n| ---END---\n* {}abc1 s\n| ---END---\n",
                                            open('>'), open('>'));
    const detail::LogWindow window = detail::entries_window(graphed, 1, true);
    EXPECT_TRUE(window.past);
    EXPECT_EQ(window.shown, "* abc0 s\n| ---END---");
  }
  // Without `--graph` the same lines are not at the start of a record.
  {
    const std::string graphed = fmt::format("* {}abc0 s\n| ---END---\n* {}abc1 s\n| ---END---\n",
                                            open('>'), open('>'));
    EXPECT_FALSE(detail::entries_window(graphed, 1, false).past);
  }
  // A boundary commit is drawn `o`, and `--left-right` draws the side.
  for (const std::string_view rail : {"o", "<", ">", "="}) {
    const std::string graphed =
        fmt::format("* {}abc0 s\n---END---\n{} {}abc1 s\n---END---\n", open('>'), rail,
                    open('>'));
    EXPECT_TRUE(detail::entries_window(graphed, 1, true).past) << rail;
  }
  {
    const std::string coloured = fmt::format("\u001b[31m*\u001b[m {}abc0 s\n---END---\n", open('>'));
    EXPECT_EQ(detail::entries_window(coloured, 1, true).shown, "\u001b[31m*\u001b[m abc0 s\n---END---\n");
  }
  // `-z` ends a record with a NUL.
  {
    const std::string nul_separated = fmt::format("{}abc0 s\n---END---{}{}abc1 s\n---END---{}",
                                                  open('>'), '\0', open('<'), '\0');
    const detail::LogWindow window = detail::entries_window(nul_separated, 1, false);
    EXPECT_TRUE(window.past);
    EXPECT_EQ(window.shown, "abc0 s\n---END---");
    EXPECT_FALSE(detail::entries_window(nul_separated, 2, false).past);
  }
  // An object name is as long as the repository's format makes it.
  {
    const std::string sha256 =
        fmt::format("{}abc0 s\n---END---\n{}abc1 s\n---END---\n",
                    opening_marked('>', std::string(64, 'f')), opening_marked('>', std::string(64, 'f')));
    const detail::LogWindow window = detail::entries_window(sha256, 1, false);
    EXPECT_TRUE(window.past);
    EXPECT_EQ(window.shown, "abc0 s\n---END---");
  }
}

TEST(git_cmd, every_mark_git_prints_for_a_commit_opens_one) {
  const std::string name(40, 'b');
  const auto plain_entry = [](size_t n) { return fmt::format("{}\n", entry(n, "")); };
  std::string selected;
  for (size_t n = 0; n < 3; n++) selected += plain_entry(n);
  for (const char32_t mark : detail::OPENING_MARKS) {
    const std::string walk =
        fmt::format("{}{}{}\n", selected, opening_marked(mark, name), block(3, ""));
    const detail::LogWindow window = detail::entries_window(walk, 3, false);
    EXPECT_TRUE(window.past) << rtk::str::from_char(mark);
    EXPECT_FALSE(rtk::str::contains(window.shown, detail::LOG_ENTRY_START))
        << rtk::str::from_char(mark);
    EXPECT_FALSE(has(window.shown, "abc3")) << rtk::str::from_char(mark);
  }
}

TEST(git_cmd, only_the_opening_of_a_commit_is_stripped_from_what_follows_it) {
  // The shape `-L` prints after a commit: its lines, a context line, a removed one and an
  // added one, any of which may hold the opening character.
  const std::string patch = "\n \x01" "a\n-\x01" "b\n+v\x01" "x\n";
  const std::string run = entry(0, "") + patch;
  EXPECT_EQ(detail::without_openings(run, false), block(0, "") + patch);
}

TEST(git_cmd, a_log_size_run_is_not_fetched_past_the_limit) {
  const auto fetched = [](const std::vector<std::string>& args) {
    return detail::fetches_one_past_the_limit(
        {}, [](std::string_view) { return std::optional<std::string>(); },
        detail::tokenize_log_args(args));
  };
  EXPECT_TRUE(fetched({}));
  EXPECT_TRUE(fetched({"--stat"}));
  for (const std::string_view shape : {"--log-size", "--reverse", "--boundary", "--output=o.txt"}) {
    EXPECT_FALSE(fetched({std::string(shape)})) << shape;
  }
}

TEST(git_cmd, a_run_that_prints_text_ahead_of_a_commit_is_not_fetched_past_the_limit) {
  const auto fetched = [](const std::vector<std::string>& global,
                          const std::vector<std::pair<std::string, std::string>>& env,
                          const std::vector<std::string>& args) {
    const auto lookup = [&env](std::string_view name) -> std::optional<std::string> {
      for (const auto& [key, value] : env) {
        if (key == name) return value;
      }
      return std::nullopt;
    };
    return detail::fetches_one_past_the_limit(global, lookup, detail::tokenize_log_args(args));
  };
  for (const std::vector<std::string>& shape : std::vector<std::vector<std::string>>{
           {"--show-signature"},
           {"--show-linear-break"},
           {"--show-linear-break=--"},
       }) {
    EXPECT_FALSE(fetched({}, {}, shape)) << debug_args(shape);
  }
  EXPECT_FALSE(fetched({"-c", "log.showSignature=true"}, {}, {}));
  EXPECT_FALSE(fetched({"-clog.showsignature=1"}, {}, {}));
  EXPECT_FALSE(fetched({},
                       {{"GIT_CONFIG_COUNT", "2"},
                        {"GIT_CONFIG_KEY_0", "core.abbrev"},
                        {"GIT_CONFIG_KEY_1", "log.showSignature"}},
                       {}));
  EXPECT_FALSE(
      fetched({}, {{"GIT_CONFIG_PARAMETERS", "'log.showSignature=true'"}}, {}));
  // A word after `--` is a pathspec, and a config key that is not the verdict's is not it.
  EXPECT_TRUE(fetched({}, {}, {"--", "--show-signature"}));
  EXPECT_TRUE(fetched({"-c", "log.decorate=short"}, {}, {}));
  EXPECT_TRUE(fetched({},
                      {{"GIT_CONFIG_COUNT", "1"},
                       {"GIT_CONFIG_KEY_0", "log.decorate"},
                       {"GIT_CONFIG_VALUE_0", "log.showSignature"}},
                      {}));
  // A key past the count is not read.
  EXPECT_TRUE(fetched({},
                      {{"GIT_CONFIG_COUNT", "1"}, {"GIT_CONFIG_KEY_1", "log.showSignature"}}, {}));
  EXPECT_TRUE(fetched({}, {}, {"--graph"}));
}

// Whether the global options `global` turn the signature verdict on, in an environment that
// holds `env`.
bool signature_verdict(const std::vector<std::string>& global,
                       const std::vector<std::pair<std::string, std::string>>& env) {
  const auto lookup = [&env](std::string_view name) -> std::optional<std::string> {
    for (const auto& [key, value] : env) {
      if (key == name) return value;
    }
    return std::nullopt;
  };
  return detail::sets_signature_verdict(global, lookup);
}

TEST(git_cmd, a_config_value_git_reads_as_false_does_not_turn_the_signature_verdict_on) {
  for (const std::string_view value : {"false", "False", "no", "OFF", "0", "00", "-0", ""}) {
    const std::string setting = fmt::format("log.showSignature={}", value);
    EXPECT_FALSE(signature_verdict({"-c", setting}, {})) << setting;
  }
  for (const std::string_view value : {"true", "yes", "on", "1", "2", "maybe", " "}) {
    const std::string setting = fmt::format("log.showSignature={}", value);
    EXPECT_TRUE(signature_verdict({"-c", setting}, {})) << setting;
  }
  // The key is compared without regard to case, and a key with no value is a true one.
  EXPECT_TRUE(signature_verdict({"-c", "LOG.SHOWSIGNATURE=true"}, {}));
  EXPECT_TRUE(signature_verdict({"-c", "log.showsignature"}, {}));
  EXPECT_FALSE(signature_verdict({"-c", "log.decorate=short"}, {}));
}

TEST(git_cmd, the_signature_verdict_is_read_from_every_form_of_the_option) {
  EXPECT_TRUE(signature_verdict({"-clog.showSignature=true"}, {}));
  EXPECT_FALSE(signature_verdict({"-clog.showSignature=off"}, {}));
  EXPECT_TRUE(signature_verdict(
      {"-C", "repo", "-c", "core.abbrev=9", "-c", "log.showSignature=1"}, {}));
  // `--config-env` names a variable that holds the value.
  const auto sig = [](std::string_view value) {
    return std::vector<std::pair<std::string, std::string>>{{"SIG", std::string(value)}};
  };
  for (const std::vector<std::string>& global : std::vector<std::vector<std::string>>{
           {"--config-env=log.showSignature=SIG"},
           {"--config-env", "log.showSignature=SIG"},
       }) {
    EXPECT_TRUE(signature_verdict(global, sig("true"))) << debug_args(global);
    EXPECT_TRUE(signature_verdict(global, {})) << debug_args(global);
    EXPECT_FALSE(signature_verdict(global, sig("off"))) << debug_args(global);
  }
  EXPECT_FALSE(signature_verdict({"--config-env=log.decorate=SIG"}, sig("true")));
}

TEST(git_cmd, text_that_is_not_a_setting_does_not_turn_the_signature_verdict_on) {
  EXPECT_FALSE(signature_verdict({"-C", "/home/me/log.showsignature-notes"}, {}));
  EXPECT_FALSE(signature_verdict({"-C", "log.showSignature=true"}, {}));
  EXPECT_FALSE(signature_verdict({"--git-dir=/log.showSignature=true"}, {}));
  EXPECT_FALSE(signature_verdict({"--git-dir", "/x/log.showSignature"}, {}));
  EXPECT_FALSE(signature_verdict({"-c", "core.pager=log.showSignature=true"}, {}));
  EXPECT_FALSE(signature_verdict({"--no-pager"}, {}));
}

TEST(git_cmd, a_closing_newline_is_not_a_commit) {
  const auto bound = [](const std::vector<std::string>& args, std::string_view stdout_) {
    return detail::at_most_commits(stdout_, detail::tokenize_log_args(args));
  };
  // Forty-nine commits, each closed by a newline, are forty-nine and not fifty.
  {
    std::string forty_nine;
    for (size_t i = 0; i < 49; i++) forty_nine += fmt::format("abc{:04} s\n", i);
    EXPECT_EQ(bound({"--oneline"}, forty_nine), std::optional<size_t>(49));
  }
  {
    std::string fifty;
    for (size_t i = 0; i < 50; i++) fifty += fmt::format("abc{:04} s\n", i);
    EXPECT_EQ(bound({"--oneline"}, fifty), std::optional<size_t>(50));
  }
  EXPECT_EQ(bound({"--pretty=tformat:%h"}, "a\nb\n"), std::optional<size_t>(2));
  EXPECT_EQ(bound({"--format=%h"}, "a\nb\n"), std::optional<size_t>(2));
  EXPECT_EQ(bound({"--format=tformat:%h"}, "a\nb\n"), std::optional<size_t>(2));
  EXPECT_EQ(bound({"--pretty=%h"}, "a\nb\n"), std::optional<size_t>(2));
  // `--pretty=format:` leaves the last one open, and that is the same count.
  EXPECT_EQ(bound({"--pretty=format:%h"}, "a\nb\nc"), std::optional<size_t>(3));
  // `--format=format:` is the same format as `--pretty=format:`: the newline that ends
  // fifty commits rendered as no bytes is a separator, not a close.
  std::string forty_nine_newlines;
  for (size_t i = 0; i < 49; i++) forty_nine_newlines += "\n";
  EXPECT_EQ(bound({"--format=format:%b"}, forty_nine_newlines), std::optional<size_t>(50));
  EXPECT_EQ(bound({"--format=format:%h"}, "a\nb\nc"), std::optional<size_t>(3));
  // A newline at the end of it separates the last commit from nothing: fifty commits that
  // render as no bytes are forty-nine newlines.
  EXPECT_EQ(bound({"--pretty=format:"}, forty_nine_newlines), std::optional<size_t>(50));
  // A template that prints a newline of its own can only raise the bound.
  EXPECT_EQ(bound({"--pretty=format:%h"}, "a\n\nb\n"), std::optional<size_t>(4));
  EXPECT_EQ(bound({"--oneline"}, ""), std::optional<size_t>(0));
  EXPECT_EQ(bound({"--format="}, ""), std::nullopt);
}

TEST(git_cmd, a_format_is_classed_by_whether_git_closes_or_separates_its_commits) {
  const auto closes = [](const std::vector<std::string>& args) {
    return detail::newline_closes_each_commit(detail::tokenize_log_args(args));
  };
  // Every format git builds in ends a commit with a newline, by either flag.
  for (const std::string_view name : {"oneline", "short", "medium", "full", "fuller",
                                      "reference", "email", "mboxrd", "raw"}) {
    EXPECT_TRUE(closes({fmt::format("--pretty={}", name)})) << "--pretty=" << name;
    EXPECT_TRUE(closes({fmt::format("--format={}", name)})) << "--format=" << name;
  }
  EXPECT_TRUE(closes({"--oneline"}));
  EXPECT_TRUE(closes({"--pretty=tformat:%h"}));
  EXPECT_TRUE(closes({"--format=tformat:%h"}));
  EXPECT_TRUE(closes({"--format=%h"}));
  EXPECT_TRUE(closes({"--pretty=%h"}));
  // `format:` separates, whichever flag spells it.
  EXPECT_FALSE(closes({"--pretty=format:%h"}));
  EXPECT_FALSE(closes({"--format=format:%h"}));
  // A name git does not build in is a `pretty.<name>` alias, which may be either.
  EXPECT_FALSE(closes({"--pretty=changelog"}));
  EXPECT_FALSE(closes({"--pretty=ref"}));
  EXPECT_FALSE(closes({"--pretty=Reference"}));
  EXPECT_FALSE(closes({}));
  // The last format flag wins, as it does in git.
  EXPECT_FALSE(closes({"--oneline", "--pretty=format:%h"}));
  EXPECT_TRUE(closes({"--pretty=format:%h", "--pretty=reference"}));
}

TEST(git_cmd, git_refuses_from_128_up_and_runs_the_walk_below_it) {
  // 1 and 2 are what `--exit-code` and `--check` report on a walk git printed in full.
  for (const int32_t code : {0, 1, 2, 127}) {
    EXPECT_FALSE(detail::refused_by_git(code)) << code;
  }
  for (const int32_t code : {128, 129, 130, 255}) {
    EXPECT_TRUE(detail::refused_by_git(code)) << code;
  }
  // A git that crashed on Windows reports the NTSTATUS, which is negative.
  for (const int32_t code : {-1, -1073741819, INT32_MIN}) {
    EXPECT_TRUE(detail::refused_by_git(code)) << code;
  }
}

TEST(git_cmd, user_format_lines_are_cut_to_width_and_shown_up_to_the_limit) {
  std::string repeated;
  for (int i = 0; i < 30; i++) repeated += "word ";
  const std::string long_line = "    " + repeated;
  const std::string output =
      fmt::format("commit abc\n{}\nAuthor: t\ncommit def\n{}\n", long_line, long_line);
  const std::vector<std::string> stored = detail::format_user_log_lines(output, detail::LOG_LINE_WIDTH);
  EXPECT_EQ(stored.size(), 5u);
  for (const std::string& line : stored) {
    EXPECT_TRUE(rtk::str::char_count(line) <= detail::LOG_LINE_WIDTH);
  }
  EXPECT_TRUE(rtk::str::ends_with(stored[1], std::string_view("..."))) << rtk::str::debug(stored[1]);
  EXPECT_EQ(detail::shown_user_log_lines(stored, 3, false),
            (std::vector<std::string>(stored.begin(), stored.begin() + 3)));
  EXPECT_EQ(detail::shown_user_log_lines(stored, 3, true), stored);
}

TEST(git_cmd, test_real_flag_args_drops_value_taking_option_values) {
  // `--grep`'s value is not itself a flag and must not appear in the
  // filtered set, even when it looks like -N, --pretty, or --merges.
  const std::vector<std::string> args = {"--grep", "-5"};
  EXPECT_EQ(detail::real_flag_args(args), (std::vector<std::string>{"grep"}));
}

TEST(git_cmd, test_real_flag_args_keeps_limit_flag_drops_its_value) {
  {
    const std::vector<std::string> args = {"-n", "15"};
    EXPECT_EQ(detail::real_flag_args(args), (std::vector<std::string>{"n"}));
  }
  const std::vector<std::string> args = {"--max-count", "25"};
  EXPECT_EQ(detail::real_flag_args(args), (std::vector<std::string>{"max-count"}));
}

TEST(git_cmd, test_real_flag_args_keeps_genuine_flags) {
  const std::vector<std::string> args = {"--grep", "fix", "--oneline"};
  EXPECT_EQ(detail::real_flag_args(args), (std::vector<std::string>{"grep", "oneline"}));
}

TEST(git_cmd, test_grep_value_looking_like_limit_flag_is_not_misdetected) {
  // `git log --grep -5` searches commit messages for the literal
  // string "-5"; it is not a request to limit output to 5 commits.
  const std::vector<std::string> args = {"--grep", "-5"};
  {
    bool any_digit_run = false;
    for (const std::string& arg : detail::real_flag_args(args)) {
      if (arg::is_digit_run(arg)) any_digit_run = true;
    }
    EXPECT_FALSE(any_digit_run)
        << "-5 as the value of --grep should not be seen as a limit flag";
  }
  EXPECT_EQ(detail::parse_user_limit(args), std::nullopt)
      << "-5 as the value of --grep should not be parsed as a limit";
}

TEST(git_cmd, test_grep_value_looking_like_format_flag_is_not_misdetected) {
  // `git log --grep --pretty` searches for the literal string
  // "--pretty"; git consumes it as --grep's value, not a format flag.
  const std::vector<std::string> args = {"--grep", "--pretty"};
  bool contains_pretty = false;
  for (const std::string& arg : detail::real_flag_args(args)) {
    if (arg == "pretty") contains_pretty = true;
  }
  EXPECT_FALSE(contains_pretty)
      << "--pretty as the value of --grep should not be seen as a format flag";
}

TEST(git_cmd, test_grep_value_looking_like_merges_flag_is_not_misdetected) {
  // `git log --grep --merges` searches for the literal string
  // "--merges"; git consumes it as --grep's value, not --merges.
  const std::vector<std::string> args = {"--grep", "--merges"};
  bool contains_merges = false;
  for (const std::string& arg : detail::real_flag_args(args)) {
    if (arg == "merges") contains_merges = true;
  }
  EXPECT_FALSE(contains_merges)
      << "--merges as the value of --grep should not be seen as the --merges flag";
}

TEST(git_cmd, test_parse_user_limit_skips_foreign_option_values) {
  // A real limit later in the args is still found after a
  // value-taking option's value is skipped.
  const std::vector<std::string> args = {"--grep", "-5", "-20"};
  EXPECT_EQ(detail::parse_user_limit(args), std::optional<size_t>(20));
}

TEST(git_cmd, test_log_arg_tokens_stop_at_pathspec_separator) {
  // `git log -- -5` means "history for the path literally named -5",
  // not a limit flag — tokens after `--` must be ignored entirely.
  const std::vector<std::string> args = {"--", "-5"};
  EXPECT_TRUE(detail::real_flag_args(args).empty()) << "-5 after -- is a pathspec, not a flag";
  EXPECT_EQ(detail::parse_user_limit(args), std::nullopt)
      << "-5 after -- should not be parsed as a limit";
}

TEST(git_cmd, test_filter_log_output_token_savings) {
  // Simulate verbose git log output (default format with full metadata)
  std::vector<std::string> parts;
  for (int i = 0; i < 20; i++) {
    parts.push_back(fmt::format(
        "commit abc123{:02x}\nAuthor: User Name <user@example.com>\nDate:   Mon Mar 10 "
        "10:00:00 2026 +0000\n\n    fix: commit message number {}\n\n    Extended body with "
        "details about the change.\n",
        i, i));
  }
  const std::string input = fmt::format("{}", fmt::join(parts, "\n"));
  const std::string output = filter_log_output(input, 10, false);
  const double savings = 100.0 - (static_cast<double>(count_tokens(output)) /
                                      static_cast<double>(count_tokens(input)) *
                                  100.0);
  EXPECT_TRUE(savings >= 60.0)
      << fmt::format("Expected ≥60% token savings, got {:.1f}%", savings);
}

TEST(git_cmd, test_filter_status_with_args) {
  const std::string output =
      "On branch main\n"
      "Your branch is up to date with 'origin/main'.\n"
      "\n"
      "Changes not staged for commit:\n"
      "  (use \"git add <file>...\" to update what will be committed)\n"
      "  (use \"git restore <file>...\" to discard changes in working directory)\n"
      "\tmodified:   src/main.rs\n"
      "\n"
      "no changes added to commit (use \"git add\" and/or \"git commit -a\")\n";
  const std::string result = detail::filter_status_with_args(output);
  rtk::io::eprintln("Result:\n{}", result);
  EXPECT_TRUE(has(result, "On branch main"));
  EXPECT_TRUE(has(result, "modified:   src/main.rs"));
  EXPECT_FALSE(has(result, "(use \"git")) << "Result should not contain git hints";
}

TEST(git_cmd, test_filter_status_with_args_clean) {
  const std::string output = "nothing to commit, working tree clean\n";
  const std::string result = detail::filter_status_with_args(output);
  EXPECT_TRUE(has(result, "nothing to commit"));
}

TEST(git_cmd, test_filter_status_with_args_keeps_entries_after_clean_phrase_path) {
  // A path may spell git's clean-tree sentence; it must not end the listing.
  const std::string short_output =
      "?? \"nothing to commit, working tree clean\"\n?? zz-after.txt\n";
  const std::string short_result = detail::filter_status_with_args(short_output);
  EXPECT_TRUE(has(short_result, "?? zz-after.txt")) << short_result;

  const std::string long_output =
      "On branch main\n"
      "Untracked files:\n"
      "  (use \"git add <file>...\" to include in what will be committed)\n"
      "\tnothing to commit, working tree clean\n"
      "\tzz-after.txt\n"
      "\n"
      "nothing added to commit but untracked files present (use \"git add\" to track)\n";
  const std::string long_result = detail::filter_status_with_args(long_output);
  EXPECT_TRUE(has(long_result, "\tzz-after.txt")) << long_result;
}

TEST(git_cmd, test_filter_status_with_args_keeps_clean_phrase_path_line_verbatim) {
  // The status columns and indentation are part of the entry: trimmed, the unstaged
  // ` M` would read as a staged `M`, and the long-form path as git's own sentence.
  const std::string porcelain =
      " M \"nothing to commit, working tree clean\"\n M zz-after.txt\n";
  EXPECT_EQ(detail::filter_status_with_args(porcelain),
            " M \"nothing to commit, working tree clean\"\n M zz-after.txt");

  const std::string long_output =
      "On branch main\n"
      "Untracked files:\n"
      "  (use \"git add <file>...\" to include in what will be committed)\n"
      "\tnothing to commit, working tree clean\n"
      "\tzz-after.txt\n"
      "\n"
      "nothing added to commit but untracked files present (use \"git add\" to track)\n";
  const std::string result = detail::filter_status_with_args(long_output);
  EXPECT_TRUE(rtk::str::starts_with(
      result,
      std::string_view("On branch main\nUntracked files:\n\tnothing to commit, working tree "
                       "clean\n\tzz-after.txt")))
      << result;
}

TEST(git_cmd, test_filter_status_with_args_keeps_stash_summary_after_clean_tree) {
  // `git status --show-stash` prints its summary after the clean-tree sentence.
  const std::string raw =
      "On branch main\n"
      "Your branch is ahead of 'up' by 1 commit.\n"
      "  (use \"git push\" to publish your local commits)\n"
      "\n"
      "nothing to commit, working tree clean\n"
      "Your stash currently has 1 entry\n";
  EXPECT_EQ(detail::filter_status_with_args(raw),
            "On branch main\nYour branch is ahead of 'up' by 1 commit.\nnothing to commit, "
            "working tree clean\nYour stash currently has 1 entry");
}

TEST(git_cmd, test_filter_log_output_multibyte) {
  // Thai characters: each is 3 bytes. A line with >80 bytes but few chars
  std::string thai;
  for (int i = 0; i < 30; i++) thai += "ก";
  const std::string thai_msg = fmt::format("abc1234 {} (2 days ago) <author>", thai);
  const std::string result = filter_log_output(thai_msg, 10, false);
  // Should not panic
  EXPECT_TRUE(has(result, "abc1234"));
  // The line has 30 Thai chars + other text, so > 80 chars total
  // truncate_line now counts chars, not bytes
  // 30 Thai + ~33 other = 63 chars < 80 threshold, so no truncation
  EXPECT_TRUE(has(result, "abc1234"));
}

TEST(git_cmd, test_filter_log_output_emoji) {
  const std::string emoji_msg =
      "abc1234 🎉🎊🎈🎁🎂🎄🎃🎆🎇✨🎉🎊🎈🎁🎂🎄🎃🎆🎇✨ (1 day ago) <user>";
  const std::string result = filter_log_output(emoji_msg, 10, false);
  // Should not panic
  // 20 emoji + ~30 other chars = ~50 chars < 80, no truncation needed
  EXPECT_TRUE(has(result, "abc1234"));
}

TEST(git_cmd, test_format_status_output_thai_filename) {
  const std::string porcelain = "## main\n M สวัสดี.txt\n?? ทดสอบ.rs\n";
  const std::string result = format_status_output(porcelain);
  // Should not panic
  EXPECT_TRUE(has(result, "* main"));
  EXPECT_TRUE(has(result, "สวัสดี.txt"));
  EXPECT_TRUE(has(result, "ทดสอบ.rs"));
}

TEST(git_cmd, test_format_status_output_emoji_filename) {
  const std::string porcelain = "## main\nA  🎉-party.txt\n M 日本語ファイル.rs\n";
  const std::string result = format_status_output(porcelain);
  EXPECT_TRUE(has(result, "* main"));
}

// --- commit output parsing ---

TEST(git_cmd, test_parse_commit_output_normal) {
  const std::string_view line = "[main abc1234def] add feature";
  EXPECT_EQ(detail::parse_commit_output(line), "ok abc1234");
}

TEST(git_cmd, test_parse_commit_output_root_commit) {
  const std::string_view line = "[main (root-commit) abc1234def] initial commit";
  EXPECT_EQ(detail::parse_commit_output(line), "ok abc1234");
}

TEST(git_cmd, test_parse_commit_output_multibyte_branch) {
  const std::string_view line = "[分支名 abc1234def] 提交消息";
  EXPECT_EQ(detail::parse_commit_output(line), "ok abc1234");
}

TEST(git_cmd, test_parse_commit_output_thai_branch) {
  const std::string_view line = "[สาขา abc1234def] commit message";
  EXPECT_EQ(detail::parse_commit_output(line), "ok abc1234");
}

TEST(git_cmd, test_parse_commit_output_multibyte_prefix_does_not_panic) {
  EXPECT_EQ(detail::parse_commit_output("✅ lint passed]"), "ok");
  EXPECT_EQ(detail::parse_commit_output("→ hook] done"), "ok");
}

TEST(git_cmd, test_parse_commit_output_after_multibyte_hook_prefix) {
  EXPECT_EQ(detail::parse_commit_output("✅ [main abc1234def] add feature"), "ok abc1234");
}

TEST(git_cmd, test_parse_commit_output_replacement_char_prefix) {
  EXPECT_EQ(detail::parse_commit_output("\uFFFD" "oops]"), "ok");
}

TEST(git_cmd, test_parse_commit_output_close_before_open) {
  EXPECT_EQ(detail::parse_commit_output("] stray [main abc1234def]"), "ok");
}

TEST(git_cmd, test_parse_commit_output_no_bracket) {
  const std::string_view line = "some other output";
  EXPECT_EQ(detail::parse_commit_output(line), "ok");
}

TEST(git_cmd, test_parse_commit_output_short_hash) {
  // Hash shorter than 7 chars — treat as "ok" (no hash shown)
  const std::string_view line = "[main abc12] message";
  EXPECT_EQ(detail::parse_commit_output(line), "ok");
}

TEST(git_cmd, test_parse_commit_output_empty) {
  EXPECT_EQ(detail::parse_commit_output(""), "ok");
}

// --- commit outcome classification (issue #2494) ---

// `CommitOutcome` is `enum CommitOutcome { Ok(String), Failed(i32) }` in Rust — a
// `std::variant` of two structs in C++ (PORTING.md: "enums with data ... keep the variant
// names"). The alternative names and their fields are the header's to fix; these tests read
// the variant by index (Ok is the first alternative, as in the Rust declaration) so that
// only the field names are assumed.
TEST(git_cmd, test_classify_commit_success_extracts_hash) {
  const detail::CommitOutcome outcome =
      detail::classify_commit_outcome(true, "[main abc1234def] add feature", 0);
  ASSERT_EQ(outcome.index(), 0u) << "successful commit must be Ok";
  EXPECT_EQ(std::get<0>(outcome).value, "ok abc1234");
}

TEST(git_cmd, test_classify_commit_success_empty_stdout) {
  const detail::CommitOutcome outcome = detail::classify_commit_outcome(true, "", 0);
  ASSERT_EQ(outcome.index(), 0u) << "successful commit must be Ok";
  EXPECT_EQ(std::get<0>(outcome).value, "ok");
}

TEST(git_cmd, test_classify_commit_nothing_to_commit_is_failure) {
  const detail::CommitOutcome outcome = detail::classify_commit_outcome(
      false, "On branch main\nnothing to commit, working tree clean", 1);
  ASSERT_EQ(outcome.index(), 1u) << "nothing-to-commit must not be ok";
  EXPECT_EQ(std::get<1>(outcome).code, 1);
}

TEST(git_cmd, test_classify_commit_hook_abort_propagates_exit_code) {
  const detail::CommitOutcome outcome =
      detail::classify_commit_outcome(false, "pre-commit hook failed", 2);
  ASSERT_EQ(outcome.index(), 1u) << "hook abort must be a failure";
  EXPECT_EQ(std::get<1>(outcome).code, 2);
}

TEST(git_cmd, test_user_format_log_lines_oneline) {
  const std::string oneline_output =
      "abc1234 feat: add feature\n"
      "def5678 fix: typo\n"
      "ghi9012 chore: bump deps\n"
      "jkl3456 docs: update readme\n"
      "mno7890 test: add tests\n";

  const std::vector<std::string> lines =
      detail::format_user_log_lines(oneline_output, detail::LOG_LINE_WIDTH);
  std::vector<std::string> kept = detail::shown_user_log_lines(lines, 10, false);
  const std::string result = fmt::format("{}", fmt::join(kept, "\n"));
  // All 5 lines must survive — no ---END--- splitting
  EXPECT_EQ(rtk::str::lines(result).size(), 5u);
  EXPECT_TRUE(has(result, "abc1234"));
  EXPECT_TRUE(has(result, "mno7890"));
}

TEST(git_cmd, test_user_format_log_lines_with_limit) {
  const std::string oneline_output =
      "abc1234 feat: add feature\n"
      "def5678 fix: typo\n"
      "ghi9012 chore: bump deps\n"
      "jkl3456 docs: update readme\n"
      "mno7890 test: add tests\n";

  // user_set_limit=true means respect all lines (no cap)
  const std::vector<std::string> lines =
      detail::format_user_log_lines(oneline_output, detail::LOG_LINE_WIDTH);
  EXPECT_EQ(detail::shown_user_log_lines(lines, 3, true).size(), 5u);

  // user_set_limit=false means cap at limit
  EXPECT_EQ(detail::shown_user_log_lines(lines, 3, false).size(), 3u);
}

TEST(git_cmd, DISABLED_test_branch_creation_not_swallowed) {
  // `#[ignore]` in Rust — an integration test that needs git and a built binary.
  GTEST_SKIP() << "#[ignore] Integration test: requires git";
}

TEST(git_cmd, DISABLED_test_branch_creation_from_commit) {
  // `#[ignore]` in Rust — an integration test that needs git and a built binary.
  GTEST_SKIP() << "#[ignore] Integration test: requires git";
}

TEST(git_cmd, test_commit_single_message) {
  const std::vector<std::string> args = {"-m", "fix: typo"};
  const rtk::Command cmd = detail::build_commit_command(args, {});
  EXPECT_EQ(cmd.get_args(), (std::vector<std::string>{"commit", "-m", "fix: typo"}));
}

TEST(git_cmd, test_commit_multiple_messages) {
  const std::vector<std::string> args = {"-m",
                                         "feat: add multi-paragraph support",
                                         "-m",
                                         "This allows git commit -m \"title\" -m \"body\"."};
  const rtk::Command cmd = detail::build_commit_command(args, {});
  EXPECT_EQ(cmd.get_args(),
            (std::vector<std::string>{"commit", "-m", "feat: add multi-paragraph support", "-m",
                                      "This allows git commit -m \"title\" -m \"body\"."}));
}

// #327: git commit -am "msg" must pass -am through to git
TEST(git_cmd, test_commit_am_flag) {
  const std::vector<std::string> args = {"-am", "quick fix"};
  const rtk::Command cmd = detail::build_commit_command(args, {});
  EXPECT_EQ(cmd.get_args(), (std::vector<std::string>{"commit", "-am", "quick fix"}));
}

TEST(git_cmd, test_commit_amend) {
  const std::vector<std::string> args = {"--amend", "-m", "new msg"};
  const rtk::Command cmd = detail::build_commit_command(args, {});
  EXPECT_EQ(cmd.get_args(),
            (std::vector<std::string>{"commit", "--amend", "-m", "new msg"}));
}

TEST(git_cmd, DISABLED_test_git_status_not_a_repo_exits_nonzero) {
  // `#[ignore]` in Rust — needs `cargo build` first; the restricted build has no rtk
  // binary to spawn.
  GTEST_SKIP() << "#[ignore] Requires a built rtk binary";
}

// --- truncation accuracy ---

TEST(git_cmd, test_format_status_output_shows_every_file_when_many_are_dirty) {
  std::string porcelain = "## main...origin/main\n";
  for (size_t i = 0; i < 25; i++) {
    porcelain += fmt::format("M  staged_file_{}.rs\n", i);
  }
  const std::string result = format_status_output(porcelain);
  EXPECT_TRUE(has(result, "staged_file_24.rs"))
      << "Expected the last staged file to remain visible, got:\n" << result;
  EXPECT_TRUE(rtk::str::lines(result).size() == 26u)
      << "Expected branch + all 25 staged files, got:\n" << result;
  EXPECT_FALSE(has(result, "... +"))
      << "Status output must not hide dirty paths behind overflow markers:\n" << result;
}

TEST(git_cmd, test_compact_diff_recovery_hint_present) {
  // A hunk with 110 lines exceeds max_hunk_lines (100), triggers truncation
  // The recovery hint must appear so LLMs can re-fetch the full diff
  std::string diff;
  diff += "diff --git a/large.rs b/large.rs\n";
  diff += "--- a/large.rs\n";
  diff += "+++ b/large.rs\n";
  diff += "@@ -1,150 +1,150 @@\n";
  for (int i = 0; i < 110; i++) {
    diff += fmt::format("+added line {}\n", i);
  }
  const std::string result = compact_diff(diff, 500);
  EXPECT_TRUE(has(result, "[full diff: rtk git diff --no-compact]"))
      << "Expected recovery hint when hunk is truncated, got:\n" << result;
}

TEST(git_cmd, test_compact_diff_hunk_truncation_count_accurate) {
  // 150 change lines in one hunk: 100 shown, 50 silently dropped
  // Must report the exact count, not just "(truncated)"
  std::string diff =
      "diff --git a/large.rs b/large.rs\n--- a/large.rs\n+++ b/large.rs\n@@ -1,150 +1,150 @@\n";
  for (int i = 0; i < 150; i++) {
    diff += fmt::format("+line {}\n", i);
  }
  const std::string result = compact_diff(diff, 500);
  EXPECT_TRUE(has(result, "50 additions truncated"))
      << "Expected '50 additions truncated' (150 - 100 = 50), got:\n" << result;
}

TEST(git_cmd, test_extract_detached_head_returns_line) {
  const std::string raw = "HEAD detached at abc1234\nnothing to commit, working tree clean\n";
  EXPECT_EQ(detail::extract_detached_head(raw),
            std::optional<std::string>("HEAD detached at abc1234"));
}

TEST(git_cmd, test_extract_detached_head_on_branch_is_none) {
  const std::string raw = "On branch main\nnothing to commit, working tree clean\n";
  EXPECT_FALSE(detail::extract_detached_head(raw).has_value());
}

TEST(git_cmd, test_format_status_output_detached_head) {
  const std::string porcelain = "## HEAD (no branch)\n M src/main.rs\n";
  const std::string result = format_status_output_detached(porcelain, "HEAD detached at abc1234");
  EXPECT_TRUE(has(result, "HEAD detached at abc1234"))
      << "should use explicit detached ref, got: " << result;
  EXPECT_FALSE(has(result, "HEAD (no branch)"))
      << "should not show opaque porcelain string, got: " << result;
}

TEST(git_cmd, test_filter_log_output_body_omission_indicator) {
  // Commit with 6 meaningful body lines: only 3 shown, must signal "+3 lines omitted"
  std::vector<std::string> body_lines;
  for (int i = 1; i <= 6; i++) body_lines.push_back(fmt::format("body line {}", i));
  const std::string output = fmt::format("abc1234 feat: big change (1 day ago) <author>\n{}\n---END---\n",
                                         fmt::join(body_lines, "\n"));
  const std::string result = filter_log_output(output, 10, false);
  EXPECT_TRUE(has(result, "+3 lines omitted"))
      << "Expected '+3 lines omitted' when 6 body lines truncated to 3, got:\n" << result;
}

// `run_push_filter` — the Rust test module's helper: everything `LineStreamFilter` emits
// for `input` at `exit_code`.
std::string run_push_filter(std::string_view input, int32_t exit_code) {
  rtk::core::stream::LineStreamFilter<detail::GitPushLineHandler> f{
      detail::GitPushLineHandler()};
  return rtk::core::stream::tests::run_line_filter(f, input, exit_code);
}

TEST(git_cmd, test_push_filter_drops_progress_phases) {
  const std::string input =
      "Enumerating objects: 5, done.\n"
      "Counting objects: 100% (5/5), done.\n"
      "Delta compression using up to 8 threads\n"
      "Compressing objects: 100% (3/3), done.\n"
      "Writing objects: 100% (3/3), 312 bytes | 312.00 KiB/s, done.\n"
      "Total 3 (delta 2), reused 0 (delta 0)\n"
      "To https://github.com/foo/bar.git\n"
      "   abc1234..def5678  master -> master\n";
  const std::string result = run_push_filter(input, 0);
  for (const std::string_view prefix : detail::GIT_PUSH_NOISE_PREFIXES) {
    EXPECT_FALSE(has(result, prefix)) << "noise prefix '" << prefix << "' leaked through, got: "
                                      << result;
  }
  EXPECT_TRUE(has(result, "To https://github.com/foo/bar.git"));
  EXPECT_TRUE(has(result, "master -> master"));
  EXPECT_TRUE(rtk::str::ends_with(result, std::string_view("ok master\n"))) << "got: " << result;
}

TEST(git_cmd, test_push_filter_up_to_date_summary) {
  const std::string input = "Everything up-to-date\n";
  const std::string result = run_push_filter(input, 0);
  EXPECT_TRUE(has(result, "Everything up-to-date"));
  EXPECT_TRUE(rtk::str::ends_with(result, std::string_view("ok (up-to-date)\n")))
      << "got: " << result;
}

TEST(git_cmd, test_push_filter_passes_remote_messages_through) {
  const std::string input =
      "remote: Resolving deltas: 100% (2/2), completed with 2 local objects.\n"
      "remote: GitHub found 1 vulnerability on foo/bar's default branch (1 moderate).\n"
      "To https://github.com/foo/bar.git\n"
      "   abc1234..def5678  feature -> feature\n";
  const std::string result = run_push_filter(input, 0);
  EXPECT_TRUE(has(result, "remote: Resolving deltas"));
  EXPECT_TRUE(has(result, "remote: GitHub found 1 vulnerability"));
  EXPECT_TRUE(rtk::str::ends_with(result, std::string_view("ok feature\n"))) << "got: " << result;
}

TEST(git_cmd, test_push_filter_no_summary_on_failure) {
  const std::string input =
      "To https://github.com/foo/bar.git\n"
      " ! [rejected]        master -> master (non-fast-forward)\n"
      "error: failed to push some refs to 'https://github.com/foo/bar.git'\n";
  const std::string result = run_push_filter(input, 1);
  EXPECT_TRUE(has(result, "[rejected]"));
  EXPECT_TRUE(has(result, "error: failed to push"));
  EXPECT_FALSE(has(result, "ok ")) << "summary leaked on failure, got: " << result;
}

TEST(git_cmd, test_push_filter_first_ref_wins_for_summary) {
  const std::string input =
      "To https://github.com/foo/bar.git\n"
      "   abc1234..def5678  feat/a -> feat/a\n"
      "   1111111..2222222  feat/b -> feat/b\n";
  const std::string result = run_push_filter(input, 0);
  EXPECT_TRUE(rtk::str::ends_with(result, std::string_view("ok feat/a\n"))) << "got: " << result;
}

TEST(git_cmd, test_push_filter_token_savings_on_verbose_output) {
  const std::string input =
      "Enumerating objects: 142, done.\n"
      "Counting objects: 100% (142/142), done.\n"
      "Delta compression using up to 8 threads\n"
      "Compressing objects: 100% (88/88), done.\n"
      "Writing objects: 100% (104/104), 28.50 KiB | 14.25 MiB/s, done.\n"
      "Total 104 (delta 64), reused 0 (delta 0), pack-reused 0\n"
      "remote: Resolving deltas: 100% (64/64), completed with 24 local objects.\n"
      "To https://github.com/foo/bar.git\n"
      "   abc1234..def5678  master -> master\n";
  const std::string result = run_push_filter(input, 0);
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(result);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_TRUE(savings >= 60.0)
      << fmt::format("expected >=60% savings, got {:.1f}% (in={}, out={})", savings, input_tokens,
                     output_tokens);
}

TEST(git_cmd, a_commit_name_is_a_whole_object_name_at_column_zero) {
  const std::string_view sha1 = "b53fa8ead03f86409e0686c75ded61f3ec85be36";
  const std::string_view sha256 =
      "b53fa8ead03f86409e0686c75ded61f3ec85be36b53fa8ead03f86409e0686c7";
  EXPECT_TRUE(detail::is_commit_name(sha1));
  EXPECT_TRUE(detail::is_commit_name(sha256));
  // A trailing newline is already gone by the time a record gets here, but `-z` and
  // CRLF can leave other blanks behind.
  EXPECT_TRUE(detail::is_commit_name(fmt::format("{}\r", sha1)));

  // Indented: diff context from a probe that kept a merge-diff flag, and the rail of a
  // `--graph` that should never have reached the probe at all.
  EXPECT_FALSE(detail::is_commit_name(fmt::format(" {}", sha1)));
  EXPECT_FALSE(detail::is_commit_name(fmt::format("* {}", sha1)));
  EXPECT_FALSE(detail::is_commit_name(fmt::format("| {}", sha1)));
  // A removed line of a checksum file, which no leading-character rule could tell from
  // a rail -- the reason `--graph` is dropped rather than trimmed.
  EXPECT_FALSE(detail::is_commit_name(fmt::format("-{}", sha1)));

  // Short of a whole object name: a path record under `-z`, or an abbreviation `%H`
  // never produces.
  EXPECT_FALSE(detail::is_commit_name("cafebabe11"));
  EXPECT_FALSE(detail::is_commit_name("deadbeef1234567"));
  EXPECT_FALSE(detail::is_commit_name("plain 12"));
  EXPECT_FALSE(detail::is_commit_name(""));
}

// [`super::log_probe_args`] on `args`, tokenized as `run_log` tokenizes them.
std::vector<std::string> probe_args(const std::vector<std::string>& args) {
  const std::vector<Token> tokens = detail::tokenize_log_args(args);
  return detail::log_probe_args(args, tokens);
}

TEST(git_cmd, log_probe_args_drops_the_merge_diff_family_off_an_unfiltered_walk) {
  // Nothing here selects by diff, so a merge's patch is work with no answer in it.
  EXPECT_TRUE(probe_args({"-p", "-c"}).empty());
  EXPECT_TRUE(probe_args({"-p", "--cc"}).empty());
  EXPECT_TRUE(probe_args({"-p", "--remerge-diff"}).empty());
  EXPECT_TRUE(probe_args({"-p", "--diff-merges=c"}).empty());
  EXPECT_TRUE(probe_args({"-p", "--diff-merges=remerge"}).empty());
  // The separate-token spelling has to take its value with it, or git reads the
  // `combined` left behind as a revision.
  EXPECT_TRUE(probe_args({"-p", "--diff-merges", "combined"}).empty());
  // `off` gives merges no diff, so there is nothing to save by dropping it.
  EXPECT_EQ(probe_args({"-p", "--diff-merges=off"}),
            (std::vector<std::string>{"--diff-merges=off"}));
}

TEST(git_cmd, log_probe_args_keeps_the_merge_diff_family_on_a_diff_selected_walk) {
  // Here they decide which commits come back, and the counting probe's answer is that
  // number, so every spelling has to reach git unchanged.
  for (const std::vector<std::string>& filter :
       std::vector<std::vector<std::string>>{{"-S", "evil"}, {"-G", "evil"}, {"--diff-filter=A"}}) {
    for (const std::vector<std::string>& flag : std::vector<std::vector<std::string>>{
             {"-c"},
             {"--cc"},
             {"--remerge-diff"},
             {"--diff-merges=c"},
             {"--diff-merges=dense-combined"},
             {"--diff-merges", "remerge"},
         }) {
      std::vector<std::string> args = {"-p"};
      args.insert(args.end(), flag.begin(), flag.end());
      args.insert(args.end(), filter.begin(), filter.end());
      std::vector<std::string> want = flag;
      want.insert(want.end(), filter.begin(), filter.end());
      EXPECT_EQ(probe_args(args), want) << "probe args for " << debug_args(args);
    }
  }
}

TEST(git_cmd, log_probe_args_never_drops_a_short_flag_by_argument) {
  // A cluster is rebuilt from its letters, so the ones that bound the walk survive.
  // `-pw` and `-pS<string>` are the clusters git log actually accepts.
  EXPECT_EQ(probe_args({"-pw"}), (std::vector<std::string>{"-w"}));
  EXPECT_EQ(probe_args({"-pSNEEDLE"}), (std::vector<std::string>{"-SNEEDLE"}));
  EXPECT_EQ(probe_args({"-pw", "HEAD~5..HEAD"}),
            (std::vector<std::string>{"-w", "HEAD~5..HEAD"}));
  // git refuses `-c` in a cluster outright, so the command has already failed by the
  // time the probe runs; RTK still must not turn the rest of it into a bogus revision.
  EXPECT_EQ(probe_args({"-cw"}), (std::vector<std::string>{"-w"}));

  // Past `--` it is a pathspec, not a flag.
  EXPECT_EQ(probe_args({"-p", "--", "-c"}), (std::vector<std::string>{"--", "-c"}));
}

TEST(git_cmd, log_probe_args_drops_every_flag_that_decides_what_git_does_with_the_walk) {
  for (const std::string_view flag : {"--check", "--exit-code", "--format=%H", "--graph",
                                      "--line-prefix=> ", "--oneline", "--output=walk.txt",
                                      "--pretty=short", "--reverse", "--skip=2"}) {
    EXPECT_EQ(probe_args({std::string(flag), "HEAD~3..HEAD"}),
              (std::vector<std::string>{"HEAD~3..HEAD"}))
        << flag;
  }
  // A separate-token value goes with its flag.
  EXPECT_EQ(probe_args({"--skip", "2", "HEAD~3..HEAD"}),
            (std::vector<std::string>{"HEAD~3..HEAD"}));
}

TEST(git_cmd, selects_by_diff_reads_every_diff_based_filter) {
  const auto selects = [](const std::vector<std::string>& args) {
    return detail::selects_by_diff(detail::tokenize_log_args(args));
  };
  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
           {"--diff-filter=A"},
           {"--find-object=abc123"},
           {"-Gneedle"},
           {"--pickaxe-all"},
           {"--pickaxe-regex"},
           {"-Sneedle"},
       }) {
    EXPECT_TRUE(selects(args)) << debug_args(args);
  }
  EXPECT_FALSE(selects({"--oneline", "HEAD~3..HEAD"}));
  // Past `--` it is a pathspec, not a filter.
  EXPECT_FALSE(selects({"--", "--pickaxe-all"}));
}

TEST(git_cmd, log_probe_args_drops_graph_and_reverse) {
  EXPECT_TRUE(probe_args({"--graph"}).empty());
  EXPECT_TRUE(probe_args({"--reverse"}).empty());
  EXPECT_EQ(probe_args({"--graph", "--", "--reverse"}),
            (std::vector<std::string>{"--", "--reverse"}));
}

TEST(git_cmd, log_probe_args_drops_a_line_prefix_in_either_spelling) {
  // Its text lands in front of every record, and the commit names came back unreadable
  // behind it.
  EXPECT_TRUE(probe_args({"-p", "--line-prefix=zz"}).empty());
  EXPECT_TRUE(probe_args({"-p", "--line-prefix", "zz"}).empty());
}

// Rebuilds git's `--name-only` lines from a folded listing, reading it the way
// `fold_ls_tree_paths` documents it.
std::string unfold_ls_tree(std::string_view folded) {
  std::string paths;
  for (const std::string_view line : rtk::str::lines(folded)) {
    if (const std::optional<std::string_view> inner = rtk::str::strip_prefix(line, '"');
        inner.has_value()) {
      if (rtk::str::contains(line, '\\')) {
        paths.append(line);
      } else {
        const std::optional<std::string_view> body = rtk::str::strip_suffix(*inner, '"');
        paths.append(rtk::expect(body, "closing quote"));
      }
      paths.push_back('\n');
      continue;
    }
    std::vector<std::string_view> words = rtk::str::split(line, ' ');
    std::string dir(words[0]);
    EXPECT_TRUE(rtk::str::ends_with(dir, '/'))
        << "a fold line starts with its directory: " << rtk::str::debug(line);
    if (dir == "./") dir.clear();
    for (size_t i = 1; i < words.size(); i++) {
      paths.append(dir);
      paths.append(words[i]);
      paths.push_back('\n');
    }
  }
  return paths;
}

std::vector<std::string> ls_tree_args(const std::vector<std::string>& args) { return args; }

std::string LS_TREE_LISTING() { return rtk::test::fixture("tests/fixtures/git/ls_tree_name_only_raw.txt"); }

TEST(git_cmd, ls_tree_fold_rebuilds_a_real_listing_line_for_line) {
  const std::vector<std::string> args = ls_tree_args({"-r", "--name-only", "HEAD"});
  const std::string listing = LS_TREE_LISTING();
  const std::optional<std::string> folded =
      detail::render_ls_tree(args, listing, true);
  ASSERT_TRUE(folded.has_value()) << "folds";
  EXPECT_EQ(unfold_ls_tree(*folded), listing);
  EXPECT_TRUE(rtk::str::starts_with(*folded, std::string_view(".cargo/ config.toml\n"))) << *folded;
  EXPECT_TRUE(has(*folded, "\nsrc/cmds/git/ README.md diff_cmd.rs "))
      << "one line per directory run:\n" << *folded;
}

TEST(git_cmd, ls_tree_fold_savings_match_the_declared_figure) {
  const std::vector<std::string> args = ls_tree_args({"-r", "--name-only", "HEAD"});
  const std::string listing = LS_TREE_LISTING();
  const std::optional<std::string> folded = detail::render_ls_tree(args, listing, true);
  ASSERT_TRUE(folded.has_value()) << "folds";
  const double savings =
      100.0 - static_cast<double>(folded->size()) / static_cast<double>(listing.size()) * 100.0;
  EXPECT_TRUE(savings >= 20.0)
      << fmt::format("ls-tree fold: expected >=20%, got {:.1f}%", savings);
  std::optional<double> declared;
  for (const auto& rule : rtk::discover::rules::RULES) {
    if (rule.rtk_cmd != "rtk git") continue;
    for (const auto& [sub, pct] : rule.subcmd_savings) {
      if (sub == "ls-tree") declared = pct;
    }
  }
  ASSERT_TRUE(declared.has_value()) << "ls-tree declares its savings";
  EXPECT_TRUE(std::abs(savings - *declared) < 1.0)
      << fmt::format("subcmd_savings says {}%, the captured listing measures {:.1f}%", *declared,
                     savings);
}

TEST(git_cmd, ls_tree_fold_keeps_unsplittable_paths_on_their_own_lines) {
  const std::string listing =
      "Cargo.toml\n"
      "README.md\n"
      "dir with space/a.rs\n"
      "my file.txt\n"
      "\"quote\\\"name\"\n"
      "\"src/\\303\\251.rs\"\n"
      "src/lib.rs\n"
      "src/main.rs\n"
      "src/parser.rs\n"
      "src/runner.rs\n";
  const std::vector<std::string> args = ls_tree_args({"-r", "--name-only", "HEAD"});
  const std::optional<std::string> folded = detail::render_ls_tree(args, listing, true);
  ASSERT_TRUE(folded.has_value()) << "folds";
  EXPECT_EQ(*folded,
            "./ Cargo.toml README.md\n"
            "\"dir with space/a.rs\"\n"
            "\"my file.txt\"\n"
            "\"quote\\\"name\"\n"
            "\"src/\\303\\251.rs\"\n"
            "src/ lib.rs main.rs parser.rs runner.rs\n");
  EXPECT_EQ(unfold_ls_tree(*folded), listing);
}

TEST(git_cmd, ls_tree_fold_follows_git_order_instead_of_merging_directories) {
  const std::string listing = "src/a.rs\nsrc/cmds/x.rs\nsrc/cmds/y.rs\nsrc/lib.rs\nsrc/main.rs\n";
  const std::vector<std::string> args = ls_tree_args({"-r", "--name-only"});
  const std::optional<std::string> folded = detail::render_ls_tree(args, listing, true);
  ASSERT_TRUE(folded.has_value()) << "folds";
  EXPECT_EQ(*folded, "src/ a.rs\nsrc/cmds/ x.rs y.rs\nsrc/ lib.rs main.rs\n");
  EXPECT_EQ(unfold_ls_tree(*folded), listing);
}

TEST(git_cmd, ls_tree_renders_git_bytes_unless_a_plain_path_list_shrinks) {
  const std::vector<std::string> name_only = ls_tree_args({"-r", "--name-only", "HEAD"});
  const std::string listing = LS_TREE_LISTING();
  // One path, nothing to fold.
  EXPECT_EQ(detail::render_ls_tree(name_only, "src/main.rs\n", true), std::nullopt);
  // Folding that does not shrink the listing.
  EXPECT_EQ(detail::render_ls_tree(name_only, "a/x\nb/y\n", true), std::nullopt);
  // git failed: its stdout is not a listing to trust.
  EXPECT_EQ(detail::render_ls_tree(name_only, listing, false), std::nullopt);
  // Not UTF-8, missing final newline, a blank line: not a listing rtk reads.
  EXPECT_EQ(detail::render_ls_tree(name_only, std::string("a/\xff\na/y\na/z\n"), true),
            std::nullopt);
  EXPECT_EQ(detail::render_ls_tree(name_only, "src/a.rs\nsrc/b.rs", true), std::nullopt);
  EXPECT_EQ(detail::render_ls_tree(name_only, "src/a.rs\n\nsrc/b.rs\n", true), std::nullopt);
  // `--name-status` is git's alias for `--name-only`.
  const std::vector<std::string> name_status = ls_tree_args({"-r", "--name-status", "HEAD"});
  EXPECT_TRUE(detail::render_ls_tree(name_status, listing, true).has_value());
}

TEST(git_cmd, ls_tree_folds_only_plain_path_list_forms) {
  for (const std::vector<std::string>& folds : std::vector<std::vector<std::string>>{
           {"--name-only", "HEAD"},
           {"-r", "--name-only", "HEAD"},
           {"-rt", "--name-status", "HEAD", "src"},
           {"-d", "--name-only", "--full-name", "HEAD"},
           {"--name-only", "--full-tree", "--abbrev=8", "HEAD", "--", "src"},
       }) {
    EXPECT_TRUE(ls_tree_folds(folds)) << debug_args(folds) << " should fold";
  }
  for (const std::vector<std::string>& verbatim : std::vector<std::vector<std::string>>{
           {"HEAD"},
           {"-r", "HEAD"},
           {"-l", "--name-only", "HEAD"},
           {"--long", "--name-only", "HEAD"},
           {"-z", "--name-only", "HEAD"},
           {"-rz", "--name-only", "HEAD"},
           {"--name-only", "--format=%(path)", "HEAD"},
           {"--name-only", "--format", "%(path)", "HEAD"},
           {"--name-only", "--object-only", "HEAD"},
           {"--name-o", "HEAD"},
           {"--name-only", "-h"},
           {"HEAD", "--", "--name-only"},
       }) {
    EXPECT_FALSE(ls_tree_folds(verbatim)) << debug_args(verbatim) << " must pass through";
  }
}

// --- Declared grammars: each checked against an explicit table of what it answers ---

// The revision-walk long flags `git log`, `diff` and `show` take a value for.
const std::vector<std::string_view> REV_WALK_LONG_NAMES = {
    "after",          "anchored",      "author",           "before",
    "color-moved-ws", "committer",     "date",             "decorate-refs",
    "decorate-refs-exclude",            "diff-algorithm",   "diff-filter",
    "diff-merges",    "dst-prefix",    "encoding",         "exclude",
    "find-object",    "glob",          "grep",             "grep-reflog",
    "ignore-matching-lines",            "inter-hunk-context", "line-prefix",
    "max-age",        "max-count",     "max-depth",        "min-age",
    "output",         "output-indicator-context",            "output-indicator-new",
    "output-indicator-old",             "rotate-to",        "since",
    "since-as-filter",                  "skip",             "skip-to",
    "src-prefix",     "stat-count",    "stat-graph-width", "stat-name-width",
    "stat-width",     "until",         "word-diff-regex",  "ws-error-highlight",
};

// The rows `LOG_GRAMMAR`, `DIFF_GRAMMAR` and `STASH_SHOW_GRAMMAR` all declare.
std::vector<arg::TakesValueRow> rev_walk_rows() {
  return {
      {TokenKind::Long, REV_WALK_LONG_NAMES, arg::ValueSpec::value()},
      {TokenKind::Long,
       {"break-rewrites", "color-words", "dirstat", "dirstat-by-file", "find-copies",
        "find-renames", "format", "min-parents", "notes", "pretty", "show-linear-break",
        "show-notes", "stat", "unified", "word-diff"},
       arg::ValueSpec::attached_only()},
      {TokenKind::Long,
       {"binary", "boundary", "cc", "check", "compact-summary", "cumulative", "dd", "exit-code",
        "ext-diff", "filters", "function-context", "graph", "log-size", "merges", "name-only",
        "name-status", "no-merges", "no-patch", "numstat", "oneline", "patch",
        "patch-with-raw", "patch-with-stat", "pickaxe-all", "pickaxe-regex", "raw",
        "remerge-diff", "reverse", "shortstat", "show-notes-by-default", "show-signature",
        "standard-notes", "summary", "textconv"},
       std::nullopt},
      {TokenKind::Short, {"B", "C", "M", "U", "X"}, arg::ValueSpec::attached_only()},
      {TokenKind::Short, {"G", "I", "L", "l", "O", "S"}, arg::ValueSpec::value()},
      {TokenKind::Short, {"n"}, arg::ValueSpec::solo_only()},
      {TokenKind::Short, {"c", "p", "s", "W", "z"}, std::nullopt},
  };
}

// Asserts that `grammar` declares the `REV_WALK_ROWS` and `extra`, and nothing else.
void assert_rev_walk_table(const Grammar& grammar,
                           const std::vector<arg::TakesValueRow>& extra) {
  std::vector<arg::TakesValueRow> rows = rev_walk_rows();
  rows.insert(rows.end(), extra.begin(), extra.end());
  arg::assert_takes_value_table(grammar, rows);
}

TEST(git_cmd, test_log_grammar_matches_its_table) {
  assert_rev_walk_table(detail::LOG_GRAMMAR,
                        {
                            {TokenKind::Long, {"quiet"}, std::nullopt},
                            {TokenKind::Short, {"q", "u"}, std::nullopt},
                        });
}

TEST(git_cmd, test_diff_grammar_matches_its_table) {
  assert_rev_walk_table(detail::DIFF_GRAMMAR,
                        {
                            {TokenKind::Long, {"quiet"}, std::nullopt},
                            {TokenKind::Short, {"u"}, std::nullopt},
                        });
}

// The short and long spellings git 2.53 pairs among the options `log`, `diff` and `show`
// share.
const std::vector<std::pair<std::string_view, std::string_view>> REV_WALK_PAIRS = {
    {"B", "break-rewrites"}, {"C", "find-copies"}, {"I", "ignore-matching-lines"},
    {"M", "find-renames"},   {"U", "unified"},     {"W", "function-context"},
    {"X", "dirstat"},        {"n", "max-count"},   {"p", "patch"},
    {"s", "no-patch"},
};

TEST(git_cmd, test_rev_walk_grammars_pair_git_spellings) {
  std::vector<std::tuple<const Grammar*, std::string_view, std::string_view>> pairs = {
      {&detail::LOG_GRAMMAR, "q", "quiet"}};
  for (const auto& [short_, long_] : REV_WALK_PAIRS) {
    pairs.emplace_back(&detail::LOG_GRAMMAR, short_, long_);
    pairs.emplace_back(&detail::DIFF_GRAMMAR, short_, long_);
  }
  for (const auto& [grammar, short_, long_] : pairs) {
    const Flag* flag = grammar->flag(TokenKind::Short, short_);
    ASSERT_TRUE(flag != nullptr) << "-" << short_ << " is declared";
    EXPECT_EQ(flag, grammar->flag(TokenKind::Long, long_))
        << "-" << short_ << " and --" << long_ << " are one flag";
  }
}

TEST(git_cmd, test_global_grammar_matches_its_table) {
  const std::vector<arg::TakesValueRow> table = {
      {TokenKind::Long,
       {"attr-source", "config-env", "git-dir", "namespace", "super-prefix", "work-tree"},
       arg::ValueSpec::value()},
      {TokenKind::Short, {"C", "c"}, arg::ValueSpec::value()},
  };
  arg::assert_takes_value_table(detail::GLOBAL_GRAMMAR, table);
}

TEST(git_cmd, test_ls_tree_grammar_matches_its_table) {
  const std::vector<arg::TakesValueRow> table = {
      {TokenKind::Long, {"abbrev"}, arg::ValueSpec::attached_only()},
      {TokenKind::Long, {"full-name", "full-tree", "name-only", "name-status"}, std::nullopt},
      {TokenKind::Short, {"d", "r", "t"}, std::nullopt},
  };
  arg::assert_takes_value_table(detail::LS_TREE_GRAMMAR, table);
}

TEST(git_cmd, test_status_grammar_matches_its_table) {
  const std::vector<arg::TakesValueRow> table = {
      {TokenKind::Long, {"branch", "short"}, std::nullopt},
      {TokenKind::Short, {"b", "s"}, std::nullopt},
  };
  arg::assert_takes_value_table(detail::STATUS_GRAMMAR, table);
}

TEST(git_cmd, test_stash_show_grammar_matches_its_table) {
  assert_rev_walk_table(detail::STASH_SHOW_GRAMMAR,
                        {
                            {TokenKind::Long,
                             {"include-untracked", "no-include-untracked", "only-untracked",
                              "quiet"},
                             std::nullopt},
                            {TokenKind::Short, {"u"}, std::nullopt},
                        });
}

TEST(git_cmd, test_worktree_grammar_matches_its_table) {
  const std::vector<arg::TakesValueRow> table = {
      {TokenKind::Long, {"dry-run", "verbose"}, std::nullopt},
      {TokenKind::Short, {"n", "v"}, std::nullopt},
  };
  arg::assert_takes_value_table(detail::WORKTREE_GRAMMAR, table);
}

TEST(git_cmd, test_checkout_grammar_matches_its_table) {
  const std::vector<arg::TakesValueRow> table = {
      {TokenKind::Long, {"conflict", "orphan", "pathspec-from-file"}, arg::ValueSpec::value()},
      {TokenKind::Short, {"B", "b"}, arg::ValueSpec::value()},
  };
  arg::assert_takes_value_table(detail::CHECKOUT_GRAMMAR, table);
}

TEST(git_cmd, test_branch_grammar_matches_its_table) {
  const std::vector<arg::TakesValueRow> table = {
      {TokenKind::Long,
       {"contains", "format", "merged", "no-contains", "no-merged", "points-at", "set-upstream-to",
        "sort"},
       arg::ValueSpec::value()},
      {TokenKind::Short, {"u"}, arg::ValueSpec::value()},
      {TokenKind::Long,
       {"all", "copy", "delete", "edit-description", "list", "move", "remotes", "show-current",
        "unset-upstream"},
       std::nullopt},
      {TokenKind::Short, {"a", "C", "c", "D", "d", "l", "M", "m", "r"}, std::nullopt},
  };
  arg::assert_takes_value_table(detail::BRANCH_GRAMMAR, table);
}

}  // namespace
}  // namespace rtk::cmds::git::git_cmd
