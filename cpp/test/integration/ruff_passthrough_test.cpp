// Port of tests/ruff_passthrough_test.rs.
//
// `rtk ruff` passes subcommands it has no filter for through its passthrough
// cap, except `analyze graph`, whose JSON is only useful whole. These run the
// real `run()` path against a stub ruff that replays output captured with ruff
// 0.16.6: the graph of a 300-module package (`ruff analyze graph big`) and
// `ruff rule E501`.
//
// `include_str!("fixtures/…")` is `rtk::test::fixture("tests/fixtures/…")`, a
// read at run time: the Rust file reads them once, into the constants below.
//
// One TEST(ruff_passthrough, <rust_test_name>) per `#[test]`. The Rust file is
// `#![cfg(unix)]`, kept unconditionally, and has no `#[cfg(windows)]` test, so
// nothing is dropped. Each test spawns the built `rtk`, so a build without the
// binary skips (rtk::test::rtk_binary_is_built()).

#include "support/integration.hpp"
#include "support/fixture.hpp"

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/fs.hpp"
#include "compat/json.hpp"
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

/// The graph of a 300-module package, captured with ruff 0.16.6.
const std::string& GRAPH() {
  static const std::string graph = rtk::test::fixture("tests/fixtures/ruff_analyze_graph_raw.json");
  return graph;
}

/// `ruff rule E501`, captured with ruff 0.16.6.
const std::string& RULE_E501() {
  static const std::string rule = rtk::test::fixture("tests/fixtures/ruff_rule_e501_raw.txt");
  return rule;
}

/// Writes an executable `ruff` in `dir` that prints `fixture` when called with as many
/// arguments as `expected_args`, joined to the same text, and exits 99 otherwise.
void fake_ruff(const rtk::Path& dir, const std::vector<std::string_view>& expected_args,
               const std::string& fixture) {
  const size_t count = expected_args.size();
  const std::string joined = rtk::str::join(expected_args, " ");
  rtk::fs::write(dir.join(rtk::Path("captured")), fixture).expect("write fixture");
  const rtk::Path path = dir.join(rtk::Path("ruff"));
  rtk::fs::write(path,
                 fmt::format("#!/bin/sh\n[ $# = {} ] && [ \"$*\" = \"{}\" ] || {{ echo \"ruff "
                             "got $# args: $*\" >&2; exit 99; }}\ncat \"$(dirname \"$0\")/captured\"\n",
                             count, joined))
      .expect("write fake ruff");
  rtk::fs::set_permissions(path, 0755).expect("chmod fake ruff");
}

/// Runs rtk with `dir` first on PATH, so the fake ruff shadows any real one.
rtk::Output rtk_ruff(const rtk::Path& dir, const std::vector<std::string_view>& args) {
  const std::string path = fmt::format("{}:{}", dir.display(), path_var());
  return rtk::test::rtk_command().arg("ruff").args(args).env("PATH", path).output().expect("run rtk");
}

/// What a failed assertion needs to show: the exit status and stderr.
std::string context(const rtk::Output& out) {
  const std::optional<int> code = out.status.code();
  return fmt::format("exit {}, stderr {}", code ? fmt::format("Some({})", *code) : std::string("None"),
                     rtk::str::debug(rtk::str::from_utf8_lossy(out.stderr_)));
}

}  // namespace

TEST(ruff_passthrough, analyze_graph_json_reaches_the_caller_whole) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  TempDir dir = rtk::test::tempdir();
  // `other_passthrough_subcommands_keep_the_cap` shows the cap is below RULE_E501's length.
  EXPECT_TRUE(GRAPH().size() > RULE_E501().size());
  fake_ruff(dir.path(), {"analyze", "graph", "big"}, GRAPH());

  const rtk::Output out = rtk_ruff(dir.path(), {"analyze", "graph", "big"});
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_EQ(out.status.code(), std::optional<int>(0)) << context(out);
  EXPECT_EQ(rtk::str::trim(stdout_text), rtk::str::trim(GRAPH())) << context(out);
  // `serde_json::from_str::<Value>(&stdout).expect(..)`
  rtk::json::from_str(stdout_text).expect("graph must stay valid JSON");
}

TEST(ruff_passthrough, other_passthrough_subcommands_keep_the_cap) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  TempDir dir = rtk::test::tempdir();
  fake_ruff(dir.path(), {"rule", "E501"}, RULE_E501());

  const rtk::Output out = rtk_ruff(dir.path(), {"rule", "E501"});
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  const std::string_view shown = rtk::str::trim_end(stdout_text);

  EXPECT_EQ(out.status.code(), std::optional<int>(0)) << context(out);
  EXPECT_TRUE(rtk::str::ends_with(shown, "...") &&
              rtk::str::starts_with(RULE_E501(), rtk::str::trim_end_matches(shown, "...")))
      << fmt::format(
             "rule output must be a capped prefix of ruff's, got {} of {} bytes; {}",
             shown.size(), RULE_E501().size(), context(out));
}
