// Tests for core/tracking.cpp, translated from `mod tests` in
// src/core/tracking.rs. One `TEST(Tracking, <rust_test_name>)` per `#[test]`,
// same inputs and same assertions.
#include "core/tracking.hpp"

#include "compat/fs.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/config.hpp"
#include "core/db.hpp"
#include "core/test_isolation.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"
#include "text/lib.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <unistd.h>

namespace rtk::core::tracking {
namespace {

using rtk::core::db::Connection;
using rtk::core::db::MigrationMode;
using rtk::core::db::OpenFlags;
using rtk::core::db::Schema;
using detail::SchemaVersion;

// `use crate::core::db::testing::{application_id, enable_wal, failing_step,
// spawn_waiter, user_version};` — reached by their qualified names below, since
// `application_id` and `user_version` also name free functions here.

// `apply_migrations` / `seed_schema` / `upgrade_through_tracker` and the other
// helpers, in Rust's order.

// Fixed timestamps bypass record(), which uses the wall clock and prunes old
// rows. The in-memory tracker still creates the real production schema.
void insert_weekly_command(const Tracker& tracker, std::string_view timestamp,
                           std::string_view project_path, std::string_view rtk_cmd, int64_t input,
                           int64_t output, int64_t exec_time_ms) {
  int64_t saved = input - output;
  double savings_pct = (input > 0) ? static_cast<double>(saved) / static_cast<double>(input) * 100.0
                                   : 0.0;
  tracker.conn
      .execute(
          R"SQL(INSERT INTO commands (timestamp, original_cmd, rtk_cmd, project_path,
                 input_tokens, output_tokens, saved_tokens, savings_pct, exec_time_ms)
                 VALUES (?1, 'fixture command', ?2, ?3, ?4, ?5, ?6, ?7, ?8))SQL",
          rtk::core::db::params(timestamp, rtk_cmd, project_path, input, output, saved, savings_pct,
                                exec_time_ms))
      .expect("Failed to insert weekly command fixture");
}

rtk::Result<rtk::Unit> apply_migrations(const Connection& conn, MigrationMode mode,
                                        const std::vector<std::pair<SchemaVersion, rtk::core::db::Migration>>& steps) {
  Schema<SchemaVersion> schema = detail::SCHEMA();
  schema.steps = &steps;
  return rtk::core::db::apply_migrations(conn, schema, mode);
}

/// A database as a build whose newest schema version is `to` leaves it.
void seed_schema(const Connection& conn, SchemaVersion to) {
  std::vector<std::pair<SchemaVersion, rtk::core::db::Migration>> steps(
      detail::MIGRATIONS.begin(),
      detail::MIGRATIONS.begin() + static_cast<int64_t>(to));
  apply_migrations(conn, MigrationMode::Always, steps).expect("seed migrations should succeed");
}

/// Opens `db_path` the way every `rtk <cmd>` does, through the gated path.
Connection upgrade_through_tracker(const rtk::Path& db_path) {
  return rtk::core::user_env::with_path("RTK_DB_PATH", std::optional<rtk::Path>(db_path), [&] {
    return Tracker::new_().expect("upgrade should succeed").conn.conn;
  });
}

/// Creates a table without `IF NOT EXISTS`, so running this step twice on
/// one database fails, whatever later steps do.
rtk::Result<rtk::Unit> create_replay_probe(const Connection& conn) {
  RTK_TRY_VOID(conn.execute("CREATE TABLE replay_probe (x INTEGER)", {}));
  return rtk::Ok();
}

rtk::Result<rtk::Unit> create_later_table(const Connection& conn) {
  RTK_TRY_VOID(conn.execute("CREATE TABLE later_step (x INTEGER)", {}));
  return rtk::Ok();
}

/// A backup restored as `0444` opens read-only; the chmod to `0600` has to be
/// followed by a new connection, or every write fails for the whole process.
/// Skipped where the file stays writable anyway (root).
/// (`#[cfg(unix)]` is unconditional here: PORTING.md keeps Unix-only code.)
bool read_only_copy_of(const rtk::Path& db_path) {
  rtk::core::db::testing::chmod(db_path, 0444);
  rtk::fs::OpenOptions opts;
  opts.write = true;
  return opts.open(db_path).is_err();
}

/// Backdated tracker: one row per retained history table 10 days old,
/// with an explicit retention window.
Tracker tracker_with_10_day_old_rows(int64_t history_days);

/// Backdated tracker: one row per retained history table `age_days` old,
/// with an explicit retention window.
Tracker tracker_with_rows_aged(int64_t history_days, int64_t age_days) {
  Tracker t = Tracker::new_in_memory().expect("in-memory tracker");
  t.history_days = history_days;
  rtk::chrono::DateTime old = rtk::chrono::DateTime::now_utc().plus_seconds(-age_days * 86400);
  std::string old_day = old.date_string();
  std::string old_rfc = old.to_rfc3339();
  t.conn
      .execute(
          R"SQL(INSERT INTO commands
                 (timestamp, original_cmd, rtk_cmd, input_tokens, output_tokens,
                  saved_tokens, savings_pct, exec_time_ms, project_path)
                 VALUES (?1, 'old cmd', 'rtk old cmd', 100, 20, 80, 80.0, 0, ''))SQL",
          rtk::core::db::params(old_rfc))
      .expect("insert backdated command");
  t.conn
      .execute(
          R"SQL(INSERT INTO parse_failures
                 (timestamp, raw_command, error_message, fallback_succeeded)
                 VALUES (?1, 'old raw', 'old err', 1))SQL",
          rtk::core::db::params(old_rfc))
      .expect("insert backdated parse failure");
  t.conn
      .execute(
          R"SQL(INSERT INTO hook_decisions
                 (timestamp, session_id, tool_use_id, raw_cmd, decision, rtk_version)
                 VALUES (?1, 'old session', 'old tool', 'old raw', 'allow', '0.51.0'))SQL",
          rtk::core::db::params(old_rfc))
      .expect("insert backdated hook decision");
  t.conn
      .execute(
          R"SQL(INSERT INTO engine_attribution
                 (day, site, kind, name, calls, tokens_in, tokens_out)
                 VALUES (?1, 'old site', 'pipeline', 'old pipeline', 1, 100, 20))SQL",
          rtk::core::db::params(old_day))
      .expect("insert backdated engine attribution");
  return t;
}

Tracker tracker_with_10_day_old_rows(int64_t history_days) {
  return tracker_with_rows_aged(history_days, 10);
}

/// Three filtered commands (100 + 200 + 300 ms) plus one `rtk claude` TUI session
/// left open for 11 hours, recorded through the passthrough path with no input (#4003).
Tracker tracker_with_interactive_session() {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  for (auto [ms, input] :
       {std::pair<uint64_t, size_t>{100, 1'000}, {200, 2'000}, {300, 3'000}}) {
    tracker.record("git status", "rtk git status", input, input / 4, ms)
        .expect("record filtered command");
  }
  tracker.record("claude", "rtk fallback: claude", 0, 0, 11 * 3'600'000)
      .expect("record interactive session");
  return tracker;
}

/// A database at `to`, closed, and a read-only connection to it: SQLite
/// refuses every write on it with SQLITE_READONLY.
Connection read_only_db_at(const rtk::Path& dir, SchemaVersion to) {
  rtk::Path db_path = dir.join(std::string("history.db"));
  seed_schema(Connection::open(db_path).expect("open should succeed"), to);
  return Connection::open_with_flags(db_path, OpenFlags::kReadOnly())
      .expect("read-only open should succeed");
}

detail::Db behind_db(Connection conn) {
  return detail::Db{std::move(conn), std::optional<std::string>(std::string("disk full"))};
}

Tracker behind_tracker(Connection conn) {
  return Tracker{behind_db(std::move(conn)), DEFAULT_HISTORY_DAYS};
}

}  // namespace

// ── 1. cleanup_old ──

TEST(Tracking, test_cleanup_old_prunes_beyond_configured_history_days) {
  Tracker t = tracker_with_10_day_old_rows(3);

  t.record("git status", "rtk git status fresh", 100, 20, 5).expect("record triggers cleanup_old");

  int64_t stale =
      t.conn
          .query_row(R"SQL(SELECT COUNT(*) FROM commands WHERE rtk_cmd = 'rtk old cmd')SQL", {},
                     [](const rtk::core::db::Row& r) -> rtk::Result<int64_t> {
                       return r.get<int64_t>(0);
                     })
          .expect("count commands");
  EXPECT_EQ(stale, 0) << "10-day-old command should be pruned at 3-day retention";

  int64_t stale_pf =
      t.conn
          .query_row(R"SQL(SELECT COUNT(*) FROM parse_failures WHERE raw_command = 'old raw')SQL", {},
                     [](const rtk::core::db::Row& r) -> rtk::Result<int64_t> {
                       return r.get<int64_t>(0);
                     })
          .expect("count parse_failures");
  EXPECT_EQ(stale_pf, 0) << "10-day-old parse failure should be pruned at 3-day retention";
  EXPECT_TRUE(t.conn
                  .query_row(R"SQL(SELECT COUNT(*) FROM hook_decisions)SQL", {},
                             [](const rtk::core::db::Row& r) -> rtk::Result<int64_t> {
                               return r.get<int64_t>(0);
                             })
                  .expect("count hook decisions") == 0)
      << "10-day-old hook decision should be pruned at 3-day retention";
  EXPECT_TRUE(t.conn
                  .query_row(R"SQL(SELECT COUNT(*) FROM engine_attribution)SQL", {},
                             [](const rtk::core::db::Row& r) -> rtk::Result<int64_t> {
                               return r.get<int64_t>(0);
                             })
                  .expect("count engine attribution") == 0)
      << "10-day-old engine attribution should be pruned at 3-day retention";
}

TEST(Tracking, test_cleanup_old_retains_within_configured_history_days) {
  Tracker t = tracker_with_10_day_old_rows(30);

  t.record("git status", "rtk git status fresh", 100, 20, 5).expect("record triggers cleanup_old");

  int64_t stale =
      t.conn
          .query_row(R"SQL(SELECT COUNT(*) FROM commands WHERE rtk_cmd = 'rtk old cmd')SQL", {},
                     [](const rtk::core::db::Row& r) -> rtk::Result<int64_t> {
                       return r.get<int64_t>(0);
                     })
          .expect("count commands");
  EXPECT_EQ(stale, 1) << "10-day-old command should survive 30-day retention";
  EXPECT_EQ(t.conn
                .query_row(R"SQL(SELECT COUNT(*) FROM hook_decisions)SQL", {},
                           [](const rtk::core::db::Row& r) -> rtk::Result<int64_t> {
                             return r.get<int64_t>(0);
                           })
                .expect("count hook decisions"),
            1)
      << "10-day-old hook decision should survive 30-day retention";
  EXPECT_EQ(t.conn
                .query_row(R"SQL(SELECT COUNT(*) FROM engine_attribution)SQL", {},
                           [](const rtk::core::db::Row& r) -> rtk::Result<int64_t> {
                             return r.get<int64_t>(0);
                           })
                .expect("count engine attribution"),
            1)
      << "10-day-old engine attribution should survive 30-day retention";
}

// ── 2. record / get_recent ──

TEST(Tracking, test_record_reflects_worsening_not_zero) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  // Emitted 150 tokens where plain git emitted 100: a real regression.
  tracker.record("cmd", "rtk cmd worse", 100, 150, 5)
      .expect("Failed to record worsening command");

  // The per-command savings_pct is negative, not the old fake 0%.
  std::vector<CommandRecord> recent = tracker.get_recent(10).expect("Failed to get recent");
  auto rec = std::find_if(recent.begin(), recent.end(),
                          [](const CommandRecord& r) { return r.rtk_cmd == "rtk cmd worse"; });
  ASSERT_NE(rec, recent.end()) << "worsening record not found";
  EXPECT_TRUE(std::abs(rec->savings_pct - (-50.0)) < 1e-9)
      << "expected -50% savings, got " << rec->savings_pct;

  // The unsigned summary counter clamps rather than wrapping to a huge usize.
  GainSummary summary = tracker.get_summary().expect("summary");
  EXPECT_EQ(summary.total_saved, 0u)
      << "unsigned aggregate clamps a negative saving to 0 (never wraps)";
}

// ── 3. weekly grouping ──

