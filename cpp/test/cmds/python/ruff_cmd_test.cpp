// Tests for cpp/src/cmds/python/ruff_cmd.cpp, translated from the `#[cfg(test)] mod tests`
// block of src/cmds/python/ruff_cmd.rs.
#include "cmds/python/ruff_cmd.hpp"

#include "compat/json.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/config.hpp"
#include "core/truncate.hpp"
#include "support/fixture.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using rtk::cmds::python::ruff_cmd::detail::RUFF_GLOBAL_GRAMMAR;
using rtk::cmds::python::ruff_cmd::detail::RUFF_SUBCOMMANDS;
using rtk::cmds::python::ruff_cmd::detail::RuffRoute;
using rtk::cmds::python::ruff_cmd::detail::compact_path;
using rtk::cmds::python::ruff_cmd::detail::filter_ruff_output;
using rtk::cmds::python::ruff_cmd::detail::is_analyze_graph_invocation;
using rtk::cmds::python::ruff_cmd::detail::plan_ruff_command;
using rtk::cmds::python::ruff_cmd::detail::route_ruff_args;
using rtk::cmds::python::ruff_cmd::filter_ruff_check_json;
using rtk::cmds::python::ruff_cmd::filter_ruff_format;

constexpr size_t CAP_WARNINGS = rtk::core::truncate::CAP_WARNINGS;

std::vector<std::string> owned(const std::vector<std::string_view>& args) {
  std::vector<std::string> out;
  out.reserve(args.size());
  for (std::string_view a : args) out.emplace_back(a);
  return out;
}

void assert_plan(const std::vector<std::string_view>& args,
                 const std::vector<std::string_view>& expected) {
  EXPECT_EQ(plan_ruff_command(owned(args)), owned(expected))
      << "plan for {..} (see the case above)";
}

TEST(ruff_cmd, test_global_grammar_matches_its_table) {
  using namespace rtk::core::arg_tokenizer;
  const std::vector<std::string_view> long_value_names = {"color", "config"};
  const std::vector<std::string_view> long_bool_names = {"isolated", "quiet", "silent", "verbose"};
  const std::vector<std::string_view> short_bool_names = {"q", "s", "v"};
  const std::vector<TakesValueRow> rows = {
      TakesValueRow{TokenKind::Long, long_value_names, ValueSpec::value()},
      TakesValueRow{TokenKind::Long, long_bool_names, std::nullopt},
      TakesValueRow{TokenKind::Short, short_bool_names, std::nullopt},
  };
  assert_takes_value_table(RUFF_GLOBAL_GRAMMAR, rows);
}

TEST(ruff_cmd, known_ruff_subcommands_do_not_route_through_check) {
  for (std::string_view subcommand : RUFF_SUBCOMMANDS) {
    const std::vector<std::string> args{std::string(subcommand)};
    EXPECT_EQ(route_ruff_args(args).check() != nullptr, subcommand == "check")
        << "unexpected routing for ruff " << subcommand;
  }
}

/// `known_ruff_subcommands_do_not_route_through_check` iterates the constant, so it
/// cannot catch an entry going missing. This pins the list against `ruff --help`.
TEST(ruff_cmd, ruff_subcommands_cover_the_ruff_cli) {
  const std::vector<std::string_view> expected = {
      "analyze", "check", "clean", "config", "format",
      "generate-shell-completion", "help", "linter", "rule", "server", "version"};
  ASSERT_EQ(std::size(RUFF_SUBCOMMANDS), expected.size());
  for (size_t i = 0; i < expected.size(); i++) {
    EXPECT_EQ(RUFF_SUBCOMMANDS[i], expected[i]);
  }
}

TEST(ruff_cmd, paths_and_explicit_check_route_through_check) {
  assert_plan({}, {"check", "--output-format=json", "."});
  assert_plan({"check", "."}, {"check", "--output-format=json", "."});
  assert_plan({"src"}, {"check", "--output-format=json", "src"});
  assert_plan({"pyproject.toml"}, {"check", "--output-format=json", "pyproject.toml"});
}

