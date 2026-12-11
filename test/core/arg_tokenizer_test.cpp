// Tests for core/arg_tokenizer.cpp, translated from `#[cfg(test)] mod tests` in
// src/core/arg_tokenizer.rs. Inputs, assertions and assertion messages are the Rust ones.
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"

namespace {

namespace arg = rtk::core::arg_tokenizer;

using arg::Abbreviation;
using arg::assert_takes_value_table;
using arg::Attach;
using arg::Attachment;
using arg::DashDashRole;
using arg::Dialect;
using arg::double_dash_flag_value;
using arg::double_dash_flag_values;
using arg::Flag;
using arg::FlagTable;
using arg::Grammar;
using arg::has_double_dash_flag;
using arg::has_flag;
using arg::NameCase;
using arg::SingleDash;
using arg::TakesValueRow;
using arg::Token;
using arg::TokenKind;
using arg::ValueSpec;

std::vector<std::string> owned(std::initializer_list<const char*> args) {
  std::vector<std::string> out;
  out.reserve(args.size());
  for (const char* arg : args) out.emplace_back(arg);
  return out;
}

/// `#[should_panic(expected = "...")]`: runs `body`, fails unless it throws an `rtk::Panic`
/// whose message contains `expected`, as the Rust test attribute checks.
template <typename F>
void expect_panic_containing(const char* expected, F body) {
  try {
    body();
  } catch (const rtk::Panic& panic) {
    EXPECT_NE(panic.message.find(expected), std::string::npos)
        << "panic message " << rtk::str::debug(panic.message) << " does not contain "
        << rtk::str::debug(expected);
    return;
  }
  ADD_FAILURE() << "expected a panic containing " << rtk::str::debug(expected);
}

/// `std::hint::black_box`: an opaque identity, so a value built at run time cannot be folded
/// into a constant expression (where Rust's `const` panic would be a compile error instead).
template <typename T>
T black_box(T value) {
  asm volatile("" : "+m"(value) : : "memory");
  return value;
}

/// `{:?}` of a token vector, as the Rust assertion messages print `{tokens:?}`.
std::string debug_tokens(const std::vector<Token>& tokens) {
  std::string out = "[";
  for (size_t index = 0; index < tokens.size(); index++) {
    if (index != 0) out += ", ";
    out += tokens[index].to_string_debug();
  }
  out += "]";
  return out;
}

// ---- the `const` grammars and flags the Rust tests declare ---------------------------

/// No declared flags, MSBuild dialect.
inline constexpr Grammar MSBUILD_BARE = Grammar::new_(Dialect::Msbuild, {});

inline constexpr Flag GREP_FLAG = Flag::long_("grep").takes(ValueSpec::value());
inline constexpr Flag GREP_LONG_TABLE[] = {GREP_FLAG};
inline constexpr FlagTable GREP_LONG_TABLES[] = {GREP_LONG_TABLE};
/// git's `--grep <pattern>`.
inline constexpr Grammar GREP_LONG = Grammar::new_(Dialect::Posix, GREP_LONG_TABLES);

inline constexpr Flag A_FLAG = Flag::short_("A").takes(ValueSpec::value());
inline constexpr Flag A_SHORT_TABLE[] = {A_FLAG};
inline constexpr FlagTable A_SHORT_TABLES[] = {A_SHORT_TABLE};
/// grep's `-A <n>`.
inline constexpr Grammar A_SHORT = Grammar::new_(Dialect::Posix, A_SHORT_TABLES);

}  // namespace

TEST(arg_tokenizer, attached_only_bars_a_separate_value_in_both_kinds) {
  // Short: git's `-M`/`-U` take an optional attached number and never the next token.
  constexpr Flag M = Flag::short_("M").takes(ValueSpec::attached_only());
  constexpr Flag MIN_PARENTS = Flag::long_("min-parents").takes(ValueSpec::attached_only());
  static constexpr Flag SHORT_TABLE[] = {M};
  static constexpr Flag LONG_TABLE[] = {MIN_PARENTS};
  static constexpr Flag BOTH_TABLE[] = {M, MIN_PARENTS};
  static constexpr FlagTable SHORT_TABLES[] = {SHORT_TABLE};
  static constexpr FlagTable LONG_TABLES[] = {LONG_TABLE};
  static constexpr FlagTable BOTH_TABLES[] = {BOTH_TABLE};
  constexpr Grammar SHORT_G = Grammar::new_(Dialect::Posix, SHORT_TABLES);
  constexpr Grammar LONG_G = Grammar::new_(Dialect::Posix, LONG_TABLES);
  constexpr Grammar BOTH_G = Grammar::new_(Dialect::Posix, BOTH_TABLES);

  {
    auto args = owned({"-M", "50", "f.txt"});
    auto tokens = arg::tokenize_grammar(args, SHORT_G);
    EXPECT_EQ(tokens[0].text, "M");
    EXPECT_EQ(tokens[0].linked, std::nullopt) << "-M must not claim the 50";
    EXPECT_EQ(tokens[0].value(tokens), std::nullopt);
    EXPECT_TRUE(tokens[1].is_free_positional());
  }

  // Long: previously unexpressible -- the old API could only bar a Short flag.
  {
    auto args = owned({"--min-parents", "2"});
    auto tokens = arg::tokenize_grammar(args, LONG_G);
    EXPECT_EQ(tokens[0].linked, std::nullopt);
    EXPECT_TRUE(tokens[1].is_free_positional());
  }

  // The attached spelling still works for both.
  {
    auto args = owned({"-M50", "--min-parents=2"});
    auto tokens = arg::tokenize_grammar(args, BOTH_G);
    EXPECT_EQ(tokens[0].value(tokens), std::optional<std::string_view>("50"));
    EXPECT_EQ(tokens[1].value(tokens), std::optional<std::string_view>("2"));
  }
}

TEST(arg_tokenizer, solo_only_restricts_a_short_flag_to_the_whole_argument) {
  constexpr Flag N_FLAG = Flag::short_("n").takes(ValueSpec::solo_only());
  static constexpr Flag N_TABLE[] = {N_FLAG};
  static constexpr FlagTable N_TABLES[] = {N_TABLE};
  constexpr Grammar N_G = Grammar::new_(Dialect::Posix, N_TABLES);

  auto solo = owned({"-n", "2"});
  auto tokens = arg::tokenize_grammar(solo, N_G);
  EXPECT_EQ(tokens[0].value(tokens), std::optional<std::string_view>("2"));

  // Clustered: real git rejects `git log -pn 2`, so the 2 stays a positional.
  auto clustered = owned({"-pn", "2"});
  auto clustered_tokens = arg::tokenize_grammar(clustered, N_G);
  const Token* n = nullptr;
  for (const Token& token : clustered_tokens) {
    if (token.text == "n") n = &token;
  }
  ASSERT_NE(n, nullptr) << "n token";
  EXPECT_EQ(n->value(clustered_tokens), std::nullopt);
  ASSERT_FALSE(clustered_tokens.empty());
  EXPECT_TRUE(clustered_tokens.back().is_free_positional());
}

TEST(arg_tokenizer, claiming_dash_dash_is_per_flag_not_global) {
  constexpr Flag E_FLAG = Flag::short_("e").takes(ValueSpec::value());
  constexpr Flag E_CLAIMING_FLAG =
      Flag::short_("e").takes(ValueSpec::value().claiming_dash_dash());
  static constexpr Flag E_TABLE[] = {E_FLAG};
  static constexpr Flag E_CLAIMING_TABLE[] = {E_CLAIMING_FLAG};
  static constexpr FlagTable E_TABLES[] = {E_TABLE};
  static constexpr FlagTable E_CLAIMING_TABLES[] = {E_CLAIMING_TABLE};
  constexpr Grammar E_G = Grammar::new_(Dialect::Posix, E_TABLES);
  constexpr Grammar E_CLAIMING_G = Grammar::new_(Dialect::Posix, E_CLAIMING_TABLES);
  auto args = owned({"-e", "--", "f.txt"});

  // Default: `--` is the boundary, so -e gets no value and f.txt is past it.
  {
    auto tokens = arg::tokenize_grammar(args, E_G);
    EXPECT_EQ(tokens[0].value(tokens), std::nullopt);
    EXPECT_EQ(tokens[1].kind, TokenKind::DashDash);
  }

  // grep/rg: -e claims the literal `--` as its pattern.
  {
    auto tokens = arg::tokenize_grammar(args, E_CLAIMING_G);
    EXPECT_EQ(tokens[0].value(tokens), std::optional<std::string_view>("--"));
    bool any_dashdash = false;
    for (const Token& token : tokens) {
      if (token.kind == TokenKind::DashDash) any_dashdash = true;
    }
    EXPECT_FALSE(any_dashdash);
  }
}

