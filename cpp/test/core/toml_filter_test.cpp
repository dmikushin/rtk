// The `#[cfg(test)] mod tests` of src/core/toml_filter.rs, as googletest.
//
// One TEST per Rust `#[test]`, same name (camel-cased for gtest's own style,
// with the Rust spelling kept in the test's own comment), same inputs, same
// assertions. `first_filter`/`make_filters` are the Rust module's local helpers.
#include "core/toml_filter.hpp"

#include "compat/fs.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "hooks/trust.hpp"
#include "support/fixture.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace {

using rtk::core::toml_filter::CompiledFilter;
using rtk::core::toml_filter::Lossiness;
using rtk::core::toml_filter::TomlFilterRegistry;

using namespace std::string_literals;  // NOLINT(google-build-using-namespace)

// Helper: build a CompiledFilter list from inline TOML for tests.
// Never touches the lazy registry.
std::vector<CompiledFilter> make_filters(std::string_view toml) {
  rtk::Result<std::vector<CompiledFilter>> compiled =
      TomlFilterRegistry::parse_and_compile(toml, "test");
  if (compiled.is_err()) rtk::panic("test TOML should be valid: " + compiled.error().to_string());
  return std::move(compiled).value();
}

CompiledFilter first_filter(std::string_view toml) {
  std::vector<CompiledFilter> filters = make_filters(toml);
  if (filters.empty()) rtk::panic("expected at least one filter");
  return std::move(filters.front());
}

Lossiness loss_of(std::string_view toml, std::string_view input) {
  return rtk::core::toml_filter::apply_filter_with_info(first_filter(toml), input).second;
}

/// The `{:?}` the Rust test's `panic!("expected Tail, got {:?}", other)` prints.
std::string lossiness_debug(const Lossiness& l) {
  if (std::holds_alternative<Lossiness::Whole>(l.value())) return "Whole";
  return "None";
}

std::string_view builtin() { return rtk::core::toml_filter::builtin_filters_toml(); }

}  // namespace

// --------------------------------------------------------------------------
// Registry / trust gate
// --------------------------------------------------------------------------

/// The trust gate the registry puts on user and project filters, which a
/// test build's registry does not load: an untrusted file adds nothing, a
/// trusted one adds its filters, and one changed since adds nothing again.
TEST(TomlFilter, UserFiltersLoadOnlyWhileTrusted) {
  auto root = rtk::core::test_isolation::tempdir();
  rtk::core::test_isolation::with_root(root.path(), [&] {
    const rtk::Path path = root.path().join(rtk::Path("filters.toml"));
    const std::string trusted =
        "schema_version = 1\n[filters.planted]\nmatch_command = \"^planted\"\n";
    rtk::fs::write(path, trusted).expect("write filters");
    const auto loaded = [&] {
      std::vector<CompiledFilter> filters;
      TomlFilterRegistry::extend_with_trusted(filters, path);
      return filters.size();
    };

    EXPECT_EQ(loaded(), 0u) << "untrusted";
    const std::string hash =
        rtk::hooks::trust::compute_hash_bytes(std::string_view(trusted));
    rtk::hooks::trust::trust_filter_with_hash(path, hash).expect("trust the filters");
    EXPECT_EQ(loaded(), 1u) << "trusted";
    rtk::fs::write(path, trusted + "# edited\n").expect("edit filters");
    EXPECT_EQ(loaded(), 0u) << "changed since it was trusted";
    return 0;
  });
}

// --------------------------------------------------------------------------
// Matching
// --------------------------------------------------------------------------

TEST(TomlFilter, CommandMatchesFilterAgreesWithFindMatchingFilter) {
  for (std::string_view cmd : {"jj log", "jq .", "frobnicate xyz", "cd /tmp"}) {
    EXPECT_EQ(rtk::core::toml_filter::command_matches_filter(cmd),
              rtk::core::toml_filter::find_matching_filter(cmd) != nullptr)
        << cmd;
  }
}

/// #5132: the jj filter is tuned for `jj log`; its 30-line cap hid the
/// changes in diffs and file contents. Bare `jj` runs whatever
/// `ui.default-command` names, and `jj log-file` can be an alias, so both
/// stay unfiltered. `jj log` takes paths as well as flags, and the hook
/// matches the command with its blanks as typed.
TEST(TomlFilter, JjFilterCoversLogOnly) {
  for (std::string_view cmd : {
           "jj\tlog",
           "jj  log",
           "jj log",
           "jj log\t-n 5",
           "jj log -r @",
           "jj log a.py",
           "jj log src/patch.rs",
           "jj log my-stat-file.txt",
       }) {
    const CompiledFilter* found = rtk::core::toml_filter::find_matching_filter(cmd);
    ASSERT_NE(found, nullptr) << cmd;
    EXPECT_EQ(found->name, "jj") << cmd;
    EXPECT_TRUE(rtk::core::toml_filter::command_matches_filter(cmd)) << cmd;
  }
  for (std::string_view cmd : {
           "jj",
           "jj diff",
           "jj file show a.py",
           "jj log-file",
           "jj logs",
           "jj show",
           "jj log -p",
           "jj log -p -r 'all()'",
           "jj log -r @ -p",
           "jj log --patch",
           "jj log -s",
           "jj log -s -r 'all()'",
           "jj log --stat -r 'all()'",
           "jj log --summary -r 'all()'",
           "jj log --git -r @",
           "jj log --color-words",
           "jj log --name-only",
           "jj log --types",
           "jj log --tool meld",
           "jj log --tool=vimdiff",
       }) {
    EXPECT_EQ(rtk::core::toml_filter::find_matching_filter(cmd), nullptr) << cmd;
    EXPECT_FALSE(rtk::core::toml_filter::command_matches_filter(cmd)) << cmd;
  }
}

TEST(TomlFilter, ExcludeCommandSkipsMatchingFilterAndAllowsFallback) {
  const std::string toml = R"toml(
schema_version = 1

[filters.a_narrow]
match_command = "^tool\\s+log(\\s.*)?$"
exclude_command = "\\s(?:-p|--stat)(?:\\s|$)"
max_lines = 5

[filters.b_fallback]
match_command = "^tool\\s+log\\s+--stat(?:\\s|$)"
max_lines = 50
)toml";
  const std::vector<CompiledFilter> filters = make_filters(toml);
  const CompiledFilter* narrow = rtk::core::toml_filter::find_filter_in("tool log -n 10", filters);
  ASSERT_NE(narrow, nullptr);
  EXPECT_EQ(narrow->name, "a_narrow");
  EXPECT_EQ(rtk::core::toml_filter::find_filter_in("tool log -p", filters), nullptr);
  const CompiledFilter* fallback =
      rtk::core::toml_filter::find_filter_in("tool log --stat", filters);
  ASSERT_NE(fallback, nullptr);
  EXPECT_EQ(fallback->name, "b_fallback");
}

TEST(TomlFilter, InvalidExcludeCommandRegexIsRejected) {
  const std::string toml = R"toml(
schema_version = 1

[filters.bad]
match_command = "^tool\\b"
exclude_command = "[unclosed"
)toml";
  EXPECT_TRUE(make_filters(toml).empty());
}

