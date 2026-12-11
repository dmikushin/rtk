// Port of tests/what_rtk_covers_doc_test.rs: verifies that commands documented
// in `what-rtk-covers.md` are actually rewritten by RTK's hook rules (#4695).
//
// Keeps documentation honest and prevents drift when rewrite rules change.
//
// One TEST(what_rtk_covers_doc, <rust_test_name>) per `#[test]`. The Rust file
// is `#![cfg(unix)]`, kept unconditionally (PORTING.md, Platform). It reaches
// the rules through `#[path = "../src/discover/rules.rs"] mod rules`, which C++
// spells `#include "discover/rules.hpp"`; the doc comes in through
// `include_str!`, which PORTING.md maps to `rtk::test::fixture`.
//
// `every_documented_command_is_rewritten_by_hook` spawns the built `rtk`, so a
// restricted build skips it (rtk::test::rtk_binary_is_built() is false there);
// `every_rule_tool_is_documented_or_allowlisted` reads the rule table and the
// doc only, so it runs in every build.

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "compat/result.hpp"
#include "compat/str.hpp"
#include "discover/rules.hpp"
#include "support/fixture.hpp"
#include "support/integration.hpp"

namespace {

constexpr const char* kNoBinary = "rtk binary not built";

/// `include_str!("../docs/guide/resources/what-rtk-covers.md")`.
const std::string DOC = rtk::test::fixture("docs/guide/resources/what-rtk-covers.md");

/// Runs `rtk rewrite "<cmd>"`. Returns Some(rewritten) if rewritten (exit 0 or 3),
/// or None if left alone (exit 1).
std::optional<std::string> rewrite(std::string_view cmd) {
  const rtk::Output out = rtk::test::rtk_command()
                              .env("LC_ALL", "C")
                              .args({"rewrite", std::string(cmd)})
                              .output()
                              .expect("rtk rewrite");
  // `String::from_utf8_lossy(&out.stdout).trim().to_string()`
  const std::string text(rtk::str::trim(rtk::str::from_utf8_lossy(out.stdout_)));
  if (out.status.code() == std::optional<int>(0) && !text.empty()) return text;
  return std::nullopt;
}

/// Instantiates realistic invocation arguments for commands documented
/// as bare names or placeholders.
std::optional<std::string> sample_invocation(std::string_view documented) {
  // Skip non-command markdown tables (e.g. global flags table)
  if (rtk::str::starts_with(documented, '-')) return std::nullopt;

  const std::vector<std::pair<std::string_view, std::string_view>> substitutes = {
      {"cat <file>", "cat README.md"},
      {"head <file>", "head README.md"},
      {"tail -n <N> <file>", "tail -n 10 README.md"},
      {"find", "find ."},
      {"grep", "grep foo src"},
      {"ast-grep", "ast-grep run -p foo"},
      {"diff", "diff a b"},
      {"aws", "aws sts get-caller-identity"},
      {"curl", "curl https://example.com"},
  };
  for (const auto& [name, sample] : substitutes) {
    if (documented == name) return std::string(sample);
  }
  return std::string(documented);
}

/// The backticked snippets of one `| Command |` table row's command cell,
/// walked the way the Rust test walks it (`while let Some(open) = ..find('`')`
/// with an unclosed backtick ending the walk). Both tests use the same walk, so
/// it lives here once.
std::vector<std::string_view> backticked_command_cell(std::string_view line) {
  std::vector<std::string_view> out;
  const std::vector<std::string_view> cells = [&] {
    std::vector<std::string_view> trimmed;
    for (std::string_view piece : rtk::str::split(line, '|')) trimmed.push_back(rtk::str::trim(piece));
    return trimmed;
  }();
  if (cells.size() < 3) return out;
  const std::string_view cmd_cell = cells[1];
  size_t start = 0;
  while (true) {
    const std::optional<size_t> open = rtk::str::find(cmd_cell.substr(start), '`');
    if (!open) break;
    const size_t open_idx = start + *open + 1;
    const std::optional<size_t> close = rtk::str::find(cmd_cell.substr(open_idx), '`');
    if (!close) break;
    out.push_back(rtk::str::slice(cmd_cell, open_idx, open_idx + *close));
    start = open_idx + *close + 1;
  }
  return out;
}

/// The body of the `for line in DOC.lines()` walk both tests make: the command
/// tables start at a `| Command |` header, end at a `## ` header or the first
/// non-table line, and a row is a `|`-led line inside one.
template <typename OnRow>
void for_each_command_row(OnRow&& on_row) {
  bool in_table = false;
  for (std::string_view line : rtk::str::lines(DOC)) {
    if (rtk::str::starts_with(line, "| Command |")) {
      in_table = true;
      continue;
    }

    // Section header or non-table line ends the current table
    if (rtk::str::starts_with(line, "## ") || (!rtk::str::starts_with(line, '|') && in_table)) {
      in_table = false;
      continue;
    }

    if (in_table && rtk::str::starts_with(line, '|')) on_row(line);
  }
}

/// Extracts the base tool name from each backticked command in the markdown tables.
std::set<std::string> documented_tools() {
  std::set<std::string> tools;
  for_each_command_row([&](std::string_view line) {
    for (std::string_view backticked : backticked_command_cell(line)) {
      const std::vector<std::string_view> words = rtk::str::split_whitespace(backticked);
      if (words.empty()) continue;
      if (rtk::str::starts_with(words[0], '-')) continue;
      tools.insert(std::string(words[0]));
    }
  });
  return tools;
}

/// Tools with rewrite rules in `src/discover/rules.rs` that are not yet
/// documented in `what-rtk-covers.md`.
///
/// NOTE: This completeness check is tool-level (derived from `rtk_cmd`), so a
/// new subcommand on an already-documented tool is not caught.
const std::vector<std::string_view> UNDOCUMENTED = {
    "ansible-playbook", "brew",   "bun",     "bundle",     "bunx",     "composer",
    "ctest",            "deno",   "df",      "du",         "ecs",      "fail2ban-client",
    "gcloud",           "glab",   "gradlew", "hadolint",   "iptables", "lint",
    "liquibase",        "markdownlint", "mix", "mvn",      "mvnd",     "npm",
    "npx",              "oc",     "paratest", "pest",      "php",      "phpstan",
    "phpt",             "phpunit", "ping",   "pint",       "pio",      "poetry",
    "pre-commit",       "prettier", "ps",    "pulumi",     "quarto",   "read",
    "rg",               "rsync",  "sbt",     "shellcheck", "shopify",  "sops",
    "sqlfluff",         "swift",  "systemctl", "tofu",     "tree",     "trunk",
    "uv",               "wget",   "yamllint",
};

}  // namespace

