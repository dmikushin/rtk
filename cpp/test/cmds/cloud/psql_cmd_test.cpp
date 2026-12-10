// Tests for cpp/src/cmds/cloud/psql_cmd.cpp, ported from `#[cfg(test)] mod tests`
// in src/cmds/cloud/psql_cmd.rs.
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "cmds/cloud/psql_cmd.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"

namespace psql = rtk::cmds::cloud::psql_cmd;

TEST(psql_cmd, test_snapshot_table_format) {
  const std::string input =
      " id | username    | email             | status\n----+-------------+-------------------+------"
      "--\n  1 | alice_smith  | alice@example.com | active\n  2 | bob_jones   | bob@example.com "
      "  | active\n(2 rows)\n";
  std::string result = psql::detail::filter_table(input);
  EXPECT_TRUE(rtk::str::contains(result, "id\tusername\temail\tstatus"));
  EXPECT_TRUE(rtk::str::contains(result, "alice_smith\talice@example.com"));
  EXPECT_TRUE(!rtk::str::contains(result, "---+---"));
  EXPECT_TRUE(!rtk::str::contains(result, "(2 rows)"));
}

TEST(psql_cmd, test_snapshot_expanded_format) {
  const std::string input =
      "-[ RECORD 1 ]------\nid       | 1\nusername | alice_smith\nemail    | alice@example.com\n-["
      " RECORD 2 ]------\nid       | 2\nusername | bob_jones\nemail    | bob@example.com\n(2 "
      "rows)\n";
  std::string result = psql::detail::filter_expanded(input);
  EXPECT_TRUE(rtk::str::contains(result, "[1] id=1 username=alice_smith"));
  EXPECT_TRUE(rtk::str::contains(result, "[2] id=2 username=bob_jones"));
  EXPECT_TRUE(!rtk::str::contains(result, "-[ RECORD"));
  EXPECT_TRUE(!rtk::str::contains(result, "(2 rows)"));
}

TEST(psql_cmd, test_is_table_format_detects_separator) {
  const std::string input = " id | name\n----+------\n  1 | foo\n(1 row)\n";
  EXPECT_TRUE(psql::detail::is_table_format(input));
}

TEST(psql_cmd, test_is_table_format_rejects_plain) {
  EXPECT_TRUE(!psql::detail::is_table_format("COPY 5\n"));
  EXPECT_TRUE(!psql::detail::is_table_format("SET\n"));
}

TEST(psql_cmd, test_is_expanded_format_detects_records) {
  const std::string input = "-[ RECORD 1 ]----\nid | 1\nname | foo\n";
  EXPECT_TRUE(psql::detail::is_expanded_format(input));
}

TEST(psql_cmd, test_is_expanded_format_rejects_table) {
  const std::string input = " id | name\n----+------\n  1 | foo\n";
  EXPECT_TRUE(!psql::detail::is_expanded_format(input));
}

TEST(psql_cmd, test_filter_table_basic) {
  const std::string input =
      " id | name  | email\n----+-------+---------\n  1 | alice | a@b.com\n  2 | bob   | "
      "b@b.com\n(2 rows)\n";
  std::string result = psql::detail::filter_table(input);
  EXPECT_TRUE(rtk::str::contains(result, "id\tname\temail"));
  EXPECT_TRUE(rtk::str::contains(result, "1\talice\ta@b.com"));
  EXPECT_TRUE(rtk::str::contains(result, "2\tbob\tb@b.com"));
  EXPECT_TRUE(!rtk::str::contains(result, "----"));
  EXPECT_TRUE(!rtk::str::contains(result, "(2 rows)"));
}

TEST(psql_cmd, test_filter_table_overflow) {
  std::vector<std::string> lines = {" id | val", "----+-----"};
  for (int i = 1; i <= 40; ++i) {
    lines.push_back(fmt::format("  {} | row{}", i, i));
  }
  lines.push_back("(40 rows)");
  const std::string input = rtk::str::join(lines, "\n");

  std::string result = psql::detail::filter_table(input);
  EXPECT_TRUE(rtk::str::contains(result, "... +20 more rows"));
  // Header + MAX_TABLE_ROWS data rows + overflow line
  std::vector<std::string_view> result_lines = rtk::str::lines(result);
  EXPECT_EQ(result_lines.size(), psql::MAX_TABLE_ROWS + 2)
      << "1 header + data + 1 overflow";
}

TEST(psql_cmd, test_filter_table_empty) {
  std::string result = psql::detail::filter_psql_output("");
  EXPECT_TRUE(result.empty());
}

TEST(psql_cmd, test_filter_expanded_basic) {
  const std::string input =
      "-[ RECORD 1 ]----\n"
      "id   | 1\n"
      "name | alice\n"
      "-[ RECORD 2 ]----\n"
      "id   | 2\n"
      "name | bob\n";
  std::string result = psql::detail::filter_expanded(input);
  EXPECT_TRUE(rtk::str::contains(result, "[1] id=1 name=alice"));
  EXPECT_TRUE(rtk::str::contains(result, "[2] id=2 name=bob"));
}

