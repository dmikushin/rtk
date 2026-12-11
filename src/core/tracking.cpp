// Token savings tracking and analytics system.
//
// Translated from src/core/tracking.rs, production half. Every SQL string is a
// raw literal holding exactly the bytes rustc hands rusqlite once its
// backslash-newline continuations are resolved, so the C++ and Rust builds
// share one database format.
#include "core/tracking.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/config.hpp"
#include "core/db.hpp"
#include "core/invocation.hpp"
#include "core/shell.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rtk::core::tracking {

namespace dbl = rtk::core::db;

// ── Project path helpers ── // added: project-scoped tracking support

/// Get the canonical project path string for the current working directory.
std::string detail::current_project_path_string() {
  // user_dirs::current_dir().ok()
  //     .and_then(|p| p.canonicalize().ok())
  //     .map(|p| p.to_string_lossy().to_string())
  //     .unwrap_or_default()
  rtk::Result<rtk::PathBuf> dir = rtk::core::user_dirs::current_dir();
  if (dir.is_err()) return std::string();
  rtk::Result<rtk::Path> canon = rtk::fs::canonicalize(dir.value());
  if (canon.is_err()) return std::string();
  return canon.value().to_string_lossy();
}

/// Build SQL filter params for project-scoped queries.
/// Returns (exact_match, glob_prefix) for WHERE clause.
/// Uses GLOB instead of LIKE to avoid `_` and `%` in paths acting as wildcards. // changed: GLOB
std::pair<std::optional<std::string>, std::optional<std::string>> detail::project_filter_params(
    std::optional<std::string_view> project_path) {
  if (project_path) {
    return {std::optional<std::string>(std::string(*project_path)),
            std::optional<std::string>(
                // changed: GLOB pattern with * wildcard
                fmt::format("{}{}*", *project_path, rtk::MAIN_SEPARATOR))};
  }
  return {std::nullopt, std::nullopt};
}

// ── detail::Db ──
//
// Its declaration is in the header, after `detail::SCHEMA` cannot be: `SCHEMA`
// borrows `MIGRATIONS` and is declared further down in Rust's order.

namespace {

/// `SCHEMA`, for the members of `Db`, which Rust defines just before it.
const dbl::Schema<detail::SchemaVersion>& db_schema() { return detail::SCHEMA(); }

}  // namespace

rtk::Error detail::Db::annotate(rtk::Error err) const {
  return db_schema().explain_missing(std::move(err), behind);
}

rtk::Result<dbl::Statement> detail::Db::prepare(std::string_view sql) const {
  rtk::Result<dbl::Statement> stmt = conn.prepare(sql);
  if (stmt.is_err()) return rtk::Err(annotate(std::move(stmt).error()));
  return stmt;
}

rtk::Result<size_t> detail::Db::execute(std::string_view sql, const dbl::Params& params) const {
  rtk::Result<size_t> changed = conn.execute(sql, params);
  if (changed.is_err()) return rtk::Err(annotate(std::move(changed).error()));
  return changed;
}

rtk::Result<rtk::Unit> detail::Db::execute_batch(std::string_view sql) const {
  rtk::Result<rtk::Unit> done = conn.execute_batch(sql);
  if (done.is_err()) return rtk::Err(annotate(std::move(done).error()));
  return done;
}

/// Warn the user when a write fails because a table is missing.
///
/// `Tracker::new()` applies only the steps above the database's stamp, so a
/// table dropped or corrupted out-of-band (manual `sqlite3` surgery, disk issue,
/// partial restore) after its step was stamped stays missing until the
/// database is recreated. Point the user at that fix instead of failing
/// silently. On a database that is behind, the table is missing because its step
/// failed, which a new database would repeat, so nothing is said.
namespace {

void warn_if_missing_table(std::string_view context, const rtk::Error& err) {
  if (dbl::missing_table(err).has_value()) {
    rtk::io::eprintln("{}", db_schema().repair_hint(fmt::format("{}: {}", context, err.to_string())));
  }
}

/// Releases up to v0.51.0 labelled passthrough rows `rtk <command> (passthrough)`. Similar text
/// inside a label or with different casing is timed.
bool is_legacy_passthrough_command(std::string_view rtk_cmd) {
  return rtk::str::starts_with(rtk_cmd, "rtk ") && rtk::str::ends_with(rtk_cmd, " (passthrough)");
}

}  // namespace

/// Whether a stored row's elapsed time belongs to a filtered command run or to the lifetime of
/// an unfiltered child process. A filtered `rtk <command>` label is timed even with zero input,
/// since a real filter can produce no output.
bool is_timed_command(std::string_view rtk_cmd) {
  return !(is_legacy_passthrough_command(rtk_cmd)               //
           || rtk_cmd == "rtk:passthrough"                      //
           || rtk::str::starts_with(rtk_cmd, "rtk:passthrough ")  //
           || rtk::str::starts_with(rtk_cmd, "rtk fallback:")    //
           || rtk_cmd == "rtk bypass"                            //
           || rtk::str::starts_with(rtk_cmd, "rtk bypass ")      //
           || rtk_cmd == "rtk proxy"                             //
           || rtk::str::starts_with(rtk_cmd, "rtk proxy "));
}

/// SQL equivalent of [`is_timed_command`] for aggregate queries.
std::string detail::timing_sql(std::string_view column) {
  return fmt::format(
      R"SQL(CASE WHEN {} = 'rtk:passthrough' OR {} GLOB 'rtk:passthrough *' OR {} GLOB 'rtk fallback:*' OR {} = 'rtk (passthrough)' OR {} GLOB 'rtk * (passthrough)' OR {} = 'rtk bypass' OR {} GLOB 'rtk bypass *' OR {} = 'rtk proxy' OR {} GLOB 'rtk proxy *' THEN 0 ELSE 1 END)SQL",
      column, column, column, column, column, column, column, column, column);
}

/// Mean execution time over the timed commands only (see [`DayStats::timed_commands`]).
uint64_t average_time_ms(uint64_t total_time_ms, size_t timed_commands) {
  if (timed_commands > 0) {
    return total_time_ms / static_cast<uint64_t>(timed_commands);
  }
  return 0;
}

