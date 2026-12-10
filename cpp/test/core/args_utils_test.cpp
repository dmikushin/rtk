// Tests for cpp/src/core/args_utils.cpp, ported from `#[cfg(test)] mod tests`
// in src/core/args_utils.rs. These exercise `restore_double_dash_with_raw`
// directly, as the Rust tests do through their `restore_with_raw` helper.
#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

#include "core/args_utils.hpp"

namespace {

std::vector<std::string> restore_with_raw(std::initializer_list<std::string_view> parsed,
                                          std::initializer_list<std::string_view> raw) {
  std::vector<std::string> parsed_args;
  for (const std::string_view s : parsed) parsed_args.emplace_back(s);
  std::vector<std::string> raw_args;
  for (const std::string_view s : raw) raw_args.emplace_back(s);
  return rtk::core::args_utils::restore_double_dash_with_raw(parsed_args, raw_args);
}

std::vector<std::string> argv_of(std::initializer_list<std::string_view> items) {
  std::vector<std::string> out;
  for (const std::string_view s : items) out.emplace_back(s);
  return out;
}

}  // namespace

// ============ Single "--" swallowed ============

TEST(ArgsUtils, test_single_dash_swallowed) {
  // rtk git diff -- file → clap gave ["file"], restore "--"
  EXPECT_EQ(restore_with_raw({"file"}, {"rtk", "git", "diff", "--", "file"}),
            argv_of({"--", "file"}));
}

TEST(ArgsUtils, test_args_before_dash) {
  // rtk cargo test name -- --nocapture → args before "--" stay before
  EXPECT_EQ(restore_with_raw({"name", "--nocapture"}, {"rtk", "cargo", "test", "name", "--", "--nocapture"}),
            argv_of({"name", "--", "--nocapture"}));
}

// ============ Multiple "--" swallowed ============

TEST(ArgsUtils, test_multiple_dashes_all_swallowed) {
  // rtk git diff -- -- -- → all 3 "--" swallowed, consecutive in output
  EXPECT_EQ(restore_with_raw({}, {"rtk", "git", "diff", "--", "--", "--"}),
            argv_of({"--", "--", "--"}));
}

TEST(ArgsUtils, test_dashes_with_args_between) {
  // rtk git diff -- arg1 -- arg2 → both "--" consumed, preserve positions
  EXPECT_EQ(restore_with_raw({"arg1", "arg2"}, {"rtk", "git", "diff", "--", "arg1", "--", "arg2"}),
            argv_of({"--", "arg1", "--", "arg2"}));
}

TEST(ArgsUtils, test_multiple_dashes_some_preserved) {
  // rtk git diff -- -- → 2 in raw, 1 preserved in parsed
  EXPECT_EQ(restore_with_raw({"--"}, {"rtk", "git", "diff", "--", "--"}), argv_of({"--", "--"}));
}

// ============ "--" already present (no change needed) ============

TEST(ArgsUtils, test_dash_already_preserved) {
  // rtk cargo clippy -p pkg -- -D warnings → clap kept "--"
  EXPECT_EQ(
      restore_with_raw({"-p", "pkg", "--", "-D", "warnings"},
                       {"rtk", "cargo", "clippy", "-p", "pkg", "--", "-D", "warnings"}),
      argv_of({"-p", "pkg", "--", "-D", "warnings"}));
}

TEST(ArgsUtils, test_trailing_dash_preserved) {
  // rtk git diff file -- → trailing "--" preserved
  EXPECT_EQ(restore_with_raw({"file", "--"}, {"rtk", "git", "diff", "file", "--"}),
            argv_of({"file", "--"}));
}

// ============ No "--" in original (no injection) ============

