// Port of tests/git_diff_error_test.rs: a `git diff` the caller got wrong fails
// through rtk exactly as it fails in git — same exit code, same error text.
//
// One TEST(git_diff_error, <rust_test_name>) per `#[test]`. The Rust file holds one
// `#[test]` and no `#[cfg(windows)]` one, so nothing is dropped. The test spawns the
// built `rtk`, so a build without the binary skips
// (rtk::test::rtk_binary_is_built()).

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "support/integration.hpp"

namespace {

rtk::Output native(const rtk::Path& repo, const std::vector<std::string_view>& args) {
  rtk::Command cmd = rtk::test::native_command("git");
  rtk::test::isolate_git(cmd);
  cmd.env("LC_ALL", "C").current_dir(repo.as_str()).arg("diff").args(args);
  return cmd.output().expect("git diff");
}

/// Named `rtk_diff`, not `rtk`: a function called `rtk` would not shadow the
/// namespace of that name, it would make every `rtk::` lookup ambiguous.
rtk::Output rtk_diff(const rtk::Path& repo, const std::vector<std::string_view>& args) {
  return rtk::test::rtk_command()
      .env("RTK_NO_TRACK", "1")
      .env("LC_ALL", "C")
      .current_dir(repo.as_str())
      .args({"git", "diff"})
      .args(args)
      .output()
      .expect("rtk git diff");
}

/// `format!("{:?}", args)`, the failure messages' prefix.
std::string debug_args(const std::vector<std::string_view>& args) {
  std::string out = "[";
  bool first = true;
  for (const std::string_view a : args) {
    if (!first) out += ", ";
    first = false;
    out += rtk::str::debug(a);
  }
  out += ']';
  return out;
}

}  // namespace

TEST(git_diff_error, a_rejected_diff_prints_gits_error) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  rtk::core::test_isolation::TempDir repo = rtk::test::temp_git_repo();
  for (const std::vector<std::string_view>& args :
       std::vector<std::vector<std::string_view>>{
           {"--bogus"},
           {"-z", "--bogus"},
           {"--stat", "--bogus"},
           {"--numstat", "--bogus"},
           {"--stat", "no-such-ref"},
       }) {
    const rtk::Output git_out = native(repo.path(), args);
    const rtk::Output rtk_out = rtk_diff(repo.path(), args);

    EXPECT_NE(git_out.status.code(), std::optional<int>(0))
        << debug_args(args) << " fails in git";
    EXPECT_EQ(rtk_out.status.code(), git_out.status.code()) << debug_args(args);
    EXPECT_EQ(rtk::str::from_utf8_lossy(rtk_out.stderr_), rtk::str::from_utf8_lossy(git_out.stderr_))
        << debug_args(args);
  }
}
