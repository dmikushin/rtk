// Port of the #[cfg(test)] mod tests of src/cmds/system/ast_grep_cmd.rs.
#include "cmds/system/ast_grep_cmd.hpp"

#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "support/fixture.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace ast_grep = rtk::cmds::system::ast_grep_cmd;
namespace arg_tokenizer = rtk::core::arg_tokenizer;

namespace {

size_t count_tokens(std::string_view s) { return rtk::str::split_whitespace(s).size(); }

std::string filtered(std::string_view raw, size_t max_per_file, size_t max_total) {
  return ast_grep::detail::filter_ast_grep(raw, max_per_file, max_total).text;
}

std::vector<std::string> args(const std::vector<std::string_view>& list) {
  std::vector<std::string> out;
  for (auto a : list) out.emplace_back(a);
  return out;
}

}  // namespace

TEST(ast_grep_cmd, test_groups_and_caps_by_file) {
  const std::string input =
      "src/a.rs:1:fn foo() {}\n"
      "src/a.rs:2:fn bar() {}\n"
      "src/a.rs:3:fn baz() {}\n"
      "src/b.rs:10:fn qux() {}\n";
  const std::string out = filtered(input, 2, 50);
  EXPECT_TRUE(rtk::str::contains(out, "src/a.rs:1:"));
  EXPECT_TRUE(rtk::str::contains(out, "src/a.rs:2:"));
  EXPECT_FALSE(rtk::str::contains(out, "src/a.rs:3:"));
  EXPECT_TRUE(rtk::str::contains(out, "1 more match line(s) in src/a.rs"));
  EXPECT_TRUE(rtk::str::contains(out, "src/b.rs:10:"));
}

TEST(ast_grep_cmd, test_empty_input) { EXPECT_EQ(filtered("", 5, 50), ""); }

TEST(ast_grep_cmd, test_unparseable_input_falls_back_unchanged) {
  const std::string input = "no colons here\njust plain text\n";
  EXPECT_EQ(filtered(input, 5, 50), input);
}

/// A scan diagnostic parses only on its locator line, so grouping it would
/// keep `  ┌─ a.rs:2:13` and discard the rule id, severity, message and
/// source line.
TEST(ast_grep_cmd, test_scan_diagnostic_shape_passes_through) {
  const std::string input =
      "warning[no-unwrap]: avoid unwrap\n"
      "  ┌─ a.rs:2:13\n"
      "  │\n"
      "2 │     let x = foo().unwrap();\n"
      "  │             ^^^^^^^^^^^^^^\n";
  EXPECT_EQ(filtered(input, 5, 50), input);
}

/// `max_total` can cut a file short before its own `max_per_file` cap is
/// reached; the per-file hint must still account for the remainder.
TEST(ast_grep_cmd, test_total_cap_hints_lines_it_cut) {
  const std::string input =
      "a.rs:1:one\n"
      "a.rs:2:two\n"
      "a.rs:3:three\n"
      "a.rs:4:four\n"
      "a.rs:5:five\n"
      "b.rs:1:six\n"
      "b.rs:2:seven\n"
      "b.rs:3:eight\n";
  const std::string out = filtered(input, 5, 6);
  EXPECT_TRUE(rtk::str::contains(out, "b.rs:1:six")) << out;
  EXPECT_FALSE(rtk::str::contains(out, "b.rs:2:seven")) << out;
  EXPECT_TRUE(rtk::str::contains(out, "2 more match line(s) in b.rs"))
      << "cut lines must be hinted, got: " << out;
}

