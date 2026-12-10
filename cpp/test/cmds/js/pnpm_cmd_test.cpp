// Port of the `#[cfg(test)] mod tests` block of src/cmds/js/pnpm_cmd.rs.

#include "cmds/js/pnpm_cmd.hpp"

#include "compat/str.hpp"
#include "core/guard.hpp"
#include "parser/mod.hpp"
#include "support/fixture.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

namespace {

using rtk::cmds::js::pnpm_cmd::detail::extract_list_text;
using rtk::cmds::js::pnpm_cmd::detail::filter_pnpm_failure;
using rtk::cmds::js::pnpm_cmd::detail::format_dependency_listing;
using rtk::cmds::js::pnpm_cmd::detail::MAX_LISTING;
using rtk::cmds::js::pnpm_cmd::PnpmListParser;
using rtk::cmds::js::pnpm_cmd::PnpmOutdatedParser;
using rtk::parser::Dependency;
using rtk::parser::DependencyState;

std::vector<std::string> split_lines(const std::string& s) {
  std::vector<std::string> out;
  for (std::string_view line : rtk::str::lines(s)) out.emplace_back(line);
  return out;
}

bool contains_line(const std::vector<std::string>& lines, std::string_view needle) {
  return std::find(lines.begin(), lines.end(), std::string(needle)) != lines.end();
}

DependencyState make_state(const std::vector<std::string>& prod,
                           const std::vector<std::string>& dev) {
  std::vector<Dependency> deps;
  for (const auto& name : prod) {
    deps.push_back(Dependency{name, "1.0.0", std::nullopt, std::nullopt, false});
  }
  for (const auto& name : dev) {
    deps.push_back(Dependency{name, "1.0.0", std::nullopt, std::nullopt, true});
  }
  DependencyState state;
  state.total_packages = deps.size();
  state.outdated_count = 0;
  state.dependencies = std::move(deps);
  return state;
}

}  // namespace

TEST(pnpm_cmd, test_pnpm_list_parser_json) {
  std::string json = R"([
            {
                "name": "my-project",
                "version": "1.0.0",
                "dependencies": {
                    "express": {
                        "version": "4.18.2"
                    }
                }
            }
        ])";

  auto result = PnpmListParser::parse(json);
  EXPECT_EQ(result.tier(), 1);
  EXPECT_TRUE(result.is_ok());

  DependencyState data = result.unwrap();
  EXPECT_GE(data.total_packages, 2u);
}

TEST(pnpm_cmd, test_pnpm_outdated_parser_json) {
  std::string json = R"({
            "express": {
                "current": "4.18.2",
                "latest": "4.19.0",
                "wanted": "4.18.2"
            }
        })";

  auto result = PnpmOutdatedParser::parse(json);
  EXPECT_EQ(result.tier(), 1);
  EXPECT_TRUE(result.is_ok());

  DependencyState data = result.unwrap();
  EXPECT_EQ(data.outdated_count, 1u);
  EXPECT_EQ(data.dependencies[0].name, "express");
}

TEST(pnpm_cmd, test_run_passthrough_accepts_args) {
  // Test that run_passthrough compiles and has correct signature
  const std::vector<std::string> args = {"help"};
  // Compile-time verification that the function exists with correct signature
  auto (*fn)(const std::vector<std::string>&, uint8_t) = &rtk::cmds::js::pnpm_cmd::run_passthrough;
  EXPECT_NE(fn, nullptr);
  EXPECT_EQ(args[0], "help");
}

TEST(pnpm_cmd, test_format_listing_grouped_sections) {
  DependencyState state = make_state({"react", "typescript"}, {"eslint", "vitest"});
  std::string out = format_dependency_listing(state, true);
  EXPECT_TRUE(rtk::str::contains(out, "[prod]")) << "prod section missing";
  EXPECT_TRUE(rtk::str::contains(out, "[dev]")) << "dev section missing";
  EXPECT_TRUE(rtk::str::contains(out, "react")) << "prod package missing";
  EXPECT_TRUE(rtk::str::contains(out, "eslint")) << "dev package missing";
  EXPECT_FALSE(rtk::str::contains(out, "(dev)")) << "per-line (dev) marker should be gone";
}

TEST(pnpm_cmd, test_format_listing_cap_shows_hint_with_offset) {
  std::vector<std::string> prod(60, "pkg");
  DependencyState state = make_state(prod, {"eslint"});
  std::string out = format_dependency_listing(state, true);
  size_t prod_count = 60;
  EXPECT_TRUE(rtk::str::contains(out, fmt::format("… +{} more", prod_count - MAX_LISTING)))
      << "truncation count missing: got\n" << out;
}

