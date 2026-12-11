// Tests for cmds/git/git_cmd.cpp — the FIRST half of the `#[cfg(test)] mod tests` of
// src/cmds/git/git_cmd.rs, from the module's own opening (line 3090, `#[cfg(test)] mod tests`)
// through `test_filter_branch_no_remotes` (the last `#[test]` before line 6500; the split falls
// between that test and `test_filter_branch_multi_remote`, which opens the second half). One
// TEST(git_cmd, <rust_test_name>) per `#[test]`, in the Rust file's order, with the same inputs
// and the same assertions. The helper functions the module's top defines and both halves use
// (`owned`, `show_args_want_raw_shape`, `diff_args_want_raw_shape`) come from
// cmds/git/git_cmd_test_helpers.hpp; the ones only this half uses are defined here, in the Rust
// file's order, right before the first test that reaches them.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "cmds/git/git_cmd.hpp"
#include "cmds/git/git_cmd_test_helpers.hpp"
#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/test_isolation.hpp"
#include "discover/registry.hpp"
#include "support/fixture.hpp"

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

/// `tokens.iter().any(|t| t.is_one_of(flags))`.
bool any_is_one_of(const std::vector<Token>& tokens, std::span<const Flag> flags) {
  for (const Token& t : tokens) {
    if (t.is_one_of(flags)) return true;
  }
  return false;
}

/// `tokens.iter().any(pred)` for a `Fn(&Token) -> bool`, the way the Rust tests spell a
/// one-off `.any(..)` over a token slice.
template <typename Pred>
bool any_token(const std::vector<Token>& tokens, Pred pred) {
  for (const Token& t : tokens) {
    if (pred(t)) return true;
  }
  return false;
}

TEST(git_cmd, help_passthrough_argv_is_what_git_would_have_seen) {
  const auto argv = [](const GitCommand& cmd, const std::vector<std::string>& args,
                       const std::vector<std::string>& globals) -> std::vector<std::string> {
    return detail::help_passthrough_argv(cmd, args, globals);
  };

  EXPECT_EQ(argv(GitCommand::Log{}, {"--help"}, {}),
            (std::vector<std::string>{"log", "--help"}));
  // The caller's own globals come first, the way they were typed.
  EXPECT_EQ(argv(GitCommand::Status{}, {"--help"}, {"-C", "/tmp"}),
            (std::vector<std::string>{"-C", "/tmp", "status", "--help"}));
  // clap carves the stash subcommand out of the trailing args; it has to go back.
  EXPECT_EQ(argv(GitCommand::Stash{std::optional<std::string>{"list"}}, {"-h"}, {"-C", "/tmp"}),
            (std::vector<std::string>{"-C", "/tmp", "stash", "list", "-h"}));
  EXPECT_EQ(argv(GitCommand::Stash{std::nullopt}, {"--help"}, {}),
            (std::vector<std::string>{"stash", "--help"}));
}

TEST(git_cmd, git_name_round_trips_every_subcommand) {
  // Every arm, so `Status => "diff"` cannot pass by returning a page that is merely long.
  const std::vector<std::pair<GitCommand, std::string>> rows = {
      {GitCommand::Diff{}, "diff"},     {GitCommand::Log{}, "log"},
      {GitCommand::Status{}, "status"}, {GitCommand::Show{}, "show"},
      {GitCommand::Add{}, "add"},       {GitCommand::Commit{}, "commit"},
      {GitCommand::Checkout{}, "checkout"},
      {GitCommand::Push{}, "push"},     {GitCommand::Pull{}, "pull"},
      {GitCommand::Branch{}, "branch"}, {GitCommand::Fetch{}, "fetch"},
      {GitCommand::Worktree{}, "worktree"},
      {GitCommand::LsTree{}, "ls-tree"},
      {GitCommand::Stash{std::nullopt}, "stash"},
  };
  for (const auto& [cmd, name] : rows) {
    EXPECT_EQ(cmd.git_name(), name) << name;
  }
}

/// Helper: build an args slice from string literals (the Rust module defines it just above
/// `test_show_route_blob_wins_over_stat_and_format`).
std::vector<std::string> show_args(const std::vector<std::string_view>& v) { return owned(v); }

TEST(git_cmd, test_branch_dash_u_links_its_upstream_value_not_a_free_positional) {
  // -u's short form must link its value like its long form --set-upstream-to does.
  const std::vector<std::string> args = {"-u", "origin/main"};
  const std::vector<Token> tokens = arg::tokenize_grammar(args, detail::BRANCH_GRAMMAR);
  ASSERT_EQ(tokens.size(), 2u);
  EXPECT_EQ(tokens[0].kind, TokenKind::Short);
  EXPECT_EQ(tokens[0].text, "u");
  EXPECT_EQ(tokens[0].value(tokens), std::optional<std::string_view>("origin/main"));
  EXPECT_EQ(tokens[1].kind, TokenKind::Positional);
  EXPECT_TRUE(tokens[1].linked.has_value())
      << "origin/main must be linked as -u's value, not a free-standing positional";
}

TEST(git_cmd, test_branch_flags_read_every_spelling_git_pairs) {
  const auto is = [](const std::vector<std::string>& args, std::span<const Flag> flags) -> bool {
    const std::vector<Token> tokens = arg::tokenize_grammar(args, detail::BRANCH_GRAMMAR);
    return any_is_one_of(tokens, flags);
  };
  // `-l` is `--list`: git 2.53 lists the local branches for `git branch -l` and the
  // matching ones for `git branch -l 'feat*'`, where the bare pattern would create one.
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{{"-l"}, {"--list"}, {"-l", "feat*"}, {"-vl"}}) {
    EXPECT_TRUE(is(args, detail::BRANCH_LIST_MODES)) << debug_args(args) << " lists";
  }
  // `-d`/`-m`/`-c` and their long spellings write, as `-D`/`-M`/`-C` do.
  for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
           {"-d", "x"},   {"--delete", "x"}, {"-D", "x"},   {"-m", "x"}, {"--move", "x"},
           {"-M", "x"},   {"-c", "x"},       {"--copy", "x"}, {"-C", "x"},
       }) {
    EXPECT_TRUE(is(args, detail::BRANCH_ACTIONS)) << debug_args(args) << " writes";
  }
  EXPECT_FALSE(is({"feature"}, detail::BRANCH_ACTIONS));
}

TEST(git_cmd, test_dash_capital_x_is_dirstat_with_an_attached_value_only) {
  // git 2.53 reads `-Xp` as the dirstat parameter `p`, `-pX` as `-p` then `-X`, and
  // `-X files` as `-X` then a revision named `files`.
  std::vector<std::string> args = owned(std::vector<std::string_view>{"-Xp"});
  std::vector<Token> tokens = detail::tokenize_log_args(args);
  ASSERT_EQ(tokens.size(), 1u);
  ASSERT_NE(tokens[0].flag(), nullptr);
  EXPECT_EQ(*tokens[0].flag(), detail::DIRSTAT);
  EXPECT_EQ(tokens[0].attached, std::optional<std::string_view>("p"));
  EXPECT_FALSE(any_token(tokens, [](const Token& t) { return detail::requests_patch_output(t); }));

  args = owned(std::vector<std::string_view>{"-pX"});
  tokens = detail::tokenize_log_args(args);
  ASSERT_EQ(tokens.size(), 2u);
  ASSERT_NE(tokens[0].flag(), nullptr);
  ASSERT_NE(tokens[1].flag(), nullptr);
  EXPECT_EQ(*tokens[0].flag(), detail::PATCH);
  EXPECT_EQ(*tokens[1].flag(), detail::DIRSTAT);
  EXPECT_EQ(tokens[1].attached, std::nullopt);

  args = owned(std::vector<std::string_view>{"-X", "files"});
  tokens = detail::tokenize_log_args(args);
  ASSERT_EQ(tokens.size(), 2u);
  EXPECT_TRUE(tokens[1].is_free_positional());

  // `-X` routes raw wherever `--dirstat` does.
  for (const std::vector<std::string>& spelling : std::vector<std::vector<std::string>>{
           {"-X"}, {"-Xfiles"}, {"--dirstat"}, {"--dirstat=files"}}) {
    const std::vector<std::string> spelling_args = owned(spelling);
    EXPECT_TRUE(detail::requests_raw_log_output(spelling_args)) << debug_args(spelling);
    EXPECT_TRUE(show_args_want_raw_shape(spelling_args)) << debug_args(spelling);
  }
}

TEST(git_cmd, test_checkout_new_branch_arg_accepts_glued_short_flag) {
  // `-bmy-branch` (glued) and `-b my-branch` (separate) must both work.
  std::vector<std::string> args = {"-bmy-branch"};
  std::vector<Token> tokens = arg::tokenize_grammar(args, detail::CHECKOUT_GRAMMAR);
  EXPECT_EQ(detail::checkout_new_branch_arg(tokens), std::optional<std::string_view>("my-branch"));

  args = {"-b", "my-branch"};
  tokens = arg::tokenize_grammar(args, detail::CHECKOUT_GRAMMAR);
  EXPECT_EQ(detail::checkout_new_branch_arg(tokens), std::optional<std::string_view>("my-branch"));
}

