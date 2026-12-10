// Tests for cpp/src/cmds/python/sqlfluff_cmd.cpp, translated from the `#[cfg(test)] mod tests`
// block of src/cmds/python/sqlfluff_cmd.rs.
#include "cmds/python/sqlfluff_cmd.hpp"

#include "compat/json.hpp"
#include "compat/str.hpp"
#include "support/fixture.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using rtk::cmds::python::sqlfluff_cmd::filter_sqlfluff_lint_json;
using rtk::cmds::python::sqlfluff_cmd::plan;
using rtk::cmds::python::sqlfluff_cmd::plan_for_lint;

size_t count_tokens(std::string_view text) {
  return rtk::str::split_whitespace(text).size();
}

/// Real `sqlfluff 4.3.0 lint --format json` output: `start_line_no`
/// coordinates, `fixes` arrays, nested paths.
const std::string V4_JSON = rtk::test::fixture("tests/fixtures/sqlfluff_lint_v4_raw.json");
/// Real `sqlfluff 2.3.5 lint --format json` output: legacy `line_no`
/// coordinates, no `fixes` key, 51 files whose worst one is emitted last.
const std::string V2_JSON = rtk::test::fixture("tests/fixtures/sqlfluff_lint_v2_raw.json");

using rtk::cmds::python::sqlfluff_cmd::detail::MAX_REPORTED_RULES;
using rtk::cmds::python::sqlfluff_cmd::detail::compact_path;

TEST(sqlfluff_cmd, repeated_descriptions_are_listed_once_in_visible_top_rules) {
  const std::string out = filter_sqlfluff_lint_json(V2_JSON);
  const std::string message = "Query produces an unknown number of result columns.";
  const std::optional<std::pair<std::string_view, std::string_view>> split =
      rtk::str::split_once(out, "Violations:\n");
  ASSERT_TRUE(split.has_value()) << "detail section";
  EXPECT_TRUE(split->first.find(fmt::format("): {}", message)) != std::string_view::npos) << out;
  EXPECT_EQ(rtk::str::matches_count(out, message), 1u) << out;
  EXPECT_FALSE(split->second.find(message) != std::string_view::npos) << out;
  EXPECT_TRUE(split->second.find("AM04") != std::string_view::npos)
      << "locations must keep their rule code";
}

TEST(sqlfluff_cmd, distinct_messages_for_one_rule_stay_attached_to_their_locations) {
  const std::string input = R"j([{"filepath":"models/a.sql","violations":[
            {"code":"RF01","description":"Reference 'customer' not found.","line_no":1,"line_pos":3},
            {"code":"RF01","description":"Reference 'order' not found.","line_no":2,"line_pos":4}
        ]}])j";
  const std::string out = filter_sqlfluff_lint_json(input);
  EXPECT_TRUE(out.find("models/a.sql:1:3 RF01 Reference 'customer' not found.") !=
              std::string::npos);
  EXPECT_TRUE(out.find("models/a.sql:2:4 RF01 Reference 'order' not found.") != std::string::npos);
}

TEST(sqlfluff_cmd, descriptions_for_rules_outside_the_summary_cap_stay_in_details) {
  rtk::json::Value violations = rtk::json::Value::array();
  for (size_t i = 0; i <= MAX_REPORTED_RULES; i++) {
    rtk::json::Value v = rtk::json::Value::object();
    v["code"] = fmt::format("RULE{:02}", i);
    v["description"] = fmt::format("Distinct diagnostic {}", i);
    v["line_no"] = i + 1;
    violations.push_back(v);
  }
  rtk::json::Value file = rtk::json::Value::object();
  file["filepath"] = "models/a.sql";
  file["violations"] = violations;
  rtk::json::Value input = rtk::json::Value::array();
  input.push_back(file);
  const std::string out = filter_sqlfluff_lint_json(rtk::json::to_string(input));
  const std::optional<std::pair<std::string_view, std::string_view>> split =
      rtk::str::split_once(out, "Violations:\n");
  ASSERT_TRUE(split.has_value()) << "detail section";
  EXPECT_TRUE(split->second.find("RULE10 Distinct diagnostic 10") != std::string_view::npos) << out;
  EXPECT_TRUE(out.find("+1 more rules") != std::string::npos) << out;
}

