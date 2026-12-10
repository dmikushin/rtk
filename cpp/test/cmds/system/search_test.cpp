// Tests for cpp/src/cmds/system/search.cpp, ported from `#[cfg(test)] mod tests` in
// src/cmds/system/search.rs. Every `#[test]` keeps its Rust name; the helpers the Rust test
// module defines (extract_pattern_path, detected, detected_for, first_token_is) are here too,
// since only the tests use them.
#include "cmds/system/search.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/config.hpp"
#include "core/test_isolation.hpp"
#include "core/utils.hpp"

namespace rtk::cmds::system::search {
namespace {

using detail::clean_line;
using detail::compact_path;
using detail::DetectedFlags;
using detail::fold_path_prefix;
using detail::is_context_token;
using detail::is_format_flag_token;
using detail::match_block;
using detail::parse_match_line;
using detail::SearchStreamFilter;
using detail::tokenize_search_args;
using detail::unparsed_signal;
using detail::wants_show_file;

using TokenList = std::vector<rtk::core::arg_tokenizer::Token>;

/// A `&[&str]` argument list. Rust writes `&["-rn", "foo", "."]`; a C++ braced list binds to
/// this vector, and the overload below covers Rust's `Vec<String>` call sites.
using Args = std::vector<std::string>;

/// Rust's `&["a", "b"]` at these call sites: `{"a", "b"}` builds the vector.
Args args(std::initializer_list<std::string_view> items) {
  Args out;
  for (std::string_view item : items) out.emplace_back(item);
  return out;
}

/// [`super::extract_pattern_path`] on `args`, tokenized as [`run`] tokenizes them.
std::tuple<std::vector<std::string>, std::vector<std::string>, std::vector<std::string>, bool,
           DetectedFlags>
extract_pattern_path(const Args& list, Engine engine) {
  const TokenList tokens = tokenize_search_args(std::span<const std::string>(list), engine);
  return detail::extract_pattern_path(tokens, engine);
}

/// Whether `question` holds for the first token of `arg`, read with `engine`'s grammar.
bool first_token_is(Engine engine, std::string_view arg, bool (*question)(Engine, const Token&)) {
  const Args list = args({arg});
  const TokenList tokens = tokenize_search_args(std::span<const std::string>(list), engine);
  return question(engine, tokens[0]);
}

DetectedFlags detected_for(Engine engine, const Args& list) {
  Args with_pattern = args({"pattern"});
  with_pattern.insert(with_pattern.end(), list.begin(), list.end());
  return std::get<4>(extract_pattern_path(with_pattern, engine));
}

/// What production computes for these args, so a change to the real detector shows up here
/// rather than only in a test-only twin of it.
DetectedFlags detected(const Args& list) { return detected_for(Engine::Grep, list); }

// --- production items --------------------------------------------------------------

TEST(Search, test_clean_line) {
  const std::string line = "            const result = someFunction();";
  const std::string cleaned = clean_line(line, 50, nullptr, "result");
  EXPECT_FALSE(rtk::str::starts_with(cleaned, ' '));
  EXPECT_LE(cleaned.size(), 50u);
}

TEST(Search, test_compact_path) {
  const std::string path = "/Users/patrick/dev/project/src/components/Button.tsx";
  const std::string compact = compact_path(path);
  EXPECT_LE(compact.size(), 60u);
}

TEST(Search, streaming_search_preserves_native_shape) {
  SearchStreamFilter filter(false, true, 10, 0, false);

  EXPECT_EQ(filter.feed_line("engine warning"), std::optional<std::string>("engine warning\n"));
  EXPECT_EQ(filter.feed_line(std::string("(standard input)") + '\0' + "1:match"),
            std::optional<std::string>("1:match\n"));
}

TEST(Search, streaming_search_reports_the_cap_once) {
  SearchStreamFilter filter(false, true, 1, 0, false);

  EXPECT_EQ(filter.feed_line(std::string("(standard input)") + '\0' + "1:first"),
            std::optional<std::string>("1:first\n"));
  EXPECT_EQ(filter.feed_line(std::string("(standard input)") + '\0' + "2:second"),
            std::optional<std::string>("[rtk] output capped at 1 results\n"));
  EXPECT_EQ(filter.feed_line(std::string("(standard input)") + '\0' + "3:third"),
            std::optional<std::string>());
  EXPECT_EQ(filter.feed_line("--"), std::optional<std::string>());
}

TEST(Search, test_clean_line_multibyte) {
  // Thai text that exceeds max_len in bytes
  const std::string line = "  สวัสดีครับ นี่คือข้อความที่ยาวมากสำหรับทดสอบ  ";
  const std::string cleaned = clean_line(line, 20, nullptr, "ครับ");
  // Should not panic
  EXPECT_FALSE(cleaned.empty());
}

TEST(Search, test_clean_line_emoji) {
  const std::string line = "🎉🎊🎈🎁🎂🎄 some text 🎃🎆🎇✨";
  const std::string cleaned = clean_line(line, 15, nullptr, "text");
  EXPECT_FALSE(cleaned.empty());
}

// --- fold_path_prefix / is_bare_file_list ---

TEST(Search, fold_path_prefix_folds_shared_dir_into_header) {
  const std::string raw =
      "/home/u/proj/src/a/foo.rs\n/home/u/proj/src/a/bar.rs\n/home/u/proj/src/b/baz.rs\n";
  EXPECT_EQ(fold_path_prefix(raw),
            std::optional<std::string>(
                "/home/u/proj/src/ (3 files)\na/foo.rs\na/bar.rs\nb/baz.rs\n"));
}

TEST(Search, fold_path_prefix_keeps_engine_order_and_relative_paths) {
  const std::string raw = "src/z.rs\nsrc/a.rs\n";
  EXPECT_EQ(fold_path_prefix(raw),
            std::optional<std::string>("src/ (2 files)\nz.rs\na.rs\n"));
}

TEST(Search, fold_path_prefix_cuts_on_whole_components) {
  // `/a/foobar` and `/a/foobaz` share `/a/`, never the byte run `/a/fooba`.
  const std::string raw = "/a/foobar/x\n/a/foobaz/y\n";
  EXPECT_EQ(fold_path_prefix(raw),
            std::optional<std::string>("/a/ (2 files)\nfoobar/x\nfoobaz/y\n"));
}

TEST(Search, fold_path_prefix_never_folds_into_a_filename) {
  // The shared prefix is a directory only; a file that sits at the prefix root keeps its
  // full name.
  const std::string raw = "/a/b/c.rs\n/a/b/d/e.rs\n";
  EXPECT_EQ(fold_path_prefix(raw),
            std::optional<std::string>("/a/b/ (2 files)\nc.rs\nd/e.rs\n"));
}

TEST(Search, fold_path_prefix_none_when_nothing_to_fold) {
  EXPECT_EQ(fold_path_prefix(""), std::optional<std::string>()) << "empty";
  EXPECT_EQ(fold_path_prefix("/a/b/c.rs\n"), std::optional<std::string>()) << "single line";
  EXPECT_EQ(fold_path_prefix("a.rs\nb.rs\n"), std::optional<std::string>()) << "bare filenames";
  EXPECT_EQ(fold_path_prefix("/x/a.rs\n/y/b.rs\n"), std::optional<std::string>())
      << "only `/` shared";
  EXPECT_EQ(fold_path_prefix("src/a.rs\nlib/b.rs\n"), std::optional<std::string>())
      << "no shared dir";
  EXPECT_EQ(fold_path_prefix("/a/b.rs\n\n/a/c.rs\n"), std::optional<std::string>()) << "blank line";
  EXPECT_EQ(fold_path_prefix(std::string("/a/b.rs") + '\0' + "/a/c.rs" + '\0'),
            std::optional<std::string>())
      << "NUL-joined (-Z)";
  EXPECT_EQ(fold_path_prefix("/a/x\r\n/a/y\n"), std::optional<std::string>()) << "CR in a name";
  EXPECT_EQ(fold_path_prefix("\x1b]8;;file:///a/x\x1b\\/a/x\n\x1b]8;;file:///a/y\x1b\\/a/y\n"),
            std::optional<std::string>())
      << "OSC 8 hyperlink";
}

TEST(Search, fold_path_prefix_is_lossless) {
  const std::string raw = "/p/q/a.rs\n/p/q/r/b.rs\n/p/q/c.rs\n";
  std::optional<std::string> folded_opt = fold_path_prefix(raw);
  ASSERT_TRUE(folded_opt.has_value());
  const std::string& folded = *folded_opt;
  const std::vector<std::string_view> lines = rtk::str::lines(folded);
  ASSERT_FALSE(lines.empty());
  const std::string_view header = lines[0];
  std::optional<std::string_view> prefix_opt = rtk::str::strip_suffix(header, " (3 files)");
  ASSERT_TRUE(prefix_opt.has_value());
  const std::string_view prefix = *prefix_opt;
  std::string rebuilt;
  for (size_t index = 1; index < lines.size(); index++) {
    rebuilt.append(fmt::format("{}{}\n", prefix, lines[index]));
  }
  EXPECT_EQ(rebuilt, raw);
}

TEST(Search, bare_file_list_detects_list_flags_per_engine) {
  EXPECT_TRUE(is_bare_file_list(Engine::Grep, args({"-rl", "foo", "."})));
  EXPECT_TRUE(is_bare_file_list(Engine::Grep, args({"-L", "foo", "."})));
  EXPECT_TRUE(is_bare_file_list(Engine::Grep, args({"--files-with-matches", "foo"})));
  EXPECT_TRUE(is_bare_file_list(Engine::Rg, args({"-l", "foo"})));
  EXPECT_TRUE(is_bare_file_list(Engine::Rg, args({"--files", "src"})));
  // rg's -L is --follow, not a list.
  EXPECT_FALSE(is_bare_file_list(Engine::Rg, args({"-L", "foo"})));
  EXPECT_FALSE(is_bare_file_list(Engine::Grep, args({"-rn", "foo", "."})));
}

TEST(Search, bare_file_list_rejects_other_shape_flags) {
  // Each of these changes or removes the path line, so the list must stay verbatim.
  EXPECT_FALSE(is_bare_file_list(Engine::Grep, args({"-lc", "foo", "."})));
  EXPECT_FALSE(is_bare_file_list(Engine::Grep, args({"-lZ", "foo", "."})));
  EXPECT_FALSE(is_bare_file_list(Engine::Grep, args({"-l", "--null", "foo", "."})));
  EXPECT_FALSE(is_bare_file_list(Engine::Grep, args({"-lq", "foo", "."})));
  EXPECT_FALSE(is_bare_file_list(Engine::Rg, args({"-l", "--json", "foo"})));
  EXPECT_FALSE(is_bare_file_list(Engine::Rg, args({"--files", "--null"})));
  // `-e -l` is a pattern, not the list flag.
  EXPECT_FALSE(is_bare_file_list(Engine::Grep, args({"-e", "-l", "."})));
}

// --- extract_pattern_path ---
//
// parse_cluster/ClusterResult were replaced by arg_tokenizer::tokenize; the
// extract_pattern_path tests below exercise the same short-cluster/value-taking/`-e`
// behavior end-to-end instead of unit-testing the internal cluster scanner directly.

TEST(Search, test_extract_simple) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"foo", "src/"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_EQ(paths, args({"src/"}));
  EXPECT_TRUE(flags.empty());
}

TEST(Search, test_extract_engine_specific_long_value_flags) {
  // grep 3.11: `--include`/`--exclude-dir`/... require a separate value, and rg has no
  // such flags at all. Missing them made the glob the pattern and the pattern a file.
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"--include", "*.txt", "-r", "match", "."}), Engine::Grep);
    EXPECT_EQ(patterns, args({"match"}));
    EXPECT_EQ(paths, args({"."}));
    EXPECT_EQ(flags, args({"--include", "*.txt", "-r"}));
  }
  // grep's --color[=WHEN] attaches its value; rg's --color takes the next token.
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"--color", "match", "a.txt"}), Engine::Grep);
    EXPECT_EQ(patterns, args({"match"}));
    EXPECT_EQ(paths, args({"a.txt"}));
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"--color", "never", "match", "a.txt"}), Engine::Rg);
    EXPECT_EQ(patterns, args({"match"}));
    EXPECT_EQ(paths, args({"a.txt"}));
  }
}

