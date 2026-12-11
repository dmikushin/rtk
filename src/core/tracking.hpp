// Token savings tracking and analytics system.
//
// This module provides comprehensive tracking of RTK command executions,
// recording token savings, execution times, and providing aggregation APIs
// for daily/weekly/monthly statistics.
//
// # Architecture
//
// - Storage: SQLite database (~/.local/share/rtk/tracking.db)
// - Retention: automatic cleanup after `tracking.history_days` (default 90)
// - Metrics: Input/output tokens, savings %, execution time
//
// # Quick Start
//
// ```no_run
// use rtk::tracking::{TimedExecution, Tracker};
//
// // Track a command execution
// let timer = TimedExecution::start();
// let input = "raw output";
// let output = "filtered output";
// timer.track("ls -la", "rtk ls", input, output);
//
// // Query statistics
// let tracker = Tracker::new().unwrap();
// let summary = tracker.get_summary().unwrap();
// println!("Saved {} tokens", summary.total_saved);
// ```
//
// See [docs/tracking.md](../docs/tracking.md) for full documentation.
//
// Declared in the Rust file's order with three deviations C++ forces: the
// structs `Tracker`'s members return by value are forward-declared first;
// `detail::Db` is defined before `Tracker`, which holds one by value (C++ needs
// the layout); and the four `migrate_*` steps are declared before `MIGRATIONS`
// names them.
#pragma once

#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/result.hpp"
#include "compat/time.hpp"
#include "core/constants.hpp"
#include "core/db.hpp"
#include "text/lib.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rtk::core::tracking {

// Forward declarations: `Tracker`'s members return these by value.
struct Tracker;
struct CommandRecord;
struct InvocationRecord;
struct RecallEventRecord;
struct OutputAccounting;
struct GainSummary;
struct DayStats;
struct WeekStats;
struct MonthStats;
struct ParseFailureSummary;

/// Type alias for command statistics tuple: (command, count, saved_tokens, weighted_savings_rate, avg_time_ms)
///
/// # Warning
/// The 4th field is a **weighted** savings rate: `SUM(saved_tokens) / SUM(input_tokens) * 100.0`,
/// guarded so that a group whose every row has zero input reports 0.0 rather than NULL.
/// Do NOT aggregate this column with `AVG()` — that would produce an unweighted mean that
/// under-weights high-volume commands. Always recompute it as
/// `CASE WHEN SUM(input_tokens) > 0 THEN SUM(saved_tokens) / SUM(input_tokens) * 100.0 ELSE 0.0 END`
/// instead. `saved_tokens` is signed, so the rate can be negative where the 3rd field, being
/// unsigned, is clamped to 0.
//
// Private in Rust; it names the elements of `GainSummary::by_command`. Declared
// here rather than at its Rust position (after `MonthStats`) because
// `Tracker::get_by_command`, the test-visible member that returns it, comes first.
using CommandStats = std::tuple<std::string, size_t, size_t, double, uint64_t>;

namespace detail {

/// Get the canonical project path string for the current working directory.
// test-visible: private in Rust
std::string current_project_path_string();

/// Build SQL filter params for project-scoped queries.
/// Returns (exact_match, glob_prefix) for WHERE clause.
/// Uses GLOB instead of LIKE to avoid `_` and `%` in paths acting as wildcards. // changed: GLOB
// test-visible: private in Rust
std::pair<std::optional<std::string>, std::optional<std::string>> project_filter_params(
    std::optional<std::string_view> project_path);

/// The tracking connection, plus why its schema is behind this build's when a
/// migration failed on open.
///
/// `prepare`, `execute`, `execute_batch` and `query_row` are where a missing table
/// or column surfaces; on a database that is behind they append
/// [`Schema::not_upgraded`] to that error and change nothing else. There is no
/// `Deref` to `Connection`, so any other connection method fails to compile
/// instead of skipping the note; `conn` is the raw connection where one is needed.
///
/// The four wrapping methods take rusqlite's `Statement`, `Params` and `Row`,
/// which db.hpp names. The test module reaches `conn` and `annotate` directly.
// test-visible: private in Rust (the test module builds one and reads its fields)
struct Db {
  rtk::core::db::Connection conn;
  std::optional<std::string> behind;

  /// `fn annotate(&self, err: rusqlite::Error) -> anyhow::Error`
  rtk::Error annotate(rtk::Error err) const;

