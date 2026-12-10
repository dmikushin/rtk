// Port of the `#[cfg(test)] mod tests` block of src/cmds/js/bun_cmd.rs.

#include "cmds/js/bun_cmd.hpp"
#include "compat/str.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

#include "support/fixture.hpp"

namespace {

using rtk::cmds::js::bun_cmd::detail::filter_bun_pm_ls;
using rtk::cmds::js::bun_cmd::detail::filter_bun_pm_ls_tree;
using rtk::cmds::js::bun_cmd::detail::pkg_argv;
using rtk::cmds::js::bun_cmd::filter_bun_pkg;
using rtk::cmds::js::bun_cmd::filter_bun_pm_ls_json;
using rtk::cmds::js::bun_cmd::filter_bun_pm_ls_text;

size_t count_tokens(std::string_view text) { return rtk::str::split_whitespace(text).size(); }

std::vector<std::string> split_lines(const std::string& s) {
  std::vector<std::string> out;
  for (std::string_view line : rtk::str::lines(s)) out.emplace_back(line);
  return out;
}

size_t count_matches(const std::string& haystack, std::string_view needle) {
  size_t count = 0;
  size_t pos = 0;
  while ((pos = haystack.find(needle, pos)) != std::string::npos) {
    ++count;
    pos += needle.size();
  }
  return count;
}

}  // namespace

TEST(bun_cmd, test_filter_bun_install_strips_progress) {
  std::string raw = rtk::test::fixture("tests/fixtures/bun_install_raw.txt");
  std::string out = filter_bun_pkg(raw);
  EXPECT_FALSE(rtk::str::contains(out, "Resolving dependencies")) << out;
  EXPECT_FALSE(rtk::str::contains(out, "Resolved, downloaded")) << out;
  EXPECT_FALSE(rtk::str::contains(out, "bun install v1.2.20")) << out;
  EXPECT_TRUE(rtk::str::contains(out, "+ chalk@5.6.2")) << out;
  EXPECT_TRUE(rtk::str::contains(out, "4 packages installed")) << out;
}

TEST(bun_cmd, test_filter_bun_install_token_savings) {
  // Measured against real bun 1.2.20 output rather than a fixture shaped
  // to the filter: what bun prints when piped is a version header, two
  // resolution lines, and one line per package.
  std::string raw = rtk::test::fixture("tests/fixtures/bun_install_raw.txt");
  std::string out = filter_bun_pkg(raw);
  // Bytes, not tokens: bun colorizes even when piped, so what rtk records
  // is measured against the escape sequences the command really emits.
  double savings = 100.0 - (static_cast<double>(out.size()) / static_cast<double>(raw.size()) * 100.0);
  EXPECT_GE(savings, 70.0) << "bun install filter: expected >=70% byte savings, got " << savings
                           << "%";
}

TEST(bun_cmd, test_filter_bun_install_empty_output) {
  std::string output = "\n\n\n";
  std::string result = filter_bun_pkg(output);
  EXPECT_EQ(result, "ok");
}

TEST(bun_cmd, test_filter_bun_install_strips_ansi) {
  std::string output =
      "\x1b[2mResolving dependencies\x1b[0m\n"
      "\x1b[32m+\x1b[0m \x1b[1mexpress\x1b[0m\x1b[2m@4.18.2\x1b[0m\n";
  std::string result = filter_bun_pkg(output);
  EXPECT_FALSE(rtk::str::contains(result, "Resolving dependencies"));
  EXPECT_FALSE(rtk::str::contains(result, "\x1b["));
  EXPECT_TRUE(rtk::str::contains(result, "express@4.18.2"));
}

TEST(bun_cmd, test_filter_bun_install_preserves_errors) {
  std::string output = R"(bun install v1.2.20 (6ad208bc)
Resolving dependencies
error: PackageNotFound - "nonexistent-pkg" not found in registry
)";
  std::string result = filter_bun_pkg(output);
  EXPECT_TRUE(rtk::str::contains(result, "error:"));
  EXPECT_TRUE(rtk::str::contains(result, "nonexistent-pkg"));
}