TEST(pnpm_cmd, test_format_listing_no_cap_when_prod_only) {
  std::vector<std::string> prod(60, "pkg");
  DependencyState state = make_state(prod, {});
  std::string out = format_dependency_listing(state, false);
  EXPECT_FALSE(rtk::str::contains(out, "… +")) << "should not truncate when cap=false";
  EXPECT_FALSE(rtk::str::contains(out, "[dev]")) << "no dev section for prod-only state";
}

TEST(pnpm_cmd, test_format_listing_no_cap_when_dev_only) {
  std::vector<std::string> dev(60, "pkg");
  DependencyState state = make_state({}, dev);
  std::string out = format_dependency_listing(state, false);
  EXPECT_FALSE(rtk::str::contains(out, "… +")) << "should not truncate when cap=false";
  EXPECT_FALSE(rtk::str::contains(out, "[prod]")) << "no prod section for dev-only state";
}

TEST(pnpm_cmd, test_extract_list_text_tracks_dev_section) {
  std::string input = "dependencies:\nreact@18.0.0\ndevDependencies:\neslint@8.0.0\n";
  std::optional<DependencyState> state = extract_list_text(input);
  ASSERT_TRUE(state.has_value()) << "should parse";
  auto find = [&](std::string_view name) -> const Dependency& {
    for (const auto& d : state->dependencies) {
      if (d.name == name) return d;
    }
    ADD_FAILURE() << "missing dependency " << name;
    return state->dependencies.front();
  };
  const Dependency& react = find("react");
  const Dependency& eslint = find("eslint");
  EXPECT_FALSE(react.dev_dependency) << "react should be prod";
  EXPECT_TRUE(eslint.dev_dependency) << "eslint should be dev";
}

// Fixtures: real pnpm 10.34.9 stdout (stderr was empty), paths replaced by /project.

TEST(pnpm_cmd, test_failure_filter_keeps_scoped_404) {
  std::string raw = rtk::test::fixture("tests/fixtures/pnpm_install_fetch_404_scoped_raw.txt");
  std::string out = filter_pnpm_failure(raw);
  EXPECT_TRUE(rtk::str::contains(out, "ERR_PNPM_FETCH_404")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "@ferr079-nope%2Fpkg-zz: Not Found")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "@ferr079-nope/pkg-zz is not in the npm registry"));
  EXPECT_FALSE(rtk::str::contains(out, "Progress:")) << "got: " << out;
  EXPECT_FALSE(rtk::str::contains(out, "Update available")) << "got: " << out;
  bool has_box_row = false;
  for (std::string_view line : rtk::str::lines(out)) {
    std::string_view trimmed = rtk::str::trim(line);
    if (rtk::str::starts_with(trimmed, U'╭') || rtk::str::starts_with(trimmed, U'│') ||
        rtk::str::starts_with(trimmed, U'╰')) {
      has_box_row = true;
    }
  }
  EXPECT_FALSE(has_box_row) << "no row of the update box left, got: " << out;
}

TEST(pnpm_cmd, test_failure_filter_scoped_404_exact_output) {
  // Blank lines between the reason's paragraphs stay single; the ones the
  // dropped box leaves behind collapse, and none trail.
  std::string raw = rtk::test::fixture("tests/fixtures/pnpm_install_fetch_404_scoped_raw.txt");
  EXPECT_EQ(filter_pnpm_failure(raw),
            "\u2009ERR_PNPM_FETCH_404\u2009 GET https://registry.npmjs.org/@ferr079-nope%2Fpkg-zz: "
            "Not Found - 404\n"
            "\n"
            "This error happened while installing a direct dependency of /project\n"
            "\n"
            "@ferr079-nope/pkg-zz is not in the npm registry, or you have no permission to fetch "
            "it.\n"
            "\n"
            "No authorization header was set for the request.");
}

// Fixtures below: real stdout, stderr empty, CI unset, paths replaced by /project.

TEST(pnpm_cmd, test_failure_filter_keeps_unmet_peer_tree) {
  // pnpm 9.15.9, strict-peer-dependencies: the update box and the peer tree
  // both start lines with `│`; only the box may go.
  std::string raw = rtk::test::fixture("tests/fixtures/pnpm_install_peer_deps_unmet_raw.txt");
  std::string out = filter_pnpm_failure(raw);
  std::vector<std::string> lines = split_lines(out);
  EXPECT_TRUE(contains_line(lines, "├─┬ react-dom 18.2.0")) << "got: " << out;
  EXPECT_TRUE(contains_line(lines, "│ └── ✕ unmet peer react@^18.2.0: found 17.0.2"))
      << "got: " << out;
  EXPECT_TRUE(contains_line(lines, "  └── ✕ unmet peer react@^18.0: found 17.0.2")) << "got: " << out;
  EXPECT_FALSE(rtk::str::contains(out, "Update available")) << "got: " << out;
  for (const auto& l : lines) {
    std::string_view trimmed = rtk::str::trim(l);
    EXPECT_FALSE(rtk::str::starts_with(trimmed, U'╭') || rtk::str::starts_with(trimmed, U'╰'))
        << "got: " << out;
  }
  // The box sat between blank lines at the top: they collapse away.
  EXPECT_FALSE(rtk::str::starts_with(out, '\n') || rtk::str::contains(out, "\n\n\n")) << "got: " << out;
}