TEST(arg_tokenizer, empty_args_yield_no_tokens) {
  auto args = owned({});
  EXPECT_TRUE(arg::tokenize(args).empty());
}

TEST(arg_tokenizer, dash_p_after_double_dash_is_positional_not_a_flag) {
  // Regression: `git log -- -p` must not misread the pathspec "-p" as the patch flag
  //.
  auto args = owned({"--", "-p"});
  auto tokens = arg::tokenize(args);

  EXPECT_EQ(tokens[0].kind, TokenKind::DashDash);
  EXPECT_EQ(tokens[1].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[1].text, "-p");
}

TEST(arg_tokenizer, second_double_dash_is_positional_text_not_another_separator) {
  auto args = owned({"--", "--", "file"});
  auto tokens = arg::tokenize(args);

  EXPECT_EQ(tokens[0].kind, TokenKind::DashDash);
  EXPECT_EQ(tokens[1].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[1].text, "--");
  EXPECT_EQ(tokens[2].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[2].text, "file");
}

TEST(arg_tokenizer, value_taking_long_flag_consumes_and_links_next_token) {
  // Regression: `--grep -p` must treat "-p" as --grep's value, not the patch flag
  //.
  auto args = owned({"--grep", "-p"});
  auto tokens = arg::tokenize_grammar(args, GREP_LONG);

  EXPECT_EQ(tokens.size(), 2u);
  EXPECT_EQ(tokens[0].kind, TokenKind::Long);
  EXPECT_EQ(tokens[0].text, "grep");
  EXPECT_EQ(tokens[0].linked, std::optional<size_t>(1));
  EXPECT_EQ(tokens[1].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[1].text, "-p");
  EXPECT_EQ(tokens[1].linked, std::optional<size_t>(0));
}

TEST(arg_tokenizer, value_taking_long_flag_never_swallows_the_unseen_boundary_dashdash) {
  // Regression: verified against real git that a value-taking flag can never claim the
  // still-unseen boundary "--" as its value -- `git log --grep -- pattern` fails with
  // "Option '--grep' requires a value" rather than treating "--" as the search pattern.
  auto args = owned({"--grep", "--", "pattern"});
  auto tokens = arg::tokenize_grammar(args, GREP_LONG);

  EXPECT_EQ(tokens[0].kind, TokenKind::Long);
  EXPECT_EQ(tokens[0].text, "grep");
  EXPECT_EQ(tokens[0].linked, std::nullopt) << "--grep must not claim -- as its value";
  EXPECT_EQ(tokens[1].kind, TokenKind::DashDash);
  EXPECT_EQ(tokens[2].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[2].text, "pattern");
}

TEST(arg_tokenizer, value_taking_short_flag_never_swallows_the_unseen_boundary_dashdash) {
  auto args = owned({"-A", "--", "pattern"});
  auto tokens = arg::tokenize_grammar(args, A_SHORT);

  EXPECT_EQ(tokens[0].kind, TokenKind::Short);
  EXPECT_EQ(tokens[0].text, "A");
  EXPECT_EQ(tokens[0].linked, std::nullopt) << "-A must not claim -- as its value";
  EXPECT_EQ(tokens[1].kind, TokenKind::DashDash);
  EXPECT_EQ(tokens[2].text, "pattern");
}

TEST(arg_tokenizer, value_taking_flag_may_consume_a_dashdash_after_the_boundary_was_already_emitted) {
  // Once past the boundary, a further "--" is ordinary text and fair game as a value --
  // verified against real git: `git log -- -- pattern` succeeds (both are pathspecs).
  // Msbuild is the dialect that keeps classifying flags after the boundary, so it's the
  // one where a flag could even encounter a second "--" as its candidate value.
  auto args = owned({"--", "--logger", "--"});
  static constexpr std::string_view LOGGER_NAMES[] = {"logger"};
  constexpr Flag LOGGER_FLAG = Flag::atomic(LOGGER_NAMES).takes(ValueSpec::value());
  static constexpr Flag LOGGER_TABLE[] = {LOGGER_FLAG};
  static constexpr FlagTable LOGGER_TABLES[] = {LOGGER_TABLE};
  constexpr Grammar LOGGER_G = Grammar::new_(Dialect::Msbuild, LOGGER_TABLES);
  auto tokens = arg::tokenize_grammar(args, LOGGER_G);

  EXPECT_EQ(tokens[0].kind, TokenKind::DashDash);
  EXPECT_EQ(tokens[1].kind, TokenKind::Long);
  EXPECT_EQ(tokens[1].text, "logger");
  EXPECT_EQ(tokens[1].linked, std::optional<size_t>(2))
      << "-- after the boundary was already emitted is just text, and --logger may claim it";
  EXPECT_EQ(tokens[2].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[2].text, "--");
}

TEST(arg_tokenizer, attached_long_value_needs_no_grammar) {
  auto args = owned({"--grep=-p"});
  // No grammar declares `grep` here: the value comes from the "=" form alone.
  auto tokens = arg::tokenize(args);

  EXPECT_EQ(tokens.size(), 1u);
  EXPECT_EQ(tokens[0].text, "grep");
  EXPECT_EQ(tokens[0].attached, std::optional<std::string_view>("-p"));
  EXPECT_EQ(tokens[0].linked, std::nullopt);
}

TEST(arg_tokenizer, optional_value_long_flags_do_not_consume_next_token) {
  // Regression: -U / --unified / --expand-tabs / --max-parents only take an *attached*
  // value; a following bare token is not theirs.
  for (const char* flag : {"unified", "expand-tabs", "max-parents"}) {
    // `&[&format!("--{flag}"), "-p"]`
    std::vector<std::string> args = {std::string("--") + flag, "-p"};
    auto tokens = arg::tokenize(args);

    EXPECT_EQ(tokens[0].linked, std::nullopt)
        << fmt::format("--{} should not link a value", flag);
    // "-p" is still its own Short("p") token, just not linked to --{flag} as its value.
    EXPECT_EQ(tokens[1].kind, TokenKind::Short);
    EXPECT_EQ(tokens[1].text, "p");
    EXPECT_EQ(tokens[1].linked, std::nullopt)
        << fmt::format("-p after --{} must stay independent", flag);
  }
}

TEST(arg_tokenizer, required_value_long_flags_do_consume_next_token) {
  // --diff-algorithm/--diff-filter take a required, separate-token value (rtk commit
  // 84169e2).
  for (const char* flag : {"diff-algorithm", "diff-filter"}) {
    std::vector<std::string> args = {std::string("--") + flag, "-p"};
    constexpr Flag DIFF_ALGORITHM = Flag::long_("diff-algorithm").takes(ValueSpec::value());
    constexpr Flag DIFF_FILTER = Flag::long_("diff-filter").takes(ValueSpec::value());
    static constexpr Flag DIFF_TABLE[] = {DIFF_ALGORITHM, DIFF_FILTER};
    static constexpr FlagTable DIFF_TABLES[] = {DIFF_TABLE};
    constexpr Grammar DIFF_G = Grammar::new_(Dialect::Posix, DIFF_TABLES);
    auto tokens = arg::tokenize_grammar(args, DIFF_G);

    EXPECT_EQ(tokens[0].linked, std::optional<size_t>(1))
        << fmt::format("--{} should link its value", flag);
    EXPECT_EQ(tokens[1].text, "-p");
  }
}

TEST(arg_tokenizer, value_taking_flag_at_end_of_args_degrades_gracefully) {
  auto args = owned({"--grep"});
  auto tokens = arg::tokenize_grammar(args, GREP_LONG);

  EXPECT_EQ(tokens.size(), 1u);
  EXPECT_EQ(tokens[0].attached, std::nullopt);
  EXPECT_EQ(tokens[0].linked, std::nullopt);
}

TEST(arg_tokenizer, short_cluster_of_booleans_yields_one_token_per_char) {
  auto args = owned({"-riI"});
  auto tokens = arg::tokenize(args);

  EXPECT_EQ(tokens.size(), 3u);
  EXPECT_EQ(tokens[0].text, "r");
  EXPECT_EQ(tokens[1].text, "i");
  EXPECT_EQ(tokens[2].text, "I");
  for (const Token& token : tokens) EXPECT_EQ(token.kind, TokenKind::Short);
  // All three chars came from the one "-riI" arg.
  for (const Token& token : tokens) EXPECT_EQ(token.source_index, 0u);
}

TEST(arg_tokenizer, source_index_distinguishes_one_cluster_from_separate_flags) {
  // "-rn" (one arg, one cluster) vs "-r" "-n" (two separate args) classify
  // identically char-by-char, but a caller that needs to know whether they
  // were typed together can tell via source_index.
  {
    auto clustered = owned({"-rn"});
    auto tokens = arg::tokenize(clustered);
    EXPECT_EQ(tokens[0].source_index, tokens[1].source_index);
  }
  {
    auto separate = owned({"-r", "-n"});
    auto tokens = arg::tokenize(separate);
    EXPECT_NE(tokens[0].source_index, tokens[1].source_index);
  }
}