TEST(Tracking, test_get_by_week_groups_all_weekdays_monday_through_sunday) {
  for (const std::vector<std::string>& dates :
       std::vector<std::vector<std::string>>{
           {"2026-09-28", "2026-09-29", "2026-09-30", "2026-10-01", "2026-10-02", "2026-10-03",
            "2026-10-04"},
           // ISO week 2020-W53 crosses the calendar-year boundary.
           {"2020-12-28", "2020-12-29", "2020-12-30", "2020-12-31", "2021-01-01", "2021-01-02",
            "2021-01-03"},
           // The leap day belongs to the same Monday-to-Sunday week.
           {"2024-02-26", "2024-02-27", "2024-02-28", "2024-02-29", "2024-03-01", "2024-03-02",
            "2024-03-03"},
       }) {
    Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
    for (const std::string& date : dates) {
      insert_weekly_command(tracker, fmt::format("{}T12:00:00Z", date), "", "rtk git status", 100,
                            25, 10);
    }

    std::vector<WeekStats> weeks = tracker.get_by_week_filtered(std::nullopt).expect("Failed to get weeks");
    // Rust prints `{dates:?}`; the debug form of the list is what a reader needs
    // when it fails, and the dates are ASCII so quoting them is enough.
    EXPECT_EQ(weeks.size(), 1u) << "All seven dates must share a week: "
                                << rtk::str::debug(dates[0]) << " .. " << rtk::str::debug(dates[6]);
    const WeekStats& week = weeks[0];
    EXPECT_EQ(week.week_start, dates[0]);
    EXPECT_EQ(week.week_end, dates[6]);
    EXPECT_EQ(week.commands, 7u);
    EXPECT_EQ(week.input_tokens, 700u);
    EXPECT_EQ(week.output_tokens, 175u);
    EXPECT_EQ(week.saved_tokens, 525u);
  }
}

TEST(Tracking, test_get_by_week_sunday_monday_boundaries_are_chronological) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  // Deliberately insert out of order, one second either side of both
  // boundaries of the week beginning 2026-09-28.
  for (auto [timestamp, input] : {std::pair<const char*, int64_t>{"2026-10-05T00:00:00Z", 40},
                                  {"2026-09-28T00:00:00Z", 20},
                                  {"2026-10-04T23:59:59Z", 30},
                                  {"2026-09-27T23:59:59Z", 10}}) {
    insert_weekly_command(tracker, timestamp, "", "rtk git status", input, 1, input);
  }

  std::vector<WeekStats> weeks = tracker.get_by_week_filtered(std::nullopt).expect("Failed to get weeks");
  std::vector<std::tuple<std::string, std::string, size_t, size_t, uint64_t>> actual;
  for (const WeekStats& week : weeks) {
    actual.emplace_back(week.week_start, week.week_end, week.commands, week.input_tokens,
                        week.total_time_ms);
  }
  std::vector<std::tuple<std::string, std::string, size_t, size_t, uint64_t>> expected = {
      {"2026-09-21", "2026-09-27", 1, 10, 10},
      {"2026-09-28", "2026-10-04", 2, 50, 50},
      {"2026-10-05", "2026-10-11", 1, 40, 40},
  };
  EXPECT_EQ(actual, expected);
}

TEST(Tracking, test_get_by_week_aggregates_weighted_savings_and_execution_time) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  for (auto [timestamp, command, input, output, time] :
       {std::tuple<const char*, const char*, int64_t, int64_t, int64_t>{
            "2026-09-28T09:00:00Z", "rtk git status", 900, 90, 101},
        {"2026-10-02T12:00:00Z", "rtk ls", 100, 90, 202},
        {"2026-10-04T23:59:59Z", "rtk proxy true", 0, 0, 8}}) {
    insert_weekly_command(tracker, timestamp, "", command, input, output, time);
  }

  std::vector<WeekStats> weeks = tracker.get_by_week_filtered(std::nullopt).expect("Failed to get weeks");
  ASSERT_EQ(weeks.size(), 1u);
  const WeekStats& week = weeks[0];
  EXPECT_EQ(week.commands, 3u);
  EXPECT_EQ(week.input_tokens, 1000u);
  EXPECT_EQ(week.output_tokens, 180u);
  EXPECT_EQ(week.saved_tokens, 820u);
  // A mean of the individual rates (90%, 10%, 0%) would be incorrect.
  EXPECT_TRUE(std::abs(week.savings_pct - 82.0) < 1e-9);
  EXPECT_EQ(week.total_time_ms, 303u);
  EXPECT_EQ(week.avg_time_ms, 151u);
  EXPECT_EQ(week.timed_commands, 2u);
}

TEST(Tracking, test_get_by_week_zero_input_has_zero_savings_rate) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  for (auto [timestamp, time] :
       {std::pair<const char*, int64_t>{"2026-09-28T00:00:00Z", 7}, {"2026-10-04T23:59:59Z", 12}}) {
    insert_weekly_command(tracker, timestamp, "", "rtk proxy true", 0, 0, time);
  }

  std::vector<WeekStats> weeks = tracker.get_by_week_filtered(std::nullopt).expect("Failed to get weeks");
  ASSERT_EQ(weeks.size(), 1u);
  const WeekStats& week = weeks[0];
  EXPECT_EQ(week.commands, 2u);
  EXPECT_EQ(week.input_tokens, 0u);
  EXPECT_EQ(week.output_tokens, 0u);
  EXPECT_EQ(week.saved_tokens, 0u);
  EXPECT_EQ(week.savings_pct, 0.0);
  EXPECT_EQ(week.total_time_ms, 0u);
  EXPECT_EQ(week.avg_time_ms, 0u);
  EXPECT_EQ(week.timed_commands, 0u);
}

TEST(Tracking, test_get_by_week_project_filter_includes_exact_and_child_not_sibling) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  rtk::PathBuf project = rtk::PathBuf("projects").join(rtk::Path("demo"));
  rtk::PathBuf child = project.join(rtk::Path("child"));
  rtk::PathBuf sibling = rtk::PathBuf("projects").join(rtk::Path("demo-sibling"));
  rtk::PathBuf unrelated = rtk::PathBuf("elsewhere");
  for (auto [path, input, output, time] :
       {std::tuple<const rtk::PathBuf*, int64_t, int64_t, int64_t>{&project, 100, 20, 10},
        {&child, 200, 50, 20},
        {&sibling, 400, 0, 40},
        {&unrelated, 800, 0, 80}}) {
    insert_weekly_command(tracker, "2026-09-28T12:00:00Z", path->to_string_lossy(),
                          "rtk git status", input, output, time);
  }

  std::vector<WeekStats> weeks = tracker.get_by_week_filtered(project.to_string_lossy())
                                     .expect("Failed to get project weeks");
  ASSERT_EQ(weeks.size(), 1u);
  const WeekStats& week = weeks[0];
  EXPECT_EQ(week.week_start, "2026-09-28");
  EXPECT_EQ(week.week_end, "2026-10-04");
  EXPECT_EQ(week.commands, 2u);
  EXPECT_EQ(week.input_tokens, 300u);
  EXPECT_EQ(week.output_tokens, 70u);
  EXPECT_EQ(week.saved_tokens, 230u);
  EXPECT_TRUE(std::abs(week.savings_pct - 230.0 / 300.0 * 100.0) < 1e-9);
  EXPECT_EQ(week.total_time_ms, 30u);
  EXPECT_EQ(week.avg_time_ms, 15u);
  EXPECT_EQ(tracker.get_by_week_filtered(std::nullopt).expect("Failed to get all weeks")[0].commands,
            4u);
  EXPECT_TRUE(
      tracker.get_by_week_filtered("missing-project").expect("Failed to query missing project").empty());
}

TEST(Tracking, monday_week_join_preserves_input_eligibility_boundary) {
  Tracker tracker = Tracker::new_in_memory().unwrap();
  insert_weekly_command(tracker, "2026-09-28T12:00:00Z", "", "rtk eligible", 7500, 1500, 5);
  insert_weekly_command(tracker, "2026-10-04T23:59:59Z", "", "rtk oversized", 7501, 0, 20);
  std::vector<WeekStats> weeks = tracker.get_by_week_filtered(std::nullopt).unwrap();
  ASSERT_EQ(weeks.size(), 1u);
  EXPECT_EQ(weeks[0].week_start, "2026-09-28");
  EXPECT_EQ(weeks[0].week_end, "2026-10-04");
  EXPECT_EQ(weeks[0].commands, 1u);
  EXPECT_EQ(weeks[0].input_tokens, 7500u);
  EXPECT_EQ(weeks[0].saved_tokens, 6000u);
  EXPECT_EQ(weeks[0].total_time_ms, 5u);
}

TEST(Tracking, test_get_by_week_empty_database) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  EXPECT_TRUE(tracker.get_by_week_filtered(std::nullopt).expect("Failed to get weeks").empty());
  EXPECT_TRUE(
      tracker.get_by_week_filtered("project").expect("Failed to get project weeks").empty());
}

// ── 4. recall accounting ──

TEST(Tracking, repeated_recall_events_charge_actual_output) {
  Tracker tracker = Tracker::new_in_memory().expect("tracker");
  tracker.record("cmd", "rtk cmd", 100, 20, 1).expect("command");
  tracker.record_recall_event(240, std::nullopt, std::nullopt).expect("first read");
  tracker.record_recall_event(240, std::nullopt, std::nullopt).expect("repeat read");
  tracker.record_recall_event(0, std::nullopt, std::nullopt).expect("empty match");
  OutputAccounting accounting = tracker.output_accounting(std::nullopt).expect("accounting");
  EXPECT_EQ(accounting.recall_events, 3);
  EXPECT_EQ(accounting.initial_input_tokens, 100);
  EXPECT_EQ(accounting.initial_output_tokens, 20);
  EXPECT_EQ(accounting.unattributed_recall_events, 3);
  EXPECT_EQ(accounting.retrieved_output_tokens, 120);
  EXPECT_FALSE(accounting.measurement_complete);
  std::vector<RecallEventRecord> events =
      tracker.recall_event_history(100, std::nullopt).expect("events");
  ASSERT_EQ(events.size(), 3u);
  EXPECT_NE(events[0].event_id, events[1].event_id);
  tracker.reset_all().expect("reset");
  EXPECT_EQ(tracker.output_accounting(std::nullopt).expect("reset stats").recall_events, 0);
}

TEST(Tracking, version_three_tracking_upgrades_accounting_without_replaying_initial) {
  Connection conn = Connection::open_in_memory().expect("db");
  detail::migrate_initial(conn).expect("initial");
  detail::migrate_engine_tables(conn).expect("engine");
  conn.execute_batch(
          R"SQL(INSERT INTO commands (timestamp, original_cmd, rtk_cmd,
            input_tokens, output_tokens, saved_tokens, savings_pct)
            VALUES ('2026-11-18', 'cmd', 'rtk cmd', 100, 20, 80, 80);)SQL")
      .expect("legacy row");
  conn.pragma_update(std::nullopt, "user_version",
                     rtk::core::db::Value(detail::number(SchemaVersion::InitialRecheck)))
      .expect("stamp");
  for (int i = 0; i < 2; ++i) {
    detail::run_schema_migrations(conn, MigrationMode::GatedByVersion).expect("upgrade");
    std::tuple<int64_t, int64_t> counts =
        conn
            .query_row(R"SQL(SELECT COUNT(*), COUNT(invocation_id) FROM commands)SQL", {},
                       [](const rtk::core::db::Row& row)
                           -> rtk::Result<std::tuple<int64_t, int64_t>> {
                         return std::make_tuple(RTK_TRY(row.get<int64_t>(0)),
                                                RTK_TRY(row.get<int64_t>(1)));
                       })
            .expect("rows");
    EXPECT_EQ(counts, std::make_tuple(int64_t{1}, int64_t{0}));
    EXPECT_EQ(conn
                  .query_row(R"SQL(SELECT COUNT(*) FROM recall_events)SQL", {},
                             [](const rtk::core::db::Row& row) -> rtk::Result<int64_t> {
                               return row.get<int64_t>(0);
                             })
                  .expect("events"),
              0);
  }
}