TEST(Search, test_context_detection_covers_greps_numeric_shorthand) {
  // grep's `-1` is `--context=1`. Missing it dropped the `--` separators between
  // non-contiguous context blocks, so two far-apart hunks read as one run.
  EXPECT_TRUE(first_token_is(Engine::Grep, "-1", is_context_token));
  EXPECT_TRUE(first_token_is(Engine::Grep, "-12", is_context_token));
  EXPECT_TRUE(first_token_is(Engine::Grep, "-C3", is_context_token));
  EXPECT_TRUE(first_token_is(Engine::Grep, "--context", is_context_token));
  EXPECT_FALSE(first_token_is(Engine::Grep, "-n", is_context_token));

  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-1", "TODO", "f.txt"}), Engine::Grep);
  EXPECT_TRUE(detected_flags.context);
}

TEST(Search, test_help_short_circuit_respects_the_boundary_and_the_engine) {
  auto asks = [](Engine engine, const Args& list) -> bool {
    const TokenList tokens = tokenize_search_args(std::span<const std::string>(list), engine);
    return detail::asks_for_help(engine, tokens);
  };

  EXPECT_TRUE(asks(Engine::Grep, args({"--version"})));
  // Past `--` it is the pattern to search for, not a request for the banner.
  EXPECT_FALSE(asks(Engine::Grep, args({"--", "--version", "f.txt"})));
  // `-h` is rg's --help but grep's --no-filename.
  EXPECT_TRUE(asks(Engine::Rg, args({"-h"})));
  EXPECT_TRUE(asks(Engine::Rg, args({"--help"})));
  EXPECT_TRUE(asks(Engine::Grep, args({"--help"})));
  EXPECT_FALSE(asks(Engine::Grep, args({"-h", "TODO", "f.txt"})));
  // `-V` is `--version`'s short spelling in both engines, alone or in a cluster.
  EXPECT_TRUE(asks(Engine::Grep, args({"-V"})));
  EXPECT_TRUE(asks(Engine::Rg, args({"-V"})));
  EXPECT_TRUE(asks(Engine::Rg, args({"-nV", "TODO"})));
  EXPECT_FALSE(asks(Engine::Rg, args({"--", "-V"})));
}