TEST(arg_tokenizer, short_cluster_value_flag_takes_attached_remainder) {
  auto args = owned({"-A3"});
  auto tokens = arg::tokenize_grammar(args, A_SHORT);

  EXPECT_EQ(tokens.size(), 1u);
  EXPECT_EQ(tokens[0].text, "A");
  EXPECT_EQ(tokens[0].attached, std::optional<std::string_view>("3"));
  EXPECT_EQ(tokens[0].linked, std::nullopt);
}

TEST(arg_tokenizer, short_flag_without_attached_remainder_consumes_next_token) {
  auto args = owned({"-A", "3"});
  auto tokens = arg::tokenize_grammar(args, A_SHORT);

  EXPECT_EQ(tokens.size(), 2u);
  EXPECT_EQ(tokens[0].linked, std::optional<size_t>(1));
  EXPECT_EQ(tokens[1].text, "3");
  EXPECT_EQ(tokens[1].linked, std::optional<size_t>(0));
}

TEST(arg_tokenizer, short_cluster_stops_consuming_chars_after_value_taking_one) {
  // "-rA3": r is boolean, A takes the attached "3", nothing after A is scanned.
  auto args = owned({"-rA3"});
  auto tokens = arg::tokenize_grammar(args, A_SHORT);

  EXPECT_EQ(tokens.size(), 2u);
  EXPECT_EQ(tokens[0].text, "r");
  EXPECT_EQ(tokens[1].text, "A");
  EXPECT_EQ(tokens[1].attached, std::optional<std::string_view>("3"));
}

TEST(arg_tokenizer, digit_run_short_flag_stays_one_token_not_a_cluster) {
  // git log/head/tail's "-20" limit shorthand must not decompose into Short('2'),
  // Short('0') — there's no such thing as boolean digit flags.
  auto args = owned({"-20"});
  auto tokens = arg::tokenize(args);

  EXPECT_EQ(tokens.size(), 1u);
  EXPECT_EQ(tokens[0].kind, TokenKind::Short);
  EXPECT_EQ(tokens[0].text, "20");
}

TEST(arg_tokenizer, bare_single_dash_is_positional) {
  auto args = owned({"-"});
  auto tokens = arg::tokenize(args);

  EXPECT_EQ(tokens.size(), 1u);
  EXPECT_EQ(tokens[0].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[0].text, "-");
}

TEST(arg_tokenizer, plain_positionals_pass_through_unclassified) {
  auto args = owned({"main", "feature/auth"});
  auto tokens = arg::tokenize(args);

  EXPECT_EQ(tokens.size(), 2u);
  for (const Token& token : tokens) EXPECT_EQ(token.kind, TokenKind::Positional);
}

// --- Dialect::Msbuild ---

TEST(arg_tokenizer, msbuild_single_dash_flag_is_atomic_not_a_cluster) {
  // dotnet's "-nologo" is one flag name, not a POSIX cluster of n/o/l/o/g/o.
  auto args = owned({"-nologo"});
  auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);

  EXPECT_EQ(tokens.size(), 1u);
  EXPECT_EQ(tokens[0].kind, TokenKind::Long);
  EXPECT_EQ(tokens[0].text, "nologo");
}

TEST(arg_tokenizer, value_is_none_on_a_consumed_positional_and_safe_on_a_slice) {
  auto args = owned({"--grep", "x", "file.rs"});
  auto tokens = arg::tokenize_grammar(args, GREP_LONG);

  EXPECT_EQ(tokens[0].value(tokens), std::optional<std::string_view>("x"));
  // The consumed token links back at its owner; that owner's name is not its value.
  EXPECT_EQ(tokens[1].value(tokens), std::nullopt);

  // A caller holding a slice must not index out of the slice and panic.
  std::span<const Token> slice = std::span<const Token>(tokens).first(1);
  EXPECT_EQ(slice[0].value(slice), std::nullopt);
}

TEST(arg_tokenizer, msbuild_slash_flag_never_consumes_a_separate_value) {
  // `/r` is MSBuild's boolean `restore`, not dotnet's `-r <rid>`: an MSBuild switch takes
  // its value attached with `:`, so `/r` must leave the next arg alone. Reading it as a
  // value hid a following `-bl:<file>` from dotnet's own binlog detection.
  static constexpr std::string_view R_NAMES[] = {"r"};
  constexpr Flag R_FLAG = Flag::atomic(R_NAMES).takes(ValueSpec::value());
  static constexpr Flag R_TABLE[] = {R_FLAG};
  static constexpr FlagTable R_TABLES[] = {R_TABLE};
  constexpr Grammar R_G = Grammar::new_(Dialect::Msbuild, R_TABLES);
  {
    auto slash = owned({"/r", "-bl:my.binlog"});
    auto tokens = arg::tokenize_grammar(slash, R_G);
    EXPECT_EQ(tokens[0].text, "r");
    EXPECT_EQ(tokens[0].linked, std::nullopt);
    EXPECT_EQ(tokens[1].kind, TokenKind::Long);
    EXPECT_EQ(tokens[1].text, "bl");
    EXPECT_EQ(tokens[1].attached, std::optional<std::string_view>("my.binlog"));
  }

  // The dash spelling is dotnet's own `-r <rid>`, which does consume the next token.
  {
    auto dash = owned({"-r", "linux-x64"});
    auto tokens = arg::tokenize_grammar(dash, R_G);
    EXPECT_EQ(tokens[0].value(tokens), std::optional<std::string_view>("linux-x64"));
  }
}

TEST(arg_tokenizer, msbuild_slash_prefix_is_recognized_as_a_flag) {
  auto args = owned({"/nologo"});
  auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);

  EXPECT_EQ(tokens.size(), 1u);
  EXPECT_EQ(tokens[0].kind, TokenKind::Long);
  EXPECT_EQ(tokens[0].text, "nologo");
}

TEST(arg_tokenizer, msbuild_slash_alone_is_positional) {
  auto args = owned({"/"});
  auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);

  EXPECT_EQ(tokens.size(), 1u);
  EXPECT_EQ(tokens[0].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[0].text, "/");
}

TEST(arg_tokenizer, msbuild_absolute_path_is_positional_not_a_flag) {
  // Real MSBuild never treats a multi-segment "/a/b" as a switch attempt.
  static constexpr std::string_view NOLOGO_NAMES[] = {"nologo"};
  constexpr Flag NOLOGO_FLAG = Flag::atomic(NOLOGO_NAMES).takes(ValueSpec::value());
  static constexpr Flag NOLOGO_TABLE[] = {NOLOGO_FLAG};
  static constexpr FlagTable NOLOGO_TABLES[] = {NOLOGO_TABLE};
  constexpr Grammar NOLOGO_G = Grammar::new_(Dialect::Msbuild, NOLOGO_TABLES);
  auto args = owned({"/tmp/results"});
  auto tokens = arg::tokenize_grammar(args, NOLOGO_G);

  EXPECT_EQ(tokens[0].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[0].text, "/tmp/results");
}

TEST(arg_tokenizer, msbuild_single_segment_slash_flag_is_still_a_flag) {
  // A genuine single-segment MSBuild switch (no internal '/') must still classify as Long,
  // including when it carries an attached value whose own text contains '/'.
  auto args = owned({"/nologo", "/p:OutDir=/tmp/out"});
  auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);

  EXPECT_EQ(tokens[0].kind, TokenKind::Long);
  EXPECT_EQ(tokens[0].text, "nologo");
  EXPECT_EQ(tokens[1].kind, TokenKind::Long);
  EXPECT_EQ(tokens[1].text, "p");
  EXPECT_EQ(tokens[1].attached, std::optional<std::string_view>("OutDir=/tmp/out"));
}

TEST(arg_tokenizer, msbuild_colon_and_equals_both_attach_a_value) {
  for (const char* arg : {"--logger:trx", "--logger=trx"}) {
    auto args = owned({arg});
    auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);

    EXPECT_EQ(tokens[0].text, "logger") << fmt::format("for {}", arg);
    EXPECT_EQ(tokens[0].attached, std::optional<std::string_view>("trx"))
        << fmt::format("for {}", arg);
  }
}