TEST(git_cmd, test_checkout_reset_branch_arg_accepts_glued_short_flag) {
  // Same glued-form guarantee as -b, for -B (force-create/reset).
  const std::vector<std::string> args = {"-Bmy-branch"};
  const std::vector<Token> tokens = arg::tokenize_grammar(args, detail::CHECKOUT_GRAMMAR);
  EXPECT_EQ(detail::checkout_reset_branch_arg(tokens),
            std::optional<std::string_view>("my-branch"));
}

TEST(git_cmd, test_checkout_new_branch_arg_reads_orphan) {
  // `--orphan <new-branch>` names the branch it creates, attached or as the next argument.
  for (const std::vector<std::string>& spelling :
       std::vector<std::vector<std::string>>{{"--orphan", "fresh"}, {"--orphan=fresh"}}) {
    const std::vector<std::string> args = owned(spelling);
    const std::vector<Token> tokens = arg::tokenize_grammar(args, detail::CHECKOUT_GRAMMAR);
    EXPECT_EQ(detail::checkout_new_branch_arg(tokens), std::optional<std::string_view>("fresh"))
        << debug_args(args);
  }
}

TEST(git_cmd, test_git_cmd_no_global_args) {
  const rtk::Command cmd = detail::git_cmd({});
  const std::string& program = cmd.get_program();
  const std::optional<std::string> stem = rtk::Path(program).file_stem();
  ASSERT_TRUE(stem.has_value());
  EXPECT_EQ(*stem, "git");
  EXPECT_TRUE(cmd.get_args().empty());
}

TEST(git_cmd, test_git_cmd_with_directory) {
  const std::vector<std::string> global_args = {"-C", "/tmp"};
  const rtk::Command cmd = detail::git_cmd(global_args);
  EXPECT_EQ(cmd.get_args(), (std::vector<std::string>{"-C", "/tmp"}));
}

TEST(git_cmd, test_git_cmd_with_multiple_global_args) {
  const std::vector<std::string> global_args = {"-C",   "/tmp",     "-c",
                                                "user.name=test", "--git-dir", "/foo/.git"};
  const rtk::Command cmd = detail::git_cmd(global_args);
  EXPECT_EQ(cmd.get_args(), (std::vector<std::string>{"-C", "/tmp", "-c", "user.name=test",
                                                      "--git-dir", "/foo/.git"}));
}

TEST(git_cmd, test_git_cmd_with_boolean_flags) {
  const std::vector<std::string> global_args = {"--no-pager", "--bare"};
  const rtk::Command cmd = detail::git_cmd(global_args);
  EXPECT_EQ(cmd.get_args(), (std::vector<std::string>{"--no-pager", "--bare"}));
}

TEST(git_cmd, test_git_cmd_c_locale_sets_stable_env) {
  const rtk::Command cmd = detail::git_cmd_c_locale({});
  // Set entries only: a test build also removes the inherited `GIT_` variables from every git
  // command.
  std::vector<std::pair<std::string, std::string>> envs;
  for (const auto& [key, value] : cmd.get_envs()) {
    if (!value.has_value()) continue;
    envs.emplace_back(key, *value);
  }
  const std::pair<std::string, std::string> lc_all{"LC_ALL", "C"};
  bool found = false;
  for (const auto& entry : envs) {
    if (entry == lc_all) found = true;
  }
  EXPECT_TRUE(found);
}

TEST(git_cmd, test_build_status_command_default_compact) {
  const rtk::Command cmd = detail::build_status_command({}, {});
  EXPECT_EQ(cmd.get_args(), (std::vector<std::string>{"status", "--porcelain", "-b"}));
}

TEST(git_cmd, test_uses_compact_status_path_for_branch_and_short_flags) {
  EXPECT_TRUE(detail::uses_compact_status_path({"-b"}));
  EXPECT_TRUE(detail::uses_compact_status_path({"--branch"}));
  EXPECT_TRUE(detail::uses_compact_status_path({"-sb"}));
  EXPECT_TRUE(detail::uses_compact_status_path({"-s", "-b"}));
  EXPECT_TRUE(detail::uses_compact_status_path({"--short", "--branch"}));
  EXPECT_FALSE(detail::uses_compact_status_path({"-s"}));
  EXPECT_FALSE(detail::uses_compact_status_path({"--short"}));
  EXPECT_FALSE(detail::uses_compact_status_path({"--porcelain"}));
  EXPECT_FALSE(detail::uses_compact_status_path({"-uno"}));
}

TEST(git_cmd, test_build_status_command_with_user_args_passthrough) {
  const std::vector<std::string> args = {"--short", "--branch"};
  const rtk::Command cmd = detail::build_status_command(args, {});
  EXPECT_EQ(cmd.get_args(), (std::vector<std::string>{"status", "--porcelain", "-b"}));
}

TEST(git_cmd, test_build_status_command_with_incompatible_user_args_passthrough) {
  const std::vector<std::string> args = {"--porcelain", "-uno"};
  const rtk::Command cmd = detail::build_status_command(args, {});
  EXPECT_EQ(cmd.get_args(), (std::vector<std::string>{"status", "--porcelain", "-uno"}));
}

TEST(git_cmd, test_run_status_compact_propagates_non_repo_failure) {
  // #2497: a `git status` failure other than "not a git repository"
  // (here: a corrupt index) must propagate a non-zero exit, not be
  // flattened into "Clean working tree" + exit 0.
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const std::string p = dir.path().to_string_lossy();
  rtk::Command init("git");
  init.args({"-C", p, "init", "-q"});
  rtk::core::test_isolation::isolate_git(init);
  const auto status = init.status();
  ASSERT_TRUE(status.is_ok());
  EXPECT_TRUE(status.value().success()) << "git init should succeed";
  ASSERT_TRUE(rtk::fs::write(dir.path().join(".git/index"), "corrupt-index").is_ok());
  const std::vector<std::string> global = {"-C", p};
  const auto code = detail::run_status({}, 0, global);
  ASSERT_TRUE(code.is_ok());
  EXPECT_NE(code.value(), 0) << "corrupt-index git status must not be reported as success";
}

TEST(git_cmd, test_compact_diff) {
  const std::string diff =
      "diff --git a/foo.rs b/foo.rs\n"
      "--- a/foo.rs\n"
      "+++ b/foo.rs\n"
      "@@ -1,3 +1,4 @@\n"
      " fn main() {\n"
      "+    println!(\"hello\");\n"
      " }\n";
  const std::string result = compact_diff(diff, 100);
  EXPECT_TRUE(has(result, "foo.rs"));
  EXPECT_TRUE(has(result, "+"));
}

TEST(git_cmd, test_compact_diff_hunk_lines_are_grep_anchorable) {
  const std::string diff =
      "diff --git a/f.txt b/f.txt\n"
      "--- a/f.txt\n"
      "+++ b/f.txt\n"
      "@@ -1,5 +1,4 @@\n"
      " keep1\n"
      "-DELETED_A\n"
      " keep2\n"
      "-DELETED_B\n"
      "+ADDED\n";
  const std::string result = compact_diff(diff, 100);

  std::vector<std::string> removed;
  std::vector<std::string> added;
  for (const std::string_view line : rtk::str::lines(result)) {
    if (rtk::str::starts_with(line, '-')) removed.emplace_back(line);
    if (rtk::str::starts_with(line, '+')) added.emplace_back(line);
  }

  EXPECT_EQ(removed, (std::vector<std::string>{"-DELETED_A", "-DELETED_B"}))
      << "`^-` must anchor";
  EXPECT_EQ(added, (std::vector<std::string>{"+ADDED"})) << "`^+` must anchor";

  // rtk's own tally stays indented so these same greps never count it as
  // a diff line. Without this, `^+` would pick up the "+1 -2" summary.
  EXPECT_TRUE(has(result, "  +1 -2")) << "tally must stay indented";

  // Context lines keep git's leading space, so they are not `^-`/`^+`.
  // Both are emitted: the one before the first change as well as the one
  // between changes.
  bool keep1 = false;
  bool keep2 = false;
  for (const std::string_view line : rtk::str::lines(result)) {
    if (line == " keep1") keep1 = true;
    if (line == " keep2") keep2 = true;
  }
  EXPECT_TRUE(keep1) << "leading context must survive, got:\n" << result;
  EXPECT_TRUE(keep2);
}

