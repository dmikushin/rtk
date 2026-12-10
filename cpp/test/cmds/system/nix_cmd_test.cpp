// Port of the #[cfg(test)] mod tests of src/cmds/system/nix_cmd.rs.
#include "cmds/system/nix_cmd.hpp"

#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/stream.hpp"
#include "core/utils.hpp"
#include "support/fixture.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nix = rtk::cmds::system::nix_cmd;
namespace arg_tokenizer = rtk::core::arg_tokenizer;

namespace {

std::vector<std::string> args(const std::vector<std::string_view>& words) {
  std::vector<std::string> out;
  for (auto w : words) out.emplace_back(w);
  return out;
}

std::string fixture_str(const std::string& name) {
  return rtk::test::fixture("tests/fixtures/nix/" + name);
}

size_t count_tokens(std::string_view text) { return rtk::str::split_whitespace(text).size(); }

/// `|_, _| None`
std::optional<std::string> no_hint(std::string_view, size_t) { return std::nullopt; }

}  // namespace

// Fixtures are the stdout of real nix 2.36 runs (2.35 where named).

/// `tests.*` attributes are results like any other: shown and counted.
TEST(nix_cmd, test_attributes_are_shown_and_counted) {
  const std::string raw = fixture_str("search_hello_stdout.txt");
  EXPECT_EQ(nix::detail::filter_nix_search(raw, 0),
            "Nix: 6 results (showing 6)\n"
            "haskellPackages.hello (1.0.0.2) - Hello World, an example package\n"
            "hello (2.12.3) - Program that produces a familiar, friendly greeting\n"
            "tests.arrayUtilities.getRunpathEntries.hello\n"
            "tests.config.allowPkgsInPermittedInsecurePackages (2.12.3) - Program that produces "
            "a familiar, friendly greeting\n"
            "tests.haskell.cabalSdist.helloFromCabalSdist (1.0.0.2) - Hello World, an example "
            "package\n"
            "vdrPlugins.hello (2.8.4)");
}

/// A search whose only match is a test attribute keeps the name with its
/// description.
TEST(nix_cmd, only_match_under_tests_keeps_its_name) {
  const std::string raw = fixture_str("search_only_tests_stdout.txt");
  EXPECT_EQ(nix::detail::filter_nix_search(raw, 0),
            "Nix: 1 result (showing 1)\ntests.gamma-test (3.0) - gamma only a test");
}

/// Descriptions are read by position, whatever they start with.
TEST(nix_cmd, descriptions_shaped_like_entries_or_diagnostics_stay_descriptions) {
  const std::string raw = fixture_str("search_desc_shapes_stdout.txt");
  EXPECT_EQ(nix::detail::filter_nix_search(raw, 0),
            "Nix: 10 results (showing 10)\n"
            "packages.x86_64-linux.errlike (1.0) - error: looks like an error\n"
            "packages.x86_64-linux.evallike (1.0) - evaluating 'something'\n"
            "packages.x86_64-linux.last (9.9)\n"
            "packages.x86_64-linux.locish (1.0) - at default.nix:3: odd\n"
            "packages.x86_64-linux.nodesc (1.0)\n"
            "packages.x86_64-linux.noversion (0) - has no version\n"
            "packages.x86_64-linux.padded (1.0) - padded description\n"
            "packages.x86_64-linux.starred (1.0) - * starred description\n"
            "packages.x86_64-linux.unicode (1.0) - Ünïcödé — 日本語 description\n"
            "packages.x86_64-linux.warnlike (1.0) - warning: looks like a warning");
}

/// A description holding a `\r` (text read from a CRLF file) shows it as
/// a space; a whitespace-only one gives a bare entry.
TEST(nix_cmd, carriage_return_and_blank_descriptions) {
  const std::string raw = fixture_str("search_cr_and_blank_descriptions_stdout.txt");
  EXPECT_EQ(nix::detail::filter_nix_search(raw, 0),
            "Nix: 3 results (showing 3)\n"
            "packages.x86_64-linux.a-cr (1) - first part second part\n"
            "packages.x86_64-linux.b-ws (1)\n"
            "packages.x86_64-linux.c-plain (1) - plain");
}