TEST(ruff_cmd, top_level_flags_are_not_misclassified_as_paths) {
  assert_plan({"--version"}, {"--version"});
  assert_plan({"--help"}, {"--help"});
  assert_plan({"-V"}, {"-V"});
  assert_plan({"-h"}, {"-h"});
}

TEST(ruff_cmd, flag_first_implicit_check_routes_to_check) {
  assert_plan({"--select", "F401", "src"}, {"check", "--output-format=json", "--select", "F401", "src"});
  assert_plan({"--fix", "src"}, {"check", "--output-format=json", "--fix", "src"});
  assert_plan({"-q", "src"}, {"check", "--output-format=json", "-q", "src"});
}

TEST(ruff_cmd, flag_only_implicit_check_routes_to_check) {
  assert_plan({"--fix"}, {"check", "--output-format=json", "--fix", "."});
  assert_plan({"--statistics"}, {"check", "--output-format=json", "--statistics", "."});
}

TEST(ruff_cmd, analyze_graph_preserves_large_json_output) {
  const std::string raw = rtk::test::fixture("tests/fixtures/ruff_analyze_graph_raw.json");
  ASSERT_GT(raw.size(), rtk::core::config::limits().passthrough_max_chars);

  const std::vector<std::string> args = {"analyze", "graph"};
  const std::string result = filter_ruff_output(args, raw);

  EXPECT_EQ(result, std::string(rtk::str::trim(raw)));
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(result);
  EXPECT_TRUE(parsed.is_ok()) << "analyze graph output must remain valid JSON";
}

/// Only invocations starting `analyze graph` are exempt from the passthrough cap:
/// `analyze help graph` and every other passthrough subcommand still get it.
TEST(ruff_cmd, only_analyze_graph_skips_the_passthrough_cap) {
  EXPECT_TRUE(is_analyze_graph_invocation(owned({"analyze", "graph"})));
  EXPECT_TRUE(is_analyze_graph_invocation(
      owned({"analyze", "graph", "--direction", "dependents", "src"})));
  EXPECT_FALSE(is_analyze_graph_invocation(owned({"analyze", "help", "graph"})));
  EXPECT_FALSE(is_analyze_graph_invocation(owned({"rule", "E501"})));

  const std::string raw = rtk::test::fixture("tests/fixtures/ruff_rule_e501_raw.txt");
  ASSERT_GT(raw.size(), rtk::core::config::limits().passthrough_max_chars);
  const std::string result = filter_ruff_output(owned({"rule", "E501"}), raw);
  EXPECT_TRUE(rtk::str::ends_with(result, "...")) << "rule output must be a capped prefix";
}

TEST(ruff_cmd, test_filter_ruff_check_no_issues) {
  const std::string output = "[]";
  const std::string result = filter_ruff_check_json(output);
  EXPECT_TRUE(result.find("Ruff") != std::string::npos);
  EXPECT_TRUE(result.find("No issues found") != std::string::npos);
}

TEST(ruff_cmd, repeated_descriptions_are_listed_once_in_visible_top_rules) {
  const std::string input = R"([
            {"code":"F401","message":"`os` imported but unused","location":{"row":1,"column":8},"filename":"/project/src/a.py","fix":null},
            {"code":"F401","message":"`os` imported but unused","location":{"row":2,"column":8},"filename":"/project/src/b.py","fix":null}
        ])";
  const std::string out = filter_ruff_check_json(input);
  const std::optional<std::pair<std::string_view, std::string_view>> split =
      rtk::str::split_once(out, "Violations:\n");
  ASSERT_TRUE(split.has_value()) << "detail section";
  const std::string_view summary = split->first;
  const std::string_view detail = split->second;
  EXPECT_TRUE(summary.find("F401 (2x): `os` imported but unused") != std::string_view::npos)
      << out;
  EXPECT_EQ(rtk::str::matches_count(out, "`os` imported but unused"), 1u) << out;
  EXPECT_TRUE(detail.find("src/a.py:1:8 F401") != std::string_view::npos);
  EXPECT_TRUE(detail.find("src/b.py:2:8 F401") != std::string_view::npos);
}