TEST(arg_tokenizer, msbuild_separate_token_value_still_works) {
  auto args = owned({"--results-directory", "/tmp/out"});
  static constexpr std::string_view RESULTS_DIRECTORY_NAMES[] = {"results-directory"};
  constexpr Flag RESULTS_DIRECTORY_FLAG =
      Flag::atomic(RESULTS_DIRECTORY_NAMES).takes(ValueSpec::value());
  static constexpr Flag RESULTS_DIRECTORY_TABLE[] = {RESULTS_DIRECTORY_FLAG};
  static constexpr FlagTable RESULTS_DIRECTORY_TABLES[] = {RESULTS_DIRECTORY_TABLE};
  constexpr Grammar RESULTS_DIRECTORY_G =
      Grammar::new_(Dialect::Msbuild, RESULTS_DIRECTORY_TABLES);
  auto tokens = arg::tokenize_grammar(args, RESULTS_DIRECTORY_G);

  EXPECT_EQ(tokens.size(), 2u);
  EXPECT_EQ(tokens[0].linked, std::optional<size_t>(1));
  EXPECT_EQ(tokens[1].text, "/tmp/out");
}

TEST(arg_tokenizer, msbuild_dashdash_is_a_forwarding_boundary_not_end_of_options) {
  // dotnet's `--` hands the rest to a different receiving parser (the VSTest/MTP test
  // host); unlike Posix, that doesn't stop classification -- flags after it (e.g.
  // --report-trx, forwarded to the test host) must still be recognized as flags.
  auto args = owned({"--", "-nologo"});
  auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);

  EXPECT_EQ(tokens[0].kind, TokenKind::DashDash);
  EXPECT_EQ(tokens[1].kind, TokenKind::Long);
  EXPECT_EQ(tokens[1].text, "nologo");
}

TEST(arg_tokenizer, msbuild_flag_after_dashdash_still_consumes_its_separate_value) {
  // Regression: `dotnet test <proj> -- --results-directory /tmp/out` -- the value must
  // still link to its flag even though it's past `--`, matching real forwarded-flag
  // semantics (unlike Posix, where nothing after `--` is ever a flag at all).
  auto args = owned({"--", "--results-directory", "/tmp/out"});
  static constexpr std::string_view RESULTS_DIRECTORY_NAMES[] = {"results-directory"};
  constexpr Flag RESULTS_DIRECTORY_FLAG =
      Flag::atomic(RESULTS_DIRECTORY_NAMES).takes(ValueSpec::value());
  static constexpr Flag RESULTS_DIRECTORY_TABLE[] = {RESULTS_DIRECTORY_FLAG};
  static constexpr FlagTable RESULTS_DIRECTORY_TABLES[] = {RESULTS_DIRECTORY_TABLE};
  constexpr Grammar RESULTS_DIRECTORY_G =
      Grammar::new_(Dialect::Msbuild, RESULTS_DIRECTORY_TABLES);
  auto tokens = arg::tokenize_grammar(args, RESULTS_DIRECTORY_G);

  EXPECT_EQ(tokens[0].kind, TokenKind::DashDash);
  EXPECT_EQ(tokens[1].kind, TokenKind::Long);
  EXPECT_EQ(tokens[1].linked, std::optional<size_t>(2));
  EXPECT_EQ(tokens[2].text, "/tmp/out");
}

TEST(arg_tokenizer, msbuild_second_dashdash_is_positional_not_another_boundary) {
  // Regression: DashDash must be emitted exactly once even under Msbuild, where
  // classification doesn't stop at `--` (unlike Posix, where a second `--` already falls
  // into the seen_dash_dash positional catch-all for free).
  auto args = owned({"--", "a", "--", "b"});
  auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);

  EXPECT_EQ(tokens[0].kind, TokenKind::DashDash);
  EXPECT_EQ(tokens[1].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[1].text, "a");
  EXPECT_EQ(tokens[2].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[2].text, "--");
  EXPECT_EQ(tokens[3].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[3].text, "b");
  size_t dashdash_count = 0;
  for (const Token& token : tokens) {
    if (token.kind == TokenKind::DashDash) dashdash_count += 1;
  }
  EXPECT_EQ(dashdash_count, 1u);
}

TEST(arg_tokenizer, msbuild_dialect_never_produces_short_tokens) {
  auto args = owned({"-a", "-bc", "/d", "--e"});
  auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);

  for (const Token& token : tokens) EXPECT_NE(token.kind, TokenKind::Short);
}

TEST(arg_tokenizer, posix_dialect_unaffected_by_slash_or_colon) {
  // The default (tokenize == &STRUCTURAL) must not gain '/' or ':' handling.
  auto args = owned({"feature/auth", "--pretty:oops"});
  auto tokens = arg::tokenize(args);

  EXPECT_EQ(tokens[0].kind, TokenKind::Positional);
  EXPECT_EQ(tokens[0].text, "feature/auth");
  EXPECT_EQ(tokens[1].kind, TokenKind::Long);
  EXPECT_EQ(tokens[1].text, "pretty:oops");
  EXPECT_EQ(tokens[1].attached, std::nullopt);
}

// --- has_flag / has_double_dash_flag / double_dash_flag_value(s) ---

TEST(arg_tokenizer, msbuild_has_flag_is_case_insensitive) {
  auto args = owned({"-NoLogo"});
  auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);

  EXPECT_TRUE(has_flag(tokens, MSBUILD_BARE, "nologo"));
  EXPECT_TRUE(has_flag(tokens, MSBUILD_BARE, "NOLOGO"));
}

TEST(arg_tokenizer, posix_has_flag_and_flag_value_are_case_sensitive) {
  // git/cargo/rg/golangci-lint don't fold case; "--Grep" is not "--grep".
  auto args = owned({"--Grep"});
  auto tokens = arg::tokenize(args);

  EXPECT_TRUE(has_flag(tokens, arg::detail::STRUCTURAL, "Grep"));
  EXPECT_FALSE(has_flag(tokens, arg::detail::STRUCTURAL, "grep"));
}

TEST(arg_tokenizer, has_flag_ignores_short_and_positional_tokens) {
  // A Short "n" or a positional literally spelled "nologo" must not satisfy a Long
  // flag-name lookup for "nologo".
  auto args = owned({"-n", "nologo"});
  auto tokens = arg::tokenize(args);

  EXPECT_FALSE(has_flag(tokens, arg::detail::STRUCTURAL, "nologo"));
  EXPECT_FALSE(has_flag(tokens, arg::detail::STRUCTURAL, "n"));
}

TEST(arg_tokenizer, double_dash_flag_value_is_case_insensitive_but_prefix_strict) {
  auto args = owned({"--Logger:trx"});
  auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);

  EXPECT_EQ(double_dash_flag_value(tokens, MSBUILD_BARE, "logger"),
            std::optional<std::string_view>("trx"));
  EXPECT_EQ(double_dash_flag_value(tokens, MSBUILD_BARE, "LOGGER"),
            std::optional<std::string_view>("trx"));
}

TEST(arg_tokenizer, double_dash_flag_rejects_single_dash_and_slash_spellings) {
  // Regression: verified against a real dotnet 9 SDK that dotnet's own
  // System.CommandLine-parsed options (unlike legacy MSBuild.exe passthrough switches
  // like -nologo) are double-dash-only -- "-results-directory"/"/results-directory" get
  // misparsed as unrelated MSBuild switches, not treated as this flag at all.
  {
    auto args = owned({"-results-directory", "/tmp/out"});
    auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);

    EXPECT_TRUE(has_flag(tokens, MSBUILD_BARE, "results-directory"));
    EXPECT_FALSE(has_double_dash_flag(tokens, MSBUILD_BARE, "results-directory"));
    EXPECT_EQ(double_dash_flag_value(tokens, MSBUILD_BARE, "results-directory"), std::nullopt);
  }
  {
    auto args = owned({"/results-directory", "/tmp/out"});
    auto tokens = arg::tokenize_grammar(args, MSBUILD_BARE);
    EXPECT_FALSE(has_double_dash_flag(tokens, MSBUILD_BARE, "results-directory"));
  }
}

TEST(arg_tokenizer, double_dash_flag_values_reports_every_occurrence_not_just_the_first) {
  // Regression: dotnet test's --logger can legitimately repeat
  // (`--logger "console;verbosity=normal" --logger trx`) -- unlike
  // double_dash_flag_value, which only reports the first match, every occurrence must be
  // checkable.
  auto args = owned({"--logger:console;verbosity=normal", "--logger", "trx"});
  static constexpr std::string_view LOGGER_NAMES[] = {"logger"};
  constexpr Flag LOGGER_FLAG = Flag::atomic(LOGGER_NAMES).takes(ValueSpec::value());
  static constexpr Flag LOGGER_TABLE[] = {LOGGER_FLAG};
  static constexpr FlagTable LOGGER_TABLES[] = {LOGGER_TABLE};
  constexpr Grammar LOGGER_G = Grammar::new_(Dialect::Msbuild, LOGGER_TABLES);
  auto tokens = arg::tokenize_grammar(args, LOGGER_G);

  const std::vector<std::string_view> values =
      double_dash_flag_values(tokens, LOGGER_G, "logger");
  const std::vector<std::string_view> expected = {"console;verbosity=normal", "trx"};
  EXPECT_EQ(values, expected);
}