TEST(Search, test_rg_dash_zero_is_the_null_shape_flag) {
  // rg's `-0` is `--null`: rg joins each path to its line with a NUL, so RTK passes the
  // command through rather than regrouping it. grep's `--null` is `-Z` instead.
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"-0"})));
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"-n0"})));
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"--null"})));
  EXPECT_FALSE(has_format_flag(Engine::Grep, args({"-0"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-Z"})));
  EXPECT_FALSE(has_format_flag(Engine::Rg, args({"-Z"})));
  // A shape flag of one engine is not one of the other's.
  EXPECT_FALSE(has_format_flag(Engine::Grep, args({"--json"})));
  EXPECT_FALSE(has_format_flag(Engine::Rg, args({"--silent"})));
}

TEST(Search, test_no_filename_is_honoured_at_display_not_forwarded) {
  // RTK forces `-H` so it can parse the output, so the user's `-h`/`--no-filename` has to
  // be applied when printing -- forwarded, it wins as the later flag, the NUL-separated
  // parse fails on every line, and the whole search runs a second time.
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"--no-filename", "x", "a.txt"}), Engine::Grep);
    EXPECT_EQ(detected_flags.show_file, std::optional<bool>(false));
    bool has_no_filename = false;
    for (const auto& f : flags) {
      if (f == "--no-filename") has_no_filename = true;
    }
    EXPECT_FALSE(has_no_filename);
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-ih", "x", "a.txt"}), Engine::Grep);
    EXPECT_EQ(detected_flags.show_file, std::optional<bool>(false));
    EXPECT_EQ(flags, args({"-i"})) << "the rest of the cluster survives";
  }

  // Both engines arbitrate the pair by last-one-wins, so RTK must too.
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-h", "-H", "x", "a.txt"}), Engine::Grep);
    EXPECT_EQ(detected_flags.show_file, std::optional<bool>(true));
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-H", "-h", "x", "a.txt"}), Engine::Grep);
    EXPECT_EQ(detected_flags.show_file, std::optional<bool>(false));
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-Hh", "x", "a.txt"}), Engine::Grep);
    EXPECT_EQ(detected_flags.show_file, std::optional<bool>(false)) << "within one cluster too";
  }

  // rg's -N is its --no-line-number; withheld for the same reason as -h.
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-nN", "x", "a.txt"}), Engine::Rg);
    EXPECT_FALSE(detected_flags.show_line);
    bool has_n = false;
    for (const auto& f : flags) {
      if (rtk::str::contains(f, 'N')) has_n = true;
    }
    EXPECT_FALSE(has_n);
  }
}

TEST(Search, test_rg_unwraps_an_equals_attached_short_value_but_grep_does_not) {
  // rg accepts `-A=1` and strips the `=`; GNU grep answers "invalid context length
  // argument", so RTK must not normalise it for grep.
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-A=1", "x", "a.txt"}), Engine::Rg);
    EXPECT_EQ(flags, args({"-A", "1"}));
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-A=1", "x", "a.txt"}), Engine::Grep);
    EXPECT_EQ(flags, args({"-A", "=1"}));
  }
}

TEST(Search, test_extract_patterns_from_file_leaves_every_positional_a_path) {
  // `-f`/`--file` supplies the patterns like `-e` does. Taking the first positional as
  // the pattern instead left no path at all, so the engine read stdin (a hang) or walked
  // the cwd, and `rtk grep -f pats.txt a.txt` answered "no matches" for a file that had
  // one.
  const std::vector<Args> cases = {
      args({"-f", "pats.txt", "a.txt"}),
      args({"--file", "pats.txt", "a.txt"}),
      args({"-fpats.txt", "a.txt"}),
      args({"--file=pats.txt", "a.txt"}),
  };
  for (const Args& list : cases) {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(list, Engine::Grep);
    EXPECT_TRUE(patterns.empty());
    EXPECT_EQ(paths, args({"a.txt"}));
  }
}

TEST(Search, test_extract_engine_specific_short_value_flags) {
  // `-E` is grep's boolean --extended-regexp but rg's --encoding, which takes a value.
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-E", "match", "a.txt"}), Engine::Grep);
    EXPECT_EQ(patterns, args({"match"}));
    EXPECT_EQ(paths, args({"a.txt"}));
    EXPECT_EQ(flags, args({"-E"}));
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-E", "utf8", "match", "a.txt"}), Engine::Rg);
    EXPECT_EQ(patterns, args({"match"}));
    EXPECT_EQ(paths, args({"a.txt"}));
  }
}

TEST(Search, test_extract_with_bool_flag) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-i", "foo", "src/"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_EQ(paths, args({"src/"}));
  EXPECT_EQ(flags, args({"-i"}));
}

TEST(Search, test_extract_value_taking_flag) {
  // -A 2 must not steal "error" as its value
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-A", "2", "error", "src"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"error"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"-A", "2"}));
}

TEST(Search, test_extract_cluster_keeps_r) {
  // -rn: r kept, passed straight to grep
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-rn", "foo", "src"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"-rn"}));
}

TEST(Search, test_extract_cluster_ending_in_e) {
  // -rne PATTERN: rn kept, e consumes PATTERN as the pattern
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-rne", "PATTERN", "src"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"PATTERN"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"-rn"}));
}

TEST(Search, test_extract_cluster_ending_in_value_flag) {
  // -rA 2: r kept as its own flag, A consumes 2 as context value
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-rA", "2", "foo", "src"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"-r", "-A", "2"}));
}

TEST(Search, test_extract_multi_path) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"TODO", "src", "tests"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"TODO"}));
  EXPECT_EQ(paths, args({"src", "tests"}));
  EXPECT_TRUE(flags.empty());
}

TEST(Search, test_extract_glob_value) {
  // -g '*.md' must not steal "agent" as its value
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-i", "x", "agent", "-g", "*.md"}), Engine::Rg);
  EXPECT_EQ(patterns, args({"x"}));
  EXPECT_EQ(paths, args({"agent"}));
  EXPECT_EQ(flags, args({"-i", "-g", "*.md"}));
}

TEST(Search, test_extract_e_flag) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-e", "fn run", "src"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"fn run"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_TRUE(flags.empty());
}

TEST(Search, test_extract_multi_e) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-e", "foo", "-e", "bar", "src"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"foo", "bar"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_TRUE(flags.empty());
}