TEST(ruff_cmd, distinct_messages_for_one_rule_stay_attached_to_their_locations) {
  const std::string input = R"([
            {"code":"F401","message":"`os` imported but unused","location":{"row":1,"column":8},"filename":"/project/src/a.py","fix":null},
            {"code":"F401","message":"`sys` imported but unused","location":{"row":2,"column":8},"filename":"/project/src/a.py","fix":null}
        ])";
  const std::string out = filter_ruff_check_json(input);
  EXPECT_TRUE(out.find("src/a.py:1:8 F401 `os` imported but unused") != std::string::npos);
  EXPECT_TRUE(out.find("src/a.py:2:8 F401 `sys` imported but unused") != std::string::npos);
}

TEST(ruff_cmd, descriptions_for_rules_outside_the_summary_cap_stay_in_details) {
  rtk::json::Value diagnostics = rtk::json::Value::array();
  for (size_t i = 0; i <= CAP_WARNINGS; i++) {
    rtk::json::Value diag = rtk::json::Value::object();
    diag["code"] = fmt::format("RULE{:02}", i);
    diag["message"] = fmt::format("Distinct diagnostic {}", i);
    diag["location"] = rtk::json::Value{{"row", i + 1}, {"column", 1}};
    diag["filename"] = "src/a.py";
    diag["fix"] = nullptr;
    diagnostics.push_back(diag);
  }
  const std::string out = filter_ruff_check_json(rtk::json::to_string(diagnostics));
  const std::optional<std::pair<std::string_view, std::string_view>> split =
      rtk::str::split_once(out, "Violations:\n");
  ASSERT_TRUE(split.has_value()) << "detail section";
  EXPECT_TRUE(split->second.find("RULE10 Distinct diagnostic 10") != std::string_view::npos)
      << out;
}

TEST(ruff_cmd, real_repeated_diagnostics_keep_locations_and_reduce_output) {
  // Captured from Ruff 0.16.6:
  // `ruff check --isolated --select F401,E701 --output-format=json src/four.py`
  // where four.py imports os and has two one-line if statements. Only
  // the machine-specific filename prefix was normalized to /fixture.
  const std::string input = rtk::test::fixture("tests/fixtures/ruff_check_repeated_raw.json");
  const std::string out = filter_ruff_check_json(input);
  EXPECT_EQ(rtk::str::matches_count(out, "Multiple statements on one line (colon)"), 1u);
  EXPECT_EQ(rtk::str::matches_count(out, "`os` imported but unused"), 1u);
  for (std::string_view location :
       {"src/four.py:1:8 F401", "src/four.py:3:8 E701", "src/four.py:4:9 E701"}) {
    EXPECT_TRUE(out.find(location) != std::string::npos) << out;
  }
  EXPECT_TRUE(out.find("3 issues in 1 files (1 fixable)") != std::string::npos) << out;
  EXPECT_TRUE(out.size() * 100 <= input.size() * 80) << "must save at least 20%";
  for (int i = 0; i < 10; i++) {
    EXPECT_EQ(filter_ruff_check_json(input), out);
  }
}

TEST(ruff_cmd, tied_files_and_rules_are_listed_by_name) {
  // Captured from Ruff 0.16.6:
  // `ruff check --isolated --select ALL --output-format=json src` over
  // alpha.py, beta.py and gamma.py, each containing `import os, sys`, so
  // every file and every single-occurrence rule ties on its count. Only
  // the machine-specific filename prefix was normalized to /fixture.
  const std::string input = rtk::test::fixture("tests/fixtures/ruff_check_tied_raw.json");
  const std::string expected_rules =
      "Top rules:\n  F401 (6x)\n  CPY001 (3x): Missing copyright notice at top of file\n  D100 "
      "(3x): Missing docstring in public module\n  E401 (3x): Multiple imports on one line\n  "
      "I001 (3x): Import block is un-sorted or un-formatted\n";
  // Rust's trailing `\` also strips the next line's indentation; C++ keeps it, so the
  // continuation is written out here as the bytes Rust produces.
  const std::string expected_files =
      "Top files:\n\x20 src/alpha.py (6 issues)\n    F401 (2)\n    CPY001 (1)\n    D100 (1)\n"
      "\x20 src/beta.py (6 issues)\n    F401 (2)\n    CPY001 (1)\n    D100 (1)\n"
      "\x20 src/gamma.py (6 issues)\n    F401 (2)\n    CPY001 (1)\n    D100 (1)\n";
  // Each run hashes its maps differently; a count-only sort would pass
  // one run by luck but not ten.
  for (int i = 0; i < 10; i++) {
    const std::string out = filter_ruff_check_json(input);
    EXPECT_TRUE(out.find(expected_rules) != std::string::npos) << out;
    EXPECT_TRUE(out.find(expected_files) != std::string::npos) << out;
  }
}

