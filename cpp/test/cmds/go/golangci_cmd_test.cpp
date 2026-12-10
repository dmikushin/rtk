// Tests for cpp/src/cmds/go/golangci_cmd.cpp, ported from `#[cfg(test)] mod tests` in
// src/cmds/go/golangci_cmd.rs.
#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

#include "cmds/go/golangci_cmd.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/tracking.hpp"
#include "support/fixture.hpp"

using namespace rtk::cmds::go::golangci_cmd;  // NOLINT: `use super::*;`
using namespace rtk::cmds::go::golangci_cmd::detail;

namespace {

std::vector<std::string> vec(const std::vector<std::string_view>& items) {
  return std::vector<std::string>(items.begin(), items.end());
}

}  // namespace

TEST(GolangciCmd, test_filter_golangci_no_issues) {
  const std::string output = R"({"Issues":[]})";
  const std::string result = filter_golangci_json(output, 1);
  EXPECT_TRUE(rtk::str::contains(result, "golangci-lint"));
  EXPECT_TRUE(rtk::str::contains(result, "No issues found"));
}

TEST(GolangciCmd, test_filter_golangci_with_issues) {
  const std::string output = R"({
  "Issues": [
    {
      "FromLinter": "errcheck",
      "Text": "Error return value not checked",
      "Pos": {"Filename": "main.go", "Line": 42, "Column": 5}
    },
    {
      "FromLinter": "errcheck",
      "Text": "Error return value not checked",
      "Pos": {"Filename": "main.go", "Line": 50, "Column": 10}
    },
    {
      "FromLinter": "gosimple",
      "Text": "Should use strings.Contains",
      "Pos": {"Filename": "utils.go", "Line": 15, "Column": 2}
    }
  ]
})";

  const std::string result = filter_golangci_json(output, 1);
  EXPECT_TRUE(rtk::str::contains(result, "3 issues"));
  EXPECT_TRUE(rtk::str::contains(result, "2 files"));
  EXPECT_TRUE(rtk::str::contains(result, "errcheck"));
  EXPECT_TRUE(rtk::str::contains(result, "gosimple"));
  EXPECT_TRUE(rtk::str::contains(result, "main.go"));
  EXPECT_TRUE(rtk::str::contains(result, "utils.go"));
}

TEST(GolangciCmd, test_compact_path) {
  EXPECT_EQ(compact_path("/Users/foo/project/pkg/handler/server.go"), "pkg/handler/server.go");
  EXPECT_EQ(compact_path("/home/user/app/cmd/main/main.go"), "cmd/main/main.go");
  EXPECT_EQ(compact_path("/project/internal/config/loader.go"), "internal/config/loader.go");
  EXPECT_EQ(compact_path("relative/file.go"), "file.go");
}

TEST(GolangciCmd, test_parse_version_v1_format) {
  EXPECT_EQ(parse_major_version("golangci-lint version 1.59.1"), 1u);
}

TEST(GolangciCmd, test_parse_version_v2_format) {
  EXPECT_EQ(parse_major_version(
                "golangci-lint has version 2.10.0 built with go1.26.0 from 95dcb68a on "
                "2026-02-17T13:05:51Z"),
            2u);
}

/// A `go install` build of v1 prints the version `v`-prefixed while the same
/// build of v2 does not, so neither spelling may decide the major version.
TEST(GolangciCmd, test_parse_version_tolerates_v_prefix) {
  EXPECT_EQ(parse_major_version("golangci-lint has version v1.64.8 built with go1.27.0 from (unknown)"),
            1u);
  EXPECT_EQ(parse_major_version("golangci-lint has version v2.13.2 built with go1.27.0 from (unknown)"),
            2u);
}

TEST(GolangciCmd, test_parse_version_empty_returns_1) { EXPECT_EQ(parse_major_version(""), 1u); }

TEST(GolangciCmd, test_parse_version_malformed_returns_1) {
  EXPECT_EQ(parse_major_version("not a version string"), 1u);
}

/// `Invocation::FilteredRun { global_args, run_args }`, as the Rust expectations spell it.
Invocation filtered_run(const std::vector<std::string_view>& global_args,
                        const std::vector<std::string_view>& run_args) {
  return Invocation::FilteredRun{RunInvocation{vec(global_args), vec(run_args)}};
}

TEST(GolangciCmd, test_classify_invocation_run_uses_filtered_path) {
  EXPECT_TRUE(classify_invocation(vec({"run", "./..."})) == filtered_run({}, {"./..."}));
}

