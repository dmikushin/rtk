// Port of tests/gh_pr_checks_failure_test.rs.
//
// `gh pr checks` exits non-zero as a normal result: 1 when a check failed, 8
// while checks are still pending. Its stdout is complete and valid in both
// cases, so skipping the filter there dropped the whole table on the user
// exactly when they were asking why CI was red. These pin that the summary
// survives a non-zero exit without swallowing the exit code, the diagnostics on
// stderr, or a check row.
//
// One TEST(gh_pr_checks_failure, <rust_test_name>) per `#[test]`. The Rust file
// is `#![cfg(unix)]`, kept unconditionally, and has no `#[cfg(windows)]` test,
// so nothing is dropped. Every test spawns the built `rtk`, so a build without
// the binary skips (rtk::test::rtk_binary_is_built()).

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"

namespace {

/// `tempfile::TempDir`: the scratch directory the helpers hand out, dropped
/// at the end of a test. Aliased as `cpp/test/integration/diff_byte_accuracy_test.cpp` does.
using rtk::core::test_isolation::TempDir;

/// `std::env::var("PATH").unwrap_or_default()`.
std::string path_var() {
  const char* path = std::getenv("PATH");
  return path != nullptr ? std::string(path) : std::string();
}

/// Writes an executable `name` in `dir` that runs `body`.
void fake_tool(const rtk::Path& dir, std::string_view name, std::string_view body) {
  const rtk::Path path = dir.join(rtk::Path(name));
  rtk::fs::write(path, fmt::format("#!/bin/sh\n{}\n", body)).expect("write fake tool");
  rtk::fs::set_permissions(path, 0755).expect("chmod fake tool");
}

/// Runs rtk with `dir` first on PATH, so the fake tool shadows any real one.
rtk::Output rtk_with(const rtk::Path& dir, const std::vector<std::string_view>& args) {
  const std::string path = fmt::format("{}:{}", dir.display(), path_var());
  return rtk::test::rtk_command().args(args).env("PATH", path).output().expect("run rtk");
}

/// A `gh` whose `pr checks` prints `table` and exits `code`, the way it does when
/// checks failed (1) or are still running (8).
void fake_gh(const rtk::Path& dir, std::string_view table, int32_t code) {
  const rtk::Path path = dir.join(rtk::Path("checks.txt"));
  rtk::fs::write(path, table).expect("write table");
  fake_tool(dir, "gh", fmt::format("cat {}\nexit {}", path.display(), code));
}

/// Rows as `gh` 2.46 prints them: tab-separated name, state, elapsed, url, description.
constexpr std::string_view RED_TABLE =
    "doc review\tfail\t13s\thttps://example.test/job/1\t\n"
    "fmt\tfail\t7s\thttps://example.test/job/2\t\n"
    "Analyze (rust)\tpass\t4m17s\thttps://example.test/job/3\t\n"
    "check\tpass\t5s\thttps://example.test/job/4\t\n";

}  // namespace

TEST(gh_pr_checks_failure, failing_checks_are_summarised_not_dumped_raw) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  TempDir dir = rtk::test::tempdir();
  fake_gh(dir.path(), RED_TABLE, 1);

  const rtk::Output out = rtk_with(dir.path(), {"gh", "pr", "checks", "123"});
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(rtk::str::contains(stdout_text, "CI Checks Summary:"))
      << "filter must run on a non-zero exit, got:\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "Passed: 2")) << "got:\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "Failed: 2")) << "got:\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "doc review") && rtk::str::contains(stdout_text, "fmt"))
      << "the failed checks are the reason the user ran this, got:\n" << stdout_text;
}

TEST(gh_pr_checks_failure, a_red_run_still_propagates_the_exit_code) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  TempDir dir = rtk::test::tempdir();
  fake_gh(dir.path(), RED_TABLE, 1);

  const rtk::Output out = rtk_with(dir.path(), {"gh", "pr", "checks", "123"});
  EXPECT_EQ(out.status.code(), std::optional<int>(1)) << "gh's exit code must survive";
}

TEST(gh_pr_checks_failure, pending_checks_are_counted_and_exit_eight_survives) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  TempDir dir = rtk::test::tempdir();
  fake_gh(dir.path(),
          "test (ubuntu)\tpending\t0\thttps://example.test/job/5\t\n"
          "test (macos)\tpending\t0\thttps://example.test/job/6\t\n"
          "test (windows)\tpending\t0\thttps://example.test/job/7\t\n"
          "clippy\tpass\t31s\thttps://example.test/job/8\t\n",
          8);

  const rtk::Output out = rtk_with(dir.path(), {"gh", "pr", "checks", "123"});
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "Pending: 3")) << "got:\n" << stdout_text;
  EXPECT_EQ(out.status.code(), std::optional<int>(8)) << "gh exits 8 while checks pend";
}

TEST(gh_pr_checks_failure, a_cancelled_run_does_not_read_as_nothing_wrong) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  TempDir dir = rtk::test::tempdir();
  fake_gh(dir.path(),
          "build\tcancelled\t45s\thttps://example.test/job/1\t\n"
          "test (ubuntu)\tcancelled\t44s\thttps://example.test/job/2\t\n"
          "Security Scan\tskipping\t0\thttps://example.test/job/3\t\n",
          1);

  const rtk::Output out = rtk_with(dir.path(), {"gh", "pr", "checks", "123"});
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(rtk::str::contains(stdout_text, "Skipped/cancelled: 3"))
      << "a cancelled run must not summarise to all zeros, got:\n" << stdout_text;
  EXPECT_EQ(out.status.code(), std::optional<int>(1));
}

TEST(gh_pr_checks_failure, an_error_with_empty_stdout_does_not_become_an_all_zero_summary) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  TempDir dir = rtk::test::tempdir();
  fake_tool(dir.path(), "gh",
            "echo 'GraphQL: Could not resolve to a Repository' >&2\nexit 1");

  const rtk::Output out = rtk_with(dir.path(), {"gh", "pr", "checks", "123"});
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  const std::string stderr_text = rtk::str::from_utf8_lossy(out.stderr_);

  EXPECT_FALSE(rtk::str::contains(stdout_text, "Passed: 0"))
      << "a failed lookup must not read as a PR with zero checks, got:\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stderr_text, "Could not resolve to a Repository"))
      << "the real diagnostic must reach the user, got:\n" << stderr_text;
  EXPECT_EQ(out.status.code(), std::optional<int>(1));
}