  /// `fn prepare(&self, sql: &str) -> Result<rusqlite::Statement<'_>>`
  rtk::Result<rtk::core::db::Statement> prepare(std::string_view sql) const;

  /// `fn execute<P: rusqlite::Params>(&self, sql: &str, params: P) -> Result<usize>`
  rtk::Result<size_t> execute(std::string_view sql, const rtk::core::db::Params& params) const;

  /// `fn execute_batch(&self, sql: &str) -> Result<()>`
  rtk::Result<rtk::Unit> execute_batch(std::string_view sql) const;

  /// `fn query_row<T, P, F>(&self, sql: &str, params: P, f: F) -> Result<T>`
  template <typename F>
  rtk::Result<typename rtk::core::db::detail::ResultValue<std::invoke_result_t<F&, const rtk::core::db::Row&>>::type>
  query_row(std::string_view sql, const rtk::core::db::Params& params, F&& f) const {
    using T = typename rtk::core::db::detail::ResultValue<
        std::invoke_result_t<F&, const rtk::core::db::Row&>>::type;
    rtk::Result<rtk::core::db::Statement> stmt = prepare(sql);
    if (stmt.is_err()) return rtk::Err(std::move(stmt).error());
    rtk::Result<T> row = stmt.value().query_row(params, std::forward<F>(f));
    if (row.is_err()) return rtk::Err(annotate(std::move(row).error()));
    return row;
  }
};

}  // namespace detail

// ── Project path helpers ── // added: project-scoped tracking support

// `use super::constants::{DEFAULT_HISTORY_DAYS, HISTORY_DB};`
using rtk::core::constants::DEFAULT_HISTORY_DAYS;
using rtk::core::constants::HISTORY_DB;

/// Main tracking interface for recording and querying command history.
///
/// Manages SQLite database connection and provides methods for:
/// - Recording command executions with token counts and timing
/// - Querying aggregated statistics (summary, daily, weekly, monthly)
/// - Retrieving recent command history
///
/// # Database Location
///
/// - Linux: `~/.local/share/rtk/tracking.db`
/// - macOS: `~/Library/Application Support/rtk/tracking.db`
/// - Windows: `%APPDATA%\rtk\tracking.db`
///
/// # Examples
///
/// ```no_run
/// use rtk::tracking::Tracker;
///
/// let tracker = Tracker::new()?;
/// tracker.record("ls -la", "rtk ls", 1000, 200, 50)?;
///
/// let summary = tracker.get_summary()?;
/// println!("Total saved: {} tokens", summary.total_saved);
/// # Ok::<(), anyhow::Error>(())
/// ```
struct Tracker {
  detail::Db conn;
  /// Retention window in days, resolved once at construction. `cleanup_old` runs on
  /// every record, so this must not re-read the config file per call.
  int64_t history_days = 0;

  /// Create a new tracker instance.
  ///
  /// Opens or creates the SQLite database at the platform-specific location.
  /// Automatically creates the `commands` table if it doesn't exist and runs
  /// any necessary schema migrations.
  ///
  /// # Errors
  ///
  /// Returns error if:
  /// - Cannot determine database path
  /// - Cannot create parent directories
  /// - Cannot open/create SQLite database
  /// - The file is another database's
  ///
  /// A migration that fails does not fail this: the database is used as it is,
  /// queries that need the schema it lacks say so, and [`Self::not_upgraded`] says
  /// why.
  ///
  /// # Examples
  ///
  /// ```no_run
  /// use rtk::tracking::Tracker;
  ///
  /// let tracker = Tracker::new()?;
  /// # Ok::<(), anyhow::Error>(())
  /// ```
  static rtk::Result<Tracker> new_();  // Rust: `Tracker::new()`

#ifdef RTK_TEST
  /// Create an isolated in-memory tracker for tests.
  ///
  /// Runs the same `run_schema_migrations` the real on-disk path uses, in
  /// `Always` mode, rather than hand-duplicating the DDL — a second
  /// copy would silently drift from the real schema the next time a
  /// `SchemaVersion` is added.
  static rtk::Result<Tracker> new_in_memory();
#endif

  /// What to tell the user when a migration failed on open.
  std::optional<std::string> not_upgraded() const;