TEST(sqlfluff_cmd, long_shared_descriptions_are_truncated_in_top_rules) {
  // Captured from SQLFluff 4.3.0:
  // `sqlfluff lint --dialect ansi --rules RF01 --format json models` over
  // a.sql and b.sql, each selecting `c.reason` from a table not aliased c.
  const std::string input =
      rtk::test::fixture("tests/fixtures/sqlfluff_lint_long_description_raw.json");
  const std::string out = filter_sqlfluff_lint_json(input);
  EXPECT_TRUE(
      out.find("  RF01 (2x, first at models/a.sql:1): Reference 'c.reason' refers to table/view "
               "not found in the FROM clause or found in ancestor state...\n") !=
      std::string::npos)
      << out;
  EXPECT_FALSE(out.find("ancestor statement.") != std::string::npos) << out;
  for (std::string_view location : {"  models/a.sql:1:8 RF01", "  models/b.sql:1:8 RF01"}) {
    bool found = false;
    for (std::string_view line : rtk::str::lines(out)) {
      if (line == location) found = true;
    }
    EXPECT_TRUE(found) << out;
  }
}

// ── exit-code semantics ─────────────────────────────────────────────────
//
// sqlfluff exits 1 whenever it finds violations. That is the normal case,
// not a failure, so the exit code may only disambiguate output the filter
// could not read - never suppress the summary on its own.

TEST(sqlfluff_cmd, test_render_summarizes_violations_on_exit_1) {
  const std::string out = plan({"lint"}).render(V4_JSON, 1);
  EXPECT_TRUE(out.find("SQLFluff: 3 violations in 2 files") != std::string::npos)
      << "exit 1 means violations found, not failure; got: " << out;
  EXPECT_TRUE(out.size() * 2 < V4_JSON.size())
      << "must compress: " << out.size() << " bytes out of " << V4_JSON.size();
}

TEST(sqlfluff_cmd, test_render_summarizes_violations_on_exit_1_via_lint_entry_point) {
  // `rtk lint sqlfluff lint ...` reaches the same plan, so both entry
  // points must produce byte-identical output for identical input.
  const auto direct = plan({"lint", "models/"});
  const auto via_lint = plan_for_lint({"models/"});
  EXPECT_EQ(direct.args, via_lint.args);
  EXPECT_EQ(direct.render(V4_JSON, 1), via_lint.render(V4_JSON, 1));
  EXPECT_TRUE(direct.render(V4_JSON, 1).find("LT09") != std::string::npos);
}

TEST(sqlfluff_cmd, test_render_passes_fatal_error_through_verbatim) {
  // Verified against sqlfluff 2.3.5 and 4.3.0: a fatal error is written
  // to stdout with an empty stderr and exit 2.
  const std::string out = plan({"lint", "--dialect", "NOPE"}).render("Error: Unknown dialect 'NOPE'\n", 2);
  EXPECT_EQ(out, "Error: Unknown dialect 'NOPE'");
}

TEST(sqlfluff_cmd, test_render_reports_clean_run_on_exit_0) {
  const std::string out = plan({}).render("[]", 0);
  EXPECT_TRUE(out.find("No violations found") != std::string::npos) << "got: " << out;
}

// ── report ranking ──────────────────────────────────────────────────────