TEST(TomlFilter, TestMatchPatternsInHonorsSchemaVersion) {
  const std::string v1 = "schema_version = 1\n[filters.a]\nmatch_command = \"^aaa\"\n";
  EXPECT_EQ(rtk::core::toml_filter::detail::match_patterns_in(v1),
            (std::vector<std::string>{"^aaa"}));

  const std::string v2 = "schema_version = 2\n[filters.a]\nmatch_command = \"^aaa\"\n";
  EXPECT_TRUE(rtk::core::toml_filter::detail::match_patterns_in(v2).empty());

  EXPECT_TRUE(rtk::core::toml_filter::detail::match_patterns_in("not valid toml {{{").empty());
}

TEST(TomlFilter, TestFilterParseError) {
  EXPECT_FALSE(rtk::core::toml_filter::filter_parse_error(
                   "schema_version = 1\n[filters.a]\nmatch_command = \"^a\"\n")
                   .has_value());
  EXPECT_TRUE(rtk::core::toml_filter::filter_parse_error("[filters.a]\nmatch_command = \"^a\"\n")
                  .has_value());
  EXPECT_TRUE(rtk::core::toml_filter::filter_parse_error("this is { not toml").has_value());
}

TEST(TomlFilter, TestTomlParseToleratesUtf8Bom) {
  // Hand-edited filter files on Windows often carry a BOM. The toml
  // crate tolerates it natively — this pin is why the TOML file-read
  // sites (config.rs, toml_filter.rs) deliberately skip
  // strip_leading_bom; if a crate upgrade regresses this, add it there.
  const std::string bom = "\u{feff}schema_version = 1\n[filters.a]\nmatch_command = \"^a\"\n";
  EXPECT_FALSE(rtk::core::toml_filter::filter_parse_error(bom).has_value());
  EXPECT_EQ(rtk::core::toml_filter::detail::match_patterns_in(bom),
            (std::vector<std::string>{"^a"}));
}

TEST(TomlFilter, TestIsRtkReservedCommand) {
  EXPECT_TRUE(rtk::core::toml_filter::is_rtk_reserved_command("git"));
  EXPECT_TRUE(rtk::core::toml_filter::is_rtk_reserved_command("cargo"));
  EXPECT_TRUE(rtk::core::toml_filter::is_rtk_reserved_command("json"));
  EXPECT_TRUE(rtk::core::toml_filter::is_rtk_reserved_command("rewrite"));
  EXPECT_FALSE(rtk::core::toml_filter::is_rtk_reserved_command("jj"));
  EXPECT_FALSE(rtk::core::toml_filter::is_rtk_reserved_command("jq"));
  EXPECT_FALSE(rtk::core::toml_filter::is_rtk_reserved_command("just"));
  EXPECT_FALSE(rtk::core::toml_filter::is_rtk_reserved_command("frobnicate"));
}

// --------------------------------------------------------------------------
// Lossiness
// --------------------------------------------------------------------------

TEST(TomlFilter, TestLossTailConfiguredUnfiredMaxFiresIsWhole) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\ntail_lines = 100\nmax_lines = "
      "2\n";
  const auto [out, loss] =
      rtk::core::toml_filter::apply_filter_with_info(first_filter(toml), "a\nb\nc\nd\ne");
  EXPECT_TRUE(rtk::str::contains(out, "lines truncated"));
  EXPECT_FALSE(loss == Lossiness(Lossiness::None{}));
}

TEST(TomlFilter, TestLossHeadLinesIsTail) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\nhead_lines = 2\n";
  const auto [out, loss] =
      rtk::core::toml_filter::apply_filter_with_info(first_filter(toml), "a\nb\nc\nd\ne");
  EXPECT_TRUE(rtk::str::starts_with(out, "a\nb\n"));
  const auto* tail = std::get_if<Lossiness::Tail>(&loss.value());
  ASSERT_NE(tail, nullptr) << "expected Tail, got " << lossiness_debug(loss);
  EXPECT_EQ(tail->tail_offset, 3u);
  std::vector<std::string_view> recovered;
  const std::vector<std::string_view> payload_lines = rtk::str::lines(tail->tee_payload);
  for (size_t i = tail->tail_offset - 1; i < payload_lines.size(); ++i) {
    recovered.push_back(payload_lines[i]);
  }
  EXPECT_EQ(recovered, (std::vector<std::string_view>{"c", "d", "e"}));
}

TEST(TomlFilter, TestLossMaxLinesIsTail) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\nmax_lines = 2\n";
  const Lossiness loss = loss_of(toml, "a\nb\nc\nd\ne");
  const auto* tail = std::get_if<Lossiness::Tail>(&loss.value());
  ASSERT_NE(tail, nullptr) << "expected Tail, got " << lossiness_debug(loss);
  EXPECT_EQ(tail->tail_offset, 3u);
  std::vector<std::string_view> recovered;
  const std::vector<std::string_view> payload_lines = rtk::str::lines(tail->tee_payload);
  for (size_t i = tail->tail_offset - 1; i < payload_lines.size(); ++i) {
    recovered.push_back(payload_lines[i]);
  }
  EXPECT_EQ(recovered, (std::vector<std::string_view>{"c", "d", "e"}));
}

TEST(TomlFilter, TestLossTailLinesIsWhole) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\ntail_lines = 2\n";
  EXPECT_TRUE(loss_of(toml, "a\nb\nc\nd\ne") == Lossiness(Lossiness::Whole{}));
}

TEST(TomlFilter, TestLossHeadThenMaxIsWhole) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\nhead_lines = 2\nmax_lines = "
      "2\n";
  EXPECT_TRUE(loss_of(toml, "a\nb\nc\nd\ne") == Lossiness(Lossiness::Whole{}));
}

TEST(TomlFilter, TestLossHeadPlusTailIsWhole) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\nhead_lines = 1\ntail_lines = "
      "1\n";
  EXPECT_TRUE(loss_of(toml, "a\nb\nc\nd\ne") == Lossiness(Lossiness::Whole{}));
}

TEST(TomlFilter, TestLossTruncateLinesAtIsWhole) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\ntruncate_lines_at = 3\n";
  EXPECT_TRUE(loss_of(toml, "abcdefgh\nshort") == Lossiness(Lossiness::Whole{}));
}

TEST(TomlFilter, TestLossMatchOutputIsWhole) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\n[[filters.f.match_output]]\n"
      "pattern = \"ok\"\nmessage = \"all good\"\n";
  const auto [out, loss] = rtk::core::toml_filter::apply_filter_with_info(first_filter(toml),
                                                                          "everything ok here\nmore");
  EXPECT_EQ(out, "all good");
  EXPECT_TRUE(loss == Lossiness(Lossiness::Whole{}));
}

TEST(TomlFilter, TestLossStripOnlyIsNone) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\nstrip_lines_matching = "
      "[\"^noise\"]\n";
  const auto [out, loss] =
      rtk::core::toml_filter::apply_filter_with_info(first_filter(toml), "keep\nnoise line\nkeep2");
  EXPECT_EQ(out, "keep\nkeep2");
  EXPECT_TRUE(loss == Lossiness(Lossiness::None{}));
}