  /// Record a command execution with token counts and timing.
  ///
  /// Calculates savings metrics and stores the record in the database.
  /// Automatically cleans up records beyond the configured retention after insertion.
  ///
  /// # Arguments
  ///
  /// - `original_cmd`: The standard command (e.g., "ls -la")
  /// - `rtk_cmd`: The RTK command used (e.g., "rtk ls")
  /// - `input_tokens`: Estimated tokens from standard command output
  /// - `output_tokens`: Actual tokens from RTK output
  /// - `exec_time_ms`: Execution time in milliseconds
  ///
  /// # Examples
  ///
  /// ```no_run
  /// use rtk::tracking::Tracker;
  ///
  /// let tracker = Tracker::new()?;
  /// tracker.record("ls -la", "rtk ls", 1000, 200, 50)?;
  /// # Ok::<(), anyhow::Error>(())
  /// ```
  rtk::Result<rtk::Unit> record(std::string_view original_cmd, std::string_view rtk_cmd,
                                size_t input_tokens, size_t output_tokens,
                                uint64_t exec_time_ms) const;

  /// `fn cleanup_old(&self) -> Result<()>` — private in Rust; a member cannot
  /// live in `namespace detail`, so it is declared here.
  rtk::Result<rtk::Unit> cleanup_old() const;

  /// Delete all tracked data (commands + parse_failures + hook_decisions), resetting all stats to zero.
  rtk::Result<rtk::Unit> reset_all() const;

  /// Record each recall emission, including empty matches, partial writes and
  /// repeated reads. Legacy hash lookups have no source ownership.
  rtk::Result<rtk::Unit> record_recall_event(
      size_t emitted_bytes, std::optional<std::string_view> source_invocation_id,
      std::optional<std::string_view> source_capture_id) const;

  rtk::Result<OutputAccounting> output_accounting(std::optional<std::string_view> project) const;

  rtk::Result<std::vector<InvocationRecord>> invocation_history(
      size_t limit, std::optional<std::string_view> project) const;

  rtk::Result<std::vector<RecallEventRecord>> recall_event_history(
      size_t limit, std::optional<std::string_view> project) const;

  /// Record a parse failure for analytics.
  ///
  /// Captures the current working directory in `project_path`, the same way
  /// [`record`](Self::record) does, so failures and successes can be compared
  /// within one project.
  rtk::Result<rtk::Unit> record_parse_failure(std::string_view raw_command,
                                             std::string_view error_message,
                                             bool fallback_succeeded) const;

  /// [`record_parse_failure`](Self::record_parse_failure) for an explicit project.
  rtk::Result<rtk::Unit> record_parse_failure_in(std::string_view project_path,
                                                std::string_view raw_command,
                                                std::string_view error_message,
                                                bool fallback_succeeded) const;

  /// Get parse failure summary filtered by project path.
  ///
  /// When `project_path` is `Some`, matches the exact working directory or any
  /// subdirectory — the same scoping rule the `commands` queries use.
  rtk::Result<ParseFailureSummary> get_parse_failure_summary_filtered(
      std::optional<std::string_view> project_path) const;

  /// Get overall summary statistics across all recorded commands.
  ///
  /// Returns aggregated metrics including:
  /// - Total commands, tokens (input/output/saved)
  /// - Average savings percentage and execution time
  /// - Top 10 commands by tokens saved
  /// - Last 30 days of activity
  ///
  /// # Examples
  ///
  /// ```no_run
  /// use rtk::tracking::Tracker;
  ///
  /// let tracker = Tracker::new()?;
  /// let summary = tracker.get_summary()?;
  /// println!("Saved {} tokens ({:.1}%)",
  ///     summary.total_saved, summary.avg_savings_pct);
  /// # Ok::<(), anyhow::Error>(())
  /// ```
  rtk::Result<GainSummary> get_summary() const;  // #[allow(dead_code)]

  /// Get summary statistics filtered by project path. // added
  ///
  /// When `project_path` is `Some`, matches the exact working directory
  /// or any subdirectory (prefix match with path separator).
  rtk::Result<GainSummary> get_summary_filtered(
      std::optional<std::string_view> project_path) const;

  /// Membership of `GainSummary::by_command`, reached by this file's tests.
  ///
  /// A member cannot live in `namespace detail`, so it is declared here and
  /// carries the usual test-visible note: private in Rust
  /// (`fn get_by_command(&self, project_path: Option<&str>) -> Result<Vec<CommandStats>>`).
  rtk::Result<std::vector<CommandStats>> get_by_command(
      std::optional<std::string_view> project_path) const;

