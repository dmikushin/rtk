// Port of tests/js_parse_failure_tracking_test.rs.
//
// A run whose output no parser tier understood is shown from both streams and
// booked as a parse failure, never as savings; a run the parser reads is still
// booked as savings. Each case replays what the real tool printed (captured
// under `tests/fixtures/`) through a stand-in on PATH, then reads back the rows
// rtk wrote.

#include "support/fixture.hpp"
#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/db.hpp"

#include <fmt/format.h>

namespace {

using rtk::core::db::Connection;
using rtk::core::db::Params;

/// `concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixtures")`: the repository root.
const std::string& fixtures() {
  static const std::string kFixtures = fmt::format("{}/tests/fixtures", RTK_SOURCE_ROOT);
  return kFixtures;
}

/// `Some(n)` in an `assert_eq!` against `Option<i32>`.
std::optional<int> some(int code) { return std::optional<int>(code); }

/// `std::env::var("PATH").unwrap_or_default()`.
std::string path_var() {
  const char* path = std::getenv("PATH");
  return path != nullptr ? std::string(path) : std::string();
}

/// Writes an executable `name` in `dir` that prints `stdout_text` and `stderr_text`
/// (fixture file names, or `nullopt` for an empty stream) and exits `code`.
void fake_tool(const rtk::Path& dir, std::string_view name, std::optional<std::string_view> stdout_text,
               std::optional<std::string_view> stderr_text, int code) {
  std::string body = "#!/bin/sh\n";
  if (stdout_text) {
    body += fmt::format("cat '{}/{}'\n", fixtures(), *stdout_text);
  }
  if (stderr_text) {
    body += fmt::format("cat '{}/{}' >&2\n", fixtures(), *stderr_text);
  }
  body += fmt::format("exit {}\n", code);
  const rtk::Path path = dir.join(rtk::Path(name));
  rtk::fs::write(path, body).expect("write fake tool");
  rtk::fs::set_permissions(path, 0755).expect("chmod fake tool");
}

/// What one rtk run printed and booked.
struct Recorded {
  rtk::Output out;
  /// `(rtk_cmd, input_tokens, output_tokens)` per `commands` row.
  std::vector<std::tuple<std::string, int64_t, int64_t>> commands;
  /// `raw_command` per `parse_failures` row.
  std::vector<std::string> failures;

  std::string stdout_text() const { return rtk::str::from_utf8_lossy(out.stdout_); }
};

/// Runs rtk in a directory with no lockfile (so playwright resolves through
/// npx), the stand-ins in `bin` first on PATH, and a history of its own.
Recorded rtk_with(const rtk::Path& bin, const std::vector<std::string>& args) {
  auto work = rtk::test::tempdir();
  const rtk::Path db = work.path().join(rtk::Path("history.db"));
  const std::string path = fmt::format("{}:{}", bin.display(), path_var());
  rtk::Command cmd = rtk::test::rtk_command();
  const rtk::Output out = cmd.args(args)
                              .current_dir(work.path().as_str())
                              .env("PATH", path)
                              .env("RTK_DB_PATH", db.as_str())
                              .output()
                              .expect("run rtk");
  Connection conn = Connection::open(db).expect("open history");
  std::vector<std::tuple<std::string, int64_t, int64_t>> commands =
      conn.prepare("SELECT rtk_cmd, input_tokens, output_tokens FROM commands")
          .expect("prepare commands")
          .query_map(Params{}, [](const rtk::core::db::Row& r)
                                  -> rtk::Result<std::tuple<std::string, int64_t, int64_t>> {
                         return std::make_tuple(RTK_TRY(r.get<std::string>(0)),
                                                RTK_TRY(r.get<int64_t>(1)),
                                                RTK_TRY(r.get<int64_t>(2)));
                       })
          .expect("read commands");
  std::vector<std::string> failures =
      conn.prepare("SELECT raw_command FROM parse_failures")
          .expect("prepare parse_failures")
          .query_map(Params{}, [](const rtk::core::db::Row& r) -> rtk::Result<std::string> {
                         return r.get<std::string>(0);
                       })
          .expect("read parse_failures");
  return Recorded{out, std::move(commands), std::move(failures)};
}

/// `{row:?}` for the commands vector.
std::string debug_commands(const std::vector<std::tuple<std::string, int64_t, int64_t>>& commands) {
  std::string out = "[";
  for (size_t i = 0; i < commands.size(); ++i) {
    if (i > 0) out += ", ";
    out += fmt::format("({}, {}, {})", rtk::str::debug(std::get<0>(commands[i])),
                       std::get<1>(commands[i]), std::get<2>(commands[i]));
  }
  out += "]";
  return out;
}

/// The one row a parsed run books: `rtk <label>` with its saving, and no failure.
void assert_booked_as_savings(const Recorded& run, std::string_view label) {
  ASSERT_EQ(run.commands.size(), 1u) << debug_commands(run.commands);
  const auto& [rtk_cmd, input, output] = run.commands[0];
  EXPECT_EQ(rtk_cmd, fmt::format("rtk {}", label));
  EXPECT_TRUE(input > output) << "a parsed run books its saving: " << input << " -> " << output;
  EXPECT_TRUE(run.failures.empty()) << (run.failures.empty() ? "" : run.failures[0]);
}

/// The one row a passthrough books: no tokens on either side.
void assert_booked_as_failure(const Recorded& run, std::string_view label) {
  EXPECT_EQ(debug_commands(run.commands),
            debug_commands({std::make_tuple(fmt::format("rtk:passthrough {}", label), int64_t{0},
                                            int64_t{0})}))
      << "an unparsed run is not savings";
  EXPECT_EQ(run.failures, std::vector<std::string>{std::string(label)});
}

TEST(js_parse_failure_tracking_test, pnpm_outdated_error_on_stderr_is_shown_not_reported_up_to_date) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto bin = rtk::test::tempdir();
  fake_tool(bin.path(), "pnpm", std::nullopt, "pnpm_outdated_bad_manifest_stderr.txt", 1);

