// Port of tests/glab_argv_test.rs.
//
// Child-argv tests for `rtk glab`: which argument becomes the MR/issue
// identifier, and where the user's `--` and rtk's own `-R`/`-g` end up. Stubs
// `glab` on PATH with a script that records its argv, so every assertion is on
// what glab actually received.
//
// The Rust tests name their temporary directory through `tempfile::tempdir()`,
// which is `rtk::test::tempdir()` here; the build's twin of
// `tests/common/mod.rs` supplies it.
//
// One TEST(glab_argv, <rust_test_name>) per `#[test]`. The Rust file is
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

/// Runs `rtk <args>` against a `glab` stub that prints `stub_stdout`, and returns
/// the argv the stub received and rtk's stdout.
std::pair<std::vector<std::string>, std::string> run_with_stub(
    const std::vector<std::string_view>& args, std::string_view stub_stdout) {
  TempDir dir = rtk::test::tempdir();
  const rtk::Path argv_file = dir.path().join(rtk::Path("argv.txt"));
  const rtk::Path stub_path = dir.path().join(rtk::Path("glab"));

  rtk::fs::write(stub_path,
                 fmt::format("#!/bin/sh\nprintf '%s\\n' \"$@\" > {}\ncat <<'STUB_EOF'\n{}\nSTUB_EOF\n"
                             "exit 0\n",
                             shell_quote(argv_file), stub_stdout))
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
  return {std::move(argv), rtk::str::from_utf8_lossy(out.stdout_)};
}

/// Runs `rtk <args>` against a `glab` stub and returns the argv the stub received.
std::vector<std::string> glab_argv(const std::vector<std::string_view>& args) {
  return run_with_stub(args, "").first;
}

/// Runs `rtk <args>` against a `glab` stub that prints `stub_stdout`, and returns rtk's stdout.
std::string glab_stdout(const std::vector<std::string_view>& args, std::string_view stub_stdout) {
  return run_with_stub(args, stub_stdout).second;
}

/// `a.iter().position(|a| a == "--web")`: the index of the first match.
std::optional<size_t> position(const std::vector<std::string>& argv, std::string_view needle) {
  for (size_t i = 0; i < argv.size(); ++i) {
    if (argv[i] == needle) return i;
  }
  return std::nullopt;
}

}  // namespace

// ── identifier extraction: a flag's value is never the MR/issue id ──────

TEST(glab_argv, mr_view_page_value_is_not_the_mr_id) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // `-p/--page` takes a value on `glab mr view`; the walker's list omitted it, so "2" was
  // hoisted out of the flag and re-emitted as the MR identifier.
  const std::vector<std::string> argv = glab_argv({"glab", "mr", "view", "--page", "2"});
  EXPECT_EQ(argv, (std::vector<std::string>{"mr", "view", "-F", "json", "--page", "2"}))
      << debug_vec(argv);
}

TEST(glab_argv, mr_view_jq_expression_is_not_the_mr_id) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // `--jq` is a user-supplied projection, so rtk forwards the command untouched rather than
  // injecting `-F json` and reformatting the result as an MR summary.
  const std::vector<std::string> argv = glab_argv({"glab", "mr", "view", "--jq", ".iid"});
  EXPECT_EQ(argv, (std::vector<std::string>{"mr", "view", "--jq", ".iid"})) << debug_vec(argv);
}

TEST(glab_argv, mr_view_jq_output_reaches_the_user_verbatim) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // Long enough that rtk's MR-shaped rendering of it would be the shorter output, so the
  // never-worse guard does not rescue the projection by accident.
  std::vector<std::string> labels;
  for (int i = 0; i < 40; ++i) labels.push_back(fmt::format("\"label-number-{:02}\"", i));
  const std::string payload = fmt::format("[{}]", rtk::str::join(labels, ","));
  const std::string out = glab_stdout({"glab", "mr", "view", "--jq", ".labels"}, payload);
  EXPECT_EQ(rtk::str::trim(out), payload);
}

TEST(glab_argv, issue_view_per_page_value_is_not_the_issue_id) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::vector<std::string> argv = glab_argv({"glab", "issue", "view", "-P", "50"});
  EXPECT_EQ(argv, (std::vector<std::string>{"issue", "view", "-F", "json", "-P", "50"}))
      << debug_vec(argv);
}