  /// `fn get_by_day(&self, project_path: Option<&str>) -> Result<Vec<(String, usize)>>` —
  /// private in Rust, reached only from `get_summary_filtered`; a member cannot
  /// live in `namespace detail`, so it is declared here.
  rtk::Result<std::vector<std::tuple<std::string, size_t>>> get_by_day(
      std::optional<std::string_view> project_path) const;

  /// Get daily statistics filtered by project path. // added
  rtk::Result<std::vector<DayStats>> get_all_days_filtered(
      std::optional<std::string_view> project_path) const;

  /// Get weekly statistics filtered by project path. // added
  rtk::Result<std::vector<WeekStats>> get_by_week_filtered(
      std::optional<std::string_view> project_path) const;

  /// Get monthly statistics filtered by project path. // added
  rtk::Result<std::vector<MonthStats>> get_by_month_filtered(
      std::optional<std::string_view> project_path) const;

  /// Get recent command history.
  ///
  /// Returns up to `limit` most recent command records, ordered by timestamp (newest first).
  ///
  /// # Arguments
  ///
  /// - `limit`: Maximum number of records to return
  ///
  /// # Examples
  ///
  /// ```no_run
  /// use rtk::tracking::Tracker;
  ///
  /// let tracker = Tracker::new()?;
  /// let recent = tracker.get_recent(10)?;
  /// for cmd in recent {
  ///     println!("{}: {} saved {:.1}%",
  ///         cmd.timestamp, cmd.rtk_cmd, cmd.savings_pct);
  /// }
  /// # Ok::<(), anyhow::Error>(())
  /// ```
  rtk::Result<std::vector<CommandRecord>> get_recent(size_t limit) const;  // #[allow(dead_code)]

  /// Get recent command history filtered by project path. // added
  rtk::Result<std::vector<CommandRecord>> get_recent_filtered(
      size_t limit, std::optional<std::string_view> project_path) const;
};

/// Individual command record from tracking history.
///
/// Contains timestamp, command name, and savings metrics for a single execution.
// `#[derive(Debug)]`: nothing in rtk prints it.
struct CommandRecord {
  /// UTC timestamp when command was executed
  rtk::chrono::DateTime timestamp;
  /// RTK command that was executed (e.g., "rtk ls")
  std::string rtk_cmd;
  /// Number of tokens saved (input - output)
  size_t saved_tokens = 0;
  /// Savings percentage ((saved / input) * 100)
  double savings_pct = 0.0;
};

/// A bounded JSON export row. IDs are nullable for pre-migration history and
/// when entropy was unavailable. These IDs stay local.
// `#[derive(Debug, Serialize)]`
struct InvocationRecord {
  int64_t id = 0;
  std::string timestamp;
  std::optional<std::string> invocation_id;
  std::string rtk_cmd;
  int64_t input_tokens = 0;
  int64_t output_tokens = 0;
  int64_t saved_tokens = 0;

  rtk::json::Value to_json() const;
};

// `#[derive(Debug, Serialize)]`
struct RecallEventRecord {
  std::string event_id;
  std::string timestamp;
  std::optional<std::string> invoking_id;
  std::optional<std::string> source_invocation_id;
  std::optional<std::string> source_capture_id;
  int64_t emitted_bytes = 0;
  int64_t output_tokens = 0;

  rtk::json::Value to_json() const;
};

/// Observed output events within retained history, grouped by their own event
/// dates. This is not a complete agent-session, source-capture or billing metric.
// `#[derive(Debug, Serialize)]`
struct OutputAccounting {
  std::string_view scope;  // `&'static str`
  int64_t retention_days = 0;
  bool measurement_complete = false;
  int64_t initial_input_tokens = 0;
  int64_t initial_output_tokens = 0;
  int64_t retrieved_output_tokens = 0;
  int64_t initial_oversized_excluded = 0;
  int64_t recall_events = 0;
  int64_t unattributed_recall_events = 0;
  int64_t commands_without_invocation_id = 0;

  rtk::json::Value to_json() const;
};