TEST(Tracking, migration_keeps_legacy_rows_unattributed_and_is_idempotent) {
  Connection conn = Connection::open_in_memory().expect("db");
  conn.execute_batch(
          R"SQL(CREATE TABLE commands (
            id INTEGER PRIMARY KEY, timestamp TEXT NOT NULL, original_cmd TEXT NOT NULL,
            rtk_cmd TEXT NOT NULL, input_tokens INTEGER NOT NULL, output_tokens INTEGER NOT NULL,
            saved_tokens INTEGER NOT NULL, savings_pct REAL NOT NULL);
            INSERT INTO commands VALUES (1, '2026-10-12T00:00:00Z', 'cmd', 'rtk cmd', 100, 20, 80, 80);
            PRAGMA user_version = 1;)SQL")
      .expect("legacy schema");
  detail::run_schema_migrations(conn, MigrationMode::Always).expect("migrate");
  detail::run_schema_migrations(conn, MigrationMode::Always).expect("repeat migration");
  Tracker tracker{detail::Db{std::move(conn), std::nullopt}, DEFAULT_HISTORY_DAYS};
  std::vector<InvocationRecord> history =
      tracker.invocation_history(100, std::nullopt).expect("history");
  InvocationRecord row = std::move(history[0]);
  history.erase(history.begin());
  EXPECT_EQ(row.saved_tokens, 80);
  EXPECT_FALSE(row.invocation_id.has_value());
  EXPECT_EQ(tracker.output_accounting(std::nullopt).expect("accounting").commands_without_invocation_id,
            1);
}

TEST(Tracking, only_recall_events_without_a_source_invocation_count_as_unattributed) {
  Tracker tracker = Tracker::new_in_memory().expect("tracker");
  tracker.record_recall_event(4, "source-invocation", std::nullopt).expect("sourced event");
  tracker.record_recall_event(4, std::nullopt, std::nullopt).expect("unsourced event");
  OutputAccounting accounting = tracker.output_accounting(std::nullopt).expect("accounting");
  EXPECT_EQ(accounting.recall_events, 2);
  EXPECT_EQ(accounting.unattributed_recall_events, 1);
}

TEST(Tracking, invocation_history_orders_by_timestamp_before_id) {
  Tracker tracker = Tracker::new_in_memory().expect("tracker");
  tracker.conn
      .execute_batch(
          R"SQL(INSERT INTO commands (id, timestamp, original_cmd, rtk_cmd, input_tokens, output_tokens, saved_tokens, savings_pct)
                 VALUES (1, '2026-11-19T00:00:00+00:00', 'middle', 'rtk middle', 10, 2, 8, 80),
                        (2, '2026-11-20T00:00:00+00:00', 'newest', 'rtk newest', 10, 2, 8, 80),
                        (3, '2026-11-18T00:00:00+00:00', 'oldest', 'rtk oldest', 10, 2, 8, 80);)SQL")
      .expect("seed commands");
  std::vector<InvocationRecord> rows = tracker.invocation_history(10, std::nullopt).expect("history");
  std::vector<int64_t> ids;
  for (const InvocationRecord& row : rows) ids.push_back(row.id);
  // Neither id order nor its reverse gives this sequence.
  EXPECT_EQ(ids, (std::vector<int64_t>{2, 1, 3}))
      << "the newest timestamp comes first, whatever its id";
}

TEST(Tracking, recall_event_history_orders_by_timestamp_before_insertion) {
  Tracker tracker = Tracker::new_in_memory().expect("tracker");
  tracker.conn
      .execute_batch(
          R"SQL(INSERT INTO recall_events (event_id, timestamp, emitted_bytes, output_tokens)
                 VALUES ('middle', '2026-11-19T00:00:00+00:00', 4, 1),
                        ('newest', '2026-11-20T00:00:00+00:00', 4, 1),
                        ('oldest', '2026-11-18T00:00:00+00:00', 4, 1);)SQL")
      .expect("seed recall events");
  std::vector<RecallEventRecord> rows =
      tracker.recall_event_history(10, std::nullopt).expect("history");
  std::vector<std::string> ids;
  for (const RecallEventRecord& row : rows) ids.push_back(row.event_id);
  // Neither insertion order nor its reverse gives this sequence.
  EXPECT_EQ(ids, (std::vector<std::string>{"newest", "middle", "oldest"}));
}

TEST(Tracking, history_limits_both_lists_and_breaks_timestamp_ties_newest_first) {
  Tracker tracker = Tracker::new_in_memory().expect("tracker");
  tracker.conn
      .execute_batch(
          R"SQL(WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i < 1002)
             INSERT INTO commands (id, timestamp, original_cmd, rtk_cmd, input_tokens, output_tokens, saved_tokens, savings_pct)
             SELECT i, '2026-11-18', 'cmd', 'rtk cmd', 10, 2, 8, 80 FROM n ORDER BY i;
             WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i < 1002)
             INSERT INTO recall_events (event_id, timestamp, emitted_bytes, output_tokens)
             SELECT CAST(i AS TEXT), '2026-11-18', 8, 2 FROM n ORDER BY i;)SQL")
      .expect("seed history");
  std::vector<InvocationRecord> commands =
      tracker.invocation_history(5000, std::nullopt).expect("commands");
  ASSERT_EQ(commands.size(), 1000u);
  EXPECT_EQ(std::make_tuple(commands[0].id, commands[1].id), std::make_tuple(int64_t{1002}, int64_t{1001}));
  std::vector<RecallEventRecord> events =
      tracker.recall_event_history(5000, std::nullopt).expect("recalls");
  ASSERT_EQ(events.size(), 1000u);
  EXPECT_EQ(std::make_tuple(events[0].event_id, events[1].event_id),
            std::make_tuple(std::string("1002"), std::string("1001")));
}

// ── 5. estimate_tokens / args_display ──

TEST(Tracking, test_estimate_tokens) {
  EXPECT_EQ(estimate_tokens(""), 0u);
  EXPECT_EQ(estimate_tokens("abcd"), 1u);     // 4 chars = 1 token
  EXPECT_EQ(estimate_tokens("abcde"), 2u);    // 5 chars = ceil(1.25) = 2
  EXPECT_EQ(estimate_tokens("a"), 1u);        // 1 char = ceil(0.25) = 1
  EXPECT_EQ(estimate_tokens("12345678"), 2u); // 8 chars = 2 tokens
}

TEST(Tracking, test_args_display) {
  std::vector<std::string> args = {"status", "--short"};
  EXPECT_EQ(args_display(args), "status --short");
  EXPECT_EQ(args_display({}), "");

  std::vector<std::string> single = {"log"};
  EXPECT_EQ(args_display(single), "log");

  std::vector<std::string> quoted = {"-m", "a b", "foo()"};
  EXPECT_EQ(args_display(quoted), "-m 'a b' 'foo()'");
}

// ── 6. Tracker::record + get_recent round-trip ──

TEST(Tracking, test_tracker_record_and_recent) {
  // In-memory: isolated per-test DB, immune to the shared on-disk DB's
  // cross-test races under parallel `cargo test` (see get_recent(N) racing
  // against concurrent inserts from other tests hitting the same file).
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");

  const std::string test_cmd = "rtk git status test";

  tracker.record("git status", test_cmd, 100, 20, 50).expect("Failed to record");

  std::vector<CommandRecord> recent = tracker.get_recent(10).expect("Failed to get recent");

  // Find our specific test record
  auto test_record =
      std::find_if(recent.begin(), recent.end(),
                   [&](const CommandRecord& r) { return r.rtk_cmd == test_cmd; });
  ASSERT_NE(test_record, recent.end()) << "Test record not found in recent commands";

  EXPECT_EQ(test_record->saved_tokens, 80u);
  EXPECT_EQ(test_record->savings_pct, 80.0);
}