namespace detail {

// `fn number(self) -> i64` and `SCHEMA_VERSION` are in the header.

/// `const SCHEMA: Schema<SchemaVersion>` — a function-local static, as a
/// `LazyLock` is, because it borrows `MIGRATIONS`.
const dbl::Schema<SchemaVersion>& SCHEMA() {
  static const dbl::Schema<SchemaVersion> schema{
      dbl::DbKind::Tracking,
      true,
      &MIGRATIONS,
  };
  return schema;
}

/// Migrates a connection the caller opened itself, as `db::open_and_migrate`
/// does the file's.
rtk::Result<rtk::Unit> run_schema_migrations(const dbl::Connection& conn, dbl::MigrationMode mode) {
  return dbl::apply_migrations(conn, SCHEMA(), mode);
}

// ── Migrations ──

/// Backs both `Initial` and `InitialRecheck`: like every released step, it
/// never changes the schema it produces.
rtk::Result<rtk::Unit> migrate_initial(const dbl::Connection& conn) {
  RTK_TRY_VOID(conn
                   .execute(R"SQL(CREATE TABLE IF NOT EXISTS commands (
            id INTEGER PRIMARY KEY,
            timestamp TEXT NOT NULL,
            original_cmd TEXT NOT NULL,
            rtk_cmd TEXT NOT NULL,
            input_tokens INTEGER NOT NULL,
            output_tokens INTEGER NOT NULL,
            saved_tokens INTEGER NOT NULL,
            savings_pct REAL NOT NULL
        ))SQL",
                            dbl::Params{})
                   .context("Failed to create the commands table"));
  RTK_TRY_VOID(conn
                   .execute(R"SQL(CREATE INDEX IF NOT EXISTS idx_timestamp ON commands(timestamp))SQL",
                            dbl::Params{})
                   .context("Failed to index commands by timestamp"));
  RTK_TRY_VOID(dbl::add_column_if_missing(conn, "commands", "exec_time_ms", "INTEGER DEFAULT 0"));
  RTK_TRY_VOID(dbl::add_column_if_missing(conn, "commands", "project_path", "TEXT DEFAULT ''"));
  // Rows written before `project_path` had a default hold NULL.
  RTK_TRY_VOID(
      conn
          .execute(R"SQL(UPDATE commands SET project_path = '' WHERE project_path IS NULL)SQL",
                   dbl::Params{})
          .context("Failed to backfill commands.project_path"));
  RTK_TRY_VOID(
      conn
          .execute(
              R"SQL(CREATE INDEX IF NOT EXISTS idx_project_path_timestamp ON commands(project_path, timestamp))SQL",
              dbl::Params{})
          .context("Failed to index commands by project"));

  RTK_TRY_VOID(conn
                   .execute(R"SQL(CREATE TABLE IF NOT EXISTS parse_failures (
            id INTEGER PRIMARY KEY,
            timestamp TEXT NOT NULL,
            raw_command TEXT NOT NULL,
            error_message TEXT NOT NULL,
            fallback_succeeded INTEGER NOT NULL DEFAULT 0
        ))SQL",
                            dbl::Params{})
                   .context("Failed to create the parse_failures table"));
  RTK_TRY_VOID(
      conn
          .execute(R"SQL(CREATE INDEX IF NOT EXISTS idx_pf_timestamp ON parse_failures(timestamp))SQL",
                   dbl::Params{})
          .context("Failed to index parse_failures by timestamp"));

  RTK_TRY_VOID(conn
                   .execute(R"SQL(CREATE TABLE IF NOT EXISTS hook_decisions (
            id INTEGER PRIMARY KEY,
            timestamp TEXT NOT NULL,
            session_id TEXT NOT NULL,
            tool_use_id TEXT NOT NULL,
            project_path TEXT DEFAULT '',
            raw_cmd TEXT NOT NULL,
            decision TEXT NOT NULL,
            rewritten_cmd TEXT,
            rtk_version TEXT NOT NULL
        ))SQL",
                            dbl::Params{})
                   .context("Failed to create the hook_decisions table"));
  RTK_TRY_VOID(
      conn
          .execute(
              R"SQL(CREATE INDEX IF NOT EXISTS idx_hook_decisions_tool_use_id ON hook_decisions(tool_use_id))SQL",
              dbl::Params{})
          .context("Failed to index hook_decisions by tool_use_id"));
  RTK_TRY_VOID(
      conn
          .execute(
              R"SQL(CREATE INDEX IF NOT EXISTS idx_hook_decisions_timestamp ON hook_decisions(timestamp))SQL",
              dbl::Params{})
          .context("Failed to index hook_decisions by timestamp"));

  return rtk::Ok();
}

/// Records which project a parse failure happened in. Without it a failure can only be
/// joined to other rows by bare timestamp, which is ambiguous when sessions run
/// concurrently. Existing rows take the column default (`''`).
rtk::Result<rtk::Unit> migrate_parse_failures_project(const dbl::Connection& conn) {
  RTK_TRY_VOID(dbl::add_column_if_missing(conn, "parse_failures", "project_path", "TEXT DEFAULT ''"));
  RTK_TRY_VOID(
      conn
          .execute(
              R"SQL(CREATE INDEX IF NOT EXISTS idx_pf_project_path_timestamp ON parse_failures(project_path, timestamp))SQL",
              dbl::Params{})
          .context("Failed to index parse_failures by project"));
  return rtk::Ok();
}

rtk::Result<rtk::Unit> migrate_engine_tables(const dbl::Connection& conn) {
  RTK_TRY_VOID(conn
                   .execute(R"SQL(CREATE TABLE IF NOT EXISTS classifier_cache (
            key TEXT PRIMARY KEY,
            answer TEXT NOT NULL,
            ts TEXT NOT NULL
        ))SQL",
                            dbl::Params{})
                   .context("Failed to create the classifier_cache table"));
  RTK_TRY_VOID(conn
                   .execute(R"SQL(CREATE TABLE IF NOT EXISTS engine_attribution (
            day TEXT NOT NULL,
            site TEXT NOT NULL,
            kind TEXT NOT NULL,
            name TEXT NOT NULL,
            calls INTEGER NOT NULL DEFAULT 0,
            tokens_in INTEGER NOT NULL DEFAULT 0,
            tokens_out INTEGER NOT NULL DEFAULT 0,
            PRIMARY KEY (day, site, kind, name)
        ))SQL",
                            dbl::Params{})
                   .context("Failed to create the engine_attribution table"));

  return rtk::Ok();
}

rtk::Result<rtk::Unit> migrate_recall_accounting(const dbl::Connection& conn) {
  RTK_TRY_VOID(dbl::add_column_if_missing(conn, "commands", "invocation_id", "TEXT"));
  RTK_TRY_VOID(conn.execute_batch(
      R"SQL(CREATE TABLE IF NOT EXISTS recall_events (
             event_id TEXT PRIMARY KEY,
             timestamp TEXT NOT NULL,
             project_path TEXT NOT NULL DEFAULT '',
             invoking_id TEXT,
             source_invocation_id TEXT,
             source_capture_id TEXT,
             emitted_bytes INTEGER NOT NULL,
             output_tokens INTEGER NOT NULL
         );
         CREATE INDEX IF NOT EXISTS idx_recall_events_timestamp ON recall_events(timestamp);
         CREATE INDEX IF NOT EXISTS idx_recall_events_project ON recall_events(project_path, timestamp);)SQL"));
  return rtk::Ok();
}

/// Clamping half of [`configured_history_days`], split out so it is testable without
/// touching the real config file.
int64_t resolve_history_days(std::optional<uint32_t> configured) {
  if (configured) {
    int64_t days = static_cast<int64_t>(*configured);
    if (days > 0) return days;
  }
  return DEFAULT_HISTORY_DAYS;
}

}  // namespace detail

// ── impl Tracker ──