TEST(Search, test_extract_dashdash_boundary) {
  // After --, args are positional even if they look like flags
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"--", "--version"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"--version"}));
  EXPECT_TRUE(paths.empty());
  EXPECT_TRUE(flags.empty());
}

TEST(Search, test_extract_e_claims_literal_dash_dash) {
  // grep/rg -e -- means "the pattern is the literal string --", not the end-of-options
  // boundary (confirmed against both real grep and real rg).
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-e", "--", "f"}), Engine::Grep);
    EXPECT_EQ(patterns, args({"--"}));
    EXPECT_EQ(paths, args({"f"}));
    EXPECT_TRUE(flags.empty());
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"--regexp", "--", "f"}), Engine::Grep);
    EXPECT_EQ(patterns, args({"--"}));
    EXPECT_EQ(paths, args({"f"}));
  }
}

TEST(Search, test_extract_no_args) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(Args{}, Engine::Grep);
  EXPECT_TRUE(patterns.empty());
  EXPECT_TRUE(paths.empty());
  EXPECT_TRUE(flags.empty());
}

TEST(Search, test_extract_default_path_empty) {
  // Caller is responsible for defaulting empty paths to ["."]
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"foo"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_TRUE(paths.empty());
}

TEST(Search, test_extract_ending_e) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-e", "foo", "-e", "bar", "src", "-e"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"foo", "bar"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"-e"}));
}

// --- inline short flag values (Bug 5) ---

TEST(Search, test_extract_inline_e_value) {
  // -ecarrot: e hits at j=0, inline="carrot", no r-stripping on value
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-ecarrot", "file"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"carrot"}));
  EXPECT_EQ(paths, args({"file"}));
  EXPECT_TRUE(flags.empty());
}

TEST(Search, test_extract_inline_e_value_no_rstrip) {
  // -ecarrot: the 'r' in "carrot" must NOT be stripped (it's value, not a flag)
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-ecarrot", "file"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"carrot"})) << "r in inline value must not be stripped";
}

TEST(Search, test_extract_inline_g_value) {
  // -g*.rs: g hits at j=0, inline="*.rs", no r-stripping on value
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"aaa", "sub", "-g*.rs"}), Engine::Rg);
  EXPECT_EQ(patterns, args({"aaa"}));
  EXPECT_EQ(paths, args({"sub"}));
  EXPECT_EQ(flags, args({"-g", "*.rs"}));
}

TEST(Search, test_extract_inline_g_value_no_rstrip) {
  // -g*.rs: the 'r' in "*.rs" must NOT be stripped
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"aaa", "sub", "-g*.rs"}), Engine::Rg);
  bool found = false;
  for (const auto& f : flags) {
    if (f == "*.rs") found = true;
  }
  EXPECT_TRUE(found) << "r in glob value must not be stripped";
}

// --- long value-taking flags (Bug 5) ---

TEST(Search, test_extract_long_glob_value) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"compact", "sub", "--glob", "*.md"}), Engine::Rg);
  EXPECT_EQ(patterns, args({"compact"}));
  EXPECT_EQ(paths, args({"sub"}));
  EXPECT_EQ(flags, args({"--glob", "*.md"}));
}

TEST(Search, test_extract_long_max_count) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"--max-count", "1", "fn", "file"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"fn"}));
  EXPECT_EQ(paths, args({"file"}));
  EXPECT_EQ(flags, args({"--max-count", "1"}));
}

TEST(Search, test_extract_short_type) {
  // -t rust: type filter, value must not become pattern
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-t", "rust", "fn", "src"}), Engine::Rg);
  EXPECT_EQ(patterns, args({"fn"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"-t", "rust"}));
}

TEST(Search, test_extract_short_max_depth) {
  // -d 3: max-depth, value must not become pattern
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-d", "3", "foo", "src"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"-d", "3"}));
}

TEST(Search, test_extract_short_max_columns) {
  // -M 120: max-columns, value must not become pattern
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"-M", "120", "foo", "src"}), Engine::Rg);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"-M", "120"}));
}

TEST(Search, test_extract_long_regexp) {
  // --regexp is the long form of -e; value goes to patterns
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"--regexp", "fn run", "src"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"fn run"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_TRUE(flags.empty());
}

TEST(Search, test_extract_long_regexp_multi) {
  // --regexp can be combined with -e
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"--regexp", "foo", "-e", "bar", "src"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"foo", "bar"}));
  EXPECT_EQ(paths, args({"src"}));
}

TEST(Search, test_extract_long_ignore_file) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"--ignore-file", ".myignore", "foo", "src"}), Engine::Rg);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"--ignore-file", ".myignore"}));
}

TEST(Search, test_extract_long_engine) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"--engine", "pcre2", "foo", "src"}), Engine::Rg);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"--engine", "pcre2"}));
}

TEST(Search, test_extract_long_type_clear) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"--type-clear", "rust", "foo", "src"}), Engine::Rg);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"--type-clear", "rust"}));
}

TEST(Search, test_extract_long_path_separator) {
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"--path-separator", "/", "foo", "src"}), Engine::Rg);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"--path-separator", "/"}));
}

TEST(Search, test_extract_long_flag_inline_eq_passthrough) {
  // --glob=*.rs is one token (inline =): passes through as-is, not consumed as pair
  auto [patterns, paths, flags, has_format, detected_flags] =
      extract_pattern_path(args({"foo", "src", "--glob=*.rs"}), Engine::Grep);
  EXPECT_EQ(patterns, args({"foo"}));
  EXPECT_EQ(paths, args({"src"}));
  EXPECT_EQ(flags, args({"--glob=*.rs"}));
}

// --- has_format_flag additions ---

TEST(Search, test_format_flag_detects_count_matches) {
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"--count-matches"})));
}

TEST(Search, test_format_flag_detects_json) {
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"--json"})));
}

TEST(Search, test_format_flag_detects_passthru) {
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"--passthru"})));
}

TEST(Search, test_format_flag_detects_files) {
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"--files"})));
}

// --- truncation accuracy ---

TEST(Search, test_grep_overflow_uses_uncapped_total) {
  // Confirm the grep overflow invariant: matches vec is never capped before overflow calc.
  // If total_matches > per_file, overflow = total_matches - per_file (not capped).
  // This documents that the search filter avoids the diff_cmd bug (cap at N then compute N-10).
  const size_t per_file = rtk::core::config::limits().grep_max_per_file;
  const size_t total_matches = per_file + 42;
  const size_t overflow = total_matches - per_file;
  EXPECT_EQ(overflow, 42u) << "overflow must equal true suppressed count";
  // Demonstrate why capping before subtraction is wrong:
  const size_t hypothetical_cap = per_file + 5;
  const size_t capped = std::min(total_matches, hypothetical_cap);
  const size_t wrong_overflow = capped - per_file;
  EXPECT_NE(wrong_overflow, overflow) << "capping before subtraction gives wrong overflow";
}

// --- format flag detection ---

TEST(Search, test_format_flag_detects_count) {
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-c"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"--count"})));
}

TEST(Search, test_format_flag_detects_files_with_matches) {
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-l"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"--files-with-matches"})));
}