/// The headline family (summary + period tables) excludes rows whose
/// input exceeds what the agent would have ingested; the diagnostic
/// listings keep them, and the exclusion is counted so it can be shown.
TEST(Tracking, oversized_rows_leave_the_headline_but_stay_diagnosable) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");

  tracker.record("ls", "rtk ls", 1'000, 500, 5).expect("Failed to record normal row");
  tracker.record("cat huge.log", "rtk cat huge.log", 1'000'000, 100, 5)
      .expect("Failed to record oversized row");

  GainSummary summary = tracker.get_summary().expect("Failed to get summary");
  EXPECT_EQ(summary.oversized_excluded, 1u);
  EXPECT_EQ(summary.total_commands, 1u);
  EXPECT_EQ(summary.total_input, 1'000u);
  EXPECT_TRUE(std::abs(summary.avg_savings_pct - 50.0) < 0.01)
      << "headline must be the capped rate, got " << summary.avg_savings_pct;

  std::vector<DayStats> days = tracker.get_all_days_filtered(std::nullopt).expect("Failed to get days");
  ASSERT_EQ(days.size(), 1u);
  EXPECT_EQ(days[0].input_tokens, 1'000u) << "period tables use the cap too";

  bool diagnosable = false;
  for (const auto& [cmd, count, saved, rate, time] : summary.by_command) {
    if (cmd == "rtk cat huge.log" && saved > 900'000) diagnosable = true;
  }
  EXPECT_TRUE(diagnosable) << "the oversized row must stay visible in by_command";
}

// ── 7. track_passthrough doesn't dilute stats ──

TEST(Tracking, test_track_passthrough_no_dilution) {
  // In-memory: isolated per-test DB, see test_tracker_record_and_recent.
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");

  const std::string cmd1 = "rtk cmd1_test";
  const std::string cmd2 = "rtk cmd2_passthrough_test";

  // Record one real command with 80% savings
  tracker.record("cmd1", cmd1, 1000, 200, 10).expect("Failed to record cmd1");

  // Record passthrough (0, 0)
  tracker.record("cmd2", cmd2, 0, 0, 5).expect("Failed to record passthrough");

  // Verify both records exist in recent history
  std::vector<CommandRecord> recent = tracker.get_recent(20).expect("Failed to get recent");

  auto record1 =
      std::find_if(recent.begin(), recent.end(),
                   [&](const CommandRecord& r) { return r.rtk_cmd == cmd1; });
  ASSERT_NE(record1, recent.end()) << "cmd1 record not found";
  auto record2 =
      std::find_if(recent.begin(), recent.end(),
                   [&](const CommandRecord& r) { return r.rtk_cmd == cmd2; });
  ASSERT_NE(record2, recent.end()) << "passthrough record not found";

  // Verify cmd1 has 80% savings
  EXPECT_EQ(record1->saved_tokens, 800u);
  EXPECT_EQ(record1->savings_pct, 80.0);

  // Verify passthrough has 0% savings
  EXPECT_EQ(record2->saved_tokens, 0u);
  EXPECT_EQ(record2->savings_pct, 0.0);

  // This validates that passthrough (0 input, 0 output) doesn't dilute stats
  // because the savings calculation is correct for both cases
}

// ── 8. TimedExecution ──
//
// TimedExecution::track() hardcodes Tracker::new() internally (real
// on-disk DB via get_db_path()), so it can't take an in-memory tracker
// like the tests above. Point RTK_DB_PATH at a private temp file instead —
// otherwise get_recent(5) races against every other test concurrently
// inserting into the same shared default DB and can miss this test's own
// record once 5+ other rows land first.

TEST(Tracking, test_timed_execution_records_time) {
  rtk::PathBuf db_path = rtk::core::test_isolation::scratch_dir().join(
      rtk::Path(std::string("rtk_test_timed_exec_records_") + std::to_string(::getpid()) + ".db"));
  // Test-only cleanup of this test's own throwaway temp DB file, not
  // production/user data.
  (void)rtk::fs::remove_file(db_path);
  rtk::core::user_env::with_path(
      "RTK_DB_PATH", std::optional<rtk::PathBuf>(db_path), [&] {
        TimedExecution timer = TimedExecution::start();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        timer.track("test cmd", "rtk test", "raw input data", "filtered");

        // Verify via DB that record exists
        Tracker tracker = Tracker::new_().expect("Failed to create tracker");
        std::vector<CommandRecord> recent = tracker.get_recent(5).expect("Failed to get recent");
        EXPECT_TRUE(std::any_of(recent.begin(), recent.end(),
                                [](const CommandRecord& r) { return r.rtk_cmd == "rtk test"; }));
      });
  (void)rtk::fs::remove_file(db_path);
}

TEST(Tracking, test_timed_execution_passthrough) {
  rtk::PathBuf db_path = rtk::core::test_isolation::scratch_dir().join(rtk::Path(
      std::string("rtk_test_timed_exec_passthrough_") + std::to_string(::getpid()) + ".db"));
  (void)rtk::fs::remove_file(db_path);
  rtk::core::user_env::with_path(
      "RTK_DB_PATH", std::optional<rtk::PathBuf>(db_path), [&] {
        TimedExecution timer = TimedExecution::start();
        timer.track_passthrough("git tag", "rtk git tag");
        timer.track_passthrough("git show HEAD:file.txt", "rtk:passthrough git show HEAD:file.txt");
        timer.track_passthrough("claude", "rtk fallback: claude");

        Tracker tracker = Tracker::new_().expect("Failed to create tracker");
        std::vector<CommandRecord> recent = tracker.get_recent(5).expect("Failed to get recent");

        for (const char* label :
             {"rtk:passthrough git tag", "rtk:passthrough git show HEAD:file.txt",
              "rtk fallback: claude"}) {
          auto pt = std::find_if(recent.begin(), recent.end(),
                                 [&](const CommandRecord& r) { return r.rtk_cmd == label; });
          if (pt == recent.end()) {
            rtk::panic(fmt::format("Passthrough record not found: {}", label));
          }

          // savings_pct should be 0 for passthrough
          EXPECT_EQ(pt->savings_pct, 0.0);
          EXPECT_EQ(pt->saved_tokens, 0u);
        }
      });
  (void)rtk::fs::remove_file(db_path);
}

// ── 9. get_db_path ──
// Combined into one test so the set and unset cases cannot interleave.

TEST(Tracking, test_db_path_env_and_default) {
  rtk::PathBuf custom_path =
      rtk::core::test_isolation::scratch_dir().join(rtk::Path(std::string("rtk_test_custom.db")));
  rtk::core::user_env::with_path(
      "RTK_DB_PATH", std::optional<rtk::PathBuf>(custom_path), [&] {
        rtk::PathBuf db_path = get_db_path().expect("Failed to get db path");
        EXPECT_EQ(db_path, custom_path);
      });

  rtk::core::user_env::with_vars({{"RTK_DB_PATH", std::nullopt}}, [&] {
    // This test's scratch database, never the developer's own.
    rtk::PathBuf db_path = get_db_path().expect("Failed to get db path");
    EXPECT_EQ(db_path, rtk::core::test_isolation::db_path());
  });
}

TEST(Tracking, test_schema_migration_gated_by_user_version) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::PathBuf db_path = tmp.path().join(rtk::Path(std::string("history.db")));
  rtk::core::user_env::with_path(
      "RTK_DB_PATH", std::optional<rtk::PathBuf>(db_path), [&] {
        {
          Tracker tracker = Tracker::new_().expect("first open should run migrations");
          EXPECT_EQ(rtk::core::db::testing::user_version(tracker.conn.conn),
                    detail::SCHEMA_VERSION);
          EXPECT_EQ(rtk::core::db::testing::application_id(tracker.conn.conn),
                    rtk::core::db::application_id(rtk::core::db::DbKind::Tracking));
        }  // `drop(tracker)`

        // Second open on the same file must skip migrations without erroring, and
        // the DB must still be fully usable (tables from the first open persist).
        Tracker tracker2 = Tracker::new_().expect("second open should skip migrations cleanly");
        tracker2.record("git status", "rtk git status", 100, 20, 50)
            .expect("commands table should already exist and accept writes");
      });
}

TEST(Tracking, test_run_schema_migrations_heals_dropped_table_when_forced) {
  const std::string INSERT_DECISION =
      "INSERT INTO hook_decisions (timestamp, session_id, tool_use_id, raw_cmd, decision, "
      "rtk_version) VALUES ('t','s','u','c','allow','0')";
  Connection conn = Connection::open_in_memory().expect("open should succeed");

  detail::run_schema_migrations(conn, MigrationMode::Always)
      .expect("first migration run should succeed");
  conn.execute(R"SQL(DROP TABLE hook_decisions)SQL", {}).expect("drop should succeed");
  EXPECT_TRUE(conn.execute(INSERT_DECISION, {}).is_err())
      << "table should genuinely be gone after DROP";

  detail::run_schema_migrations(conn, MigrationMode::Always)
      .expect("forced re-run should recreate the dropped table");
  conn.execute(INSERT_DECISION, {}).expect("hook_decisions table should exist and accept writes again");
}

// ── 10. Upgrades ──

TEST(Tracking, test_upgrade_from_unversioned_db_applies_initial) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::PathBuf db_path = tmp.path().join(rtk::Path(std::string("history.db")));
  Connection::open(db_path)
      .expect("open should succeed")
      .execute_batch(
          R"SQL(CREATE TABLE commands (
                    id INTEGER PRIMARY KEY,
                    timestamp TEXT NOT NULL,
                    original_cmd TEXT NOT NULL,
                    rtk_cmd TEXT NOT NULL,
                    input_tokens INTEGER NOT NULL,
                    output_tokens INTEGER NOT NULL,
                    saved_tokens INTEGER NOT NULL,
                    savings_pct REAL NOT NULL
                );
                INSERT INTO commands (timestamp, original_cmd, rtk_cmd, input_tokens, output_tokens, saved_tokens, savings_pct)
                VALUES ('2026-01-01T00:00:00Z', 'git log', 'rtk git log', 100, 20, 80, 80.0);)SQL")
      .expect("unversioned schema should seed");

  Connection conn = upgrade_through_tracker(db_path);
  EXPECT_EQ(rtk::core::db::testing::user_version(conn), detail::SCHEMA_VERSION);
  std::tuple<int64_t, std::string, int64_t> row =
      conn
          .query_row(R"SQL(SELECT COUNT(*), MAX(project_path), MAX(exec_time_ms) FROM commands)SQL", {},
                     [](const rtk::core::db::Row& r)
                         -> rtk::Result<std::tuple<int64_t, std::string, int64_t>> {
                       return std::make_tuple(RTK_TRY(r.get<int64_t>(0)),
                                              RTK_TRY(r.get<std::string>(1)),
                                              RTK_TRY(r.get<int64_t>(2)));
                     })
          .expect("added columns should be readable");
  EXPECT_EQ(row, std::make_tuple(int64_t{1}, std::string(""), int64_t{0}));
  for (const char* table : {"parse_failures", "hook_decisions"}) {
    EXPECT_TRUE(rtk::core::db::table_exists(conn, table)) << table << " should be created";
  }
}

/// Releases before `DbKind::Tracking.application_id()` left their files untagged.
TEST(Tracking, test_untagged_legacy_database_is_upgraded_and_tagged) {
  for (SchemaVersion stamped : {SchemaVersion::Initial, SchemaVersion::EngineTables}) {
    rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
    rtk::PathBuf db_path = tmp.path().join(rtk::Path(std::string("history.db")));
    {
      Connection conn = Connection::open(db_path).expect("open should succeed");
      seed_schema(conn, stamped);
      conn.pragma_update(std::nullopt, "application_id", rtk::core::db::Value(0))
          .expect("tag should be cleared");
    }

    Connection conn = upgrade_through_tracker(db_path);
    EXPECT_EQ(rtk::core::db::testing::user_version(conn), detail::SCHEMA_VERSION);
    EXPECT_EQ(rtk::core::db::testing::application_id(conn),
              rtk::core::db::application_id(rtk::core::db::DbKind::Tracking));
  }
}

TEST(Tracking, test_a_read_only_database_is_made_writable_and_written) {
  for (auto [stamped, symlinked] :
       {std::pair<SchemaVersion, bool>{SchemaVersion::EngineTables, false},
        {SchemaVersion::InitialRecheck, false},
        {SchemaVersion::EngineTables, true},
        {SchemaVersion::InitialRecheck, true}}) {
    rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
    rtk::PathBuf db_path = tmp.path().join(rtk::Path(std::string("history.db")));
    bool read_only = rtk::core::user_env::with_path(
        "RTK_DB_PATH", std::optional<rtk::PathBuf>(db_path), [&] {
          (void)Tracker::new_().expect("a new database should open");
          if (detail::number(stamped) != detail::SCHEMA_VERSION) {
            // An outdated copy: the steps above its stamp are still to run.
            Connection conn = Connection::open(db_path).expect("open should succeed");
            conn.pragma_update(std::nullopt, "user_version",
                               rtk::core::db::Value(detail::number(stamped)))
                .expect("stamp should be lowered");
          }
          return read_only_copy_of(db_path);
        });
    if (!read_only) {
      // skipped: a 0444 database stays writable for this user (root)
      continue;
    }

    // The sidecars of the read-only connection, which copy the file's mode,
    // are next to the file a symlink resolves to.
    rtk::PathBuf open_path = db_path;
    if (symlinked) {
      rtk::Path link = tmp.path().join(rtk::Path(std::string("link.db")));
      rtk::fs::symlink(db_path, link).expect("symlink should be created");
      open_path = link;
    }
    rtk::core::user_env::with_path(
        "RTK_DB_PATH", std::optional<rtk::PathBuf>(open_path), [&] {
          Tracker tracker = Tracker::new_().expect("a read-only copy should open writable");
          tracker.record("git status", "rtk git status", 100, 20, 5)
              .expect("the first write should succeed");
          EXPECT_EQ(rtk::core::db::testing::user_version(tracker.conn.conn),
                    detail::SCHEMA_VERSION);
        });
  }
}

TEST(Tracking, test_upgrade_from_initial_applies_later_steps) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::PathBuf db_path = tmp.path().join(rtk::Path(std::string("history.db")));
  Connection seeded = Connection::open(db_path).expect("open should succeed");
  seed_schema(seeded, SchemaVersion::Initial);

  Connection conn = upgrade_through_tracker(db_path);
  EXPECT_EQ(rtk::core::db::testing::user_version(conn), detail::SCHEMA_VERSION);
  for (const char* table : {"classifier_cache", "engine_attribution"}) {
    EXPECT_TRUE(rtk::core::db::table_exists(conn, table)) << table << " should be created";
  }
}

TEST(Tracking, test_upgrade_does_not_replay_steps_at_or_below_the_stamp) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  std::vector<std::pair<SchemaVersion, rtk::core::db::Migration>> steps = {
      {SchemaVersion::Initial, &detail::migrate_initial},
      {SchemaVersion::EngineTables, &create_replay_probe},
      {SchemaVersion::InitialRecheck, &detail::migrate_initial},
  };
  std::vector<std::pair<SchemaVersion, rtk::core::db::Migration>> seed(steps.begin(),
                                                                      steps.begin() + 2);
  apply_migrations(conn, MigrationMode::Always, seed).expect("seed migrations should succeed");

  apply_migrations(conn, MigrationMode::GatedByVersion, steps)
      .expect("only the step above the stamp should run");
  EXPECT_EQ(rtk::core::db::testing::user_version(conn),
            static_cast<int64_t>(SchemaVersion::InitialRecheck));
}

/// Releases that stamped 1 or 2 discarded the error of a refused ALTER (a
/// busy lock, for one) and stamped the database anyway.
TEST(Tracking, test_upgrade_restores_a_column_an_old_release_failed_to_add) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::PathBuf db_path = tmp.path().join(rtk::Path(std::string("history.db")));
  {
    Connection conn = Connection::open(db_path).expect("open should succeed");
    seed_schema(conn, SchemaVersion::EngineTables);
    conn.execute_batch(
            R"SQL(DROP INDEX idx_project_path_timestamp;
                 ALTER TABLE commands DROP COLUMN project_path;)SQL")
        .expect("reshape should succeed");
  }

  Connection conn = upgrade_through_tracker(db_path);
  EXPECT_EQ(rtk::core::db::testing::user_version(conn), detail::SCHEMA_VERSION);
  bool has_column = rtk::core::db::column_exists(conn, "commands", "project_path")
                        .expect("pragma_table_info should be readable");
  EXPECT_TRUE(has_column) << "commands.project_path should be restored";
  EXPECT_TRUE(rtk::core::db::schema_object_exists(conn, "index", "idx_project_path_timestamp"));
}