// --- Dialect::CommonsCli ---

TEST(arg_tokenizer, slash_flag_guard_follows_the_attach_axis_not_a_fixed_separator_set) {
  // `slash_flags` and `attach` are independent, so a `/`-prefixed path must stay a path
  // when `:` is not an attach separator -- splitting on a fixed `['=', ':']` would hide
  // the second `/` and promote `/opt:a/b` to a flag.
  Dialect dialect = Dialect::Posix;
  dialect.slash_flags = true;
  const Grammar grammar = Grammar::new_(dialect, {});
  auto args = owned({"/opt:a/b"});
  auto tokens = arg::tokenize_grammar(args, grammar);
  EXPECT_TRUE(tokens[0].is_free_positional());
  EXPECT_EQ(tokens[0].text, "/opt:a/b");
}

TEST(arg_tokenizer, commons_cli_short_options_are_atomic_words_not_clusters) {
  // `mvn -Bo validate` is an error against the real binary; `-pl` could not exist if
  // single-dash args clustered.
  static constexpr std::string_view PL_NAMES[] = {"pl"};
  constexpr Flag PL_FLAG = Flag::atomic(PL_NAMES).takes(ValueSpec::value());
  static constexpr Flag PL_TABLE[] = {PL_FLAG};
  static constexpr FlagTable PL_TABLES[] = {PL_TABLE};
  constexpr Grammar MVN_PL = Grammar::new_(Dialect::CommonsCli, PL_TABLES);
  auto args = owned({"-pl", "core", "test"});
  // Read as `Long`, not `Short`: a lookup keyed on `Short` would never fire and `-pl`
  // would silently stop claiming its value.
  auto tokens = arg::tokenize_grammar(args, MVN_PL);

  EXPECT_EQ(tokens[0].kind, TokenKind::Long);
  EXPECT_EQ(tokens[0].text, "pl");
  EXPECT_EQ(tokens[0].value(tokens), std::optional<std::string_view>("core"));
  EXPECT_EQ(tokens[2].text, "test");
  EXPECT_TRUE(tokens[2].is_free_positional());
}

TEST(arg_tokenizer, commons_cli_java_property_is_one_flag_name_not_a_d_with_a_value) {
  // The documented limit of the preset: `-D` is a commons-cli Java-property option, which
  // no axis models. Pinned so a caller reading `-D` values sees it must split the name.
  static constexpr std::string_view D_NAMES[] = {"D"};
  constexpr Flag D_FLAG = Flag::atomic(D_NAMES).takes(ValueSpec::value());
  static constexpr Flag D_TABLE[] = {D_FLAG};
  static constexpr FlagTable D_TABLES[] = {D_TABLE};
  constexpr Grammar G = Grammar::new_(Dialect::CommonsCli, D_TABLES);
  auto args = owned({"-DskipTests=true", "test"});
  auto tokens = arg::tokenize_grammar(args, G);

  EXPECT_EQ(tokens[0].text, "DskipTests");
  EXPECT_EQ(tokens[0].attached, std::optional<std::string_view>("true"));
  EXPECT_FALSE(has_flag(tokens, G, "D"));
  // Still not a positional, which is all goal/task detection needs.
  EXPECT_FALSE(tokens[0].is_free_positional());
  EXPECT_TRUE(tokens[1].is_free_positional());
}

TEST(arg_tokenizer, commons_cli_flag_names_are_case_sensitive_unlike_msbuild) {
  constexpr Grammar G = Grammar::new_(Dialect::CommonsCli, {});
  auto args = owned({"-B"});
  auto tokens = arg::tokenize_grammar(args, G);
  EXPECT_TRUE(has_flag(tokens, G, "B"));
  EXPECT_FALSE(has_flag(tokens, G, "b"));
}

TEST(arg_tokenizer, commons_cli_dashdash_ends_option_parsing) {
  static constexpr std::string_view PL_NAMES[] = {"pl"};
  constexpr Flag PL_FLAG = Flag::atomic(PL_NAMES).takes(ValueSpec::value());
  static constexpr Flag PL_TABLE[] = {PL_FLAG};
  static constexpr FlagTable PL_TABLES[] = {PL_TABLE};
  constexpr Grammar MVN_PL = Grammar::new_(Dialect::CommonsCli, PL_TABLES);
  auto args = owned({"--", "-pl", "core"});
  auto tokens = arg::tokenize_grammar(args, MVN_PL);

  EXPECT_EQ(tokens[0].kind, TokenKind::DashDash);
  for (size_t index = 1; index < tokens.size(); index++) {
    EXPECT_TRUE(tokens[index].is_free_positional());
  }
}

TEST(arg_tokenizer, commons_cli_slash_prefixed_path_is_never_a_flag) {
  constexpr Grammar G = Grammar::new_(Dialect::CommonsCli, {});
  auto args = owned({"/opt/build"});
  auto tokens = arg::tokenize_grammar(args, G);
  EXPECT_TRUE(tokens[0].is_free_positional());
}

// --- DashDashRole::EndsGlobalOptions ---

namespace {

/// Gradle's parser is `org.gradle.cli`, shared with nothing, so it gets no preset: a caller
/// composes it from `Posix` at its own call site. This is that composition.
constexpr Dialect GRADLE = [] {
  Dialect dialect = Dialect::Posix;
  dialect.dash_dash = DashDashRole::EndsGlobalOptions;
  return dialect;
}();

}  // namespace

TEST(arg_tokenizer, ends_global_options_still_clusters_short_flags_like_posix) {
  // `gradle -qi tasks` is accepted; `gradle -qp /w` is not, hence solo_only on `p`.
  static constexpr Flag P_FLAG = Flag::short_("p").takes(ValueSpec::solo_only());
  static constexpr Flag P_TABLE[] = {P_FLAG};
  static constexpr FlagTable P_TABLES[] = {P_TABLE};
  constexpr Grammar G = Grammar::new_(GRADLE, P_TABLES);
  auto args = owned({"-qi", "tasks"});
  auto tokens = arg::tokenize_grammar(args, G);

  EXPECT_EQ(tokens[0].text, "q");
  EXPECT_EQ(tokens[1].text, "i");
  EXPECT_EQ(tokens[0].source_index, tokens[1].source_index);
  EXPECT_EQ(tokens[2].text, "tasks");
}

TEST(arg_tokenizer, ends_global_options_keeps_parsing_tasks_and_their_options) {
  // Gradle's `--` ends the *global* option region only: `test --tests X` past it is still
  // a task plus its own value-taking option, not three bare positionals.
  static constexpr Flag TESTS_FLAG = Flag::long_("tests").takes(ValueSpec::value());
  static constexpr Flag TESTS_TABLE[] = {TESTS_FLAG};
  static constexpr FlagTable TESTS_TABLES[] = {TESTS_TABLE};
  constexpr Grammar G = Grammar::new_(GRADLE, TESTS_TABLES);
  auto args = owned({"--", "test", "--tests", "com.example.Foo"});
  auto tokens = arg::tokenize_grammar(args, G);

  EXPECT_EQ(tokens[1].text, "test");
  EXPECT_TRUE(tokens[1].is_free_positional());
  EXPECT_EQ(tokens[2].kind, TokenKind::Long);
  EXPECT_EQ(tokens[2].value(tokens), std::optional<std::string_view>("com.example.Foo"));
  EXPECT_FALSE(tokens[3].is_free_positional());
}

// --- Dialect::GoFlag ---

TEST(arg_tokenizer, goflag_single_and_double_dash_are_the_same_flag) {
  static constexpr std::string_view RUN_NAMES[] = {"run"};
  constexpr Flag RUN_FLAG = Flag::atomic(RUN_NAMES).takes(ValueSpec::value());
  static constexpr Flag RUN_TABLE[] = {RUN_FLAG};
  static constexpr FlagTable RUN_TABLES[] = {RUN_TABLE};
  constexpr Grammar G = Grammar::new_(Dialect::GoFlag, RUN_TABLES);
  for (const char* spelling : {"-run", "--run"}) {
    auto args = owned({spelling, "TestFoo"});
    auto tokens = arg::tokenize_grammar(args, G);
    EXPECT_EQ(tokens[0].kind, TokenKind::Long);
    EXPECT_TRUE(tokens[0].double_dash) << fmt::format("for {}", spelling);
    EXPECT_EQ(double_dash_flag_value(tokens, G, "run"),
              std::optional<std::string_view>("TestFoo"))
        << fmt::format("for {}", spelling);
  }
}

TEST(arg_tokenizer, goflag_single_dash_word_is_one_flag_not_a_cluster) {
  constexpr Grammar G = Grammar::new_(Dialect::GoFlag, {});
  auto args = owned({"-count=1"});
  auto tokens = arg::tokenize_grammar(args, G);
  EXPECT_EQ(tokens.size(), 1u);
  EXPECT_EQ(tokens[0].text, "count");
  EXPECT_EQ(tokens[0].attached, std::optional<std::string_view>("1"));
}