TEST(pnpm_cmd, test_failure_filter_keeps_dependency_build_log) {
  // pnpm 9.15.9 --reporter=default: a dependency's build output is `│`-prefixed.
  std::string raw = rtk::test::fixture("tests/fixtures/pnpm_install_dep_build_failed_raw.txt");
  std::string out = filter_pnpm_failure(raw);
  std::vector<std::string> lines = split_lines(out);
  EXPECT_TRUE(contains_line(lines, "│ dep stdout line")) << "got: " << out;
  EXPECT_TRUE(contains_line(lines, "│ gyp ERR! dep native build failed")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "\u2009ELIFECYCLE\u2009 Command failed with exit code 1."))
      << "got: " << out;
}

TEST(pnpm_cmd, test_failure_filter_keeps_boxed_script_error) {
  // pnpm 10.34.9: pnpm echoes the script command, which holds the same text,
  // so only a whole-line match proves the printed row survived.
  std::string raw = rtk::test::fixture("tests/fixtures/pnpm_install_boxed_script_error_raw.txt");
  std::string out = filter_pnpm_failure(raw);
  std::vector<std::string> lines = split_lines(out);
  EXPECT_TRUE(contains_line(lines, "│ Error: Python 3 not found │")) << "got: " << out;
  EXPECT_TRUE(contains_line(lines, "┌───────────────────────────┐")) << "got: " << out;
  EXPECT_TRUE(contains_line(lines, "└───────────────────────────┘")) << "got: " << out;
}

TEST(pnpm_cmd, test_failure_filter_drops_minus_bar) {
  // pnpm 10.34.9 after a dependency was removed: `Packages: -1` then a `-` bar.
  std::string raw = rtk::test::fixture("tests/fixtures/pnpm_install_removed_dep_failed_raw.txt");
  std::string out = filter_pnpm_failure(raw);
  std::vector<std::string> lines = split_lines(out);
  for (const auto& l : lines) {
    EXPECT_NE(rtk::str::trim(l), "-") << "no lone `-` bar, got: " << out;
  }
  EXPECT_TRUE(contains_line(lines, "postinstall: config check failed")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "\u2009ELIFECYCLE\u2009 Command failed with exit code 5."))
      << "got: " << out;
}

TEST(pnpm_cmd, test_failure_filter_keeps_a_rounded_frame_without_the_notifier) {
  // Scripts print `╭ … ╰` frames too (boxen's round style): only pnpm's
  // update notifier is noise.
  std::string raw =
      "╭──────────────╮\n│ Build failed │\n╰──────────────╯\n";
  EXPECT_EQ(filter_pnpm_failure(raw), rtk::str::trim_end(raw));
}

TEST(pnpm_cmd, test_failure_filter_keeps_an_unclosed_frame) {
  std::string raw =
      "╭──────────────╮\n│ Update available! 1 → 2 │\nERR_PNPM_X boom\n";
  EXPECT_EQ(filter_pnpm_failure(raw), rtk::str::trim_end(raw));
}

TEST(pnpm_cmd, test_failure_filter_keeps_postinstall_reason) {
  std::string raw = rtk::test::fixture("tests/fixtures/pnpm_install_postinstall_failed_raw.txt");
  std::string out = filter_pnpm_failure(raw);
  EXPECT_TRUE(rtk::str::contains(out, "native build failed: missing libfoo")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "\u2009ELIFECYCLE\u2009 Command failed with exit code 7."))
      << "got: " << out;
  for (std::string_view line : rtk::str::lines(out)) {
    EXPECT_NE(rtk::str::trim(line), "+") << "no lone progress bar, got: " << out;
  }
  EXPECT_FALSE(rtk::str::contains(out, "Progress:")) << "got: " << out;
}

TEST(pnpm_cmd, test_failure_filter_keeps_frozen_lockfile_mismatch) {
  std::string raw = rtk::test::fixture("tests/fixtures/pnpm_install_frozen_lockfile_raw.txt");
  std::string out = filter_pnpm_failure(raw);
  EXPECT_TRUE(rtk::str::contains(out, "ERR_PNPM_OUTDATED_LOCKFILE")) << "got: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "  - is-number (lockfile: 7.0.0, manifest: ^6.0.0)")) << "got: " << out;
}