///
/// Provides overall metrics and breakdowns by command and by day.
/// Returned by [`Tracker::get_summary`].
// `#[derive(Debug)]`
struct GainSummary {
  /// Total number of commands recorded
  size_t total_commands = 0;
  /// Total input tokens across all commands
  size_t total_input = 0;
  /// Total output tokens across all commands
  size_t total_output = 0;
  /// Total tokens saved (input - output)
  size_t total_saved = 0;
  /// Average savings percentage across all commands
  double avg_savings_pct = 0.0;
  /// Total execution time of the timed commands (milliseconds); see [`DayStats::timed_commands`]
  uint64_t total_time_ms = 0;
  /// Average execution time per timed command (milliseconds)
  uint64_t avg_time_ms = 0;
  /// Top 10 commands by tokens saved: (cmd, count, saved, weighted_rate, avg_time_ms)
  std::vector<std::tuple<std::string, size_t, size_t, double, uint64_t>> by_command;
  /// Last 30 days of activity: (date, saved_tokens)
  std::vector<std::tuple<std::string, size_t>> by_day;
  /// Rows left out of the totals above: input over [`HEADLINE_INPUT_CAP_TOKENS`]
  size_t oversized_excluded = 0;
};

/// Daily statistics for token savings and execution metrics.
///
/// Serializable to JSON for export via `rtk gain --daily --format json`.
///
/// # JSON Schema
///
/// ```json
/// {
///   "date": "2026-02-03",
///   "commands": 42,
///   "input_tokens": 15420,
///   "output_tokens": 3842,
///   "saved_tokens": 11578,
///   "savings_pct": 75.08,
///   "total_time_ms": 8450,
///   "avg_time_ms": 201
/// }
/// ```
// `#[derive(Debug, Serialize)]`
struct DayStats {
  /// ISO date (YYYY-MM-DD)
  std::string date;
  /// Number of commands executed this day
  size_t commands = 0;
  /// Total input tokens for this day
  size_t input_tokens = 0;
  /// Total output tokens for this day
  size_t output_tokens = 0;
  /// Total tokens saved this day
  size_t saved_tokens = 0;
  /// Savings percentage for this day
  double savings_pct = 0.0;
  /// Total execution time of this day's timed commands (milliseconds)
  uint64_t total_time_ms = 0;
  /// Average execution time per timed command (milliseconds)
  uint64_t avg_time_ms = 0;
  /// Commands whose execution time counts toward `total_time_ms`, as `is_timed_command`
  /// decides from the stored label: filtered commands count, including filters that produced
  /// zero output. Rows labelled passthrough (`rtk:passthrough …` or the legacy
  /// `rtk … (passthrough)`), fallback, bypass or proxy do not, because their duration is the
  /// wrapped process's lifetime, which can be a whole interactive TUI session (#4003).
  /// Not exported: CSV/JSON keep their schema (`#[serde(skip)]`).
  size_t timed_commands = 0;

  rtk::json::Value to_json() const;
};

/// Weekly statistics for token savings and execution metrics.
///
/// Serializable to JSON for export via `rtk gain --weekly --format json`.
/// Weeks run from Monday through Sunday.
// `#[derive(Debug, Serialize)]`
struct WeekStats {
  /// Monday's date (YYYY-MM-DD)
  std::string week_start;
  /// Sunday's date (YYYY-MM-DD)
  std::string week_end;
  /// Number of commands executed this week
  size_t commands = 0;
  /// Total input tokens for this week
  size_t input_tokens = 0;
  /// Total output tokens for this week
  size_t output_tokens = 0;
  /// Total tokens saved this week
  size_t saved_tokens = 0;
  /// Savings percentage for this week
  double savings_pct = 0.0;
  /// Total execution time of this week's timed commands (milliseconds)
  uint64_t total_time_ms = 0;
  /// Average execution time per timed command (milliseconds)
  uint64_t avg_time_ms = 0;
  /// Commands whose execution time counts toward `total_time_ms`; see [`DayStats::timed_commands`]
  size_t timed_commands = 0;  // `#[serde(skip)]`

  rtk::json::Value to_json() const;
};

/// Monthly statistics for token savings and execution metrics.
///
/// Serializable to JSON for export via `rtk gain --monthly --format json`.
// `#[derive(Debug, Serialize)]`
struct MonthStats {
  /// Month identifier (YYYY-MM)
  std::string month;
  /// Number of commands executed this month
  size_t commands = 0;
  /// Total input tokens for this month
  size_t input_tokens = 0;
  /// Total output tokens for this month
  size_t output_tokens = 0;
  /// Total tokens saved this month
  size_t saved_tokens = 0;
  /// Savings percentage for this month
  double savings_pct = 0.0;
  /// Total execution time of this month's timed commands (milliseconds)
  uint64_t total_time_ms = 0;
  /// Average execution time per timed command (milliseconds)
  uint64_t avg_time_ms = 0;
  /// Commands whose execution time counts toward `total_time_ms`; see [`DayStats::timed_commands`]
  size_t timed_commands = 0;  // `#[serde(skip)]`