namespace {

/// Retention window for `cleanup_old`, from `tracking.history_days`.
///
/// A config that fails to load, including a `[tracking]` section that omits
/// `history_days` (the field has no serde default, so a partial section fails the
/// whole parse), reaches here as `cached_config`'s default, 90 days. A non-positive
/// value falls back to the default rather than being honored: a typo'd `0` would
/// otherwise delete the entire history on the next write.
int64_t configured_history_days() {
  return detail::resolve_history_days(
      std::optional<uint32_t>(rtk::core::config::cached_config()->tracking.history_days));
}

/// Open (creating if needed) the tracking DB, apply pragmas, and run schema
/// migrations per `mode`.
rtk::Result<detail::Db> open_and_prepare(dbl::MigrationMode mode) {
  dbl::Opened opened =
      RTK_TRY(dbl::open_and_migrate(RTK_TRY(get_db_path()), detail::SCHEMA(), mode));
  return detail::Db{std::move(opened.conn), std::move(opened.behind)};
}

/// The chrono calendar a `DateTime` can hold: `MIN_YEAR..=MAX_YEAR` of
/// `NaiveDate`, because `Utc::now().checked_sub_signed(..)` returns `None` once
/// it leaves that range. The bounds are `days_from_civil` of the first and last
/// representable days, times 86400.
constexpr int64_t CHRONO_MIN_SECS = -8334601315200;  // -262143-01-01T00:00:00Z
constexpr int64_t CHRONO_MAX_SECS = 8210266876799;   // 262142-12-31T23:59:59Z

}  // namespace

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
rtk::Result<Tracker> Tracker::new_() {
  return Tracker{RTK_TRY(open_and_prepare(dbl::MigrationMode::GatedByVersion)),
                 configured_history_days()};
}

#ifdef RTK_TEST
/// Create an isolated in-memory tracker for tests.
///
/// Runs the same `run_schema_migrations` the real on-disk path uses, in
/// `Always` mode, rather than hand-duplicating the DDL — a second
/// copy would silently drift from the real schema the next time a
/// `SchemaVersion` is added.
rtk::Result<Tracker> Tracker::new_in_memory() {
  dbl::Connection conn =
      RTK_TRY(dbl::Connection::open_in_memory().context("Failed to open in-memory DB"));
  RTK_TRY_VOID(detail::run_schema_migrations(conn, dbl::MigrationMode::Always));
  return Tracker{detail::Db{std::move(conn), std::nullopt}, DEFAULT_HISTORY_DAYS};
}
#endif

/// What to tell the user when a migration failed on open.
std::optional<std::string> Tracker::not_upgraded() const {
  // `let why = self.conn.behind.as_ref()?;`
  if (!conn.behind) return std::nullopt;
  return detail::SCHEMA().not_upgraded(*conn.behind);
}

/// Record a command execution with token counts and timing.
///
/// Calculates savings metrics and stores the record in the database.
/// Automatically cleans up records beyond the configured retention after insertion.
rtk::Result<rtk::Unit> Tracker::record(std::string_view original_cmd, std::string_view rtk_cmd,
                                       size_t input_tokens, size_t output_tokens,
                                       uint64_t exec_time_ms) const {
  // Signed, so a command that emitted MORE than the wrapped command records the
  // truth (a negative saving / negative pct) instead of `saturating_sub` clamping
  // to 0 and reporting a fake "0% — did nothing". SQLite INTEGER/REAL both hold
  // negatives. Aggregate readers clamp these to 0 for their unsigned token-count
  // API, but per-command `savings_pct` keeps the honest negative.
  int64_t saved = static_cast<int64_t>(input_tokens) - static_cast<int64_t>(output_tokens);
  double pct = (input_tokens > 0)
                   ? (static_cast<double>(saved) / static_cast<double>(input_tokens)) * 100.0
                   : 0.0;

  std::string project_path = detail::current_project_path_string();  // added: record cwd

  rtk::Result<size_t> inserted =
      conn.execute(
          R"SQL(INSERT INTO commands (timestamp, original_cmd, rtk_cmd, project_path, input_tokens, output_tokens, saved_tokens, savings_pct, exec_time_ms, invocation_id)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10))SQL",
          dbl::params(rtk::chrono::DateTime::now_utc().to_rfc3339(), original_cmd, rtk_cmd,
                      project_path,  // added
                      static_cast<int64_t>(input_tokens), static_cast<int64_t>(output_tokens), saved,
                      pct, static_cast<int64_t>(exec_time_ms),
                      rtk::core::invocation::current()));
  if (inserted.is_err()) {
    warn_if_missing_table("record", inserted.error());
    return rtk::Err(std::move(inserted).error());
  }

  return cleanup_old();
}

rtk::Result<rtk::Unit> Tracker::cleanup_old() const {
  rtk::chrono::DateTime now = rtk::chrono::DateTime::now_utc();
  int64_t cutoff_secs = now.timestamp() - history_days * 86400;
  // `checked_sub_signed(chrono::Duration::days(..))` is `None` once the result
  // leaves `NaiveDate`'s year range; `return Ok(())` then keeps everything.
  if (cutoff_secs < CHRONO_MIN_SECS || cutoff_secs > CHRONO_MAX_SECS) return rtk::Ok();
  // `checked_sub_signed` keeps `now`'s nanosecond field, as chrono's does.
  rtk::chrono::DateTime cutoff =
      rtk::chrono::DateTime::from_timestamp(cutoff_secs, now.nanosecond()).to_utc();
  // `cutoff.format("%Y-%m-%d").to_string()`.
  std::string cutoff_day = cutoff.date_string();
  std::string cutoff_rfc = cutoff.to_rfc3339();
  RTK_TRY_VOID(conn.execute(R"SQL(DELETE FROM commands WHERE timestamp < ?1)SQL",
                            dbl::params(cutoff_rfc)));
  RTK_TRY_VOID(conn.execute(R"SQL(DELETE FROM recall_events WHERE timestamp < ?1)SQL",
                            dbl::params(cutoff_rfc)));
  RTK_TRY_VOID(conn.execute(R"SQL(DELETE FROM parse_failures WHERE timestamp < ?1)SQL",
                            dbl::params(cutoff_rfc)));
  RTK_TRY_VOID(conn.execute(R"SQL(DELETE FROM hook_decisions WHERE timestamp < ?1)SQL",
                            dbl::params(cutoff_rfc)));
  RTK_TRY_VOID(conn.execute(R"SQL(DELETE FROM engine_attribution WHERE day < ?1)SQL",
                            dbl::params(cutoff_day)));
  return rtk::Ok();
}

/// Delete all tracked data (commands + parse_failures + hook_decisions), resetting all stats to zero.
rtk::Result<rtk::Unit> Tracker::reset_all() const {
  // A reset needs every table, so the migration gets another chance. A step that
  // still fails stops the reset only if it left a table out, and that error says
  // why.
  if (conn.behind.has_value()) {
    (void)detail::run_schema_migrations(conn.conn, dbl::MigrationMode::Always);
  }
  RTK_TRY_VOID(conn
                   .execute_batch(
                       R"SQL(BEGIN;
                 DELETE FROM commands;
                 DELETE FROM parse_failures;
                 DELETE FROM hook_decisions;
                 DELETE FROM recall_events;
                 DELETE FROM engine_attribution;
                 DELETE FROM classifier_cache;
                 COMMIT;)SQL")
                   .context("Failed to reset tracking database"));
  return rtk::Ok();
}