TEST(GolangciCmd, test_classify_invocation_with_global_flag_value_uses_filtered_path) {
  EXPECT_TRUE(classify_invocation(vec({"--color", "never", "run", "./..."})) ==
              filtered_run({"--color", "never"}, {"./..."}));
}

TEST(GolangciCmd, test_classify_invocation_with_short_global_flag_uses_filtered_path) {
  EXPECT_TRUE(classify_invocation(vec({"-v", "run", "./..."})) == filtered_run({"-v"}, {"./..."}));
}

TEST(GolangciCmd, test_classify_invocation_with_short_flag_separate_value_uses_filtered_path) {
  // -c takes a separate-token value; its value ("foo.yml") must not be mistaken for
  // the subcommand.
  EXPECT_TRUE(classify_invocation(vec({"-c", "foo.yml", "run", "./..."})) ==
              filtered_run({"-c", "foo.yml"}, {"./..."}));
}

TEST(GolangciCmd, test_classify_invocation_dashdash_before_subcommand_is_passthrough) {
  // `--` ends option parsing before any subcommand was found; golangci-lint's own
  // parser gets to decide what follows, not rtk's filter.
  EXPECT_TRUE(classify_invocation(vec({"--", "run"})) == Invocation::Passthrough{});
}

TEST(GolangciCmd, test_classify_invocation_bare_dash_before_subcommand_uses_filtered_path) {
  // Regression: a bare "-" (e.g. a stdin placeholder) is unrecognized-flag-like, not a
  // stopping condition -- must not be mistaken for "no subcommand found."
  EXPECT_TRUE(classify_invocation(vec({"-", "run", "./..."})) == filtered_run({"-"}, {"./..."}));
}

TEST(GolangciCmd, test_classify_invocation_with_inline_value_flag_uses_filtered_path) {
  EXPECT_TRUE(classify_invocation(vec({"--color=never", "run", "./..."})) ==
              filtered_run({"--color=never"}, {"./..."}));
}

TEST(GolangciCmd, test_classify_invocation_with_inline_config_flag_uses_filtered_path) {
  EXPECT_TRUE(classify_invocation(vec({"--config=foo.yml", "run", "./..."})) ==
              filtered_run({"--config=foo.yml"}, {"./..."}));
}

TEST(GolangciCmd, test_classify_invocation_bare_command_is_passthrough) {
  EXPECT_TRUE(classify_invocation(std::vector<std::string>{}) == Invocation::Passthrough{});
}

TEST(GolangciCmd, test_classify_invocation_version_flag_is_passthrough) {
  EXPECT_TRUE(classify_invocation(vec({"--version"})) == Invocation::Passthrough{});
}

TEST(GolangciCmd, test_classify_invocation_version_subcommand_is_passthrough) {
  EXPECT_TRUE(classify_invocation(vec({"version"})) == Invocation::Passthrough{});
}

TEST(GolangciCmd, test_build_filtered_args_does_not_duplicate_run) {
  RunInvocation invocation;
  invocation.global_args = std::vector<std::string>();
  invocation.run_args = std::vector<std::string>{"./..."};

  EXPECT_EQ(build_filtered_args(invocation, 2),
            vec({"run", "--output.json.path", "stdout", "./..."}));
}

TEST(GolangciCmd, test_has_output_flag_ignores_positional_after_dashdash) {
  // Regression: a positional argument literally named "--out-format" after `--` (e.g.
  // a package path to lint) must not be mistaken for the real flag.
  EXPECT_FALSE(has_output_flag(vec({"./...", "--", "--out-format"})));
  EXPECT_TRUE(has_output_flag(vec({"--out-format=json"})));
  EXPECT_TRUE(has_output_flag(vec({"--output.json.path"})));
}

TEST(GolangciCmd, test_has_output_flag_sees_every_output_destination) {
  // golangci-lint 2.x has one --output.<format>.path per format; RTK injecting a second
  // sink makes it write two reports to stdout and the JSON parse then fails.
  for (const std::string_view flag :
       {"--output.text.path", "--output.tab.path", "--output.sarif.path",
        "--output.checkstyle.path", "--output.code-climate.path", "--output.html.path",
        "--output.junit-xml.path", "--output.teamcity.path", "--output.json.path"}) {
    EXPECT_TRUE(has_output_flag(vec({flag, "stdout"}))) << flag << " is a user-chosen destination";
  }
  EXPECT_FALSE(has_output_flag(vec({"--tests"})));
}