TEST(sqlfluff_cmd, test_violations_section_leads_with_the_worst_file) {
  // sqlfluff emits in path order, so the worst file is exactly the one a
  // truncation over raw order drops. V2_JSON holds 50 single-violation
  // files followed by zzz_worst.sql with 22.
  const std::string out = filter_sqlfluff_lint_json(V2_JSON);
  const std::optional<std::pair<std::string_view, std::string_view>> split =
      rtk::str::split_once(out, "Violations:\n");
  ASSERT_TRUE(split.has_value()) << "report must have a Violations section";
  const std::vector<std::string_view> section_lines = rtk::str::lines(split->second);
  ASSERT_FALSE(section_lines.empty()) << "at least one violation line";
  EXPECT_TRUE(section_lines.front().find("zzz_worst.sql") != std::string_view::npos)
      << "the file ranked first must lead the detail section, got:\n" << split->second;
  size_t count = 0;
  for (std::string_view l : section_lines) {
    if (l.find("zzz_worst.sql") != std::string_view::npos) count++;
  }
  EXPECT_EQ(count, 22u) << "every violation of the worst file must survive truncation";
}

TEST(sqlfluff_cmd, test_violations_section_ranking_matches_top_files) {
  const std::string out = filter_sqlfluff_lint_json(V2_JSON);
  std::string_view top_file;
  if (std::optional<std::pair<std::string_view, std::string_view>> top =
          rtk::str::split_once(out, "Top files:\n")) {
    const std::vector<std::string_view> ls = rtk::str::lines(top->second);
    if (!ls.empty()) top_file = ls.front();
  }
  ASSERT_FALSE(top_file.empty()) << "top files section";
  std::string_view first_violation;
  if (std::optional<std::pair<std::string_view, std::string_view>> viol =
          rtk::str::split_once(out, "Violations:\n")) {
    const std::vector<std::string_view> ls = rtk::str::lines(viol->second);
    if (!ls.empty()) first_violation = ls.front();
  }
  ASSERT_FALSE(first_violation.empty()) << "violations section";
  const std::vector<std::string_view> words = rtk::str::split_whitespace(top_file);
  ASSERT_FALSE(words.empty()) << "top file name";
  EXPECT_TRUE(first_violation.find(words.front()) != std::string_view::npos)
      << "sections must rank alike: top file " << words.front() << ", first violation "
      << first_violation;
}

// ── coordinates ─────────────────────────────────────────────────────────

TEST(sqlfluff_cmd, test_violation_without_position_omits_coordinates) {
  const std::string input = R"j([{"filepath": "models/a.sql", "violations": [
            {"code": "PRS", "description": "Unparsable section."}
        ]}])j";
  const std::string out = filter_sqlfluff_lint_json(input);
  EXPECT_FALSE(out.find(":0") != std::string::npos)
      << "a missing position must be omitted, not rendered as line 0:\n" << out;
  EXPECT_TRUE(out.find("models/a.sql PRS") != std::string::npos) << "got:\n" << out;
}

TEST(sqlfluff_cmd, test_violation_with_line_but_no_column_omits_the_column) {
  const std::string input = R"j([{"filepath": "models/a.sql", "violations": [
            {"code": "PRS", "description": "Unparsable section.", "line_no": 7}
        ]}])j";
  const std::string out = filter_sqlfluff_lint_json(input);
  EXPECT_TRUE(out.find("models/a.sql:7 PRS") != std::string::npos) << "got:\n" << out;
}

TEST(sqlfluff_cmd, test_violation_renders_full_coordinates_when_reported) {
  const std::string out = filter_sqlfluff_lint_json(V4_JSON);
  EXPECT_TRUE(out.find("models/orders.sql:1:1 LT09") != std::string::npos) << "got:\n" << out;
}

// ── fixability across sqlfluff versions ─────────────────────────────────

TEST(sqlfluff_cmd, test_v4_reports_a_fixable_count) {
  const std::string out = filter_sqlfluff_lint_json(V4_JSON);
  EXPECT_TRUE(out.find("(2 fixable)") != std::string::npos) << "got:\n" << out;
  EXPECT_TRUE(out.find("sqlfluff fix") != std::string::npos) << "got:\n" << out;
}