  rtk::json::Value to_json() const;
};

// `type CommandStats` is declared above, before `Tracker`, which returns it.

/// Whether a stored row's elapsed time belongs to a filtered command run or to the lifetime of
/// an unfiltered child process. A filtered `rtk <command>` label is timed even with zero input,
/// since a real filter can produce no output.
bool is_timed_command(std::string_view rtk_cmd);

// `fn is_legacy_passthrough_command(rtk_cmd: &str) -> bool` — private, reached only
// by `is_timed_command`; defined in the .cpp.

namespace detail {

/// SQL equivalent of [`is_timed_command`] for aggregate queries.
// test-visible: private in Rust
std::string timing_sql(std::string_view column);

}  // namespace detail

/// Mean execution time over the timed commands only (see [`DayStats::timed_commands`]).
uint64_t average_time_ms(uint64_t total_time_ms, size_t timed_commands);

namespace detail {

/// Tracking-DB schema versions, stored in the SQLite `user_version` pragma. Each
/// variant names the schema change it introduced.
///
/// A new schema change is a new variant directly above `Next` with the next
/// value, its step appended to `MIGRATIONS`, and a test upgrading a database
/// stamped at the previous variant. Released values never change. The rules
/// every step follows are on `db::Schema::steps`.
// test-visible: private in Rust
enum class SchemaVersion : int32_t {
  /// `commands`, `parse_failures` and `hook_decisions`, with their indexes.
  Initial = 1,
  /// `classifier_cache` and `engine_attribution`, written by the pipeline engine.
  EngineTables = 2,
  /// `Initial` again, with every error reported: releases that stamped 1 or 2
  /// discarded some of its statement errors and stamped the database anyway.
  InitialRecheck = 3,
  /// Invocation IDs on command rows and measured recall output.
  RecallAccounting = 4,
  /// `parse_failures.project_path` and its index, so a failure is tied to the project it happened in.
  ParseFailuresProject = 5,
  // New schema changes go directly above this line.
  Next = 6,
};

/// Current tracking-DB schema version: the newest `SchemaVersion` variant, the
/// stamp of a fully migrated database.
// test-visible: private in Rust
inline constexpr int64_t SCHEMA_VERSION = static_cast<int64_t>(SchemaVersion::Next) - 1;

/// `impl Version for SchemaVersion { fn number(self) -> i64 { self as i64 } }`.
/// An enum has no members to add, so the trait becomes this free function; its
/// spelling is db.hpp's `Version` requirement to make, if it asks for another.
// test-visible: private in Rust
inline constexpr int64_t number(SchemaVersion self) { return static_cast<int64_t>(self); }

/// `#[derive(Debug)]` on a fieldless enum prints the variant name, which db.hpp's
/// `debug_version` finds through `requires { debug(v); }` (ADL). Without this a
/// failed migration step would be named by its number instead of its variant.
// test-visible: private in Rust
inline std::string debug(SchemaVersion self) {
  switch (self) {
    case SchemaVersion::Initial:
      return "Initial";
    case SchemaVersion::EngineTables:
      return "EngineTables";
    case SchemaVersion::InitialRecheck:
      return "InitialRecheck";
    case SchemaVersion::RecallAccounting:
      return "RecallAccounting";
    case SchemaVersion::ParseFailuresProject:
      return "ParseFailuresProject";
    case SchemaVersion::Next:
      return "Next";
  }
  return std::to_string(number(self));
}

}  // namespace detail

/// Ceiling on a row's `input_tokens` for rate-bearing aggregates (the gain
/// headline and the daily/weekly/monthly tables). 7,500 DB tokens is exactly
/// 30,000 chars at the bytes/4 estimate — Claude Code's default Bash output
/// limit (BASH_MAX_OUTPUT_LENGTH), i.e. the most the agent would have
/// ingested without rtk. Rows above it claim savings against bytes the agent
/// would never have seen; they stay in the diagnostic listings and are
/// counted in `GainSummary::oversized_excluded`.
inline constexpr size_t HEADLINE_INPUT_CAP_TOKENS = 7500;

