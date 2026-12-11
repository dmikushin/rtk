// Port of tests/recall_store_error_test.rs.
//
// `rtk recall` reports why the store cannot be used, with the cause of a
// failed migration step.

#include "support/integration.hpp"

#include <gtest/gtest.h>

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

/// `Some(n)` in an `assert_eq!` against `Option<i32>`.
std::optional<int> some(int code) { return std::optional<int>(code); }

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

/// A store at its last version with a table gone, as a partial restore leaves it.
void store_without_its_table(const rtk::Path& store) {
  rtk::test::recall_store(store, 2, "CREATE TABLE tee_reads (path TEXT PRIMARY KEY);");
}

inline constexpr std::string_view REPAIR_HINT = "Delete it to recreate it.";

rtk::Output rtk_on(const rtk::Path& store, const std::vector<std::string>& args) {
  rtk::Command cmd = rtk::test::rtk_command();
  return cmd.args(args).env("RTK_RECALL_DB", store.as_str()).output().expect("rtk should run");
}

TEST(recall_store_error_test, recall_names_the_cause_of_a_failed_migration_step) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path store = dir.path().join(rtk::Path("recall.db"));
  // A recall store stamped at its first version whose `recall` cannot take
  // the column the second step adds.
  rtk::test::recall_store(store, 1, "CREATE VIEW recall AS SELECT 'abc' AS hash;");

  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{{"recall", "--list"}, {"recall", "abc"}}) {
    const rtk::Output output = rtk_on(store, args);

    EXPECT_EQ(output.status.code(), some(1)) << debug_args(args);
    const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_text, "recall database was not upgraded: "))
        << debug_args(args) << ": stderr should carry the cause: " << stderr_text;
    EXPECT_FALSE(rtk::str::contains(stderr_text, REPAIR_HINT))
        << debug_args(args) << ": the cause is not a missing table: " << stderr_text;
  }
}

TEST(recall_store_error_test, recall_says_the_store_is_unavailable_only_when_it_is) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path store = dir.path().join(rtk::Path("recall.db"));
  const auto list = [&store] { return rtk_on(store, {"recall", "--list"}); };

  // Another application's file cannot be used at all.
  Connection::open(store)
      .expect("open should succeed")
      .pragma_update(std::nullopt, "application_id", rtk::core::db::Value(0x1234'5678))
      .expect("the file should be tagged");
  const std::string stderr_text = rtk::str::from_utf8_lossy(list().stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_text, "store unavailable")) << stderr_text;
  rtk::fs::remove_file(store).expect("the file should go");

  // A failure on the entries of a store that is there is not that: a store stamped
  // at its last version, with no step left to add the columns `--list` needs.
  rtk::test::recall_store(store, 2, "CREATE TABLE recall (hash TEXT PRIMARY KEY);");
  const rtk::Output output = list();
  const std::string list_stderr = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_EQ(output.status.code(), some(1)) << list_stderr;
  EXPECT_TRUE(rtk::str::contains(list_stderr, "no such column")) << list_stderr;
  EXPECT_FALSE(rtk::str::contains(list_stderr, "store unavailable")) << list_stderr;
  EXPECT_FALSE(rtk::str::contains(list_stderr, REPAIR_HINT))
      << "the hint is for a missing table, not a missing column: " << list_stderr;
}

TEST(recall_store_error_test, a_command_that_cannot_save_its_output_points_at_the_repair) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path store = dir.path().join(rtk::Path("recall.db"));
  store_without_its_table(store);

  rtk::Command cmd = rtk::test::rtk_command();
  const rtk::Output output = cmd.args({"err", "sh", "-c", "seq 1 400; echo error: x; exit 1"})
                                 .current_dir(dir.path().as_str())
                                 .env("RTK_RECALL_DB", store.as_str())
                                 .env("RTK_DB_PATH", dir.path().join(rtk::Path("history.db")).as_str())
                                 .output()
                                 .expect("rtk should run");

  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_EQ(rtk::str::matches_count(stderr_text, REPAIR_HINT), 1u) << stderr_text;
}

TEST(recall_store_error_test, the_recall_report_points_at_the_repair_too) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path store = dir.path().join(rtk::Path("recall.db"));
  store_without_its_table(store);

  rtk::Command cmd = rtk::test::rtk_command();
  const rtk::Output output = cmd.args({"gain", "--recalls"})
                                 .env("RTK_RECALL_DB", store.as_str())
                                 .env("RTK_DB_PATH", dir.path().join(rtk::Path("history.db")).as_str())
                                 .output()
                                 .expect("rtk should run");

  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_text, REPAIR_HINT)) << stderr_text;
}

/// While recall is disabled the store is not used, so nothing points at it.
TEST(recall_store_error_test, a_disabled_store_does_not_point_at_the_repair) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path store = dir.path().join(rtk::Path("recall.db"));
  store_without_its_table(store);

  rtk::Command cmd = rtk::test::rtk_command();
  const rtk::Output output = cmd.args({"recall", "--list"})
                                 .env("RTK_RECALL_DB", store.as_str())
                                 .env("RTK_RECALL", "0")
                                 .output()
                                 .expect("rtk should run");

  const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_FALSE(rtk::str::contains(stderr_text, REPAIR_HINT)) << stderr_text;
}

}  // namespace