/// Attribute names holding a newline or a `\r`, which nix prints as is.
TEST(nix_cmd, newline_and_carriage_return_in_names) {
  const std::string raw = fixture_str("search_newline_and_cr_names_stdout.txt");
  EXPECT_EQ(nix::detail::filter_nix_search(raw, 0),
            "Nix: 3 results (showing 3)\n"
            "packages.x86_64-linux.a b (1) - newline attr\n"
            "packages.x86_64-linux.c d (1) - cr attr\n"
            "packages.x86_64-linux.zz (1) - after");
}

/// `CLICOLOR_FORCE=1` colours names and matches: nothing shown changes.
TEST(nix_cmd, colour_codes_are_ignored) {
  const std::string colour = fixture_str("search_jq_color_stdout.txt");
  const std::string plain = fixture_str("search_jq_stdout.txt");
  EXPECT_TRUE(rtk::str::contains(colour, '\x1b'));
  EXPECT_EQ(nix::detail::render_search(colour, false, no_hint),
            nix::detail::render_search(plain, false, no_hint));
}

/// nix 2.35 colours its stdout even outside a terminal.
TEST(nix_cmd, nix_2_35_coloured_stdout) {
  const std::string raw = fixture_str("search_nix235_ripgrep_stdout.txt");
  const std::string filtered = nix::detail::filter_nix_search(raw, 0);
  EXPECT_TRUE(rtk::str::starts_with(filtered, "Nix: 9 results (showing 9)\nbat-extras.batgrep ("))
      << filtered;
  EXPECT_EQ(rtk::str::lines(filtered).size(), 10u) << filtered;
  EXPECT_FALSE(rtk::str::contains(filtered, '\x1b'));
}

/// Past the cap: the count of the rest, then the hint that recalls exactly
/// the hidden entry lines, as displayed.
TEST(nix_cmd, truncated_search_counts_the_rest_and_can_recall_it) {
  const std::string raw = fixture_str("search_jq_stdout.txt");
  std::optional<std::pair<std::string, size_t>> stored;
  const std::string filtered =
      nix::detail::render_search(raw, false, [&](std::string_view entries, size_t first_hidden) {
        stored = std::make_pair(std::string(entries), first_hidden);
        return std::optional<std::string>("[recall hint]");
      });
  const std::vector<std::string_view> lines = rtk::str::lines(filtered);
  ASSERT_GT(lines.size(), 22u) << filtered;
  EXPECT_EQ(lines[0], "Nix: 24 results (showing 20)");
  EXPECT_EQ(lines[1], "fq (0.18.0) - jq for binary formats");
  EXPECT_EQ(lines.size(), 23u) << filtered;
  EXPECT_EQ(lines[21], "… +4 more, refine the query");
  EXPECT_EQ(lines[22], "[recall hint]");

  ASSERT_TRUE(stored.has_value()) << "recovery called";
  const auto& [entries, first_hidden] = *stored;
  EXPECT_EQ(first_hidden, 21u);
  const std::vector<std::string_view> stored_lines = rtk::str::lines(entries);
  EXPECT_EQ(stored_lines.size(), 24u);
  for (size_t i = 0; i < 20 && i < stored_lines.size(); ++i) {
    EXPECT_EQ(stored_lines[i], lines[i + 1]);
  }
  EXPECT_EQ(stored_lines[23],
            "python314Packages.xstatic-jquery-ui (1.13.0.2) - jquery-ui packaged static files "
            "for python");
}

TEST(nix_cmd, untruncated_search_has_no_more_hint) {
  const std::string raw = fixture_str("search_ripgrep_stdout.txt");
  const std::string filtered =
      nix::detail::render_search(raw, false, [](std::string_view, size_t) -> std::optional<std::string> {
        rtk::panic("nothing to recall");
      });
  const std::vector<std::string_view> lines = rtk::str::lines(filtered);
  EXPECT_EQ(lines[0], "Nix: 9 results (showing 9)");
  EXPECT_EQ(lines.size(), 10u) << filtered;
  bool found = false;
  for (auto line : lines) {
    if (line == "vimPlugins.blink-ripgrep-nvim (2.2.7)") found = true;
  }
  EXPECT_TRUE(found);
}