TEST(GolangciCmd, test_has_output_flag_sees_the_json_sink_whatever_its_destination) {
  // golangci takes one path per format, so a json sink sent to a file still leaves RTK
  // none of its own; another format's file sink takes nothing from stdout.
  EXPECT_TRUE(has_output_flag(vec({"--output.json.path", "report.json"})));
  EXPECT_FALSE(has_output_flag(vec({"--output.text.path", "report.txt"})));
}

TEST(GolangciCmd, test_run_level_value_flags_swallow_their_own_values) {
  // `-e '--out-format'` is 1.x's --exclude pattern, not an output flag.
  EXPECT_FALSE(has_output_flag(vec({"-e", "--out-format"})));
  EXPECT_FALSE(has_output_flag(vec({"--concurrency", "--output.json.path"})));
}

TEST(GolangciCmd, test_has_output_flag_does_not_misread_a_run_level_flags_value) {
  // --path-prefix's separate-token value must not be misdetected as the real output flag.
  EXPECT_FALSE(has_output_flag(vec({"--path-prefix", "--output.json.path"})));
  EXPECT_FALSE(has_output_flag(vec({"--disable", "errcheck"})));
  EXPECT_FALSE(has_output_flag(vec({"--timeout", "30s"})));
}

TEST(GolangciCmd, test_clustered_short_flag_does_not_swallow_the_subcommand) {
  // Cobra rejects a value-taking shorthand inside a cluster ("unknown shorthand flag:
  // 'c' in -c", golangci-lint 2.13.1), so reading `-Egosec`'s trailing `c` as --config
  // and eating `run` lost the subcommand and with it all filtering.
  EXPECT_EQ(find_subcommand_index(vec({"-Egosec", "run"})), std::optional<size_t>(1));

  // Solo, it still takes its value -- that spelling golangci-lint does accept.
  EXPECT_EQ(find_subcommand_index(vec({"-c", "cfg.yml", "run"})), std::optional<size_t>(2));

  // And the attached spelling is untouched by the solo-only rule.
  EXPECT_EQ(find_subcommand_index(vec({"-cCfg.yml", "run"})), std::optional<size_t>(1));
}

TEST(GolangciCmd, test_golangci_run_grammar_links_out_format_separate_token_value) {
  // --out-format is a v1-only legacy flag; its value must still link, not tokenize as an
  // unlinked Positional.
  const std::vector<std::string> args = vec({"--out-format", "json"});
  const std::vector<rtk::core::arg_tokenizer::Token> tokens =
      rtk::core::arg_tokenizer::tokenize_grammar(args, RUN_GRAMMAR);
  ASSERT_FALSE(tokens.empty());
  EXPECT_TRUE(tokens[0].linked.has_value()) << "\"json\" must link to --out-format";
}

TEST(GolangciCmd, test_filter_golangci_v2_fields_parse_cleanly) {
  // v2 JSON includes Severity, SourceLines, Offset — must not panic
  const std::string output = R"({
  "Issues": [
    {
      "FromLinter": "errcheck",
      "Text": "Error return value not checked",
      "Severity": "error",
      "SourceLines": ["    if err := foo(); err != nil {"],
      "Pos": {"Filename": "main.go", "Line": 42, "Column": 5, "Offset": 1024}
    }
  ]
})";
  const std::string result = filter_golangci_json(output, 2);
  EXPECT_TRUE(rtk::str::contains(result, "errcheck"));
  EXPECT_TRUE(rtk::str::contains(result, "main.go"));
}

TEST(GolangciCmd, test_filter_v2_shows_source_lines) {
  const std::string output = R"({
  "Issues": [
    {
      "FromLinter": "errcheck",
      "Text": "Error return value not checked",
      "Severity": "error",
      "SourceLines": ["    if err := foo(); err != nil {"],
      "Pos": {"Filename": "main.go", "Line": 42, "Column": 5, "Offset": 0}
    }
  ]
})";
  const std::string result = filter_golangci_json(output, 2);
  EXPECT_TRUE(rtk::str::contains(result, "→")) << "v2 should show source line with → prefix";
  EXPECT_TRUE(rtk::str::contains(result, "if err := foo()"));
}