TEST(sqlfluff_cmd, test_v2_without_fixes_key_still_offers_the_fix_hint) {
  // sqlfluff 2.x emits no `fixes` key at all, so an absent count means
  // "unknown", not "nothing is fixable". Suppressing the hint would lose
  // a capability the tool still has.
  const std::string out = filter_sqlfluff_lint_json(V2_JSON);
  EXPECT_TRUE(out.find("sqlfluff fix") != std::string::npos)
      << "2.x must still surface the fix hint:\n" << out;
  EXPECT_FALSE(out.find("fixable)") != std::string::npos)
      << "2.x cannot substantiate a fixable count:\n" << out;
}

// ── invocation planning ─────────────────────────────────────────────────

TEST(sqlfluff_cmd, test_plan_makes_bare_call_explicit_and_owns_the_format) {
  EXPECT_EQ(plan({}).args, (std::vector<std::string>{"lint", "--format", "json"}));
  EXPECT_EQ(plan({"lint", "models/"}).args,
            (std::vector<std::string>{"lint", "--format", "json", "models/"}));
}

TEST(sqlfluff_cmd, test_plan_never_injects_a_second_format) {
  const std::vector<std::vector<std::string>> users = {
      {"lint", "--format", "human"},
      {"lint", "-f=human"},
  };
  for (const std::vector<std::string>& user : users) {
    const auto p = plan(user);
    size_t planned_f = 0;
    for (const std::string& a : p.args) {
      if (rtk::str::starts_with(a, "-f")) planned_f++;
    }
    size_t user_f = 0;
    for (const std::string& a : user) {
      if (rtk::str::starts_with(a, "-f")) user_f++;
    }
    EXPECT_EQ(planned_f, user_f) << "planned args must not add a format flag";
    EXPECT_FALSE(p.expect_json) << "a human-format run is not JSON to parse";
  }
}

TEST(sqlfluff_cmd, test_plan_keeps_user_json_format_parseable) {
  EXPECT_TRUE(plan({"lint", "--format=json"}).expect_json);
  EXPECT_TRUE(plan({"lint", "-f", "json"}).expect_json);
}

TEST(sqlfluff_cmd, test_plan_passes_other_subcommands_through_untouched) {
  const auto p = plan({"parse", "models/x.sql"});
  EXPECT_EQ(p.args, (std::vector<std::string>{"parse", "models/x.sql"}));
  EXPECT_FALSE(p.expect_json);
  EXPECT_EQ(p.render("plain parse tree", 0), "plain parse tree");
}

TEST(sqlfluff_cmd, test_plan_for_lint_classifies_paths_commands_and_controls) {
  // These argv forms follow Click's top-level SQLFluff grammar: a bare
  // path is lint input, while known commands and top-level controls keep
  // their native meaning. Values after options and after `--` are data.
  struct Case {
    const char* name;
    std::vector<std::string> input;
    std::vector<std::string> expected_args;
    bool expect_json;
  };
  const std::vector<Case> cases = {
      {"bare path", {"file.sql"}, {"lint", "--format", "json", "file.sql"}, true},
      {"explicit lint", {"lint", "file.sql"}, {"lint", "--format", "json", "file.sql"}, true},
      {"known native command", {"parse", "file.sql"}, {"parse", "file.sql"}, false},
      {"double dash path named parse",
       {"--", "parse", "file.sql"},
       {"lint", "--format", "json", "--", "parse", "file.sql"},
       true},
      {"option value named parse",
       {"--dialect", "parse", "file.sql"},
       {"lint", "--format", "json", "--dialect", "parse", "file.sql"},
       true},
      {"long option named like a subcommand",
       {"--format", "human", "file.sql"},
       {"lint", "--format", "human", "file.sql"},
       false},
      {"short help", {"-h"}, {"-h"}, false},
      {"long help", {"--help"}, {"--help"}, false},
      {"version", {"--version"}, {"--version"}, false},
  };

  for (const Case& c : cases) {
    const auto planned = plan_for_lint(c.input);
    EXPECT_EQ(planned.args, c.expected_args) << c.name;
    EXPECT_EQ(planned.expect_json, c.expect_json) << c.name;
  }
}

// ── happy path ──────────────────────────────────────────────────────────