/// Another process holds the lock while this one waits on it and applies
/// every step after Initial: this one re-reads the stamp under the lock,
/// skips those steps (replaying one would fail on the probe) and still
/// applies the one after them (`Next` stands in for the step a later build
/// adds).
TEST(Tracking, test_gated_migration_rereads_version_under_lock) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::PathBuf db_path = tmp.path().join(rtk::Path(std::string("history.db")));
  Connection writer = Connection::open(db_path).expect("open should succeed");
  rtk::core::db::testing::enable_wal(writer);
  seed_schema(writer, SchemaVersion::Initial);
  writer.execute_batch("BEGIN IMMEDIATE").expect("lock should succeed");
  create_replay_probe(writer).expect("probe should be created");
  writer.pragma_update(std::nullopt, "user_version", rtk::core::db::Value(detail::SCHEMA_VERSION))
      .expect("stamp should succeed");

  auto migrator = rtk::core::db::testing::spawn_waiter<rtk::Result<rtk::Unit>>(
      db_path, [](const Connection& conn) {
        // Every step after Initial creates the probe, so replaying any of
        // them fails.
        std::vector<std::pair<SchemaVersion, rtk::core::db::Migration>> steps{
            detail::MIGRATIONS[0]};
        for (size_t i = 1; i < detail::MIGRATIONS.size(); ++i) {
          steps.emplace_back(detail::MIGRATIONS[i].first, &create_replay_probe);
        }
        steps.emplace_back(SchemaVersion::Next, &create_later_table);
        return apply_migrations(conn, MigrationMode::GatedByVersion, steps);
      });
  migrator.wait_until_blocked();
  writer.execute_batch("COMMIT").expect("commit should succeed");
  migrator.join().expect("gated migration should succeed");

  EXPECT_TRUE(rtk::core::db::table_exists(writer, "later_step"))
      << "the steps after a skipped one should still run";
  EXPECT_EQ(rtk::core::db::testing::user_version(writer),
            static_cast<int64_t>(SchemaVersion::Next));
}

TEST(Tracking, test_init_failing_on_a_newer_database_keeps_its_stamp) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  detail::run_schema_migrations(conn, MigrationMode::Always).expect("schema should be created");
  int64_t newer = detail::SCHEMA_VERSION + 1;
  conn.pragma_update(std::nullopt, "user_version", rtk::core::db::Value(newer))
      .expect("stamp should succeed");

  std::vector<std::pair<SchemaVersion, rtk::core::db::Migration>> steps = {
      {SchemaVersion::Initial, &detail::migrate_initial},
      {SchemaVersion::EngineTables, &rtk::core::db::testing::failing_step},
  };
  apply_migrations(conn, MigrationMode::Always, steps)
      .expect_err("the failing step should fail the run");
  EXPECT_EQ(rtk::core::db::testing::user_version(conn), newer)
      << "only a completed run hands the database back";
}

TEST(Tracking, test_init_failing_on_an_outdated_database_keeps_the_steps_it_completed) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  seed_schema(conn, SchemaVersion::Initial);

  std::vector<std::pair<SchemaVersion, rtk::core::db::Migration>> steps = {
      {SchemaVersion::Initial, &detail::migrate_initial},
      {SchemaVersion::EngineTables, &detail::migrate_engine_tables},
      {SchemaVersion::InitialRecheck, &rtk::core::db::testing::failing_step},
  };
  apply_migrations(conn, MigrationMode::Always, steps)
      .expect_err("the failing step should fail the run");
  EXPECT_EQ(rtk::core::db::testing::user_version(conn),
            static_cast<int64_t>(SchemaVersion::EngineTables))
      << "the step that completed is stamped";
}

TEST(Tracking, test_current_database_opens_without_the_lock) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::PathBuf db_path = tmp.path().join(rtk::Path(std::string("history.db")));
  Connection writer = Connection::open(db_path).expect("open should succeed");
  rtk::core::db::testing::enable_wal(writer);
  detail::run_schema_migrations(writer, MigrationMode::Always).expect("schema should be created");
  writer.execute_batch("BEGIN IMMEDIATE").expect("lock should succeed");

  Connection conn = Connection::open(db_path).expect("open should succeed");
  conn.busy_timeout(rtk::Duration()).expect("busy timeout should be set");
  detail::run_schema_migrations(conn, MigrationMode::GatedByVersion)
      .expect("a current database should need no lock");

  writer.execute_batch("ROLLBACK").expect("rollback should succeed");
}

TEST(Tracking, test_init_brings_an_outdated_database_to_current) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  seed_schema(conn, SchemaVersion::Initial);

  detail::run_schema_migrations(conn, MigrationMode::Always)
      .expect("a full replay should succeed");
  EXPECT_EQ(rtk::core::db::testing::user_version(conn), detail::SCHEMA_VERSION);
  EXPECT_TRUE(rtk::core::db::table_exists(conn, "engine_attribution"));
}

TEST(Tracking, test_upgrade_backfills_null_project_paths) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  conn.execute_batch(
          R"SQL(CREATE TABLE commands (
                id INTEGER PRIMARY KEY,
                timestamp TEXT NOT NULL,
                original_cmd TEXT NOT NULL,
                rtk_cmd TEXT NOT NULL,
                input_tokens INTEGER NOT NULL,
                output_tokens INTEGER NOT NULL,
                saved_tokens INTEGER NOT NULL,
                savings_pct REAL NOT NULL,
                project_path TEXT
            );
            INSERT INTO commands (timestamp, original_cmd, rtk_cmd, input_tokens, output_tokens, saved_tokens, savings_pct)
            VALUES ('2026-01-01T00:00:00Z', 'git log', 'rtk git log', 100, 20, 80, 80.0);)SQL")
      .expect("schema without a project_path default should seed");

  detail::run_schema_migrations(conn, MigrationMode::GatedByVersion).expect("upgrade should succeed");
  int64_t nulls =
      conn
          .query_row(R"SQL(SELECT COUNT(*) FROM commands WHERE project_path IS NULL)SQL", {},
                     [](const rtk::core::db::Row& row) -> rtk::Result<int64_t> {
                       return row.get<int64_t>(0);
                     })
          .expect("commands should be readable");
  EXPECT_EQ(nulls, 0);
}

TEST(Tracking, test_initial_alter_backfill_and_index_errors_fail_the_step) {
  // Each setup makes one Initial statement fail: the two ALTERs and the
  // project index are the only ones with something to write, and
  // `query_only` refuses the backfill UPDATE even when no row matches.
  std::vector<std::pair<std::string, std::string>> cases = {
      {"ALTER TABLE commands DROP COLUMN exec_time_ms; PRAGMA query_only = ON;",
       "add column commands.exec_time_ms"},
      {"DROP INDEX idx_project_path_timestamp;\n                 ALTER TABLE commands DROP "
       "COLUMN project_path;\n                 PRAGMA query_only = ON;",
       "add column commands.project_path"},
      {"PRAGMA query_only = ON;", "backfill commands.project_path"},
      {"DROP INDEX idx_project_path_timestamp;\n                 CREATE TABLE "
       "idx_project_path_timestamp (x INTEGER);",
       "index commands by project"},
  };
  for (const auto& [setup, statement] : cases) {
    Connection conn = Connection::open_in_memory().expect("open should succeed");
    seed_schema(conn, SchemaVersion::Initial);
    conn.execute_batch(setup).expect("setup should succeed");

    rtk::Error err = detail::migrate_initial(conn).expect_err("the failing statement should fail the step");
    EXPECT_TRUE(err.to_string_alternate().find(statement) != std::string::npos)
        << "error should name `" << statement << "`: " << err.to_string_alternate();
  }
}

TEST(Tracking, test_failed_migration_still_restricts_db_files) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::PathBuf db_path = tmp.path().join(rtk::Path(std::string("history.db")));
  // Held open so the sidecars outlive it; the view fails the Initial step.
  Connection holder = Connection::open(db_path).expect("open should succeed");
  rtk::core::db::testing::enable_wal(holder);
  holder.execute(R"SQL(CREATE VIEW commands AS SELECT 1 AS id)SQL", {})
      .expect("view should be created");
  std::vector<rtk::PathBuf> sidecars = rtk::core::db::db_sidecars(db_path);
  for (const rtk::PathBuf& sidecar : sidecars) {
    rtk::core::db::testing::chmod(sidecar, 0644);
  }

  rtk::core::user_env::with_path(
      "RTK_DB_PATH", std::optional<rtk::PathBuf>(db_path), [&] {
        Tracker tracker = Tracker::new_().expect("the failing step should not fail the open");
        EXPECT_TRUE(tracker.not_upgraded().has_value()) << "the Initial step failed";
      });
  for (const rtk::PathBuf& sidecar : sidecars) {
    EXPECT_EQ(rtk::core::db::testing::mode_bits(sidecar), 0600u)
        << "expected 0600 on " << sidecar.display();
  }
}

TEST(Tracking, test_failed_migration_step_keeps_previous_version) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  // An index holding the name makes the EngineTables step's CREATE TABLE fail.
  conn.execute_batch(
          R"SQL(CREATE TABLE blocker (x INTEGER);
             CREATE INDEX engine_attribution ON blocker(x);)SQL")
      .expect("blocking index should be created");

  rtk::Error err = detail::run_schema_migrations(conn, MigrationMode::GatedByVersion)
                       .expect_err("EngineTables step should fail");
  EXPECT_TRUE(err.to_string_alternate().find("EngineTables") != std::string::npos)
      << "error should name the failed step: " << err.to_string_alternate();
  EXPECT_EQ(rtk::core::db::testing::user_version(conn),
            static_cast<int64_t>(SchemaVersion::Initial))
      << "the Initial step should stay committed and stamped";
  EXPECT_TRUE(rtk::core::db::table_exists(conn, "hook_decisions"));
  EXPECT_FALSE(rtk::core::db::table_exists(conn, "classifier_cache"))
      << "the failed step's earlier statements should be rolled back";

  conn.execute(R"SQL(DROP INDEX engine_attribution)SQL", {}).expect("drop should succeed");
  detail::run_schema_migrations(conn, MigrationMode::GatedByVersion).expect("retry should succeed");
  EXPECT_EQ(rtk::core::db::testing::user_version(conn), detail::SCHEMA_VERSION);
  EXPECT_TRUE(rtk::core::db::table_exists(conn, "classifier_cache"));
}

// ── 11. project_filter_params ──

TEST(Tracking, test_project_filter_params_glob_pattern) {
  auto [exact, glob] = detail::project_filter_params("/home/user/project");
  ASSERT_TRUE(exact.has_value());
  EXPECT_EQ(*exact, "/home/user/project");
  // Must use * (GLOB) not % (LIKE) for subdirectory prefix matching
  ASSERT_TRUE(glob.has_value());
  const std::string& glob_val = *glob;
  EXPECT_TRUE(rtk::str::ends_with(glob_val, "*")) << "GLOB pattern must end with *";
  EXPECT_FALSE(rtk::str::contains(glob_val, "%")) << "Must not contain LIKE wildcard %";
  EXPECT_EQ(glob_val, fmt::format("/home/user/project{}*", rtk::MAIN_SEPARATOR));
}

TEST(Tracking, test_project_filter_params_none) {
  auto [exact, glob] = detail::project_filter_params(std::nullopt);
  EXPECT_FALSE(exact.has_value());
  EXPECT_FALSE(glob.has_value());
}

TEST(Tracking, test_project_filter_params_underscore_safe) {
  // In LIKE, _ matches any single char; in GLOB, _ is literal
  auto [exact, glob] = detail::project_filter_params("/home/user/my_project");
  ASSERT_TRUE(exact.has_value());
  EXPECT_EQ(*exact, "/home/user/my_project");
  ASSERT_TRUE(glob.has_value());
  const std::string& glob_val = *glob;
  // _ must be preserved literally (GLOB treats _ as literal, LIKE does not)
  EXPECT_TRUE(rtk::str::contains(glob_val, "my_project"));
  EXPECT_EQ(glob_val, fmt::format("/home/user/my_project{}*", rtk::MAIN_SEPARATOR));
}

// ── 12. parse failures ──

TEST(Tracking, test_parse_failure_roundtrip) {
  // In-memory: isolated per-test DB, see test_tracker_record_and_recent.
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  const std::string test_cmd = "git -C /path status test";

  tracker.record_parse_failure(test_cmd, "unrecognized subcommand", true)
      .expect("Failed to record parse failure");

  ParseFailureSummary summary =
      tracker.get_parse_failure_summary_filtered(std::nullopt).expect("Failed to get summary");

  EXPECT_TRUE(summary.total >= 1u);
  EXPECT_TRUE(std::any_of(summary.recent.begin(), summary.recent.end(),
                          [&](const ParseFailureRecord& r) { return r.raw_command == test_cmd; }));
}

TEST(Tracking, test_parse_failure_recovery_rate) {
  // In-memory: isolated per-test DB, see test_tracker_record_and_recent.
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");

  // 2 successes, 1 failure
  tracker.record_parse_failure("cmd_ok1", "err", true).unwrap();
  tracker.record_parse_failure("cmd_ok2", "err", true).unwrap();
  tracker.record_parse_failure("cmd_fail", "err", false).unwrap();

  ParseFailureSummary summary = tracker.get_parse_failure_summary_filtered(std::nullopt).unwrap();
  // Isolated DB, so the rate is now exact: 2/3 successes ≈ 66.7%.
  EXPECT_TRUE(std::abs(summary.recovery_rate - 66.7) < 0.1);
}