/// nix prints no blank line after the last result.
TEST(nix_cmd, last_entry_without_description_is_kept) {
  const std::string raw = fixture_str("search_nodesc_last_stdout.txt");
  EXPECT_EQ(nix::detail::filter_nix_search(raw, 0),
            "Nix: 1 result (showing 1)\nvimPlugins.blink-ripgrep-nvim (2.2.7)");
}

TEST(nix_cmd, empty_stdout_shows_nothing) {
  EXPECT_EQ(nix::detail::filter_nix_search("", 0), "");
}

/// nix stops at the first evaluation error, after printing the results
/// found so far (here one, then the throw): a failed search's count is a
/// floor.
TEST(nix_cmd, failed_search_count_is_a_floor) {
  const std::string raw = fixture_str("search_warn_then_throw_stdout.txt");
  EXPECT_EQ(nix::detail::filter_nix_search(raw, 1),
            "Nix: at least 1 result (showing 1)\npackages.x86_64-linux.a-warned (1) - warned");
  EXPECT_TRUE(rtk::str::starts_with(nix::detail::filter_nix_search(raw, 0), "Nix: 1 result "));
}

/// The capture the runner hands over when stdout passes the cap: it skips
/// each line that no longer fits and keeps shorter ones after it
/// (src/core/stream.rs, CaptureOnly).
TEST(nix_cmd, count_is_a_lower_bound_at_the_capture_cap) {
  const std::string colour = fixture_str("search_jq_color_stdout.txt");
  const std::vector<std::string_view> stdout_ = rtk::str::lines(colour);
  // The cut from real lines: entry E1 still fits but its long
  // description D1 does not, the blank after it does, the next entry E2
  // does not, its short description D2 does and arrives with no entry
  // before it. Whole lines up to a few KiB short of the cap, then the
  // blank lines the runner keeps while it skips longer ones, leave
  // exactly the room this cut needs.
  std::vector<std::pair<std::string_view, std::string_view>> pairs;
  for (size_t i = 0; i + 1 < stdout_.size(); ++i) {
    if (rtk::str::starts_with(rtk::core::utils::strip_ansi(stdout_[i]), "* ") &&
        rtk::str::starts_with(rtk::core::utils::strip_ansi(stdout_[i + 1]), "  ")) {
      pairs.emplace_back(stdout_[i], stdout_[i + 1]);
    }
  }
  ASSERT_FALSE(pairs.empty()) << "pair";
  std::pair<std::string_view, std::string_view> max_pair = pairs[0];
  for (const auto& pair : pairs) {
    if (pair.second.size() > max_pair.second.size()) max_pair = pair;
  }
  const std::pair<std::string_view, std::string_view> e1_d1 = max_pair;

  std::optional<std::pair<std::string_view, std::string_view>> e2_d2;
  for (const auto& pair : pairs) {
    if (pair.first.size() > pair.second.size() + 1) {
      if (!e2_d2 || pair.second.size() < e2_d2->second.size()) e2_d2 = pair;
    }
  }
  ASSERT_TRUE(e2_d2.has_value()) << "pair";
  const std::string_view e1 = e1_d1.first;
  const std::string_view d1 = e1_d1.second;
  const std::string_view e2 = e2_d2->first;
  const std::string_view d2 = e2_d2->second;
  ASSERT_GE(d1.size(), d2.size() + 2);

  const size_t raw_cap = rtk::core::stream::RAW_CAP;
  std::string capped;
  for (;;) {
    bool filled = false;
    for (const auto& line : stdout_) {
      if (capped.size() + line.size() + 1 + 4096 > raw_cap) {
        filled = true;
        break;
      }
      capped += line;
      capped.push_back('\n');
    }
    if (filled) break;
  }
  capped.push_back('\n');
  while (raw_cap - capped.size() > e1.size() + 1 + d2.size() + 2) {
    capped.push_back('\n');
  }
  for (std::string_view line : {e1, d1, std::string_view(), e2, d2, std::string_view()}) {
    if (capped.size() + line.size() < raw_cap) {
      capped += line;
      capped.push_back('\n');
    }
  }
  EXPECT_TRUE(rtk::str::ends_with(capped, fmt::format("\n{}\n\n{}\n", e1, d2))) << "the cut";
  std::string stored;
  const std::string filtered =
      nix::detail::render_search(capped, false, [&](std::string_view entries, size_t) {
        stored = std::string(entries);
        return std::nullopt;
      });
  const std::vector<std::string_view> lines = rtk::str::lines(filtered);
  size_t total = 0;
  for (auto line : rtk::str::lines(capped)) {
    if (rtk::str::starts_with(rtk::core::utils::strip_ansi(line), "* ")) total += 1;
  }
  ASSERT_GT(lines.size(), 21u);
  EXPECT_EQ(lines[0], fmt::format("Nix: at least {} results (showing 20)", total));
  EXPECT_EQ(lines[21], fmt::format("… at least +{} more, refine the query", total - 20));
  EXPECT_EQ(lines.size(), 22u) << "the orphan description is not shown";
  // E1 lost its description and D2 its entry: D2 belongs to nothing.
  const std::string e1_stripped = rtk::core::utils::strip_ansi(e1);
  const std::string_view entry_text = rtk::str::strip_prefix(e1_stripped, "* ").value();
  const std::string e1_name = nix::detail::normalize_entry_name(entry_text);
  const std::vector<std::string_view> stored_views = rtk::str::lines(stored);
  EXPECT_EQ(stored_views.empty() ? std::string_view() : stored_views.back(), e1_name);

  // A long line skipped at the cut leaves stdout short of the cap:
  // ripwire's 256-byte description, the longest in the ripgrep capture.
  // Its entry fits, it does not, the blank after it does, and stdout
  // ends 255 bytes short of the cap: still a floor. (This pins the
  // margin from below, at 256 bytes, not its 64 KiB.)
  const std::string ripgrep = fixture_str("search_ripgrep_stdout.txt");
  const std::vector<std::string_view> lines_rg = rtk::str::lines(ripgrep);
  std::optional<size_t> long_index;
  for (size_t i = 0; i < lines_rg.size(); ++i) {
    if (lines_rg[i].size() > 250) {
      long_index = i;
      break;
    }
  }
  ASSERT_TRUE(long_index.has_value()) << "long line";
  const std::string_view entry = lines_rg[*long_index - 1];
  const std::string_view description = lines_rg[*long_index];
  std::string short_ = std::string();
  for (;;) {
    bool filled = false;
    for (const auto& line : lines_rg) {
      if (short_.size() + line.size() + 1 + 4096 > raw_cap) {
        filled = true;
        break;
      }
      short_ += line;
      short_.push_back('\n');
    }
    if (filled) break;
  }
  short_.push_back('\n');
  while (raw_cap - short_.size() > entry.size() + 1 + description.size()) {
    short_.push_back('\n');
  }
  for (std::string_view line : {entry, description, std::string_view()}) {
    if (short_.size() + line.size() < raw_cap) {
      short_ += line;
      short_.push_back('\n');
    }
  }
  EXPECT_EQ(raw_cap - short_.size(), description.size() - 1);
  EXPECT_TRUE(rtk::str::starts_with(nix::detail::render_search(short_, false, no_hint),
                                    "Nix: at least "));

  const std::string block = fixture_str("search_jq_stdout.txt");
  EXPECT_TRUE(
      rtk::str::starts_with(nix::detail::render_search(block, false, no_hint), "Nix: 24 results"));
}

