// Port of tests/gain_recall_store_test.rs.
//
// An unusable recall store is a failure `rtk gain` reports with its exit code: the
// reset still clears the tracking history, and the recall view says why it failed.

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/db.hpp"

#include <fmt/format.h>

namespace {

using rtk::core::db::Connection;
using rtk::core::db::Params;

/// A tracking database path and a recall path that holds another
/// application's SQLite file, which the recall store refuses to open.
struct Scratch {
  rtk::core::test_isolation::TempDir dir;
  rtk::Path tracking;
  rtk::Path recall;
};

Scratch scratch() {
  auto dir = rtk::test::tempdir();
  const rtk::Path tracking = dir.path().join(rtk::Path("history.db"));
  const rtk::Path recall = dir.path().join(rtk::Path("other_application.db"));
  Connection::open(recall)
      .expect("open should succeed")
      .pragma_update(std::nullopt, "application_id", rtk::core::db::Value(0x1234'5678))
      .expect("the file should be tagged");
  return Scratch{std::move(dir), tracking, recall};
}

rtk::Output gain(const Scratch& scratch, const std::vector<std::string>& args) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("gain").args(args).env("RTK_DB_PATH", scratch.tracking.as_str()).env(
      "RTK_RECALL_DB", scratch.recall.as_str());
  return cmd.output().expect("spawn rtk");
}

int64_t commands_recorded(const rtk::Path& tracking) {
  return Connection::open(tracking)
      .expect("open should succeed")
      .query_row("SELECT COUNT(*) FROM commands", Params{},
                 [](const rtk::core::db::Row& row) -> rtk::Result<int64_t> {
                   return row.get<int64_t>(0);
                 })
      .expect("commands should be readable");
}

TEST(gain_recall_store_test, reset_clears_the_tracking_history_when_the_recall_store_is_unusable) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  Scratch scratch_dir = scratch();
  // The first run creates the tracking database; then it gets a row.
  EXPECT_TRUE(gain(scratch_dir, {}).status.success());
  Connection::open(scratch_dir.tracking)
      .expect("open should succeed")
      .execute(
          R"SQL(INSERT INTO commands (timestamp, original_cmd, rtk_cmd, input_tokens, output_tokens, saved_tokens, savings_pct)
             VALUES ('2026-01-01T00:00:00Z', 'git log', 'rtk git log', 100, 20, 80, 80.0))SQL",
          Params{})
      .expect("a row should be recorded");
  EXPECT_EQ(commands_recorded(scratch_dir.tracking), 1);

  const rtk::Output output = gain(scratch_dir, {"--reset", "--yes"});

  const std::string stdout_text = rtk::str::from_utf8_lossy(output.stdout_);
  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_EQ(output.status.code(), std::optional<int>(1)) << "stderr: " << stderr_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "Token savings reset to zero."))
      << "stdout: " << stdout_text;
  EXPECT_FALSE(rtk::str::contains(stdout_text, "recall stats reset"))
      << "the recall part did not run: " << stdout_text;
  size_t warnings = 0;
  for (std::string_view line : rtk::str::lines(stderr_text)) {
    if (rtk::str::starts_with(line, "rtk: recall stats were not reset: ")) ++warnings;
  }
  EXPECT_EQ(warnings, 1u) << "stderr: " << stderr_text;
  EXPECT_EQ(commands_recorded(scratch_dir.tracking), 0);
}

TEST(gain_recall_store_test, the_recall_view_fails_saying_why) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  Scratch scratch_dir = scratch();

  const rtk::Output output = gain(scratch_dir, {"--recalls"});

  const std::string stdout_text = rtk::str::from_utf8_lossy(output.stdout_);
  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_EQ(output.status.code(), std::optional<int>(1)) << "stderr: " << stderr_text;
  EXPECT_TRUE(rtk::str::contains(stderr_text, "Recall store unavailable: "))
      << "stderr: " << stderr_text;
  EXPECT_TRUE(stdout_text.empty()) << "a failure is not a report: " << stdout_text;
}

}  // namespace