TEST(TomlFilter, TestLossOnEmptyIsNone) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\nstrip_lines_matching = "
      "[\".\"]\non_empty = \"nothing\"\n";
  const auto [out, loss] =
      rtk::core::toml_filter::apply_filter_with_info(first_filter(toml), "a\nb\nc");
  EXPECT_EQ(out, "nothing");
  EXPECT_TRUE(loss == Lossiness(Lossiness::None{}));
}

TEST(TomlFilter, TestLossNoTruncationIsNone) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\nhead_lines = 10\n";
  EXPECT_TRUE(loss_of(toml, "a\nb\nc") == Lossiness(Lossiness::None{}));
}

TEST(TomlFilter, TestApplyFilterWrapperMatchesWithInfo) {
  const std::string toml =
      "schema_version = 1\n[filters.f]\nmatch_command = \"^cmd\"\nhead_lines = 2\n";
  const CompiledFilter f = first_filter(toml);
  const std::string input = "a\nb\nc\nd";
  EXPECT_EQ(rtk::core::toml_filter::apply_filter(f, input),
            rtk::core::toml_filter::apply_filter_with_info(f, input).first);
}

// --------------------------------------------------------------------------
// Pipeline primitives
// --------------------------------------------------------------------------

TEST(TomlFilter, TestStripAnsiRemovesCodes) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
strip_ansi = true
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "\x1b[31mError\x1b[0m\nnormal");
  EXPECT_EQ(out, "Error\nnormal");
}

TEST(TomlFilter, TestStripLinesMatchingBasic) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
strip_lines_matching = ["^noise", "^verbose"]
)toml");
  const std::string input = "noise line\nkeep this\nverbose stuff\nalso keep";
  const std::string out = rtk::core::toml_filter::apply_filter(f, input);
  EXPECT_EQ(out, "keep this\nalso keep");
}

TEST(TomlFilter, TestKeepLinesMatchingBasic) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
keep_lines_matching = ["^PASS", "^FAIL"]
)toml");
  const std::string input = "PASS test_a\nsome noise\nFAIL test_b\nmore noise";
  const std::string out = rtk::core::toml_filter::apply_filter(f, input);
  EXPECT_EQ(out, "PASS test_a\nFAIL test_b");
}

TEST(TomlFilter, TestTruncateLinesAtUnicodeSafe) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
truncate_lines_at = 5
)toml");
  // utils::truncate(s, 5) takes 2 chars + "..." when len > 5
  // "hello" = 5 chars exactly, stays unchanged
  // "日本語xyz" = 6 chars, truncated to "日本..." (take 2 + "...")
  const std::string out = rtk::core::toml_filter::apply_filter(f, "hello\n日本語xyz");
  EXPECT_EQ(out, "hello\n日本...");
}

TEST(TomlFilter, TestHeadLines) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
head_lines = 2
)toml");
  const std::string input = "a\nb\nc\nd\ne";
  const std::string out = rtk::core::toml_filter::apply_filter(f, input);
  EXPECT_TRUE(rtk::str::starts_with(out, "a\nb\n"));
  EXPECT_TRUE(rtk::str::contains(out, "3 lines omitted"));
}

TEST(TomlFilter, TestTailLines) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
tail_lines = 2
)toml");
  const std::string input = "a\nb\nc\nd\ne";
  const std::string out = rtk::core::toml_filter::apply_filter(f, input);
  EXPECT_TRUE(rtk::str::contains(out, "3 lines omitted"));
  EXPECT_TRUE(rtk::str::ends_with(out, "d\ne"));
}

TEST(TomlFilter, TestHeadAndTailCombined) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
head_lines = 2
tail_lines = 2
)toml");
  const std::string input = "a\nb\nc\nd\ne\nf";
  const std::string out = rtk::core::toml_filter::apply_filter(f, input);
  EXPECT_TRUE(rtk::str::starts_with(out, "a\nb\n"));
  EXPECT_TRUE(rtk::str::contains(out, "2 lines omitted"));
  EXPECT_TRUE(rtk::str::ends_with(out, "e\nf"));
}

TEST(TomlFilter, TestMaxLinesCountsOmitMessage) {
  // max_lines applied AFTER head — the "omitted" message counts as a line
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
max_lines = 3
)toml");
  const std::string input = "a\nb\nc\nd\ne";
  const std::string out = rtk::core::toml_filter::apply_filter(f, input);
  const size_t line_count = rtk::str::lines(out).size();
  // 3 content lines + 1 truncated message = 4 lines output
  EXPECT_EQ(line_count, 4u);
  EXPECT_TRUE(rtk::str::contains(out, "lines truncated"));
}

TEST(TomlFilter, TestOnEmptyWhenAllFiltered) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
strip_lines_matching = [".*"]
on_empty = "nothing left"
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "line1\nline2");
  EXPECT_EQ(out, "nothing left");
}

TEST(TomlFilter, TestOnEmptyNotTriggeredWhenOutputRemains) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
keep_lines_matching = ["keep"]
on_empty = "nothing left"
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "keep this\nnoise");
  EXPECT_EQ(out, "keep this");
}

TEST(TomlFilter, TestFullPipelineOrder) {
  // Verify all 8 stages fire in order on a single input
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
strip_ansi = true
strip_lines_matching = ["^noise"]
truncate_lines_at = 10
head_lines = 3
max_lines = 4
on_empty = "empty"
)toml");
  const std::string input =
      "\x1b[31mred line\x1b[0m\nnoise skip\nkeep one\nkeep two\nkeep three\nkeep four";
  const std::string out = rtk::core::toml_filter::apply_filter(f, input);
  // After strip_ansi: "red line", strip noise: removed, head 3 from remaining 4 lines
  EXPECT_TRUE(rtk::str::contains(out, "red line"));
  EXPECT_FALSE(rtk::str::contains(out, "noise skip"));
  EXPECT_TRUE(rtk::str::contains(out, "lines omitted") || rtk::str::contains(out, "lines truncated"));
}

// --------------------------------------------------------------------------
// Validation
// --------------------------------------------------------------------------

TEST(TomlFilter, TestMutualExclusionStripKeepErrors) {
  const std::vector<CompiledFilter> result = make_filters(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
strip_lines_matching = ["a"]
keep_lines_matching = ["b"]
)toml");
  // The filter should be skipped (warning emitted), resulting in empty list
  EXPECT_TRUE(result.empty());
}

TEST(TomlFilter, TestInvalidRegexReturnsErr) {
  const std::vector<CompiledFilter> result = make_filters(R"toml(
schema_version = 1
[filters.f]
match_command = "["
)toml");
  EXPECT_TRUE(result.empty());
}

TEST(TomlFilter, TestSchemaVersionMismatchErrors) {
  const rtk::Result<std::vector<CompiledFilter>> result = TomlFilterRegistry::parse_and_compile(
      R"toml(schema_version = 99
[filters.f]
match_command = "^cmd"
)toml",
      "test");
  EXPECT_TRUE(result.is_err());
}

TEST(TomlFilter, TestUnknownFieldTypoErrors) {
  // deny_unknown_fields should catch this
  const rtk::Result<std::vector<CompiledFilter>> result = TomlFilterRegistry::parse_and_compile(
      R"toml(schema_version = 1
[filters.f]
match_command = "^cmd"
strip_ansi_typo = true
)toml",
      "test");
  EXPECT_TRUE(result.is_err());
}

