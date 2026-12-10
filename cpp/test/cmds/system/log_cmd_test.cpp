// Tests for src/cmds/system/log_cmd.rs.
#include "cmds/system/log_cmd.hpp"

#include <gtest/gtest.h>

#include <string>

#include "compat/str.hpp"

namespace {

using rtk::cmds::system::log_cmd::run_stdin_str;

}  // namespace

TEST(log_cmd, unclassified_lines_are_counted_with_distinct_bounded_examples) {
  std::string log;
  for (size_t id = 1; id <= 40; ++id) {
    log.append(fmt::format("api-log-line\nrequest served id={}\n", id));
  }
  const std::string result = run_stdin_str(log);
  EXPECT_TRUE(rtk::str::ends_with(result,
                                  "   [other] 80 unclassified lines\n"
                                  "      api-log-line\n"
                                  "      request served id=1\n"
                                  "      request served id=2\n"))
      << result;
  EXPECT_TRUE(result.size() < log.size());
}

TEST(log_cmd, unclassified_examples_are_truncated_only_past_100_characters) {
  const std::string at_limit = rtk::str::repeat("é", 100);
  const std::string over_limit = rtk::str::repeat("界", 101);
  const std::string input = fmt::format("{}\n{}\n", at_limit, over_limit);
  const std::string result = run_stdin_str(input);
  const std::string expected = fmt::format("      {}\n      {}...\n", at_limit, rtk::str::repeat("界", 97));
  EXPECT_TRUE(rtk::str::ends_with(result, expected)) << result;
}

TEST(log_cmd, unclassified_lines_in_mixed_logs_exclude_blank_lines) {
  const std::string result =
      run_stdin_str("INFO ready\nWARN retry\nERROR timeout\n\n  \nworker stopped\n");
  EXPECT_TRUE(rtk::str::contains(result, "1 info messages"));
  EXPECT_TRUE(rtk::str::contains(result, "1 warnings"));
  EXPECT_TRUE(rtk::str::contains(result, "1 errors"));
  EXPECT_TRUE(rtk::str::contains(result,
                                 "   [other] 1 unclassified line\n      worker stopped\n"))
      << result;
  EXPECT_FALSE(rtk::str::contains(run_stdin_str(" \nINFO ready\n"), "unclassified"));
}

TEST(log_cmd, test_analyze_logs) {
  const std::string logs = R"(
2024-01-01 10:00:00 ERROR: Connection failed to /api/server
2024-01-01 10:00:01 ERROR: Connection failed to /api/server
2024-01-01 10:00:02 ERROR: Connection failed to /api/server
2024-01-01 10:00:03 WARN: Retrying connection
2024-01-01 10:00:04 INFO: Connected
)";
  const std::string result = run_stdin_str(logs);
  EXPECT_TRUE(rtk::str::contains(result, "×3"));
  EXPECT_TRUE(rtk::str::contains(result, "ERRORS"));
}

TEST(log_cmd, test_analyze_logs_extended_severity_keywords) {
  const std::string logs =
      "2024-01-01 10:00:00 CRITICAL: disk full\n"
      "2024-01-01 10:00:01 ALERT: memory pressure\n"
      "2024-01-01 10:00:02 emerg: system shutdown imminent\n"
      "2024-01-01 10:00:03 SEVERE: data corruption detected\n"
      "2024-01-01 10:00:04 notice: config reloaded\n";
  const std::string result = run_stdin_str(logs);
  EXPECT_TRUE(rtk::str::contains(result, "ERRORS"))
      << "critical/alert/emerg/severe should count as errors";
  EXPECT_TRUE(rtk::str::contains(result, "WARNINGS")) << "notice should count as warning";
}

TEST(log_cmd, test_analyze_logs_multibyte) {
  const std::string logs = fmt::format(
      "2024-01-01 10:00:00 ERROR: {} connection failed\n"
      "2024-01-01 10:00:01 WARN: {} retry attempt\n",
      rtk::str::repeat("ข้อผิดพลาด", 15), rtk::str::repeat("คำเตือน", 15));
  const std::string result = run_stdin_str(logs);
  // Should not panic even with very long multi-byte messages
  EXPECT_TRUE(rtk::str::contains(result, "ERRORS"));
}