TEST(psql_cmd, test_filter_expanded_overflow) {
  std::vector<std::string> lines;
  for (int i = 1; i <= 25; ++i) {
    lines.push_back(fmt::format("-[ RECORD {} ]----", i));
    lines.push_back(fmt::format("id   | {}", i));
    lines.push_back(fmt::format("name | user{}", i));
  }
  const std::string input = rtk::str::join(lines, "\n");

  std::string result = psql::detail::filter_expanded(input);
  EXPECT_TRUE(rtk::str::contains(result, "... +5 more records"));
}

TEST(psql_cmd, test_filter_psql_passthrough) {
  const std::string input = "COPY 5\n";
  std::string result = psql::detail::filter_psql_output(input);
  EXPECT_EQ(result, "COPY 5\n");
}

TEST(psql_cmd, test_filter_psql_routes_to_table) {
  const std::string input = " id | name\n----+------\n  1 | foo\n(1 row)\n";
  std::string result = psql::detail::filter_psql_output(input);
  EXPECT_TRUE(rtk::str::contains(result, "id\tname"));
  EXPECT_TRUE(!rtk::str::contains(result, "----"));
}

TEST(psql_cmd, test_filter_psql_routes_to_expanded) {
  const std::string input = "-[ RECORD 1 ]----\nid | 1\nname | foo\n";
  std::string result = psql::detail::filter_psql_output(input);
  EXPECT_TRUE(rtk::str::contains(result, "[1]"));
  EXPECT_TRUE(rtk::str::contains(result, "id=1"));
}

TEST(psql_cmd, test_filter_table_strips_row_count) {
  const std::string input = " c\n---\n 1\n(1 row)\n";
  std::string result = psql::detail::filter_table(input);
  EXPECT_TRUE(!rtk::str::contains(result, "(1 row)"));
}

TEST(psql_cmd, test_filter_expanded_strips_row_count) {
  const std::string input = "-[ RECORD 1 ]----\nid | 1\n(1 row)\n";
  std::string result = psql::detail::filter_expanded(input);
  EXPECT_TRUE(!rtk::str::contains(result, "(1 row)"));
}

namespace {
size_t count_tokens(std::string_view text) { return rtk::str::split_whitespace(text).size(); }
}  // namespace

TEST(psql_cmd, test_table_token_savings) {
  const std::string input =
      " id | username          | email                          | status    | created_at          "
      "| updated_at          | role\n-------------+-------------------+--------------------------"
      "------+-----------+---------------------+---------------------+------------\n           1 | "
      "alice_smith       | alice@example.com              | active    | 2024-01-01 09:00:00 | "
      "2024-01-15 14:30:00 | admin\n           2 | bob_jones         | bob.jones@company.org    "
      "      | active    | 2024-01-02 10:15:00 | 2024-01-16 09:00:00 | user\n           3 | "
      "carol_white       | carol.white@example.com        | inactive  | 2024-01-03 11:30:00 | "
      "2024-01-17 11:00:00 | user\n           4 | dave_brown        | dave@business.net        "
      "      | active    | 2024-01-04 08:45:00 | 2024-01-18 16:00:00 | moderator\n           5 | "
      "eve_davis         | eve.davis@example.com          | active    | 2024-01-05 13:00:00 | "
      "2024-01-19 10:30:00 | user\n(5 rows)\n";
  std::string result = psql::detail::filter_table(input);
  size_t input_tokens = count_tokens(input);
  size_t output_tokens = count_tokens(result);
  double savings = 100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_GE(savings, 40.0) << fmt::format("Table filter: expected >=40% savings, got {:.1f}%", savings);
}

TEST(psql_cmd, test_expanded_token_savings) {
  const std::string input =
      "-[ RECORD 1 ]-------------------------------\nid            | 1\nusername      | "
      "alice_smith\nemail         | alice@example.com\nstatus        | active\nrole          | "
      "admin\ncreated_at    | 2024-01-01 09:00:00\nupdated_at    | 2024-01-15 14:30:00\nlast_login "
      "   | 2024-02-01 08:00:00\nlogin_count   | 42\npreferences   | "
      "{\"theme\":\"dark\",\"notifications\":true}\n-[ RECORD 2 ]-------------------------------"
      "\nid            | 2\nusername      | bob_jones\nemail         | bob.jones@company.org\n"
      "status        | active\nrole          | user\ncreated_at    | 2024-01-02 10:15:00\n"
      "updated_at    | 2024-01-16 09:00:00\nlast_login    | 2024-02-02 09:30:00\nlogin_count   | "
      "17\npreferences   | {\"theme\":\"light\",\"notifications\":false}\n(2 rows)\n";
  std::string result = psql::detail::filter_expanded(input);
  size_t input_tokens = count_tokens(input);
  size_t output_tokens = count_tokens(result);
  double savings = 100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_GE(savings, 60.0)
      << fmt::format("Expanded filter: expected >=60% savings, got {:.1f}%", savings);
}