/// Record each recall emission, including empty matches, partial writes and
/// repeated reads. Legacy hash lookups have no source ownership.
rtk::Result<rtk::Unit> Tracker::record_recall_event(
    size_t emitted_bytes, std::optional<std::string_view> source_invocation_id,
    std::optional<std::string_view> source_capture_id) const {
  std::optional<std::string> event_id = rtk::core::invocation::new_id();
  if (!event_id) {
    return rtk::Ok();
  }
  RTK_TRY_VOID(conn
                   .execute(
                       R"SQL(INSERT INTO recall_events
             (event_id, timestamp, project_path, invoking_id, source_invocation_id,
              source_capture_id, emitted_bytes, output_tokens)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8))SQL",
                       dbl::params(*event_id, rtk::chrono::DateTime::now_utc().to_rfc3339(),
                                   detail::current_project_path_string(),
                                   rtk::core::invocation::current(), source_invocation_id,
                                   source_capture_id, static_cast<int64_t>(emitted_bytes),
                                   static_cast<int64_t>(rtk::text::estimate_tokens_from_len(emitted_bytes))))
                   .context("record recall output event"));
  return cleanup_old();
}

rtk::Result<OutputAccounting> Tracker::output_accounting(
    std::optional<std::string_view> project) const {
  auto [exact, prefix] = detail::project_filter_params(project);
  std::tuple<int64_t, int64_t, int64_t, int64_t> counters =
      RTK_TRY(conn.query_row(
          R"SQL(SELECT COALESCE(SUM(input_tokens) FILTER (WHERE input_tokens BETWEEN 0 AND ?3), 0),
                    COALESCE(SUM(output_tokens) FILTER (WHERE input_tokens BETWEEN 0 AND ?3), 0),
                    COALESCE(SUM(invocation_id IS NULL) FILTER (WHERE input_tokens BETWEEN 0 AND ?3), 0),
                    COALESCE(SUM(input_tokens NOT BETWEEN 0 AND ?3), 0)
             FROM commands WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2))SQL",
          dbl::params(exact, prefix, static_cast<int64_t>(HEADLINE_INPUT_CAP_TOKENS)),
          [](const dbl::Row& row) -> rtk::Result<std::tuple<int64_t, int64_t, int64_t, int64_t>> {
            return std::make_tuple(RTK_TRY(row.get<int64_t>(0)), RTK_TRY(row.get<int64_t>(1)),
                                   RTK_TRY(row.get<int64_t>(2)), RTK_TRY(row.get<int64_t>(3)));
          }));
  auto [input, output, unknown, oversized] = counters;
  std::tuple<int64_t, int64_t, int64_t> recall = RTK_TRY(conn.query_row(
      R"SQL(SELECT COALESCE(SUM(output_tokens), 0), COUNT(*),
                    COALESCE(SUM(source_invocation_id IS NULL), 0) FROM recall_events
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2))SQL",
      dbl::params(exact, prefix),
      [](const dbl::Row& row) -> rtk::Result<std::tuple<int64_t, int64_t, int64_t>> {
        return std::make_tuple(RTK_TRY(row.get<int64_t>(0)), RTK_TRY(row.get<int64_t>(1)),
                               RTK_TRY(row.get<int64_t>(2)));
      }));
  auto [retrieved, events, unattributed] = recall;
  return OutputAccounting{
      "headline-eligible initial commands and all observed recall outputs are separate cohorts by event date and project",
      history_days,
      false,
      input,
      output,
      retrieved,
      oversized,
      events,
      unattributed,
      unknown,
  };
}

rtk::Result<std::vector<InvocationRecord>> Tracker::invocation_history(
    size_t limit, std::optional<std::string_view> project) const {
  auto [exact, prefix] = detail::project_filter_params(project);
  dbl::Statement stmt = RTK_TRY(conn.prepare(
      R"SQL(SELECT c.id, c.timestamp, c.invocation_id, c.rtk_cmd, c.input_tokens, c.output_tokens, c.saved_tokens
             FROM commands c
             WHERE (?1 IS NULL OR c.project_path = ?1 OR c.project_path GLOB ?2)
             ORDER BY c.timestamp DESC, c.id DESC LIMIT ?3)SQL"));
  std::vector<InvocationRecord> rows = RTK_TRY(stmt.query_map(
      dbl::params(exact, prefix, static_cast<int64_t>(std::min<size_t>(limit, 1000))),
      [](const dbl::Row& r) -> rtk::Result<InvocationRecord> {
        return InvocationRecord{
            RTK_TRY(r.get<int64_t>(0)),
            RTK_TRY(r.get<std::string>(1)),
            RTK_TRY(r.get<std::optional<std::string>>(2)),
            RTK_TRY(r.get<std::string>(3)),
            RTK_TRY(r.get<int64_t>(4)),
            RTK_TRY(r.get<int64_t>(5)),
            RTK_TRY(r.get<int64_t>(6)),
        };
      }));
  return rows;
}

rtk::Result<std::vector<RecallEventRecord>> Tracker::recall_event_history(
    size_t limit, std::optional<std::string_view> project) const {
  auto [exact, prefix] = detail::project_filter_params(project);
  dbl::Statement stmt = RTK_TRY(conn.prepare(
      R"SQL(SELECT event_id, timestamp, invoking_id, source_invocation_id, source_capture_id,
                    emitted_bytes, output_tokens FROM recall_events
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2)
             ORDER BY timestamp DESC, rowid DESC LIMIT ?3)SQL"));
  std::vector<RecallEventRecord> rows = RTK_TRY(stmt.query_map(
      dbl::params(exact, prefix, static_cast<int64_t>(std::min<size_t>(limit, 1000))),
      [](const dbl::Row& r) -> rtk::Result<RecallEventRecord> {
        return RecallEventRecord{
            RTK_TRY(r.get<std::string>(0)),
            RTK_TRY(r.get<std::string>(1)),
            RTK_TRY(r.get<std::optional<std::string>>(2)),
            RTK_TRY(r.get<std::optional<std::string>>(3)),
            RTK_TRY(r.get<std::optional<std::string>>(4)),
            RTK_TRY(r.get<int64_t>(5)),
            RTK_TRY(r.get<int64_t>(6)),
        };
      }));
  return rows;
}

/// Record a parse failure for analytics.
///
/// Captures the current working directory in `project_path`, the same way
/// [`record`](Self::record) does, so failures and successes can be compared
/// within one project.
rtk::Result<rtk::Unit> Tracker::record_parse_failure(std::string_view raw_command,
                                                     std::string_view error_message,
                                                     bool fallback_succeeded) const {
  std::string here = detail::current_project_path_string();
  return record_parse_failure_in(here, raw_command, error_message, fallback_succeeded);
}

/// [`record_parse_failure`](Self::record_parse_failure) for an explicit project.
rtk::Result<rtk::Unit> Tracker::record_parse_failure_in(std::string_view project_path,
                                                        std::string_view raw_command,
                                                        std::string_view error_message,
                                                        bool fallback_succeeded) const {
  rtk::Result<size_t> inserted =
      conn.execute(
          R"SQL(INSERT INTO parse_failures (timestamp, raw_command, error_message, fallback_succeeded, project_path)
             VALUES (?1, ?2, ?3, ?4, ?5))SQL",
          dbl::params(rtk::chrono::DateTime::now_utc().to_rfc3339(), raw_command, error_message,
                      static_cast<int32_t>(fallback_succeeded ? 1 : 0), project_path));
  if (inserted.is_err()) {
    warn_if_missing_table("record_parse_failure", inserted.error());
    return rtk::Err(std::move(inserted).error());
  }
  return cleanup_old();
}