// ── 13. retention ──

TEST(Tracking, test_recall_cleanup_respects_configured_retention) {
  for (auto [history_days, expected] :
       {std::pair<int64_t, int64_t>{3, 0}, {30, 1}}) {
    Tracker t = tracker_with_10_day_old_rows(history_days);
    std::string old =
        rtk::chrono::DateTime::now_utc().plus_seconds(-10 * 86400).to_rfc3339();
    t.conn
        .execute(
            R"SQL(INSERT INTO recall_events (event_id, timestamp, emitted_bytes, output_tokens) VALUES ('old', ?1, 4, 1))SQL",
            rtk::core::db::params(old))
        .expect("insert backdated recall event");
    t.record_recall_event(4, std::nullopt, std::nullopt)
        .expect("recording the fresh event should also prune old ones");
    EXPECT_EQ(t.output_accounting(std::nullopt).expect("accounting").retention_days, history_days);
    int64_t old_count =
        t.conn
            .query_row(R"SQL(SELECT COUNT(*) FROM recall_events WHERE event_id = 'old')SQL", {},
                       [](const rtk::core::db::Row& r) -> rtk::Result<int64_t> {
                         return r.get<int64_t>(0);
                       })
            .expect("count old recall events");
    int64_t fresh_count =
        t.conn
            .query_row(
                R"SQL(SELECT COUNT(*) FROM recall_events WHERE event_id != 'old' AND invoking_id IS NOT NULL)SQL",
                {}, [](const rtk::core::db::Row& r) -> rtk::Result<int64_t> {
                  return r.get<int64_t>(0);
                })
            .expect("count fresh recall events");
    EXPECT_EQ(old_count, expected);
    EXPECT_EQ(fresh_count, 1);
  }
}

// The rows are older than DEFAULT_HISTORY_DAYS, so falling back to the default
// window would prune them: an unrepresentable cutoff keeps everything.
TEST(Tracking, test_cleanup_old_retains_with_unrepresentable_cutoff) {
  for (int64_t history_days :
       {int64_t{99'999'999}, static_cast<int64_t>(static_cast<uint32_t>(UINT32_MAX))}) {
    Tracker t = tracker_with_rows_aged(history_days, 400);
    t.record("git status", "rtk git status fresh", 100, 20, 5)
        .expect("record with an unrepresentable cutoff");

    for (auto [table, expected] :
         {std::pair<const char*, int64_t>{"commands", 2},
          {"parse_failures", 1},
          {"hook_decisions", 1},
          {"engine_attribution", 1}}) {
      int64_t count =
          t.conn
              .query_row(fmt::format("SELECT COUNT(*) FROM {}", table), {},
                         [](const rtk::core::db::Row& r) -> rtk::Result<int64_t> {
                           return r.get<int64_t>(0);
                         })
              .expect("count retained rows");
      EXPECT_EQ(count, expected) << table << " at " << history_days << "-day retention";
    }
  }
}

TEST(Tracking, test_tracker_new_reads_configured_history_days) {
  rtk::core::test_isolation::TempDir root = rtk::core::test_isolation::tempdir();
  rtk::core::test_isolation::with_root(root.path(), [&] {
    // `user_dirs::config().expect("isolated config directory")` on an Option.
    rtk::PathBuf config_dir =
        rtk::expect(rtk::core::user_dirs::config(), "isolated config directory");
    rtk::fs::create_dir_all(config_dir).expect("create config directory");
    rtk::fs::write(config_dir.join(rtk::Path(std::string("config.toml"))),
                   "[tracking]\nenabled = true\nhistory_days = 7\n")
        .expect("write tracking config");

    rtk::PathBuf db_path = root.path().join(rtk::Path(std::string("configured-history.db")));
    rtk::core::user_env::with_path(
        "RTK_DB_PATH", std::optional<rtk::PathBuf>(db_path), [&] {
          Tracker t = Tracker::new_().expect("tracker from config");
          EXPECT_EQ(t.history_days, 7);
          EXPECT_EQ(t.output_accounting(std::nullopt).expect("configured accounting").retention_days,
                    7);
        });
  });
}

TEST(Tracking, test_resolve_history_days) {
  EXPECT_EQ(detail::resolve_history_days(30u), 30) << "honors a configured value";
  // A missing/unparseable config (including a [tracking] section that omits
  // history_days, which fails the whole parse) must not change retention.
  EXPECT_EQ(detail::resolve_history_days(std::nullopt), DEFAULT_HISTORY_DAYS)
      << "absent config falls back to the default";
  // A typo'd 0 would otherwise delete the entire history on the next write.
  EXPECT_EQ(detail::resolve_history_days(0u), DEFAULT_HISTORY_DAYS)
      << "zero falls back rather than wiping history";
}

TEST(Tracking, test_parse_failure_records_project_path) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create in-memory tracker");

  tracker.record_parse_failure("git -C /path status", "unrecognized subcommand", false)
      .expect("Failed to record parse failure");

  std::string stored =
      tracker.conn
          .query_row(R"SQL(SELECT project_path FROM parse_failures)SQL", {},
                     [](const rtk::core::db::Row& row) -> rtk::Result<std::string> {
                       return row.get<std::string>(0);
                     })
          .expect("Failed to read project_path");

  EXPECT_EQ(stored, detail::current_project_path_string())
      << "parse failure should be stamped with the cwd, like commands are";
  EXPECT_FALSE(stored.empty())
      << "cwd is resolvable in the test harness, so project_path must not be empty";
}

TEST(Tracking, test_parse_failure_summary_filtered_by_project) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create in-memory tracker");
  const char sep = rtk::MAIN_SEPARATOR;
  std::string root = fmt::format("{0}work{0}alpha", sep);
  std::string sub = fmt::format("{0}{1}crates{1}inner", root, sep);
  std::string other = fmt::format("{0}work{0}beta", sep);

  // Insert directly: record_parse_failure always uses the real cwd.
  for (auto [cmd, path, ok] :
       {std::tuple<const char*, const char*, int32_t>{"cmd_root", root.c_str(), 1},
        {"cmd_sub", sub.c_str(), 0},
        {"cmd_other", other.c_str(), 0}}) {
    tracker.conn
        .execute(
            R"SQL(INSERT INTO parse_failures (timestamp, raw_command, error_message, fallback_succeeded, project_path)
                     VALUES (?1, ?2, 'err', ?3, ?4))SQL",
            rtk::core::db::params(rtk::chrono::DateTime::now_utc().to_rfc3339(), cmd, ok, path))
        .expect("Failed to insert parse failure");
  }

  ParseFailureSummary scoped =
      tracker.get_parse_failure_summary_filtered(root).expect("Failed to get scoped summary");
  EXPECT_EQ(scoped.total, 2u) << "exact match plus subdirectory, excluding the sibling project";
  EXPECT_EQ(scoped.recovery_rate, 50.0) << "1 of the 2 scoped rows recovered";
  EXPECT_FALSE(std::any_of(scoped.recent.begin(), scoped.recent.end(),
                           [](const ParseFailureRecord& r) { return r.raw_command == "cmd_other"; }))
      << "a sibling project must not leak into a scoped view";
  EXPECT_TRUE(std::all_of(scoped.recent.begin(), scoped.recent.end(),
                          [](const ParseFailureRecord& r) { return !r.project_path.empty(); }))
      << "project_path should round-trip onto the record";

  ParseFailureSummary global =
      tracker.get_parse_failure_summary_filtered(std::nullopt).expect("Failed to get global summary");
  EXPECT_EQ(global.total, 3u) << "unscoped view sees every project";
}

// Every scoped query filters by project: recovered rows and a repeated command
// in a sibling project must change neither the scoped recovery rate nor top_commands.
TEST(Tracking, test_parse_failure_scoped_queries_ignore_sibling_project) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create in-memory tracker");
  const char sep = rtk::MAIN_SEPARATOR;
  std::string alpha = fmt::format("{0}work{0}alpha", sep);
  std::string beta = fmt::format("{0}work{0}beta", sep);
  for (auto [path, cmd, ok] :
       {std::tuple<const std::string*, const char*, bool>{&alpha, "cmd_alpha", true},
        {&alpha, "cmd_alpha_bad", false},
        {&beta, "cmd_other", true},
        {&beta, "cmd_other", true}}) {
    tracker.record_parse_failure_in(*path, cmd, "err", ok).expect("record should succeed");
  }

  ParseFailureSummary scoped =
      tracker.get_parse_failure_summary_filtered(alpha).expect("scoped summary");
  EXPECT_EQ(scoped.total, 2u);
  EXPECT_EQ(scoped.recovery_rate, 50.0) << "sibling's recovered rows must not count";
  EXPECT_TRUE(std::all_of(scoped.top_commands.begin(), scoped.top_commands.end(),
                          [](const auto& entry) { return std::get<0>(entry) != "cmd_other"; }))
      << "sibling's repeated command must not appear in top_commands";
  EXPECT_EQ(scoped.top_commands.size(), 2u);

  ParseFailureSummary global =
      tracker.get_parse_failure_summary_filtered(std::nullopt).expect("global summary");
  EXPECT_EQ(global.total, 4u);
  EXPECT_EQ(global.top_commands[0],
            std::make_tuple(std::string("cmd_other"), static_cast<size_t>(2)));
}

// A database stamped at the previous version gains parse_failures.project_path
// on the first gated open, and its existing rows read ''.
TEST(Tracking, test_upgrade_from_recall_accounting_adds_parse_failures_project_path) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::PathBuf db_path = tmp.path().join(rtk::Path(std::string("history.db")));
  {
    Connection conn = Connection::open(db_path).expect("open should succeed");
    seed_schema(conn, SchemaVersion::RecallAccounting);
    conn.execute(
            R"SQL(INSERT INTO parse_failures (timestamp, raw_command, error_message)
                 VALUES ('2026-01-01T00:00:00Z', 'legacy cmd', 'err'))SQL",
            {})
        .expect("legacy row should insert");
    bool has_column =
        conn
            .query_row(
                R"SQL(SELECT EXISTS(SELECT 1 FROM pragma_table_info('parse_failures') WHERE name = 'project_path'))SQL",
                {}, [](const rtk::core::db::Row& row) -> rtk::Result<bool> {
                  return row.get<bool>(0);
                })
            .expect("pragma_table_info should be readable");
    EXPECT_FALSE(has_column) << "the seeded database predates the column";
  }

  Connection conn = upgrade_through_tracker(db_path);
  EXPECT_EQ(rtk::core::db::testing::user_version(conn),
            static_cast<int64_t>(SchemaVersion::ParseFailuresProject));
  std::string legacy =
      conn
          .query_row(
              R"SQL(SELECT project_path FROM parse_failures WHERE raw_command = 'legacy cmd')SQL", {},
              [](const rtk::core::db::Row& row) -> rtk::Result<std::string> {
                return row.get<std::string>(0);
              })
          .expect("project_path column missing after the upgrade");
  EXPECT_EQ(legacy, "") << "pre-migration rows backfill to the empty string";
  bool index_exists =
      conn
          .query_row(
              R"SQL(SELECT EXISTS(SELECT 1 FROM sqlite_master WHERE name = 'idx_pf_project_path_timestamp'))SQL",
              {}, [](const rtk::core::db::Row& row) -> rtk::Result<bool> {
                return row.get<bool>(0);
              })
          .expect("sqlite_master should be readable");
  EXPECT_TRUE(index_exists) << "the project index must be created too";
}

// A fresh database has the column, and replaying every step
// leaves the data alone.
TEST(Tracking, test_fresh_database_has_parse_failures_project_path_and_replay_is_idempotent) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create in-memory tracker");
  tracker.record_parse_failure("cmd", "err", true).expect("record should succeed");
  detail::run_schema_migrations(tracker.conn.conn, MigrationMode::Always)
      .expect("replaying every step must succeed");
  int64_t count =
      tracker.conn
          .query_row(R"SQL(SELECT COUNT(*) FROM parse_failures WHERE project_path != '')SQL", {},
                     [](const rtk::core::db::Row& row) -> rtk::Result<int64_t> {
                       return row.get<int64_t>(0);
                     })
          .expect("project_path should be readable");
  EXPECT_EQ(count, 1) << "replay must not disturb stamped rows";
}

