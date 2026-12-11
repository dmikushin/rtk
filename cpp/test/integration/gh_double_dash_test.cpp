// Port of tests/gh_double_dash_test.rs.
//
// `--` handling for `rtk gh`. clap carves the `subcommand` positional out of
// the same trailing region as `args`, so restoring the stripped `--` over
// `args` alone shifts the region one token and duplicates the subcommand. The
// one `--` clap strips is rtk's own option terminator — `trailing_var_arg`
// keeps every later one — so it must not reach gh. Stubs `gh` on PATH with a
// script that records its argv.
//
// The Rust tests name their temporary directory through `tempfile::tempdir()`,
// which is `rtk::test::tempdir()` here.
//
// One TEST(gh_double_dash, <rust_test_name>) per `#[test]`. The Rust file is
// `#![cfg(unix)]`, kept unconditionally, and has no `#[cfg(windows)]` test, so
// nothing is dropped. Every test spawns the built `rtk`, so a build without the
// binary skips (rtk::test::rtk_binary_is_built()).

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <cstddef>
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

/// `argv[..n]` as a `Vec<String>`, for an `assert_eq!` against a slice of literals.
std::vector<std::string> first_n(const std::vector<std::string>& argv, size_t n) {
  return std::vector<std::string>(argv.begin(), argv.begin() + static_cast<std::ptrdiff_t>(n));
}

/// Runs `rtk <args>` against a `gh` stub and returns the argv the stub received.
std::vector<std::string> gh_argv(const std::vector<std::string_view>& args) {
  TempDir dir = rtk::test::tempdir();
  const rtk::Path argv_file = dir.path().join(rtk::Path("argv.txt"));
  const rtk::Path stub_path = dir.path().join(rtk::Path("gh"));

  rtk::fs::write(stub_path, fmt::format("#!/bin/sh\nprintf '%s\\n' \"$@\" > {}\nexit 0\n",
                                        shell_quote(argv_file)))
      .expect("write stub");
  // `fs::metadata(&stub_path).permissions()` then `set_mode(0o755)` then
  // `fs::set_permissions`; compat/fs.hpp takes the mode directly.
  rtk::fs::metadata(stub_path).expect("stat stub");
  rtk::fs::set_permissions(stub_path, 0755).expect("chmod stub");

  const std::string path_with_stub = fmt::format("{}:{}", dir.path().display(), path_var());

  const rtk::Output out = rtk::test::rtk_command()
                              .env("PATH", path_with_stub)
                              .env("LC_ALL", "C")
                              .current_dir(dir.path().display())
                              .args(args)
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

/// `a.iter().position(|a| a == needle)`.
std::optional<size_t> position(const std::vector<std::string>& argv, std::string_view needle) {
  for (size_t i = 0; i < argv.size(); ++i) {
    if (argv[i] == needle) return i;
  }
  return std::nullopt;
}

}  // namespace

TEST(gh_double_dash, gh_double_dash_before_subcommand_is_dropped) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // gh 2.46 and 2.100 both answer `gh -- pr view 42` with `unknown command "pr" for "gh"`,
  // and the subcommand must reach gh once, not twice.
  const std::vector<std::string> argv = gh_argv({"gh", "--", "pr", "view", "42"});
  ASSERT_GE(argv.size(), 3u);
  EXPECT_EQ(first_n(argv, 3), (std::vector<std::string>{"pr", "view", "42"})) << debug_vec(argv);
  EXPECT_FALSE(position(argv, "--").has_value())
      << "rtk's own terminator must not reach gh: " << debug_vec(argv);
}

TEST(gh_double_dash, gh_double_dash_after_subcommand_is_dropped) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::vector<std::string> argv = gh_argv({"gh", "api", "--", "repos/o/r"});
  EXPECT_EQ(argv, (std::vector<std::string>{"api", "repos/o/r"})) << debug_vec(argv);
}

TEST(gh_double_dash, gh_double_dash_after_subcommand_is_dropped_before_a_flag) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // gh reads everything past `--` as a positional, so this spelling is `accepts 1 arg(s),
  // received 3` on gh 2.46 and 2.100 while `gh api repos/o/r --jq .name` works.
  const std::vector<std::string> argv = gh_argv({"gh", "api", "--", "repos/o/r", "--jq", ".name"});
  EXPECT_EQ(argv, (std::vector<std::string>{"api", "repos/o/r", "--jq", ".name"})) << debug_vec(argv);
}

TEST(gh_double_dash, gh_double_dash_inside_trailing_region_is_preserved) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::vector<std::string> argv = gh_argv({"gh", "api", "repos/o/r", "--", "--jq", ".name"});
  EXPECT_EQ(argv, (std::vector<std::string>{"api", "repos/o/r", "--", "--jq", ".name"}))
      << debug_vec(argv);
}

TEST(gh_double_dash, gh_escaped_flag_is_not_hoisted_into_flag_position) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // `--watch` sits behind the boundary the user typed; reading it as the PR number and
  // re-emitting it ahead of the `--` would make rtk run a blocking watch the user escaped.
  const std::vector<std::string> argv = gh_argv({"gh", "pr", "checks", "--", "--watch", "42"});
  const std::optional<size_t> watch = position(argv, "--watch");
  const std::optional<size_t> boundary = position(argv, "--");
  ASSERT_TRUE(watch.has_value()) << "--watch forwarded";
  ASSERT_TRUE(boundary.has_value()) << "-- forwarded";
  EXPECT_LT(*boundary, *watch) << "the escaped flag must stay behind the boundary: "
                               << debug_vec(argv);
}

TEST(gh_double_dash, gh_lone_escaped_flag_is_not_hoisted_into_flag_position) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // Nothing else trails the boundary, so counting escaped tokens cannot tell this apart from
  // an escaped PR number, and hoisting it runs the blocking watch the user escaped.
  const std::vector<std::string> argv = gh_argv({"gh", "pr", "checks", "--", "--watch"});
  EXPECT_EQ(argv, (std::vector<std::string>{"pr", "checks", "--", "--watch"})) << debug_vec(argv);
}

TEST(gh_double_dash, gh_lone_escaped_flag_is_not_hoisted_on_the_run_grammar) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::vector<std::string> argv = gh_argv({"gh", "run", "view", "--", "--log"});
  EXPECT_EQ(argv, (std::vector<std::string>{"run", "view", "--", "--log"})) << debug_vec(argv);
}

TEST(gh_double_dash, gh_lone_escaped_identifier_is_still_hoisted) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // Unescaping a token gh reads as a positional anyway is what lets rtk inject `--json`
  // rather than pass the command through.
  const std::vector<std::string> argv = gh_argv({"gh", "pr", "view", "--", "42"});
  ASSERT_GE(argv.size(), 3u);
  EXPECT_EQ(first_n(argv, 3), (std::vector<std::string>{"pr", "view", "42"})) << debug_vec(argv);
  EXPECT_TRUE(position(argv, "--json").has_value())
      << "the escaped identifier must still be hoisted: " << debug_vec(argv);
}

TEST(gh_double_dash, gh_double_dash_inside_a_filtered_subcommand_is_preserved) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::vector<std::string> argv = gh_argv({"gh", "pr", "list", "--", "--state", "open"});
  ASSERT_GE(argv.size(), 3u);
  EXPECT_EQ(std::vector<std::string>(argv.end() - 3, argv.end()),
            (std::vector<std::string>{"--", "--state", "open"}))
      << "an interior -- is the user's own and reaches gh: " << debug_vec(argv);
}