TEST(sqlfluff_cmd, test_filter_no_violations_empty_array) {
  const std::string result = filter_sqlfluff_lint_json("[]");
  EXPECT_TRUE(result.find("✓ SQLFluff") != std::string::npos) << "expected success tick";
  EXPECT_TRUE(result.find("No violations found") != std::string::npos);
}

TEST(sqlfluff_cmd, test_filter_no_violations_all_clean_files) {
  const std::string input =
      R"j([{"filepath": "models/staging/stg_orders.sql", "violations": []}])j";
  const std::string result = filter_sqlfluff_lint_json(input);
  EXPECT_TRUE(result.find("✓ SQLFluff") != std::string::npos);
  EXPECT_TRUE(result.find("No violations found") != std::string::npos);
}

TEST(sqlfluff_cmd, test_filter_with_violations_counts) {
  const std::string input = R"j([
  {
    "filepath": "models/staging/stg_customers.sql",
    "violations": [
      {"line_no": 1, "line_pos": 1, "code": "LT09", "description": "Select wildcard used.", "fixes": []},
      {"line_no": 5, "line_pos": 1, "code": "LT12", "description": "Trailing newline missing.", "fixes": [{"edit_type": "create_after"}]}
    ]
  },
  {
    "filepath": "models/intermediate/int_orders.sql",
    "violations": [
      {"line_no": 3, "line_pos": 1, "code": "LT09", "description": "Select wildcard used.", "fixes": []}
    ]
  }
])j";
  const std::string result = filter_sqlfluff_lint_json(input);
  EXPECT_TRUE(result.find("3 violations") != std::string::npos) << "should show 3 violations";
  EXPECT_TRUE(result.find("2 files") != std::string::npos) << "should show 2 files";
  EXPECT_TRUE(result.find("1 fixable") != std::string::npos) << "should count 1 fixable";
  EXPECT_TRUE(result.find("LT09") != std::string::npos) << "should list top rule";
  EXPECT_TRUE(result.find("LT12") != std::string::npos) << "should list second rule";
  EXPECT_TRUE(result.find("stg_customers.sql") != std::string::npos) << "should show top file";
  EXPECT_TRUE(result.find("int_orders.sql") != std::string::npos) << "should show second file";
  EXPECT_TRUE(result.find("LT09 (2x, first at models/staging/stg_customers.sql:1)") !=
              std::string::npos)
      << "should show top rule with first location";
  EXPECT_TRUE(result.find("LT09 (1, line 1)") != std::string::npos)
      << "should show per-file rule with line number";
  EXPECT_TRUE(result.find("LT12 (1, line 5)") != std::string::npos)
      << "should show per-file rule with line number";
}

TEST(sqlfluff_cmd, test_filter_fixable_hint_shown) {
  const std::string input = R"j([
  {
    "filepath": "models/staging/stg_orders.sql",
    "violations": [
      {"line_no": 1, "line_pos": 1, "code": "LT12", "description": "Trailing newline.", "fixes": [{"edit_type": "create_after"}]}
    ]
  }
])j";
  const std::string result = filter_sqlfluff_lint_json(input);
  EXPECT_TRUE(result.find("sqlfluff fix") != std::string::npos) << "should suggest fix command";
}

TEST(sqlfluff_cmd, test_filter_no_fixable_no_hint) {
  const std::string input = R"j([
  {
    "filepath": "models/staging/stg_orders.sql",
    "violations": [
      {"line_no": 1, "line_pos": 1, "code": "LT09", "description": "Select wildcard.", "fixes": []}
    ]
  }
])j";
  const std::string result = filter_sqlfluff_lint_json(input);
  EXPECT_FALSE(result.find("sqlfluff fix") != std::string::npos)
      << "should NOT show fix hint when nothing is fixable";
}

// ── real sqlfluff JSON schema (regression: start_line_no not line_no) ────