TEST(Tracking, test_reset_all_clears_both_tables) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create in-memory tracker");
  uint32_t pid = static_cast<uint32_t>(::getpid());

  // Insert into commands
  tracker.record("git status", fmt::format("rtk git status reset_test_{}", pid), 100, 20, 50)
      .expect("Failed to record command");

  // Insert into parse_failures
  tracker.record_parse_failure(fmt::format("bad_cmd_reset_test_{}", pid), "parse error", false)
      .expect("Failed to record parse failure");

  // Reset everything
  tracker.reset_all().expect("Failed to reset");

  // Both tables should be empty
  GainSummary summary = tracker.get_summary().expect("Failed to get summary");
  EXPECT_EQ(summary.total_commands, 0u) << "commands table should be empty after reset";

  ParseFailureSummary failures =
      tracker.get_parse_failure_summary_filtered(std::nullopt).expect("Failed to get failure summary");
  EXPECT_EQ(failures.total, 0u) << "parse_failures table should be empty after reset";
}

// ── 14. weighted savings rate ──

// Regression test for: AVG(savings_pct) gave wrong results when small invocations
// with 0% savings diluted the average of high-volume commands.
//
// Setup: one small command (10% savings) + one large command (95% savings).
// Unweighted avg would be ~52.5%. Weighted rate must be ~95%.
//
// Rows carry a project path so the project-filtered form of the query is the one
// under test.
TEST(Tracking, test_get_by_command_weighted_savings_rate) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  const std::string cmd_name = "weighted_test";
  const std::string project = "/tmp/rtk_weighted_test";

  // Override project_path by inserting directly via conn
  int64_t saved_small = 10;     // 100 in - 90 out = 10 saved → 10%
  int64_t saved_large = 95'000; // 100_000 in - 5_000 out = 95_000 saved → 95%
  tracker.conn
      .execute(
          R"SQL(INSERT INTO commands (timestamp, original_cmd, rtk_cmd, project_path, input_tokens, output_tokens, saved_tokens, savings_pct, exec_time_ms)
                 VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9))SQL",
          rtk::core::db::params(rtk::chrono::DateTime::now_utc().to_rfc3339(), cmd_name, cmd_name,
                                project, int64_t{100}, int64_t{90}, saved_small, 10.0, int64_t{5}))
      .expect("Failed to insert small invocation");
  tracker.conn
      .execute(
          R"SQL(INSERT INTO commands (timestamp, original_cmd, rtk_cmd, project_path, input_tokens, output_tokens, saved_tokens, savings_pct, exec_time_ms)
                 VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9))SQL",
          rtk::core::db::params(rtk::chrono::DateTime::now_utc().to_rfc3339(), cmd_name, cmd_name,
                                project, int64_t{100'000}, int64_t{5'000}, saved_large, 95.0,
                                int64_t{10}))
      .expect("Failed to insert large invocation");

  std::vector<CommandStats> by_cmd =
      tracker.get_by_command(project).expect("Failed to get by_command stats");

  auto entry = std::find_if(by_cmd.begin(), by_cmd.end(),
                            [&](const CommandStats& e) { return std::get<0>(e) == cmd_name; });
  ASSERT_NE(entry, by_cmd.end()) << "Test command not found in by_command stats";

  double rate = std::get<3>(*entry);

  // Weighted rate = (10 + 95_000) / (100 + 100_000) * 100.0 ≈ 94.9%
  // Unweighted avg would be (10.0 + 95.0) / 2 = 52.5%
  // The gap proves the fix works.
  EXPECT_TRUE(rate > 90.0) << fmt::format(
      "Expected weighted rate >90%, got {:.1f}% — unweighted avg would be ~52.5%", rate);
}

// A long-tailed pair under one rtk_cmd: a 1M-token call saving 90% and a 100-token
// call saving 10%. The mean of the two percentages is 50%; the weighted rate is
// ~89.99% and is the figure consistent with the Saved column in the same row.
TEST(Tracking, test_weighted_rate_via_get_by_command) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");

  tracker.record("grep huge", "rtk grep", 1'000'000, 100'000, 50).expect("record huge");
  tracker.record("grep tiny", "rtk grep", 100, 90, 5).expect("record tiny");

  std::vector<CommandStats> by_command = tracker.get_by_command(std::nullopt).expect("get_by_command");

  auto it = std::find_if(by_command.begin(), by_command.end(),
                         [](const CommandStats& e) { return std::get<0>(e) == "rtk grep"; });
  ASSERT_NE(it, by_command.end()) << "rtk grep row not found";
  size_t count = std::get<1>(*it);
  size_t saved = std::get<2>(*it);
  double pct = std::get<3>(*it);

  EXPECT_EQ(count, 2u);
  EXPECT_EQ(saved, 900'010u);
  double expected = 900'010.0 / 1'000'100.0 * 100.0;
  EXPECT_TRUE(std::abs(pct - expected) < 0.01)
      << fmt::format("expected weighted rate ~{:.2f}, got {:.2f}", expected, pct);
  EXPECT_TRUE(std::abs(pct - 50.0) > 1.0)
      << fmt::format("mean-of-percentages regression: got {:.2f}", pct);
}

// The rate reaches the gain summary through get_summary(), not only get_by_command
TEST(Tracking, test_weighted_rate_via_get_summary) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");

  tracker.record("large grep", "rtk grep", 1000, 100, 10).expect("Failed to record large command");
  tracker.record("small grep", "rtk grep", 10, 9, 20).expect("Failed to record small command");

  GainSummary summary = tracker.get_summary().expect("Failed to get summary");
  auto it = std::find_if(summary.by_command.begin(), summary.by_command.end(),
                         [](const auto& e) { return std::get<0>(e) == "rtk grep"; });
  ASSERT_NE(it, summary.by_command.end()) << "rtk grep stats not found";
  size_t count = std::get<1>(*it);
  size_t saved = std::get<2>(*it);
  double savings_pct = std::get<3>(*it);

  EXPECT_EQ(count, 2u);
  EXPECT_EQ(saved, 901u);
  double expected_pct = 901.0 / 1010.0 * 100.0;
  EXPECT_TRUE(std::abs(savings_pct - expected_pct) < 1e-10)
      << "expected weighted rate " << expected_pct << ", got " << savings_pct;
}

// A group whose every call has zero input reports 0%, not a division by zero
TEST(Tracking, test_by_command_zero_input_has_zero_savings_percentage) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  tracker.record("interactive command", "rtk bypass", 0, 0, 5)
      .expect("Failed to record passthrough command");

  GainSummary summary = tracker.get_summary().expect("Failed to get summary");
  auto it = std::find_if(summary.by_command.begin(), summary.by_command.end(),
                         [](const auto& e) { return std::get<0>(e) == "rtk bypass"; });
  ASSERT_NE(it, summary.by_command.end()) << "rtk bypass stats not found";

  EXPECT_EQ(std::get<3>(*it), 0.0);
}

// ── 15. exec-time aggregates ──

