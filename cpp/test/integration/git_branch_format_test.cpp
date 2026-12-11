// Port of tests/git_branch_format_test.rs: `rtk git branch --format` hands git's
// listing through byte-identical: with a template, each line is whatever the caller
// wrote, not an entry of the default layout the compact form reads.
//
// One TEST(git_branch_format, <rust_test_name>) per `#[test]`, in the Rust file's
// order. The Rust file holds no `#[cfg(windows)]` test, so nothing is dropped. Both
// tests spawn the built `rtk`, so a build without the binary skips
// (rtk::test::rtk_binary_is_built()).

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "support/integration.hpp"

namespace {

/// `common::native_command("git")`, isolated.
rtk::Command git(const rtk::Path& repo) {
  rtk::Command cmd = rtk::test::native_command("git");
  rtk::test::isolate_git(cmd);
  cmd.current_dir(repo.as_str());
  return cmd;
}

rtk::Output run(rtk::Command& cmd, std::string_view what) {
  rtk::Result<rtk::Output> out = cmd.output();
  if (out.is_err()) rtk::panic(fmt::format("{}: {}", what, out.error().to_string()));
  // `assert_eq!(out.status.code(), Some(0))`
  if (out.value().status.code() != std::optional<int>(0)) {
    rtk::panic(fmt::format("{}: ExitStatus({})", what, out.value().status.to_string()));
  }
  return std::move(out).value();
}

std::string current_branch(const rtk::Path& repo) {
  rtk::Command cmd = git(repo);
  cmd.args({"branch", "--show-current"});
  const rtk::Output out = run(cmd, "git branch --show-current");
  // `String::from_utf8(out.stdout).expect("utf-8 name")`: the Rust code panics on
  // invalid UTF-8, so a non-UTF-8 name fails here too.
  if (!rtk::str::is_valid_utf8(out.stdout_)) rtk::panic("utf-8 name");
  return std::string(rtk::str::trim(out.stdout_));
}

/// The bytes git prints and the bytes rtk prints for `git branch <args>` in `repo`.
std::pair<std::string, std::string> both(const rtk::Path& repo,
                                         const std::vector<std::string_view>& args) {
  rtk::Command native = git(repo);
  native.arg("branch").args(args);
  const rtk::Output native_out = run(native, "git branch");

  rtk::Command rtk = rtk::test::rtk_command();
  rtk.env("RTK_NO_TRACK", "1").current_dir(repo.as_str()).args({"git", "branch"}).args(args);
  const rtk::Output rtk_out = run(rtk, "rtk git branch");
  return {native_out.stdout_, rtk_out.stdout_};
}

}  // namespace

/// One branch gives a one-line listing, which a compaction that re-indents every entry
/// would change; two give several lines.
TEST(git_branch_format, a_formatted_listing_is_gits_bytes) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  rtk::core::test_isolation::TempDir one = rtk::test::temp_git_repo();
  rtk::core::test_isolation::TempDir two = rtk::test::temp_git_repo();
  // `side` is merged into the current branch and `ahead` is not, so `--merged` and
  // `--no-merged` each list a strict subset.
  for (const std::vector<std::string_view>& args :
       std::vector<std::vector<std::string_view>>{
           {"branch", "side"},
           {"switch", "-q", "-c", "ahead"},
           {"-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "--allow-empty", "-m",
            "ahead"},
           {"switch", "-q", "-"},
       }) {
    rtk::Command cmd = git(two.path());
    cmd.args(args);
    run(cmd, "git setup");
  }

  for (const rtk::Path& repo : {one.path(), two.path()}) {
    const std::string current = current_branch(repo);
    for (const std::vector<std::string_view>& args :
         std::vector<std::vector<std::string_view>>{
             {"--format=%(refname:short)"},
             {"--format", "%(refname:short)"},
             {"--format=%(refname:short)", "--contains", "HEAD"},
             {"--format=%(refname:short)", "--points-at", "HEAD"},
             {"--format=%(refname:short)", "-l", current},
             {"--format=%(HEAD) %(refname:short)"},
             {"--format=%(refname)", "-a"},
             {"--format=%(refname:short)", "--merged", "HEAD"},
             {"--format=%(refname:short)", "--no-merged", "HEAD"},
             {"--format=%(refname:short)", "--sort", "-refname"},
             {"--format=%(refname:short)", "--sort=refname"},
         }) {
      const auto [native, rtk] = both(repo, args);
      // Only `--no-merged` can list nothing: in the repository with one branch, every
      // branch is merged.
      const bool has_no_merged =
          std::find(args.begin(), args.end(), "--no-merged") != args.end();
      ASSERT_TRUE(!native.empty() || has_no_merged)
          << rtk::str::debug(rtk::str::join(args, " ")) << " lists something";
      EXPECT_EQ(rtk::str::from_utf8_lossy(rtk), rtk::str::from_utf8_lossy(native))
          << rtk::str::debug(rtk::str::join(args, " "));
    }
  }
}

/// `-r` in a repository with no remotes lists nothing, and a template does not change that.
TEST(git_branch_format, an_empty_formatted_listing_prints_nothing) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  rtk::core::test_isolation::TempDir repo = rtk::test::temp_git_repo();
  const std::vector<std::string_view> args = {"--format=%(refname:short)", "-r"};

  const auto [native, rtk] = both(repo.path(), args);

  ASSERT_TRUE(native.empty()) << "git lists nothing: " << rtk::str::debug(native);
  EXPECT_EQ(rtk, native);
}