TEST(sqlfluff_cmd, test_filter_real_sqlfluff_json_schema) {
  // Real output from `sqlfluff lint --format json` (v3+).
  // Fields are start_line_no/start_line_pos, NOT line_no/line_pos.
  // statistics and timings fields at file level must be tolerated.
  const std::string input =
      R"j([{"filepath": "models/intermediate/mariadb/int_mariadb_announces.sql", "violations": [{"start_line_no": 183, "start_line_pos": 9, "code": "RF01", "description": "Reference 'level_id' refers to table/view not found in the FROM clause or found in ancestor statement.", "name": "references.from", "warning": false, "fixes": [], "start_file_pos": 4449, "end_line_no": 183, "end_line_pos": 17, "end_file_pos": 4457}, {"start_line_no": 185, "start_line_pos": 9, "code": "RF01", "description": "Reference 'level_name' refers to table/view not found in the FROM clause or found in ancestor statement.", "name": "references.from", "warning": false, "fixes": [], "start_file_pos": 4486, "end_line_no": 185, "end_line_pos": 19, "end_file_pos": 4496}], "statistics": {"source_chars": 9356, "templated_chars": 9507}, "timings": {"templating": 0.93}}])j";
  const std::string result = filter_sqlfluff_lint_json(input);
  EXPECT_FALSE(result.find("JSON parse failed") != std::string::npos)
      << "should parse real sqlfluff JSON without error";
  EXPECT_TRUE(result.find("2 violations") != std::string::npos) << "should count 2 violations";
  EXPECT_TRUE(result.find("RF01") != std::string::npos) << "should show rule code";
  EXPECT_TRUE(result.find("int_mariadb_announces.sql") != std::string::npos)
      << "should show filename";
  EXPECT_TRUE(result.find("int_mariadb_announces.sql:183") != std::string::npos)
      << "should surface a sample path:line location per rule";
}

TEST(sqlfluff_cmd, test_filter_legacy_line_no_alias) {
  // Older sqlfluff versions emit line_no/line_pos; the serde alias must
  // surface sample locations for them too.
  const std::string input =
      R"j([{"filepath": "models/core/dim_users.sql", "violations": [{"line_no": 7, "line_pos": 2, "code": "LT09", "description": "Select wildcard.", "fixes": []}]}])j";
  const std::string result = filter_sqlfluff_lint_json(input);
  EXPECT_TRUE(result.find("models/core/dim_users.sql:7") != std::string::npos)
      << "legacy line_no should surface a location, got: " << result;
}

// ── error handling ───────────────────────────────────────────────────────

TEST(sqlfluff_cmd, test_filter_json_parse_error_passes_raw_through) {
  const std::string input = "sqlfluff diagnostics: raw line\nanother raw line";
  const std::string result = filter_sqlfluff_lint_json(input);
  EXPECT_EQ(result, input) << "raw output must pass through unchanged on parse failure";
  EXPECT_FALSE(result.find("JSON parse failed") != std::string::npos)
      << "no mangled hybrid summary on stdout";
}

TEST(sqlfluff_cmd, test_filter_json_parse_error_passes_large_raw_through_uncapped) {
  // Even a large non-JSON payload must pass through verbatim - the
  // fallback contract says raw output unchanged, never truncated.
  std::string input;
  for (int i = 0; i < 2000; i++) input += "line of human sqlfluff output\n";
  const std::string result = filter_sqlfluff_lint_json(input);
  EXPECT_EQ(result, input) << "large raw output must pass through unchanged";
}

TEST(sqlfluff_cmd, test_filter_first_location_uses_original_output_order) {
  // The heaviest file (2 violations) sorts first in "Top files", but it
  // appears last in the raw sqlfluff JSON; "first at" must point at the
  // earliest occurrence in the original output order, not the first file
  // in the sorted report.
  const std::string input = R"j([
  {
    "filepath": "models/staging/stg_customers.sql",
    "violations": [
      {"code": "LT01", "start_line_no": 1, "fixes": []}
    ]
  },
  {
    "filepath": "models/strict/fct_orders.sql",
    "violations": [
      {"code": "LT01", "start_line_no": 500, "fixes": []},
      {"code": "LT01", "start_line_no": 501, "fixes": []}
    ]
  }
])j";
  const std::string result = filter_sqlfluff_lint_json(input);
  EXPECT_TRUE(result.find("LT01 (3x, first at models/staging/stg_customers.sql:1)") !=
              std::string::npos)
      << "first location must come from original output order, got: " << result;
}