TEST(git_cmd, test_compact_diff_keeps_content_starting_with_plus_or_minus) {
  // `---` / `+++` are file headers only before the first `@@`. Inside a
  // hunk, `++i;` and `-- sql comment` are content and must be neither
  // dropped from the body nor missing from the tally.
  const std::string diff =
      "diff --git a/f.sql b/f.sql\n"
      "--- a/f.sql\n"
      "+++ b/f.sql\n"
      "@@ -1,2 +1,2 @@\n"
      "--- sql comment\n"
      "+++i;\n";
  const std::string result = compact_diff(diff, 100);

  bool comment = false;
  bool increment = false;
  for (const std::string_view line : rtk::str::lines(result)) {
    if (line == "--- sql comment") comment = true;
    if (line == "+++i;") increment = true;
  }
  EXPECT_TRUE(comment) << "deleted SQL comment must survive, got:\n" << result;
  EXPECT_TRUE(increment) << "added `++i;` must survive, got:\n" << result;
  EXPECT_TRUE(has(result, "  +1 -1")) << "tally must count both, got:\n" << result;
}

TEST(git_cmd, test_compact_diff_leading_context_has_its_own_budget) {
  // Leading context must not consume the 100-line change budget: a hunk
  // opening with more context than the budget still shows every change.
  std::string diff = "diff --git a/f.rs b/f.rs\n@@ -1,120 +1,120 @@\n";
  for (int i = 0; i < 20; i++) {
    diff += fmt::format(" ctx{}\n", i);
  }
  for (int i = 0; i < 100; i++) {
    diff += fmt::format("-del{}\n", i);
  }
  const std::string result = compact_diff(diff, 1000);

  size_t ctx = 0;
  size_t dels = 0;
  for (const std::string_view line : rtk::str::lines(result)) {
    if (rtk::str::starts_with(line, " ctx")) ctx++;
    if (rtk::str::starts_with(line, "-del")) dels++;
  }
  EXPECT_EQ(ctx, 3u) << "leading context is capped, got:\n" << result;
  EXPECT_EQ(dels, 100u) << "every change must still be shown, got:\n" << result;
  EXPECT_FALSE(has(result, "truncated")) << "no change was dropped, got:\n" << result;
}

TEST(git_cmd, test_compact_diff_combined_diff_headers_are_not_hunk_content) {
  // `diff --cc` sections do not match `diff --git`, so the reset fires on
  // the `diff --` prefix and the `---` / `+++` headers of every section
  // stay outside the hunk body.
  const std::string diff =
      "diff --cc a.txt\n"
      "index ba2906d,e45c9c2..0000000\n"
      "--- a/a.txt\n"
      "+++ b/a.txt\n"
      "@@@ -1,1 -1,1 +1,5 @@@\n"
      "++<<<<<<< HEAD\n"
      " +main\n"
      "++=======\n"
      "+ side\n"
      "++>>>>>>> side\n"
      "diff --cc z.txt\n"
      "index ba2906d,e45c9c2..0000000\n"
      "--- a/z.txt\n"
      "+++ b/z.txt\n"
      "@@@ -1,1 -1,1 +1,5 @@@\n"
      "++<<<<<<< HEAD\n"
      " +main\n"
      "++=======\n"
      "+ side\n"
      "++>>>>>>> side\n";
  const std::string result = compact_diff(diff, 500);

  bool header = false;
  for (const std::string_view line : rtk::str::lines(result)) {
    if (rtk::str::starts_with(line, "+++ b/")) header = true;
  }
  EXPECT_FALSE(header) << "file headers must not reach the hunk body, got:\n" << result;
  EXPECT_TRUE(has(result, "z.txt")) << "got:\n" << result;
  // A combined diff carries one marker column per parent, so ` +main` is
  // an addition against the second parent. The tally counts all five
  // added lines per file; an anchored `^+` sees only the four whose
  // marker sits in column 1. That gap is documented in FEATURES.md.
  EXPECT_EQ(rtk::str::matches_count(result, "  +5 -0"), 2u)
      << "column-2 markers must be counted, got:\n"
      << result;
  size_t anchored = 0;
  for (const std::string_view line : rtk::str::lines(result)) {
    if (rtk::str::starts_with(line, '+')) anchored++;
  }
  EXPECT_EQ(anchored, 8u) << "four per file anchor, got:\n" << result;
}

TEST(git_cmd, test_compact_diff_mbox_signature_is_not_a_deletion) {
  // `gh pr diff --patch` yields an mbox: a bare `---` before the diffstat
  // and a `-- ` signature after each patch, both at column 0. The hunk
  // ends where its declared line counts run out, so neither is read as
  // hunk content.
  const std::string diff =
      "From abc Mon Sep 17 00:00:00 2001\n"
      "Subject: [PATCH 1/2] one\n"
      "\n"
      "---\n"
      " f.txt | 2 +-\n"
      "\n"
      "diff --git a/f.txt b/f.txt\n"
      "--- a/f.txt\n"
      "+++ b/f.txt\n"
      "@@ -1,2 +1,2 @@\n"
      "-old1\n"
      "+new1\n"
      " tail1\n"
      "-- \n"
      "2.40.0\n"
      "\n"
      "From def Mon Sep 17 00:00:00 2001\n"
      "Subject: [PATCH 2/2] two\n"
      "\n"
      "---\n"
      "diff --git a/g.txt b/g.txt\n"
      "--- a/g.txt\n"
      "+++ b/g.txt\n"
      "@@ -1,2 +1,2 @@\n"
      "-old2\n"
      "+new2\n"
      " tail2\n"
      "-- \n"
      "2.40.0\n";
  const std::string result = compact_diff(diff, 500);

  std::vector<std::string> removed;
  for (const std::string_view line : rtk::str::lines(result)) {
    if (rtk::str::starts_with(line, '-')) removed.emplace_back(line);
  }
  EXPECT_EQ(removed, (std::vector<std::string>{"-old1", "-old2"}))
      << "only real deletions anchor, got:\n"
      << result;
  EXPECT_FALSE(has(result, "Subject:")) << "mbox envelope must stay out of the body, got:\n"
                                        << result;
  EXPECT_TRUE(has(result, "  +1 -1")) << "tally counts real changes only, got:\n" << result;
}

TEST(git_cmd, test_compact_diff_leading_context_is_adjacent_to_the_change) {
  // With `-U10` the first context lines sit ten lines above the change.
  // Emitting those would tell the reader that ctx3 precedes the deletion
  // when ctx10 does.
  std::string diff = "diff --git a/f.rs b/f.rs\n@@ -1,11 +1,11 @@\n";
  for (int i = 1; i <= 10; i++) {
    diff += fmt::format(" ctx{}\n", i);
  }
  diff += "-old\n+new\n";
  const std::string result = compact_diff(diff, 500);

  std::vector<std::string> ctx;
  for (const std::string_view line : rtk::str::lines(result)) {
    if (rtk::str::starts_with(line, " ctx")) ctx.emplace_back(line);
  }
  EXPECT_EQ(ctx, (std::vector<std::string>{" ctx8", " ctx9", " ctx10"}))
      << "the last context lines, not the first, got:\n"
      << result;
}

TEST(git_cmd, test_diff_header_path_keeps_spaces) {
  EXPECT_EQ(detail::diff_header_path("diff --git a/my file.txt b/my file.txt"), "my file.txt");
  EXPECT_EQ(detail::diff_header_path("diff --cc my file.txt"), "my file.txt");
  EXPECT_EQ(detail::diff_header_path("diff --combined my file.txt"), "my file.txt");
}

TEST(git_cmd, test_diff_header_path_handles_gits_quoted_paths) {
  // Under the default `core.quotepath`, git escapes a non-ASCII path and
  // wraps it in quotes, which removes the ` b/` separator the plain form
  // is split on. Without the quoted form handled, the fallback returned
  // the whole remainder — both paths — as the section header.
  EXPECT_EQ(detail::diff_header_path(R"(diff --git "a/Ã©tÃ©.txt" "b/Ã©tÃ©.txt")"), "Ã©tÃ©.txt");
  EXPECT_EQ(detail::diff_header_path(R"(diff --cc "Ã©tÃ©.txt")"), "Ã©tÃ©.txt");
  // A rename quotes each side on its own.
  EXPECT_EQ(detail::diff_header_path(R"(diff --git a/plain.txt "b/Ã©t.txt")"), "Ã©t.txt");
  EXPECT_EQ(detail::diff_header_path(R"(diff --git "a/Ã©t.txt" b/plain.txt)"), "plain.txt");
}

TEST(git_cmd, test_diff_header_path_unescapes_gits_default_quoting) {
  // What git actually emits under the default `core.quotepath`: one octal
  // escape per byte, so the header has to be decoded rather than merely
  // unwrapped, or `rtk git diff | grep été` finds nothing.
  EXPECT_EQ(
      detail::diff_header_path(R"(diff --git "a/\303\251t\303\251.txt" "b/\303\251t\303\251.txt")"),
      "été.txt");
  EXPECT_EQ(detail::diff_header_path(R"(diff --cc "\303\251t\303\251.txt")"), "été.txt");
  EXPECT_EQ(detail::diff_header_path(R"(diff --git a/plain.txt "b/\303\251t.txt")"), "ét.txt");
  // The single-character escapes, and a backslash standing for itself.
  EXPECT_EQ(detail::diff_header_path(R"(diff --cc "tab\there.txt")"), "tab\there.txt");
  EXPECT_EQ(detail::diff_header_path(R"(diff --cc "quote\"here.txt")"), "quote\"here.txt");
  EXPECT_EQ(detail::diff_header_path(R"(diff --cc "back\\slash.txt")"), R"(back\slash.txt)");
}