/// Every result is either shown or counted, for every captured stdout. The
/// expected count comes from the same search run with `--json` on the nix
/// that printed the fixture, not from the parser under test; a fixture
/// added without its count fails here.
TEST(nix_cmd, every_printed_result_is_shown_or_counted) {
  const std::vector<std::pair<std::string, size_t>> JSON_COUNTS = {
      {"search_cr_and_blank_descriptions_stdout.txt", 3},
      {"search_desc_shapes_stdout.txt", 10},
      {"search_dirty_flake_stdout.txt", 2},
      {"search_hello_stdout.txt", 6},
      {"search_jq_broad_stdout.txt", 64},
      {"search_jq_color_stdout.txt", 24},
      {"search_jq_stdout.txt", 24},
      {"search_newline_and_cr_names_stdout.txt", 3},
      {"search_nix235_ripgrep_stdout.txt", 9},
      {"search_nodesc_last_stdout.txt", 1},
      {"search_only_tests_stdout.txt", 1},
      {"search_ripgrep_stdout.txt", 9},
      // `--json` fails on this flake: counted from its stdout capture.
      {"search_warn_then_throw_stdout.txt", 1},
  };
  const std::string dir = std::string(RTK_SOURCE_ROOT) + "/tests/fixtures/nix";
  size_t checked = 0;
  for (const auto& [name, expected] : JSON_COUNTS) {
    // `read_dir` walks the directory; the count table decides which entries matter.
    std::ifstream probe(dir + "/" + name, std::ios::binary);
    if (!probe) continue;
    const std::string raw = fixture_str(name);
    const std::string filtered = nix::detail::render_search(raw, false, no_hint);
    checked += 1;
    const std::string_view noun = expected == 1 ? "result" : "results";
    EXPECT_TRUE(rtk::str::starts_with(filtered, fmt::format("Nix: {} {} ", expected, noun)))
        << name << ": header\n" << filtered;
    size_t shown = 0;
    bool counting = true;
    const std::vector<std::string_view> lines = rtk::str::lines(filtered);
    for (size_t i = 1; i < lines.size(); ++i) {
      if (counting && !rtk::str::starts_with(lines[i], "…")) {
        shown += 1;
      } else {
        counting = false;
      }
    }
    size_t hidden = 0;
    for (auto line : lines) {
      std::optional<std::string_view> rest = rtk::str::strip_prefix(line, "… +");
      if (!rest) continue;
      const std::vector<std::string_view> words = rtk::str::split(*rest, ' ');
      if (words.empty()) continue;
      std::optional<size_t> parsed = rtk::str::parse<size_t>(words[0]);
      if (parsed) {
        hidden = *parsed;
        break;
      }
    }
    EXPECT_EQ(shown + hidden, expected) << name << ":\n" << filtered;
  }
  EXPECT_EQ(checked, JSON_COUNTS.size()) << "a listed fixture is missing";
}