TEST(sqlfluff_cmd, test_filter_tied_rules_sort_alphabetically) {
  // Two rules with equal counts must break ties alphabetically, so the
  // report is reproducible for identical input.
  const std::string input = R"j([
  {
    "filepath": "models/staging/stg_customers.sql",
    "violations": [
      {"code": "LT10", "start_line_no": 1, "fixes": []},
      {"code": "LT02", "start_line_no": 2, "fixes": []}
    ]
  }
])j";
  const std::string result = filter_sqlfluff_lint_json(input);
  const size_t lt02 = result.find("LT02");
  ASSERT_TRUE(lt02 != std::string::npos) << "LT02 should be listed";
  const size_t lt10 = result.find("LT10");
  ASSERT_TRUE(lt10 != std::string::npos) << "LT10 should be listed";
  EXPECT_LT(lt02, lt10) << "tied rules must sort alphabetically, got: " << result;
}

TEST(sqlfluff_cmd, test_filter_tied_files_sort_alphabetically) {
  // Equal-violation files must break ties by path so "Top files" is
  // stable across runs on identical input.
  const std::string input = R"j([
  {
    "filepath": "models/staging/stg_orders.sql",
    "violations": [{"code": "LT01", "start_line_no": 1, "fixes": []}]
  },
  {
    "filepath": "models/staging/stg_customers.sql",
    "violations": [{"code": "LT01", "start_line_no": 1, "fixes": []}]
  }
])j";
  const std::string result = filter_sqlfluff_lint_json(input);
  const size_t files_sec = result.find("Top files:");
  ASSERT_TRUE(files_sec != std::string::npos) << "report should have a Top files section";
  const size_t customers_rel = result.substr(files_sec).find("stg_customers.sql");
  ASSERT_TRUE(customers_rel != std::string::npos) << "customers file should be listed";
  const size_t orders_rel = result.substr(files_sec).find("stg_orders.sql");
  ASSERT_TRUE(orders_rel != std::string::npos) << "orders file should be listed";
  const size_t customers = files_sec + customers_rel;
  const size_t orders = files_sec + orders_rel;
  EXPECT_LT(customers, orders) << "tied files must sort alphabetically, got: " << result;
}

// ── compact_path ─────────────────────────────────────────────────────────

TEST(sqlfluff_cmd, test_compact_path_absolute_models) {
  EXPECT_EQ(compact_path("/Users/foo/project/models/staging/stg_orders.sql"),
            "models/staging/stg_orders.sql");
}

TEST(sqlfluff_cmd, test_compact_path_absolute_macros) {
  EXPECT_EQ(compact_path("/home/user/project/macros/utils.sql"), "macros/utils.sql");
}

TEST(sqlfluff_cmd, test_compact_path_relative_models) {
  EXPECT_EQ(compact_path("models/staging/stg_orders.sql"),
            "models/staging/stg_orders.sql");
}

TEST(sqlfluff_cmd, test_compact_path_no_known_prefix) {
  EXPECT_EQ(compact_path("some/deep/path/file.sql"), "path/file.sql");
}

TEST(sqlfluff_cmd, test_compact_path_disambiguates_non_dbt_layouts) {
  // The detail section exists to be opened, so paths sharing a filename
  // across an ordinary migrations/reports/src layout must stay distinct.
  std::vector<std::string> rendered;
  for (std::string_view p :
       {"migrations/orders.sql", "reports/orders.sql", "/repo/src/sql/orders.sql"}) {
    rendered.push_back(compact_path(p));
  }
  EXPECT_EQ(rendered, (std::vector<std::string>{"migrations/orders.sql", "reports/orders.sql",
                                               "sql/orders.sql"}));
}