TEST(arg_tokenizer, goflag_positionals_never_claim_the_double_dash_spelling) {
  constexpr Grammar G = Grammar::new_(Dialect::GoFlag, {});
  auto args = owned({"./...", "--", "-v"});
  auto tokens = arg::tokenize_grammar(args, G);
  for (const Token& token : tokens) EXPECT_NE(token.kind, TokenKind::Long);
  for (const Token& token : tokens) EXPECT_FALSE(token.double_dash);
}

// --- Grammar ---

TEST(arg_tokenizer, grammar_matches_short_and_long_spellings_by_kind) {
  static constexpr Flag U_FLAG = Flag::pair("u", "set-upstream-to").takes(ValueSpec::value());
  static constexpr Flag U_TABLE[] = {U_FLAG};
  static constexpr FlagTable U_TABLES[] = {U_TABLE};
  constexpr Grammar G = Grammar::new_(Dialect::Posix, U_TABLES);
  EXPECT_EQ(G.takes_value(TokenKind::Short, "u"), std::optional<ValueSpec>(ValueSpec::value()));
  EXPECT_EQ(G.takes_value(TokenKind::Long, "set-upstream-to"),
            std::optional<ValueSpec>(ValueSpec::value()));
  // `--u` is not `-u`, and `-set-upstream-to` is not `--set-upstream-to`.
  EXPECT_EQ(G.takes_value(TokenKind::Long, "u"), std::nullopt);
  EXPECT_EQ(G.takes_value(TokenKind::Short, "set-upstream-to"), std::nullopt);
  EXPECT_EQ(G.takes_value(TokenKind::Positional, "u"), std::nullopt);
  EXPECT_EQ(G.takes_value(TokenKind::DashDash, "u"), std::nullopt);
}

TEST(arg_tokenizer, grammar_boolean_flag_takes_no_value) {
  static constexpr Flag V_FLAG = Flag::pair("v", "verbose");
  static constexpr Flag V_TABLE[] = {V_FLAG};
  static constexpr FlagTable V_TABLES[] = {V_TABLE};
  constexpr Grammar G = Grammar::new_(Dialect::Posix, V_TABLES);
  EXPECT_TRUE(G.flag(TokenKind::Short, "v") != nullptr);
  EXPECT_EQ(G.takes_value(TokenKind::Short, "v"), std::nullopt);
  EXPECT_EQ(G.takes_value(TokenKind::Long, "verbose"), std::nullopt);
}

TEST(arg_tokenizer, a_flag_records_solo_only_for_its_short_spelling_only) {
  static constexpr Flag C_FLAG = Flag::pair("c", "config").takes(ValueSpec::solo_only());
  static constexpr Flag C_TABLE[] = {C_FLAG};
  static constexpr FlagTable C_TABLES[] = {C_TABLE};
  constexpr Grammar G = Grammar::new_(Dialect::Posix, C_TABLES);
  // `flag()` and `takes_value()` give one answer for each spelling.
  {
    const TokenKind kind = TokenKind::Short;
    const std::string_view name = "c";
    const ValueSpec spec = ValueSpec::solo_only();
    const Flag* flag = G.flag(kind, name);
    ASSERT_NE(flag, nullptr) << "declared";
    EXPECT_EQ(flag->value(kind), std::optional<ValueSpec>(spec))
        << fmt::format("{} {}", arg::to_string_debug(kind), name);
    EXPECT_EQ(G.takes_value(kind, name), std::optional<ValueSpec>(spec))
        << fmt::format("{} {}", arg::to_string_debug(kind), name);
  }
  {
    const TokenKind kind = TokenKind::Long;
    const std::string_view name = "config";
    const ValueSpec spec = ValueSpec::value();
    const Flag* flag = G.flag(kind, name);
    ASSERT_NE(flag, nullptr) << "declared";
    EXPECT_EQ(flag->value(kind), std::optional<ValueSpec>(spec))
        << fmt::format("{} {}", arg::to_string_debug(kind), name);
    EXPECT_EQ(G.takes_value(kind, name), std::optional<ValueSpec>(spec))
        << fmt::format("{} {}", arg::to_string_debug(kind), name);
  }
  // A flag has no value under a spelling it does not have.
  constexpr Flag SHORT_ONLY = Flag::short_("n").takes(ValueSpec::solo_only());
  EXPECT_EQ(SHORT_ONLY.value(TokenKind::Long), std::nullopt);
  EXPECT_EQ(SHORT_ONLY.value(TokenKind::Positional), std::nullopt);

  // The dash-dash claim is kept for the long spelling.
  constexpr Flag CLAIMING =
      Flag::pair("e", "regexp").takes(ValueSpec::solo_only().claiming_dash_dash());
  EXPECT_EQ(CLAIMING.value(TokenKind::Long),
            std::optional<ValueSpec>(ValueSpec::value().claiming_dash_dash()));
  // `attached_only` bars the separate form for both spellings.
  constexpr Flag ATTACHED = Flag::pair("U", "unified").takes(ValueSpec::attached_only());
  EXPECT_EQ(ATTACHED.value(TokenKind::Long), std::optional<ValueSpec>(ValueSpec::attached_only()));
  EXPECT_EQ(ATTACHED.value(TokenKind::Short),
            std::optional<ValueSpec>(ValueSpec::attached_only()));
}

TEST(arg_tokenizer, a_long_only_flag_cannot_be_solo_only) {
  // In a `const` this is a compile error; called at run time it panics.
  // `std::hint::black_box` is `rtk::test::black_box` here: it keeps the compiler from
  // folding the call into a constant it would reject.
  const ValueSpec spec = black_box(ValueSpec::solo_only());
  expect_panic_containing("cannot be solo-only",
                          [&] { (void)Flag::long_("config").takes(spec); });
}

TEST(arg_tokenizer, an_atomic_flag_cannot_be_solo_only) {
  // Every name of an atomic flag is the whole argument, so solo-only restricts nothing.
  const ValueSpec spec = black_box(ValueSpec::solo_only());
  static constexpr std::string_view NAMES[] = {"c", "configuration"};
  expect_panic_containing("cannot be solo-only",
                          [&] { (void)Flag::atomic(NAMES).takes(spec); });
}

TEST(arg_tokenizer, an_atomic_dialect_refuses_a_getopt_flag) {
  // In a `const` this is a compile error; called at run time it panics. Under MSBuild
  // every name is one `Long` word, so a short spelling could never match a token.
  static constexpr std::string_view LOGGER_NAMES[] = {"logger"};
  static constexpr Flag TABLES[] = {Flag::atomic(LOGGER_NAMES), Flag::pair("c", "configuration")};
  static constexpr FlagTable TABLE_LIST[] = {TABLES};
    expect_panic_containing("an atomic one Flag::atomic", [&] {
    (void)Grammar::new_(Dialect::Msbuild, black_box(std::span<const FlagTable>(TABLE_LIST)));
  });
}

TEST(arg_tokenizer, a_clustering_dialect_refuses_an_atomic_flag) {
  // Under getopt `-pl` is the cluster `-p -l`, so an atomic `pl` could never match.
  static constexpr std::string_view PL_NAMES[] = {"pl", "projects"};
  static constexpr Flag TABLES[] = {Flag::atomic(PL_NAMES)};
  static constexpr FlagTable TABLE_LIST[] = {TABLES};
    expect_panic_containing("a clustering dialect reads Flag::short/long/pair", [&] {
    (void)Grammar::new_(Dialect::Posix, black_box(std::span<const FlagTable>(TABLE_LIST)));
  });
}

TEST(arg_tokenizer, an_atomic_flag_is_one_flag_under_every_name) {
  static constexpr std::string_view CONFIGURATION_NAMES[] = {"c", "configuration"};
  constexpr Flag CONFIGURATION =
      Flag::atomic(CONFIGURATION_NAMES).takes(ValueSpec::value());
  static constexpr Flag CONFIGURATION_TABLE[] = {CONFIGURATION};
  static constexpr FlagTable CONFIGURATION_TABLES[] = {CONFIGURATION_TABLE};
  constexpr Grammar G = Grammar::new_(Dialect::Msbuild, CONFIGURATION_TABLES);
  for (const char* spelling : {"-c", "/c", "--CONFIGURATION", "--configuration"}) {
    auto args = owned({spelling, "Release"});
    auto tokens = arg::tokenize_grammar(args, G);
    EXPECT_TRUE(tokens[0].is(CONFIGURATION)) << spelling;
    EXPECT_EQ(tokens[0].value_spec(), std::optional<ValueSpec>(ValueSpec::value())) << spelling;
  }
}