/// A file the total cap skips outright carries match lines too. Reporting only how many
/// FILES were dropped left those lines out of every tally the output carried.
TEST(ast_grep_cmd, test_skipped_files_have_their_lines_counted) {
  std::string input;
  for (char file = 'a'; file <= 'd'; ++file) {
    for (size_t line = 1; line <= 10; ++line) {
      input += fmt::format("{}.rs:{}:match\n", file, line);
    }
  }
  const ast_grep::Filtered out = ast_grep::detail::filter_ast_grep(input, 5, 10);

  // Two files shown (5 lines each), two skipped entirely: 5 held back per shown file
  // and 10 per skipped one.
  EXPECT_TRUE(rtk::str::contains(out.text, "20 more match line(s) in 2 more file(s) not shown"))
      << out.text;
  EXPECT_EQ(out.hidden_lines, 30u) << out.text;

  // Every one of the 40 lines is either printed or counted.
  size_t shown = 0;
  for (auto line : rtk::str::lines(out.text)) {
    if (ast_grep::detail::MATCH_LINE_RE().is_match(line)) shown += 1;
  }
  EXPECT_EQ(shown + out.hidden_lines, 40u);
}

TEST(ast_grep_cmd, test_capped_output_always_carries_a_route_to_the_rest) {
  // The count is not the recovery. Whether or not the tee is available, the output has
  // to name something the reader can actually run.
  std::string input;
  for (char file = 'a'; file <= 'd'; ++file) {
    for (size_t line = 1; line <= 10; ++line) {
      input += fmt::format("{}.rs:{}:match\n", file, line);
    }
  }
  const ast_grep::Filtered out = ast_grep::detail::filter_ast_grep(input, 5, 10);
  EXPECT_GT(out.hidden_lines, 0u);
  // The trailer states the size of what is missing; `run` then appends the route.
  EXPECT_TRUE(rtk::str::contains(out.text, "not shown"))
      << "a count of the cut lines: " << out.text;
}

TEST(ast_grep_cmd, test_nothing_held_back_reports_no_hidden_lines) {
  const std::string input = "a.rs:1:one\nb.rs:2:two\n";
  EXPECT_EQ(ast_grep::detail::filter_ast_grep(input, 5, 50).hidden_lines, 0u);
  EXPECT_EQ(ast_grep::detail::filter_ast_grep("", 5, 50).hidden_lines, 0u);
  EXPECT_EQ(ast_grep::detail::filter_ast_grep("not parseable\n", 5, 50).hidden_lines, 0u);
}

/// Once the line names `run`, a positional spelled like another subcommand is that run's
/// pattern or its path. That is what the `run` short-circuit ahead of the
/// `OTHER_SUBCOMMANDS` scan buys, and dropping the short-circuit fails here and nowhere
/// else -- the arity of the options themselves is pinned by the two tests below.
TEST(ast_grep_cmd, test_a_run_flag_value_is_not_read_as_a_subcommand) {
  for (std::string_view pattern : ast_grep::OTHER_SUBCOMMANDS) {
    EXPECT_TRUE(ast_grep::detail::filters_this_invocation(args({"run", "-p", pattern, "src/"})))
        << "-p " << pattern;
    EXPECT_TRUE(ast_grep::detail::filters_this_invocation(args({"run", "--pattern", pattern})))
        << "--pattern " << pattern;
  }
  EXPECT_TRUE(ast_grep::detail::filters_this_invocation(
      args({"run", "--globs", "outline", "-p", "$A"})));
}

/// Arity, probed with the token whose presence flips the routing: an option missing from
/// `run`'s table stops consuming the argument after it, which leaves a `--stdin` there
/// standing as a flag and turns a search into a passthrough. Every entry is pinned that
/// way, so dropping one fails here rather than quietly costing compression.
TEST(ast_grep_cmd, test_a_run_option_value_is_not_read_as_a_flag) {
  for (std::string_view opt :
       {"-p", "-k", "-r", "-l", "-j", "-A", "-B", "-C", "--pattern", "--selector",
        "--strictness", "--kind", "--rewrite", "--lang", "--no-ignore", "--globs",
        "--threads", "--color", "--inspect", "--after", "--before", "--context", "--heading"}) {
    EXPECT_TRUE(ast_grep::detail::filters_this_invocation(
        args({"run", opt, "--stdin", "-p", "$A"})))
        << opt;
  }
}

