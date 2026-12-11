// Port of tests/sqlfluff_lint_shortcut_test.rs.
//
// Integration coverage for the generic SQLFluff lint shortcut.
//
// The finite stub records argv and returns a native diagnostic result, so the
// test does not depend on a Python tool being installed in CI.
//
// `include_str!("fixtures/sqlfluff_lint_v4_raw.json")` is
// `rtk::test::fixture("tests/fixtures/sqlfluff_lint_v4_raw.json")`: the Rust
// writes it back out to a path of the test's own, which the stub cats.
//
// One TEST(sqlfluff_lint_shortcut, <rust_test_name>) per `#[test]`. The Rust
// file is `#![cfg(unix)]`, kept unconditionally, and has no `#[cfg(windows)]`
// test, so nothing is dropped. The test spawns the built `rtk`, so a build
// without the binary skips (rtk::test::rtk_binary_is_built()).

#include "support/integration.hpp"
#include "support/fixture.hpp"

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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

/// `{:?}` of a `Vec<String>`.
std::string debug_vec(const std::vector<std::string>& xs) {
  std::string out = "[";
  for (size_t i = 0; i < xs.size(); ++i) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(xs[i]);
  }
  out += "]";
  return out;
}

rtk::Output run_rtk(const rtk::Path& dir, const rtk::Path& capture, const rtk::Path& fixture_path) {
  const rtk::Path stub = dir.join(rtk::Path("sqlfluff"));
  rtk::fs::write(fixture_path,
                 rtk::test::fixture("tests/fixtures/sqlfluff_lint_v4_raw.json"))
      .expect("write sqlfluff fixture");
  rtk::fs::write(stub, fmt::format("#!/bin/sh\nprintf '%s\\n' \"$@\" > '{}'\ncat '{}'\nexit 1\n",
                                   capture.display(), fixture_path.display()))
      .expect("write sqlfluff stub");
  // `fs::metadata(&stub).permissions()` then `set_mode(0o755)` then
  // `fs::set_permissions`; compat/fs.hpp offers the mode directly.
  rtk::fs::metadata(stub).expect("stat sqlfluff stub");
  rtk::fs::set_permissions(stub, 0755).expect("chmod sqlfluff stub");

  const std::string path =
      fmt::format("{}:{}", rtk::expect(stub.parent(), "stub parent").display(), path_var());
  return rtk::test::rtk_command()
      .current_dir(dir.display())
      .env("PATH", path)
      .args({"lint", "sqlfluff", "diagnostic.sql"})
      .output()
      .expect("run rtk");
}

}  // namespace

TEST(sqlfluff_lint_shortcut, generic_bare_path_runs_sqlfluff_lint_and_preserves_diagnostic_exit) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  TempDir dir = rtk::test::tempdir();
  const rtk::Path capture = dir.path().join(rtk::Path("sqlfluff-argv"));
  const rtk::Path fixture_path = dir.path().join(rtk::Path("sqlfluff-output.json"));
  const rtk::Output out = run_rtk(dir.path(), capture, fixture_path);

  // The Rust message is `{out:?}`, the whole `Output`; the status and both
  // streams are what it shows.
  EXPECT_EQ(out.status.code(), std::optional<int>(1))
      << fmt::format("rtk failed: Output {{ status: {}, stdout: {}, stderr: {} }}",
                     out.status.code() ? fmt::format("ExitStatus(unix_wait_status({}))",
                                                     *out.status.code() << 8)
                                       : std::string("ExitStatus(unix_wait_status(-1))"),
                     rtk::str::debug(rtk::str::from_utf8_lossy(out.stdout_)),
                     rtk::str::debug(rtk::str::from_utf8_lossy(out.stderr_)));
  // The captured file is held in a named `std::string`: `str::lines` returns
  // `string_view`s into its argument, and a range-for over `lines(temporary)`
  // does not extend the temporary's lifetime (only the range object is
  // lifetime-extended), so every line would dangle.
  const std::string captured = rtk::fs::read_to_string(capture).expect("read captured sqlfluff argv");
  std::vector<std::string> argv;
  for (std::string_view line : rtk::str::lines(captured)) {
    argv.emplace_back(line);
  }
  EXPECT_EQ(argv, (std::vector<std::string>{"lint", "--format", "json", "diagnostic.sql"}))
      << debug_vec(argv);
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "SQLFluff: 3 violations"))
      << "expected filtered diagnostic, got " << rtk::str::debug(stdout_text);
}