TEST(bun_cmd, test_filter_bun_install_handles_remove) {
  std::string output =
      "bun remove v1.2.20 (6ad208bc)\n- express@4.18.2\n1 package removed [7.00ms]\n";
  std::string result = filter_bun_pkg(output);
  EXPECT_FALSE(rtk::str::contains(result, "bun remove v1.2.20"));
  EXPECT_TRUE(rtk::str::contains(result, "- express@4.18.2"));
  EXPECT_TRUE(rtk::str::contains(result, "1 package removed"));
}

TEST(bun_cmd, test_filter_bun_pm_ls_json) {
  std::string json = R"({
            "express": {"version": "4.18.2"},
            "lodash": {"version": "4.17.21"},
            "axios": {"version": "1.6.0"}
        })";
  std::optional<std::string> maybe_result = filter_bun_pm_ls_json(json);
  ASSERT_TRUE(maybe_result.has_value()) << "should parse";
  const std::string& result = *maybe_result;
  EXPECT_TRUE(rtk::str::starts_with(result, "3 deps"));
  std::vector<std::string> lines = split_lines(result);
  ASSERT_GE(lines.size(), 4u);
  EXPECT_EQ(lines[1], "axios@1.6.0");
  EXPECT_EQ(lines[2], "express@4.18.2");
  EXPECT_EQ(lines[3], "lodash@4.17.21");
}

TEST(bun_cmd, test_filter_bun_pm_ls_json_token_savings) {
  // Real `bun pm ls --json` carries resolved URLs and integrity hashes per dep.
  std::string input = R"({
            "express": {"version": "4.18.2", "resolved": "https://registry.npmjs.org/express/-/express-4.18.2.tgz", "integrity": "sha512-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
            "lodash": {"version": "4.17.21", "resolved": "https://registry.npmjs.org/lodash/-/lodash-4.17.21.tgz", "integrity": "sha512-bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"},
            "axios": {"version": "1.6.0", "resolved": "https://registry.npmjs.org/axios/-/axios-1.6.0.tgz", "integrity": "sha512-cccccccccccccccccccccccccccccccccccccccccccc"}
        })";
  std::optional<std::string> output = filter_bun_pm_ls_json(input);
  ASSERT_TRUE(output.has_value()) << "should parse";
  double savings =
      100.0 - (static_cast<double>(count_tokens(*output)) / static_cast<double>(count_tokens(input)) *
               100.0);
  EXPECT_GE(savings, 60.0) << "Bun pm ls json filter: expected >=60% savings, got " << savings
                           << "%";
}

TEST(bun_cmd, test_filter_bun_pm_ls_json_empty) {
  EXPECT_FALSE(filter_bun_pm_ls_json("{}").has_value());
}

TEST(bun_cmd, test_filter_bun_pm_ls_json_invalid) {
  EXPECT_FALSE(filter_bun_pm_ls_json("not json").has_value());
}

TEST(bun_cmd, test_filter_bun_pm_ls_selects_by_content_not_flag) {
  // Selection keys on what bun PRINTED, not on the --json flag we
  // passed: tree text must never hit the JSON parser's 500-char
  // truncation fallback.
  std::string raw = rtk::test::fixture("tests/fixtures/bun_pm_ls_all_raw.txt");
  std::string out = filter_bun_pm_ls(raw);
  EXPECT_TRUE(rtk::str::starts_with(out, "68 deps")) << out;
  EXPECT_FALSE(rtk::str::contains(out, "\u251c")) << "tree glyphs must be stripped: " << out;

  std::string json = R"({"express": {"version": "4.18.2"}})";
  std::string out_json = filter_bun_pm_ls(json);
  EXPECT_TRUE(rtk::str::starts_with(out_json, "1 deps")) << out_json;

  std::string err =
      "error: No package.json was found for directory \"/home/user\"\n"
      "note: Run \"bun init\" to initialize a project";
  std::string out_err = filter_bun_pm_ls(err);
  EXPECT_TRUE(rtk::str::contains(out_err, "No package.json")) << out_err;
}

TEST(bun_cmd, test_filter_bun_pm_ls_text_strips_ansi) {
  std::string raw =
      "\x1b[31merror: No package.json was found\x1b[0m\n\x1b[2mnote: Run bun init\x1b[0m";
  std::string out = filter_bun_pm_ls_text(raw);
  EXPECT_FALSE(rtk::str::contains(out, '\x1b')) << rtk::str::debug(out);
  EXPECT_TRUE(rtk::str::contains(out, "No package.json")) << out;
}