/// The other direction of the same table: an option that takes no separate value must not
/// acquire one here, or it swallows the `--stdin` behind it and a run reading from the
/// pipe gets captured. Two kinds qualify -- the flags ast-grep gives no value at all, and
/// `--json`/`--debug-query`, which take one only when it is attached with `=`.
TEST(ast_grep_cmd, test_a_valueless_run_flag_does_not_swallow_the_next_argument) {
  for (std::string_view flag :
       {"--follow", "-U", "--update-all", "--files-with-matches", "--json", "--debug-query"}) {
    EXPECT_FALSE(ast_grep::detail::filters_this_invocation(
        args({"run", flag, "--stdin", "-p", "$A"})))
        << flag;
  }
}

/// An interactive run writes its prompts to stdout but reads the answers from /dev/tty,
/// so capture leaves it waiting on a terminal that has been shown nothing.
TEST(ast_grep_cmd, test_an_interactive_run_is_not_captured) {
  EXPECT_FALSE(
      ast_grep::detail::filters_this_invocation(args({"run", "-i", "-p", "$A", "-r", "$A"})));
  EXPECT_FALSE(
      ast_grep::detail::filters_this_invocation(args({"run", "--interactive", "-p", "$A"})));
  EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({"-i", "-p", "$A", "src/"})));
  // Clustered too: `-ip X` is how the session is usually opened.
  EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({"run", "-ip", "$A"})));
  // ... while in `-pi` the `i` is `-p`'s attached value, which is an ordinary search.
  EXPECT_TRUE(ast_grep::detail::filters_this_invocation(args({"run", "-pi", "src/"})));
  // Past `--` it is a path again, and `-U` applies every rewrite without asking.
  EXPECT_TRUE(ast_grep::detail::filters_this_invocation(args({"run", "-p", "$A", "--", "-i"})));
  EXPECT_TRUE(
      ast_grep::detail::filters_this_invocation(args({"run", "-U", "-p", "$A", "-r", "$A"})));
}

/// A directory whose name no subcommand has is a path like any other, and the search over it
/// is routed to the filter.
TEST(ast_grep_cmd, test_a_directory_named_like_no_subcommand_is_a_path) {
  EXPECT_TRUE(ast_grep::detail::filters_this_invocation(args({"-p", "$A", "docs"})));
  EXPECT_TRUE(ast_grep::detail::filters_this_invocation(args({"run", "-p", "$A", "docs"})));
}

TEST(ast_grep_cmd, test_a_global_option_value_does_not_hide_the_subcommand) {
  // The other direction, and the one that costs correctness: an option ahead of the
  // subcommand must not let `lsp` slide into first position unnoticed. `-c/--config` is
  // the only global option that takes a value.
  EXPECT_FALSE(
      ast_grep::detail::filters_this_invocation(args({"--config", "sg.yml", "scan"})));
  EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({"-c", "sg.yml", "test"})));
  EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({"-c", "sg.yml", "lsp"})));
  // The case the table is there for: a config file named `run` would otherwise stand in
  // first position and make `lsp` read as a search.
  EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({"-c", "run", "lsp"})));
  EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({"--config", "run", "lsp"})));
  // And an option this table does not know keeps the conservative answer.
  EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({"--future-flag", "lsp"})));
}

/// The list itself, spelled out. The tests around it iterate it, so a name dropped from
/// the list takes its assertions with it: only the few names hardcoded elsewhere would
/// still fail something, and `outline` or `help` could go back to being captured with the
/// suite green.
TEST(ast_grep_cmd, test_the_passthrough_set_is_ast_greps_subcommand_list) {
  const std::string_view expected[] = {"scan",        "test", "new",        "lsp",
                                       "outline",     "completions", "help"};
  std::vector<std::string_view> actual;
  for (std::string_view name : ast_grep::OTHER_SUBCOMMANDS) actual.push_back(name);
  std::vector<std::string_view> compare;
  for (std::string_view name : expected) compare.push_back(name);
  EXPECT_EQ(actual, compare);
}

