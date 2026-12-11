// Port of tests/recall_accounting_test.rs.

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <cstdint>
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
#include "core/db.hpp"

#include <fmt/format.h>

namespace {

using rtk::core::db::Connection;
using rtk::core::db::Params;
using rtk::json::Value;

/// `.as_array().expect(msg)`.
const Value::array_t& json_array(const Value& v, const char* msg) {
  const Value::array_t* arr = rtk::json::as_array(v);
  if (arr == nullptr) rtk::panic(msg);
  return *arr;
}

/// `assert_eq!(v, n)` where `v` is a JSON number.
void expect_json_int(const Value& v, int64_t expected, std::string_view what) {
  EXPECT_EQ(rtk::json::as_i64(v), std::optional<int64_t>(expected)) << what;
}

rtk::Command command(const rtk::Path& dir, const rtk::Path& db) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.current_dir(dir.as_str())
      .env("RTK_DB_PATH", db.join(rtk::Path("history.db")).as_str())
      .env("RTK_RECALL_DB", db.join(rtk::Path("recall.db")).as_str())
      .env("CLAUDE_CONFIG_DIR", db.join(rtk::Path("claude")).as_str());
  return cmd;
}

Value exported(const rtk::Path& dir, const rtk::Path& db, const std::vector<std::string>& args) {
  const rtk::Output output = command(dir, db)
                                 .args({"gain", "--format", "json"})
                                 .args(args)
                                 .output()
                                 .expect("gain");
  if (!output.status.success()) {
    rtk::panic(rtk::str::from_utf8_lossy(output.stderr_));
  }
  return rtk::json::from_str(output.stdout_).expect("JSON export");
}

void seed_recall(const rtk::Path& dir) {
  Connection conn = Connection::open(dir.join(rtk::Path("recall.db"))).expect("db");
  conn.execute_batch(
          R"SQL(CREATE TABLE recall (
        hash TEXT PRIMARY KEY, command TEXT NOT NULL, cwd TEXT, exit_code INTEGER,
        created_at INTEGER NOT NULL, total_lines INTEGER NOT NULL, shown_upto INTEGER NOT NULL,
        byte_size INTEGER NOT NULL, truncated INTEGER NOT NULL, codec TEXT NOT NULL,
        blob BLOB NOT NULL, recalled INTEGER NOT NULL DEFAULT 0);)SQL")
      .expect("legacy schema");
  const std::string raw = "first\nsecond\nthird\n";
  conn.execute(
          "INSERT INTO recall VALUES ('abc123','test','',0,0,3,2,19,0,'raw',?1,0)",
          Params{rtk::core::db::Value(std::vector<uint8_t>(raw.begin(), raw.end()))})
      .expect("fixture");
}

TEST(recall_accounting_test, repeated_filtered_reads_count_actual_stdout_and_stay_unattributed) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  seed_recall(dir.path());
  int64_t expected = 0;
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{
           {"recall", "abc123"},
           {"recall", "abc123"},
           {"recall", "abc123", "--lines", "1"},
           {"recall", "abc123", "--full", "--grep", "second"},
           {"recall", "abc123", "--full", "--grep", "absent"},
       }) {
    const rtk::Output output =
        command(dir.path(), dir.path()).args(args).output().expect("recall");
    EXPECT_TRUE(output.status.success());
    expected += static_cast<int64_t>(output.stdout_.size() + 3) / 4;
  }
  const Value export_json = exported(dir.path(), dir.path(), {"--history"});
  const Value& accounting = export_json["output_accounting"];
  expect_json_int(accounting["recall_events"], 5, "recall events");
  expect_json_int(accounting["unattributed_recall_events"], 5, "unattributed recall events");
  expect_json_int(accounting["retrieved_output_tokens"], expected, "retrieved output tokens");
  EXPECT_EQ(rtk::json::as_bool(accounting["measurement_complete"]), std::optional<bool>(false));
  const Value::array_t& rows = json_array(export_json["recall_events"], "events");
  EXPECT_EQ(rows.size(), 5u);
  expect_json_int(rows[0]["emitted_bytes"], 0, "first emitted bytes");
  for (const Value& r : rows) {
    EXPECT_TRUE(rtk::json::is_null(r["source_capture_id"]));
  }
  Connection conn = Connection::open(dir.path().join(rtk::Path("recall.db"))).expect("db");
  const int64_t unique_recalls =
      conn
          .query_row("SELECT recalls FROM recall_stats", Params{},
                     [](const rtk::core::db::Row& r) -> rtk::Result<int64_t> {
                       return r.get<int64_t>(0);
                     })
          .expect("legacy stats");
  EXPECT_EQ(unique_recalls, 1) << "legacy unique-content metric keeps its meaning";
}