TEST(Search, test_format_flag_detects_files_without_match) {
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-L"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"--files-without-match"})));
}

TEST(Search, test_format_flag_is_engine_aware_for_ambiguous_short_letters) {
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-L"})));
  EXPECT_FALSE(has_format_flag(Engine::Rg, args({"-L"})));

  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-z"})));
  EXPECT_FALSE(has_format_flag(Engine::Rg, args({"-z"})));

  // Unambiguous shape letters still agree across engines.
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"-c"})));
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"-l"})));
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"-o"})));
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"-q"})));
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"-b"})));
}

TEST(Search, test_dash_capital_t_is_engine_aware) {
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-T", "pattern", "file.txt"}), Engine::Grep);
    EXPECT_EQ(patterns, args({"pattern"}));
    EXPECT_EQ(paths, args({"file.txt"}));
  }
  // Rg's -T genuinely does take a value (a file type to exclude).
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-T", "markdown", "pattern", "src"}), Engine::Rg);
    EXPECT_EQ(patterns, args({"pattern"}));
    EXPECT_EQ(paths, args({"src"}));
  }
}

TEST(Search, test_dash_r_is_engine_aware) {
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-rREPLACEMENT", "pattern", "src"}), Engine::Rg);
    EXPECT_EQ(patterns, args({"pattern"}));
    EXPECT_EQ(paths, args({"src"}));
    EXPECT_EQ(flags, args({"-r", "REPLACEMENT"}));
  }
  // Grep's -r/-R remain plain boolean flags, clustering as before.
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-rn", "foo", "src"}), Engine::Grep);
    EXPECT_EQ(patterns, args({"foo"}));
    EXPECT_EQ(paths, args({"src"}));
    EXPECT_EQ(flags, args({"-rn"}));
  }
}

TEST(Search, test_detected_flags_ignore_a_value_taking_flags_own_value) {
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"--replace", "-Chart", "pattern", "src"}), Engine::Rg);
    EXPECT_FALSE(detected_flags.context)
        << "--replace's value must not be misread as a -C context flag";
  }
  // Same for show_file's -H/-r/-R and show_line's -n/-N letters.
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"--replace", "-Hart", "pattern", "src"}), Engine::Rg);
    EXPECT_EQ(detected_flags.show_file, std::optional<bool>())
        << "--replace's value must not trigger -H";
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"--replace", "-normal", "pattern", "src"}), Engine::Rg);
    EXPECT_FALSE(detected_flags.show_line) << "--replace's value must not trigger -n";
  }

  // A genuine short context/show-file/show-line flag is still detected correctly.
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-C", "3", "pattern", "src"}), Engine::Grep);
    EXPECT_TRUE(detected_flags.context);
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-H", "pattern", "src"}), Engine::Grep);
    EXPECT_EQ(detected_flags.show_file, std::optional<bool>(true));
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-n", "pattern", "src"}), Engine::Grep);
    EXPECT_TRUE(detected_flags.show_line);
  }
}

TEST(Search, test_format_flag_detects_only_matching) {
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-o"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"--only-matching"})));
}

TEST(Search, test_format_flag_detects_null) {
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-Z"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"--null"})));
}

TEST(Search, test_format_flag_ignores_normal_flags) {
  EXPECT_FALSE(has_format_flag(Engine::Grep, args({"-i", "-w", "-A", "3"})));
}

TEST(Search, test_format_flag_ignores_value_of_value_taking_flag) {
  // Regression: has_format_flag used to be its own mini-tokenizer that scanned every raw
  // arg string independently, with no notion of "this token is another flag's value."
  // `-e --json` means "--json" is -e's pattern argument (both tables take a value for
  // true), not the real --json format flag -- but the old per-arg scan matched "--json"
  // regardless of position.
  EXPECT_FALSE(has_format_flag(Engine::Rg, args({"-e", "--json"})));
  // Same for the long-flag form of a value-taking option.
  EXPECT_FALSE(has_format_flag(Engine::Grep, args({"--regexp", "--quiet"})));
}

TEST(Search, test_extract_pattern_path_has_format_flag_matches_single_pass) {
  // extract_pattern_path computes has_format_flag from its own token pass instead of
  // tokenizing the reconstructed `flags` strings a second time; pin that it agrees with
  // has_format_flag's own (test-only) from-scratch computation on representative cases.
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"foo", "src", "-q"}), Engine::Grep);
    EXPECT_TRUE(has_format) << "-q (quiet) should be detected";
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"foo", "src", "-rl"}), Engine::Grep);
    EXPECT_TRUE(has_format) << "-l inside the -rl cluster should be detected";
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"foo", "src", "--json"}), Engine::Rg);
    EXPECT_TRUE(has_format) << "--json should be detected";
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"-e", "--json", "src"}), Engine::Rg);
    EXPECT_FALSE(has_format) << "-e's value must not be misread as the real --json flag";
  }
  {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"foo", "src", "-i", "-w"}), Engine::Grep);
    EXPECT_FALSE(has_format) << "plain boolean flags aren't format flags";
  }
}

TEST(Search, test_format_flag_detects_clusters) {
  // clustered minimal forms must route to passthrough, not GROUP
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-rl"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-rc"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-rq"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-rln"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-cr"})));
}

TEST(Search, test_format_flag_detects_quiet_and_shape) {
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-q"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"--quiet"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"--silent"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-b"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"--byte-offset"})));
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"--column"})));
  EXPECT_TRUE(has_format_flag(Engine::Rg, args({"--vimgrep"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"-z"})));
  EXPECT_TRUE(has_format_flag(Engine::Grep, args({"--null-data"})));
}

TEST(Search, test_format_flag_compresses_default_and_context) {
  // compressible forms must NOT passthrough
  EXPECT_FALSE(has_format_flag(Engine::Grep, args({"-rn"})));
  EXPECT_FALSE(has_format_flag(Engine::Grep, args({"-A", "3"})));
  EXPECT_FALSE(has_format_flag(Engine::Grep, args({"-v"})));
  EXPECT_FALSE(has_format_flag(Engine::Grep, args({"-rin"})));
}

TEST(Search, show_line_is_off_without_an_explicit_request) {
  EXPECT_FALSE(detected(Args{}).show_line);
  EXPECT_FALSE(detected(args({"-i"})).show_line);
  EXPECT_FALSE(detected(args({"-r"})).show_line);
  EXPECT_FALSE(detected(args({"-A", "3"})).show_line);
}

TEST(Search, show_line_honours_n_in_every_spelling) {
  EXPECT_TRUE(detected(args({"-n"})).show_line);
  EXPECT_TRUE(detected(args({"--line-number"})).show_line);
  EXPECT_TRUE(detected(args({"-rn"})).show_line);
  EXPECT_TRUE(detected(args({"-in"})).show_line);
}

TEST(Search, show_line_is_off_when_explicitly_negated) {
  // `-n` has to be present, or the assertion holds whether or not the negation works.
  EXPECT_TRUE(detected_for(Engine::Rg, args({"-n"})).show_line);
  EXPECT_FALSE(detected_for(Engine::Rg, args({"-n", "-N"})).show_line);
  EXPECT_FALSE(detected_for(Engine::Rg, args({"-n", "--no-line-number"})).show_line);
}