TEST(ast_grep_cmd, test_only_run_is_filtered) {
  EXPECT_TRUE(ast_grep::detail::filters_this_invocation(args({"run", "-p", "$A", "src/"})));
  EXPECT_TRUE(ast_grep::detail::filters_this_invocation(args({"-p", "$A", "src/"})));
  for (std::string_view sub : ast_grep::OTHER_SUBCOMMANDS) {
    EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({sub}))) << sub;
  }
  EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({"scan", "--report-style", "short"})));
  // A directory named `run` does not make a scan one.
  EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({"scan", "run"})));
  // `run --stdin` reads the source from the pipe capturing would close.
  EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({"run", "-p", "$A", "--stdin"})));
}

/// A subcommand sitting behind a flag whose arity RTK does not know would land in first
/// position and read as `run` -- handing an editor a closed stdin again.
TEST(ast_grep_cmd, test_a_subcommand_behind_any_flag_is_still_a_subcommand) {
  for (std::string_view flag : {"--color", "--heading", "--no-ignore", "--globs", "--threads"}) {
    EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({flag, "always", "lsp"})))
        << flag;
    EXPECT_FALSE(ast_grep::detail::filters_this_invocation(args({flag, "always", "scan"})))
        << flag;
  }
}

/// Past `--` everything is a path, including one spelled `--json`: that is not a request
/// for structured output, and treating it as one gave up the filter.
TEST(ast_grep_cmd, test_json_is_read_from_tokens_not_raw_argv) {
  EXPECT_TRUE(ast_grep::detail::requests_json(args({"run", "-p", "$A", "--json"})));
  EXPECT_TRUE(ast_grep::detail::requests_json(args({"run", "-p", "$A", "--json=stream"})));
  EXPECT_TRUE(ast_grep::detail::requests_json(args({"-p", "$A", "--json", "src/"})));
  EXPECT_FALSE(ast_grep::detail::requests_json(args({"run", "-p", "$A", "src/"})));
  EXPECT_FALSE(ast_grep::detail::requests_json(args({"run", "-p", "$A", "--", "--json"})));
  EXPECT_FALSE(ast_grep::detail::requests_json(args({"-p", "--json", "src/"})));
}

/// Past `--` everything is a path, so a directory named after a subcommand is one.
TEST(ast_grep_cmd, test_a_path_past_the_boundary_is_not_a_subcommand) {
  EXPECT_TRUE(ast_grep::detail::filters_this_invocation(args({"run", "-p", "$A", "--", "scan"})));
  EXPECT_TRUE(ast_grep::detail::filters_this_invocation(args({"-p", "$A", "--", "lsp"})));
  EXPECT_TRUE(
      ast_grep::detail::filters_this_invocation(args({"run", "-p", "$A", "--", "--stdin"})));
}

TEST(ast_grep_cmd, test_real_fixture_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/ast_grep_lazylock_raw.txt");
  const ast_grep::Filtered output =
      ast_grep::detail::filter_ast_grep(input, ast_grep::DEFAULT_MAX_PER_FILE,
                                        ast_grep::DEFAULT_MAX_TOTAL);

  const size_t input_tokens = count_tokens(input);
  const size_t output_tokens = count_tokens(output.text);
  const double savings =
      100.0 - static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0;

  // Measured at ~84% on this fixture. Pinned well above the 20% release floor so a
  // change that quietly stops compacting is caught here rather than in a release review.
  EXPECT_GE(savings, 60.0) << fmt::format(
      "ast-grep filter: expected >=60% savings, got ({:.1f})% ({} -> {} tokens)", savings,
      input_tokens, output_tokens);

  // Every line the fixture holds is either printed or counted.
  size_t shown = 0;
  for (auto line : rtk::str::lines(output.text)) {
    if (ast_grep::detail::MATCH_LINE_RE().is_match(line)) shown += 1;
  }
  size_t total = 0;
  for (auto line : rtk::str::lines(input)) {
    if (!rtk::str::trim(line).empty()) total += 1;
  }
  EXPECT_EQ(shown + output.hidden_lines, total)
      << fmt::format("{} of {} fixture lines went uncounted", total - shown - output.hidden_lines,
                     total);
}