/// Get parse failure summary filtered by project path.
///
/// When `project_path` is `Some`, matches the exact working directory or any
/// subdirectory — the same scoping rule the `commands` queries use.
rtk::Result<ParseFailureSummary> Tracker::get_parse_failure_summary_filtered(
    std::optional<std::string_view> project_path) const {
  auto [project_exact, project_glob] = detail::project_filter_params(project_path);
  int64_t total = RTK_TRY(conn.query_row(
      R"SQL(SELECT COUNT(*) FROM parse_failures
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2))SQL",
      dbl::params(project_exact, project_glob),
      [](const dbl::Row& row) -> rtk::Result<int64_t> { return row.get<int64_t>(0); }));

  int64_t succeeded = RTK_TRY(conn.query_row(
      R"SQL(SELECT COUNT(*) FROM parse_failures
             WHERE fallback_succeeded = 1
               AND (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2))SQL",
      dbl::params(project_exact, project_glob),
      [](const dbl::Row& row) -> rtk::Result<int64_t> { return row.get<int64_t>(0); }));

  double recovery_rate =
      (total > 0) ? (static_cast<double>(succeeded) / static_cast<double>(total)) * 100.0 : 0.0;

  // Top commands by frequency
  dbl::Statement stmt = RTK_TRY(conn.prepare(
      R"SQL(SELECT raw_command, COUNT(*) as cnt
             FROM parse_failures
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2)
             GROUP BY raw_command
             ORDER BY cnt DESC
             LIMIT 10)SQL"));
  std::vector<std::tuple<std::string, size_t>> top_commands = RTK_TRY(stmt.query_map(
      dbl::params(project_exact, project_glob),
      [](const dbl::Row& row) -> rtk::Result<std::tuple<std::string, size_t>> {
        return std::make_tuple(RTK_TRY(row.get<std::string>(0)),
                               static_cast<size_t>(RTK_TRY(row.get<int64_t>(1))));
      }));

  // Recent 10
  dbl::Statement recent_stmt = RTK_TRY(conn.prepare(
      R"SQL(SELECT timestamp, raw_command, error_message, fallback_succeeded, project_path
             FROM parse_failures
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2)
             ORDER BY timestamp DESC
             LIMIT 10)SQL"));
  std::vector<ParseFailureRecord> recent = RTK_TRY(recent_stmt.query_map(
      dbl::params(project_exact, project_glob),
      [](const dbl::Row& row) -> rtk::Result<ParseFailureRecord> {
        return ParseFailureRecord{
            RTK_TRY(row.get<std::string>(0)),
            RTK_TRY(row.get<std::string>(1)),
            RTK_TRY(row.get<std::string>(2)),
            RTK_TRY(row.get<int32_t>(3)) != 0,
            // Pre-migration rows and standalone invocations carry ''
            RTK_TRY(row.get<std::optional<std::string>>(4)).value_or(std::string()),
        };
      }));

  return ParseFailureSummary{static_cast<size_t>(total), recovery_rate, top_commands, recent};
}

/// Get overall summary statistics across all recorded commands.
///
/// Returns aggregated metrics including:
/// - Total commands, tokens (input/output/saved)
/// - Average savings percentage and execution time
/// - Top 10 commands by tokens saved
/// - Last 30 days of activity
rtk::Result<GainSummary> Tracker::get_summary() const {
  return get_summary_filtered(std::nullopt);  // delegate to filtered variant
}

/// Get summary statistics filtered by project path. // added
///
/// When `project_path` is `Some`, matches the exact working directory
/// or any subdirectory (prefix match with path separator).
rtk::Result<GainSummary> Tracker::get_summary_filtered(
    std::optional<std::string_view> project_path) const {
  auto [project_exact, project_glob] = detail::project_filter_params(project_path);  // added
  size_t total_commands = 0;
  size_t total_input = 0;
  size_t total_output = 0;
  size_t total_saved = 0;
  uint64_t total_time_ms = 0;
  size_t oversized_excluded = 0;
  size_t timed_commands = 0;

  dbl::Statement stmt = RTK_TRY(conn.prepare(
      R"SQL(SELECT rtk_cmd, input_tokens, output_tokens, saved_tokens, exec_time_ms
             FROM commands
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2))SQL"));  // added: project filter

  std::vector<std::tuple<std::string, size_t, size_t, size_t, uint64_t>> rows =
      RTK_TRY(stmt.query_map(
          // added: params
          dbl::params(project_exact, project_glob),
          [](const dbl::Row& row) -> rtk::Result<std::tuple<std::string, size_t, size_t, size_t, uint64_t>> {
            return std::make_tuple(
                RTK_TRY(row.get<std::string>(0)),
                static_cast<size_t>(RTK_TRY(row.get<int64_t>(1))),
                static_cast<size_t>(RTK_TRY(row.get<int64_t>(2))),
                // saved_tokens may be negative (a command that worsened output); clamp
                // to 0 for the unsigned aggregate so it never wraps to a huge usize.
                static_cast<size_t>(std::max<int64_t>(RTK_TRY(row.get<int64_t>(3)), 0)),
                static_cast<uint64_t>(RTK_TRY(row.get<int64_t>(4))));
          }));

  for (auto& row : rows) {
    auto [rtk_cmd, input, output, saved, time_ms] = row;
    if (input > HEADLINE_INPUT_CAP_TOKENS) {
      oversized_excluded += 1;
      continue;
    }
    total_commands += 1;
    total_input += input;
    total_output += output;
    total_saved += saved;
    if (is_timed_command(rtk_cmd)) {
      total_time_ms += time_ms;
      timed_commands += 1;
    }
  }

  double avg_savings_pct = (total_input > 0)
                               ? (static_cast<double>(total_saved) /
                                  static_cast<double>(total_input)) *
                                     100.0
                               : 0.0;

  uint64_t avg_time_ms = average_time_ms(total_time_ms, timed_commands);

  std::vector<CommandStats> by_command =
      RTK_TRY(get_by_command(project_path));  // added: pass project filter
  std::vector<std::tuple<std::string, size_t>> by_day =
      RTK_TRY(get_by_day(project_path));  // added: pass project filter

  return GainSummary{
      total_commands, total_input,       total_output, total_saved,       avg_savings_pct,
      total_time_ms,  avg_time_ms,       by_command,   by_day,            oversized_excluded,
  };
}