// An unfiltered lifetime must not reach the exec-time aggregate or its average.
// Commands and savings still count every row, regardless of input tokens.
TEST(Tracking, test_summary_exec_time_excludes_unfiltered_lifetimes) {
  GainSummary summary = tracker_with_interactive_session().get_summary().expect("Failed to get summary");

  EXPECT_EQ(summary.total_time_ms, 600u);
  EXPECT_EQ(summary.avg_time_ms, 200u);
  EXPECT_EQ(summary.total_commands, 4u);
  EXPECT_EQ(summary.total_input, 6'000u);
  EXPECT_EQ(summary.total_saved, 4'500u);
}

// The daily / weekly / monthly breakdowns (text, JSON and CSV) apply the same rule.
TEST(Tracking, test_period_exec_time_excludes_unfiltered_lifetimes) {
  Tracker tracker = tracker_with_interactive_session();

  std::vector<DayStats> days = tracker.get_all_days_filtered(std::nullopt).expect("get_all_days");
  std::vector<WeekStats> weeks = tracker.get_by_week_filtered(std::nullopt).expect("get_by_week");
  std::vector<MonthStats> months =
      tracker.get_by_month_filtered(std::nullopt).expect("get_by_month");
  EXPECT_EQ(std::make_tuple(days.size(), weeks.size(), months.size()),
            std::make_tuple(size_t{1}, size_t{1}, size_t{1}));

  for (const auto& [period, commands, total_time_ms, avg_time_ms] :
       {std::tuple<std::string, size_t, uint64_t, uint64_t>{
            "day", days[0].commands, days[0].total_time_ms, days[0].avg_time_ms},
        {"week", weeks[0].commands, weeks[0].total_time_ms, weeks[0].avg_time_ms},
        {"month", months[0].commands, months[0].total_time_ms, months[0].avg_time_ms}}) {
    EXPECT_EQ(commands, 4u) << period << ": every row still counts as a command";
    EXPECT_EQ(total_time_ms, 600u) << period << ": total exec time";
    EXPECT_EQ(avg_time_ms, 200u) << period << ": avg exec time";
  }
}

// A silent filtered row keeps its timing, while canonical passthrough and fallback
// labels remain untimed. This is the distinction required by issue #4671.
TEST(Tracking, test_timing_classification_keeps_silent_filters_out_of_unfiltered_lifetimes) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  tracker.record("grep none", "rtk grep", 0, 0, 7).expect("record silent filtered command");
  tracker.record("grep hit", "rtk grep", 100, 80, 13).expect("record ordinary filtered command");
  tracker.record("git tag --list", "rtk:passthrough git tag --list", 0, 0, 1'000)
      .expect("record passthrough command");
  tracker.record("claude", "rtk fallback: claude", 0, 0, 2'000).expect("record fallback command");

  GainSummary summary = tracker.get_summary().expect("get_summary");
  EXPECT_EQ(summary.total_commands, 4u);
  EXPECT_EQ(summary.total_input, 100u);
  EXPECT_EQ(summary.total_output, 80u);
  EXPECT_EQ(summary.total_saved, 20u);
  EXPECT_EQ(summary.total_time_ms, 20u);
  EXPECT_EQ(summary.avg_time_ms, 10u);

  auto grep = std::find_if(summary.by_command.begin(), summary.by_command.end(),
                           [](const auto& e) { return std::get<0>(e) == "rtk grep"; });
  ASSERT_NE(grep, summary.by_command.end()) << "rtk grep stats";
  EXPECT_EQ(std::get<1>(*grep), 2u) << "silent rows still count as commands";
  EXPECT_EQ(std::get<4>(*grep), 10u) << "silent filtered rows contribute to timing";

  for (const std::string label : {"rtk:passthrough git tag --list", "rtk fallback: claude"}) {
    auto row = std::find_if(summary.by_command.begin(), summary.by_command.end(),
                            [&](const auto& e) { return std::get<0>(e) == label; });
    if (row == summary.by_command.end()) rtk::panic(label + " stats");
    EXPECT_EQ(std::get<4>(*row), 0u) << label << " must remain explicitly untimed";
  }

  std::vector<DayStats> days = tracker.get_all_days_filtered(std::nullopt).expect("get_all_days");
  std::vector<WeekStats> weeks = tracker.get_by_week_filtered(std::nullopt).expect("get_by_week");
  std::vector<MonthStats> months = tracker.get_by_month_filtered(std::nullopt).expect("get_by_month");
  for (const auto& [period, commands, total_time_ms, avg_time_ms] :
       {std::tuple<std::string, size_t, uint64_t, uint64_t>{
            "day", days[0].commands, days[0].total_time_ms, days[0].avg_time_ms},
        {"week", weeks[0].commands, weeks[0].total_time_ms, weeks[0].avg_time_ms},
        {"month", months[0].commands, months[0].total_time_ms, months[0].avg_time_ms}}) {
    EXPECT_EQ(commands, 4u) << period << ": every row still counts";
    EXPECT_EQ(total_time_ms, 20u) << period << ": filtered timing only";
    EXPECT_EQ(avg_time_ms, 10u) << period << ": filtered timing average";
  }
}

TEST(Tracking, test_timing_classification_keeps_case_and_marker_boundaries_consistent) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  tracker.record("uppercase label", "RTK:passthrough git tag", 0, 0, 19)
      .expect("record uppercase ordinary label");
  tracker.record("near marker", "rtk:passthroughness git tag", 0, 0, 23)
      .expect("record near-prefix ordinary label");
  tracker.record("empty filter", "rtk grep", 0, 0, 0).expect("record zero-duration filter");

  GainSummary summary = tracker.get_summary().expect("get_summary");
  EXPECT_EQ(summary.total_time_ms, 42u);
  EXPECT_EQ(summary.avg_time_ms, 14u);
  for (auto [label, expected] :
       {std::pair<const char*, uint64_t>{"RTK:passthrough git tag", 19},
        {"rtk:passthroughness git tag", 23},
        {"rtk grep", 0}}) {
    auto row = std::find_if(summary.by_command.begin(), summary.by_command.end(),
                            [&](const auto& e) { return std::get<0>(e) == label; });
    if (row == summary.by_command.end()) rtk::panic(std::string(label) + " stats");
    EXPECT_EQ(std::get<4>(*row), expected) << label << ": By Command timing";
  }

  std::vector<DayStats> days = tracker.get_all_days_filtered(std::nullopt).expect("get_all_days");
  std::vector<WeekStats> weeks = tracker.get_by_week_filtered(std::nullopt).expect("get_by_week");
  std::vector<MonthStats> months = tracker.get_by_month_filtered(std::nullopt).expect("get_by_month");
  for (const auto& [period, total_time_ms, avg_time_ms] :
       {std::tuple<std::string, uint64_t, uint64_t>{"day", days[0].total_time_ms, days[0].avg_time_ms},
        {"week", weeks[0].total_time_ms, weeks[0].avg_time_ms},
        {"month", months[0].total_time_ms, months[0].avg_time_ms}}) {
    EXPECT_EQ(total_time_ms, 42u) << period << ": timing classification";
    EXPECT_EQ(avg_time_ms, 14u) << period << ": timing average";
  }
}

TEST(Tracking, test_legacy_passthrough_labels_are_untimed_with_exact_token_boundaries) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  std::vector<std::string> untimed = {"rtk git zz (passthrough)", "rtk (passthrough)",
                                      "rtk x (passthrough)"};
  for (size_t index = 0; index < untimed.size(); ++index) {
    const std::string& label = untimed[index];
    EXPECT_FALSE(is_timed_command(label)) << label << " should be untimed";
    tracker.record(fmt::format("legacy {}", index), label, 0, 0,
                   label == "rtk git zz (passthrough)" ? 3'002 : 100 + index)
        .expect("record legacy passthrough row");
  }

  for (const std::string label :
       {"rtk x (passthrough) y", "rtk x (Passthrough)", "rtk x\t(passthrough)",
        "rtk x\u00a0(passthrough)", "rtk x (PASSTHROUGH)", "rtk x (passthrough)z",
        "rtk x(passthrough)"}) {
    EXPECT_TRUE(is_timed_command(label)) << label << " should remain timed";
    int64_t timed =
        tracker.conn
            .query_row(fmt::format("SELECT {}", detail::timing_sql("?1")),
                       rtk::core::db::params(label),
                       [](const rtk::core::db::Row& row) -> rtk::Result<int64_t> {
                         return row.get<int64_t>(0);
                       })
            .expect("SQL classification");
    EXPECT_EQ(timed, 1) << label << ": SQL should remain timed";
  }

  GainSummary summary = tracker.get_summary().expect("get_summary");
  EXPECT_EQ(summary.total_commands, untimed.size());
  EXPECT_EQ(summary.total_time_ms, 0u);
  EXPECT_EQ(summary.avg_time_ms, 0u);
  for (const std::string& label : untimed) {
    auto row = std::find_if(summary.by_command.begin(), summary.by_command.end(),
                            [&](const auto& e) { return std::get<0>(e) == label; });
    if (row == summary.by_command.end()) rtk::panic(label + " stats");
    EXPECT_EQ(std::get<4>(*row), 0u) << label << ": By Command timing";
  }

  std::vector<DayStats> day = tracker.get_all_days_filtered(std::nullopt).unwrap();
  std::vector<WeekStats> week = tracker.get_by_week_filtered(std::nullopt).unwrap();
  std::vector<MonthStats> month = tracker.get_by_month_filtered(std::nullopt).unwrap();
  for (const auto& [period, total_time_ms, avg_time_ms] :
       {std::tuple<std::string, uint64_t, uint64_t>{"day", day[0].total_time_ms, day[0].avg_time_ms},
        {"week", week[0].total_time_ms, week[0].avg_time_ms},
        {"month", month[0].total_time_ms, month[0].avg_time_ms}}) {
    EXPECT_EQ(total_time_ms, 0u) << period << ": total exec time";
    EXPECT_EQ(avg_time_ms, 0u) << period << ": average exec time";
  }
}

TEST(Tracking, test_bypass_and_proxy_rows_with_output_are_untimed_across_aggregates) {
  Tracker tracker = Tracker::new_in_memory().expect("Failed to create tracker");
  tracker.record("git status", "rtk git status", 100, 50, 7).expect("record filtered row");
  tracker.record("echo hi", "rtk bypass echo hi", 1, 1, 3'002).expect("record bypass row");
  tracker.record("git log -20", "rtk proxy git log -20", 4, 4, 4'003).expect("record proxy row");

  GainSummary summary = tracker.get_summary().expect("get_summary");
  EXPECT_EQ(summary.total_commands, 3u);
  EXPECT_EQ(summary.total_input, 105u);
  EXPECT_EQ(summary.total_output, 55u);
  EXPECT_EQ(summary.total_saved, 50u);
  EXPECT_EQ(summary.total_time_ms, 7u);
  EXPECT_EQ(summary.avg_time_ms, 7u);
  for (const std::string label : {"rtk bypass echo hi", "rtk proxy git log -20"}) {
    auto row = std::find_if(summary.by_command.begin(), summary.by_command.end(),
                            [&](const auto& e) { return std::get<0>(e) == label; });
    if (row == summary.by_command.end()) rtk::panic(label + " stats");
    EXPECT_EQ(std::get<4>(*row), 0u) << label << ": By Command timing";
  }

  std::vector<DayStats> day = tracker.get_all_days_filtered(std::nullopt).unwrap();
  std::vector<WeekStats> week = tracker.get_by_week_filtered(std::nullopt).unwrap();
  std::vector<MonthStats> month = tracker.get_by_month_filtered(std::nullopt).unwrap();
  for (const auto& [period, total_time_ms, avg_time_ms] :
       {std::tuple<std::string, uint64_t, uint64_t>{"day", day[0].total_time_ms, day[0].avg_time_ms},
        {"week", week[0].total_time_ms, week[0].avg_time_ms},
        {"month", month[0].total_time_ms, month[0].avg_time_ms}}) {
    EXPECT_EQ(total_time_ms, 7u) << period << ": total exec time";
    EXPECT_EQ(avg_time_ms, 7u) << period << ": average exec time";
  }
}

// ── 16. behind database ──

TEST(Tracking, test_a_tracker_says_why_its_database_was_not_upgraded) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  Tracker behind = behind_tracker(std::move(conn));
  EXPECT_EQ(behind.not_upgraded(),
            std::optional<std::string>(std::string("tracking database was not upgraded: disk full")));

  Tracker current = Tracker::new_in_memory().expect("in-memory tracker");
  EXPECT_EQ(current.not_upgraded(), std::nullopt);
}

TEST(Tracking, test_behind_db_annotates_a_missing_column) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::PathBuf db_path = tmp.path().join(rtk::Path(std::string("history.db")));
  Connection::open(db_path)
      .expect("open should succeed")
      .execute_batch(R"SQL(CREATE TABLE commands (id INTEGER PRIMARY KEY, timestamp TEXT);)SQL")
      .expect("old schema should seed");
  Connection conn = Connection::open_with_flags(db_path, OpenFlags::kReadOnly())
                        .expect("read-only open should succeed");
  detail::Db db = behind_db(std::move(conn));
  rtk::Error err =
      db.prepare(R"SQL(SELECT project_path FROM commands)SQL").expect_err("project_path does not exist");
  EXPECT_EQ(err.to_string(),
            "no such column: project_path (tracking database was not upgraded: disk full)");
  rtk::Error err2 = db.execute(R"SQL(INSERT INTO commands (project_path) VALUES ('x'))SQL", {})
                        .expect_err("project_path does not exist");
  EXPECT_EQ(err2.to_string(),
            "table commands has no column named project_path (tracking database was not upgraded: "
            "disk full)");
}

TEST(Tracking, test_behind_db_leaves_other_errors_alone) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  detail::Db db = behind_db(read_only_db_at(tmp.path(), SchemaVersion::Initial));
  rtk::Error err = db.execute(R"SQL(INSERT INTO commands (id) VALUES (1))SQL", {})
                       .expect_err("the write is refused");
  EXPECT_FALSE(rtk::str::contains(err.to_string(), "was not upgraded")) << err.to_string();
}

TEST(Tracking, test_current_tracker_does_not_annotate) {
  Tracker tracker = Tracker::new_in_memory().expect("in-memory tracker");
  tracker.conn.conn.execute_batch(R"SQL(DROP TABLE engine_attribution)SQL")
      .expect("drop should succeed");
  rtk::Error err = tracker.conn.execute(R"SQL(DELETE FROM engine_attribution)SQL", {})
                       .expect_err("the table is gone");
  EXPECT_FALSE(rtk::str::contains(err.to_string(), "was not upgraded")) << err.to_string();
}

TEST(Tracking, test_annotate_handles_a_plain_sqlite_failure) {
  // The bundled SQLite reports a prepare-time error as a `SqlInputError`,
  // so this form is only reached by building it.
  auto missing = [] {
    rtk::SqliteError e;
    e.extended_code = 1;  // SQLITE_ERROR
    e.message = std::optional<std::string>(std::string("no such table: x"));
    return rtk::Error::from_sqlite(std::move(e), "no such table: x");
  };
  auto conn = [] { return Connection::open_in_memory().expect("open should succeed"); };

  detail::Db behind = behind_db(conn());
  EXPECT_EQ(behind.annotate(missing()).to_string(),
            "no such table: x (tracking database was not upgraded: disk full)");

  detail::Db current{conn(), std::nullopt};
  EXPECT_EQ(current.annotate(missing()).to_string(), "no such table: x");
}

TEST(Tracking, test_behind_db_names_the_cause_for_query_row_too) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  detail::Db db = behind_db(read_only_db_at(tmp.path(), SchemaVersion::Initial));
  rtk::Error err =
      db.query_row(R"SQL(SELECT COUNT(*) FROM engine_attribution)SQL", {},
                   [](const rtk::core::db::Row& row) -> rtk::Result<int64_t> {
                     return row.get<int64_t>(0);
                   })
          .expect_err("engine_attribution does not exist");
  EXPECT_EQ(err.to_string(),
            "no such table: engine_attribution (tracking database was not upgraded: disk full)");
}

TEST(Tracking, test_a_reset_gives_the_migration_another_chance) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  detail::run_schema_migrations(conn, MigrationMode::Always).expect("migrate");
  conn.execute_batch(R"SQL(DROP TABLE engine_attribution)SQL").expect("drop should succeed");
  Tracker tracker = behind_tracker(std::move(conn));

  tracker.reset_all().expect("the table should be back");

  EXPECT_TRUE(rtk::core::db::table_exists(tracker.conn.conn, "engine_attribution"));
}

TEST(Tracking, test_a_current_database_is_not_migrated_by_a_reset) {
  Tracker tracker = Tracker::new_in_memory().expect("in-memory tracker");
  tracker.conn.conn.execute_batch(R"SQL(DROP TABLE engine_attribution)SQL")
      .expect("drop should succeed");

  tracker.reset_all().expect_err("the table stays missing");
}

// A database whose schema is complete for what is written, like one stamped
// by a release, keeps recording as it did before the step that failed.
TEST(Tracking, test_a_behind_tracker_still_records) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  detail::run_schema_migrations(conn, MigrationMode::Always).expect("migrate");
  Tracker tracker = behind_tracker(std::move(conn));

  tracker.record("git status", "rtk git status", 100, 20, 5).expect("the write should land");

  int64_t rows =
      tracker.conn
          .query_row(R"SQL(SELECT COUNT(*) FROM commands)SQL", {},
                     [](const rtk::core::db::Row& row) -> rtk::Result<int64_t> {
                       return row.get<int64_t>(0);
                     })
          .expect("count should be readable");
  EXPECT_EQ(rows, 1);
}

}  // namespace rtk::core::tracking