TEST(pnpm_cmd, test_failure_filter_drops_workspace_progress) {
  std::string raw =
      "../.. | Progress: resolved 3, reused 3, downloaded 0, added 0\n"
      ". | Progress: resolved 3, reused 3, downloaded 0, added 0, done\n"
      "\u2009ERR_PNPM_FETCH_404\u2009 GET https://registry.npmjs.org/@a%2Fb: Not Found - 404\n";
  EXPECT_EQ(filter_pnpm_failure(raw),
            "\u2009ERR_PNPM_FETCH_404\u2009 GET https://registry.npmjs.org/@a%2Fb: Not Found - 404");
}

TEST(pnpm_cmd, test_failure_filter_only_noise_is_empty) {
  EXPECT_EQ(filter_pnpm_failure("Progress: resolved 1\n+\n\n"), "");
}

// --- Tier 3 (Passthrough) content-loss regression tests ---
//
// `run_list`/`run_outdated` shell out to a real `pnpm` binary and write
// to a real SQLite tracking DB, so they aren't practically unit-testable
// here. Instead these tests exercise `truncate_passthrough` directly
// against the combined stdout+stderr, mirroring exactly what each
// `run_*`'s `ParseResult::Passthrough` arm does — so the content-loss
// fix is verified without needing a process or a database.

TEST(pnpm_cmd, test_pnpm_list_passthrough_includes_stderr_when_stdout_empty) {
  // Regression: the old code passed the parser's stdout-only
  // truncated output straight through, so a registry warning reported
  // only on stderr (with empty/near-empty stdout) produced no visible
  // output at all.
  std::string stdout_ = "";
  std::string stderr_ = "WARN  registry lookup failed, using cached metadata";
  std::string combined = fmt::format("{}{}", stdout_, stderr_);

  EXPECT_EQ(PnpmListParser::parse(stdout_).tier(), 3);

  std::string filtered = rtk::parser::truncate_passthrough(combined);
  std::string shown = std::string(rtk::core::guard::never_worse(combined, filtered));
  EXPECT_TRUE(rtk::str::contains(shown, "registry lookup failed"))
      << "stderr content must survive passthrough: got " << shown;
}

TEST(pnpm_cmd, test_pnpm_outdated_passthrough_includes_both_streams) {
  // Malformed JSON on stdout plus a real error on stderr: the shown
  // output must include both, not just stdout.
  std::string stdout_ = "{not valid json";
  std::string stderr_ = "Error: ENOENT: no such file or directory, open 'package.json'";
  std::string combined = fmt::format("{}{}", stdout_, stderr_);

  EXPECT_EQ(PnpmOutdatedParser::parse(stdout_).tier(), 3);

  std::string filtered = rtk::parser::truncate_passthrough(combined);
  std::string display =
      rtk::str::trim(filtered).empty() ? std::string("All packages up-to-date") : filtered;
  std::string shown = std::string(rtk::core::guard::never_worse(combined, display));

  EXPECT_TRUE(rtk::str::contains(shown, "not valid json")) << "stdout content lost: got " << shown;
  EXPECT_TRUE(rtk::str::contains(shown, "ENOENT: no such file or directory"))
      << "stderr content lost: got " << shown;
}

TEST(pnpm_cmd, test_pnpm_outdated_empty_both_streams_shows_up_to_date) {
  // Regression: genuinely empty output on both streams (no outdated
  // packages, e.g. real `pnpm outdated --format json` prints "{}")
  // must still fall back to "All packages up-to-date" via the
  // `filtered.trim().is_empty()` check — this fix must not touch
  // that empty-display fallback. (The final `never_worse` guard
  // clamp against the raw combined output is exercised separately by
  // `guard.rs`'s own tests and is out of scope here.)
  std::string stdout_ = "{}";
  std::string stderr_ = "";
  std::string combined = fmt::format("{}{}", stdout_, stderr_);

  auto parse_result = PnpmOutdatedParser::parse(stdout_);
  EXPECT_EQ(parse_result.tier(), 1) << "\"{}\" is valid empty JSON, not Passthrough";

  std::string filtered;
  if (const auto* full = parse_result.full()) {
    filtered = full->data.format(rtk::parser::from_verbosity(0));
  } else if (const auto* degraded = parse_result.degraded()) {
    filtered = degraded->data.format(rtk::parser::from_verbosity(0));
  } else {
    filtered = rtk::parser::truncate_passthrough(combined);
  }

  std::string display =
      rtk::str::trim(filtered).empty() ? std::string("All packages up-to-date") : filtered;

  EXPECT_EQ(display, "All packages up-to-date");
}