TEST(GolangciCmd, test_filter_v1_does_not_show_source_lines) {
  const std::string output = R"({
  "Issues": [
    {
      "FromLinter": "errcheck",
      "Text": "Error return value not checked",
      "Severity": "error",
      "SourceLines": ["    if err := foo(); err != nil {"],
      "Pos": {"Filename": "main.go", "Line": 42, "Column": 5, "Offset": 0}
    }
  ]
})";
  const std::string result = filter_golangci_json(output, 1);
  EXPECT_FALSE(rtk::str::contains(result, "→")) << "v1 should not show source lines";
}

TEST(GolangciCmd, test_filter_v2_empty_source_lines_graceful) {
  const std::string output = R"({
  "Issues": [
    {
      "FromLinter": "errcheck",
      "Text": "Error return value not checked",
      "Severity": "",
      "SourceLines": [],
      "Pos": {"Filename": "main.go", "Line": 42, "Column": 5, "Offset": 0}
    }
  ]
})";
  const std::string result = filter_golangci_json(output, 2);
  EXPECT_TRUE(rtk::str::contains(result, "errcheck"));
  EXPECT_FALSE(rtk::str::contains(result, "→"))
      << "no source line to show, should degrade gracefully";
}

TEST(GolangciCmd, test_filter_v2_source_line_truncated_to_80_chars) {
  const std::string long_line = rtk::str::repeat("x", 120);
  const std::string output = fmt::format(
      R"({{
  "Issues": [
    {{
      "FromLinter": "lll",
      "Text": "line too long",
      "Severity": "",
      "SourceLines": ["{}"],
      "Pos": {{"Filename": "main.go", "Line": 1, "Column": 1, "Offset": 0}}
    }}
  ]
}})",
      long_line);
  const std::string result = filter_golangci_json(output, 2);
  // Content truncated at 80 chars; prefix "      → " = 10 bytes (6 spaces + 3-byte arrow + space)
  // Total line max = 80 + 10 = 90 bytes
  for (const std::string_view line : rtk::str::lines(result)) {
    if (rtk::str::starts_with(rtk::str::trim_start(line), "→")) {
      EXPECT_LE(line.size(), 90u) << "source line too long: " << line.size();
    }
  }
}

TEST(GolangciCmd, test_filter_v2_source_line_truncated_non_ascii) {
  // Japanese characters are 3 bytes each; 30 chars = 90 bytes > 80 bytes naive slice would panic
  const std::string long_line = rtk::str::repeat("日", 30);  // 30 chars, 90 bytes
  const std::string output = fmt::format(
      R"({{
  "Issues": [
    {{
      "FromLinter": "lll",
      "Text": "line too long",
      "Severity": "",
      "SourceLines": ["{}"],
      "Pos": {{"Filename": "main.go", "Line": 1, "Column": 1, "Offset": 0}}
    }}
  ]
}})",
      long_line);
  // Should not panic and output should be ≤ 80 chars
  const std::string result = filter_golangci_json(output, 2);
  for (const std::string_view line : rtk::str::lines(result)) {
    if (rtk::str::starts_with(rtk::str::trim_start(line), "→")) {
      const std::string_view content = rtk::str::trim(
          rtk::str::trim_start_matches(rtk::str::trim_start(line), "→"));
      EXPECT_LE(rtk::str::char_count(content), 80u) << "content chars: " << rtk::str::char_count(content);
    }
  }
}

TEST(GolangciCmd, test_filter_real_v2_clean_json) {
  const std::string raw = rtk::test::fixture("tests/fixtures/golangci_v2_clean_raw.json");
  const std::vector<std::string_view> lines = rtk::str::lines(raw);
  EXPECT_EQ(filter_golangci_json(lines.empty() ? std::string_view("") : lines[0], 2),
            "golangci-lint: No issues found");
}

TEST(GolangciCmd, test_filter_real_v2_issues_json) {
  const std::string raw = rtk::test::fixture("tests/fixtures/golangci_v2_issues_raw.json");
  const std::vector<std::string_view> lines = rtk::str::lines(raw);
  const std::string filtered = filter_golangci_json(lines.empty() ? std::string_view("") : lines[0], 2);

  EXPECT_TRUE(rtk::str::contains(filtered, "golangci-lint: 6 issues in 1 files"));
  EXPECT_TRUE(rtk::str::contains(filtered, "errcheck (3x)"));
  EXPECT_TRUE(rtk::str::contains(filtered, "ineffassign (3x)"));
  EXPECT_TRUE(rtk::str::contains(filtered, "main.go"));
}