TEST(TomlFilter, TestEmptyFilterPassthrough) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
)toml");
  const std::string input = "line1\nline2\nline3";
  const std::string out = rtk::core::toml_filter::apply_filter(f, input);
  EXPECT_EQ(out, input);
}

// --------------------------------------------------------------------------
// Registry / find
// --------------------------------------------------------------------------

TEST(TomlFilter, TestBuiltinFiltersCompile) {
  // Compile-time safety: panics if any src/filters/*.toml is broken
  const rtk::Result<std::vector<CompiledFilter>> result = TomlFilterRegistry::parse_and_compile(builtin(), "builtin");
  ASSERT_TRUE(result.is_ok()) << result.error().to_string();
  EXPECT_FALSE(result.value().empty());
}

TEST(TomlFilter, TestFindFilterMatchesTerraform) {
  const std::vector<CompiledFilter> filters = make_filters(R"toml(
schema_version = 1
[filters.terraform-plan]
match_command = "^terraform\\s+plan"
strip_ansi = true
)toml");
  const CompiledFilter* found =
      rtk::core::toml_filter::find_filter_in("terraform plan -out=tfplan", filters);
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->name, "terraform-plan");
}

TEST(TomlFilter, TestFindFilterNoMatchReturnsNone) {
  const std::vector<CompiledFilter> filters = make_filters(R"toml(
schema_version = 1
[filters.f]
match_command = "^terraform"
)toml");
  const CompiledFilter* found = rtk::core::toml_filter::find_filter_in("kubectl get pods", filters);
  EXPECT_EQ(found, nullptr);
}

TEST(TomlFilter, TestProjectFiltersPriorityOverBuiltin) {
  // Project filter has same name but different max_lines — project wins
  std::vector<CompiledFilter> project = make_filters(R"toml(
schema_version = 1
[filters.make]
match_command = "^make\\b"
max_lines = 999
)toml");
  std::vector<CompiledFilter> builtin_filters = make_filters(builtin());

  // Simulate the registry: project first
  std::vector<CompiledFilter> all = std::move(project);
  all.insert(all.end(), std::make_move_iterator(builtin_filters.begin()),
             std::make_move_iterator(builtin_filters.end()));

  const CompiledFilter* found = rtk::core::toml_filter::find_filter_in("make all", all);
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->name, "make");
  // The first (project) match has max_lines=999
  EXPECT_EQ(found->max_lines, std::optional<size_t>{999});
}

// --------------------------------------------------------------------------
// Token savings
// --------------------------------------------------------------------------

TEST(TomlFilter, TestTerraformSavingsAbove60pct) {
  const std::vector<CompiledFilter> filters = make_filters(builtin());
  const CompiledFilter* filter = rtk::core::toml_filter::find_filter_in("terraform plan", filters);
  ASSERT_NE(filter, nullptr) << "terraform-plan built-in";

  // Inline fixture: realistic terraform plan with many Refreshing state lines (noise).
  // Real infra refreshes 30+ resources; the plan section is small.
  // All Refreshing/lock/blank/unchanged lines are stripped -> >60% savings.
  const std::string input =
      "Acquiring state lock. This may take a few moments...\n"
      "Refreshing state... [id=vpc-0a1b2c3d]\n"
      "Refreshing state... [id=subnet-11111111]\n"
      "Refreshing state... [id=subnet-22222222]\n"
      "Refreshing state... [id=subnet-33333333]\n"
      "Refreshing state... [id=subnet-44444444]\n"
      "Refreshing state... [id=igw-aabbccdd]\n"
      "Refreshing state... [id=rtb-aabbccdd]\n"
      "Refreshing state... [id=rtb-11223344]\n"
      "Refreshing state... [id=sg-00112233]\n"
      "Refreshing state... [id=sg-44556677]\n"
      "Refreshing state... [id=sg-88990011]\n"
      "Refreshing state... [id=nacl-00aabbcc]\n"
      "Refreshing state... [id=acm-arn:us-east-1:cert/abc]\n"
      "Refreshing state... [id=Z1234567890ABC]\n"
      "Refreshing state... [id=alb-arn:my-alb]\n"
      "Refreshing state... [id=tg-arn:my-tg]\n"
      "Refreshing state... [id=db-ABCDEFGHIJKLMNO]\n"
      "Refreshing state... [id=rds-cluster:my-aurora]\n"
      "Refreshing state... [id=elasticache:my-cluster]\n"
      "Refreshing state... [id=lambda:my-api-function]\n"
      "Refreshing state... [id=lambda:my-worker]\n"
      "Refreshing state... [id=iam-role:my-lambda-role]\n"
      "Refreshing state... [id=iam-role:my-ecs-role]\n"
      "Refreshing state... [id=s3:::my-app-assets]\n"
      "Refreshing state... [id=s3:::my-app-logs]\n"
      "Refreshing state... [id=cloudfront:ABCDEFGHIJK]\n"
      "Refreshing state... [id=ssm:/my/app/db-url]\n"
      "Refreshing state... [id=ssm:/my/app/api-key]\n"
      "Refreshing state... [id=secretsmanager:my-secret]\n"
      "Releasing state lock. This may take a few moments...\n"
      "\n"
      "Terraform will perform the following actions:\n"
      "\n"
      "  # aws_instance.web will be created\n"
      "  + resource \"aws_instance\" \"web\" {\n"
      "      + ami           = \"ami-0c55b159cbfafe1f0\"\n"
      "      + instance_type = \"t3.micro\"\n"
      "    }\n"
      "\n"
      "Plan: 1 to add, 0 to change, 0 to destroy.\n";
  const std::string out = rtk::core::toml_filter::apply_filter(*filter, input);
  const size_t input_words = rtk::str::split_whitespace(input).size();
  const size_t out_words = rtk::str::split_whitespace(out).size();
  const double savings = 100.0 - (static_cast<double>(out_words) /
                                      static_cast<double>(input_words) * 100.0);
  EXPECT_GE(savings, 60.0) << "terraform-plan filter: expected >=60% savings, got "
                           << savings << "% (in=" << input_words << " out=" << out_words << ")";
}

TEST(TomlFilter, TestMakeSavingsAbove60pct) {
  const std::vector<CompiledFilter> filters = make_filters(builtin());
  const CompiledFilter* filter = rtk::core::toml_filter::find_filter_in("make all", filters);
  ASSERT_NE(filter, nullptr) << "make built-in";

  const std::string input = R"toml(make[1]: Entering directory '/home/user/project'
make[2]: Entering directory '/home/user/project/src'
gcc -O2 -Wall -c foo.c -o foo.o

make[2]: Nothing to be done for 'install'.
make[3]: Entering directory '/home/user/project/src/lib'
ar rcs libfoo.a foo.o bar.o baz.o
make[3]: Leaving directory '/home/user/project/src/lib'
make[2]: Leaving directory '/home/user/project/src'

make[1]: Leaving directory '/home/user/project'
gcc -O2 -Wall -c bar.c -o bar.o

gcc -O2 -Wall -c baz.c -o baz.o

make[1]: Entering directory '/home/user/project/test'
make[2]: Entering directory '/home/user/project/test/unit'
./run_tests --verbose
make[2]: Nothing to be done for 'check'.
make[2]: Leaving directory '/home/user/project/test/unit'
make[1]: Leaving directory '/home/user/project/test'

ld -o myapp foo.o bar.o baz.o -lfoo

make[1]: Entering directory '/home/user/project/docs'
doxygen Doxyfile
make[1]: Leaving directory '/home/user/project/docs'
)toml";
  const std::string out = rtk::core::toml_filter::apply_filter(*filter, input);
  const size_t input_words = rtk::str::split_whitespace(input).size();
  const size_t out_words = rtk::str::split_whitespace(out).size();
  const double savings = 100.0 - (static_cast<double>(out_words) /
                                      static_cast<double>(input_words) * 100.0);
  EXPECT_GE(savings, 60.0) << "make filter: expected >=60% savings, got "
                           << savings << "% (in=" << input_words << " out=" << out_words << ")";
}

