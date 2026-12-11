// Port of tests/pnpm_failure_output_test.rs.
//
// A failed `pnpm install` / `pnpm list` must not lose the reason when pnpm
// (or a wrapper around it) reports it on stdout only. See #2023, #4858.
// The fake-pnpm approach comes from #2593.
//
// One TEST(pnpm_failure_output, <rust_test_name>) per `#[test]`. The Rust file
// is `#![cfg(unix)]`, kept unconditionally, and has no `#[cfg(windows)]` test,
// so nothing is dropped. Every test spawns the built `rtk`, so a build without
// the binary skips (rtk::test::rtk_binary_is_built()).

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <fmt/format.h>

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

/// `std::env::var_os("PATH").unwrap_or_default()`.
std::string path_var() {
  const char* path = std::getenv("PATH");
  return path != nullptr ? std::string(path) : std::string();
}

/// Write a fake `pnpm` that runs `body` as a shell script.
void fake_pnpm(const rtk::Path& dir, std::string_view body) {
  const rtk::Path path = dir.join(rtk::Path("pnpm"));
  rtk::fs::write(path, fmt::format("#!/bin/sh\n{}\n", body)).expect("write fake pnpm");
  // `fs::metadata(&path).permissions()` then `set_mode(0o755)`; compat/fs.hpp
  // takes the mode directly.
  rtk::fs::metadata(path).expect("metadata");
  rtk::fs::set_permissions(path, 0755).expect("chmod fake pnpm");
}

rtk::Output run_rtk(const rtk::Path& dir, const std::vector<std::string_view>& args) {
  const std::string path = fmt::format("{}:{}", dir.display(), path_var());
  // rtk_command() keeps the child's tracking data off the real ~/.local/share/rtk.
  return rtk::test::rtk_command().args(args).env("PATH", path).output().expect("run rtk");
}

std::string text(std::string_view bytes) { return rtk::str::from_utf8_lossy(bytes); }

}  // namespace

TEST(pnpm_failure_output, install_failure_on_stdout_is_shown_filtered) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  TempDir temp = rtk::test::tempdir();
  fake_pnpm(temp.path(),
            "echo 'Progress: resolved 12, reused 0, downloaded 3, added 0'\n"
            "echo 'ERR_PNPM_FETCH_404 GET https://registry.npmjs.org/@missing/pkg: Not Found - "
            "404'\n"
            "exit 1");

  const rtk::Output output = run_rtk(temp.path(), {"pnpm", "install"});
  const std::string stdout_text = text(output.stdout_);

  EXPECT_EQ(output.status.code(), std::optional<int>(1)) << "exit code must propagate";
  EXPECT_TRUE(rtk::str::contains(stdout_text, "ERR_PNPM_FETCH_404"))
      << "got: " << rtk::str::debug(stdout_text);
  EXPECT_FALSE(rtk::str::contains(stdout_text, "Progress:"))
      << "progress must be filtered, got: " << rtk::str::debug(stdout_text);
}

TEST(pnpm_failure_output, install_failure_without_error_keyword_is_not_reported_as_ok) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // A policy gate in front of pnpm: refusal on stdout, no "ERR"/"error" word,
  // so filter_pnpm_install keeps nothing and would print "ok".
  TempDir temp = rtk::test::tempdir();
  fake_pnpm(temp.path(), "echo 'BLOCKED by policy: lockfile changes need review'\nexit 3");

  const rtk::Output output = run_rtk(temp.path(), {"pnpm", "install"});
  const std::string stdout_text = text(output.stdout_);

  EXPECT_EQ(output.status.code(), std::optional<int>(3)) << "exit code must propagate";
  EXPECT_TRUE(rtk::str::contains(stdout_text, "BLOCKED by policy"))
      << "got: " << rtk::str::debug(stdout_text);
  EXPECT_NE(rtk::str::trim(stdout_text), "ok") << "a failure must never read as ok";
}

TEST(pnpm_failure_output, install_failure_with_stderr_keeps_stderr_only) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  TempDir temp = rtk::test::tempdir();
  fake_pnpm(temp.path(),
            "echo 'Progress: resolved 1'\necho 'ERR_PNPM_NO_LOCKFILE missing lockfile' >&2\nexit "
            "1");

  const rtk::Output output = run_rtk(temp.path(), {"pnpm", "install"});
  const std::string stdout_text = text(output.stdout_);
  const std::string stderr_text = text(output.stderr_);

  EXPECT_EQ(output.status.code(), std::optional<int>(1));
  EXPECT_TRUE(rtk::str::contains(stderr_text, "ERR_PNPM_NO_LOCKFILE"))
      << "got: " << rtk::str::debug(stderr_text);
  EXPECT_TRUE(rtk::str::trim(stdout_text).empty())
      << "stdout unchanged when stderr has the reason, got: " << rtk::str::debug(stdout_text);
}