TEST(arg_tokenizer, each_flag_token_carries_the_flag_its_grammar_declares) {
  static constexpr Flag V = Flag::pair("v", "verbose");
  static constexpr Flag N = Flag::short_("n").takes(ValueSpec::value());
  static constexpr Flag FLAGS[] = {N, V};
  static constexpr FlagTable TABLES[] = {FLAGS};
  constexpr Grammar G = Grammar::new_(Dialect::Posix, TABLES);
  auto args = owned({"-vn", "3", "--verbose", "-x", "--other", "file"});
  auto tokens = arg::tokenize_grammar(args, G);
  const std::vector<const Flag*> flags = [&] {
    std::vector<const Flag*> out;
    for (const Token& token : tokens) out.push_back(token.flag());
    return out;
  }();
  // Rust compares against `&V`/`&N`, which are the same address as the table's elements
  // because rustc deduplicates identical promoteds; C++ has no such dedup, so the grammar's
  // `FLAGS` array is the one copy and `V`/`N` are the values it was built from.
  const std::vector<const Flag*> expected = {&FLAGS[1], &FLAGS[0], nullptr, &FLAGS[1],
                                            nullptr,   nullptr,   nullptr};
  EXPECT_EQ(flags, expected) << debug_tokens(tokens);
  // The matching flag comes last, so every flag asked about is compared, not the first.
  EXPECT_TRUE(tokens[0].is(V));
  const Flag one_of[] = {V, N};
  EXPECT_TRUE(tokens[1].is_one_of(one_of));
  EXPECT_EQ(tokens[1].value_spec(), std::optional<ValueSpec>(ValueSpec::value()));
  EXPECT_EQ(tokens[0].value_spec(), std::nullopt);
  // The structural tokenizer declares nothing.
  for (const Token& token : arg::tokenize(args)) EXPECT_EQ(token.flag(), nullptr);
}

// `#[cfg(debug_assertions)]` in Rust: a release Rust build does not compile these two, and a
// release C++ build (NDEBUG) compiles `Declared::assert_declares` away.
#ifndef NDEBUG
TEST(arg_tokenizer, asking_about_a_flag_declared_differently_panics) {
  static constexpr Flag N = Flag::pair("n", "max-count").takes(ValueSpec::solo_only());
  static constexpr Flag N_TABLE[] = {N};
  static constexpr FlagTable N_TABLES[] = {N_TABLE};
  constexpr Grammar G = Grammar::new_(Dialect::Posix, N_TABLES);
  static constexpr Flag N_AS_VALUE = Flag::pair("n", "max-count").takes(ValueSpec::value());
  auto args = owned({"-n", "2"});
  auto tokens = arg::tokenize_grammar(args, G);
  // The panic message is `flag.to_string_debug()` + the fixed suffix; a debug build panics
  // here rather than answering `false` for ever. NDEBUG is off in this build.
  expect_panic_containing("is not declared in the grammar",
                          [&] { (void)tokens[0].is(N_AS_VALUE); });
}

TEST(arg_tokenizer, asking_about_an_undeclared_flag_panics) {
  static constexpr Flag V = Flag::pair("v", "verbose");
  static constexpr Flag V_TABLE[] = {V};
  static constexpr FlagTable V_TABLES[] = {V_TABLE};
  constexpr Grammar G = Grammar::new_(Dialect::Posix, V_TABLES);
  auto args = owned({"file"});
  auto tokens = arg::tokenize_grammar(args, G);
  // The undeclared flag comes last, so every flag asked about is checked, not the first.
  const Flag flags[] = {V, Flag::short_("q")};
  expect_panic_containing("is not declared in the grammar",
                          [&] { (void)tokens[0].is_one_of(flags); });
}
#endif  // NDEBUG

TEST(arg_tokenizer, a_spelling_declared_twice_is_reported) {
  // Rust's `Option<(TokenKind, &str)>`; named so the googletest macros see one argument.
  using Twice = std::optional<std::pair<TokenKind, std::string_view>>;
  {
    const std::vector<std::pair<TokenKind, std::string_view>> spellings = {
        {TokenKind::Short, "c"}, {TokenKind::Long, "x"}, {TokenKind::Short, "c"}};
    EXPECT_EQ(arg::detail::spelling_declared_twice(Dialect::Posix, spellings),
              Twice(std::pair<TokenKind, std::string_view>{TokenKind::Short, "c"}));
  }
  {
    const std::vector<std::pair<TokenKind, std::string_view>> spellings = {
        {TokenKind::Long, "nologo"}, {TokenKind::Long, "NoLogo"}};
    EXPECT_EQ(arg::detail::spelling_declared_twice(Dialect::Msbuild, spellings),
              Twice(std::pair<TokenKind, std::string_view>{TokenKind::Long, "NoLogo"}))
        << "MSBuild folds case";
  }
  {
    // Case matters under getopt, and a short and a long spelling never collide.
    const std::vector<std::pair<TokenKind, std::string_view>> spellings = {
        {TokenKind::Short, "v"}, {TokenKind::Short, "V"}, {TokenKind::Long, "v"}};
    EXPECT_EQ(arg::detail::spelling_declared_twice(Dialect::Posix, spellings), std::nullopt);
  }
}

TEST(arg_tokenizer, grammar_tables_are_searched_in_order_first_match_wins) {
  static constexpr Flag PARENT_TABLE[] = {Flag::short_("c").takes(ValueSpec::solo_only())};
  static constexpr Flag CHILD_TABLE[] = {Flag::short_("c").takes(ValueSpec::value()),
                                        Flag::short_("p").takes(ValueSpec::value())};
  static constexpr FlagTable PARENT_FIRST_TABLES[] = {PARENT_TABLE, CHILD_TABLE};
  static constexpr FlagTable CHILD_FIRST_TABLES[] = {CHILD_TABLE, PARENT_TABLE};
  constexpr Grammar PARENT_FIRST = Grammar::new_(Dialect::Posix, PARENT_FIRST_TABLES);
  constexpr Grammar CHILD_FIRST = Grammar::new_(Dialect::Posix, CHILD_FIRST_TABLES);

  EXPECT_EQ(PARENT_FIRST.takes_value(TokenKind::Short, "c"),
            std::optional<ValueSpec>(ValueSpec::solo_only()));
  EXPECT_EQ(CHILD_FIRST.takes_value(TokenKind::Short, "c"),
            std::optional<ValueSpec>(ValueSpec::value()));
  // A flag only one table declares is found whichever table declares it.
  EXPECT_EQ(PARENT_FIRST.takes_value(TokenKind::Short, "p"),
            std::optional<ValueSpec>(ValueSpec::value()));
}

TEST(arg_tokenizer, a_folded_dialect_matches_names_case_insensitively) {
  static constexpr std::string_view RESULTS_DIRECTORY_NAMES[] = {"results-directory"};
  static constexpr Flag RD_TABLE[] = {
      Flag::atomic(RESULTS_DIRECTORY_NAMES).takes(ValueSpec::value())};
  static constexpr FlagTable RD_TABLES[] = {RD_TABLE};
  constexpr Grammar G = Grammar::new_(Dialect::Msbuild, RD_TABLES);
  for (const char* name : {"RESULTS-DIRECTORY", "Results-Directory", "results-directory"}) {
    EXPECT_EQ(G.takes_value(TokenKind::Long, name), std::optional<ValueSpec>(ValueSpec::value()))
        << name;
  }
  // Posix does not fold case.
  static constexpr Flag GREP_TABLE[] = {Flag::long_("grep").takes(ValueSpec::value())};
  static constexpr FlagTable GREP_TABLES[] = {GREP_TABLE};
  constexpr Grammar POSIX = Grammar::new_(Dialect::Posix, GREP_TABLES);
  EXPECT_EQ(POSIX.takes_value(TokenKind::Long, "Grep"), std::nullopt);
}

// --- Abbreviation::UniquePrefix ---

namespace {

/// A grammar resolving abbreviations the way GNU `getopt_long` does, over a table where
/// one name prefixes another (`all`/`almost-all`) and two share a stem (`ignore`/
/// `ignore-backups`).
inline constexpr Flag ABBREVIATING_FLAGS[] = {
    Flag::long_("all"),
    Flag::long_("almost-all"),
    Flag::pair("I", "ignore").takes(ValueSpec::value()),
    Flag::long_("ignore-backups"),
    Flag::long_("sort").takes(ValueSpec::value()),
};
inline constexpr FlagTable ABBREVIATING_TABLES[] = {ABBREVIATING_FLAGS};
inline constexpr Grammar ABBREVIATING = Grammar::new_(
    [] {
      Dialect dialect = Dialect::Posix;
      dialect.abbreviation = Abbreviation::UniquePrefix;
      return dialect;
    }(),
    ABBREVIATING_TABLES);

}  // namespace