TEST(TomlFilter, TestMakeKeepsTheErrorAtTheEndOfALongBuild) {
  const std::vector<CompiledFilter> filters = make_filters(builtin());
  const CompiledFilter* filter = rtk::core::toml_filter::find_filter_in("make", filters);
  ASSERT_NE(filter, nullptr) << "make built-in";
  // Last 120 lines of a failing Buildroot build: kernel module install, then a compile error.
  // Captured with stdout and stderr merged; in `rtk make` the error lines arrive on stderr.
  const std::string input = rtk::test::fixture("tests/fixtures/make_buildroot_fail_compile_raw.txt");

  const std::string out = rtk::core::toml_filter::apply_filter(*filter, input);

  EXPECT_TRUE(rtk::str::starts_with(out, "... (")) << "the cut must be marked: " << out;
  EXPECT_TRUE(rtk::str::contains(out, "rtk-fail-compile.c:7:9: error: ‘count’ undeclared"));
  EXPECT_TRUE(rtk::str::ends_with(out, "make: *** [Makefile:23: _all] Error 2"));
  EXPECT_FALSE(rtk::str::contains(out, "l2tp_ip.ko.xz")) << "the head of the build is dropped";
}

TEST(TomlFilter, TestMakeKeepsTheFailureSummaryARecipePrintsOnStdout) {
  const std::vector<CompiledFilter> filters = make_filters(builtin());
  const CompiledFilter* filter = rtk::core::toml_filter::find_filter_in("make test", filters);
  ASSERT_NE(filter, nullptr) << "make built-in";
  // Stdout of a failing `make test` running `pytest -v`: 122 lines, 9 of them blank.
  const std::string input = rtk::test::fixture("tests/fixtures/make_pytest_fail_stdout_raw.txt");

  const std::string out = rtk::core::toml_filter::apply_filter(*filter, input);

  EXPECT_TRUE(rtk::str::starts_with(out, "... (63 lines omitted)\n"))
      << "the last 50 lines are kept and the cut is marked: " << out;
  EXPECT_EQ(rtk::str::lines(out).size(), 51u) << "50 kept lines plus the marker";
  EXPECT_TRUE(rtk::str::contains(out, "FAILED test_fail.py::test_lookup - KeyError: 'missing'"));
  EXPECT_TRUE(rtk::str::contains(out, "FAILED test_fail.py::test_math - assert 45 == 46"));
  EXPECT_TRUE(rtk::str::contains(out, "2 failed, 80 passed"));
  EXPECT_FALSE(rtk::str::contains(out, "python3 -m pytest")) << "the head of the run is dropped";
}

TEST(TomlFilter, TestSpringBootMatchCommandRequiresSpringNamedJar) {
  const std::vector<CompiledFilter> filters = make_filters(builtin());
  const CompiledFilter* spring_boot = nullptr;
  for (const CompiledFilter& f : filters) {
    if (f.name == "spring-boot") {
      spring_boot = &f;
      break;
    }
  }
  ASSERT_NE(spring_boot, nullptr) << "spring-boot filter must exist";

  EXPECT_FALSE(spring_boot->match_regex.is_match("java -jar build/libs/my-other-tool.jar"))
      << "a non-Spring jar must not activate the spring-boot filter";

  const CompiledFilter* spring_jar =
      rtk::core::toml_filter::find_filter_in("java -jar build/libs/my-spring-app.jar", filters);
  ASSERT_NE(spring_jar, nullptr) << "a jar with 'spring' in its filename must still match";
  EXPECT_EQ(spring_jar->name, "spring-boot");

  const CompiledFilter* mvn_run =
      rtk::core::toml_filter::find_filter_in("mvn spring-boot:run", filters);
  ASSERT_NE(mvn_run, nullptr) << "mvn spring-boot:run must still match";
  EXPECT_EQ(mvn_run->name, "spring-boot");

  const CompiledFilter* capitalized =
      rtk::core::toml_filter::find_filter_in("java -jar build/libs/MySpringApp.jar", filters);
  ASSERT_NE(capitalized, nullptr)
      << "a jar with 'Spring' capitalized in its filename must still match";
  EXPECT_EQ(capitalized->name, "spring-boot");

  EXPECT_FALSE(
      spring_boot->match_regex.is_match("java -jar /opt/spring-cache/other-tool.jar"))
      << "'spring' appearing only in a directory segment (not the jar filename itself) must not "
         "activate the spring-boot filter";

  // Windows paths: '\' must be treated as a path separator too, not swallowed
  // into the filename-only match (the exact bug this guard exists to catch).
  EXPECT_FALSE(spring_boot->match_regex.is_match(R"(java -jar C:\spring-cache\other.jar)"))
      << "'spring' appearing only in a Windows directory segment must not activate the "
         "spring-boot filter";
  EXPECT_FALSE(spring_boot->match_regex.is_match(
      R"(java -jar C:\dev\spring-workspace\build\other-tool.jar)"))
      << "'spring' appearing only in a nested Windows directory segment must not activate the "
         "spring-boot filter";
  EXPECT_TRUE(spring_boot->match_regex.is_match(R"(java -jar C:\dev\my-spring-app.jar)"))
      << "a Windows-path jar with 'spring' in its own filename must still match";

  // argv reaches this regex as one space-joined string, so a path containing spaces
  // is indistinguishable from a following argument. Widening the prefix across
  // whitespace would let a later 'spring'-named jar argument re-trigger the filter,
  // so jars under such a path stay on full passthrough instead.
  EXPECT_FALSE(spring_boot->match_regex.is_match(
      R"(java -jar C:\Program Files\app\my-spring-app.jar)"))
      << "a jar under a path containing spaces is deliberately left to full passthrough";
}