TEST(pnpm_failure_output, install_failure_real_scoped_404_is_shown) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // Real pnpm 10 stdout for the #2023 shape: `%2F` in the URL, U+2009 padding.
  // `env!("CARGO_MANIFEST_DIR").join("tests/fixtures/…")` is RTK_SOURCE_ROOT,
  // the repository root the C++ build bakes in.
  const rtk::Path fixture_path =
      rtk::Path(RTK_SOURCE_ROOT)
          .join(rtk::Path("tests/fixtures/pnpm_install_fetch_404_scoped_raw.txt"));
  TempDir temp = rtk::test::tempdir();
  fake_pnpm(temp.path(), fmt::format("cat '{}'\nexit 1", fixture_path.display()));

  const rtk::Output output = run_rtk(temp.path(), {"pnpm", "install"});
  const std::string stdout_text = text(output.stdout_);

  EXPECT_EQ(output.status.code(), std::optional<int>(1)) << "exit code must propagate";
  EXPECT_TRUE(rtk::str::contains(stdout_text, "ERR_PNPM_FETCH_404"))
      << "got: " << rtk::str::debug(stdout_text);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "@ferr079-nope%2Fpkg-zz"))
      << "got: " << rtk::str::debug(stdout_text);
  EXPECT_FALSE(rtk::str::contains(stdout_text, "Progress:"))
      << "got: " << rtk::str::debug(stdout_text);
}

TEST(pnpm_failure_output, install_failure_with_blank_stderr_shows_stdout_reason) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // stderr holding only a newline carries no reason: stdout must be shown.
  TempDir temp = rtk::test::tempdir();
  fake_pnpm(temp.path(),
            "echo 'ERR_PNPM_FETCH_404 GET https://registry.npmjs.org/@a%2Fb: Not Found - 404'\n"
            "echo >&2\n"
            "exit 1");

  const rtk::Output output = run_rtk(temp.path(), {"pnpm", "install"});
  const std::string stdout_text = text(output.stdout_);

  EXPECT_EQ(output.status.code(), std::optional<int>(1)) << "exit code must propagate";
  EXPECT_TRUE(rtk::str::contains(stdout_text, "ERR_PNPM_FETCH_404"))
      << "got: " << rtk::str::debug(stdout_text);
}

TEST(pnpm_failure_output, install_failure_with_only_noise_on_stdout_shows_it_raw) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // Nothing but progress and the `+` bar: the filter keeps nothing, and an
  // empty output must not hide the failure, so stdout is shown as is.
  TempDir temp = rtk::test::tempdir();
  fake_pnpm(temp.path(),
            "echo 'Progress: resolved 1, reused 0, downloaded 0, added 0'\necho '+'\nexit 2");

  const rtk::Output output = run_rtk(temp.path(), {"pnpm", "install"});
  const std::string stdout_text = text(output.stdout_);

  EXPECT_EQ(output.status.code(), std::optional<int>(2)) << "exit code must propagate";
  EXPECT_EQ(stdout_text, "Progress: resolved 1, reused 0, downloaded 0, added 0\n+\n")
      << "got: " << rtk::str::debug(stdout_text);
}

TEST(pnpm_failure_output, list_failure_from_a_wrapper_shows_every_stdout_line) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // pnpm reports list errors on stderr; a wrapper may refuse on stdout (#4858).
  // Every line is the reason, including the ones without an error keyword.
  TempDir temp = rtk::test::tempdir();
  fake_pnpm(temp.path(),
            "echo 'BLOCKED by policy: pnpm list is not allowed here'\n"
            "echo '  ask an admin to allow it in .policy.yml'\n"
            "echo 'ERR_POLICY_DENIED'\n"
            "exit 1");

  const rtk::Output output = run_rtk(temp.path(), {"pnpm", "list"});
  const std::string stdout_text = text(output.stdout_);

  EXPECT_EQ(output.status.code(), std::optional<int>(1)) << "exit code must propagate";
  EXPECT_TRUE(rtk::str::contains(stdout_text, "BLOCKED by policy"))
      << "got: " << rtk::str::debug(stdout_text);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "  ask an admin to allow it in .policy.yml"))
      << "got: " << rtk::str::debug(stdout_text);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "ERR_POLICY_DENIED"))
      << "got: " << rtk::str::debug(stdout_text);
}