  const Recorded run = rtk_with(bin.path(), {"pnpm", "outdated"});
  const std::string stdout_text = run.stdout_text();

  EXPECT_TRUE(rtk::str::contains(stdout_text, "ERR_PNPM_PACKAGE_MANIFEST_SERIALIZATION_ERROR"))
      << "pnpm's error must reach the user, got:\n" << stdout_text;
  EXPECT_FALSE(rtk::str::contains(stdout_text, "All packages up-to-date"))
      << "a failed run must not read as up to date, got:\n" << stdout_text;
  assert_booked_as_failure(run, "pnpm outdated");
}

TEST(js_parse_failure_tracking_test, pnpm_outdated_parsed_run_is_still_savings) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto bin = rtk::test::tempdir();
  fake_tool(bin.path(), "pnpm", "pnpm_outdated_raw.json", std::nullopt, 1);

  const Recorded run = rtk_with(bin.path(), {"pnpm", "outdated"});

  EXPECT_TRUE(rtk::str::contains(run.stdout_text(), "lodash"))
      << "got:\n" << run.stdout_text();
  assert_booked_as_savings(run, "pnpm outdated");
}

TEST(js_parse_failure_tracking_test, pnpm_list_parsed_run_is_still_savings) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto bin = rtk::test::tempdir();
  fake_tool(bin.path(), "pnpm", "pnpm_list_depth0_raw.json", std::nullopt, 0);

  const Recorded run = rtk_with(bin.path(), {"pnpm", "list"});

  EXPECT_TRUE(rtk::str::contains(run.stdout_text(), "lodash"))
      << "got:\n" << run.stdout_text();
  assert_booked_as_savings(run, "pnpm list --depth=0");
}

/// pnpm 12 lists a project with no `name` field as a bare `path`, which the
/// list parser does not read. Should it learn to, this case needs another
/// stream the parser cannot read.
TEST(js_parse_failure_tracking_test, pnpm_list_output_the_parser_cannot_read_is_a_parse_failure) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto bin = rtk::test::tempdir();
  fake_tool(bin.path(), "pnpm", "pnpm_list_no_dependencies_raw.json", std::nullopt, 0);

  const Recorded run = rtk_with(bin.path(), {"pnpm", "list"});

  EXPECT_TRUE(rtk::str::contains(run.stdout_text(), "\"path\""))
      << "got:\n" << run.stdout_text();
  assert_booked_as_failure(run, "pnpm list --depth=0");
}

TEST(js_parse_failure_tracking_test, playwright_startup_error_on_stderr_is_shown_and_not_counted) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto bin = rtk::test::tempdir();
  fake_tool(bin.path(), "npx", std::nullopt, "playwright_test_missing_config_stderr.txt", 1);

  const Recorded run = rtk_with(bin.path(), {"playwright", "test", "--config", "nope.config.js"});
  const std::string stdout_text = run.stdout_text();

  EXPECT_TRUE(rtk::str::contains(stdout_text, "nope.config.js does not exist"))
      << "playwright's error must reach the user, got:\n" << stdout_text;
  EXPECT_EQ(run.out.status.code(), some(1));
  assert_booked_as_failure(run, "playwright test --config nope.config.js");
}

TEST(js_parse_failure_tracking_test, vitest_startup_error_on_stderr_is_shown_and_not_counted) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto bin = rtk::test::tempdir();
  fake_tool(bin.path(), "vitest", std::nullopt, "vitest_run_missing_config_stderr.txt", 1);

  const Recorded run = rtk_with(bin.path(), {"vitest", "run", "--config", "does-not-exist.config.ts"});
  const std::string stdout_text = run.stdout_text();

  EXPECT_TRUE(rtk::str::contains(stdout_text, "Could not resolve \"/app/does-not-exist.config.ts\""))
      << "vitest's error must reach the user, got:\n" << stdout_text;
  EXPECT_EQ(run.out.status.code(), some(1));
  assert_booked_as_failure(run, "vitest run");
}

TEST(js_parse_failure_tracking_test, playwright_parsed_run_is_still_savings) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto bin = rtk::test::tempdir();
  fake_tool(bin.path(), "npx", "playwright_test_reporter_json_raw.json", std::nullopt, 1);

  const Recorded run = rtk_with(bin.path(), {"playwright", "test"});

  EXPECT_TRUE(rtk::str::contains(run.stdout_text(), "fails"))
      << "got:\n" << run.stdout_text();
  EXPECT_EQ(run.out.status.code(), some(1));
  assert_booked_as_savings(run, "playwright test");
}

TEST(js_parse_failure_tracking_test, vitest_parsed_run_is_still_savings) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto bin = rtk::test::tempdir();
  fake_tool(bin.path(), "vitest", "vitest_run_reporter_json_raw.json", std::nullopt, 1);

  const Recorded run = rtk_with(bin.path(), {"vitest", "run"});

  EXPECT_TRUE(rtk::str::contains(run.stdout_text(), "fails"))
      << "got:\n" << run.stdout_text();
  EXPECT_EQ(run.out.status.code(), some(1));
  assert_booked_as_savings(run, "vitest run");
}

}  // namespace
