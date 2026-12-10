// Ported from the `#[cfg(test)] mod tests` of src/cmds/js/ng_cmd.rs.
#include "cmds/js/ng_cmd.hpp"

#include "compat/str.hpp"
#include "core/tracking.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <support/fixture.hpp>

namespace {

using rtk::cmds::js::ng_cmd::detail::filter_build;
using rtk::cmds::js::ng_cmd::detail::should_filter;

const std::string SUCCESS = rtk::test::fixture("tests/fixtures/ng_build/success.stdout.txt");
const std::string LAZY = rtk::test::fixture("tests/fixtures/ng_build/lazy-chunks.stdout.txt");

/// `fn filter_args(args: &[&str]) -> bool`
bool filter_args(const std::vector<std::string_view>& args) {
  std::vector<std::string> owned;
  for (const std::string_view arg : args) owned.emplace_back(arg);
  return should_filter(owned);
}

/// `{args:?}` of a `&[&str]`, as Rust's Debug prints it: `["build", "--watch"]`.
std::string debug_args(const std::vector<std::string_view>& args) {
  std::string out = "[";
  for (size_t i = 0; i < args.size(); ++i) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(args[i]);
  }
  out += "]";
  return out;
}

/// `{row:?}` of a `&str`.
std::string debug_str(std::string_view s) { return rtk::str::debug(s); }

}  // namespace

TEST(ng_cmd, only_default_build_is_filtered) {
  for (const std::vector<std::string_view>& args :
       std::vector<std::vector<std::string_view>>{
           {"build"},
           {"build", "app", "-c", "production"},
           {"build", "--", "--watch"},
       }) {
    EXPECT_TRUE(filter_args(args)) << debug_args(args);
  }
  for (const std::vector<std::string_view>& args :
       std::vector<std::vector<std::string_view>>{
           {},
           {"test"},
           {"serve"},
           {"b"},
           {"build", "--watch"},
           {"build", "--output-path", "--watch"},
           {"build", "--define", "--verbose"},
           {"build", "--configuration", "--help"},
           {"build", "--watch=false"},
           {"build", "-w"},
           {"build", "--verbose"},
           {"build", "--help"},
           {"--help", "build"},
       }) {
    EXPECT_FALSE(filter_args(args)) << debug_args(args);
  }
}

TEST(ng_cmd, unknown_or_empty_output_is_byte_identical) {
  for (const std::string& raw : std::vector<std::string>{
           "",
           "custom builder output\n  source | context\n",
           "❯ Building...\n✔ Building...\n",
           "Initial chunk files | Names | Unknown size\nthing.js | thing | huge\n",
           "Initial chunk files | Names | Raw size\nunsupported | data | 2 kB\n",
           "warning without final newline",
       }) {
    EXPECT_EQ(filter_build(raw), raw);
  }
}

TEST(ng_cmd, diagnostic_context_is_never_treated_as_a_table_without_a_header) {
  const std::string raw =
      "✘ [ERROR] failed\n\n  main.js  | name | 10 kB\n  source context   stays   unchanged\n";
  EXPECT_EQ(filter_build(raw), raw);
  const std::string indented =
      "  Initial chunk files | Names | Raw size\n  main.js  | main  | 10 kB\n";
  EXPECT_EQ(filter_build(indented), indented);
}

TEST(ng_cmd, table_guards_have_exact_output_contracts) {
  const std::string header = "Initial chunk files   | Names   | Raw size\n";
  for (const std::string& row : std::vector<std::string>{
           "not a table row\n",
           "main.js   |    | 1 kB\n",
           "main.js   | main   | huge\n",
       }) {
    const std::string raw = header + row;
    EXPECT_EQ(filter_build(raw), raw) << debug_str(row);
  }
  for (const auto& [row, expected] :
       std::vector<std::pair<std::string, std::string>>{
           {"main.mjs   | main   | 1 kB\n", "main.mjs | main | 1 kB\n"},
           {"main.js   | main   | -\n", "main.js | main | -\n"},
       }) {
    EXPECT_EQ(filter_build(header + row),
              std::string("Initial chunk files | Names | Raw size\n") + expected);
  }
}

TEST(ng_cmd, crlf_progress_pair_is_removed_only_before_a_valid_table) {
  const std::string raw =
      "❯ Building...\r\n✔ Building...\r\nInitial chunk files   | Names   | Raw size\r\nmain.js   "
      "| main   | 1 kB\r\n";
  EXPECT_EQ(filter_build(raw),
            "Initial chunk files | Names | Raw size\r\nmain.js | main | 1 kB\r\n");
}

