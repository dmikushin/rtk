// Port of tests/gain_oversized_test.rs.
//
// Integration tests: `rtk gain` when every tracked row is oversized.
//
// The headline aggregates skip rows whose `input_tokens` pass
// `HEADLINE_INPUT_CAP_TOKENS` (7,500), counting them in
// `GainSummary::oversized_excluded` instead (see `core::tracking`). A tracker
// whose rows are all oversized therefore has rows but no headline rows, which
// must not read as an empty database.
//
// Change: fix-4893-gain-oversized-empty-state (rtk-ai/rtk#4893) — the empty
// state is for a tracker with no rows at all; a tracker whose rows are all
// oversized reports the exclusion and the diagnostic listings instead.

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"

#include <fmt/format.h>

namespace {

/// Pin every directory the binary resolves from the environment, so a runner
/// that exports `XDG_*` cannot reach past the temporary home.
std::vector<std::pair<std::string, std::string>> isolating_env(const rtk::Path& home) {
  return {
      {"HOME", home.as_str()},
      {"RTK_DB_PATH", home.join(rtk::Path("rtk.db")).as_str()},
      {"XDG_CONFIG_HOME", home.join(rtk::Path(".config")).as_str()},
      {"XDG_DATA_HOME", home.join(rtk::Path(".local")).join(rtk::Path("share")).as_str()},
  };
}

/// Run `rtk gain <args>` with HOME isolated to `home`, returning
/// (stdout, stderr) as lossy UTF-8 strings.
std::pair<std::string, std::string> gain_split(const std::vector<std::string>& args,
                                               const rtk::Path& home) {
  // `rtk_command` clears the inherited `RTK_*` and agent-home variables and
  // pins rtk's own paths; `isolating_env` then moves them onto this test's
  // temporary home. `LC_ALL` is this test's to set: it reads rtk's own
  // wording, not a native tool's. The temporary home is also the working
  // directory, so `-p` scopes to the project the fixture recorded into.
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.args(args).current_dir(home.as_str());
  for (const auto& [name, value] : isolating_env(home)) cmd.env(name, value);
  cmd.env("LC_ALL", "C");
  const rtk::Output output = cmd.output().expect("spawn rtk gain");
  if (!output.status.success()) {
    std::string joined;
    for (size_t i = 0; i < args.size(); ++i) {
      if (i > 0) joined += " ";
      joined += args[i];
    }
    rtk::panic(fmt::format("rtk gain {} failed: {}", joined,
                           rtk::str::from_utf8_lossy(output.stderr_)));
  }
  return {rtk::str::from_utf8_lossy(output.stdout_), rtk::str::from_utf8_lossy(output.stderr_)};
}

/// Book one `rtk read` row in the tracker under `home`, for a file of `lines`
/// lines written there. Returns the file's size in bytes.
///
/// `rtk read` applies no line window unless one is asked for, so the row it
/// books is the whole file.
size_t record_read(const rtk::Path& home, size_t lines) {
  std::string content;
  for (size_t i = 0; i < lines; ++i) {
    content += fmt::format("line {:04} lorem ipsum dolor sit amet\n", i);
  }
  const rtk::Path file = home.join(rtk::Path(fmt::format("read-{}.txt", lines)));
  rtk::fs::write(file, content).expect("write fixture file");

  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("read").arg(file.as_str()).current_dir(home.as_str());
  for (const auto& [name, value] : isolating_env(home)) cmd.env(name, value);
  cmd.env("LC_ALL", "C");
  const rtk::Output output = cmd.output().expect("spawn rtk read");
  if (!output.status.success()) {
    rtk::panic(fmt::format("rtk read failed: {}", rtk::str::from_utf8_lossy(output.stderr_)));
  }
  return content.size();
}

/// A tracker holding one row whose input passes the headline cap: a read of a
/// file larger than the ~30,000-char agent cap — 37,000 bytes, ~9,250 tokens.
rtk::core::test_isolation::TempDir oversized_only_home() {
  auto tmp = rtk::test::tempdir();
  const size_t bytes = record_read(tmp.path(), 1'000);
  if (!(bytes > 30'000)) {
    rtk::panic("the fixture must pass the ~30k-char agent cap");
  }
  return tmp;
}

/// A tracker holding one row far under the headline cap (10 lines, ~370
/// bytes), so nothing is excluded.
rtk::core::test_isolation::TempDir under_cap_home() {
  auto tmp = rtk::test::tempdir();
  record_read(tmp.path(), 10);
  return tmp;
}

/// Whether `stdout` has a line that is exactly `line`, so "By Command" does
/// not match "By Command (unfiltered)".
bool has_line(std::string_view stdout_text, std::string_view line) {
  for (std::string_view l : rtk::str::lines(stdout_text)) {
    if (rtk::str::trim_end(l) == line) return true;
  }
  return false;
}

/// A tracker with no rows at all.
rtk::core::test_isolation::TempDir empty_home() { return rtk::test::tempdir(); }

TEST(gain_oversized_test, oversized_only_tracker_is_not_an_empty_database) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto home = oversized_only_home();
  const std::string stdout_text = gain_split({"gain"}, home.path()).first;

  EXPECT_FALSE(rtk::str::contains(stdout_text, "No tracking data yet."))
      << "a tracker whose rows are all oversized must not read as empty: " << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "Total commands:"))
      << "the headline KPIs must still be rendered: " << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "Excluded:"))
      << "the exclusion that emptied the headline must be named: " << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "oversized outputs"))
      << "the exclusion must say what was excluded: " << stdout_text;
  EXPECT_TRUE(has_line(stdout_text, "By Command (unfiltered)"))
      << "the uncapped per-command listing must be rendered and labelled: " << stdout_text;
}