TEST(ruff_cmd, long_shared_descriptions_are_truncated_in_top_rules) {
  // Captured from Ruff 0.16.6:
  // `ruff check --isolated --select F401 --output-format=json src` over two
  // modules importing the same long module name. Only the machine-specific
  // filename prefix was normalized to /fixture.
  const std::string input = rtk::test::fixture("tests/fixtures/ruff_check_long_message_raw.json");
  const std::string out = filter_ruff_check_json(input);
  EXPECT_TRUE(out.find(
                  "  F401 (2x): "
                  "`a_really_long_package_name_for_testing.with_a_long_submodule_name.and_yet_"
                  "another_module` import...\n") != std::string::npos)
      << out;
  EXPECT_FALSE(out.find("imported but unused") != std::string::npos) << out;
  EXPECT_TRUE(out.find("  src/pkg_a/mod.py:1:8 F401\n") != std::string::npos) << out;
  EXPECT_TRUE(out.find("  src/pkg_b/mod.py:1:8 F401\n") != std::string::npos) << out;
}

TEST(ruff_cmd, test_filter_ruff_check_with_issues) {
  const std::string output = R"j([
  {
    "code": "F401",
    "message": "`os` imported but unused",
    "location": {"row": 1, "column": 8},
    "end_location": {"row": 1, "column": 10},
    "filename": "src/main.py",
    "fix": {"applicability": "safe"}
  },
  {
    "code": "F401",
    "message": "`sys` imported but unused",
    "location": {"row": 2, "column": 8},
    "end_location": {"row": 2, "column": 11},
    "filename": "src/main.py",
    "fix": null
  },
  {
    "code": "E501",
    "message": "Line too long (100 > 88 characters)",
    "location": {"row": 10, "column": 89},
    "end_location": {"row": 10, "column": 100},
    "filename": "src/utils.py",
    "fix": null
  }
])j";
  const std::string result = filter_ruff_check_json(output);
  EXPECT_TRUE(result.find("3 issues") != std::string::npos);
  EXPECT_TRUE(result.find("2 files") != std::string::npos);
  EXPECT_TRUE(result.find("1 fixable") != std::string::npos);
  EXPECT_TRUE(result.find("F401") != std::string::npos);
  EXPECT_TRUE(result.find("E501") != std::string::npos);
  EXPECT_TRUE(result.find("main.py") != std::string::npos);
  EXPECT_TRUE(result.find("utils.py") != std::string::npos);
  EXPECT_TRUE(result.find("Violations:") != std::string::npos) << "Violations section missing";
  EXPECT_TRUE(result.find("1:8") != std::string::npos) << "line:col location missing";
}

TEST(ruff_cmd, test_filter_ruff_format_all_formatted) {
  const std::string output = "5 files left unchanged";
  const std::string result = filter_ruff_format(output);
  EXPECT_TRUE(result.find("Ruff format") != std::string::npos);
  EXPECT_TRUE(result.find("All files formatted correctly") != std::string::npos);
}