TEST(sqlfluff_cmd, test_compact_path_filename_only) {
  EXPECT_EQ(compact_path("file.sql"), "file.sql");
}

// ── token savings ─────────────────────────────────────────────────────────

TEST(sqlfluff_cmd, test_token_savings_at_least_20_percent) {
  // Realistic sqlfluff JSON output with 10 violations across 3 files
  // (includes end_line_no/end_line_pos/fixable as sqlfluff always emits)
  const std::string input = R"j([
  {
    "filepath": "models/staging/stg_customers.sql",
    "violations": [
      {"code": "LT09", "description": "Select wildcard (*) used in select statement. Use explicit column names instead.", "line_no": 1, "line_pos": 1, "end_line_no": 1, "end_line_pos": 7, "start_file_pos": 0, "end_file_pos": 6, "fixes": [], "fixable": false},
      {"code": "LT12", "description": "Files must end with a single trailing newline.", "line_no": 5, "line_pos": 1, "end_line_no": 5, "end_line_pos": 42, "start_file_pos": 100, "end_file_pos": 100, "fixes": [{"edit_type": "create_after", "content": "\n"}], "fixable": true},
      {"code": "AM04", "description": "Query produces an unknown number of result columns. Specify a column list in the SELECT clause.", "line_no": 10, "line_pos": 5, "end_line_no": 10, "end_line_pos": 25, "start_file_pos": 200, "end_file_pos": 220, "fixes": [], "fixable": false},
      {"code": "LT09", "description": "Select wildcard (*) used in select statement. Use explicit column names instead.", "line_no": 15, "line_pos": 1, "end_line_no": 15, "end_line_pos": 7, "start_file_pos": 300, "end_file_pos": 306, "fixes": [], "fixable": false},
      {"code": "RF04", "description": "Column name is a reserved word in one or more dialects.", "line_no": 20, "line_pos": 1, "end_line_no": 20, "end_line_pos": 30, "start_file_pos": 400, "end_file_pos": 410, "fixes": [], "fixable": false}
    ]
  },
  {
    "filepath": "models/intermediate/int_order_items.sql",
    "violations": [
      {"code": "LT09", "description": "Select wildcard (*) used in select statement. Use explicit column names instead.", "line_no": 2, "line_pos": 1, "end_line_no": 2, "end_line_pos": 7, "start_file_pos": 0, "end_file_pos": 6, "fixes": [], "fixable": false},
      {"code": "AM04", "description": "Query produces an unknown number of result columns. Specify a column list in the SELECT clause.", "line_no": 8, "line_pos": 1, "end_line_no": 8, "end_line_pos": 25, "start_file_pos": 100, "end_file_pos": 120, "fixes": [], "fixable": false},
      {"code": "LT12", "description": "Files must end with a single trailing newline.", "line_no": 12, "line_pos": 1, "end_line_no": 12, "end_line_pos": 45, "start_file_pos": 200, "end_file_pos": 200, "fixes": [{"edit_type": "create_after", "content": "\n"}], "fixable": true}
    ]
  },
  {
    "filepath": "models/marts/fct_orders.sql",
    "violations": [
      {"code": "LT09", "description": "Select wildcard (*) used in select statement. Use explicit column names instead.", "line_no": 1, "line_pos": 1, "end_line_no": 1, "end_line_pos": 7, "start_file_pos": 0, "end_file_pos": 6, "fixes": [], "fixable": false},
      {"code": "RF04", "description": "Column name is a reserved word in one or more dialects.", "line_no": 3, "line_pos": 1, "end_line_no": 3, "end_line_pos": 30, "start_file_pos": 100, "end_file_pos": 110, "fixes": [], "fixable": false}
    ]
  }
])j";
  const std::string result = filter_sqlfluff_lint_json(input);
  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(result);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_TRUE(savings >= 20.0) << fmt::format(
      "SQLFluff filter: expected ≥20% savings, got {:.1f}% (in={} out={})", savings, input_tokens,
      output_tokens);
}

}  // namespace