TEST(Search, grep_initial_tab_is_a_shape_flag_in_both_spellings) {
  // `-T` pads and tabs every match line, so RTK's forced `-H --null -n` parse reads
  // nothing back and leaked the injected flags -- filename, a raw NUL and the line
  // number -- straight into the output.
  EXPECT_TRUE(first_token_is(Engine::Grep, "-T", is_format_flag_token));
  // ripgrep's -T is --type-not, a value-taking flag, not a shape flag.
  EXPECT_FALSE(first_token_is(Engine::Rg, "-T", is_format_flag_token));
  EXPECT_TRUE(first_token_is(Engine::Grep, "--initial-tab", is_format_flag_token));
  EXPECT_FALSE(first_token_is(Engine::Rg, "--initial-tab", is_format_flag_token));
}

TEST(Search, grep_does_not_claim_ripgrep_only_line_number_negations) {
  // Real grep 3.12 exits 2 on both spellings; swallowing them would report a match for a
  // command the engine refuses to run.
  for (const std::string& negation : args({"-N", "--no-line-number"})) {
    auto [patterns, paths, flags, has_format, detected_flags] =
        extract_pattern_path(args({"pattern", "-n", negation}), Engine::Grep);
    EXPECT_TRUE(detected_flags.show_line) << negation << " is not grep's, so -n still stands";
    bool found = false;
    for (const auto& f : flags) {
      if (f == negation) found = true;
    }
    EXPECT_TRUE(found) << negation << " must reach grep";
  }
}

TEST(Search, recursion_does_not_outrank_an_explicit_no_filename) {
  // Real grep: `-hr` and `-rh` both drop the prefix -- `-r` only makes the search span
  // several files, it is not the counterpart of `-h` the way `-H` is.
  EXPECT_EQ(detected(args({"-rh"})).show_file, std::optional<bool>(false));
  EXPECT_EQ(detected(args({"-hr"})).show_file, std::optional<bool>(false));
  EXPECT_EQ(detected(args({"-h", "-r"})).show_file, std::optional<bool>(false));
  EXPECT_EQ(detected(args({"-rH"})).show_file, std::optional<bool>(true));
  EXPECT_EQ(detected(args({"-Hr"})).show_file, std::optional<bool>(true));
}

TEST(Search, recursion_alone_is_not_a_filename_request) {
  const std::vector<std::pair<Args, std::string>> cases = {
      {args({"-r"}), "-r"},
      {args({"-R"}), "-R"},
      {args({"--recursive"}), "--recursive"},
      {args({"--dereference-recursive"}), "--dereference-recursive"},
  };
  for (const auto& [list, shown] : cases) {
    const DetectedFlags d = detected(list);
    EXPECT_EQ(d.show_file, std::optional<bool>()) << shown << " is not an explicit request";
    EXPECT_TRUE(d.recursive) << shown << " must feed show_file's fallback";
  }
  // ripgrep's `-r` is `--replace`, so its value must not be read as recursion.
  EXPECT_FALSE(detected_for(Engine::Rg, args({"-r", "X"})).recursive);
}

/// GNU grep 3.12: `-d recurse` is `-r` (`--help` says of `-r` "like --directories=recurse"),
/// in every spelling of the flag and for any prefix of `recurse` that names it alone; `read`
/// and `skip` are not recursion, and the last of `-r`, `-R` and `-d` sets the action.
TEST(Search, directories_recurse_is_recursion) {
  const std::vector<std::pair<Args, std::string>> recursing = {
      {args({"-d", "recurse"}), "-d recurse"},
      {args({"-drecurse"}), "-drecurse"},
      {args({"--directories=recurse"}), "--directories=recurse"},
      {args({"--directories", "recurse"}), "--directories recurse"},
      {args({"-d", "rec"}), "-d rec"},
      {args({"-nd", "recurse"}), "-nd recurse"},
      {args({"-d", "read", "-r"}), "-d read -r"},
      {args({"-d", "skip", "-R"}), "-d skip -R"},
  };
  for (const auto& [list, shown] : recursing) {
    const DetectedFlags d = detected(list);
    EXPECT_TRUE(d.recursive) << shown << " recurses";
    EXPECT_EQ(d.show_file, std::optional<bool>()) << shown << " is not an explicit request";
  }
  const std::vector<std::pair<Args, std::string>> not_recursing = {
      {args({"-d", "read"}), "-d read"},
      {args({"-d", "skip"}), "-d skip"},
      {args({"--directories=read"}), "--directories=read"},
      {args({"-d", "re"}), "-d re"},
      {args({"-d", "=recurse"}), "-d =recurse"},
      {args({"-d"}), "-d"},
      {args({"-d", "read", "-d", "skip"}), "-d read -d skip"},
  };
  for (const auto& [list, shown] : not_recursing) {
    EXPECT_FALSE(detected(list).recursive) << shown << " does not recurse";
  }
  // ripgrep's `-d` is `--max-depth`.
  EXPECT_FALSE(detected_for(Engine::Rg, args({"-d", "recurse"})).recursive);
}

TEST(Search, recursion_keeps_the_filename_default_under_a_later_directory_action) {
  const std::vector<std::pair<Args, std::string>> cases = {
      {args({"-r", "-d", "read"}), "-r -d read"},
      {args({"-r", "-d", "skip"}), "-r -d skip"},
      {args({"-R", "-d", "read"}), "-R -d read"},
      {args({"-rd", "skip"}), "-rd skip"},
      {args({"-rnd", "read"}), "-rnd read"},
      {args({"--recursive", "--directories=read"}), "--recursive --directories=read"},
      {args({"--dereference-recursive", "--directories", "skip"}),
       "--dereference-recursive --directories skip"},
      {args({"-d", "recurse", "-d", "read"}), "-d recurse -d read"},
      {args({"-d", "recurse", "-d", "skip"}), "-d recurse -d skip"},
  };
  for (const auto& [list, shown] : cases) {
    const DetectedFlags d = detected(list);
    EXPECT_TRUE(d.recursive) << shown << " keeps the filename default";
    EXPECT_EQ(d.show_file, std::optional<bool>()) << shown << " is not an explicit request";
  }
  EXPECT_EQ(detected(args({"-r", "-d", "read", "-h"})).show_file, std::optional<bool>(false));
  EXPECT_EQ(detected(args({"-h", "-r", "-d", "read"})).show_file, std::optional<bool>(false));
  EXPECT_FALSE(detected_for(Engine::Rg, args({"-r", "X", "-d", "1"})).recursive);
}