TEST(TomlFilter, TestLiquibaseMatchCommandIgnoresPathSubstring) {
  const std::vector<CompiledFilter> filters = make_filters(builtin());
  const CompiledFilter* liquibase = nullptr;
  for (const CompiledFilter& f : filters) {
    if (f.name == "liquibase") {
      liquibase = &f;
      break;
    }
  }
  ASSERT_NE(liquibase, nullptr) << "liquibase filter must exist";

  EXPECT_FALSE(liquibase->match_regex.is_match("rm -rf /opt/liquibase"))
      << "'liquibase' appearing only as a path argument must not activate the liquibase filter";

  const CompiledFilter* bare = rtk::core::toml_filter::find_filter_in("liquibase status", filters);
  ASSERT_NE(bare, nullptr) << "bare liquibase invocation must still match";
  EXPECT_EQ(bare->name, "liquibase");

  // Production callers (run_fallback in src/main.rs, strip_absolute_path in
  // src/discover/registry.rs) always basename argv[0] before this regex runs,
  // so a raw path-qualified string must NOT match on its own — the regex has
  // no path-prefix branch to fall back on.
  EXPECT_FALSE(liquibase->match_regex.is_match("/usr/local/bin/liquibase update"))
      << "a raw path-qualified invocation must not match — callers basename argv[0] before "
         "matching";

  for (std::string_view wrapped : {
           "timeout 5 /usr/bin/liquibase update",
           "nohup /opt/tools/liquibase update",
       }) {
    EXPECT_FALSE(liquibase->match_regex.is_match(wrapped))
        << "a wrapper command must not activate the liquibase filter: " << wrapped;
  }
}

TEST(TomlFilter, TestSshMatchCommandExcludesSshDashUtilities) {
  const std::vector<CompiledFilter> filters = make_filters(builtin());
  const CompiledFilter* ssh = nullptr;
  for (const CompiledFilter& f : filters) {
    if (f.name == "ssh") {
      ssh = &f;
      break;
    }
  }
  ASSERT_NE(ssh, nullptr) << "ssh filter must exist";

  EXPECT_FALSE(ssh->match_regex.is_match("ssh-keygen -t ed25519"))
      << "ssh-keygen must not activate the plain ssh connection filter";
  EXPECT_FALSE(ssh->match_regex.is_match("ssh-add id_ed25519"))
      << "ssh-add must not activate the plain ssh connection filter";

  const CompiledFilter* plain = rtk::core::toml_filter::find_filter_in("ssh user@host", filters);
  ASSERT_NE(plain, nullptr) << "plain ssh invocation must still match";
  EXPECT_EQ(plain->name, "ssh");

  const CompiledFilter* bare = rtk::core::toml_filter::find_filter_in("ssh", filters);
  ASSERT_NE(bare, nullptr) << "bare ssh with no args must still match";
  EXPECT_EQ(bare->name, "ssh");
}

// --------------------------------------------------------------------------
// Edge cases
// --------------------------------------------------------------------------

TEST(TomlFilter, TestEmptyInput) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
strip_lines_matching = [".*"]
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "");
  EXPECT_EQ(out, "");
}

TEST(TomlFilter, TestUnicodePreserved) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
strip_lines_matching = ["^noise"]
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "日本語テスト\nnoise\n中文内容");
  EXPECT_EQ(out, "日本語テスト\n中文内容");
}

// --------------------------------------------------------------------------
// match_output tests (PR1)
// --------------------------------------------------------------------------

TEST(TomlFilter, TestMatchOutputBasicShortCircuit) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
match_output = [
  { pattern = "Switched to branch", message = "ok" },
]
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "Switched to branch 'main'");
  EXPECT_EQ(out, "ok");
}

TEST(TomlFilter, TestMatchOutputSecondRuleMatches) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
match_output = [
  { pattern = "Switched to branch", message = "switched" },
  { pattern = "Already on", message = "already" },
]
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "Already on 'main'");
  EXPECT_EQ(out, "already");
}

TEST(TomlFilter, TestMatchOutputNoMatchPipelineContinues) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
match_output = [
  { pattern = "Switched to branch", message = "ok" },
]
strip_lines_matching = ["^noise"]
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "noise\nkeep this");
  // No match_output match, pipeline continues and strips noise
  EXPECT_EQ(out, "keep this");
}

TEST(TomlFilter, TestMatchOutputStripAnsiBeforeMatch) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
strip_ansi = true
match_output = [
  { pattern = "Switched to branch", message = "ok" },
]
)toml");
  // ANSI stripped before match_output check (stage 1 before stage 3)
  const std::string out =
      rtk::core::toml_filter::apply_filter(f, "\x1b[32mSwitched to branch\x1b[0m 'main'");
  EXPECT_EQ(out, "ok");
}

TEST(TomlFilter, TestMatchOutputNoMatchThenOnEmpty) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
match_output = [
  { pattern = "Switched", message = "ok" },
]
strip_lines_matching = [".*"]
on_empty = "nothing"
)toml");
  // No match_output match; pipeline strips all lines; on_empty fires
  const std::string out = rtk::core::toml_filter::apply_filter(f, "foo bar baz");
  EXPECT_EQ(out, "nothing");
}

TEST(TomlFilter, TestMatchOutputInvalidRegexRejected) {
  const std::vector<CompiledFilter> result = make_filters(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
match_output = [
  { pattern = "[invalid", message = "ok" },
]
)toml");
  EXPECT_TRUE(result.empty());
}

// --------------------------------------------------------------------------
// match_output unless tests (PR3)
// --------------------------------------------------------------------------

TEST(TomlFilter, TestMatchOutputUnlessBlocksShortCircuitWhenErrorsPresent) {
  // "total size is" matches, but "error" also matches — unless fires, rule is skipped.
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^rsync"
match_output = [
  { pattern = "total size is", message = "ok (synced)", unless = "error|failed" },
]
)toml");
  const std::string input = "rsync: [sender] error\ntotal size is 1000  speedup is 3.33\n";
  const std::string out = rtk::core::toml_filter::apply_filter(f, input);
  // Should NOT return "ok (synced)" because "error" matches the unless pattern
  EXPECT_NE(rtk::str::trim(out), "ok (synced)")
      << "unless should have blocked short-circuit when errors are present";
  // The raw lines should pass through (no further strip rules in this filter)
  EXPECT_TRUE(rtk::str::contains(out, "error"));
}

TEST(TomlFilter, TestMatchOutputUnlessAllowsShortCircuitWhenNoErrors) {
  // "total size is" matches and "error" does NOT appear — unless does not fire, rule wins.
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^rsync"
match_output = [
  { pattern = "total size is", message = "ok (synced)", unless = "error|failed" },
]
)toml");
  const std::string input = "file.txt\ntotal size is 98765  speedup is 77.31\n";
  const std::string out = rtk::core::toml_filter::apply_filter(f, input);
  EXPECT_EQ(std::string(rtk::str::trim(out)), "ok (synced)");
}

TEST(TomlFilter, TestMatchOutputUnlessFallsThroughToNextRule) {
  // First rule blocked by unless; second rule (no unless) should match.
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
match_output = [
  { pattern = "success", message = "ok", unless = "error" },
  { pattern = "success", message = "ok with warnings" },
]
)toml");
  const std::string input = "success\nerror: something went wrong\n";
  const std::string out = rtk::core::toml_filter::apply_filter(f, input);
  // First rule skipped (unless matched), second rule (no unless) fires
  EXPECT_EQ(std::string(rtk::str::trim(out)), "ok with warnings");
}

TEST(TomlFilter, TestMatchOutputUnlessNoFieldBehavesLikeBefore) {
  // When unless is absent, behaviour is identical to original (no regression).
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
match_output = [
  { pattern = "Build complete", message = "ok (build complete)" },
]
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "Build complete!\n");
  EXPECT_EQ(std::string(rtk::str::trim(out)), "ok (build complete)");
}