rtk::Result<std::vector<CommandStats>> Tracker::get_by_command(
    std::optional<std::string_view> project_path) const {  // added
  auto [project_exact, project_glob] = detail::project_filter_params(project_path);  // added
  std::string timing = detail::timing_sql("rtk_cmd");
  dbl::Statement stmt = RTK_TRY(conn.prepare(fmt::format(
      // added: project filter in WHERE
      R"SQL(SELECT rtk_cmd, COUNT(*), SUM(saved_tokens),
                    CASE WHEN SUM(input_tokens) > 0 THEN SUM(saved_tokens) * 100.0 / SUM(input_tokens) ELSE 0.0 END,
                    COALESCE(AVG(CASE WHEN {} = 1 THEN exec_time_ms END), 0.0)
             FROM commands
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2)
             GROUP BY rtk_cmd
             ORDER BY SUM(saved_tokens) DESC
             LIMIT 10)SQL",
      timing)));

  std::vector<CommandStats> rows = RTK_TRY(stmt.query_map(
      // added: params
      dbl::params(project_exact, project_glob),
      [](const dbl::Row& row) -> rtk::Result<CommandStats> {
        return CommandStats{
            RTK_TRY(row.get<std::string>(0)),
            static_cast<size_t>(RTK_TRY(row.get<int64_t>(1))),
            // SUM(saved_tokens): clamp a net-negative group to 0 (unsigned field).
            static_cast<size_t>(std::max<int64_t>(RTK_TRY(row.get<int64_t>(2)), 0)),
            RTK_TRY(row.get<double>(3)),
            static_cast<uint64_t>(RTK_TRY(row.get<double>(4))),
        };
      }));

  return rows;
}

rtk::Result<std::vector<std::tuple<std::string, size_t>>> Tracker::get_by_day(
    std::optional<std::string_view> project_path) const {  // added
  auto [project_exact, project_glob] = detail::project_filter_params(project_path);  // added
  dbl::Statement stmt = RTK_TRY(conn.prepare(
      R"SQL(SELECT DATE(timestamp), SUM(saved_tokens)
             FROM commands
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2)
             GROUP BY DATE(timestamp)
             ORDER BY DATE(timestamp) DESC
             LIMIT 30)SQL"));  // added: project filter in WHERE

  std::vector<std::tuple<std::string, size_t>> rows = RTK_TRY(stmt.query_map(
      // added: params
      dbl::params(project_exact, project_glob),
      // SUM(saved_tokens) per day: clamp a net-negative day to 0 (unsigned field).
      [](const dbl::Row& row) -> rtk::Result<std::tuple<std::string, size_t>> {
        return std::make_tuple(RTK_TRY(row.get<std::string>(0)),
                               static_cast<size_t>(std::max<int64_t>(RTK_TRY(row.get<int64_t>(1)), 0)));
      }));

  std::reverse(rows.begin(), rows.end());
  return rows;
}

/// Get daily statistics filtered by project path. // added
rtk::Result<std::vector<DayStats>> Tracker::get_all_days_filtered(
    std::optional<std::string_view> project_path) const {
  auto [project_exact, project_glob] = detail::project_filter_params(project_path);  // added
  std::string timing = detail::timing_sql("rtk_cmd");
  dbl::Statement stmt = RTK_TRY(conn.prepare(fmt::format(
      // added: project filter
      R"SQL(SELECT
                DATE(timestamp) as date,
                COUNT(*) as commands,
                SUM(input_tokens) as input,
                SUM(output_tokens) as output,
                SUM(saved_tokens) as saved,
                SUM(CASE WHEN {} = 1 THEN exec_time_ms ELSE 0 END) as total_time,
                SUM(CASE WHEN {} = 1 THEN 1 ELSE 0 END) as timed_commands
             FROM commands
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2)
               AND input_tokens <= ?3
             GROUP BY DATE(timestamp)
             ORDER BY DATE(timestamp) DESC)SQL",
      timing, timing)));

  std::vector<DayStats> rows = RTK_TRY(stmt.query_map(
      // added: params
      dbl::params(project_exact, project_glob,
                  static_cast<int64_t>(HEADLINE_INPUT_CAP_TOKENS)),
      [](const dbl::Row& row) -> rtk::Result<DayStats> {
        size_t input = static_cast<size_t>(RTK_TRY(row.get<int64_t>(2)));
        size_t saved = static_cast<size_t>(
            std::max<int64_t>(RTK_TRY(row.get<int64_t>(4)), 0));  // clamp net-negative group
        size_t commands = static_cast<size_t>(RTK_TRY(row.get<int64_t>(1)));
        uint64_t total_time = static_cast<uint64_t>(RTK_TRY(row.get<int64_t>(5)));
        size_t timed_commands = static_cast<size_t>(RTK_TRY(row.get<int64_t>(6)));
        double savings_pct = (input > 0) ? (static_cast<double>(saved) / static_cast<double>(input)) * 100.0
                                         : 0.0;

        return DayStats{
            RTK_TRY(row.get<std::string>(0)),
            commands,
            input,
            static_cast<size_t>(RTK_TRY(row.get<int64_t>(3))),
            saved,
            savings_pct,
            total_time,
            average_time_ms(total_time, timed_commands),
            timed_commands,
        };
      }));

  std::reverse(rows.begin(), rows.end());
  return rows;
}

/// Get weekly statistics filtered by project path. // added
rtk::Result<std::vector<WeekStats>> Tracker::get_by_week_filtered(
    std::optional<std::string_view> project_path) const {
  auto [project_exact, project_glob] = detail::project_filter_params(project_path);  // added
  std::string timing = detail::timing_sql("rtk_cmd");
  dbl::Statement stmt = RTK_TRY(conn.prepare(fmt::format(
      // added: project filter
      R"SQL(SELECT
                DATE(timestamp, 'weekday 0', '-6 days') as week_start,
                DATE(timestamp, 'weekday 0') as week_end,
                COUNT(*) as commands,
                SUM(input_tokens) as input,
                SUM(output_tokens) as output,
                SUM(saved_tokens) as saved,
                SUM(CASE WHEN {} = 1 THEN exec_time_ms ELSE 0 END) as total_time,
                SUM(CASE WHEN {} = 1 THEN 1 ELSE 0 END) as timed_commands
             FROM commands
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2)
               AND input_tokens <= ?3
             GROUP BY week_start
             ORDER BY week_start DESC)SQL",
      timing, timing)));

  std::vector<WeekStats> rows = RTK_TRY(stmt.query_map(
      // added: params
      dbl::params(project_exact, project_glob,
                  static_cast<int64_t>(HEADLINE_INPUT_CAP_TOKENS)),
      [](const dbl::Row& row) -> rtk::Result<WeekStats> {
        size_t input = static_cast<size_t>(RTK_TRY(row.get<int64_t>(3)));
        size_t saved = static_cast<size_t>(
            std::max<int64_t>(RTK_TRY(row.get<int64_t>(5)), 0));  // clamp net-negative group
        size_t commands = static_cast<size_t>(RTK_TRY(row.get<int64_t>(2)));
        uint64_t total_time = static_cast<uint64_t>(RTK_TRY(row.get<int64_t>(6)));
        size_t timed_commands = static_cast<size_t>(RTK_TRY(row.get<int64_t>(7)));
        double savings_pct = (input > 0) ? (static_cast<double>(saved) / static_cast<double>(input)) * 100.0
                                         : 0.0;

        return WeekStats{
            RTK_TRY(row.get<std::string>(0)),
            RTK_TRY(row.get<std::string>(1)),
            commands,
            input,
            static_cast<size_t>(RTK_TRY(row.get<int64_t>(4))),
            saved,
            savings_pct,
            total_time,
            average_time_ms(total_time, timed_commands),
            timed_commands,
        };
      }));

  std::reverse(rows.begin(), rows.end());
  return rows;
}