TEST(arg_tokenizer, a_unique_prefix_names_the_one_flag_it_begins) {
  const Flag* sort = ABBREVIATING.flag(TokenKind::Long, "sort");
  ASSERT_TRUE(sort != nullptr);
  for (const char* prefix : {"s", "so", "sor"}) {
    EXPECT_EQ(ABBREVIATING.flag(TokenKind::Long, prefix), sort) << prefix;
  }
  EXPECT_EQ(ABBREVIATING.flag(TokenKind::Long, "alm"),
            ABBREVIATING.flag(TokenKind::Long, "almost-all"));
  auto args = owned({"--sor", "time", "dir"});
  auto tokens = arg::tokenize_grammar(args, ABBREVIATING);
  EXPECT_EQ(tokens[0].value(tokens), std::optional<std::string_view>("time"));
  EXPECT_EQ(tokens.size(), 3u);
  EXPECT_EQ(tokens[2].kind, TokenKind::Positional);
}

TEST(arg_tokenizer, a_whole_spelling_wins_over_a_longer_flag_it_prefixes) {
  EXPECT_EQ(ABBREVIATING.flag(TokenKind::Long, "all"), &ABBREVIATING.flags[0][0]);
  EXPECT_EQ(ABBREVIATING.flag(TokenKind::Long, "ignore"), &ABBREVIATING.flags[0][2]);
}

TEST(arg_tokenizer, a_prefix_of_two_flags_names_neither) {
  for (const char* prefix : {"a", "al", "i", "ign", "ignore-"}) {
    const Flag* expected =
        std::string_view(prefix) == "ignore-" ? &ABBREVIATING.flags[0][3] : nullptr;
    EXPECT_EQ(ABBREVIATING.flag(TokenKind::Long, prefix), expected) << prefix;
  }
  // Unread, `--ign`'s neighbour stays a positional for the tool to reject.
  auto args = owned({"--ign", "beta*"});
  auto tokens = arg::tokenize_grammar(args, ABBREVIATING);
  EXPECT_EQ(tokens[1].kind, TokenKind::Positional);
}

TEST(arg_tokenizer, abbreviation_never_applies_to_a_short_flag_or_an_empty_name) {
  EXPECT_EQ(ABBREVIATING.flag(TokenKind::Short, "i"), nullptr);
  EXPECT_EQ(ABBREVIATING.flag(TokenKind::Long, ""), nullptr);
  EXPECT_EQ(ABBREVIATING.flag(TokenKind::Long, "sortx"), nullptr);
}

TEST(arg_tokenizer, the_name_lookups_read_a_resolved_prefix) {
  auto args = owned({"--alm", "--so", "time"});
  auto tokens = arg::tokenize_grammar(args, ABBREVIATING);
  EXPECT_TRUE(has_flag(tokens, ABBREVIATING, "almost-all"));
  EXPECT_TRUE(has_double_dash_flag(tokens, ABBREVIATING, "sort"));
  EXPECT_EQ(double_dash_flag_value(tokens, ABBREVIATING, "sort"),
            std::optional<std::string_view>("time"));
  EXPECT_FALSE(has_flag(tokens, ABBREVIATING, "all"));
  // An atomic flag's other name is not the name typed under a preset.
  static constexpr std::string_view C_NAMES[] = {"c", "configuration"};
  static constexpr Flag MSBUILD_TABLE[] = {
      Flag::atomic(C_NAMES).takes(ValueSpec::value())};
  static constexpr FlagTable MSBUILD_TABLES[] = {MSBUILD_TABLE};
  constexpr Grammar MSBUILD = Grammar::new_(Dialect::Msbuild, MSBUILD_TABLES);
  {
    auto args = owned({"-c", "Release"});
    auto tokens = arg::tokenize_grammar(args, MSBUILD);
    EXPECT_TRUE(has_flag(tokens, MSBUILD, "c"));
    EXPECT_FALSE(has_flag(tokens, MSBUILD, "configuration"));
  }
  // Nor under prefix matching: `-c` resolves exactly, and abbreviates nothing.
  static constexpr FlagTable ABBREVIATING_ATOMIC_TABLES[] = {MSBUILD_TABLE};
  constexpr Grammar ABBREVIATING_ATOMIC = Grammar::new_(
      [] {
        Dialect dialect = Dialect::CommonsCli;
        dialect.abbreviation = Abbreviation::UniquePrefix;
        return dialect;
      }(),
      ABBREVIATING_ATOMIC_TABLES);
  {
    auto args = owned({"-c", "Release"});
    auto tokens = arg::tokenize_grammar(args, ABBREVIATING_ATOMIC);
    EXPECT_TRUE(has_flag(tokens, ABBREVIATING_ATOMIC, "c"));
    EXPECT_FALSE(has_flag(tokens, ABBREVIATING_ATOMIC, "configuration"));
  }
  {
    auto args = owned({"--conf", "Release"});
    auto tokens = arg::tokenize_grammar(args, ABBREVIATING_ATOMIC);
    EXPECT_TRUE(has_flag(tokens, ABBREVIATING_ATOMIC, "configuration"));
    EXPECT_FALSE(has_flag(tokens, ABBREVIATING_ATOMIC, "c"));
  }
}

TEST(arg_tokenizer, the_presets_never_abbreviate) {
  for (const Dialect& dialect :
       {Dialect::Posix, Dialect::Msbuild, Dialect::CommonsCli, Dialect::GoFlag}) {
    EXPECT_EQ(dialect.abbreviation, Abbreviation::Never) << dialect.to_string_debug();
  }
  static constexpr Flag SORT_TABLE[] = {Flag::long_("sort").takes(ValueSpec::value())};
  static constexpr FlagTable SORT_TABLES[] = {SORT_TABLE};
  constexpr Grammar EXACT = Grammar::new_(Dialect::Posix, SORT_TABLES);
  EXPECT_EQ(EXACT.flag(TokenKind::Long, "sor"), nullptr);
}

// --- assert_takes_value_table ---

TEST(arg_tokenizer, assert_takes_value_table_accepts_an_exact_table) {
  static constexpr Flag GREP_TABLE[] = {Flag::long_("grep").takes(ValueSpec::value()),
                                        Flag::pair("n", "max-count").takes(ValueSpec::solo_only())};
  static constexpr FlagTable GREP_TABLES[] = {GREP_TABLE};
  constexpr Grammar G = Grammar::new_(Dialect::Posix, GREP_TABLES);
  const TakesValueRow table[] = {
      {TokenKind::Short, {"n"}, ValueSpec::solo_only()},
      {TokenKind::Long, {"grep", "max-count"}, ValueSpec::value()},
  };
  EXPECT_NO_THROW(assert_takes_value_table(G, table));
}

TEST(arg_tokenizer, assert_takes_value_table_checks_boolean_flags) {
  static constexpr Flag FLAGS[] = {Flag::pair("n", "max-count").takes(ValueSpec::solo_only()),
                                   Flag::pair("v", "verbose")};
  static constexpr FlagTable TABLES[] = {FLAGS};
  constexpr Grammar G = Grammar::new_(Dialect::Posix, TABLES);
  const TakesValueRow table[] = {
      {TokenKind::Short, {"v"}, std::nullopt},
      {TokenKind::Long, {"verbose"}, std::nullopt},
      {TokenKind::Short, {"n"}, ValueSpec::solo_only()},
      {TokenKind::Long, {"max-count"}, ValueSpec::value()},
  };
  EXPECT_NO_THROW(assert_takes_value_table(G, table));
}

TEST(arg_tokenizer, assert_takes_value_table_rejects_a_boolean_listed_as_undeclared) {
  // The table lists `-v` as a boolean flag the grammar does not declare.
  static constexpr Flag FLAGS[] = {Flag::long_("verbose")};
  static constexpr FlagTable TABLES[] = {FLAGS};
  constexpr Grammar G = Grammar::new_(Dialect::Posix, TABLES);
  const TakesValueRow table[] = {
      {TokenKind::Short, {"v"}, std::nullopt},
      {TokenKind::Long, {"verbose"}, std::nullopt},
  };
  expect_panic_containing("declared", [&] { assert_takes_value_table(G, table); });
}

TEST(arg_tokenizer, assert_takes_value_table_rejects_a_declared_flag_the_table_omits) {
  static constexpr Flag FLAGS[] = {Flag::long_("author").takes(ValueSpec::value()),
                                   Flag::long_("grep").takes(ValueSpec::value())};
  static constexpr FlagTable TABLES[] = {FLAGS};
  constexpr Grammar G = Grammar::new_(Dialect::Posix, TABLES);
  const TakesValueRow table[] = {
      {TokenKind::Long, {"grep"}, ValueSpec::value()},
  };
  expect_panic_containing("declared but not in the table",
                          [&] { assert_takes_value_table(G, table); });
}