TEST(ruff_cmd, test_filter_ruff_format_needs_formatting) {
  const std::string output = R"(Would reformat: src/main.py
Would reformat: tests/test_utils.py
2 files would be reformatted, 3 files left unchanged)";
  const std::string result = filter_ruff_format(output);
  EXPECT_TRUE(result.find("2 files need formatting") != std::string::npos);
  EXPECT_TRUE(result.find("main.py") != std::string::npos);
  EXPECT_TRUE(result.find("test_utils.py") != std::string::npos);
  EXPECT_TRUE(result.find("3 files already formatted") != std::string::npos);
}

TEST(ruff_cmd, test_filter_ruff_check_caps_violations_and_emits_hint) {
  // Mirror ruff's pretty-printed JSON shape so the input-vs-output
  // comparison reflects what a real `ruff check --output-format=json` emits.
  std::vector<std::string> diags;
  for (int i = 0; i < 200; i++) {
    diags.push_back(fmt::format(
        "  {{\n    \"code\": \"F401\",\n    \"message\": \"`module_{}` imported but "
        "unused\",\n    \"location\": {{\"row\": {}, \"column\": 4}},\n    \"end_location\": "
        "{{\"row\": {}, \"column\": 20}},\n    \"filename\": "
        "\"/Users/dev/project/src/feature_{}.py\",\n    \"fix\": null\n  }}",
        i, i, i, i));
  }
  const std::string json = fmt::format("[\n{}\n]", rtk::str::join(diags, ",\n"));
  const std::string result = filter_ruff_check_json(json);

  std::string_view in_section;
  if (std::optional<std::pair<std::string_view, std::string_view>> split =
          rtk::str::split_once(result, "Violations:")) {
    in_section = split->second;
  }
  size_t listed = 0;
  for (std::string_view line : rtk::str::lines(in_section)) {
    if (rtk::str::starts_with(rtk::str::trim(line), "src/")) listed++;
  }
  EXPECT_TRUE(listed <= 50) << "violations cap not enforced: got " << listed;
  EXPECT_TRUE(result.find("… +150 more") != std::string::npos)
      << "missing '+N more' indicator";

  const size_t raw_tokens = rtk::str::split_whitespace(json).size();
  const size_t out_tokens = rtk::str::split_whitespace(result).size();
  const double savings =
      100.0 - (static_cast<double>(out_tokens) / static_cast<double>(raw_tokens) * 100.0);
  EXPECT_TRUE(savings >= 60.0) << fmt::format("token savings dropped below 60%: {:.1f}%", savings);
}

TEST(ruff_cmd, test_compact_path) {
  EXPECT_EQ(compact_path("/Users/foo/project/src/main.py"), "src/main.py");
  EXPECT_EQ(compact_path("/home/user/app/lib/utils.py"), "lib/utils.py");
  EXPECT_EQ(compact_path("C:\\Users\\foo\\project\\tests\\test.py"), "tests/test.py");
  EXPECT_EQ(compact_path("relative/file.py"), "file.py");
}

TEST(ruff_cmd, ruff_routes_implicit_check_flags_before_paths) {
  // #3927: flags meant for `ruff check` used to bail into passthrough.
  assert_plan({"--select", "F401", "bad.py"}, {"check", "--output-format=json", "--select", "F401", "bad.py"});
  assert_plan({"-q", "clean.py"}, {"check", "--output-format=json", "-q", "clean.py"});
  assert_plan({"--statistics"}, {"check", "--output-format=json", "--statistics", "."});
  assert_plan({}, {"check", "--output-format=json", "."});
}

TEST(ruff_cmd, ruff_routes_explicit_check_and_drops_it_in_place) {
  assert_plan({"check", "a.py"}, {"check", "--output-format=json", "a.py"});
  assert_plan({"check"}, {"check", "--output-format=json", "."});
  // The reviewer case: an explicit `check` after a global flag must be
  // consumed at its actual position, not forwarded as a path.
  assert_plan({"--isolated", "check", "clean.py"}, {"check", "--output-format=json", "--isolated", "clean.py"});
  assert_plan({"--config", "ruff.toml", "check", "clean.py"},
              {"check", "--output-format=json", "--config", "ruff.toml", "clean.py"});
}