/// Recursion prefixes the filename for every operand, as BSD grep does: a lone file as well
/// as a directory or no operand at all.
TEST(Search, recursion_prefixes_every_operand) {
  const Args dir = args({rtk::core::test_isolation::scratch_dir().as_str()});
  const Args lone = args({"Cargo.toml"});
  EXPECT_TRUE(wants_show_file(lone, true)) << "a lone file";
  EXPECT_FALSE(wants_show_file(lone, false)) << "a lone file, no recursion";
  EXPECT_TRUE(wants_show_file(dir, true)) << "a directory";
  EXPECT_TRUE(wants_show_file(Args{}, true)) << "no operand walks the working directory";
  EXPECT_FALSE(wants_show_file(Args{}, false)) << "no operand, no recursion: stdin";
  EXPECT_TRUE(wants_show_file(dir, false)) << "a directory prefixes anyway";
}

TEST(Search, match_block_stays_fully_qualified) {
  const std::vector<std::tuple<size_t, bool, std::string>> entries = {
      {size_t{3}, true, "line 3 needle"},
      {size_t{4}, false, "line 4 context"},
  };
  const std::string block = match_block("src/deep/file.rs", entries);
  EXPECT_EQ(block, "src/deep/file.rs:3:line 3 needle\nsrc/deep/file.rs-4-line 4 context\n");
}

TEST(Search, match_block_keeps_position_when_display_drops_it) {
  EXPECT_FALSE(detected(Args{}).show_line);
  const std::vector<std::tuple<size_t, bool, std::string>> entries = {
      {size_t{42}, true, "hit"},
  };
  EXPECT_EQ(match_block("f.txt", entries), "f.txt:42:hit\n");
}

// Verify line numbers are always enabled in the engine invocation (parse_flags).
// The -n/--line-numbers clap flag in main.rs is a no-op accepted for compat.
TEST(Search, test_rg_always_has_line_numbers) {
  // engine_capture always passes "-n" to the engine via parse_flags().
  // This test documents that -n is built-in, so the clap flag is safe to ignore.
  rtk::Command cmd = rtk::core::utils::resolved_command("rg");
  cmd.args({"-n", "--no-heading", "NONEXISTENT_PATTERN_12345", "."});
  // If rg is available, it should accept -n without error (exit 1 = no match, not error)
  rtk::Result<rtk::Output> output = cmd.output();
  if (output.is_ok()) {
    const std::optional<int> code = output.value().status.code();
    EXPECT_TRUE(code == std::optional<int>(1) || output.value().status.success())
        << "rg -n should be accepted";
  }
  // If rg is not installed, skip gracefully (test still passes)
}

// --- issues #1436 / #1613: parse_match_line robustness (single-file colon misparse) ---
// Input shape is `file\0line[:-]content` (rg --null / grep -Z).

TEST(Search, test_parse_match_line_simple) {
  const std::string line = std::string("file.php") + '\0' + "10:use Foo\\Bar;";
  auto parsed = parse_match_line(line);
  ASSERT_TRUE(parsed.has_value());
  const auto& [file, line_num, is_match, content] = *parsed;
  EXPECT_EQ(file, "file.php");
  EXPECT_EQ(line_num, 10u);
  EXPECT_TRUE(is_match);
  EXPECT_EQ(content, "use Foo\\Bar;");
}

// Issue #1436 reproducer: content with `::` must not split into a phantom
// file bucket. With NUL separation between file and line:content, content
// colons are irrelevant to the parser.
TEST(Search, test_parse_match_line_content_with_double_colon) {
  const std::string line = std::string("externalImportShell.class.php") + '\0' +
                           "81:        $this->queueProcessModel = "
                           "ClassRegistry::init('Collections.QueueProcess');";
  auto parsed = parse_match_line(line);
  ASSERT_TRUE(parsed.has_value());
  const auto& [file, line_num, is_match, content] = *parsed;
  EXPECT_EQ(file, "externalImportShell.class.php");
  EXPECT_EQ(line_num, 81u);
  EXPECT_TRUE(is_match);
  EXPECT_EQ(content,
            "        $this->queueProcessModel = ClassRegistry::init('Collections.QueueProcess');");
}

// Windows abs-path safety: drive letter + backslashes must not break the
// parser. The NUL separator makes the file portion unambiguous.
TEST(Search, test_parse_match_line_windows_path) {
  const std::string line = std::string("C:\\src\\file.rs") + '\0' + "42:fn main() {}";
  auto parsed = parse_match_line(line);
  ASSERT_TRUE(parsed.has_value());
  const auto& [file, line_num, is_match, content] = *parsed;
  EXPECT_EQ(file, "C:\\src\\file.rs");
  EXPECT_EQ(line_num, 42u);
  EXPECT_TRUE(is_match);
  EXPECT_EQ(content, "fn main() {}");
}

// Filenames containing `:digits:` (which would fool a greedy `:` parser)
// must still parse correctly under NUL separation.
TEST(Search, test_parse_match_line_filename_with_colons) {
  const std::string line = std::string("badly_named:52:file.txt") + '\0' + "1:xxx";
  auto parsed = parse_match_line(line);
  ASSERT_TRUE(parsed.has_value());
  const auto& [file, line_num, is_match, content] = *parsed;
  EXPECT_EQ(file, "badly_named:52:file.txt");
  EXPECT_EQ(line_num, 1u);
  EXPECT_TRUE(is_match);
  EXPECT_EQ(content, "xxx");
}

// Content that itself contains `:digits:` (e.g. log lines, port numbers,
// line-number-like substrings) must not confuse the parser.
TEST(Search, test_parse_match_line_content_with_digit_colons) {
  const std::string line = std::string("log.txt") + '\0' + "7:debug: counter is :42: now";
  auto parsed = parse_match_line(line);
  ASSERT_TRUE(parsed.has_value());
  const auto& [file, line_num, is_match, content] = *parsed;
  EXPECT_EQ(file, "log.txt");
  EXPECT_EQ(line_num, 7u);
  EXPECT_TRUE(is_match);
  EXPECT_EQ(content, "debug: counter is :42: now");
}

TEST(Search, test_parse_match_line_malformed_returns_none) {
  // No NUL separator (e.g. rg/grep invoked without --null/-Z, or a
  // context line written with `-`).
  EXPECT_FALSE(parse_match_line("file.rs:1:content").has_value());
  EXPECT_FALSE(parse_match_line("not a match line").has_value());
  // Missing line number after NUL
  EXPECT_FALSE(parse_match_line(std::string("file.rs") + '\0' + "fn foo()").has_value());
  // Empty
  EXPECT_FALSE(parse_match_line("").has_value());
}

TEST(Search, test_parse_match_line_empty_content) {
  const std::string line = std::string("file.rs") + '\0' + "7:";
  auto parsed = parse_match_line(line);
  ASSERT_TRUE(parsed.has_value());
  const auto& [file, line_num, is_match, content] = *parsed;
  EXPECT_EQ(file, "file.rs");
  EXPECT_EQ(line_num, 7u);
  EXPECT_TRUE(is_match);
  EXPECT_EQ(content, "");
}

