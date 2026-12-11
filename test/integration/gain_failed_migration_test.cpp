// Port of tests/gain_failed_migration_test.rs.
//
// A migration that cannot run does not take `rtk gain` down: the history is
// shown from the database as it is, and stderr says it was not upgraded.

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

constexpr std::string_view ONE_COMMAND =
    R"SQL(INSERT INTO commands (timestamp, original_cmd, rtk_cmd, input_tokens, output_tokens, saved_tokens, savings_pct)
     VALUES ('2026-01-01T00:00:00Z', 'git log', 'rtk git log', 100, 20, 80, 80.0);)SQL";

/// `{args:?}` for a slice of `&str`.
std::string debug_args(const std::vector<std::string>& args) {
  std::string out = "[";
  for (size_t i = 0; i < args.size(); ++i) {
    if (i > 0) out += ", ";
    out += rtk::str::debug(args[i]);
  }
  out += "]";
  return out;
}

rtk::Output gain(const rtk::Path& tracking, const std::vector<std::string>& args) {
  rtk::Command cmd = rtk::test::rtk_command();
  return cmd.arg("gain")
      .args(args)
      .env("RTK_DB_PATH", tracking.as_str())
      .env("RTK_RECALL_DB", tracking.with_file_name("recall.db").as_str())
      .output()
      .expect("spawn rtk");
}

/// A tracking database stamped by a release, whose next step cannot run because a
/// table holds the name of an index it creates, set up further by `sql`.
rtk::PathBuf stuck_database(const rtk::Path& dir, std::string_view sql) {
  const rtk::Path tracking = dir.join(rtk::Path("history.db"));
  EXPECT_TRUE(gain(tracking, {}).status.success());
  Connection::open(tracking)
      .expect("open should succeed")
      .execute_batch(fmt::format(
          R"SQL(DROP INDEX idx_project_path_timestamp;
             CREATE TABLE idx_project_path_timestamp (x);
             {}
             PRAGMA user_version = 2;)SQL",
          sql))
      .expect("the database should be set up");
  return tracking;
}

rtk::Result<int64_t> count(const rtk::Path& tracking, std::string_view table) {
  return Connection::open(tracking)
      .expect("open should succeed")
      .query_row(fmt::format("SELECT COUNT(*) FROM {}", table), Params{},
                 [](const rtk::core::db::Row& row) -> rtk::Result<int64_t> {
                   return row.get<int64_t>(0);
                 });
}

TEST(gain_failed_migration_test, gain_reports_a_failed_migration_and_shows_the_history) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path tracking = stuck_database(dir.path(), ONE_COMMAND);

  const rtk::Output output = gain(tracking, {"--format", "json"});
  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  const std::string stdout_text = rtk::str::from_utf8_lossy(output.stdout_);
  EXPECT_TRUE(output.status.success()) << stderr_text;
  EXPECT_TRUE(rtk::str::contains(stderr_text, "rtk: tracking database was not upgraded: "))
      << stderr_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "\"total_commands\": 1")) << stdout_text;
  EXPECT_FALSE(rtk::str::contains(stdout_text, "not upgraded"))
      << "the report stays out of the data: " << stdout_text;

  const int64_t stamp =
      Connection::open(tracking)
          .expect("open should succeed")
          .query_row("PRAGMA user_version", Params{},
                     [](const rtk::core::db::Row& row) -> rtk::Result<int64_t> {
                       return row.get<int64_t>(0);
                     })
          .expect("the stamp should be readable");
  EXPECT_EQ(stamp, 2) << "the failed step is not stamped";
}

/// `rtk init` would fail the same step, so a write is not told to run it.
TEST(gain_failed_migration_test, a_write_to_a_table_a_failed_step_would_create_does_not_blame_corruption) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path tracking = stuck_database(dir.path(), "DROP TABLE commands;");

  rtk::Command cmd = rtk::test::rtk_command();
  const rtk::Output output = cmd.args({"ls", "."})
                                 .current_dir(dir.path().as_str())
                                 .env("RTK_DB_PATH", tracking.as_str())
                                 .output()
                                 .expect("spawn rtk");

  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_TRUE(output.status.success()) << stderr_text;
  EXPECT_FALSE(rtk::str::contains(stderr_text, "looks corrupted")) << stderr_text;
}