TEST(ruff_cmd, ruff_routes_global_option_values_not_subcommands) {
  // `ruff.toml` is `--config`'s value: the `format` that follows is the
  // subcommand and the whole invocation is forwarded verbatim.
  assert_plan({"--config", "ruff.toml", "format", "--check", "clean.py"},
              {"--config", "ruff.toml", "format", "--check", "clean.py"});
  // A top-level request keeps its place even after a value-taking option.
  assert_plan({"--config", "ruff.toml", "--version"}, {"--config", "ruff.toml", "--version"});
  assert_plan({"--version"}, {"--version"});
  assert_plan({"--config=ruff.toml", "clean.py"},
              {"check", "--output-format=json", "--config=ruff.toml", "clean.py"});
}

/// A check-only option before the first free positional makes the call
/// the implicit-check form: its value is never the subcommand and
/// nothing is removed (#3968 review item 1).
TEST(ruff_cmd, ruff_check_options_before_positionals_keep_their_values) {
  assert_plan({"--output-file", "check", "keep.py"},
              {"check", "--output-format=json", "--output-file", "check", "keep.py"});
  assert_plan({"--extend-exclude", "check", "src/pkg/bad.py"},
              {"check", "--output-format=json", "--extend-exclude", "check", "src/pkg/bad.py"});
  // `--extend-exclude config` used to end in an error on both sides.
  assert_plan({"--extend-exclude", "config", "src/pkg/bad.py"},
              {"check", "--output-format=json", "--extend-exclude", "config", "src/pkg/bad.py"});
}

TEST(ruff_cmd, ruff_routes_color_and_later_words_per_review) {
  // `--color` takes a value; the `check` after it is still explicit.
  assert_plan({"--color", "never", "check", "a.py"},
              {"check", "--output-format=json", "--color", "never", "a.py"});
  // ... and a later `format` is the effective subcommand.
  assert_plan({"--color", "never", "format", "--check", "a.py"},
              {"--color", "never", "format", "--check", "a.py"});
  // A path before a subcommand-named word keeps it a path.
  assert_plan({"src", "format"}, {"check", "--output-format=json", "src", "format"});
}

TEST(ruff_cmd, ruff_global_flags_keep_an_explicit_check) {
  for (std::string_view flag :
       {"--isolated", "--verbose", "--quiet", "--silent", "-v", "-q", "-s"}) {
    assert_plan({flag, "check", "a.py"}, {"check", "--output-format=json", flag, "a.py"});
  }
}

TEST(ruff_cmd, ruff_dashdash_and_clusters_route_per_review) {
  // A `--` that only global options precede goes to ruff untouched,
  // whatever follows it: ruff answers with its usage error.
  assert_plan({"--", "src"}, {"--", "src"});
  assert_plan({"--", "-h"}, {"--", "-h"});
  assert_plan({"--isolated", "--", "check"}, {"--isolated", "--", "check"});
  assert_plan({"--isolated", "--", "format"}, {"--isolated", "--", "format"});
  // A check-only option before the `--` keeps the implicit check.
  assert_plan({"--select", "F401", "--", "src"},
              {"check", "--output-format=json", "--select", "F401", "--", "src"});
  // Clustered help flags are top-level.
  assert_plan({"-qh"}, {"-qh"});
  // Help or version before a subcommand or a check option is ruff's
  // own answer, kept whole; after a check option it belongs to `check`.
  for (const std::vector<std::string_view>& args :
       std::vector<std::vector<std::string_view>>{{"-qh", "format"}, {"-Vn"}, {"--version", "--no-cache"}}) {
    EXPECT_TRUE(route_ruff_args(owned(args)).top_level() != nullptr);
  }
  assert_plan({"-qh", "check"}, {"-qh", "check"});
  assert_plan({"--version", "check", "a.py"}, {"--version", "check", "a.py"});
  assert_plan({"--version", "--no-cache"}, {"--version", "--no-cache"});
  assert_plan({"-Vn"}, {"-Vn"});
  assert_plan({"-nV"}, {"check", "--output-format=json", "-nV", "."});
  // A help request before a `--` stays a help request.
  assert_plan({"--help", "--", "path"}, {"--help", "--", "path"});
}