TEST(TomlFilter, TestMatchOutputUnlessInvalidRegexRejected) {
  const std::vector<CompiledFilter> result = make_filters(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
match_output = [
  { pattern = "success", message = "ok", unless = "[invalid" },
]
)toml");
  EXPECT_TRUE(result.empty());
}

// --------------------------------------------------------------------------
// replace tests (PR1)
// --------------------------------------------------------------------------

TEST(TomlFilter, TestReplaceBasicAllOccurrences) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
replace = [
  { pattern = "foo", replacement = "bar" },
]
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "foo baz foo\nfoo");
  EXPECT_EQ(out, "bar baz bar\nbar");
}

TEST(TomlFilter, TestReplaceChainingSequential) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
replace = [
  { pattern = "aaa", replacement = "bbb" },
  { pattern = "bbb", replacement = "ccc" },
]
)toml");
  // Rule 2 operates on the output of rule 1
  const std::string out = rtk::core::toml_filter::apply_filter(f, "aaa");
  EXPECT_EQ(out, "ccc");
}

TEST(TomlFilter, TestReplaceBackreferences) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
replace = [
  { pattern = "(\\w+):(\\w+)", replacement = "$2:$1" },
]
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "hello:world");
  EXPECT_EQ(out, "world:hello");
}

TEST(TomlFilter, TestReplaceThenStripInteraction) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
replace = [
  { pattern = "noise", replacement = "DROPPED" },
]
strip_lines_matching = ["^DROPPED"]
)toml");
  // replace transforms "noise line" -> "DROPPED line", strip removes it
  const std::string out = rtk::core::toml_filter::apply_filter(f, "noise line\nkeep this");
  EXPECT_EQ(out, "keep this");
}

TEST(TomlFilter, TestReplaceEmptyInputNoop) {
  const CompiledFilter f = first_filter(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
replace = [
  { pattern = "foo", replacement = "bar" },
]
)toml");
  const std::string out = rtk::core::toml_filter::apply_filter(f, "");
  EXPECT_EQ(out, "");
}

TEST(TomlFilter, TestReplaceInvalidRegexRejected) {
  const std::vector<CompiledFilter> result = make_filters(R"toml(
schema_version = 1
[filters.f]
match_command = "^cmd"
replace = [
  { pattern = "[invalid", replacement = "bar" },
]
)toml");
  EXPECT_TRUE(result.empty());
}

// --------------------------------------------------------------------------
// verify (PR2)
// --------------------------------------------------------------------------

TEST(TomlFilter, TestRunFilterTestsPassesOnCorrectExpected) {
  const std::string content = R"toml(
schema_version = 1

[filters.make]
match_command = "^make\\b"
strip_lines_matching = ["^make\\[\\d+\\]:"]

[[tests.make]]
name = "strips entering/leaving lines"
input = """
make[1]: Entering directory '/home/user'
gcc -O2 foo.c
make[1]: Leaving directory '/home/user'
"""
expected = """
gcc -O2 foo.c
"""
)toml";
  std::vector<rtk::core::toml_filter::TestOutcome> outcomes;
  std::vector<std::string> all_names;
  std::unordered_set<std::string> tested;
  rtk::core::toml_filter::detail::collect_test_outcomes(content, std::nullopt, outcomes, all_names,
                                                       tested);
  ASSERT_EQ(outcomes.size(), 1u);
  EXPECT_TRUE(outcomes[0].passed) << outcomes[0].actual;
}

TEST(TomlFilter, TestRunFilterTestsFailsOnWrongExpected) {
  const std::string content = R"toml(
schema_version = 1

[filters.make]
match_command = "^make\\b"
strip_lines_matching = ["^make\\[\\d+\\]:"]

[[tests.make]]
name = "wrong expected"
input = "make[1]: Entering\ngcc foo.c"
expected = "wrong output"
)toml";
  std::vector<rtk::core::toml_filter::TestOutcome> outcomes;
  std::vector<std::string> all_names;
  std::unordered_set<std::string> tested;
  rtk::core::toml_filter::detail::collect_test_outcomes(content, std::nullopt, outcomes, all_names,
                                                       tested);
  ASSERT_EQ(outcomes.size(), 1u);
  EXPECT_FALSE(outcomes[0].passed);
}

TEST(TomlFilter, TestFiltersWithoutTestsDetected) {
  const std::string content = R"toml(
schema_version = 1

[filters.make]
match_command = "^make\\b"
)toml";
  std::vector<rtk::core::toml_filter::TestOutcome> outcomes;
  std::vector<std::string> all_names;
  std::unordered_set<std::string> tested;
  rtk::core::toml_filter::detail::collect_test_outcomes(content, std::nullopt, outcomes, all_names,
                                                       tested);
  // No tests defined, but filter exists
  EXPECT_EQ(outcomes.size(), 0u);
  EXPECT_NE(std::find(all_names.begin(), all_names.end(), "make"), all_names.end());
  EXPECT_EQ(tested.count("make"), 0u);
}

// --------------------------------------------------------------------------
// Multi-file architecture tests (build.rs)
// --------------------------------------------------------------------------

/// Verify BUILTIN_TOML was generated with the correct schema_version header.
/// build.rs injects it — if the const is somehow stale this fails immediately.
TEST(TomlFilter, TestBuiltinTomlHasSchemaVersion) {
  EXPECT_TRUE(rtk::str::contains(builtin(), "schema_version = 1"))
      << "BUILTIN_TOML must start with 'schema_version = 1' (injected by build.rs)";
}

/// Verify every expected filter name is present in BUILTIN_TOML.
/// This is the safeguard against accidentally deleting a filter file.
TEST(TomlFilter, TestBuiltinAllExpectedFiltersPresent) {
  const std::vector<CompiledFilter> filters = make_filters(builtin());
  std::unordered_set<std::string> names;
  for (const CompiledFilter& f : filters) {
    names.insert(f.name);
  }

  const std::vector<std::string> expected = {
      "ansible-playbook", "brew-install", "composer-install", "df",   "dotnet-build",
      "du",               "fail2ban-client", "gcloud",         "hadolint", "helm",
      "iptables",         "liquibase",       "make",           "markdownlint", "mix-compile",
      "mix-format",       "ping",            "pio-run",        "poetry-install", "pre-commit",
      "ps",               "pulumi-destroy",  "pulumi-preview", "pulumi-refresh", "pulumi-stack",
      "pulumi-up",        "quarto-render",   "rsync",          "shellcheck", "shopify-theme",
      "sops",             "swift-build",     "systemctl-status", "terraform-plan", "tofu-fmt",
      "tofu-init",        "tofu-plan",       "tofu-validate",  "trunk-build", "uv-sync",
      "yamllint",
  };

  for (const std::string& name : expected) {
    EXPECT_NE(names.count(name), 0u)
        << "Built-in filter '" << name << "' is missing — was its .toml file deleted from "
        << "src/filters/?";
  }
}

/// Verify the exact count of built-in filters.
/// Fails if a file is added/removed without updating this test.
TEST(TomlFilter, TestBuiltinFilterCount) {
  const std::vector<CompiledFilter> filters = make_filters(builtin());
  EXPECT_EQ(filters.size(), 62u)
      << "Expected exactly 62 built-in filters, got " << filters.size()
      << ". Update this count when adding/removing filters in src/filters/.";
}