TEST(gain_oversized_test, a_tracker_with_no_oversized_rows_keeps_the_plain_header_and_no_exclusion) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // Nothing was excluded, so the per-command table and the headline count
  // the same rows: no label, and no `Excluded:` line in the summary or any
  // period view.
  auto home = under_cap_home();
  const std::string stdout_text = gain_split({"gain"}, home.path()).first;
  EXPECT_TRUE(has_line(stdout_text, "By Command"))
      << "with nothing excluded the per-command header stays plain: " << stdout_text;
  EXPECT_FALSE(rtk::str::contains(stdout_text, "Excluded:"))
      << "with nothing excluded the summary names no exclusion: " << stdout_text;

  for (const char* flag : {"--all", "--daily", "--monthly", "--weekly"}) {
    const std::string out = gain_split({"gain", flag}, home.path()).first;
    EXPECT_TRUE(rtk::str::contains(out, "TOTAL"))
        << fmt::format("the `rtk gain {}` table must hold the row: {}", flag, out);
    EXPECT_FALSE(rtk::str::contains(out, "Excluded:"))
        << fmt::format("with nothing excluded `rtk gain {}` names no exclusion: {}", flag, out);
  }
}

TEST(gain_oversized_test, oversized_only_tracker_is_excluded_and_counted_in_the_json_export) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // The JSON export returns before the empty-state guard, so it is the
  // ground truth for what the tracker holds: one row, excluded from the
  // headline and counted as oversized.
  auto home = oversized_only_home();
  const std::string stdout_text = gain_split({"gain", "--format", "json"}, home.path()).first;

  const rtk::json::Value export_json = rtk::json::from_str(stdout_text).unwrap_or_else(
      [&stdout_text](rtk::Error e) -> rtk::json::Value {
        rtk::panic(fmt::format("json export: {}: {}", e.to_string(), stdout_text));
      });
  const rtk::json::Value& summary = export_json["summary"];
  EXPECT_EQ(rtk::json::as_i64(summary["total_commands"]), std::optional<int64_t>(0))
      << "the row is over the cap";
  EXPECT_EQ(rtk::json::as_i64(summary["oversized_excluded"]), std::optional<int64_t>(1))
      << "the row is tracked, and excluded from the headline: " << stdout_text;
}

TEST(gain_oversized_test, oversized_only_tracker_reports_no_daily_data_rather_than_no_tracking_data) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto home = oversized_only_home();
  const std::string stdout_text = gain_split({"gain", "--daily"}, home.path()).first;

  EXPECT_FALSE(rtk::str::contains(stdout_text, "No tracking data yet."))
      << "the daily view must not fall back to the empty state: " << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "No daily data available."))
      << "the capped daily table is genuinely empty, and must say so: " << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "Excluded:") &&
              rtk::str::contains(stdout_text, "1 oversized outputs"))
      << "the daily view must name the exclusion that emptied its table: " << stdout_text;
}

TEST(gain_oversized_test, oversized_only_tracker_names_the_exclusion_in_every_period_view) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto home = oversized_only_home();
  for (const char* flag : {"--all", "--monthly", "--weekly"}) {
    const std::string stdout_text = gain_split({"gain", flag}, home.path()).first;
    EXPECT_FALSE(rtk::str::contains(stdout_text, "No tracking data yet."))
        << fmt::format("`rtk gain {}` must not fall back to the empty state: {}", flag, stdout_text);
    EXPECT_TRUE(rtk::str::contains(stdout_text, "Excluded:") &&
                rtk::str::contains(stdout_text, "1 oversized outputs"))
        << fmt::format("`rtk gain {}` must name the exclusion: {}", flag, stdout_text);
  }
}

TEST(gain_oversized_test, oversized_only_project_is_not_an_empty_database) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // `-p` scopes the summary to the working directory, which is where the
  // fixture recorded its one oversized row.
  auto home = oversized_only_home();
  const std::string stdout_text = gain_split({"gain", "-p"}, home.path()).first;

  EXPECT_FALSE(rtk::str::contains(stdout_text, "No tracking data yet."))
      << "a project whose rows are all oversized must not read as empty: " << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "RTK Token Savings (Project Scope)"))
      << "the project-scoped headline must be rendered: " << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "Excluded:") &&
              rtk::str::contains(stdout_text, "1 oversized outputs"))
      << "the project's exclusion must be named: " << stdout_text;
}

TEST(gain_oversized_test, a_tracker_with_no_rows_still_reports_the_empty_state) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // The other half of the fix: the empty state is for a tracker with no
  // rows at all. Without this, deleting the guard would pass the suite.
  auto home = empty_home();
  const std::string stdout_text = gain_split({"gain"}, home.path()).first;

  EXPECT_TRUE(rtk::str::contains(stdout_text, "No tracking data yet."))
      << "a tracker with no rows must still report the empty state: " << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "Run some rtk commands to start tracking savings."))
      << "the empty state must still tell the user what to do: " << stdout_text;
}

}  // namespace