TEST(gain_failed_migration_test, every_gain_report_says_the_database_was_not_upgraded) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path tracking = stuck_database(dir.path(), "");
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{
           {}, {"--failures"}, {"--history"}, {"--format", "json"}}) {
    const rtk::Output output = gain(tracking, args);
    const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
    EXPECT_TRUE(output.status.success()) << debug_args(args) << ": " << stderr_text;
    EXPECT_EQ(rtk::str::matches_count(stderr_text, "tracking database was not upgraded"), 1u)
        << debug_args(args) << ": " << stderr_text;
  }
}

TEST(gain_failed_migration_test, the_recall_report_says_the_store_was_not_upgraded) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path tracking = dir.path().join(rtk::Path("history.db"));
  rtk::test::recall_store(
      tracking.with_file_name("recall.db"), 1,
      R"SQL(CREATE VIEW recall AS SELECT 'abc' AS hash;
         CREATE TABLE recall_stats (slug TEXT, mode TEXT, elisions INTEGER, recalls INTEGER);)SQL");

  const rtk::Output output = gain(tracking, {"--recalls"});

  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_TRUE(output.status.success()) << stderr_text;
  EXPECT_TRUE(rtk::str::contains(stderr_text, "rtk: recall database was not upgraded: "))
      << stderr_text;
}

/// The step that still fails leaves out no table, so the reset can run.
TEST(gain_failed_migration_test, a_reset_clears_a_database_whose_step_still_fails) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path tracking = stuck_database(dir.path(), ONE_COMMAND);

  const rtk::Output output = gain(tracking, {"--reset", "--yes"});

  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_TRUE(output.status.success()) << stderr_text;
  EXPECT_EQ(count(tracking, "commands").ok(), std::optional<int64_t>(0));
  EXPECT_EQ(rtk::str::matches_count(stderr_text, "tracking database was not upgraded"), 1u)
      << stderr_text;
}

/// A reset that cannot run says why, with the step's cause.
TEST(gain_failed_migration_test, a_reset_the_replay_cannot_help_says_why) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path tracking = dir.path().join(rtk::Path("history.db"));
  EXPECT_TRUE(gain(tracking, {}).status.success());
  // An index holding the name makes the step that creates the table fail.
  Connection::open(tracking)
      .expect("open should succeed")
      .execute_batch(fmt::format(
          R"SQL({}
             DROP TABLE engine_attribution;
             CREATE TABLE blocker (x INTEGER);
             CREATE INDEX engine_attribution ON blocker(x);
             PRAGMA user_version = 1;)SQL",
          ONE_COMMAND))
      .expect("the database should be set up");

  const rtk::Output output = gain(tracking, {"--reset", "--yes"});

  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_FALSE(output.status.success()) << stderr_text;
  EXPECT_TRUE(rtk::str::contains(stderr_text, "tracking database was not upgraded: "))
      << stderr_text;
  EXPECT_EQ(count(tracking, "commands").ok(), std::optional<int64_t>(1)) << "nothing is lost";
}

/// With nothing in the way of the step, the reset has nothing to report.
TEST(gain_failed_migration_test, a_reset_on_a_database_that_upgrades_reports_nothing) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path tracking = stuck_database(dir.path(), "DROP TABLE idx_project_path_timestamp;");

  const rtk::Output output = gain(tracking, {"--reset", "--yes"});

  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_TRUE(output.status.success()) << stderr_text;
  EXPECT_FALSE(rtk::str::contains(stderr_text, "was not upgraded")) << stderr_text;
}

TEST(gain_failed_migration_test, a_reset_reports_a_recall_store_that_is_still_stuck) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path tracking = dir.path().join(rtk::Path("history.db"));
  const rtk::Path store = tracking.with_file_name("recall.db");
  EXPECT_TRUE(gain(tracking, {}).status.success());
  // Every table the reset clears is there, under a name that fails the step's index.
  Connection::open(store)
      .expect("open should succeed")
      .execute_batch(
          R"SQL(CREATE TABLE recall (hash TEXT PRIMARY KEY, command TEXT, created_at INTEGER, recalled INTEGER NOT NULL DEFAULT 0);
             CREATE TABLE tee_reads (path TEXT PRIMARY KEY);
             CREATE TABLE recall_stats (slug TEXT, mode TEXT, elisions INTEGER, recalls INTEGER);
             CREATE TABLE idx_recall_created (x);)SQL")
      .expect("the store should be set up");

  const rtk::Output output = gain(tracking, {"--reset", "--yes"});

  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  const std::string stdout_text = rtk::str::from_utf8_lossy(output.stdout_);
  EXPECT_TRUE(output.status.success()) << stderr_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "recall stats reset to zero")) << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stderr_text, "recall database was not upgraded: "))
      << stderr_text;
}

}  // namespace