/// [`super::emits_word_diff`] on `args`, tokenized as `run_diff` does: the Rust test module's
/// own convenience wrapper, defined just before the first test that reaches it.
bool word_diff_from(const std::vector<std::string_view>& spelling) {
  const std::vector<std::string> args = owned(spelling);
  return detail::emits_word_diff(detail::tokenize_log_args(args));
}

TEST(git_cmd, test_emits_word_diff_detects_every_form) {
  for (const std::string_view flag :
       {"--word-diff", "--word-diff=plain", "--word-diff=porcelain", "--word-diff-regex=.",
        "--color-words", "--color-words=."}) {
    EXPECT_TRUE(word_diff_from({flag})) << flag << " must pass through";
  }
  EXPECT_FALSE(word_diff_from({"--stat"}));
  EXPECT_FALSE(word_diff_from({"-U10"}));
  EXPECT_FALSE(word_diff_from({}));
}

TEST(git_cmd, test_emits_word_diff_honours_the_none_mode) {
  // `--word-diff=none` leaves an ordinary unified diff, which compacts
  // like any other. Treating it as a word diff passed the whole raw diff
  // through, so a defensive `--word-diff=none` lost every saving.
  EXPECT_FALSE(word_diff_from({"--word-diff=none"}));
  // Modes are last-one-wins, which is what `none` exists to do.
  EXPECT_FALSE(word_diff_from({"--word-diff", "--word-diff=none"}));
  EXPECT_TRUE(word_diff_from({"--word-diff=none", "--word-diff"}));
  // `--color-words` takes a regex, so `none` there is a pattern.
  EXPECT_TRUE(word_diff_from({"--color-words=none"}));
}

TEST(git_cmd, test_emits_word_diff_ignores_a_consumed_or_pathspec_word_diff) {
  // Real git 2.53.0: `git diff --author --word-diff` emits an ordinary line diff (the
  // flag is `--author`'s value), and `git diff -- --word-diff` treats it as a pathspec.
  EXPECT_FALSE(word_diff_from({"--author", "--word-diff"}));
  // `-M` takes an attached value only, so it consumes nothing and git does word-diff:
  // reading this as `-M`'s value would hand compact_diff a word diff to mangle.
  EXPECT_TRUE(word_diff_from({"-M", "--word-diff"}));
  EXPECT_FALSE(word_diff_from({"--", "--word-diff"}));
  // `--word-diff-regex` still requests one when its own value is flag-shaped.
  EXPECT_TRUE(word_diff_from({"--word-diff-regex", "--stat"}));
}

TEST(git_cmd, test_parse_hunk_header_reconciles_ranges_with_marker_columns) {
  // A well-formed header lists one range per marker column. When it does
  // not, only the columns can be charged. A missing range must not leave
  // an untracked parent holding the hunk open forever, and an extra one
  // must not sit at its declared count with no column to spend it.
  const std::optional<detail::HunkHeader> h =
      detail::parse_hunk_header("@@@ -1 +1 @@@");
  ASSERT_TRUE(h.has_value()) << "two columns, one range";
  EXPECT_EQ(h->prefix_width, 2u);
  EXPECT_EQ(h->parents, (std::vector<size_t>{1, SIZE_MAX}));

  const std::optional<detail::HunkHeader> h2 =
      detail::parse_hunk_header("@@@ -1 -1 -1 +0,0 @@@");
  ASSERT_TRUE(h2.has_value()) << "two columns, three ranges";
  EXPECT_EQ(h2->prefix_width, 2u);
  EXPECT_EQ(h2->parents, (std::vector<size_t>{1, 1}));
}

TEST(git_cmd, test_compact_diff_extra_range_does_not_strand_a_hunk) {
  // With the third range untracked, `--x` left it at 1 forever, so the
  // hunk never closed and the mbox signature became its content.
  const std::string out =
      compact_diff("diff --cc f\n@@@ -1 -1 -1 +0,0 @@@\n--x\n-- \n2.40.0\n", 100);
  EXPECT_TRUE(has(out, "--x")) << "got:\n" << out;
  EXPECT_FALSE(has(out, "2.40.0")) << "got:\n" << out;
  EXPECT_FALSE(has(out, "-- ")) << "got:\n" << out;
  // One line, removed from both parents, is one deletion.
  EXPECT_TRUE(has(out, "+0 -1")) << "got:\n" << out;
}

TEST(git_cmd, test_compact_diff_missing_range_keeps_the_body) {
  // One range for two columns: the untracked parent gets `usize::MAX`, so
  // the hunk stays open to the next header rather than closing early and
  // dropping ` -lost`.
  const std::string out = compact_diff("diff --cc f\n@@@ -1 +1 @@@\n +kept\n -lost\n", 100);
  EXPECT_TRUE(has(out, " +kept")) << "got:\n" << out;
  EXPECT_TRUE(has(out, " -lost")) << "got:\n" << out;
  EXPECT_TRUE(has(out, "+1 -1")) << "got:\n" << out;
}

TEST(git_cmd, test_diff_header_path_splits_the_pair_at_its_midpoint) {
  // A file under a directory named `x b` puts the ` b/` separator inside
  // the path, so the first match is the wrong one.
  EXPECT_EQ(detail::diff_header_path("diff --git a/x b/y b/x b/y"), "x b/y");
  // `--no-prefix` and custom prefixes leave no ` b/` at all.
  EXPECT_EQ(detail::diff_header_path("diff --git x x"), "x");
  EXPECT_EQ(detail::diff_header_path("diff --git src/main.rs src/main.rs"), "src/main.rs");
  // Prefixes are matched against each other, not by name, so a custom
  // `--dst-prefix` reads like any other pair.
  EXPECT_EQ(detail::diff_header_path("diff --git a/f.txt w/f.txt"), "f.txt");
  EXPECT_EQ(detail::diff_header_path("diff --git i/f.txt w/f.txt"), "f.txt");
  // A rename's halves disagree past their first component, so the ` b/`
  // split still names the destination.
  EXPECT_EQ(detail::diff_header_path("diff --git a/old.txt b/new.txt"), "new.txt");
}

TEST(git_cmd, test_diff_header_path_does_not_split_single_path_headers) {
  // `diff --cc` names one path. Splitting its remainder at the midpoint
  // would read a file called `dup dup` as the file `dup` named twice.
  EXPECT_EQ(detail::diff_header_path("diff --cc dup dup"), "dup dup");
  EXPECT_EQ(detail::diff_header_path("diff --combined dup dup"), "dup dup");
  EXPECT_EQ(detail::diff_header_path("diff --cc a/x b/x"), "a/x b/x");
}

TEST(git_cmd, test_parse_hunk_header_counts) {
  const std::optional<detail::HunkHeader> h =
      detail::parse_hunk_header("@@ -10,3 +10,4 @@ fn ctx() {");
  ASSERT_TRUE(h.has_value()) << "unified header";
  EXPECT_EQ(h->parents, (std::vector<size_t>{3}));
  EXPECT_EQ(h->new_, 4u);
  EXPECT_EQ(h->prefix_width, 1u);

  // Omitted counts mean one line.
  const std::optional<detail::HunkHeader> single = detail::parse_hunk_header("@@ -1 +1 @@");
  ASSERT_TRUE(single.has_value()) << "single-line header";
  EXPECT_EQ(single->parents, (std::vector<size_t>{1}));
  EXPECT_EQ(single->new_, 1u);

  // A combined header lists one range per parent, in marker-column order.
  // Every one of them bounds the hunk body.
  const std::optional<detail::HunkHeader> combined =
      detail::parse_hunk_header("@@@ -1,1 -1,4 +1,5 @@@");
  ASSERT_TRUE(combined.has_value()) << "combined header";
  EXPECT_EQ(combined->parents, (std::vector<size_t>{1, 4}));
  EXPECT_EQ(combined->new_, 5u);
  EXPECT_EQ(combined->prefix_width, 2u);

  EXPECT_FALSE(detail::parse_hunk_header("@ -1,1 +1,1 @").has_value());
  EXPECT_FALSE(detail::parse_hunk_header("-- ").has_value());
  EXPECT_FALSE(detail::parse_hunk_header("---").has_value());
}

