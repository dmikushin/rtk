// Port of tests/ruff_double_dash_test.rs.
//
// `--` handling for `rtk ruff`. clap's `trailing_var_arg` strips a `--` that
// leads `args`, so without `restore_double_dash` `rtk ruff -- check` reached
// `run()` as `["check"]`, was routed as the `check` subcommand with no path, and
// linted the whole working directory. ruff itself answers `ruff -- check` with
// its usage error, and `ruff check -- check` lints only the file named `check`.
// Stubs `ruff` on PATH with a script that records its argv.
//
// One TEST(ruff_double_dash, <rust_test_name>) per `#[test]`. The Rust file is
// `#![cfg(unix)]`, kept unconditionally, and has no `#[cfg(windows)]` test, so
// nothing is dropped. Each test spawns the built `rtk`, so a build without the
// binary skips (rtk::test::rtk_binary_is_built()).

#include "support/integration.hpp"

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

std::string shell_quote(const rtk::Path& path) {
  return fmt::format("'{}'", rtk::str::replace(path.display(), "'", "'\\''"));
}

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

/// Runs `rtk ruff <args>` against a `ruff` stub and returns the argv the stub received.
std::vector<std::string> ruff_argv(const std::vector<std::string_view>& args) {
  TempDir dir = rtk::test::tempdir();
  const rtk::Path argv_file = dir.path().join(rtk::Path("argv.txt"));
  const rtk::Path stub_path = dir.path().join(rtk::Path("ruff"));

  // `[]` is a clean `check --output-format=json` run, so the filtered path exits 0 too.
  rtk::fs::write(stub_path, fmt::format("#!/bin/sh\nprintf '%s\\n' \"$@\" > {}\necho '[]'\n",
                                        shell_quote(argv_file)))
      .expect("write stub");
  rtk::fs::set_permissions(stub_path, 0755).expect("chmod stub");

  const std::string path_with_stub = fmt::format("{}:{}", dir.path().display(), path_var());

  const rtk::Output out = rtk::test::rtk_command()
                              .arg("ruff")
                              .args(args)
                              .env("PATH", path_with_stub)
                              .env("LC_ALL", "C")
                              .current_dir(dir.path().display())
                              .output()
                              .expect("spawn rtk");

  const rtk::Result<std::string> captured = rtk::fs::read_to_string(argv_file);
  if (captured.is_err()) {
    rtk::panic(fmt::format("read captured argv: {}; rtk stdout={} stderr={}",
                           captured.error().to_string(),
                           rtk::str::from_utf8_lossy(out.stdout_),
                           rtk::str::from_utf8_lossy(out.stderr_)));
  }
  std::vector<std::string> argv;
  for (std::string_view line : rtk::str::lines(captured.value())) argv.emplace_back(line);
  return argv;
}

}  // namespace

TEST(ruff_double_dash, ruff_leading_double_dash_reaches_ruff) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::vector<std::string> argv = ruff_argv({"--", "check"});
  EXPECT_EQ(argv, (std::vector<std::string>{"--", "check"})) << debug_vec(argv);
}

TEST(ruff_double_dash, ruff_check_double_dash_is_forwarded_once) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::vector<std::string> argv = ruff_argv({"check", "--", "check"});
  EXPECT_EQ(argv, (std::vector<std::string>{"check", "--output-format=json", "--", "check"}))
      << debug_vec(argv);
}

TEST(ruff_double_dash, ruff_double_dash_after_a_flag_is_forwarded_once) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::vector<std::string> argv = ruff_argv({"--isolated", "--", "check"});
  EXPECT_EQ(argv, (std::vector<std::string>{"--isolated", "--", "check"})) << debug_vec(argv);
}