TEST(recall_accounting_test, project_export_scopes_commands_and_recalls_by_their_own_directories) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto db = rtk::test::tempdir();
  auto project_a = rtk::test::temp_git_repo();
  auto project_b = rtk::test::temp_git_repo();
  seed_recall(db.path());
  for (const rtk::Path* project : {&project_a.path(), &project_b.path()}) {
    EXPECT_TRUE(command(*project, db.path())
                    .args({"git", "log", "--oneline", "-1"})
                    .output()
                    .expect("command")
                    .status.success());
  }
  for (const auto& [project, count] :
       std::vector<std::pair<rtk::Path, std::string>>{{project_a.path(), "1"}, {project_b.path(), "2"}}) {
    EXPECT_TRUE(command(project, db.path())
                    .args({"recall", "abc123", "--lines", count})
                    .output()
                    .expect("recall")
                    .status.success());
  }
  const Value a = exported(project_a.path(), db.path(), {"--project", "--history"});
  const Value b = exported(project_b.path(), db.path(), {"--project", "--history"});
  const Value all = exported(project_a.path(), db.path(), {"--history"});
  for (const auto& [export_json, bytes] :
       std::vector<std::pair<const Value*, int64_t>>{{&a, 6}, {&b, 13}}) {
    const Value::array_t& commands = json_array((*export_json)["commands"], "commands");
    EXPECT_EQ(commands.size(), 1u);
    EXPECT_TRUE(rtk::json::as_str(commands[0]["invocation_id"]).has_value());
    const Value::array_t& events = json_array((*export_json)["recall_events"], "recall events");
    EXPECT_EQ(events.size(), 1u);
    EXPECT_TRUE(rtk::json::as_str(events[0]["invoking_id"]).has_value());
    expect_json_int(events[0]["emitted_bytes"], bytes, "emitted bytes");
    expect_json_int((*export_json)["output_accounting"]["recall_events"], 1, "recall events");
    expect_json_int((*export_json)["output_accounting"]["retrieved_output_tokens"],
                    (bytes + 3) / 4, "retrieved output tokens");
    EXPECT_EQ((*export_json)["output_accounting"]["initial_input_tokens"],
              (*export_json)["summary"]["total_input"]);
  }
  EXPECT_NE(a["commands"][0]["invocation_id"], b["commands"][0]["invocation_id"]);
  EXPECT_EQ(json_array(all["commands"], "all commands").size(), 2u);
  EXPECT_EQ(json_array(all["recall_events"], "all recall events").size(), 2u);
  EXPECT_EQ(rtk::json::as_i64(all["output_accounting"]["initial_input_tokens"]),
            std::optional<int64_t>(rtk::expect(rtk::json::as_i64(a["summary"]["total_input"]),
                                               "project A input") +
                                   rtk::expect(rtk::json::as_i64(b["summary"]["total_input"]),
                                               "project B input")));
}

TEST(recall_accounting_test, project_export_includes_rows_recorded_in_subdirectories) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto db = rtk::test::tempdir();
  auto project = rtk::test::temp_git_repo();
  const rtk::Path sub = project.path().join(rtk::Path("sub"));
  rtk::fs::create_dir(sub).expect("subdirectory");
  seed_recall(db.path());
  EXPECT_TRUE(command(sub, db.path())
                  .args({"git", "log", "--oneline", "-1"})
                  .output()
                  .expect("command")
                  .status.success());
  EXPECT_TRUE(command(sub, db.path())
                  .args({"recall", "abc123", "--lines", "1"})
                  .output()
                  .expect("recall")
                  .status.success());
  const Value export_json = exported(project.path(), db.path(), {"--project", "--history"});
  EXPECT_EQ(json_array(export_json["commands"], "commands").size(), 1u);
  EXPECT_EQ(json_array(export_json["recall_events"], "recall events").size(), 1u);
  const Value& accounting = export_json["output_accounting"];
  expect_json_int(accounting["recall_events"], 1, "recall events");
  expect_json_int(accounting["retrieved_output_tokens"], 2, "retrieved output tokens");
  expect_json_int(accounting["commands_without_invocation_id"], 0,
                  "rows rtk records itself carry an invocation ID");
  // The project is the only one recorded, so scoping must keep every row.
  const Value unscoped = exported(project.path(), db.path(), {"--history"});
  const int64_t scoped_input =
      rtk::expect(rtk::json::as_i64(accounting["initial_input_tokens"]), "scoped initial input");
  EXPECT_TRUE(scoped_input > 0);
  EXPECT_EQ(std::optional<int64_t>(scoped_input),
            rtk::json::as_i64(unscoped["output_accounting"]["initial_input_tokens"]));
}