/// Every built-in filter must be anchored on every top-level branch: the
/// match runs against the whole command line, so an unanchored branch
/// activates the filter on a path component or wrapper argument.
TEST(TomlFilter, TestBuiltinAllFiltersMatchCommandAnchored) {
  // Read the raw patterns rather than the compiled registry: both loaders
  // drop unanchored filters, so a compiled view cannot observe one.
  const toml::parse_result parsed = toml::parse(builtin());
  ASSERT_FALSE(parsed.failed()) << "built-in filters should parse";
  const rtk::Result<rtk::core::toml_filter::TomlFilterFile> file =
      rtk::core::toml_filter::TomlFilterFile::from_toml(parsed.table());
  ASSERT_TRUE(file.is_ok());
  EXPECT_FALSE(file.value().filters.empty());
  for (const auto& [name, def] : file.value().filters) {
    EXPECT_TRUE(rtk::core::toml_filter::detail::is_fully_anchored(def.match_command))
        << "Filter '" << name << "' has match_command '" << def.match_command
        << "' with a top-level branch that does not start with '^'";
  }

  EXPECT_TRUE(rtk::core::toml_filter::detail::is_fully_anchored(R"(^liquibase(?:\s|$))"));
  EXPECT_TRUE(rtk::core::toml_filter::detail::is_fully_anchored(R"(^(liquibase\b|/liquibase\b))"));
  EXPECT_TRUE(rtk::core::toml_filter::detail::is_fully_anchored(R"(^pnpm\b|^npm\b)"));
  EXPECT_TRUE(rtk::core::toml_filter::detail::is_fully_anchored(R"((?i)^liquibase\b)"));
  EXPECT_FALSE(rtk::core::toml_filter::detail::is_fully_anchored(R"(^liquibase\b|/liquibase\b)"));
  EXPECT_FALSE(rtk::core::toml_filter::detail::is_fully_anchored(R"((?:^|/)liquibase(?:\s|$))"));
}

/// The invariant above covers `BUILTIN_TOML`; project-local and global
/// filters are user-authored, so both loaders drop unanchored patterns
/// rather than letting them match mid-command.
TEST(TomlFilter, TestUnanchoredUserFilterIsRejectedByBothLoaders) {
  const std::string unanchored =
      "schema_version = 1\n[filters.mytool]\nmatch_command = \"(?:^|/)mytool\\\\b\"\n";
  EXPECT_TRUE(rtk::core::toml_filter::detail::match_patterns_in(unanchored).empty());
  const rtk::Result<std::vector<CompiledFilter>> rejected =
      TomlFilterRegistry::parse_and_compile(unanchored, "test");
  ASSERT_TRUE(rejected.is_ok()) << "schema is valid";
  EXPECT_TRUE(rejected.value().empty());

  const std::string anchored =
      "schema_version = 1\n[filters.mytool]\nmatch_command = \"^mytool\\\\b\"\n";
  EXPECT_EQ(rtk::core::toml_filter::detail::match_patterns_in(anchored),
            (std::vector<std::string>{"^mytool\\b"}));
  const rtk::Result<std::vector<CompiledFilter>> accepted =
      TomlFilterRegistry::parse_and_compile(anchored, "test");
  ASSERT_TRUE(accepted.is_ok()) << "schema is valid";
  EXPECT_EQ(accepted.value().size(), 1u);
}

/// Verify that every built-in filter has at least one inline test.
/// Prevents shipping filters with zero test coverage.
TEST(TomlFilter, TestBuiltinAllFiltersHaveInlineTests) {
  std::vector<std::string> all_names;
  std::unordered_set<std::string> tested;
  std::vector<rtk::core::toml_filter::TestOutcome> outcomes;
  rtk::core::toml_filter::detail::collect_test_outcomes(builtin(), std::nullopt, outcomes,
                                                       all_names, tested);

  std::vector<std::string> untested;
  for (const std::string& name : all_names) {
    if (tested.count(name) == 0) untested.push_back(name);
  }

  // `{:?}` of a Vec<&str>: ["a", "b"].
  std::string untested_debug = "[";
  for (size_t i = 0; i < untested.size(); ++i) {
    if (i) untested_debug += ", ";
    untested_debug += rtk::str::debug(untested[i]);
  }
  untested_debug += "]";

  EXPECT_TRUE(untested.empty())
      << "The following built-in filters have no inline tests: " << untested_debug
      << "\nAdd [[tests.<name>]] entries to the corresponding src/filters/<name>.toml file.";
}

/// Verify that adding a new filter entry to any TOML content makes it
/// immediately discoverable via find_filter_in — simulating how a new
/// src/filters/my-tool.toml would work after cargo build.
TEST(TomlFilter, TestNewFilterDiscoverableAfterConcat) {
  // Simulate build.rs: concat BUILTIN_TOML with a brand-new filter block
  const std::string new_filter = R"toml(
[filters.my-new-tool]
description = "Compact my-new-tool output"
match_command = "^my-new-tool\\b"
strip_lines_matching = ["^\\s*$"]
max_lines = 30
on_empty = "my-new-tool: ok"

[[tests.my-new-tool]]
name = "strips blank lines"
input = "output line 1\n\noutput line 2"
expected = "output line 1\noutput line 2"
)toml";
  const std::string combined = std::string(builtin()) + "\n\n" + new_filter;
  const std::vector<CompiledFilter> filters = make_filters(combined);

  // All 62 existing filters still present + 1 new = 63
  EXPECT_EQ(filters.size(), 63u) << "Expected 63 filters after concat (62 built-in + 1 new)";

  // New filter is discoverable
  const CompiledFilter* found =
      rtk::core::toml_filter::find_filter_in("my-new-tool --verbose", filters);
  ASSERT_NE(found, nullptr) << "Newly added filter must be discoverable via find_filter_in";
  EXPECT_EQ(found->name, "my-new-tool");
}

// --------------------------------------------------------------------------
// build.rs's duplicate-name check, which a CMake script cannot perform
// --------------------------------------------------------------------------
//
// build.rs parsed the concatenated built-in TOML and refused a filter name that
// appeared twice across src/filters/*.toml. Concatenation merges the tables, so
// a repeated `[filters.x]` is what a name collision looks like at this point.

TEST(TomlFilter, BuiltinFilterNamesAreUniqueAcrossFiles) {
  // Count the `[filters.<name>]` headers in the concatenated text: the merge
  // would hide a repeat, so count the declarations themselves.
  std::vector<std::string> names;
  for (std::string_view line : rtk::str::lines(builtin())) {
    std::optional<std::string_view> rest = rtk::str::strip_prefix(line, "[filters.");
    if (!rest) continue;
    std::optional<std::string_view> end = rtk::str::strip_suffix(*rest, "]");
    if (!end) continue;
    names.emplace_back(rtk::str::trim(*end));
  }
  ASSERT_FALSE(names.empty());
  std::vector<std::string> seen;
  for (const std::string& name : names) {
    EXPECT_EQ(std::count(seen.begin(), seen.end(), name), 0)
        << "Duplicate filter name '" << name << "' found across src/filters/*.toml files";
    seen.push_back(name);
  }
  EXPECT_EQ(seen.size(), 62u);
}