namespace detail {

// Declared before `MIGRATIONS` names them; Rust declares them after it.
// test-visible: private in Rust
rtk::Result<rtk::Unit> migrate_initial(const rtk::core::db::Connection& conn);
// test-visible: private in Rust
rtk::Result<rtk::Unit> migrate_engine_tables(const rtk::core::db::Connection& conn);
rtk::Result<rtk::Unit> migrate_recall_accounting(const rtk::core::db::Connection& conn);
rtk::Result<rtk::Unit> migrate_parse_failures_project(const rtk::core::db::Connection& conn);

/// One step per `SchemaVersion`, in order: step `i` brings a database to
/// version `i + 1`.
// test-visible: private in Rust
inline const std::vector<std::pair<SchemaVersion, rtk::core::db::Migration>> MIGRATIONS = {
    {SchemaVersion::Initial, migrate_initial},
    {SchemaVersion::EngineTables, migrate_engine_tables},
    {SchemaVersion::InitialRecheck, migrate_initial},
    {SchemaVersion::RecallAccounting, migrate_recall_accounting},
    {SchemaVersion::ParseFailuresProject, migrate_parse_failures_project},
};

/// Releases before `DbKind::Tracking.application_id()` never tagged their files, so an untagged
/// file is accepted at any stamp.
///
/// `const SCHEMA: Schema<SchemaVersion> = Schema { kind: DbKind::Tracking,
/// owns_untagged_stamps: true, steps: MIGRATIONS }`. It borrows `MIGRATIONS`, so
/// it is a reference to a function-local static, as a `LazyLock` is. The Rust
/// file's compile-time block after it (every variant listed once, in order, and
/// `DbKind::Next` still within a byte) has no constant form over a
/// `std::vector` and is a start-up check in the .cpp.
// test-visible: private in Rust
const rtk::core::db::Schema<SchemaVersion>& SCHEMA();

/// Migrates a connection the caller opened itself, as `db::open_and_migrate`
/// does the file's.
// test-visible: private in Rust
rtk::Result<rtk::Unit> run_schema_migrations(const rtk::core::db::Connection& conn,
                                             rtk::core::db::MigrationMode mode);

// `fn warn_if_missing_table(context: &str, err: &anyhow::Error)` — private, in the .cpp
// (it prints `SCHEMA.repair_hint` through `rtk::io::eprintln`).

// `fn configured_history_days() -> i64` and
// `fn open_and_prepare(mode: MigrationMode) -> Result<Db>` — private, in the .cpp.

/// Clamping half of [`configured_history_days`], split out so it is testable without
/// touching the real config file.
// test-visible: private in Rust
int64_t resolve_history_days(std::optional<uint32_t> configured);

}  // namespace detail

/// The database to open: `RTK_DB_PATH` where set, otherwise the configured or
/// default path. In a test build it is the file the test named in
/// `RTK_DB_PATH` or its own configuration, or else its scratch database: an
/// exported `RTK_DB_PATH` names the developer's real one and is never read,
/// and neither is their `config.toml`.
///
/// A test exercising a command path reaches `TimedExecution::track`, which
/// builds its own `Tracker` and takes no path, leaving it no way to redirect
/// itself. The rows it writes are indistinguishable from real usage in the
/// developer's history.
rtk::Result<rtk::PathBuf> get_db_path();

/// Individual parse failure record.
// `#[derive(Debug)]`
struct ParseFailureRecord {
  std::string timestamp;
  std::string raw_command;
  std::string error_message;  // #[allow(dead_code)]
  bool fallback_succeeded = false;
  /// Working directory the failure happened in ('' if unknown / pre-migration)
  std::string project_path;
};

/// Aggregated parse failure summary.
// `#[derive(Debug)]`
struct ParseFailureSummary {
  size_t total = 0;
  double recovery_rate = 0.0;
  std::vector<std::tuple<std::string, size_t>> top_commands;
  std::vector<ParseFailureRecord> recent;
};

/// Record a parse failure without ever crashing.
/// Silently ignores all errors — used in the fallback path.
void record_parse_failure_silent(std::string_view raw_command, std::string_view error_message,
                                 bool succeeded);

// `pub use rtk_text::{estimate_tokens, estimate_tokens_from_len};`
using rtk::text::estimate_tokens;
using rtk::text::estimate_tokens_from_len;