TEST(ruff_cmd, ruff_routes_user_output_format_without_json_injection) {
  assert_plan({"--output-format", "concise", "bad.py"}, {"check", "--output-format", "concise", "bad.py"});
  assert_plan({"--output-format=json", "bad.py"}, {"check", "--output-format=json", "bad.py"});
}

TEST(ruff_cmd, ruff_format_filter_only_for_the_effective_format_subcommand) {
  // `format` as the effective subcommand routes to the format filter.
  {
    const RuffRoute route = route_ruff_args(
        owned({"--config", "ruff.toml", "format", "--check", "a.py"}));
    ASSERT_TRUE(route.subcommand() != nullptr);
    EXPECT_EQ(route.subcommand()->at, 2u);
  }
  // `help format` is a help request, and `check ... format ...` is a
  // check invocation: neither routes to the format filter.
  {
    const RuffRoute route = route_ruff_args(owned({"help", "format"}));
    ASSERT_TRUE(route.subcommand() != nullptr);
    EXPECT_EQ(route.subcommand()->at, 0u);
  }
  {
    const RuffRoute route = route_ruff_args(owned({"check", "--format", "json"}));
    ASSERT_TRUE(route.check() != nullptr);
    EXPECT_EQ(route.check()->explicit_at, std::optional<size_t>(0));
  }
  // A path named `format.py` never matches a subcommand.
  {
    const RuffRoute route = route_ruff_args(owned({"format.py"}));
    ASSERT_TRUE(route.check() != nullptr);
    EXPECT_EQ(route.check()->explicit_at, std::nullopt);
  }
}

TEST(ruff_cmd, ruff_help_and_version_output_stay_complete) {
  // Pin the stdout bytes: help output longer than the bounded
  // passthrough must come back exactly as ruff printed it.
  const size_t max_chars = rtk::core::config::limits().passthrough_max_chars;
  std::string help;
  for (size_t i = 0; i < max_chars; i++) help += "usage: ruff help\n";
  EXPECT_EQ(filter_ruff_output(owned({"help", "format"}), help), std::string(rtk::str::trim(help)));
  EXPECT_EQ(filter_ruff_output(owned({"version"}), help), std::string(rtk::str::trim(help)));
  EXPECT_EQ(filter_ruff_output(owned({"--version"}), help), std::string(rtk::str::trim(help)));
  EXPECT_EQ(filter_ruff_output(owned({"--config", "ruff.toml", "--help"}), help),
            std::string(rtk::str::trim(help)));
}

TEST(ruff_cmd, ruff_other_subcommands_keep_the_bounded_passthrough) {
  const size_t max_chars = rtk::core::config::limits().passthrough_max_chars;
  std::string long_text;
  for (size_t i = 0; i < max_chars; i++) long_text += "rule F401: ";
  const std::string out = filter_ruff_output(owned({"rule", "F401"}), long_text);
  EXPECT_LT(out.size(), long_text.size());
  EXPECT_TRUE(rtk::str::ends_with(out, "..."));
}

TEST(ruff_cmd, ruff_output_filter_selects_by_route) {
  // Check runs keep the JSON summary.
  const std::string json =
      R"([{"code":"F401","message":"`os` imported but unused","location":{"row":1,"column":1},"end_location":{"row":1,"column":9},"filename":"dirty.py","fix":null}])";
  EXPECT_TRUE(filter_ruff_output(owned({"check", "dirty.py"}), json).find("F401") !=
              std::string::npos);
  // The format filter still serves effective format subcommands
  // (pre-0.16 wording; the ruff >= 0.16 shapes are #3965's scope).
  const std::string mixed =
      "Would reformat: dirty.py\n2 files would be reformatted, 3 files left unchanged";
  EXPECT_TRUE(filter_ruff_output(owned({"format", "--check", "dirty.py"}), mixed)
                  .find("1 files need formatting") != std::string::npos);
}

}  // namespace