TEST(git_cmd, test_compact_diff_non_ascii_body_line_without_a_marker_does_not_panic) {
  // `--word-diff` / `--color-words` emit body lines with no marker column,
  // so content lands where the markers are sliced. Slicing by byte index
  // split a leading multi-byte character and aborted the process.
  const std::string out = compact_diff(
      "diff --git a/f.txt b/f.txt\n@@ -1,3 +1,3 @@\n-old\n+new\nécole ancienne ligne\n", 100);
  EXPECT_TRUE(has(out, "-old")) << "got:\n" << out;
  EXPECT_TRUE(has(out, "+new")) << "got:\n" << out;
  EXPECT_TRUE(has(out, "école ancienne ligne")) << "got:\n" << out;
}

TEST(git_cmd, test_compact_diff_combined_hunk_ends_at_its_declared_length) {
  // Every parent's declared range bounds the body. Charging only the
  // first parent left `old` unable to converge on real conflict output,
  // so the hunk never closed by count and the mbox / signature / prose
  // guard did not apply to combined sections at all.
  const std::string conflict =
      "diff --cc f.txt\n@@@ -1,1 -1,1 +1,5 @@@\n++<<<<<<<\n +main\n++=======\n+ side\n++>>>>>>>\n-- "
      "\ntrailing signature\n";
  const std::string out = compact_diff(conflict, 100);
  EXPECT_FALSE(has(out, "trailing signature")) << "got:\n" << out;
  EXPECT_FALSE(has(out, "-- ")) << "got:\n" << out;
  EXPECT_TRUE(has(out, "+5 -0")) << "got:\n" << out;
}

TEST(git_cmd, test_compact_diff_combined_hunk_keeps_second_parent_removals) {
  // `-1,2 -1,4 +1,2`: two removals spend only the second parent's budget.
  // Closing on the first parent and the result alone dropped them with no
  // tally and no truncation note — a silent loss.
  const std::string out =
      compact_diff("diff --cc f.txt\n@@@ -1,2 -1,4 +1,2 @@@\n  a\n  b\n -x\n -y\n", 100);
  EXPECT_TRUE(has(out, " -x")) << "got:\n" << out;
  EXPECT_TRUE(has(out, " -y")) << "got:\n" << out;
  EXPECT_TRUE(has(out, "+0 -2")) << "got:\n" << out;
}

TEST(git_cmd, test_compact_diff_flushes_context_from_a_hunk_with_no_change_line) {
  // The buffer drained only on the first change line, so a hunk that ends
  // without one rendered as a bare header with nothing under it.
  const std::string out =
      compact_diff("diff --git a/g.txt b/g.txt\n@@ -1,3 +1,3 @@\n ctx1\n ctx2\n ctx3\n", 100);
  EXPECT_TRUE(has(out, " ctx1")) << "got:\n" << out;
  EXPECT_TRUE(has(out, " ctx3")) << "got:\n" << out;
}

TEST(git_cmd, test_compact_diff_leading_context_does_not_displace_change_lines) {
  // Leading context is exempt from `max_lines`, so the same number of
  // change lines survives whether or not the hunks open with context.
  const auto build = [](bool with_context) -> std::string {
    std::string diff;
    for (int f = 0; f < 30; f++) {
      diff += fmt::format("diff --git a/f{}.rs b/f{}.rs\n", f, f);
      diff += "@@ -1,20 +1,20 @@\n";
      if (with_context) {
        for (int c = 0; c < 3; c++) {
          diff += fmt::format(" ctx{}_{}\n", f, c);
        }
      }
      for (int i = 0; i < 12; i++) {
        diff += fmt::format("-del{}_{}\n", f, i);
      }
    }
    return diff;
  };
  const auto count_changes = [](std::string_view out) -> size_t {
    size_t n = 0;
    for (const std::string_view line : rtk::str::lines(out)) {
      if (rtk::str::starts_with(line, "-del")) n++;
    }
    return n;
  };

  const std::string without = compact_diff(build(false), 500);
  const std::string with = compact_diff(build(true), 500);
  EXPECT_EQ(count_changes(with), count_changes(without))
      << "leading context displaced change lines:\n" << with;
}

TEST(git_cmd, test_compact_diff_leading_context_is_capped_across_the_diff) {
  // The diff-wide cap is what bounds the exemption: without it, a diff of
  // many small hunks would spend three exempt lines on each one.
  std::string diff;
  for (int f = 0; f < 200; f++) {
    diff += fmt::format("diff --git a/f{}.rs b/f{}.rs\n", f, f);
    diff += "@@ -1,4 +1,4 @@\n";
    for (int c = 0; c < 3; c++) {
      diff += fmt::format(" ctx{}_{}\n", f, c);
    }
    diff += fmt::format("-del{}\n", f);
  }
  const std::string result = compact_diff(diff, 500);

  size_t ctx = 0;
  for (const std::string_view line : rtk::str::lines(result)) {
    if (rtk::str::starts_with(line, " ctx")) ctx++;
  }
  EXPECT_TRUE(ctx <= 50) << "leading context must stay within max_lines / 10, got " << ctx
                         << " in:\n"
                         << result;
}

TEST(git_cmd, test_hunk_truncation_note_counts_one_as_singular) {
  EXPECT_EQ(detail::hunk_truncation_note(1, 0),
            std::optional<std::string>("  ... (1 deletion truncated)"));
  EXPECT_EQ(detail::hunk_truncation_note(0, 1),
            std::optional<std::string>("  ... (1 addition truncated)"));
  EXPECT_EQ(detail::hunk_truncation_note(1, 2),
            std::optional<std::string>("  ... (1 deletion, 2 additions truncated)"));
  EXPECT_EQ(detail::hunk_truncation_note(0, 0), std::nullopt);
}

TEST(git_cmd, test_compact_diff_truncation_note_splits_by_sign) {
  // An anchored `^-` audit needs to know how many deletions it did not
  // see, which a merged "N lines truncated" cannot tell it.
  std::string diff = "diff --git a/f.rs b/f.rs\n@@ -1,160 +1,160 @@\n";
  for (int i = 0; i < 80; i++) {
    diff += fmt::format("-del{}\n", i);
    diff += fmt::format("+add{}\n", i);
  }
  const std::string result = compact_diff(diff, 1000);

  EXPECT_TRUE(has(result, "  ... (30 deletions, 30 additions truncated)"))
      << "expected per-sign truncation note, got:\n"
      << result;
}

TEST(git_cmd, test_compact_diff_preserves_full_hunk_header_context) {
  const std::string diff =
      "diff --git a/foo.rs b/foo.rs\n"
      "--- a/foo.rs\n"
      "+++ b/foo.rs\n"
      "@@ -10,3 +10,4 @@ fn important_context() {\n"
      " fn main() {\n"
      "+    println!(\"hello\");\n"
      " }\n";
  const std::string result = compact_diff(diff, 100);
  EXPECT_TRUE(has(result, "@@ -10,3 +10,4 @@ fn important_context() {"))
      << "Expected full hunk header with trailing context, got:\n"
      << result;
}

TEST(git_cmd, test_compact_diff_increased_hunk_limit) {
  // Build a hunk with 25 changed lines — should NOT be truncated with limit 30
  std::string diff = "diff --git a/big.rs b/big.rs\n--- a/big.rs\n+++ b/big.rs\n@@ -1,25 +1,25 @@\n";
  for (int i = 1; i <= 25; i++) {
    diff += fmt::format("+line{}\n", i);
  }
  const std::string result = compact_diff(diff, 500);
  EXPECT_FALSE(has(result, "... (truncated)"))
      << "25 lines should not be truncated with max_hunk_lines=30";
  EXPECT_TRUE(has(result, "+line25"));
}

TEST(git_cmd, test_compact_diff_increased_total_limit) {
  // Build a diff with 150 output result lines across multiple files — should NOT be cut at 100
  std::string diff;
  for (int f = 1; f <= 5; f++) {
    diff += fmt::format(
        "diff --git a/file{}.rs b/file{}.rs\n--- a/file{}.rs\n+++ b/file{}.rs\n@@ -1,20 +1,20 @@\n",
        f, f, f, f);
    for (int i = 1; i <= 20; i++) {
      diff += fmt::format("+line{}_{}\n", f, i);
    }
  }
  const std::string result = compact_diff(diff, 500);
  EXPECT_FALSE(has(result, "more changes truncated"))
      << "5 files × 20 lines should not exceed max_lines=500";
}

/// `Vec<&String>` / `Vec<&str>` → the owned strings an assertion compares against. Template
/// over the borrowed element type so the header's choice of view (`const std::string*`,
/// `std::string_view`, ...) does not change the call sites.
template <typename View>
std::vector<std::string> deref(const std::vector<View>& views) {
  std::vector<std::string> out;
  out.reserve(views.size());
  for (const View& view : views) {
    if constexpr (std::is_pointer_v<View>) {
      out.push_back(*view);
    } else {
      out.emplace_back(view);
    }
  }
  return out;
}