TEST(ArgsUtils, test_no_dash_in_original) {
  // Various cases: branch with /, range, bare word, flags only
  // All should return args unchanged (no injection)
  struct Case {
    std::vector<std::string> raw;
    std::vector<std::string> parsed;
  };
  const std::vector<Case> cases = {
      {argv_of({"rtk", "git", "diff", "feature/auth"}), argv_of({"feature/auth"})},
      {argv_of({"rtk", "git", "diff", "main...feature"}), argv_of({"main...feature"})},
      {argv_of({"rtk", "git", "diff", "main"}), argv_of({"main"})},
      {argv_of({"rtk", "git", "diff", "--stat", "--cached"}), argv_of({"--stat", "--cached"})},
  };
  for (const Case& c : cases) {
    EXPECT_EQ(rtk::core::args_utils::restore_double_dash_with_raw(c.parsed, c.raw), c.parsed);
  }
}

// ============ Edge cases ============

TEST(ArgsUtils, test_duplicate_args_both_sides) {
  // -p pkg1 -p pkg2 -- -p pkg3 → restore after last -p
  EXPECT_EQ(restore_with_raw({"-p", "p1", "-p", "p2", "-p", "p3"},
                             {"rtk", "cargo", "clippy", "-p", "p1", "-p", "p2", "--", "-p", "p3"}),
            argv_of({"-p", "p1", "-p", "p2", "--", "-p", "p3"}));
}

TEST(ArgsUtils, test_empty_args) {
  EXPECT_EQ(restore_with_raw({}, {"rtk", "cargo", "test"}), std::vector<std::string>{});
}

TEST(ArgsUtils, test_cargo_clippy_missing_dash) {
  // No "--" in original → no injection
  EXPECT_EQ(restore_with_raw({"-D", "warnings"}, {"rtk", "cargo", "clippy", "-D", "warnings"}),
            argv_of({"-D", "warnings"}));
}

// ============ Positional collision with command token ============

TEST(ArgsUtils, test_positional_equals_subcommand) {
  // rtk git diff -- diff: filename "diff" same value as subcommand token
  EXPECT_EQ(restore_with_raw({"diff"}, {"rtk", "git", "diff", "--", "diff"}), argv_of({"--", "diff"}));
}

TEST(ArgsUtils, test_cargo_test_named_cargo) {
  // rtk cargo test cargo -- --nocapture: test named "cargo"
  EXPECT_EQ(restore_with_raw({"cargo", "--nocapture"}, {"rtk", "cargo", "test", "cargo", "--", "--nocapture"}),
            argv_of({"cargo", "--", "--nocapture"}));
}

TEST(ArgsUtils, test_consecutive_dashes_before_file) {
  // rtk git diff -- -- file: stable regardless of how many "--" clap consumed
  const std::vector<std::string> raw = argv_of({"rtk", "git", "diff", "--", "--", "file"});
  // Case A: clap consumed one, kept second as positional
  EXPECT_EQ(rtk::core::args_utils::restore_double_dash_with_raw(argv_of({"--", "file"}), raw),
            argv_of({"--", "--", "file"}));
  // Case B: clap consumed both
  EXPECT_EQ(rtk::core::args_utils::restore_double_dash_with_raw(argv_of({"file"}), raw),
            argv_of({"--", "--", "file"}));
}

// ============ Git diff specific cases ============

TEST(ArgsUtils, test_git_diff_ref_before_path) {
  // rtk git diff HEAD -- file
  EXPECT_EQ(restore_with_raw({"HEAD", "file"}, {"rtk", "git", "diff", "HEAD", "--", "file"}),
            argv_of({"HEAD", "--", "file"}));
}

TEST(ArgsUtils, test_git_diff_flags_before_path) {
  // rtk git diff --cached -- file
  EXPECT_EQ(restore_with_raw({"--cached", "file"}, {"rtk", "git", "diff", "--cached", "--", "file"}),
            argv_of({"--cached", "--", "file"}));
}

TEST(ArgsUtils, test_git_diff_multiple_files) {
  // Original issue: multiple files caused "fatal: bad revision"
  EXPECT_EQ(restore_with_raw({"file1", "file2", "file3"}, {"rtk", "git", "diff", "--", "file1", "file2", "file3"}),
            argv_of({"--", "file1", "file2", "file3"}));
}