TEST(recall_accounting_test, json_history_caps_pages_and_initial_accounting_matches_headline) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const Value plain = exported(dir.path(), dir.path(), {});
  EXPECT_TRUE(rtk::json::get(plain, "output_accounting") == nullptr);
  EXPECT_TRUE(rtk::json::get(plain, "commands") == nullptr);
  EXPECT_TRUE(rtk::json::get(plain, "recall_events") == nullptr);
  Connection conn = Connection::open(dir.path().join(rtk::Path("history.db")))
                        .expect("initialized tracking");
  conn.execute_batch(
          R"SQL(WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i < 101)
         INSERT INTO commands (id, timestamp, original_cmd, rtk_cmd, input_tokens, output_tokens, saved_tokens, savings_pct)
         SELECT i, '2026-11-20', 'cmd', 'rtk cmd', CASE WHEN i=101 THEN 7501 ELSE 7500 END,
                CASE WHEN i=101 THEN 200 ELSE 2 END, 7000, 80 FROM n ORDER BY i;
         WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i < 101)
         INSERT INTO recall_events (event_id, timestamp, emitted_bytes, output_tokens)
         SELECT CAST(i AS TEXT), '2026-11-20', 8, 2 FROM n ORDER BY i;)SQL")
      .expect("seed both histories");
  conn = Connection();
  const Value export_json = exported(dir.path(), dir.path(), {"--history"});
  const Value::array_t& commands = json_array(export_json["commands"], "commands");
  const Value::array_t& recalls = json_array(export_json["recall_events"], "recalls");
  EXPECT_EQ(std::make_pair(commands.size(), recalls.size()), std::make_pair(size_t{100}, size_t{100}));
  expect_json_int(commands[0]["id"], 101, "first command id");
  EXPECT_EQ(rtk::json::as_str(recalls[0]["event_id"]), std::optional<std::string_view>("101"));
  const Value& accounting = export_json["output_accounting"];
  expect_json_int(accounting["initial_input_tokens"], 750'000, "initial input tokens");
  EXPECT_EQ(accounting["initial_input_tokens"], export_json["summary"]["total_input"]);
  expect_json_int(accounting["initial_output_tokens"], 200, "initial output tokens");
  EXPECT_EQ(accounting["initial_output_tokens"], export_json["summary"]["total_output"]);
  expect_json_int(accounting["initial_oversized_excluded"], 1, "initial oversized excluded");
  EXPECT_EQ(accounting["initial_oversized_excluded"], export_json["summary"]["oversized_excluded"]);
  expect_json_int(accounting["recall_events"], 101, "recall events");
  expect_json_int(accounting["retrieved_output_tokens"], 202, "retrieved output tokens");
  expect_json_int(accounting["commands_without_invocation_id"], 100,
                  "only headline-eligible rows are counted, like the totals next to it");
}

#ifdef __linux__
TEST(recall_accounting_test, recall_to_full_device_returns_failure_without_recording_an_emission) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  seed_recall(dir.path());
  rtk::fs::OpenOptions options;
  options.write = true;
  rtk::fs::File full_device = options.open(rtk::Path("/dev/full")).expect("full device");
  const rtk::Output output = command(dir.path(), dir.path())
                                 .args({"recall", "abc123", "--full"})
                                 .stdout(rtk::Stdio::from_fd(full_device.fd()))
                                 .output()
                                 .expect("recall");
  EXPECT_EQ(output.status.code(), std::optional<int>(1));
  EXPECT_EQ(rtk::json::as_i64(exported(dir.path(), dir.path(), {"--history"})["output_accounting"]
                                  ["recall_events"]),
            std::optional<int64_t>(0));
}
#endif

}  // namespace