/// Get monthly statistics filtered by project path. // added
rtk::Result<std::vector<MonthStats>> Tracker::get_by_month_filtered(
    std::optional<std::string_view> project_path) const {
  auto [project_exact, project_glob] = detail::project_filter_params(project_path);  // added
  std::string timing = detail::timing_sql("rtk_cmd");
  dbl::Statement stmt = RTK_TRY(conn.prepare(fmt::format(
      // added: project filter
      R"SQL(SELECT
                strftime('%Y-%m', timestamp) as month,
                COUNT(*) as commands,
                SUM(input_tokens) as input,
                SUM(output_tokens) as output,
                SUM(saved_tokens) as saved,
                SUM(CASE WHEN {} = 1 THEN exec_time_ms ELSE 0 END) as total_time,
                SUM(CASE WHEN {} = 1 THEN 1 ELSE 0 END) as timed_commands
             FROM commands
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2)
               AND input_tokens <= ?3
             GROUP BY month
             ORDER BY month DESC)SQL",
      timing, timing)));

  std::vector<MonthStats> rows = RTK_TRY(stmt.query_map(
      // added: params
      dbl::params(project_exact, project_glob,
                  static_cast<int64_t>(HEADLINE_INPUT_CAP_TOKENS)),
      [](const dbl::Row& row) -> rtk::Result<MonthStats> {
        size_t input = static_cast<size_t>(RTK_TRY(row.get<int64_t>(2)));
        size_t saved = static_cast<size_t>(
            std::max<int64_t>(RTK_TRY(row.get<int64_t>(4)), 0));  // clamp net-negative group
        size_t commands = static_cast<size_t>(RTK_TRY(row.get<int64_t>(1)));
        uint64_t total_time = static_cast<uint64_t>(RTK_TRY(row.get<int64_t>(5)));
        size_t timed_commands = static_cast<size_t>(RTK_TRY(row.get<int64_t>(6)));
        double savings_pct = (input > 0) ? (static_cast<double>(saved) / static_cast<double>(input)) * 100.0
                                         : 0.0;

        return MonthStats{
            RTK_TRY(row.get<std::string>(0)),
            commands,
            input,
            static_cast<size_t>(RTK_TRY(row.get<int64_t>(3))),
            saved,
            savings_pct,
            total_time,
            average_time_ms(total_time, timed_commands),
            timed_commands,
        };
      }));

  std::reverse(rows.begin(), rows.end());
  return rows;
}

/// Get recent command history.
///
/// Returns up to `limit` most recent command records, ordered by timestamp (newest first).
rtk::Result<std::vector<CommandRecord>> Tracker::get_recent(size_t limit) const {
  return get_recent_filtered(limit, std::nullopt);  // delegate to filtered variant
}