/// Savings on a broad search (`nix search nixpkgs jq`, 64 results). Narrow
/// ones gain little or nothing: there the runner prints nix's own output
/// when the summary would not be smaller.
TEST(nix_cmd, broad_search_meets_the_savings_floor) {
  const std::string raw = fixture_str("search_jq_broad_stdout.txt");
  const std::string filtered = nix::detail::render_search(raw, false, no_hint);
  const double savings = 100.0 - static_cast<double>(count_tokens(filtered)) /
                                     static_cast<double>(count_tokens(raw)) * 100.0;
  EXPECT_GE(savings, 20.0) << "expected >=20% savings";
}

TEST(nix_cmd, pass_through_flags_are_read_from_tokens) {
  for (const auto& words :
       std::vector<std::vector<std::string_view>>{{"--debug", "search", "nixpkgs", "jq"},
                                                  {"--log-format", "raw", "search", "nixpkgs", "jq"},
                                                  {"--offline", "search", "--json", "nixpkgs", "jq"},
                                                  {"--trace-function-calls", "search", "nixpkgs", "jq"},
                                                  {"--verbose", "search", "nixpkgs", "jq"},
                                                  {"-v", "search", "nixpkgs", "jq"},
                                                  {"-vv", "search", "nixpkgs", "jq"},
                                                  {"search", "--debugger", "nixpkgs", "jq"},
                                                  {"search", "-Lv", "nixpkgs", "jq"},
                                                  {"search", "nixpkgs", "jq", "--json"},
                                                  {"search", "nixpkgs", "jq", "--log-format=internal-json"},
                                                  {"search", "nixpkgs", "jq", "--trace-function-calls"}}) {
    EXPECT_TRUE(nix::detail::passes_through(args(words))) << rtk::str::join(words, " ");
  }
  for (const auto& words :
       std::vector<std::vector<std::string_view>>{{"-L", "search", "nixpkgs", "jq"},
                                                  {"search", "--exclude", "--json", "nixpkgs"},
                                                  {"search", "--no-trace-function-calls", "nixpkgs", "jq"},
                                                  {"search", "-e", "--json", "nixpkgs", "jq"},
                                                  {"search", "-e", "-v", "nixpkgs", "jq"},
                                                  {"search", "nixpkgs", "--", "--json"},
                                                  {"search", "nixpkgs", "jsonnet"}}) {
    EXPECT_FALSE(nix::detail::passes_through(args(words))) << rtk::str::join(words, " ");
  }
}