// The Rust `assert!` inside the walk aborts on the first undocumented command.
// A gtest assertion cannot: `EXPECT_*` inside the row visitor below reports
// every one and keeps walking, and `ASSERT_*` would report from the visitor's
// frame rather than the test's. More failures per run, same verdict.
TEST(what_rtk_covers_doc, every_documented_command_is_rewritten_by_hook) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  size_t table_command_count = 0;

  for_each_command_row([&](std::string_view line) {
    for (std::string_view backticked : backticked_command_cell(line)) {
      const std::optional<std::string> sample = sample_invocation(backticked);
      if (!sample) continue;
      table_command_count += 1;
      const std::optional<std::string> res = rewrite(*sample);
      EXPECT_TRUE(res.has_value()) << "documented command `" << backticked << "` (tested as `"
                                   << *sample << "`) is not rewritten by RTK hook";
    }
  });

  // Ensure we actually checked a substantial number of commands and didn't accidentally parse nothing
  EXPECT_GE(table_command_count, 40u) << "expected at least 40 documented commands to be tested, "
                                         "found "
                                      << table_command_count;
}

TEST(what_rtk_covers_doc, every_rule_tool_is_documented_or_allowlisted) {
  const std::set<std::string> documented = documented_tools();
  const std::set<std::string_view> allowlist(UNDOCUMENTED.begin(), UNDOCUMENTED.end());

  // Derive distinct tool names from RULES (rtk_cmd, e.g. "rtk git" -> "git")
  std::set<std::string> rule_tools;
  for (const rtk::discover::rules::RtkRule& rule : rtk::discover::rules::RULES) {
    const std::vector<std::string_view> words = rtk::str::split_whitespace(rule.rtk_cmd);
    // `rule.rtk_cmd.split_whitespace().nth(1).unwrap_or(rule.rtk_cmd)`
    rule_tools.insert(std::string(words.size() > 1 ? words[1] : rule.rtk_cmd));
  }

  // Fail on stale allowlist entries: any tool in allowlist that is now documented
  // or no longer exists in RULES.
  for (std::string_view tool : allowlist) {
    EXPECT_TRUE(rule_tools.find(std::string(tool)) != rule_tools.end())
        << "stale UNDOCUMENTED entry `" << tool << "`: tool no longer exists in RULES";
    EXPECT_TRUE(documented.find(std::string(tool)) == documented.end())
        << "stale UNDOCUMENTED entry `" << tool
        << "`: tool is now documented in what-rtk-covers.md, remove it from UNDOCUMENTED";
  }

  // Every tool in RULES must be named in the doc or in the explicit UNDOCUMENTED allowlist.
  for (const std::string& tool : rule_tools) {
    const bool is_doc = documented.find(tool) != documented.end();
    const bool is_allow = allowlist.find(tool) != allowlist.end();
    EXPECT_TRUE(is_doc || is_allow)
        << "undocumented tool `" << tool
        << "` found in RULES: document it in what-rtk-covers.md or add to UNDOCUMENTED allowlist";
  }
}