TEST(GolangciCmd, test_real_v2_issues_token_savings) {
  const std::string raw = rtk::test::fixture("tests/fixtures/golangci_v2_issues_raw.json");
  // v2 puts the JSON on the first line and may print text after it; measure
  // against the slice the filter is actually handed, not the whole file.
  const std::vector<std::string_view> lines = rtk::str::lines(raw);
  const std::string_view json = lines.empty() ? std::string_view("") : lines[0];
  const std::string filtered = filter_golangci_json(json, 2);
  // golangci-lint emits its JSON on a single line, so whitespace-word counting
  // measures indentation rather than content. Use the estimator RTK bills with.
  const double raw_tokens = static_cast<double>(rtk::core::tracking::estimate_tokens(json));
  const double filtered_tokens = static_cast<double>(rtk::core::tracking::estimate_tokens(filtered));
  const double savings = 100.0 - (filtered_tokens / raw_tokens * 100.0);

  EXPECT_GE(savings, 60.0) << fmt::format("expected >=60% savings, got {:.1f}%", savings);
}

/// The filter always has something to say about its input. Whether that is worth
/// printing is the guard's call, not an empty return here.
TEST(GolangciCmd, test_filter_never_silent_on_go127_load_error) {
  const std::string stderr_text = rtk::test::fixture("tests/fixtures/golangci_v1_go127_error_stderr.txt");

  const std::vector<std::pair<std::string, std::string>> inputs = {
      {"empty stdout", ""},
      {"whitespace", "   \n  "},
      {"error text on stdout", stderr_text},
      {"truncated json", "{\"Issues\": ["},
  };
  for (const auto& [label, input] : inputs) {
    for (const uint32_t version : {1u, 2u}) {
      const std::string filtered = filter_golangci_json(input, version);
      EXPECT_FALSE(rtk::str::trim(filtered).empty())
          << "filter went silent on " << label << " (v" << version << ")";
    }
  }
}

TEST(GolangciCmd, test_global_grammar_matches_its_table) {
  const std::vector<rtk::core::arg_tokenizer::TakesValueRow> table = {
      rtk::core::arg_tokenizer::TakesValueRow{
          rtk::core::arg_tokenizer::TokenKind::Long,
          std::vector<std::string_view>{"color", "config", "cpu-profile-path", "mem-profile-path",
                                        "trace-path"},
          ValueSpec::value()},
      rtk::core::arg_tokenizer::TakesValueRow{rtk::core::arg_tokenizer::TokenKind::Short,
                                              std::vector<std::string_view>{"c"},
                                              ValueSpec::solo_only()},
  };
  rtk::core::arg_tokenizer::assert_takes_value_table(GLOBAL_GRAMMAR, table);
}

TEST(GolangciCmd, test_run_grammar_matches_its_table) {
  const std::vector<rtk::core::arg_tokenizer::TakesValueRow> table = {
      rtk::core::arg_tokenizer::TakesValueRow{
          rtk::core::arg_tokenizer::TokenKind::Long,
          std::vector<std::string_view>{
              // Global flags, valid after `run` too.
              "color",
              "config",
              "cpu-profile-path",
              "mem-profile-path",
              "trace-path",
              // Output sinks.
              "output.checkstyle.path",
              "output.code-climate.path",
              "output.html.path",
              "output.json.path",
              "output.junit-xml.path",
              "output.sarif.path",
              "output.tab.path",
              "output.teamcity.path",
              "output.text.path",
              // `run`'s own.
              "build-tags",
              "concurrency",
              "default",
              "disable",
              "enable",
              "enable-only",
              "issues-exit-code",
              "max-issues-per-linter",
              "max-same-issues",
              "modules-download-mode",
              "new-from-merge-base",
              "new-from-patch",
              "new-from-rev",
              "out-format",
              "path-mode",
              "path-prefix",
              "deadline",
              "exclude",
              "presets",
              "skip-dirs",
              "skip-files",
              "timeout",
          },
          ValueSpec::value()},
      rtk::core::arg_tokenizer::TakesValueRow{
          rtk::core::arg_tokenizer::TokenKind::Short,
          std::vector<std::string_view>{"c", "D", "E", "e", "j", "p"},
          ValueSpec::solo_only()},
  };
  rtk::core::arg_tokenizer::assert_takes_value_table(RUN_GRAMMAR, table);
}