TEST(bun_cmd, test_filter_bun_pm_ls_json_rejects_grouped_shape) {
  // Group names are not packages. Without a required `version`, serde
  // accepts this and reports "dependencies"/"devDependencies" as deps.
  std::string grouped =
      R"({"dependencies": {"express": {"version": "4.18.2"}}, "devDependencies": {"vitest": {"version": "1.0.0"}}})";
  EXPECT_FALSE(filter_bun_pm_ls_json(grouped).has_value());
  // It falls through to the raw text fallback rather than reporting the
  // two group names as a confident dependency list.
  std::string out = filter_bun_pm_ls(grouped);
  EXPECT_FALSE(rtk::str::starts_with(out, "2 deps")) << out;
}

TEST(bun_cmd, test_filter_bun_pkg_keeps_indentation) {
  std::string raw =
      "bun install v1.3.6\n"
      "error: failed to resolve left-pad\n"
      "    hint: check the registry\n";
  std::string out = filter_bun_pkg(raw);
  EXPECT_TRUE(rtk::str::contains(out, "    hint: check the registry")) << out;
}

TEST(bun_cmd, test_filter_bun_pm_ls_tree_counts_nested_entries) {
  // bun draws levels below the first with a leading pipe; skipping those
  // silently undercounts the tree.
  std::string raw = rtk::test::fixture("tests/fixtures/bun_pm_ls_all_raw.txt");
  std::optional<std::string> out = filter_bun_pm_ls_tree(raw);
  ASSERT_TRUE(out.has_value()) << "tree should parse";
  EXPECT_TRUE(rtk::str::starts_with(*out, "68 deps")) << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "ms@2.1.3")) << *out;
}

TEST(bun_cmd, test_filter_bun_pm_ls_tree_dedups_nested_all) {
  // `bun pm ls --all` can list the same package under several parents.
  std::string raw =
      "/home/user/project node_modules\n"
      "\u251c\u2500\u2500 a@1.0.0\n"
      "\u2502 \u2514\u2500\u2500 shared@2.0.0\n"
      "\u2514\u2500\u2500 b@1.0.0\n"
      "  \u2514\u2500\u2500 shared@2.0.0";
  std::optional<std::string> out = filter_bun_pm_ls_tree(raw);
  ASSERT_TRUE(out.has_value()) << "should parse";
  EXPECT_TRUE(rtk::str::starts_with(*out, "3 deps")) << *out;
  EXPECT_EQ(count_matches(*out, "shared@2.0.0"), 1u) << *out;
}

TEST(bun_cmd, test_filter_bun_pm_ls_tree_rejects_non_tree) {
  EXPECT_FALSE(filter_bun_pm_ls_tree("error: something broke").has_value());
  EXPECT_FALSE(filter_bun_pm_ls_tree("").has_value());
}

TEST(bun_cmd, test_filter_bun_pm_ls_text_truncates) {
  std::vector<std::string> parts;
  for (int i = 0; i < 100; ++i) parts.push_back(fmt::format("pkg-{}@1.0.0", i));
  std::string long_output = rtk::str::join(parts, "\n");
  std::string result = filter_bun_pm_ls_text(long_output);
  EXPECT_LE(result.size(), 520u);
}

TEST(bun_cmd, test_pkg_argv_passes_specs_verbatim) {
  // Every spec bun itself accepts must reach bun untouched. rtk rejecting
  // chars like ^ ~ : # broke semver ranges and protocol specifiers.
  const std::vector<std::string> specs = {
      "express",
      "@types/node",
      "lodash@^4.17.21",
      "pkg@~1.2.3",
      "@scope/pkg@>=1.0.0 <2.0.0",
      "npm:react@^18",
      "github:user/repo#branch",
      "git+https://github.com/user/repo.git",
      "workspace:*",
      "file:../sibling-pkg",
      // Shell metacharacters are inert: args reach bun as an argv
      // vector, never through a shell, so nothing needs rejecting.
      "pkg;rm -rf /",
  };
  for (const auto& spec : specs) {
    std::vector<std::string> argv = pkg_argv("add", {spec});
    EXPECT_EQ(argv, (std::vector<std::string>{"add", spec}));
  }
}