/// Get recent command history filtered by project path. // added
rtk::Result<std::vector<CommandRecord>> Tracker::get_recent_filtered(
    size_t limit, std::optional<std::string_view> project_path) const {
  auto [project_exact, project_glob] = detail::project_filter_params(project_path);  // added
  dbl::Statement stmt = RTK_TRY(conn.prepare(
      R"SQL(SELECT timestamp, rtk_cmd, saved_tokens, savings_pct
             FROM commands
             WHERE (?1 IS NULL OR project_path = ?1 OR project_path GLOB ?2)
             ORDER BY timestamp DESC
             LIMIT ?3)SQL"));  // added: project filter

  std::vector<CommandRecord> rows = RTK_TRY(stmt.query_map(
      // added: project params
      dbl::params(project_exact, project_glob, static_cast<int64_t>(limit)),
      [](const dbl::Row& row) -> rtk::Result<CommandRecord> {
        std::optional<rtk::chrono::DateTime> parsed =
            rtk::chrono::DateTime::parse_from_rfc3339(
                RTK_TRY(row.get<std::string>(0)));
        return CommandRecord{
            parsed ? parsed->to_utc() : rtk::chrono::DateTime::now_utc(),
            RTK_TRY(row.get<std::string>(1)),
            static_cast<size_t>(std::max<int64_t>(RTK_TRY(row.get<int64_t>(2)), 0)),  // clamp negative
            RTK_TRY(row.get<double>(3)),
        };
      }));

  return rows;
}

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
rtk::Result<rtk::PathBuf> get_db_path() {
  // Priority 1: Environment variable RTK_DB_PATH
  if (std::optional<std::string> custom_path = rtk::core::user_env::var("RTK_DB_PATH")) {
    return rtk::PathBuf(*custom_path);
  }

  // Priority 2: Configuration file, through `config::cached_config` rather
  // than a fresh `Config::load()`. This runs inside `Tracker::new()`, which
  // `log_hook_decision` calls on every PreToolUse hook invocation after
  // `hook_rewrite_params()` has already read the config, so without the
  // cache each Bash tool call would read and parse it twice. (A test build
  // loads afresh every time; see `cached_config`.)
  if (std::optional<rtk::PathBuf> db_path = rtk::core::config::cached_config()->tracking.database_path) {
    return *db_path;
  }

  // Priority 3: Default platform-specific location
  return rtk::core::user_dirs::data_under(".").join(std::string(HISTORY_DB));
}

/// Record a parse failure without ever crashing.
/// Silently ignores all errors — used in the fallback path.
void record_parse_failure_silent(std::string_view raw_command, std::string_view error_message,
                                 bool succeeded) {
  rtk::Result<Tracker> tracker = Tracker::new_();
  if (tracker.is_ok()) {
    (void)tracker.value().record_parse_failure(raw_command, error_message, succeeded);
  }
}

// `pub use rtk_text::{estimate_tokens, estimate_tokens_from_len};` — the using
// declarations are in the header.

/// Start timing a command execution.
///
/// Creates a new timer that starts measuring elapsed time immediately.
/// Call [`track`](Self::track) or [`track_passthrough`](Self::track_passthrough)
/// when the command completes.
TimedExecution TimedExecution::start() {
  return TimedExecution{rtk::Instant::now()};
}

/// Track the command with elapsed time and token counts.
///
/// Records the command execution with:
/// - Elapsed time since [`start`](Self::start)
/// - Token counts estimated from input/output strings
/// - Calculated savings metrics
void TimedExecution::track(std::string_view original_cmd, std::string_view rtk_cmd,
                           std::string_view input, std::string_view output) const {
  uint64_t elapsed_ms = static_cast<uint64_t>(start_.elapsed().as_millis());
  size_t input_tokens = rtk::text::estimate_tokens(input);
  size_t output_tokens = rtk::text::estimate_tokens(output);

  rtk::Result<Tracker> tracker = Tracker::new_();
  if (tracker.is_ok()) {
    (void)tracker.value().record(original_cmd, rtk_cmd, input_tokens, output_tokens, elapsed_ms);
  }
}

/// Like [`track`](Self::track), but the input size is supplied as a raw byte
/// count instead of a `&str`. For callers whose captured input is non-UTF-8
/// bytes (e.g. a Latin-1 blob): measuring the decoded string would count the
/// transcoded (inflated) length rather than what the wrapped command emitted,
/// overstating the reduction.
void TimedExecution::track_bytes(std::string_view original_cmd, std::string_view rtk_cmd,
                                 size_t input_len, std::string_view output) const {
  uint64_t elapsed_ms = static_cast<uint64_t>(start_.elapsed().as_millis());
  size_t input_tokens = rtk::text::estimate_tokens_from_len(input_len);
  size_t output_tokens = rtk::text::estimate_tokens(output);

  rtk::Result<Tracker> tracker = Tracker::new_();
  if (tracker.is_ok()) {
    (void)tracker.value().record(original_cmd, rtk_cmd, input_tokens, output_tokens, elapsed_ms);
  }
}

/// Normalize older passthrough callers that supplied an ordinary `rtk` label.
/// Keep canonical and fallback labels intact so their command identity remains readable.
namespace {

std::string normalize_passthrough_label(std::string_view rtk_cmd) {
  if (rtk_cmd == "rtk:passthrough" || rtk::str::starts_with(rtk_cmd, "rtk:passthrough ") ||
      rtk::str::starts_with(rtk_cmd, "rtk fallback:")) {
    return std::string(rtk_cmd);
  }
  if (std::optional<std::string_view> command = rtk::str::strip_prefix(rtk_cmd, "rtk ")) {
    return passthrough_label(*command);
  }
  return std::string(rtk_cmd);
}

}  // namespace

/// Track passthrough commands (timing-only, no token counting).
///
/// For commands that stream output or run interactively where output
/// cannot be captured. Records execution time but sets tokens to 0
/// (does not dilute savings statistics). Its canonical stored label keeps
/// the row out of the `rtk gain` exec-time aggregates, since its duration
/// is the wrapped process's lifetime, not filtering work.
void TimedExecution::track_passthrough(std::string_view original_cmd,
                                       std::string_view rtk_cmd) const {
  uint64_t elapsed_ms = static_cast<uint64_t>(start_.elapsed().as_millis());
  // input_tokens=0, output_tokens=0 won't dilute savings statistics
  rtk::Result<Tracker> tracker = Tracker::new_();
  if (tracker.is_ok()) {
    std::string label = normalize_passthrough_label(rtk_cmd);
    (void)tracker.value().record(original_cmd, label, 0, 0, elapsed_ms);
  }
}

/// The rtk_cmd for a run RTK passed through unfiltered: the command as tracked,
/// behind an `rtk:passthrough` prefix in place of `rtk`, so the row still reads
/// back as the words that ran.
std::string passthrough_label(std::string_view command) {
  return fmt::format("rtk:passthrough {}", command);
}

/// Format OsString args for tracking display.
///
/// Converts each argument to UTF-8 (lossy) and joins them the way
/// [`display_args`](crate::core::shell::display_args) does, so a word with a
/// blank or a shell character reads back as one word.
std::string args_display(const std::vector<std::string>& args) {
  std::vector<std::string> words;
  words.reserve(args.size());
  for (const std::string& a : args) words.push_back(rtk::str::from_utf8_lossy(a));
  return rtk::core::shell::display_args(words);
}

// ── Serialize impls ──
//
// serde's `#[derive(Serialize)]`, emitting the fields in declaration order with
// `#[serde(skip)]` honoured.

rtk::json::Value InvocationRecord::to_json() const {
  rtk::json::Value value = rtk::json::Value::object();
  value["id"] = id;
  value["timestamp"] = timestamp;
  value["invocation_id"] = invocation_id ? rtk::json::Value(*invocation_id) : rtk::json::Value();
  value["rtk_cmd"] = rtk_cmd;
  value["input_tokens"] = input_tokens;
  value["output_tokens"] = output_tokens;
  value["saved_tokens"] = saved_tokens;
  return value;
}

rtk::json::Value RecallEventRecord::to_json() const {
  rtk::json::Value value = rtk::json::Value::object();
  value["event_id"] = event_id;
  value["timestamp"] = timestamp;
  value["invoking_id"] = invoking_id ? rtk::json::Value(*invoking_id) : rtk::json::Value();
  value["source_invocation_id"] =
      source_invocation_id ? rtk::json::Value(*source_invocation_id) : rtk::json::Value();
  value["source_capture_id"] =
      source_capture_id ? rtk::json::Value(*source_capture_id) : rtk::json::Value();
  value["emitted_bytes"] = emitted_bytes;
  value["output_tokens"] = output_tokens;
  return value;
}

rtk::json::Value OutputAccounting::to_json() const {
  rtk::json::Value value = rtk::json::Value::object();
  value["scope"] = std::string(scope);
  value["retention_days"] = retention_days;
  value["measurement_complete"] = measurement_complete;
  value["initial_input_tokens"] = initial_input_tokens;
  value["initial_output_tokens"] = initial_output_tokens;
  value["retrieved_output_tokens"] = retrieved_output_tokens;
  value["initial_oversized_excluded"] = initial_oversized_excluded;
  value["recall_events"] = recall_events;
  value["unattributed_recall_events"] = unattributed_recall_events;
  value["commands_without_invocation_id"] = commands_without_invocation_id;
  return value;
}

rtk::json::Value DayStats::to_json() const {
  rtk::json::Value value = rtk::json::Value::object();
  value["date"] = date;
  value["commands"] = commands;
  value["input_tokens"] = input_tokens;
  value["output_tokens"] = output_tokens;
  value["saved_tokens"] = saved_tokens;
  value["savings_pct"] = savings_pct;
  value["total_time_ms"] = total_time_ms;
  value["avg_time_ms"] = avg_time_ms;
  return value;
}

rtk::json::Value WeekStats::to_json() const {
  rtk::json::Value value = rtk::json::Value::object();
  value["week_start"] = week_start;
  value["week_end"] = week_end;
  value["commands"] = commands;
  value["input_tokens"] = input_tokens;
  value["output_tokens"] = output_tokens;
  value["saved_tokens"] = saved_tokens;
  value["savings_pct"] = savings_pct;
  value["total_time_ms"] = total_time_ms;
  value["avg_time_ms"] = avg_time_ms;
  return value;
}

rtk::json::Value MonthStats::to_json() const {
  rtk::json::Value value = rtk::json::Value::object();
  value["month"] = month;
  value["commands"] = commands;
  value["input_tokens"] = input_tokens;
  value["output_tokens"] = output_tokens;
  value["saved_tokens"] = saved_tokens;
  value["savings_pct"] = savings_pct;
  value["total_time_ms"] = total_time_ms;
  value["avg_time_ms"] = avg_time_ms;
  return value;
}

}  // namespace rtk::core::tracking