// The `git show` helpers the tests below reach (`show_positionals`, `blob_candidates`,
// `show_route`, `has_content_transform_flag`) take the tokens `run_show` reads, so the Rust test
// module wraps each of them with a tokenizing overload. Same wrappers here.
auto show_positionals(const std::vector<std::string>& args) {
  const std::vector<Token> tokens = detail::tokenize_log_args(args);
  return deref(detail::show_positionals(args, tokens));
}

auto blob_candidates(const std::vector<std::string>& args) {
  const std::vector<Token> tokens = detail::tokenize_log_args(args);
  return deref(detail::blob_candidates(args, tokens));
}

ShowRoute show_route(const std::vector<std::string>& args) {
  const std::vector<Token> tokens = detail::tokenize_log_args(args);
  return detail::show_route(args, tokens);
}

bool has_content_transform_flag(const std::vector<std::string>& args) {
  return detail::has_content_transform_flag(detail::tokenize_log_args(args));
}

TEST(git_cmd, test_is_blob_show_arg) {
  EXPECT_TRUE(detail::is_blob_show_arg("develop:modules/pairs_backtest.py"));
  EXPECT_TRUE(detail::is_blob_show_arg("HEAD:src/main.rs"));
  // Index / merge-stage blobs start with `:` but are still blobs.
  EXPECT_TRUE(detail::is_blob_show_arg(":Cargo.toml"));
  EXPECT_TRUE(detail::is_blob_show_arg(":2:conflict.rs"));
  EXPECT_FALSE(detail::is_blob_show_arg("--pretty=format:%h"));
  EXPECT_FALSE(detail::is_blob_show_arg("--format=short"));
  EXPECT_FALSE(detail::is_blob_show_arg("HEAD"));
  // `:/text` is a commit-message search, not a blob.
  EXPECT_FALSE(detail::is_blob_show_arg(":/fix the bug"));
  // Magic pathspecs are pathspecs, never blobs.
  EXPECT_FALSE(detail::is_blob_show_arg(":(exclude)b.txt"));
  EXPECT_FALSE(detail::is_blob_show_arg(":(top,glob)*.rs"));
  EXPECT_FALSE(detail::is_blob_show_arg(":!b.txt"));
  // `:^` is an exact synonym of `:!` (exclude magic), also a pathspec.
  EXPECT_FALSE(detail::is_blob_show_arg(":^b.txt"));
  // A colons-only token is not a blob object.
  EXPECT_FALSE(detail::is_blob_show_arg(":"));
  EXPECT_FALSE(detail::is_blob_show_arg("::"));

  // Bare hex object IDs (40-char SHA-1, 64-char SHA-256, abbreviated 4..=64 hex).
  EXPECT_TRUE(detail::is_blob_show_arg("44624a8bcb26332b298c2078d0f68675aa1ed269"));
  EXPECT_TRUE(detail::is_blob_show_arg(
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  EXPECT_TRUE(detail::is_blob_show_arg("44624a8"));
  // git resolves abbreviations down to 4 hex digits (MINIMUM_ABBREV), any case.
  EXPECT_TRUE(detail::is_blob_show_arg("44624"));
  EXPECT_TRUE(detail::is_blob_show_arg("4462"));
  EXPECT_TRUE(detail::is_blob_show_arg("44624A8"));
  EXPECT_FALSE(detail::is_blob_show_arg("446"));  // below git's minimum abbreviation
  EXPECT_FALSE(detail::is_blob_show_arg("main"));
  EXPECT_FALSE(detail::is_blob_show_arg("HEAD~1"));

  // Peels that can land on a blob.
  EXPECT_TRUE(detail::is_blob_show_arg("HEAD^{blob}"));
  EXPECT_TRUE(detail::is_blob_show_arg("v1.0^{blob}"));
  EXPECT_TRUE(detail::is_blob_show_arg("v1.0^{}"));
  EXPECT_TRUE(detail::is_blob_show_arg("44624a8^{object}"));
  EXPECT_FALSE(detail::is_blob_show_arg("HEAD^{commit}"));
  EXPECT_FALSE(detail::is_blob_show_arg("HEAD^{tree}"));
  EXPECT_FALSE(detail::is_blob_show_arg("HEAD^{/fix the bug}"));
}

TEST(git_cmd, test_show_route_blob_wins_over_stat_and_format) {
  // Blocking bug #1: git accepts and silently ignores --stat/--numstat/--pretty/
  // --format for a blob target and still dumps the file, so these must NOT shadow
  // the blob path (which would send the blob through lossy UTF-8 decoding).
  EXPECT_EQ(show_route(show_args({"--stat", "HEAD:legacy.pck"})), ShowRoute::Blob);
  EXPECT_EQ(show_route(show_args({"--numstat", "HEAD:legacy.pck"})), ShowRoute::Blob);
  EXPECT_EQ(show_route(show_args({"--format=medium", "HEAD:legacy.pck"})), ShowRoute::Blob);
  EXPECT_EQ(show_route(show_args({"--pretty=oneline", "HEAD:legacy.pck"})), ShowRoute::Blob);
}

TEST(git_cmd, test_show_route_trailing_pathspec_stays_a_blob) {
  // Blocking bug #2: a trailing `-- <path>` beside a blob arg is ignored by git
  // (still a blob dump), so it must not disable blob handling.
  const std::vector<std::string> args = show_args({"HEAD:Cargo.toml", "--", "Cargo.toml"});
  EXPECT_EQ(show_route(args), ShowRoute::Blob);
  EXPECT_EQ(blob_candidates(args), (std::vector<std::string>{"HEAD:Cargo.toml"}));
}

TEST(git_cmd, test_content_transform_flags_are_read_from_tokens) {
  // A transform flag is read from tokens: as `--grep`'s pattern or past `--` it transforms
  // nothing, and git 2.53 prints the plain blob.
  for (const std::string_view flag : {"--ext-diff", "--filters", "--textconv"}) {
    const std::string flag_str(flag);
    EXPECT_TRUE(has_content_transform_flag(show_args({flag, "HEAD:f"})));
    EXPECT_FALSE(has_content_transform_flag(show_args({"--grep", flag, "HEAD:f"})));
    EXPECT_FALSE(has_content_transform_flag(show_args({"HEAD:f", "--", flag})));
  }
  EXPECT_FALSE(has_content_transform_flag(show_args({"--no-textconv", "HEAD:f"})));
}

TEST(git_cmd, test_blob_candidates_skip_flag_operand_with_colon) {
  // Blocking bug #2: `-S 'url:1'`'s operand contains a colon but is the value of
  // a pickaxe flag, not an object — it must not be read as a blob and truncated.
  // The commit is the real (colon-free) object, so this is a commit-diff.
  std::vector<std::string> args = show_args({"-S", "url:1", "HEAD"});
  EXPECT_TRUE(blob_candidates(args).empty());
  EXPECT_EQ(show_route(args), ShowRoute::CommitDiff);
  // `-L <start,end>:<file>` operand likewise carries a colon.
  args = show_args({"-L", "1,2:file.rs", "HEAD"});
  EXPECT_TRUE(blob_candidates(args).empty());
  // A real blob still routes as a blob even with a preceding value flag.
  args = show_args({"-S", "needle", "HEAD:src/main.rs"});
  EXPECT_EQ(blob_candidates(args), (std::vector<std::string>{"HEAD:src/main.rs"}));
  // A value operand that IS a valid-looking blob (`-S 'HEAD:real'`) is the pickaxe
  // value, not an object: the walker excludes it, so only the trailing commit
  // remains and nothing is offered as a windowing candidate.
  args = show_args({"-S", "HEAD:real", "HEAD"});
  EXPECT_TRUE(blob_candidates(args).empty());
}

TEST(git_cmd, test_blob_candidates_short_flag_clusters) {
  // BLOCKER: a short-flag cluster whose value-taking tail consumes the NEXT token
  // (`-wG x:y` == `-w -G x:y`) must skip `x:y` and expose the real blob object, not
  // mistake `x:y` for the blob. Covers the clusters git re-parses.
  for (const std::string_view cluster : {"-wG", "-pS", "-pI", "-pwG", "-wpG"}) {
    const std::vector<std::string> args = show_args({cluster, "x:y", "HEAD:big.txt"});
    EXPECT_EQ(blob_candidates(args), (std::vector<std::string>{"HEAD:big.txt"}))
        << "cluster " << cluster
        << ": x:y is the value flag's operand, HEAD:big.txt the object";
  }
  // An INLINE cluster value (`-Sfoo` == `-S foo`) does NOT consume the next token,
  // so the following object is still exposed.
  std::vector<std::string> args = show_args({"-Sneedle", "HEAD:big.txt"});
  EXPECT_EQ(blob_candidates(args), (std::vector<std::string>{"HEAD:big.txt"}));
  // `-Gx:y` (value flag NOT last, inline value `x:y`) consumes no next token.
  args = show_args({"-Gx:y", "HEAD:big.txt"});
  EXPECT_EQ(blob_candidates(args), (std::vector<std::string>{"HEAD:big.txt"}));
  // A boolean-only cluster (`-wp`) consumes nothing: the object stays a candidate.
  args = show_args({"-wp", "HEAD:big.txt"});
  EXPECT_EQ(blob_candidates(args), (std::vector<std::string>{"HEAD:big.txt"}));
}

TEST(git_cmd, test_show_positionals_read_git_shows_own_short_grammar) {
  // git 2.53 reads `-n` as taking a value only when it is the whole argument: in
  // `git show -pn 2 X:y` the `2` is an object (`fatal: ambiguous argument '2'`).
  std::vector<std::string> args = show_args({"-pn", "2", "HEAD:big.txt"});
  EXPECT_EQ(show_positionals(args), (std::vector<std::string>{"2", "HEAD:big.txt"}));
  args = show_args({"-pn", "HEAD~1", "HEAD:big.txt"});
  EXPECT_EQ(show_positionals(args), (std::vector<std::string>{"HEAD~1", "HEAD:big.txt"}));
  // Solo, `-n` takes the next argument.
  args = show_args({"-n", "2", "HEAD:big.txt"});
  EXPECT_EQ(show_positionals(args), (std::vector<std::string>{"HEAD:big.txt"}));
  // `-l` takes the next argument after `-w`: `git show -wl 5 X:y` dumps the one blob.
  args = show_args({"-wl", "5", "HEAD:big.txt"});
  EXPECT_EQ(show_positionals(args), (std::vector<std::string>{"HEAD:big.txt"}));
  // An attached-only flag takes the rest of its cluster and never the next argument.
  args = show_args({"-M50", "HEAD:big.txt"});
  EXPECT_EQ(show_positionals(args), (std::vector<std::string>{"HEAD:big.txt"}));
}

TEST(git_cmd, test_show_route_colon_pathspec_after_dashdash_is_not_a_blob) {
  // A filename containing a colon AFTER `--` is a pathspec, not a blob target.
  // This `--` is representative of the real CLI path: clap strips the separator,
  // but `run_show` restores it via `restore_double_dash` before calling
  // `show_route`/`show_positionals` (verified live: `git show HEAD -- a:b.txt`
  // renders a commit-diff, not a blob dump).
  const std::vector<std::string> args = show_args({"HEAD", "--", "weird:name.txt"});
  EXPECT_EQ(show_route(args), ShowRoute::CommitDiff);
  EXPECT_TRUE(blob_candidates(args).empty());
}

TEST(git_cmd, test_show_route_plain_cases) {
  EXPECT_EQ(show_route(show_args({"--stat", "HEAD"})), ShowRoute::StatOrFormat);
  EXPECT_EQ(show_route(show_args({"HEAD"})), ShowRoute::CommitDiff);
  EXPECT_EQ(show_route(show_args({"HEAD:src/main.rs"})), ShowRoute::Blob);
  EXPECT_EQ(show_route(show_args({"44624a8bcb26332b298c2078d0f68675aa1ed269"})), ShowRoute::Blob);
  EXPECT_EQ(show_route(show_args({"HEAD^{blob}"})), ShowRoute::Blob);
  EXPECT_EQ(show_route(show_args({"--stat", "44624a8bcb26332b298c2078d0f68675aa1ed269"})),
            ShowRoute::Blob);
}

/// `text.split_whitespace().count()`, the local helper `test_blob_windowing_token_savings`
/// defines for itself.
size_t count_tokens(std::string_view text) {
  return rtk::str::split_whitespace(text).size();
}

TEST(git_cmd, test_blob_windowing_token_savings) {
  // A filter must verify its savings claim with a real fixture. The enforced floor
  // is 20% (CONTRIBUTING.md), and `blob_large.txt` (a real `git show
  // HEAD:src/main.rs | head -350`, ~10.7 KB) has always cleared it: windowing to
  // the 8 KiB head plus a few-token recovery hint is the savings floor. (An earlier
  // revision introduced a synthetic ~107 KB fixture to chase a stale 60% figure
  // that only `.claude/rules/cli-testing.md` still cites; that churn is reverted.)
  const std::string raw = rtk::test::fixture("test/fixtures/git/blob_large.txt");
  EXPECT_TRUE(raw.size() > detail::MAX_BLOB_BYTES.value);
  const auto windowed = blob_truncation(raw, detail::MAX_BLOB_BYTES);
  ASSERT_TRUE(windowed.has_value()) << "large blob should window";
  const auto& [head, remaining, offset] = *windowed;
  (void)remaining;
  (void)offset;
  const double savings =
      100.0 - (static_cast<double>(count_tokens(head)) / static_cast<double>(count_tokens(raw)) *
              100.0);
  EXPECT_TRUE(savings >= 20.0) << fmt::format("expected >=20% token savings, got {:.1f}%", savings);
}

TEST(git_cmd, test_blob_truncation_small_passthrough) {
  // A real committed file under the budget: passed through unchanged. Rust's
  // case read the crate's `Cargo.toml` (~1.7 KB); the C++ tree has no such
  // file, and README.md (6 KB) is the same shape of input.
  const std::string small = rtk::test::fixture("README.md");
  EXPECT_FALSE(blob_truncation(small, detail::MAX_BLOB_BYTES).has_value());
}

TEST(git_cmd, test_blob_truncation_large_windowed) {
  // Real blob fixture (`git show HEAD:src/main.rs | head -350`), ~10.7KB.
  const std::string large = rtk::test::fixture("test/fixtures/git/blob_large.txt");
  const auto windowed = blob_truncation(large, detail::MAX_BLOB_BYTES);
  ASSERT_TRUE(windowed.has_value()) << "large blob should window";
  const auto& [head, remaining, offset] = *windowed;
  EXPECT_TRUE(head.size() <= detail::MAX_BLOB_BYTES.value);
  EXPECT_TRUE(rtk::str::ends_with(head, '\n')) << "head must end at a line boundary";
  const size_t head_lines = rtk::str::lines(head).size();
  // N formula: remaining == total - head_lines, offset == head_lines + 1.
  EXPECT_EQ(offset, head_lines + 1);
  EXPECT_EQ(remaining, rtk::str::lines(large).size() - head_lines);
  EXPECT_TRUE(remaining > 0);
}

TEST(git_cmd, test_blob_truncation_tree_passthrough) {
  // Real tree listing (`git show HEAD:src`): `tree <rev>:<dir>\n\n...`. In the live
  // path the `git cat-file -t` probe classifies a tree as non-blob before this
  // function is ever reached, so the old `starts_with("tree ")` content-sniff was
  // removed; this small (87 B) listing still declines here via the size check.
  const std::string tree = rtk::test::fixture("test/fixtures/git/tree_listing.txt");
  EXPECT_TRUE(rtk::str::starts_with(tree, "tree "));
  EXPECT_FALSE(blob_truncation(tree, detail::MAX_BLOB_BYTES).has_value());
}

TEST(git_cmd, test_blob_truncation_binary_passthrough) {
  std::string binary = rtk::str::repeat("x", 9000);
  binary.push_back('\0');
  EXPECT_FALSE(blob_truncation(binary, detail::MAX_BLOB_BYTES).has_value());
  // Replacement char from lossy UTF-8 decoding of a binary blob.
  const std::string lossy = rtk::str::repeat("y", 9000) + "\u{FFFD}";
  EXPECT_FALSE(blob_truncation(lossy, detail::MAX_BLOB_BYTES).has_value());
}

TEST(git_cmd, test_blob_truncation_giant_single_line_passthrough) {
  // A single line longer than the budget has no line boundary to cut at.
  const std::string giant = rtk::str::repeat("a", 20000);
  EXPECT_FALSE(blob_truncation(giant, detail::MAX_BLOB_BYTES).has_value());
}

TEST(git_cmd, test_blob_truncation_utf8_boundary_no_panic) {
  // Multibyte content so the byte budget can land mid-codepoint: must not panic.
  std::string s;
  while (s.size() < 9000) {
    s += "áéíóú-ñ-日本語";
    s.push_back('\n');
  }
  // Exercise budgets straddling a multibyte char around the window edge.
  (void)blob_truncation(s, detail::MAX_BLOB_BYTES);
  (void)blob_truncation(s, detail::Budget{8191});
  (void)blob_truncation(s, detail::Budget{8193});
  // Should still window (multi-line, over budget) without crashing.
  EXPECT_TRUE(blob_truncation(s, detail::MAX_BLOB_BYTES).has_value());
}

TEST(git_cmd, test_blob_truncation_no_trailing_newline) {
  std::string s;
  for (int i = 0; i < 500; i++) {
    s += fmt::format("line number {} with a bit of content here\n", i);
  }
  s.pop_back();  // drop the final newline
  const auto windowed = blob_truncation(s, detail::MAX_BLOB_BYTES);
  ASSERT_TRUE(windowed.has_value()) << "should window";
  const auto& [head, remaining, offset] = *windowed;
  EXPECT_EQ(offset, rtk::str::lines(head).size() + 1);
  EXPECT_EQ(remaining, rtk::str::lines(s).size() - rtk::str::lines(head).size());
}

TEST(git_cmd, test_compact_blob_show_hint_is_tee_independent) {
  // The recovery hint re-derives the tail from the blob arg itself — no tee file,
  // so it works at any size (N2) and quotes a path with a space for safe paste.
  std::string s;
  for (int i = 0; i < 2000; i++) {
    s += fmt::format("line {} with enough content to exceed the byte budget\n", i);
  }
  const auto windowed = blob_truncation(s, detail::MAX_BLOB_BYTES);
  ASSERT_TRUE(windowed.has_value()) << "should window";
  const size_t offset = std::get<2>(*windowed);
  const std::string out = detail::compact_blob_show(s, "HEAD:my dir/big.lock", {});
  EXPECT_TRUE(out.size() < s.size()) << "windowing must shrink the output";
  const std::string expected =
      fmt::format("[see remaining: rtk proxy git show 'HEAD:my dir/big.lock' | tail -n +{}]",
                  offset);
  EXPECT_TRUE(has(out, expected)) << "hint missing/unquoted: " << rtk::str::debug(out);
  EXPECT_FALSE(has(out, "tail -n +0"));

  // A path containing a single quote must be escaped `'\''` so the hint stays
  // copy-paste safe (the dangerous branch of `quote_word`).
  const std::string out_q = detail::compact_blob_show(s, "HEAD:it's/a.lock", {});
  const std::string expected_q = fmt::format(
      "[see remaining: rtk proxy git show 'HEAD:it'\\''s/a.lock' | tail -n +{}]", offset);
  EXPECT_TRUE(has(out_q, expected_q)) << "single-quote path unescaped: " << rtk::str::debug(out_q);
}

TEST(git_cmd, test_compact_blob_show_hint_survives_rtks_own_hook) {
  // The hook rewrites a bare `git ...` into `rtk git ...`, which windows the dump a
  // second time -- `tail` then has only the hint left to print. The hint must name a
  // command the hook leaves alone.
  std::string s;
  for (int i = 0; i < 2000; i++) {
    s += fmt::format("line {} with enough content to exceed the byte budget\n", i);
  }
  const std::string out = detail::compact_blob_show(s, "HEAD:big.lock", {});
  const std::vector<std::string_view> lines = rtk::str::lines(out);
  ASSERT_FALSE(lines.empty());
  const std::optional<std::pair<std::string_view, std::string_view>> split =
      rtk::str::split_once(lines.back(), "[see remaining: ");
  ASSERT_TRUE(split.has_value()) << "hint";
  const std::string_view rest = split->second;
  ASSERT_TRUE(rtk::str::ends_with(rest, ']'));
  const std::string hint(rtk::str::trim_end_matches(rest, ']'));
  EXPECT_TRUE(rtk::str::starts_with(hint, "rtk proxy git "))
      << "hint must go through proxy: " << rtk::str::debug(hint);
  EXPECT_EQ(rtk::discover::registry::rewrite_command(hint, {}, {}), std::nullopt)
      << "the hook must leave the hint alone: " << rtk::str::debug(hint);
}

TEST(git_cmd, test_compact_blob_show_small_passes_through) {
  // Below the byte budget: returned unchanged, no hint.
  const std::string small = "a few\nshort\nlines\n";
  EXPECT_EQ(detail::compact_blob_show(small, "HEAD:x.txt", {}), small);
}

TEST(git_cmd, test_compact_blob_show_hint_carries_global_args) {
  // `rtk git -C /repo -c core.x=y show HEAD:big` must produce a hint that is
  // runnable from OUTSIDE the repo: the global args go between `git` and `show`,
  // each shell-quoted, so the recovery command targets the same repo.
  std::string s;
  for (int i = 0; i < 2000; i++) {
    s += fmt::format("line {} with enough content to exceed the byte budget\n", i);
  }
  const auto windowed = blob_truncation(s, detail::MAX_BLOB_BYTES);
  ASSERT_TRUE(windowed.has_value()) << "should window";
  const size_t offset = std::get<2>(*windowed);
  const std::vector<std::string> globals = {"-C", "/tmp/my repo", "-c", "core.autocrlf=false"};
  const std::string out = detail::compact_blob_show(s, "HEAD:big.lock", globals);
  // Every token is quoted when needed (`quote_word`, same as the blob arg): the
  // path with a blank is quoted, the plain flags and values are left bare.
  const std::string expected = fmt::format(
      "[see remaining: rtk proxy git -C '/tmp/my repo' -c core.autocrlf=false show "
      "HEAD:big.lock | tail -n +{}]",
      offset);
  EXPECT_TRUE(has(out, expected)) << "global-args hint wrong: " << rtk::str::debug(out);
}

TEST(git_cmd, test_blob_latin1_fixture_passes_through) {
  // Real ISO-8859-1 slice of an Oracle PL/SQL `.pck` (14 KB, contains "MÉTODO",
  // NOT valid UTF-8). Earlier revisions transcoded it to UTF-8 and windowed it,
  // but the head shown was then no longer a byte-exact prefix of git's bytes, so
  // `git show 'rev:path' | tail -n +N` could not reconstruct the original. Under
  // the fidelity invariant, `run_show` windows ONLY content that is valid UTF-8
  // byte-for-byte; anything that would need transcoding passes through unchanged.
  //
  // The decision predicate is `std::str::from_utf8(git_bytes).is_ok()`, so assert
  // the fixture is NOT valid UTF-8 — which is exactly why it takes the byte-exact
  // passthrough path rather than being windowed.
  const std::string bytes = rtk::test::fixture("test/fixtures/git/latin1_blob.pck");
  EXPECT_TRUE(bytes.size() > detail::MAX_BLOB_BYTES.value);
  EXPECT_FALSE(rtk::str::is_valid_utf8(bytes))
      << "a Latin-1 .pck is not valid UTF-8, so it must pass through byte-identically "
         "(exact recovery is impossible once transcoded)";
}

TEST(git_cmd, branch_list_cmd_does_not_add_all_flag_for_plain_branch) {
  const rtk::Command cmd = detail::branch_list_cmd({}, {});
  EXPECT_EQ(cmd.get_args(), (std::vector<std::string>{"branch", "--no-color"}));
}

TEST(git_cmd, branch_list_cmd_keeps_the_users_list_flags) {
  const std::vector<std::string> user = {"-a"};
  const rtk::Command cmd = detail::branch_list_cmd(user, {});
  EXPECT_EQ(cmd.get_args(), (std::vector<std::string>{"branch", "--no-color", "-a"}));
}

TEST(git_cmd, test_filter_branch_output) {
  const std::string output =
      "* main\n  feature/auth\n  fix/bug-123\n  remotes/origin/HEAD -> origin/main\n  "
      "remotes/origin/main\n  remotes/origin/feature/auth\n  remotes/origin/release/v2\n";
  const std::string result = detail::filter_branch_output(output);
  EXPECT_TRUE(has(result, "* main"));
  EXPECT_TRUE(has(result, "feature/auth"));
  EXPECT_TRUE(has(result, "fix/bug-123"));
  // remote-only should show release/v2 but not main or feature/auth (already local)
  EXPECT_TRUE(has(result, "remote-only"));
  EXPECT_TRUE(has(result, "release/v2"));
}

TEST(git_cmd, test_filter_branch_output_without_the_current_branch) {
  // `git branch -l 'feat*'` on main (git 2.53): only the matching branches, no `* ` line.
  const std::string output = "  feat-a\n  feature\n";
  EXPECT_EQ(detail::filter_branch_output(output), "  feat-a\n  feature\n");
}

TEST(git_cmd, test_filter_branch_output_empty_listing_prints_nothing) {
  // `git branch -r` with no remotes and `git branch --list 'nomatch*'` print nothing (git
  // 2.53), and so does the filter.
  EXPECT_EQ(detail::filter_branch_output(""), "");
}

TEST(git_cmd, test_filter_branch_output_head_alias_only_is_gits_listing) {
  // `git branch -a --list '*HEAD*'` in a repo whose remote has a `HEAD` (git 2.53) lists only
  // the alias, which the compact form leaves out, so the filter prints git's listing.
  const std::string output = "  remotes/origin/HEAD -> origin/main\n";
  EXPECT_EQ(detail::filter_branch_output(output), output);
}

TEST(git_cmd, test_filter_branch_no_remotes) {
  const std::string output = "* main\n  develop\n";
  const std::string result = detail::filter_branch_output(output);
  EXPECT_TRUE(has(result, "* main"));
  EXPECT_TRUE(has(result, "develop"));
  EXPECT_FALSE(has(result, "remote-only"));
}

}  // namespace
}  // namespace rtk::cmds::git::git_cmd