/// Each of `run`'s value-taking options owns the argument after it, in both spellings, so
/// no value reads as a path and `--debug-query` leaves the next argument alone.
TEST(ast_grep_cmd, test_run_option_values_are_not_paths) {
  const std::vector<std::string> line =
      args({"run", "-j", "4", "--threads", "2", "-k", "call", "--kind", "id", "--no-ignore",
            "hidden", "--inspect", "summary", "--heading", "never", "--color", "never",
            "--debug-query", "src/"});
  const std::vector<arg_tokenizer::Token> tokens =
      arg_tokenizer::tokenize_grammar(line, ast_grep::RUN_GRAMMAR);
  std::vector<std::string_view> free;
  for (const auto& token : tokens) {
    if (token.is_free_positional()) free.push_back(token.text);
  }
  const std::vector<std::string_view> expected = {"run", "src/"};
  EXPECT_EQ(free, expected);
}

TEST(ast_grep_cmd, test_global_grammar_matches_its_table) {
  std::vector<std::string_view> long_names = {"config"};
  std::vector<std::string_view> short_names = {"c"};
  const arg_tokenizer::TakesValueRow rows[] = {
      arg_tokenizer::TakesValueRow{arg_tokenizer::TokenKind::Long, std::move(long_names),
                                   arg_tokenizer::ValueSpec::value()},
      arg_tokenizer::TakesValueRow{arg_tokenizer::TokenKind::Short, std::move(short_names),
                                   arg_tokenizer::ValueSpec::value()},
  };
  arg_tokenizer::assert_takes_value_table(ast_grep::GLOBAL_GRAMMAR, rows);
}

TEST(ast_grep_cmd, test_run_grammar_matches_its_table) {
  std::vector<std::string_view> long_value = {
      "after",     "before",   "color",   "config",  "context",  "globs",   "heading",
      "inspect",   "kind",     "lang",    "no-ignore", "pattern", "rewrite", "selector",
      "strictness", "threads"};
  std::vector<std::string_view> short_value = {"A", "B", "C", "c", "j", "k", "l", "p", "r"};
  std::vector<std::string_view> long_bool = {"interactive", "stdin"};
  std::vector<std::string_view> short_bool = {"i"};
  std::vector<std::string_view> long_attached = {"debug-query", "json"};
  const arg_tokenizer::TakesValueRow rows[] = {
      arg_tokenizer::TakesValueRow{arg_tokenizer::TokenKind::Long, std::move(long_value),
                                   arg_tokenizer::ValueSpec::value()},
      arg_tokenizer::TakesValueRow{arg_tokenizer::TokenKind::Short, std::move(short_value),
                                   arg_tokenizer::ValueSpec::value()},
      arg_tokenizer::TakesValueRow{arg_tokenizer::TokenKind::Long, std::move(long_bool),
                                   std::nullopt},
      arg_tokenizer::TakesValueRow{arg_tokenizer::TokenKind::Short, std::move(short_bool),
                                   std::nullopt},
      arg_tokenizer::TakesValueRow{arg_tokenizer::TokenKind::Long, std::move(long_attached),
                                   arg_tokenizer::ValueSpec::attached_only()},
  };
  arg_tokenizer::assert_takes_value_table(ast_grep::RUN_GRAMMAR, rows);
}