// Context line: separator is `-` → is_match==false
TEST(Search, test_parse_match_line_context_line) {
  const std::string line = std::string("file.txt") + '\0' + "4-after1";
  auto parsed = parse_match_line(line);
  ASSERT_TRUE(parsed.has_value());
  const auto& [file, line_num, is_match, content] = *parsed;
  EXPECT_EQ(file, "file.txt");
  EXPECT_EQ(line_num, 4u);
  EXPECT_FALSE(is_match) << "dash separator must yield is_match==false";
  EXPECT_EQ(content, "after1");
}

// --- unparsed_signal ---

TEST(Search, test_unparsed_signal_parseable_lines_yield_zero) {
  // NUL-separated match lines all parse → signal == 0
  const std::string stdout_text = std::string("file.txt") + '\0' + "1:hello\n" + "file.txt" + '\0' +
                                  "2:world\n";
  EXPECT_EQ(unparsed_signal(stdout_text), 0u);
}

TEST(Search, test_unparsed_signal_context_separator_not_counted) {
  // The `--` context separator emitted by rg/grep between match groups
  // must not be counted as an unparsed line.
  const std::string stdout_text = std::string("file.txt") + '\0' + "1:hello\n--\n" + "file.txt" +
                                  '\0' + "3:world\n";
  EXPECT_EQ(unparsed_signal(stdout_text), 0u);
}

TEST(Search, test_unparsed_signal_empty_line_not_counted) {
  const std::string stdout_text = std::string("file.txt") + '\0' + "1:hello\n\n" + "file.txt" +
                                  '\0' + "2:world\n";
  EXPECT_EQ(unparsed_signal(stdout_text), 0u);
}

TEST(Search, test_unparsed_signal_bare_colon_line_counted) {
  // A line like "file.rs:1:content" (no NUL) is what --heading or
  // --no-filename output looks like — it must be counted.
  const std::string stdout_text = "file.rs:1:content\n";
  EXPECT_EQ(unparsed_signal(stdout_text), 1u);
}

TEST(Search, test_unparsed_signal_binary_notice_counted) {
  // rg emits "Binary file foo matches" for binary files; no NUL → counted.
  const std::string stdout_text = "Binary file foo matches\n";
  EXPECT_EQ(unparsed_signal(stdout_text), 1u);
}

TEST(Search, test_unparsed_signal_context_lines_parse_ok) {
  // Context lines (dash separator) parse via the updated regex → not counted.
  const std::string stdout_text = std::string("file.txt") + '\0' + "3-context_before\n" +
                                  "file.txt" + '\0' + "4:match\n" + "file.txt" + '\0' +
                                  "5-context_after\n";
  EXPECT_EQ(unparsed_signal(stdout_text), 0u);
}

// --- has_context_flag ---

TEST(Search, test_has_context_flag_short) {
  auto f = [](const Args& list) -> bool { return detected(list).context; };
  EXPECT_TRUE(f(args({"-A", "3"})));
  EXPECT_TRUE(f(args({"-B", "2"})));
  EXPECT_TRUE(f(args({"-C", "1"})));
  EXPECT_FALSE(f(args({"-rn"})));
  EXPECT_FALSE(f(args({"-i", "-w"})));
}

TEST(Search, test_has_context_flag_long) {
  auto f = [](const Args& list) -> bool { return detected(list).context; };
  EXPECT_TRUE(f(args({"--after-context", "3"})));
  EXPECT_TRUE(f(args({"--before-context", "2"})));
  EXPECT_TRUE(f(args({"--context", "1"})));
  EXPECT_TRUE(f(args({"--after-context=3"})));
  EXPECT_TRUE(f(args({"--before-context=2"})));
  EXPECT_TRUE(f(args({"--context=1"})));
  EXPECT_FALSE(f(args({"--color", "auto"})));
}

TEST(Search, test_is_unsupported_parse_flag_stderr) {
  EXPECT_TRUE(detail::is_unsupported_parse_flag_stderr(
      "/bin/grep: unrecognized option: null\nBusyBox v1.36.1"));
  EXPECT_TRUE(detail::is_unsupported_parse_flag_stderr("grep: invalid option -- 'I'"));
  EXPECT_TRUE(detail::is_unsupported_parse_flag_stderr("grep: illegal option -- I"));
  EXPECT_FALSE(detail::is_unsupported_parse_flag_stderr(
      "grep: missing.txt: No such file or directory"));
}

TEST(Search, test_grep_grammar_matches_its_table) {
  using rtk::core::arg_tokenizer::TakesValueRow;
  const std::vector<TakesValueRow> table = {
      {TokenKind::Long,
       {"after-context", "before-context", "binary-files", "context", "devices", "directories",
        "exclude", "exclude-dir", "exclude-from", "file", "group-separator", "include", "label",
        "max-count", "regexp"},
       ValueSpec::value().claiming_dash_dash()},
      {TokenKind::Short,
       {"A", "B", "C", "D", "d", "e", "f", "m", "X"},
       ValueSpec::value().claiming_dash_dash()},
      {TokenKind::Long,
       {"byte-offset", "count", "dereference-recursive", "files-with-matches",
        "files-without-match", "help", "initial-tab", "line-number", "no-filename", "null",
        "null-data", "only-matching", "quiet", "recursive", "silent", "version",
        "with-filename"},
       std::nullopt},
      {TokenKind::Short,
       {"b", "c", "H", "h", "L", "l", "n", "o", "q", "R", "r", "T", "V", "Z", "z"},
       std::nullopt},
  };
  rtk::core::arg_tokenizer::assert_takes_value_table(GREP_GRAMMAR, table);
}

TEST(Search, test_rg_grammar_matches_its_table) {
  using rtk::core::arg_tokenizer::TakesValueRow;
  const std::vector<TakesValueRow> table = {
      {TokenKind::Long,
       {"after-context", "before-context", "color", "colors", "context", "context-separator",
        "dfa-size-limit", "encoding", "engine", "field-context-separator",
        "field-match-separator", "file", "generate", "glob", "hostname-bin",
        "hyperlink-format", "iglob", "ignore-file", "max-columns", "max-count", "max-depth",
        "max-filesize", "path-separator", "pre", "pre-glob", "regex-size-limit", "regexp",
        "replace", "sort", "sortr", "threads", "type", "type-add", "type-clear", "type-not"},
       ValueSpec::value().claiming_dash_dash()},
      {TokenKind::Short,
       {"A", "B", "C", "d", "E", "e", "f", "g", "j", "M", "m", "r", "T", "t"},
       ValueSpec::value().claiming_dash_dash()},
      {TokenKind::Long,
       {"byte-offset", "column", "count", "count-matches", "files", "files-with-matches",
        "files-without-match", "help", "json", "line-number", "no-filename", "no-line-number",
        "null", "null-data", "only-matching", "passthru", "quiet", "version", "vimgrep",
        "with-filename"},
       std::nullopt},
      {TokenKind::Short,
       {"0", "b", "c", "H", "h", "I", "l", "N", "n", "o", "q", "V"},
       std::nullopt},
  };
  rtk::core::arg_tokenizer::assert_takes_value_table(RG_GRAMMAR, table);
}

}  // namespace
}  // namespace rtk::cmds::system::search