TEST(ng_cmd, real_success_snapshot_keeps_all_native_fields) {
  const std::string expected =
      "Initial chunk files | Names | Raw size | Estimated transfer size\n"
      "main-VYJRYTPO.js | main | 190.01 kB | 51.90 kB\n"
      "styles-3IO2SMMH.css | styles | 61 bytes | 61 bytes\n\n"
      "\x20| Initial total | 190.07 kB | 51.96 kB\n\n"
      "Application bundle generation complete. [1.777 seconds] - 2026-10-02T20:01:32.621Z\n\n"
      "Output location: "
      "/workspace/scratch/72640dd8823a/rtk-angular-fixture-work/fixture-app/dist/fixture-app\n\n";
  EXPECT_EQ(filter_build(SUCCESS), expected);
}

TEST(ng_cmd, real_builds_retain_every_non_progress_token) {
  const std::string budget_warning =
      rtk::test::fixture("tests/fixtures/ng_build/budget-warning.stdout.txt");
  const std::string budget_error =
      rtk::test::fixture("tests/fixtures/ng_build/budget-error.stdout.txt");
  for (const std::string& raw : {SUCCESS, LAZY, budget_warning, budget_error}) {
    const std::string filtered = filter_build(raw);
    const std::optional<std::string_view> without_progress =
        rtk::str::strip_prefix(raw, "❯ Building...\n✔ Building...\n");
    ASSERT_TRUE(without_progress.has_value()) << "native progress";
    EXPECT_EQ(rtk::str::split_whitespace(filtered),
              rtk::str::split_whitespace(*without_progress));
  }
}

TEST(ng_cmd, real_compiler_failures_and_multiline_context_are_unchanged) {
  for (const std::string& raw : std::vector<std::string>{
           rtk::test::fixture("tests/fixtures/ng_build/typescript-error.stdout.txt"),
           rtk::test::fixture("tests/fixtures/ng_build/typescript-error.stderr.txt"),
           rtk::test::fixture("tests/fixtures/ng_build/template-error.stdout.txt"),
           rtk::test::fixture("tests/fixtures/ng_build/template-error.stderr.txt"),
           rtk::test::fixture("tests/fixtures/ng_build/budget-warning.stderr.txt"),
           rtk::test::fixture("tests/fixtures/ng_build/budget-error.stderr.txt"),
       }) {
    EXPECT_EQ(filter_build(raw), raw);
  }
}

TEST(ng_cmd, real_default_and_lazy_builds_clear_twenty_percent_with_the_production_estimator) {
  using rtk::core::tracking::estimate_tokens;
  for (const std::string& raw : {SUCCESS, LAZY}) {
    const size_t before = estimate_tokens(raw);
    const size_t after = estimate_tokens(filter_build(raw));
    EXPECT_TRUE(after * 100 <= before * 80) << before << " -> " << after;
  }
}

TEST(ng_cmd, crlf_color_and_missing_final_newline_do_not_damage_unknown_lines) {
  const std::string raw =
      "\x1b[32mInitial chunk files\x1b[0m | Names | Raw size\r\nmain-a.js   | main   | 1.00 "
      "kB\r\n\r\n\x1b[33mCustom diagnostic\x1b[0m\r\n  context   spacing";
  EXPECT_EQ(filter_build(raw),
            "Initial chunk files | Names | Raw size\r\nmain-a.js | main | 1.00 kB\r\n\r\n"
            "\x1b[33mCustom diagnostic\x1b[0m\r\n  context   spacing");
}

TEST(ng_cmd, malformed_rows_and_unknown_builder_sections_stay_verbatim) {
  const std::string raw =
      "Initial chunk files | Names | Raw size\nmain-a.js   | main   | 1.00 kB\nCUSTOM UNKNOWN   "
      "| main | 2.00 kB\n  compiler context  | stays | unchanged\n";
  const std::string filtered = filter_build(raw);
  const std::string suffix =
      "CUSTOM UNKNOWN   | main | 2.00 kB\n  compiler context  | stays | unchanged\n";
  ASSERT_GE(filtered.size(), suffix.size());
  EXPECT_EQ(filtered.substr(filtered.size() - suffix.size()), suffix);
}