/// Helper struct for timing command execution
/// Helper for timing command execution and tracking results.
///
/// Preferred API for tracking commands. Automatically measures execution time
/// and records token savings.
///
/// # Examples
///
/// ```ignore
/// use rtk::tracking::TimedExecution;
///
/// let timer = TimedExecution::start();
/// let input = execute_standard_command()?;
/// let output = execute_rtk_command()?;
/// timer.track("ls -la", "rtk ls", &input, &output);
/// # Ok::<(), anyhow::Error>(())
/// ```
struct TimedExecution {
  /// Start timing a command execution.
  ///
  /// Creates a new timer that starts measuring elapsed time immediately.
  /// Call [`track`](Self::track) or [`track_passthrough`](Self::track_passthrough)
  /// when the command completes.
  ///
  /// # Examples
  ///
  /// ```no_run
  /// use rtk::tracking::TimedExecution;
  ///
  /// let timer = TimedExecution::start();
  /// // ... execute command ...
  /// timer.track("cmd", "rtk cmd", "input", "output");
  /// ```
  static TimedExecution start();

  /// Track the command with elapsed time and token counts.
  ///
  /// Records the command execution with:
  /// - Elapsed time since [`start`](Self::start)
  /// - Token counts estimated from input/output strings
  /// - Calculated savings metrics
  ///
  /// # Arguments
  ///
  /// - `original_cmd`: Standard command (e.g., "ls -la")
  /// - `rtk_cmd`: RTK command used (e.g., "rtk ls")
  /// - `input`: Standard command output (for token estimation)
  /// - `output`: RTK command output (for token estimation)
  ///
  /// # Examples
  ///
  /// ```no_run
  /// use rtk::tracking::TimedExecution;
  ///
  /// let timer = TimedExecution::start();
  /// let input = "long output...";
  /// let output = "short output";
  /// timer.track("ls -la", "rtk ls", input, output);
  /// ```
  void track(std::string_view original_cmd, std::string_view rtk_cmd, std::string_view input,
             std::string_view output) const;

  /// Like [`track`](Self::track), but the input size is supplied as a raw byte
  /// count instead of a `&str`. For callers whose captured input is non-UTF-8
  /// bytes (e.g. a Latin-1 blob): measuring the decoded string would count the
  /// transcoded (inflated) length rather than what the wrapped command emitted,
  /// overstating the reduction.
  void track_bytes(std::string_view original_cmd, std::string_view rtk_cmd, size_t input_len,
                   std::string_view output) const;

  /// Track passthrough commands (timing-only, no token counting).
  ///
  /// For commands that stream output or run interactively where output
  /// cannot be captured. Records execution time but sets tokens to 0
  /// (does not dilute savings statistics). Its canonical stored label keeps
  /// the row out of the `rtk gain` exec-time aggregates, since its duration
  /// is the wrapped process's lifetime, not filtering work.
  ///
  /// # Arguments
  ///
  /// - `original_cmd`: Standard command (e.g., "git tag --list")
  /// - `rtk_cmd`: the row's RTK column, built with `passthrough_label` (e.g.,
  ///   "rtk:passthrough git tag --list")
  ///
  /// # Examples
  ///
  /// ```no_run
  /// use rtk::tracking::{passthrough_label, TimedExecution};
  ///
  /// let timer = TimedExecution::start();
  /// // ... execute streaming command ...
  /// let tracked = "git tag --list";
  /// timer.track_passthrough(tracked, &passthrough_label(tracked));
  /// ```
  void track_passthrough(std::string_view original_cmd, std::string_view rtk_cmd) const;

 private:
  // C++ only: the field below is private, so `start()` cannot use aggregate
  // initialisation (Rust's `Self { start: Instant::now() }`).
  explicit TimedExecution(rtk::Instant start) : start_(start) {}

  // Rust's `start: Instant`; the trailing underscore keeps the field clear of
  // the static `start()` above it.
  rtk::Instant start_;
};

/// The rtk_cmd for a run RTK passed through unfiltered: the command as tracked,
/// behind an `rtk:passthrough` prefix in place of `rtk`, so the row still reads
/// back as the words that ran.
std::string passthrough_label(std::string_view command);

// `fn normalize_passthrough_label(rtk_cmd: &str) -> String` — private, in the .cpp:
// it keeps canonical and fallback labels intact so their command identity remains readable.

/// Format OsString args for tracking display.
///
/// Converts each argument to UTF-8 (lossy) and joins them the way
/// [`display_args`](crate::core::shell::display_args) does, so a word with a
/// blank or a shell character reads back as one word.
///
/// # Examples
///
/// ```
/// use std::ffi::OsString;
/// use rtk::tracking::args_display;
///
/// let args = vec![OsString::from("status"), OsString::from("--short")];
/// assert_eq!(args_display(&args), "status --short");
/// ```
std::string args_display(const std::vector<std::string>& args);

}  // namespace rtk::core::tracking