TEST(nix_cmd, search_grammar_matches_its_table) {
  std::vector<std::string_view> long_value = {
      "arg",          "arg-from-file",  "arg-from-stdin",   "argstr",   "eval-store",
      "exclude",      "expr",           "file",             "include",  "inputs-from",
      "log-format",   "option",         "output-lock-file", "override-flake",
      "override-input", "reference-lock-file", "update-input"};
  std::vector<std::string_view> long_bool = {"debug", "debugger", "json",
                                             "trace-function-calls", "verbose"};
  std::vector<std::string_view> short_value = {"e", "f", "I"};
  std::vector<std::string_view> short_bool = {"v"};
  const arg_tokenizer::TakesValueRow rows[] = {
      arg_tokenizer::TakesValueRow{arg_tokenizer::TokenKind::Long, std::move(long_value),
                                   arg_tokenizer::ValueSpec::value()},
      arg_tokenizer::TakesValueRow{arg_tokenizer::TokenKind::Long, std::move(long_bool),
                                   std::nullopt},
      arg_tokenizer::TakesValueRow{arg_tokenizer::TokenKind::Short, std::move(short_value),
                                   arg_tokenizer::ValueSpec::value()},
      arg_tokenizer::TakesValueRow{arg_tokenizer::TokenKind::Short, std::move(short_bool),
                                   std::nullopt},
  };
  arg_tokenizer::assert_takes_value_table(nix::detail::SEARCH_GRAMMAR, rows);
}

TEST(nix_cmd, search_is_the_only_filtered_operation) {
  EXPECT_EQ(nix::detail::nix_operation(args({"search", "nixpkgs", "hello"})),
            std::optional<std::string_view>("search"));
  EXPECT_EQ(nix::detail::nix_operation(args({"--offline", "search", "nixpkgs", "ripgrep"})),
            std::optional<std::string_view>("search"));
  EXPECT_EQ(nix::detail::nix_operation(
                args({"--log-format", "bar", "search", "nixpkgs", "hello"})),
            std::optional<std::string_view>("search"));
  EXPECT_EQ(nix::detail::nix_operation(args({"build", "nixpkgs#hello"})),
            std::optional<std::string_view>("build"));
  EXPECT_EQ(nix::detail::nix_operation(
                args({"shell", "nixpkgs#cargo", "-c", "cargo", "build"})),
            std::optional<std::string_view>("shell"));
  EXPECT_EQ(nix::detail::nix_operation(
                args({"--option", "sandbox", "false", "eval", "--expr", "foo"})),
            std::optional<std::string_view>("eval"));
}

/// Flags in front of the subcommand: nix 2.36 accepts `-L` and `--`.
TEST(nix_cmd, operation_after_short_flag_attached_value_and_double_dash) {
  EXPECT_EQ(nix::detail::nix_operation(args({"-L", "search", "nixpkgs", "jq"})),
            std::optional<std::string_view>("search"));
  EXPECT_EQ(nix::detail::nix_operation(args({"--log-format=raw", "search", "nixpkgs", "jq"})),
            std::optional<std::string_view>("search"));
  EXPECT_EQ(nix::detail::nix_operation(args({"--", "search", "nixpkgs", "jq"})),
            std::optional<std::string_view>("search"));
  EXPECT_EQ(nix::detail::nix_operation(args({"--offline"})), std::nullopt);
}