TEST(glab_argv, mr_view_keeps_an_explicit_id_ahead_of_a_valued_flag) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::vector<std::string> argv = glab_argv({"glab", "mr", "view", "--page", "2", "42"});
  EXPECT_EQ(argv, (std::vector<std::string>{"mr", "view", "42", "-F", "json", "--page", "2"}))
      << debug_vec(argv);
}

// ── `--` handling ──────────────────────────────────────────────────────

TEST(glab_argv, glab_double_dash_before_subcommand_is_dropped) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // That `--` ended rtk's own option parsing. Forwarding it makes glab stop looking for a
  // subcommand and print its root help instead of the MR.
  const std::vector<std::string> argv = glab_argv({"glab", "--", "mr", "view", "42"});
  EXPECT_EQ(argv, (std::vector<std::string>{"mr", "view", "42", "-F", "json"})) << debug_vec(argv);
}

TEST(glab_argv, glab_double_dash_after_subcommand_is_dropped) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // clap strips a `--` that immediately follows the subcommand too, and glab answers
  // `glab mr -- view 42` with the `mr` help instead of dispatching to `view`.
  const std::vector<std::string> argv = glab_argv({"glab", "mr", "--", "view", "42"});
  EXPECT_EQ(argv, (std::vector<std::string>{"mr", "view", "42", "-F", "json"})) << debug_vec(argv);
}

TEST(glab_argv, glab_double_dash_after_subcommand_is_dropped_before_a_flag) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // glab reads everything past `--` as a positional, so this spelling is `Accepts 1 arg(s),
  // received 2` on glab 1.117 while `glab api projects/1 --paginate` works.
  const std::vector<std::string> argv = glab_argv({"glab", "api", "--", "projects/1", "--paginate"});
  EXPECT_EQ(argv, (std::vector<std::string>{"api", "projects/1", "--paginate"})) << debug_vec(argv);
}

TEST(glab_argv, glab_double_dash_inside_trailing_region_is_preserved) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // An interior `--` is the user's own: rtk forwards it and lets glab answer for it.
  const std::vector<std::string> argv = glab_argv({"glab", "api", "projects/1", "--", "--paginate"});
  EXPECT_EQ(argv, (std::vector<std::string>{"api", "projects/1", "--", "--paginate"}))
      << debug_vec(argv);
}

TEST(glab_argv, glab_escaped_flag_is_not_hoisted_into_flag_position) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // `--web` sits behind the boundary the user typed; reading it as the MR number and
  // re-emitting it ahead of the `--` would make rtk open a browser the user escaped.
  const std::vector<std::string> argv = glab_argv({"glab", "mr", "view", "--", "--web", "42"});
  const std::optional<size_t> web = position(argv, "--web");
  const std::optional<size_t> boundary = position(argv, "--");
  ASSERT_TRUE(web.has_value()) << "--web sent";
  ASSERT_TRUE(boundary.has_value()) << "-- forwarded";
  EXPECT_LT(*boundary, *web) << "the escaped flag must stay behind the boundary: " << debug_vec(argv);
}

TEST(glab_argv, glab_lone_escaped_flag_is_not_hoisted_into_flag_position) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // Same hazard with nothing else behind the boundary: `--web` is the only escaped token, so
  // reading it as the MR number leaves it in flag position with the `--` stranded behind it.
  const std::vector<std::string> argv = glab_argv({"glab", "mr", "view", "--", "--web"});
  EXPECT_EQ(argv, (std::vector<std::string>{"mr", "view", "--", "--web"})) << debug_vec(argv);
}

TEST(glab_argv, glab_lone_escaped_identifier_is_still_hoisted) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // `glab mr view -- 42` views MR 42, so unescaping a token glab reads as a positional anyway
  // is what lets rtk inject `-F json` instead of passing the command through.
  const std::vector<std::string> argv = glab_argv({"glab", "mr", "view", "--", "42"});
  EXPECT_EQ(argv, (std::vector<std::string>{"mr", "view", "42", "-F", "json", "--"}))
      << debug_vec(argv);
}

TEST(glab_argv, glab_repo_flag_is_injected_before_the_boundary) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // glab reads everything past `--` as a positional, so an appended `-R` would arrive as two
  // extra arguments rather than as the repo flag.
  const std::vector<std::string> argv = glab_argv({"glab", "-R", "o/r", "mr", "diff", "--", "42"});
  EXPECT_EQ(argv, (std::vector<std::string>{"mr", "diff", "-R", "o/r", "--", "42"}))
      << debug_vec(argv);
}
