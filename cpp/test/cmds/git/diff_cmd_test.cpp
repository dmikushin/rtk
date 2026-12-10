// Tests for cpp/src/cmds/git/diff_cmd.cpp, ported from `#[cfg(test)] mod tests`
// in src/cmds/git/diff_cmd.rs. One TEST(diff_cmd, <rust_test_name>) per #[test],
// in the Rust file's order.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cmds/git/diff_cmd.hpp"
#include "compat/path.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/tracking.hpp"
#include "support/fixture.hpp"

#include <fmt/format.h>

namespace rtk::cmds::git::diff_cmd {

using detail::Aligned;
using detail::DiffChange;
using detail::DiffResult;
using detail::FileComparison;
using detail::Hunk;
using detail::ListingCap;
using detail::MyersOps;
using detail::Op;
using detail::Unaligned;

namespace {

// --- helpers shared by the test module ---------------------------------------

/// Compare two file contents and render the result, which is the path
/// `run` takes minus the guard and the tracking.
///
/// The level to assert render *shape* at — markers, legends, frames —
/// because the legend is composed here and not in `format_diff_changes`.
/// Assert at `format_diff_changes` only for the change list itself, and at
/// `select_file_diff_output` only when the claim is about `never_worse`.
std::pair<std::string, int32_t> render_file_diff(std::string_view file1, std::string_view file2,
                                                std::string_view content1,
                                                std::string_view content2) {
  return detail::render_diff(rtk::Path(std::string(file1)), rtk::Path(std::string(file2)),
                             detail::compare_files(content1, content2));
}

/// The change list `compare_files` produced, or a panic naming what it
/// produced instead.
DiffResult changes_of(std::string_view content1, std::string_view content2) {
  const FileComparison comparison = detail::compare_files(content1, content2);
  if (const auto* diff = std::get_if<FileComparison::Lines>(&comparison.value())) return diff->diff;
  if (std::holds_alternative<FileComparison::Identical>(comparison.value())) {
    rtk::panic("expected a change list, files were identical");
  }
  const auto& cause =
      std::get<FileComparison::InvisibleDifference>(comparison.value()).cause;
  rtk::panic("expected a change list, got an invisible difference: " + cause);
}

/// The filter's contract in one line, used throughout these tests:
/// condense strictly, and on structural disagreement pass the input
/// through unchanged rather than risk silent loss. (Production holds the
/// same contract at the byte level — see `condense_stdin` / `run_stdin`.)
std::string condense_unified_diff(std::string_view diff) {
  std::optional<std::string> c = detail::condense_unified_diff_strict(diff);
  if (c) return *c;
  return std::string(diff);
}

std::vector<std::string_view> views(const std::vector<std::string>& v) {
  std::vector<std::string_view> out;
  out.reserve(v.size());
  for (const std::string& s : v) out.push_back(s);
  return out;
}

std::vector<std::string> strings(std::initializer_list<std::string_view> v) {
  std::vector<std::string> out;
  for (std::string_view s : v) out.push_back(std::string(s));
  return out;
}

/// The `{:?}` the Rust test's `panic!("expected a single Added, got {:?}", other)`
/// prints, so a failing transition names the variant it got.
std::string diff_change_debug(const DiffChange& c) {
  const auto& v = c.value();
  if (std::holds_alternative<DiffChange::Added>(v)) return "Added";
  if (std::holds_alternative<DiffChange::Removed>(v)) return "Removed";
  return "Modified";
}

/// The `{:?}` for `Unaligned`, used in `assert!(.., "{:?}", result.unaligned)`.
std::string unaligned_debug(const std::optional<Unaligned>& u) {
  if (!u) return "None";
  const auto& v = u->value();
  if (std::holds_alternative<Unaligned::DifferingLines>(v)) {
    return fmt::format("Some(DifferingLines {{ count: {} }})",
                       std::get<Unaligned::DifferingLines>(v).count);
  }
  if (std::holds_alternative<Unaligned::RegionBounds>(v)) return "Some(RegionBounds { .. })";
  return "Some(EditScript { .. })";
}

std::string debug_of(const std::vector<std::string>& v) {
  std::string out = "[";
  for (size_t i = 0; i < v.size(); ++i) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(v[i]);
  }
  out += "]";
  return out;
}

/// Deterministic pseudo-random source, so a failure reproduces exactly.
uint64_t lcg(uint64_t& state) {
  state = state * 6364136223846793005ULL + 1442695040888963407ULL;
  return state >> 33;
}

/// What `run` prints, minus the file I/O and the tracking.
std::pair<std::string, int32_t> shown_for(std::string_view file1, std::string_view file2,
                                         std::string_view content1, std::string_view content2) {
  const std::string both_files = fmt::format("{}\n---\n{}", content1, content2);
  const FileComparison comparison = detail::compare_files(content1, content2);
  const std::string fallback = detail::classic_fallback(comparison);
  auto [rendered, code] = detail::render_diff(rtk::Path(std::string(file1)),
                                             rtk::Path(std::string(file2)), comparison);
  const std::string_view shown =
      detail::select_file_diff_output(comparison, fallback, both_files, rendered);
  return {std::string(shown), code};
}

/// `count_tokens` (the Rust test module's own, not `estimate_tokens`).
size_t count_tokens(std::string_view s) {
  return rtk::str::split_whitespace(s).size();
}

}  // namespace

// --- similarity ---

TEST(diff_cmd, test_similarity_identical) {
  EXPECT_EQ(detail::similarity("hello", "hello"), 1.0);
}

TEST(diff_cmd, test_similarity_completely_different) {
  EXPECT_EQ(detail::similarity("abc", "xyz"), 0.0);
}

TEST(diff_cmd, test_similarity_empty_strings) {
  // Both empty: union is 0, returns 1.0 by convention
  EXPECT_EQ(detail::similarity("", ""), 1.0);
}

TEST(diff_cmd, test_similarity_partial_overlap) {
  const double s = detail::similarity("abcd", "abef");
  // Shared: a, b. Union: a, b, c, d, e, f = 6. Jaccard = 2/6
  EXPECT_LT(std::abs(s - 2.0 / 6.0), std::numeric_limits<double>::epsilon());
}

TEST(diff_cmd, test_similarity_threshold_for_modified) {
  // "let x = 1;" vs "let x = 2;" should be > 0.5 (treated as modification)
  EXPECT_GT(detail::similarity("let x = 1;", "let x = 2;"), 0.5);
}

// --- compute_diff ---

TEST(diff_cmd, test_compute_diff_identical) {
  const std::vector<std::string> a_v = strings({"line1", "line2", "line3"});
  const std::vector<std::string> b_v = strings({"line1", "line2", "line3"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  EXPECT_EQ(result.added, 0u);
  EXPECT_EQ(result.removed, 0u);
  EXPECT_EQ(result.modified, 0u);
  EXPECT_TRUE(result.changes().empty());
}

TEST(diff_cmd, test_compute_diff_added_lines) {
  const std::vector<std::string> a_v = strings({"line1"});
  const std::vector<std::string> b_v = strings({"line1", "line2", "line3"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  EXPECT_EQ(result.added, 2u);
  EXPECT_EQ(result.removed, 0u);
}

TEST(diff_cmd, test_compute_diff_removed_lines) {
  const std::vector<std::string> a_v = strings({"line1", "line2", "line3"});
  const std::vector<std::string> b_v = strings({"line1"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  EXPECT_EQ(result.removed, 2u);
  EXPECT_EQ(result.added, 0u);
}

TEST(diff_cmd, test_compute_diff_modified_line) {
  // Similar lines (>0.5 similarity) are classified as modified
  const std::vector<std::string> a_v = strings({"let x = 1;"});
  const std::vector<std::string> b_v = strings({"let x = 2;"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  EXPECT_EQ(result.modified, 1u);
  EXPECT_EQ(result.added, 0u);
  EXPECT_EQ(result.removed, 0u);
}

TEST(diff_cmd, test_compute_diff_completely_different_line) {
  // Dissimilar lines (<= 0.5 similarity) are added+removed, not modified
  const std::vector<std::string> a_v = strings({"aaaa"});
  const std::vector<std::string> b_v = strings({"zzzz"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  EXPECT_EQ(result.modified, 0u);
  EXPECT_EQ(result.added, 1u);
  EXPECT_EQ(result.removed, 1u);
}

TEST(diff_cmd, test_compute_diff_empty_inputs) {
  const DiffResult result =
      detail::compute_diff(std::vector<std::string_view>{}, std::vector<std::string_view>{});
  EXPECT_EQ(result.added, 0u);
  EXPECT_EQ(result.removed, 0u);
  EXPECT_TRUE(result.changes().empty());
}

// --- compute_diff: LCS alignment, not positional ---

TEST(diff_cmd, test_compute_diff_single_insertion_does_not_desync_the_tail) {
  // The bug: positional compare paired a[i] against b[i], so inserting one
  // line at the top made every later pair compare unrelated lines and the
  // whole file rendered as changed.
  const std::vector<std::string> a_v = strings({"one", "two", "three", "four", "five"});
  const std::vector<std::string> b_v =
      strings({"INSERTED", "one", "two", "three", "four", "five"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  EXPECT_EQ(result.added, 1u) << "exactly one line was added";
  EXPECT_EQ(result.removed, 0u) << "nothing was removed";
  EXPECT_EQ(result.modified, 0u) << "nothing was modified";
  const std::vector<DiffChange> changes = result.changes();
  ASSERT_EQ(changes.size(), 1u);
  const auto* added = std::get_if<DiffChange::Added>(&changes[0].value());
  ASSERT_NE(added, nullptr) << "expected a single Added, got " << diff_change_debug(changes[0]);
  EXPECT_EQ(added->text, "INSERTED");
  EXPECT_EQ(added->line2, 1u);
}

TEST(diff_cmd, test_compute_diff_insertion_in_the_middle) {
  const std::vector<std::string> a_v = strings({"a", "b", "c", "d"});
  const std::vector<std::string> b_v = strings({"a", "b", "NEW", "c", "d"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  EXPECT_EQ(result.added, 1u);
  EXPECT_EQ(result.removed, 0u);
  EXPECT_EQ(result.modified, 0u);
}

TEST(diff_cmd, test_compute_diff_deletion_in_the_middle) {
  const std::vector<std::string> a_v = strings({"a", "b", "GONE", "c", "d"});
  const std::vector<std::string> b_v = strings({"a", "b", "c", "d"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  EXPECT_EQ(result.added, 0u);
  EXPECT_EQ(result.removed, 1u);
  EXPECT_EQ(result.modified, 0u);
  const std::vector<DiffChange> changes = result.changes();
  ASSERT_FALSE(changes.empty());
  const auto* removed = std::get_if<DiffChange::Removed>(&changes[0].value());
  ASSERT_NE(removed, nullptr) << "expected Removed, got " << diff_change_debug(changes[0]);
  EXPECT_EQ(removed->text, "GONE");
  EXPECT_EQ(removed->line1, 3u) << "line number is the old file's";
}

TEST(diff_cmd, test_compute_diff_reports_line_numbers_after_a_shift) {
  // A change *after* an insertion must still name its own line, not an
  // offset one.
  const std::vector<std::string> a_v = strings({"a", "b", "let x = 1;"});
  const std::vector<std::string> b_v = strings({"NEW", "a", "b", "let x = 2;"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  EXPECT_EQ(result.added, 1u);
  EXPECT_EQ(result.modified, 1u);
  bool found = false;
  for (const DiffChange& c : result.changes()) {
    const auto* m = std::get_if<DiffChange::Modified>(&c.value());
    if (m != nullptr && m->line1 == 3 && m->line2 == 4 && m->old == "let x = 1;" &&
        m->new_ == "let x = 2;") {
      found = true;
    }
  }
  EXPECT_TRUE(found);
}

TEST(diff_cmd, test_compute_diff_adjacent_replacement_pairs_by_similarity) {
  // Two lines replaced in place. First pair is similar -> Modified;
  // second is not -> Removed + Added.
  const std::vector<std::string> a_v = strings({"let x = 1;", "aaaa"});
  const std::vector<std::string> b_v = strings({"let x = 2;", "zzzz"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  EXPECT_EQ(result.modified, 1u);
  EXPECT_EQ(result.added, 1u);
  EXPECT_EQ(result.removed, 1u);
  EXPECT_FALSE(result.unaligned.has_value());
}

TEST(diff_cmd, test_compute_diff_does_not_pair_across_matched_lines) {
  // A deletion at line 1 and an insertion at line 41 are adjacent in the
  // ops vector, because matched lines used to emit nothing. `Op::Keep`
  // keeps the 40 shared lines between them, so they stay unpaired
  // instead of being reported as one modification with counts zeroed.
  std::vector<std::string> shared;
  for (int i = 0; i < 40; ++i) shared.push_back(fmt::format("shared {}", i));
  std::vector<std::string> a_v{"delete_me_x"};
  for (const std::string& s : shared) a_v.push_back(s);
  std::vector<std::string> b_v(shared.begin(), shared.end());
  b_v.push_back("delete_me_y");

  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  EXPECT_EQ(result.modified, 0u) << "unrelated lines must not pair";
  EXPECT_EQ(result.removed, 1u);
  EXPECT_EQ(result.added, 1u);
}

TEST(diff_cmd, test_compute_diff_reorder_is_not_a_line_modified_into_itself) {
  // Sorting an import block: `use zeta::A;` moves, it is not rewritten.
  const std::vector<std::string> a_v = strings({"use zeta::A;", "use beta::B;", "use gamma::C;"});
  const std::vector<std::string> b_v = strings({"use beta::B;", "use gamma::C;", "use zeta::A;"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));

  EXPECT_EQ(result.modified, 0u);
  EXPECT_EQ(result.removed, 1u);
  EXPECT_EQ(result.added, 1u);
  for (const DiffChange& change : result.changes()) {
    const auto* m = std::get_if<DiffChange::Modified>(&change.value());
    ASSERT_EQ(m, nullptr) << "reported " << m->old << " as modified into " << m->new_;
  }
}

TEST(diff_cmd, test_compute_diff_added_line_numbers_come_from_file2) {
  // The `Added` half of an unpaired replacement used file1's line
  // number, silently mixing two numbering conventions in one output.
  const std::vector<std::string> a_v = strings({"x", "AAAA"});
  const std::vector<std::string> b_v = strings({"NEW", "x", "BBBB"});
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));

  std::vector<size_t> added;
  for (const DiffChange& c : result.changes()) {
    const auto* a = std::get_if<DiffChange::Added>(&c.value());
    if (a != nullptr && a->text == "BBBB") added.push_back(a->line2);
  }
  ASSERT_EQ(added.size(), 1u);
  EXPECT_EQ(added[0], 3u) << "BBBB is line 3 of file2";
}

TEST(diff_cmd, test_compute_diff_equal_lengths_have_no_cliff) {
  // In-place rewrites of a 10,000-line file: past the trace budget
  // the positional fallback still names every changed line, so one more
  // rewrite cannot take the output from complete to nothing.
  const auto render = [](size_t rewrites) {
    std::vector<std::string> a_lines, b_lines;
    for (size_t i = 0; i < 10000; ++i) {
      a_lines.push_back(fmt::format("line {}", i));
      b_lines.push_back(i < rewrites ? fmt::format("line {} REWRITTEN", i) : fmt::format("line {}", i));
    }
    return detail::compute_diff(views(a_lines), views(b_lines));
  };

  // A rewritten pair renders as one `Modified` when the two texts are
  // similar enough and as `Removed` + `Added` otherwise, so the count
  // that matters is how many changed lines are named at all.
  const auto named = [](const DiffResult& d) { return d.modified + d.removed; };

  // Sweep across the budget rather than pinning where it sits: the trace
  // budget tracks the shape of the change, so a run of contiguous
  // rewrites gets a narrower diagonal window than scattered ones and
  // aligns further. What must hold at every density is that a changed
  // line is named — by the aligner or by the positional fallback.
  size_t aligned = 0;
  size_t positional = 0;
  for (const size_t rewrites : {size_t{349}, size_t{500}, size_t{501}, size_t{700}, size_t{1000},
                                size_t{4999}}) {
    const DiffResult result = render(rewrites);
    EXPECT_FALSE(result.unaligned.has_value())
        << rewrites << " rewrites must produce a change list";
    EXPECT_EQ(named(result), rewrites) << rewrites << " rewrites must all be named";
    if (result.positional) {
      positional += 1;
    } else {
      aligned += 1;
    }
  }
  EXPECT_TRUE(aligned > 0 && positional > 0) << "both branches must be covered";
}

TEST(diff_cmd, test_compute_diff_positional_fallback_is_bounded) {
  // Two wholly different equal-length files: listing every line would
  // build a change list the size of both files. The count is exact
  // because equal lengths make it a single pass.
  std::vector<std::string> a_lines, b_lines;
  for (size_t i = 0; i < 20000; ++i) {
    a_lines.push_back(fmt::format("alpha {}", i));
    b_lines.push_back(fmt::format("bravo {}", i));
  }

  const DiffResult result = detail::compute_diff(views(a_lines), views(b_lines));
  ASSERT_TRUE(result.unaligned.has_value());
  const auto* d = std::get_if<Unaligned::DifferingLines>(&result.unaligned->value());
  ASSERT_NE(d, nullptr) << unaligned_debug(result.unaligned);
  EXPECT_EQ(d->count, 20000u);
  EXPECT_TRUE(std::holds_alternative<ListingCap::Count>(d->over.value()));
  EXPECT_TRUE(result.changes().empty());
  EXPECT_FALSE(result.positional);

  const std::string content1 = rtk::str::join(a_lines, "\n");
  const std::string content2 = rtk::str::join(b_lines, "\n");
  auto [out, code] = render_file_diff("a.txt", "b.txt", content1, content2);
  EXPECT_EQ(code, 1);
  EXPECT_TRUE(rtk::str::contains(out, "20000 lines differ")) << "got:\n" << out;
  EXPECT_FALSE(rtk::str::contains(out, "differences fall between"))
      << "count is exact, so no region bounds, got:\n" << out;
}


TEST(diff_cmd, test_render_positional_fallback_says_so) {
  // Covers `render_file_diff`, not what `run` prints: at near-total
  // rewrite the render exceeds raw and `never_worse` substitutes the two
  // files, taking the label with it. That threshold is far above the
  // densities this branch exists for (10,000 lines / 4,999 rewritten
  // still renders), and there the raw concatenation is the better answer.
  std::string content1, content2;
  for (size_t i = 0; i < 2400; ++i) {
    content1 += fmt::format("line {}\n", i);
    content2 += fmt::format("line {} REWRITTEN\n", i);
  }
  auto [out, code] = render_file_diff("a.txt", "b.txt", content1, content2);

  EXPECT_EQ(code, 1);
  EXPECT_TRUE(rtk::str::contains(out, "paired by line position")) << "got:\n" << out;
  for (const size_t line : {size_t{1}, size_t{1200}, size_t{2400}}) {
    EXPECT_TRUE(rtk::str::contains(out, fmt::format("line {} REWRITTEN", line - 1)))
        << "line " << line << " must be named, got:\n" << out;
  }
}

TEST(diff_cmd, test_render_over_cap_message_counts_lines_not_operations) {
  // Unequal lengths, so no positional fallback. The first clause must not
  // say "over 1410 lines" when 705 is the floor the cap actually implies:
  // the aligner gave up at round 1410, and an in-place rewrite is two
  // rounds, so half of it is all that is proven.
  std::string content1, content2;
  for (size_t i = 0; i < 2000; ++i) content1 += fmt::format("a{}\n", i);
  for (size_t i = 0; i < 2001; ++i) content2 += fmt::format("b{}\n", i);
  auto [out, code] = render_file_diff("a.txt", "b.txt", content1, content2);

  EXPECT_TRUE(rtk::str::contains(out, "at least 705 lines differ")) << "got:\n" << out;
  // The region is stated as line bounds in each file. A figure shaped
  // like a count would read as the amount of change, which it is not:
  // scattered edits in a large file span nearly the whole file.
  EXPECT_TRUE(rtk::str::contains(
      out, "differences fall between lines 1-2000 of a.txt and 1-2001 of b.txt"))
      << "region must be stated as line bounds, got:\n" << out;
  EXPECT_FALSE(rtk::str::contains(out, "spans")) << "no span-shaped figure, got:\n" << out;
}

TEST(diff_cmd, test_render_region_bounds_are_lines_not_a_change_count) {
  // 1,101 changed lines in a 10,000-line file, first at 5 and last at
  // 9,500, so the changed region is ~9,495 lines. Stating that as a figure
  // next to "at least 705 lines differ" would read as 9x the real change.
  std::vector<std::string> a_lines, b_lines;
  for (size_t i = 0; i < 10000; ++i) a_lines.push_back(fmt::format("line {}", i));
  b_lines = a_lines;
  for (size_t i = 0; i < 1100; ++i) {
    b_lines[4 + i * 8] = fmt::format("line {} EDITED", 4 + i * 8);
  }
  b_lines.insert(b_lines.begin() + 9500, "INSERTED");
  std::string content1, content2;
  for (const std::string& l : a_lines) content1 += fmt::format("{}\n", l);
  for (const std::string& l : b_lines) content2 += fmt::format("{}\n", l);

  auto [out, code] = render_file_diff("a.txt", "b.txt", content1, content2);
  EXPECT_EQ(code, 1);
  EXPECT_TRUE(rtk::str::contains(out, "at least 705 lines differ")) << "got:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "differences fall between lines 5-"))
      << "bounds start at the first difference, got:\n" << out;
}

TEST(diff_cmd, test_compute_diff_pure_insertion_past_cap_still_lists_every_line) {
  // 701 appended lines, which under an edit-distance cap was one past it
  // and exhausted the aligner's rounds. One side of the trimmed middle is empty, so the
  // script is a single insertion run and needs no search at all.
  std::vector<std::string> a_lines, b_lines;
  for (size_t i = 0; i < 50; ++i) a_lines.push_back(fmt::format("keep {}", i));
  b_lines = a_lines;
  for (size_t i = 0; i < 701; ++i) b_lines.push_back(fmt::format("appended {}", i));

  const DiffResult result = detail::compute_diff(views(a_lines), views(b_lines));
  EXPECT_FALSE(result.unaligned.has_value())
      << "a pure insertion is never too different to align, got: " << unaligned_debug(result.unaligned);
  EXPECT_EQ(result.added, 701u);
  EXPECT_EQ(result.removed, 0u);
  EXPECT_EQ(result.modified, 0u);
  const std::vector<DiffChange> changes = result.changes();
  ASSERT_EQ(changes.size(), 701u);
  const auto* added = std::get_if<DiffChange::Added>(&changes[0].value());
  ASSERT_NE(added, nullptr) << "expected an addition at line 51, got " << diff_change_debug(changes[0]);
  EXPECT_EQ(added->line2, 51u);
  EXPECT_EQ(added->text, "appended 0");
}

TEST(diff_cmd, test_compute_diff_empty_against_populated_lists_every_line) {
  std::vector<std::string> b_lines;
  for (size_t i = 0; i < 1050; ++i) b_lines.push_back(fmt::format("line {}", i));

  const DiffResult result =
      detail::compute_diff(std::vector<std::string_view>{}, views(b_lines));
  EXPECT_FALSE(result.unaligned.has_value());
  EXPECT_EQ(result.added, 1050u);
  EXPECT_EQ(result.changes().size(), 1050u);

  const DiffResult reverse = detail::compute_diff(views(b_lines), std::vector<std::string_view>{});
  EXPECT_FALSE(reverse.unaligned.has_value());
  EXPECT_EQ(reverse.removed, 1050u);
  EXPECT_EQ(reverse.changes().size(), 1050u);
}

TEST(diff_cmd, test_myers_ops_script_reconstructs_the_second_file) {
  // The aligner explores a banded diagonal window, so the trace no longer
  // covers `[-d, d]` and the backtrack reads it through a per-round base.
  // An off-by-one there produces a plausible-looking script that does not
  // reconstruct file2, which no single hand-written case would catch.
  uint64_t seed = 0x5eed1234ULL;
  size_t aligned = 0;

  for (int iter = 0; iter < 4000; ++iter) {
    const size_t n = static_cast<size_t>(lcg(seed) % 40);
    const size_t m = static_cast<size_t>(lcg(seed) % 40);
    const uint64_t alphabet = 1 + (lcg(seed) % 4);
    std::vector<std::string> a_lines, b_lines;
    for (size_t k = 0; k < n; ++k) a_lines.push_back(fmt::format("L{}", lcg(seed) % alphabet));
    for (size_t k = 0; k < m; ++k) b_lines.push_back(fmt::format("L{}", lcg(seed) % alphabet));
    const std::vector<std::string_view> a = views(a_lines);
    const std::vector<std::string_view> b = views(b_lines);

    const MyersOps result = detail::myers_ops(a, b);
    const auto* ok = std::get_if<Aligned>(&result);
    if (ok == nullptr) continue;
    const auto* script = std::get_if<Aligned::Script>(&ok->value());
    if (script == nullptr) continue;
    aligned += 1;

    // Replay the script: `Keep(run)` consumes `run` lines from each
    // side, `Del` one from file1, `Ins` one from file2.
    size_t i = 0, j = 0;
    std::vector<std::string> rebuilt;
    for (const Op& op : script->ops) {
      const auto& v = op.value();
      if (const auto* keep = std::get_if<Op::Keep>(&v)) {
        EXPECT_GT(keep->run, 0u) << "an empty Keep separates nothing";
        for (size_t r = 0; r < keep->run; ++r) {
          // `assert_eq!(a.get(i), b.get(j), "Keep must pair equal lines")`.
          ASSERT_TRUE(i < a.size() && j < b.size()) << "Keep must pair equal lines";
          ASSERT_EQ(a[i], b[j]) << "Keep must pair equal lines";
          rebuilt.push_back(std::string(a[i]));
          i += 1;
          j += 1;
        }
      } else if (const auto* del = std::get_if<Op::Del>(&v)) {
        ASSERT_EQ(del->text, a[i]) << "Del names file1's text";
        i += 1;
      } else {
        const auto& ins = std::get<Op::Ins>(v);
        ASSERT_EQ(ins.text, b[j]) << "Ins names file2's text";
        rebuilt.push_back(std::string(b[j]));
        j += 1;
      }
    }
    EXPECT_EQ(i, n) << "the script must consume both files";
    EXPECT_EQ(j, m) << "the script must consume both files";
    EXPECT_EQ(rebuilt, b_lines) << "the script must reconstruct file2";
  }

  EXPECT_GT(aligned, 3000u) << "most pairs must align, got " << aligned;
}

TEST(diff_cmd, test_myers_ops_script_is_minimal) {
  // Minimality against a brute-force LCS: the banded window must not drop
  // a diagonal an optimal path needs.
  const auto lcs_len = [](const std::vector<std::string_view>& a,
                          const std::vector<std::string_view>& b) {
    std::vector<size_t> prev(b.size() + 1, 0);
    for (const std::string_view x : a) {
      std::vector<size_t> cur(b.size() + 1, 0);
      for (size_t j = 0; j < b.size(); ++j) {
        cur[j + 1] = x == b[j] ? prev[j] + 1 : std::max(cur[j], prev[j + 1]);
      }
      prev = cur;
    }
    return prev[b.size()];
  };

  uint64_t seed = 0xfeed4321ULL;
  for (int iter = 0; iter < 2000; ++iter) {
    const size_t n = static_cast<size_t>(lcg(seed) % 25);
    const size_t m = static_cast<size_t>(lcg(seed) % 25);
    const uint64_t alphabet = 1 + (lcg(seed) % 3);
    std::vector<std::string> a_lines, b_lines;
    for (size_t k = 0; k < n; ++k) a_lines.push_back(fmt::format("L{}", lcg(seed) % alphabet));
    for (size_t k = 0; k < m; ++k) b_lines.push_back(fmt::format("L{}", lcg(seed) % alphabet));
    const std::vector<std::string_view> a = views(a_lines);
    const std::vector<std::string_view> b = views(b_lines);

    const MyersOps result = detail::myers_ops(a, b);
    const auto* ok = std::get_if<Aligned>(&result);
    if (ok == nullptr) continue;
    const auto* script = std::get_if<Aligned::Script>(&ok->value());
    if (script == nullptr) continue;
    size_t edits = 0;
    for (const Op& op : script->ops) {
      if (!std::holds_alternative<Op::Keep>(op.value())) edits += 1;
    }
    EXPECT_EQ(edits, n + m - 2 * lcs_len(a, b))
        << "script must be minimal for " << debug_of(a_lines) << " vs " << debug_of(b_lines);
  }
}

/// Apply a classic diff to `a` and return what it produces, checking that
/// every hunk's `<` bodies name file1 at the lines the header claims and
/// every `>` body names file2 at its own.
std::vector<std::string> replay_classic(std::string_view script,
                                        const std::vector<std::string>& a,
                                        const std::vector<std::string>& b) {
  const auto range = [](std::string_view spec) -> std::pair<size_t, size_t> {
    std::optional<std::pair<std::string_view, std::string_view>> split =
        rtk::str::split_once(spec, ',');
    if (split) {
      return {rtk::str::parse<size_t>(split->first).value(),
              rtk::str::parse<size_t>(split->second).value()};
    }
    const size_t n = rtk::str::parse<size_t>(spec).value();
    return {n, n};
  };

  std::vector<std::string> out;
  size_t cursor = 0;  // file1 lines already emitted or dropped
  const std::vector<std::string_view> lines = rtk::str::lines(script);
  size_t idx = 0;

  while (idx < lines.size()) {
    const std::string_view header = lines[idx++];
    char op = 0;
    for (const char32_t c : rtk::str::chars(header)) {
      if (c == 'a' || c == 'c' || c == 'd') {
        op = static_cast<char>(c);
        break;
      }
    }
    if (op == 0) rtk::panic("hunk header carries an operation");
    const std::optional<std::pair<std::string_view, std::string_view>> split =
        rtk::str::split_once(header, op);
    if (!split) rtk::panic("hunk header carries an operation");
    const std::string_view left = split->first;
    const std::string_view right = split->second;

    std::vector<std::string> old_body, new_body;
    while (idx < lines.size()) {
      const std::string_view line = lines[idx];
      if (std::optional<std::string_view> less = rtk::str::strip_prefix(line, "< ")) {
        old_body.push_back(std::string(*less));
      } else if (std::optional<std::string_view> greater = rtk::str::strip_prefix(line, "> ")) {
        new_body.push_back(std::string(*greater));
      } else if (line != "---") {
        break;
      }
      idx += 1;
    }

    size_t start1, end1, start2, end2;
    if (op == 'a') {
      const size_t anchor = rtk::str::parse<size_t>(left).value();
      const auto [s2, e2] = range(right);
      start1 = anchor + 1;
      end1 = anchor;
      start2 = s2;
      end2 = e2;
    } else if (op == 'd') {
      const auto [s1, e1] = range(left);
      start1 = s1;
      end1 = e1;
      start2 = 0;
      end2 = 0;
    } else {
      const auto [s1, e1] = range(left);
      const auto [s2, e2] = range(right);
      start1 = s1;
      end1 = e1;
      start2 = s2;
      end2 = e2;
      (void)end1;
    }

    // Copy the untouched file1 lines that precede this hunk.
    EXPECT_GT(start1, cursor) << "hunks must not overlap: " << header;
    for (size_t k = cursor; k < start1 - 1 && k < a.size(); ++k) out.push_back(a[k]);
    cursor = start1 - 1;

    if (op != 'a') {
      std::vector<std::string> want;
      for (size_t k = start1 - 1; k < end1 && k < a.size(); ++k) want.push_back(a[k]);
      EXPECT_EQ(old_body, want) << "`<` body must name file1 at " << header;
      cursor = end1;
    }
    if (op != 'd') {
      std::vector<std::string> want;
      for (size_t k = start2 - 1; k < end2 && k < b.size(); ++k) want.push_back(b[k]);
      EXPECT_EQ(new_body, want) << "`>` body must name file2 at " << header;
      for (const std::string& s : new_body) out.push_back(s);
    }
  }

  for (size_t k = cursor; k < a.size(); ++k) out.push_back(a[k]);
  return out;
}

TEST(diff_cmd, test_classic_diff_replays_into_the_second_file) {
  // The classic renderer numbers each hunk in both files, and after an
  // insertion the two frames disagree. Deriving one from the other — or
  // pairing a replacement by equal line numbers — produces a script that
  // still parses and still looks like a diff, so only replaying it
  // catches the mislabelling.
  uint64_t seed = 0x0c1a551cULL;
  size_t replayed = 0;

  for (int iter = 0; iter < 3000; ++iter) {
    const size_t n = static_cast<size_t>(lcg(seed) % 25);
    const size_t m = static_cast<size_t>(lcg(seed) % 25);
    const uint64_t alphabet = 1 + (lcg(seed) % 5);
    std::vector<std::string> a_lines, b_lines;
    for (size_t k = 0; k < n; ++k) a_lines.push_back(fmt::format("L{}", lcg(seed) % alphabet));
    for (size_t k = 0; k < m; ++k) b_lines.push_back(fmt::format("L{}", lcg(seed) % alphabet));

    const DiffResult diff = detail::compute_diff(views(a_lines), views(b_lines));
    if (diff.unaligned.has_value()) continue;
    replayed += 1;

    const std::string script = detail::format_classic_diff(diff);
    EXPECT_EQ(replay_classic(script, a_lines, b_lines), b_lines)
        << "script must rebuild file2 for " << debug_of(a_lines) << " vs " << debug_of(b_lines)
        << ":\n" << script;
  }

  EXPECT_GT(replayed, 2500u) << "most pairs must render, got " << replayed;
}


TEST(diff_cmd, test_compute_diff_lopsided_pair_aligns_past_the_edit_distance) {
  // One line against five thousand, sharing a line in the middle so the
  // prefix/suffix trim cannot empty either side. The minimal script is
  // 4,999 insertions, so an edit-distance cap refused it — but only one
  // deletion is possible, so the diagonal window stays three wide and the
  // whole trace is a few thousand cells.
  std::vector<std::string> b_lines;
  for (size_t i = 0; i < 5000; ++i) {
    b_lines.push_back(i == 2500 ? "KEEP" : fmt::format("ins {}", i));
  }

  std::vector<std::string> a_v{"KEEP"};
  const DiffResult result = detail::compute_diff(views(a_v), views(b_lines));
  EXPECT_FALSE(result.unaligned.has_value())
      << "a lopsided pair must still align, got: " << unaligned_debug(result.unaligned);
  EXPECT_FALSE(result.positional);
  EXPECT_EQ(result.added, 4999u);
  EXPECT_EQ(result.removed, 0u);
  EXPECT_EQ(result.modified, 0u);
}

TEST(diff_cmd, test_compute_diff_listing_is_bounded_by_bytes_not_only_lines) {
  // 3,000 changes is inside `POSITIONAL_CHANGE_CAP`, but each holds two
  // 1,000-byte strings, so the list would clone six megabytes before
  // `never_worse` could discard it. The count stays exact.
  const std::string long_a = rtk::str::repeat("a", 1000);
  const std::string long_b = rtk::str::repeat("b", 1000);
  std::vector<std::string> a_lines, b_lines;
  for (size_t i = 0; i < 3000; ++i) {
    a_lines.push_back(long_a);
    b_lines.push_back(long_b);
  }

  const DiffResult result = detail::compute_diff(views(a_lines), views(b_lines));
  ASSERT_TRUE(result.unaligned.has_value());
  const auto* d = std::get_if<Unaligned::DifferingLines>(&result.unaligned->value());
  ASSERT_NE(d, nullptr) << unaligned_debug(result.unaligned);
  EXPECT_EQ(d->count, 3000u);
  const auto* bytes = std::get_if<ListingCap::Bytes>(&d->over.value());
  ASSERT_NE(bytes, nullptr);
  EXPECT_EQ(bytes->bytes, 6000000u);
  EXPECT_TRUE(result.changes().empty());

  // Short lines at the same count still list.
  std::vector<std::string> short_a, short_b;
  for (size_t i = 0; i < 3000; ++i) {
    short_a.push_back(fmt::format("a{}", i));
    short_b.push_back(fmt::format("b{}", i));
  }
  const DiffResult short_diff = detail::compute_diff(views(short_a), views(short_b));
  EXPECT_FALSE(short_diff.unaligned.has_value()) << "3,000 short changes still list";
}

TEST(diff_cmd, test_compute_diff_one_sided_run_is_bounded) {
  // The listing is exact but not unbounded: past `POSITIONAL_CHANGE_CAP`
  // the count says more than ten thousand lines of change list would.
  std::vector<std::string> b_lines;
  for (size_t i = 0; i < detail::POSITIONAL_CHANGE_CAP + 1; ++i) {
    b_lines.push_back(fmt::format("line {}", i));
  }

  const DiffResult result =
      detail::compute_diff(std::vector<std::string_view>{}, views(b_lines));
  ASSERT_TRUE(result.unaligned.has_value());
  const auto* d = std::get_if<Unaligned::DifferingLines>(&result.unaligned->value());
  ASSERT_NE(d, nullptr) << unaligned_debug(result.unaligned);
  EXPECT_EQ(d->count, detail::POSITIONAL_CHANGE_CAP + 1);
  EXPECT_TRUE(std::holds_alternative<ListingCap::Count>(d->over.value()));
  EXPECT_TRUE(result.changes().empty());
}

TEST(diff_cmd, test_render_reference_frames_are_labelled) {
  // `-` and `+` numbers come from different files; the legend appears
  // only when the output actually mixes them.
  auto [mixed, mixed_code] =
      render_file_diff("a.txt", "b.txt", "x\nAAAAAAAA\n", "NEW\nx\nZZZZZZZZ\n");
  EXPECT_TRUE(rtk::str::contains(mixed, "(- = file 1; + = file 2)")) << "got:\n" << mixed;

  auto [modified_only, modified_code] =
      render_file_diff("a.txt", "b.txt", "a: 1\n", "a: 2\n");
  EXPECT_FALSE(rtk::str::contains(modified_only, "; + = "))
      << "no legend when nothing mixes frames, got:\n" << modified_only;
}

TEST(diff_cmd, test_render_frame_legend_covers_added_beside_modified) {
  // `+` is numbered in file2 and `~` in file1, so the two mix frames just
  // as `-` and `+` do. Gating the legend on a `-` being present left this
  // shape bare: `value = alpha2` is at line 5 of b.txt, not the 4 the `~`
  // shows, and nothing said which file the number belonged to.
  auto [out, code] = render_file_diff("a.txt", "b.txt", "a\nb\nc\nvalue = alpha\n",
                                     "a\nEXTRA\nb\nc\nvalue = alpha2\n");

  EXPECT_TRUE(rtk::str::contains(out, "(~ = file 1; + = file 2)"))
      << "an insertion above a modification mixes frames, got:\n" << out;
}

TEST(diff_cmd, test_render_frame_legend_names_only_the_markers_present) {
  // The legend exists to stop a line-number misread, so one that
  // describes different output than the reader is looking at is worse
  // than none: with no `-` on screen it announced a `-` frame with no
  // lines in it and said nothing about the `~` lines that were there.
  auto [added_and_modified, c1] =
      render_file_diff("a.txt", "b.txt", "a\nb\nc\nvalue = alpha\n", "a\nEXTRA\nb\nc\nvalue = alpha2\n");
  bool any_minus_line = false;
  for (const std::string_view l : rtk::str::lines(added_and_modified)) {
    if (rtk::str::starts_with(l, '-')) any_minus_line = true;
  }
  EXPECT_FALSE(any_minus_line) << "no `-` lines in this shape, got:\n" << added_and_modified;
  EXPECT_FALSE(rtk::str::contains(added_and_modified, "(- "))
      << "the legend must not name an absent frame, got:\n" << added_and_modified;

  // A `-` with no `~`: the legend names the `-` alone.
  auto [added_and_removed, c2] =
      render_file_diff("a.txt", "b.txt", "a\nb\nzzzz\n", "a\nEXTRA\nb\nqqqq\n");
  EXPECT_TRUE(rtk::str::contains(added_and_removed, "(- = file 1; + = file 2)"))
      << "got:\n" << added_and_removed;

  // Both frames on screen: the legend names both.
  auto [all_three, c3] = render_file_diff("a.txt", "b.txt", "a\nb\nzzzz\nvalue = alpha\n",
                                         "a\nEXTRA\nb\nqqqq\nvalue = alpha2\n");
  EXPECT_TRUE(rtk::str::contains(all_three, "(-,~ = file 1; + = file 2)"))
      << "got:\n" << all_three;
}

TEST(diff_cmd, test_render_added_only_needs_no_frame_legend) {
  // Every listed line comes from file2. One frame, no note.
  auto [out, code] = render_file_diff("a.txt", "b.txt", "a\nb\n", "a\nNEW\nb\n");

  EXPECT_TRUE(rtk::str::contains(out, "+   2 NEW")) << "got:\n" << out;
  EXPECT_FALSE(rtk::str::contains(out, "; + = ")) << "one frame needs no legend, got:\n" << out;
}

TEST(diff_cmd, test_compute_diff_aligned_script_past_the_count_cap_refuses) {
  // The listing path the band made reachable. One line against 60,000
  // sharing a line in the middle aligns cheaply — the window stays three
  // diagonals wide — and would then build 59,999 changes, 11x
  // `POSITIONAL_CHANGE_CAP`, from an input the empty-file case refuses at
  // the same size for free.
  std::vector<std::string> a_v{"SHARED"};
  std::vector<std::string> b_lines;
  for (size_t i = 0; i < 60000; ++i) {
    b_lines.push_back(i == 30000 ? "SHARED" : fmt::format("x{}", i));
  }

  const DiffResult result = detail::compute_diff(views(a_v), views(b_lines));
  ASSERT_TRUE(result.unaligned.has_value());
  const auto* e = std::get_if<Unaligned::EditScript>(&result.unaligned->value());
  ASSERT_NE(e, nullptr) << unaligned_debug(result.unaligned);
  EXPECT_EQ(e->removed, 0u);
  EXPECT_EQ(e->added, 59999u);
  EXPECT_TRUE(std::holds_alternative<ListingCap::Count>(e->over.value()));
  EXPECT_TRUE(result.changes().empty());
}

TEST(diff_cmd, test_aligned_script_over_the_count_cap_is_never_materialised) {
  // The count budget is spent before the script exists. `myers_ops` knows
  // the edit distance the moment it reaches the end, so the cheap-to-
  // answer shape — one line against 60,000, which the band aligns in a
  // three-diagonal window — refuses there rather than cloning 59,999
  // lines into an `Op` vector it is about to throw away.
  std::vector<std::string> a_v{"SHARED"};
  std::vector<std::string> b_lines;
  for (size_t i = 0; i < 60000; ++i) {
    b_lines.push_back(i == 30000 ? "SHARED" : fmt::format("x{}", i));
  }

  const MyersOps result = detail::myers_ops(views(a_v), views(b_lines));
  const auto* ok = std::get_if<Aligned>(&result);
  ASSERT_NE(ok, nullptr) << "the band must reach this pair, gave up at d = " << std::get<size_t>(result);
  const auto* too_many = std::get_if<Aligned::TooManySteps>(&ok->value());
  if (too_many == nullptr) {
    ADD_FAILURE() << "built a "
                  << std::get<Aligned::Script>(ok->value()).ops.size()
                  << "-step script it cannot list";
    return;
  }
  EXPECT_EQ(too_many->removed, 0u);
  EXPECT_EQ(too_many->added, 59999u);
}

TEST(diff_cmd, test_listing_cap_counts_positions_not_rendered_lines) {
  // `POSITIONAL_CHANGE_CAP` bounds differing positions, and a position
  // whose two texts share no characters renders as a `-` and a `+`. The
  // constant's own comment has to say that: at exactly the cap the output
  // is twice its value, which reads as a broken bound if the cap is
  // documented as a line count.
  // Disjoint character sets, so `similarity` can never rate a pair as
  // `Modified` and fold two rendered lines back into one.
  const auto encode = [](size_t i, std::string_view alphabet) {
    std::string out;
    for (const char d : fmt::format("{}", i)) out.push_back(alphabet[static_cast<size_t>(d - '0')]);
    return out;
  };
  std::string content1, content2;
  for (size_t i = 0; i < detail::POSITIONAL_CHANGE_CAP; ++i) {
    content1 += fmt::format("{}\n", encode(i, "abcdefghij"));
    content2 += fmt::format("{}\n", encode(i, "PQRSTUVWXY"));
  }

  const DiffResult diff = changes_of(content1, content2);
  EXPECT_FALSE(diff.unaligned.has_value()) << "exactly at the cap is admitted";
  EXPECT_EQ(diff.added, detail::POSITIONAL_CHANGE_CAP);
  EXPECT_EQ(diff.removed, detail::POSITIONAL_CHANGE_CAP);
  EXPECT_EQ(diff.modified, 0u);
  EXPECT_EQ(rtk::str::lines(detail::format_diff_changes(diff)).size(),
            2 * detail::POSITIONAL_CHANGE_CAP)
      << "each differing position renders two lines";
}

TEST(diff_cmd, test_compute_diff_aligned_script_past_the_byte_cap_refuses) {
  // Two changes, past the byte budget. A count cap alone would pass this
  // and clone 2.2MB twice on the way to the render.
  const std::string big1 = rtk::str::repeat("x", 1100000);
  const std::string big2 = rtk::str::repeat("y", 1100000);
  std::vector<std::string> a_v{"head", big1, "tail"};
  std::vector<std::string> b_v{"head", big2, "tail"};

  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  ASSERT_TRUE(result.unaligned.has_value());
  const auto* e = std::get_if<Unaligned::EditScript>(&result.unaligned->value());
  ASSERT_NE(e, nullptr) << unaligned_debug(result.unaligned);
  EXPECT_EQ(e->removed, 1u);
  EXPECT_EQ(e->added, 1u);
  const auto* bytes = std::get_if<ListingCap::Bytes>(&e->over.value());
  ASSERT_NE(bytes, nullptr);
  EXPECT_EQ(bytes->bytes, 2200000u);
  EXPECT_TRUE(result.changes().empty());
}

TEST(diff_cmd, test_render_edit_script_over_cap_states_both_sides) {
  // Both counts, because the script knows both exactly and one figure
  // would not: the runs have not been paired, and a pairing turns two
  // steps into either one `~` or one `-` plus one `+`.
  const std::string content1 = "SHARED\n";
  std::string content2;
  for (size_t i = 0; i < 60000; ++i) {
    content2 += i == 30000 ? "SHARED\n" : fmt::format("x{}\n", i);
  }
  auto [out, code] = render_file_diff("a.txt", "b.txt", content1, content2);

  EXPECT_EQ(code, 1);
  EXPECT_TRUE(rtk::str::contains(out, "0 lines changed in a.txt, 59999 lines changed in b.txt"))
      << "got:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "rtk bypass diff")) << "got:\n" << out;
  EXPECT_LE(rtk::str::lines(out).size(), 2u)
      << "the refusal must not grow with the input, got:\n" << out;
}

TEST(diff_cmd, test_compute_diff_moderately_changed_file_still_aligns) {
  // An 18%-changed 2,000-line file. One inserted line makes the lengths
  // unequal, which removes the positional fallback, so an aligner that
  // gives up here lists nothing at all. The trace budget has to reach
  // further than the listing budget refuses at, or the refusal is a cliff.
  std::vector<std::string> a_lines, b_lines;
  for (size_t i = 0; i < 2000; ++i) a_lines.push_back(fmt::format("line {}", i));
  b_lines = a_lines;
  for (size_t i = 0; i < 360; ++i) b_lines[i] = fmt::format("{} EDITED", b_lines[i]);
  b_lines.insert(b_lines.begin() + 1500, "INSERTED");

  const DiffResult result = detail::compute_diff(views(a_lines), views(b_lines));
  EXPECT_FALSE(result.unaligned.has_value()) << "must still align";
  EXPECT_EQ(result.modified, 360u);
  EXPECT_EQ(result.added, 1u);
  EXPECT_EQ(result.removed, 0u);
}

TEST(diff_cmd, test_compute_diff_scattered_rewrites_align_to_about_seven_hundred) {
  // What `MAX_TRACE_CELLS` is really choosing, pinned so a change to the
  // constant has to restate it. Scattered in-place rewrites in a file far
  // longer than the change get the full diagonal window, which is the
  // worst case for the trace.
  std::vector<std::string> base;
  for (size_t i = 0; i < 10000; ++i) base.push_back(fmt::format("line {}", i));
  const auto rewrite = [&base](size_t count) {
    std::vector<std::string> b = base;
    for (size_t i = 0; i < count; ++i) b[i * 9] = fmt::format("line {} EDITED", i * 9);
    return b;
  };

  const std::vector<std::string_view> a = views(base);

  const std::vector<std::string> under = rewrite(700);
  const DiffResult aligned = detail::compute_diff(a, views(under));
  EXPECT_FALSE(aligned.positional) << "700 rewrites must still align";
  EXPECT_EQ(aligned.modified, 700u);

  const std::vector<std::string> over = rewrite(720);
  const DiffResult fell_back = detail::compute_diff(a, views(over));
  EXPECT_TRUE(fell_back.positional)
      << "past the budget equal lengths pair by position rather than listing nothing";
}

TEST(diff_cmd, test_render_positional_fallback_has_no_frame_legend) {
  // `positional_changes` numbers both halves of a dissimilar pair from
  // the same position, so there is one frame. The legend would tell the
  // reader to read two identical numbers as belonging to different files.
  std::string content1, content2;
  for (size_t i = 0; i < 2400; ++i) {
    content1 += fmt::format("aaa{}\n", i);
    content2 += fmt::format("zzz{}\n", i);
  }
  auto [out, code] = render_file_diff("a.txt", "b.txt", content1, content2);

  EXPECT_TRUE(rtk::str::contains(out, "paired by line position")) << "got:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "-   1 aaa0")) << "got:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "+   1 zzz0")) << "got:\n" << out;
  EXPECT_FALSE(rtk::str::contains(out, "; + = ")) << "one frame needs no legend, got:\n" << out;
}

TEST(diff_cmd, test_compute_diff_two_far_apart_edits_still_align) {
  // The cap is on the amount of change, not on the span between the
  // first and last edit. Two 2100-line files differing at lines 5 and
  // 2095 have a 2091-line changed region and an edit distance of 4.
  std::vector<std::string> a_lines, b_lines;
  for (size_t i = 0; i < 2100; ++i) a_lines.push_back(fmt::format("line {}", i));
  b_lines = a_lines;
  b_lines[4] = "line 4 EDITED";
  b_lines[2094] = "line 2094 EDITED";

  const DiffResult result = detail::compute_diff(views(a_lines), views(b_lines));
  EXPECT_FALSE(result.unaligned.has_value()) << "two edits must not exhaust the aligner";
  EXPECT_EQ(result.modified, 2u) << "both edits are in-place rewrites";
  EXPECT_EQ(result.added, 0u);
  EXPECT_EQ(result.removed, 0u);

  std::vector<size_t> lines;
  for (const DiffChange& c : result.changes()) {
    if (const auto* m = std::get_if<DiffChange::Modified>(&c.value())) lines.push_back(m->line1);
  }
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[0], 5u) << "line numbers, not region offsets";
  EXPECT_EQ(lines[1], 2095u) << "line numbers, not region offsets";
}

TEST(diff_cmd, test_compute_diff_past_edit_distance_cap_reports_a_region_not_counts) {
  // Wholly different middles of unequal length, so neither the aligner
  // nor the positional fallback applies. The counts stay zero rather
  // than restating the region span as if it had been measured.
  std::vector<std::string> a_lines, b_lines;
  for (size_t i = 0; i < 2001; ++i) a_lines.push_back(fmt::format("a{}", i));
  for (size_t i = 0; i < 2002; ++i) b_lines.push_back(fmt::format("b{}", i));

  const DiffResult result = detail::compute_diff(views(a_lines), views(b_lines));
  ASSERT_TRUE(result.unaligned.has_value());
  const auto* r = std::get_if<Unaligned::RegionBounds>(&result.unaligned->value());
  ASSERT_NE(r, nullptr) << unaligned_debug(result.unaligned);
  EXPECT_EQ(r->differing_floor, 705u);
  EXPECT_EQ(r->first, 1u);
  EXPECT_EQ(r->last1, 2001u);
  EXPECT_EQ(r->last2, 2002u);
  EXPECT_EQ(result.added, 0u);
  EXPECT_EQ(result.removed, 0u);
  EXPECT_EQ(result.modified, 0u);
  EXPECT_TRUE(result.changes().empty());
}

TEST(diff_cmd, test_render_far_apart_edits_reports_two_changes_not_a_region) {
  // The shape the positional compare on develop got right, and that a
  // size-keyed cap would have turned into a confident "+2091 / -2091".
  std::string content1, content2;
  for (size_t i = 0; i < 2100; ++i) {
    content1 += fmt::format("line {}\n", i);
    if (i == 4) {
      content2 += "line 4 EDITED\n";
    } else if (i == 2094) {
      content2 += "line 2094 EDITED\n";
    } else {
      content2 += fmt::format("line {}\n", i);
    }
  }
  auto [out, code] = render_file_diff("a.txt", "b.txt", content1, content2);

  EXPECT_EQ(code, 1);
  EXPECT_TRUE(rtk::str::contains(out, "~   5 line 4 → line 4 EDITED")) << "got:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "~2095 line 2094 → line 2094 EDITED")) << "got:\n" << out;
  EXPECT_EQ(rtk::str::lines(out).size(), 2u) << "two changes, nothing else, got:\n" << out;
  EXPECT_FALSE(rtk::str::contains(out, "2091")) << "region size must not appear, got:\n" << out;
}

TEST(diff_cmd, test_render_past_edit_distance_cap_names_the_region_as_a_region) {
  std::string content1, content2;
  for (size_t i = 0; i < 2001; ++i) content1 += fmt::format("a{}\n", i);
  for (size_t i = 0; i < 2002; ++i) content2 += fmt::format("b{}\n", i);
  auto [out, code] = render_file_diff("a.txt", "b.txt", content1, content2);

  EXPECT_EQ(code, 1);
  EXPECT_TRUE(rtk::str::contains(
      out, "differences fall between lines 1-2001 of a.txt and 1-2002 of b.txt"))
      << "got:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "too different to align")) << "got:\n" << out;
  EXPECT_FALSE(rtk::str::contains(out, "added")) << "no count is claimed, got:\n" << out;
  EXPECT_FALSE(rtk::str::contains(out, "text matches")) << "got:\n" << out;
}

TEST(diff_cmd, test_crlf_line_numbers_ignores_an_unterminated_tail) {
  // A file ending in a bare `\r` has no newline there, so that `\r` is
  // content rather than half a CRLF terminator.
  const std::vector<size_t> a = detail::crlf_line_numbers("x\r\ny\r");
  ASSERT_EQ(a.size(), 1u);
  EXPECT_EQ(a[0], 1u);
  EXPECT_TRUE(detail::crlf_line_numbers("x\ny\r").empty());
  const std::vector<size_t> c = detail::crlf_line_numbers("a\r\nb\r\n");
  ASSERT_EQ(c.size(), 2u);
  EXPECT_EQ(c[0], 1u);
  EXPECT_EQ(c[1], 2u);

  auto [out, code] = render_file_diff("a.txt", "b.txt", "x\r\ny\r", "x\ny\r");
  EXPECT_TRUE(rtk::str::contains(out, "1 CRLF vs 0 CRLF")) << "got:\n" << out;
}


TEST(diff_cmd, test_invisible_difference_message_survives_on_a_one_line_pair) {
  // The message has a floor of its own — its shortest form is ~20 tokens —
  // and a fixed allowance above raw sat under it, so a one-line pair lost
  // the message 90% of the time and printed two indistinguishable blobs
  // instead. The message is shown whenever the case arises: it competes
  // with no change list, and the raw fallback answers worse at any size.
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"alpha\nbeta", "alpha\r\nbeta\r\n"},
      {"a\n", "a"},
      {"a\r\nb\n", "a\nb\r\n"},
      {"x\n", "x\r\n"},
  };
  for (const auto& [content1, content2] : cases) {
    auto [shown, code] = shown_for("n1", "n2", content1, content2);
    EXPECT_EQ(code, 1);
    EXPECT_TRUE(rtk::str::contains(shown, "whitespace or line endings"))
        << rtk::str::debug(content1) << " vs " << rtk::str::debug(content2)
        << " must explain the difference, got:\n" << shown;
    EXPECT_FALSE(rtk::str::contains(shown, "\n---\n"))
        << rtk::str::debug(content1) << " vs " << rtk::str::debug(content2)
        << " must not print the two blobs, got:\n" << shown;
  }
}

TEST(diff_cmd, test_invisible_difference_message_is_independent_of_path_length) {
  // The caller typed both paths, so their length says nothing about
  // whether the diagnostic is worth showing.
  const std::string content1 = "a,b\nc,d\ne,f\n";
  const std::string content2 = "a,b\r\nc,d\r\ne,f\r\n";
  auto [shown, code] = shown_for("/home/user/projects/rtk/tests/fixtures/expected_output.csv",
                                "/home/user/projects/rtk/tests/fixtures/actual_output.csv",
                                content1, content2);
  EXPECT_TRUE(rtk::str::contains(shown, "0 CRLF vs 3 CRLF")) << "got:\n" << shown;
}

TEST(diff_cmd, test_describe_invisible_difference_never_prints_equal_byte_counts) {
  // Same CRLF count on both sides, different placement. The old fallback
  // printed "5 vs 5 bytes", which reads as "no difference at all".
  auto [out, code] = render_file_diff("a.txt", "b.txt", "a\r\nb\n", "a\nb\r\n");

  EXPECT_EQ(code, 1);
  EXPECT_FALSE(rtk::str::contains(out, "5 vs 5 bytes")) << "got:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "1 CRLF on each side, first differing at line 1"))
      << "got:\n" << out;
}

// --- classic diff fallback, baseline and guard routing ---

TEST(diff_cmd, test_never_worse_fallback_is_a_classic_diff) {
  // Three appended lines: classic prints one header and a two-byte
  // prefix per line, the condensed render a six-byte one, so the guard
  // hands back the classic diff rather than the two files.
  const FileComparison comparison =
      detail::compare_files("keep\n", "keep\nnew 1\nnew 2\nnew 3\n");
  const std::string fallback = detail::classic_fallback(comparison);
  auto [rendered, code] = detail::render_diff(rtk::Path("before"), rtk::Path("after"), comparison);
  const std::string_view shown = detail::select_file_diff_output(comparison, fallback, "", rendered);

  EXPECT_EQ(code, 1);
  EXPECT_GT(rendered.size(), fallback.size()) << "fixture must make classic the smaller output";
  EXPECT_EQ(shown, "1a2,4\n> new 1\n> new 2\n> new 3\n");
}

TEST(diff_cmd, test_tracking_baseline_never_books_a_loss) {
  // Two unrelated files: the classic diff carries both of them plus the
  // "< " / "> " markers, so it is bigger than a plain dump. Measuring
  // against the dump used to record negative savings.
  std::string content1, content2;
  for (size_t i = 0; i < 40; ++i) {
    content1 += fmt::format("old line {}\n", i);
    content2 += fmt::format("brand new content {}\n", i);
  }
  const std::string both_files = fmt::format("{}\n---\n{}", content1, content2);

  const FileComparison comparison = detail::compare_files(content1, content2);
  const std::string fallback = detail::classic_fallback(comparison);
  auto [rendered, code] =
      detail::render_diff(rtk::Path("a"), rtk::Path("b"), comparison);
  const std::string_view shown =
      detail::select_file_diff_output(comparison, fallback, both_files, rendered);
  const std::string_view baseline = detail::tracking_baseline(fallback, both_files, shown);

  EXPECT_GE(core::tracking::estimate_tokens(baseline), core::tracking::estimate_tokens(shown))
      << "baseline " << core::tracking::estimate_tokens(baseline) << " < shown "
      << core::tracking::estimate_tokens(shown) << " would record negative savings";
}

TEST(diff_cmd, test_tracking_baseline_identical_files_use_both_files) {
  const std::string both_files = "a: 1\nb: 2\n\n---\na: 1\nb: 2\n";
  const std::string shown = "[ok] Files are identical\n";

  EXPECT_EQ(detail::tracking_baseline("", both_files, shown), both_files)
      << "identical files should still measure against the dump";
}

TEST(diff_cmd, test_tracking_baseline_empty_files_do_not_book_a_loss) {
  // Both files empty: the dump is shorter than the verdict line.
  const std::string shown = "[ok] Files are identical\n";

  EXPECT_EQ(detail::tracking_baseline("", "\n---\n", shown), shown);
}

TEST(diff_cmd, test_identical_files_keep_the_success_message) {
  const FileComparison comparison = detail::compare_files("same\n", "same\n");
  const std::string rendered = "[ok] Files are identical\n";

  EXPECT_EQ(detail::select_file_diff_output(comparison, "", "", rendered), rendered);
}

TEST(diff_cmd, test_classic_diff_covers_modified_line_boundary_cases) {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"alpha beta gamma delta", "alpha beta XXXXX delta"},
      {"alpha beta gamma", "alpha beta"},
      {"alpha beta gamma delta", "XXXXX beta gamma delta"},
  };
  for (const auto& [old_line, new_line] : cases) {
    const DiffResult diff = changes_of(fmt::format("{}\n", old_line), fmt::format("{}\n", new_line));
    const std::string fallback = detail::format_classic_diff(diff);

    EXPECT_TRUE(rtk::str::contains(fallback, fmt::format("< {}", old_line))) << "got:\n" << fallback;
    EXPECT_TRUE(rtk::str::contains(fallback, fmt::format("> {}", new_line))) << "got:\n" << fallback;
  }
}

TEST(diff_cmd, test_classic_diff_groups_a_replacement_after_a_shift) {
  // The `-`/`+` halves of a replacement carry different line numbers once
  // an insertion has shifted the two files apart. Grouping them by equal
  // line numbers degrades every replacement past the shift into a
  // separate `NdM` plus `NaM`: still well-formed, still wrong about what
  // changed together.
  const std::string content1 = "keep\nalpha beta\n";
  const std::string content2 = "INSERTED\nkeep\nzzzz yyyy\n";
  const DiffResult diff = changes_of(content1, content2);
  const std::string fallback = detail::format_classic_diff(diff);

  EXPECT_TRUE(rtk::str::contains(fallback, "2c3"))
      << "replacement must group as one change hunk, got:\n" << fallback;
  EXPECT_TRUE(rtk::str::contains(fallback, "< alpha beta")) << "got:\n" << fallback;
  EXPECT_TRUE(rtk::str::contains(fallback, "> zzzz yyyy")) << "got:\n" << fallback;
  // The insertion is anchored in file1 and ranged in file2.
  EXPECT_TRUE(rtk::str::contains(fallback, "0a1")) << "got:\n" << fallback;
}

TEST(diff_cmd, test_classic_diff_anchors_a_deletion_in_file2) {
  // `NdM` names the file2 line the deleted text would have followed. With
  // one frame for both files that anchor drifts by every earlier
  // insertion.
  const std::string content1 = "a\nGONE\nb\n";
  const std::string content2 = "NEW\na\nb\n";
  const DiffResult diff = changes_of(content1, content2);
  const std::string fallback = detail::format_classic_diff(diff);

  EXPECT_TRUE(rtk::str::contains(fallback, "0a1")) << "got:\n" << fallback;
  EXPECT_TRUE(rtk::str::contains(fallback, "2d2")) << "got:\n" << fallback;
  EXPECT_TRUE(rtk::str::contains(fallback, "< GONE")) << "got:\n" << fallback;
}

TEST(diff_cmd, test_over_cap_comparison_is_not_reported_as_identical) {
  // An empty change list is not a synonym for "identical". Every refusal
  // to build a listing produces one, and routing those through the
  // identical branch reports two wholly different files as the same, with
  // exit 0 — the bug this module exists to close.
  std::string content1, content2;
  for (size_t i = 0; i < 60000; ++i) {
    content1 += fmt::format("a{}\n", i);
    content2 += fmt::format("b{}\n", i);
  }
  const std::string both_files = fmt::format("{}\n---\n{}", content1, content2);

  const FileComparison comparison = detail::compare_files(content1, content2);
  const std::string fallback = detail::classic_fallback(comparison);
  auto [rendered, code] =
      detail::render_diff(rtk::Path("a.txt"), rtk::Path("b.txt"), comparison);
  const std::string_view shown =
      detail::select_file_diff_output(comparison, fallback, both_files, rendered);

  EXPECT_EQ(code, 1) << "files that differ must exit 1";
  EXPECT_FALSE(rtk::str::contains(shown, "identical"))
      << "over-cap comparison reported as identical:\n" << shown;
  EXPECT_TRUE(rtk::str::contains(shown, "lines differ")) << "got:\n" << shown;
  EXPECT_LT(shown.size(), both_files.size()) << "the refusal must not fall back to the dump";
}

TEST(diff_cmd, test_invisible_difference_is_not_reported_as_identical) {
  const FileComparison comparison = detail::compare_files("x\r\ny\r\n", "x\ny\n");
  const std::string fallback = detail::classic_fallback(comparison);
  auto [rendered, code] =
      detail::render_diff(rtk::Path("a.txt"), rtk::Path("b.txt"), comparison);

  EXPECT_EQ(code, 1);
  EXPECT_TRUE(fallback.empty()) << "no classic diff exists here";
  EXPECT_EQ(detail::select_file_diff_output(comparison, fallback, "x\r\ny\r\n\n---\nx\ny\n",
                                            rendered),
            rendered)
      << "an affordable invisible-difference message survives the guard";
}


// --- region grouping, pairing, script size, trace accounting, chrome ---

TEST(diff_cmd, test_classic_diff_groups_a_region_as_one_hunk) {
  // Two lines replaced by three. GNU prints one `2,3c2,4`; rendering the
  // pairing split it into a `2,3c2,3` plus a `3a4`, which asserts a
  // correspondence the classic format cannot carry.
  const DiffResult diff = changes_of("ctx\nA\nB\nend\n", "ctx\nX\nY\nZ\nend\n");
  EXPECT_EQ(detail::format_classic_diff(diff), "2,3c2,4\n< A\n< B\n---\n> X\n> Y\n> Z\n");
}

TEST(diff_cmd, test_classic_diff_is_independent_of_the_pairing) {
  // A rewrite next to a pure insertion in the same region: whichever new
  // line the `~` pairs with, the hunk is the region.
  const DiffResult diff = changes_of("ctx\nvalue = 1\nend\n", "ctx\nvalue = 9\nvalue = 2\nend\n");
  EXPECT_EQ(detail::format_classic_diff(diff), "2c2,3\n< value = 1\n---\n> value = 9\n> value = 2\n");
}

TEST(diff_cmd, test_pairing_is_by_similarity_not_position) {
  // An insertion at the head of the run shifted every positional pair,
  // so `total` was reported as rewritten into the inserted `offset` line
  // while its real rewrite listed as an unrelated addition. The threshold
  // cannot repair that — both candidates clear 0.5 — only the rule can.
  const std::string old_line = "let total = compute(x);";
  const std::string inserted = "let count = compute(z);";
  const std::string rewritten = "let total = compute(x, y);";
  EXPECT_GT(detail::similarity(old_line, inserted), detail::REWRITE_SIMILARITY);
  EXPECT_LT(detail::similarity(old_line, inserted), detail::similarity(old_line, rewritten));

  const std::string content1 = fmt::format("ctx\n{}\nend\n", old_line);
  const std::string content2 = fmt::format("ctx\n{}\n{}\nend\n", inserted, rewritten);
  const DiffResult diff = changes_of(content1, content2);
  EXPECT_EQ(diff.added, 1u);
  EXPECT_EQ(diff.removed, 0u);
  EXPECT_EQ(diff.modified, 1u);
  auto [listed, code] = render_file_diff("a.txt", "b.txt", content1, content2);
  EXPECT_TRUE(rtk::str::contains(listed, fmt::format("~   2 {} → {}", old_line, rewritten)))
      << "got:\n" << listed;
  EXPECT_TRUE(rtk::str::contains(listed, fmt::format("+   2 {}", inserted))) << "got:\n" << listed;
}

TEST(diff_cmd, test_pairing_tie_breaks_toward_the_diagonal) {
  // `value = 1` scores 0.78 against both `value = 9` and `value = 2`:
  // a character-set metric cannot tell them apart, so the nearer position
  // decides and the result is stated as a pairing rule, not an accident.
  const std::vector<std::pair<size_t, size_t>> pairs =
      detail::pair_rewrites(strings({"value = 1"}), strings({"value = 9", "value = 2"}));
  ASSERT_EQ(pairs.size(), 1u);
  EXPECT_EQ(pairs[0].first, 0u);
  EXPECT_EQ(pairs[0].second, 0u);
}

TEST(diff_cmd, test_pairing_takes_the_best_score_first) {
  // Two deletions, two insertions, the better match for the first
  // deletion sitting second. Greedy-by-score pairs each with its own
  // rewrite; positional pairing would have crossed them.
  const std::vector<std::pair<size_t, size_t>> pairs = detail::pair_rewrites(
      strings({"let alpha = 1;", "fn beta_gamma() {}"}),
      strings({"fn beta_gamma_delta() {}", "let alpha = 2;"}));
  ASSERT_EQ(pairs.size(), 2u);
  EXPECT_EQ(pairs[0].first, 0u);
  EXPECT_EQ(pairs[0].second, 1u);
  EXPECT_EQ(pairs[1].first, 1u);
  EXPECT_EQ(pairs[1].second, 0u);
}

TEST(diff_cmd, test_pairing_leaves_dissimilar_lines_unpaired) {
  const std::vector<std::pair<size_t, size_t>> pairs =
      detail::pair_rewrites(strings({"aaaa"}), strings({"zzzz"}));
  EXPECT_TRUE(pairs.empty());
}

TEST(diff_cmd, test_pairing_past_the_cell_cap_falls_back_to_position) {
  // 17 x 17 is over the cap. Every line pairs with its positional twin,
  // which is right for an in-place rewrite of a block.
  std::vector<std::string> old_lines, new_lines;
  for (size_t i = 0; i < 17; ++i) {
    old_lines.push_back(fmt::format("line {} = {};", i, i));
    new_lines.push_back(fmt::format("line {} = {};", i, i + 1));
  }
  EXPECT_GT(old_lines.size() * new_lines.size(), detail::PAIRING_CELL_CAP);
  const std::vector<std::pair<size_t, size_t>> pairs = detail::pair_rewrites(old_lines, new_lines);
  ASSERT_EQ(pairs.size(), 17u);
  for (size_t i = 0; i < 17; ++i) {
    EXPECT_EQ(pairs[i].first, i);
    EXPECT_EQ(pairs[i].second, i);
  }
}

TEST(diff_cmd, test_script_size_tracks_the_change_not_the_file) {
  // A million-line pair with three rewrites used to carry one `Keep` per
  // matched line — 45MB of separators. A run-length `Keep` makes the
  // script a handful of entries whatever the file's length.
  std::vector<std::string> a_lines, b_lines;
  for (size_t i = 0; i < 100000; ++i) a_lines.push_back(fmt::format("line {}", i));
  b_lines = a_lines;
  for (const size_t i : {size_t{10}, size_t{50000}, size_t{99990}}) {
    b_lines[i] = fmt::format("line {} EDITED", i);
  }

  // Trim leaves the middle from line 11 to line 99,991; the script over
  // it is 3 deletions, 3 insertions and the 2 matched runs between them.
  const std::vector<std::string_view> a_mid = views(a_lines);
  const std::vector<std::string_view> b_mid = views(b_lines);
  const std::vector<std::string_view> a_slice(a_mid.begin() + 10, a_mid.begin() + 99991);
  const std::vector<std::string_view> b_slice(b_mid.begin() + 10, b_mid.begin() + 99991);
  const MyersOps result = detail::myers_ops(a_slice, b_slice);
  const auto* ok = std::get_if<Aligned>(&result);
  ASSERT_NE(ok, nullptr) << "three rewrites must align";
  const auto* script = std::get_if<Aligned::Script>(&ok->value());
  ASSERT_NE(script, nullptr) << "three rewrites must align";
  EXPECT_LE(script->ops.size(), 8u) << "script must not scale with the file, got "
                                    << script->ops.size();
  size_t kept = 0;
  for (const Op& op : script->ops) {
    if (const auto* keep = std::get_if<Op::Keep>(&op.value())) kept += keep->run;
  }
  EXPECT_EQ(kept, 99981u - 3) << "every matched line is in exactly one run";

  const DiffResult diff = detail::compute_diff(a_mid, b_mid);
  EXPECT_EQ(diff.added, 0u);
  EXPECT_EQ(diff.removed, 0u);
  EXPECT_EQ(diff.modified, 3u);
}

TEST(diff_cmd, test_trace_budget_charges_per_round_overhead) {
  // One line against 250,000 sharing a line in the middle: a three-slot
  // window per round, so the snapshots alone are 750,000 cells and would
  // fit. Each round also stores its first diagonal and its length, and
  // those are charged too, so the budget runs out around round 200,000 —
  // when the trace really is `MAX_TRACE_CELLS` `i32`s and not several
  // times that in per-round allocations.
  std::vector<std::string> b_lines;
  for (size_t i = 0; i < 250000; ++i) {
    b_lines.push_back(i == 125000 ? "KEEP" : fmt::format("ins {}", i));
  }

  std::vector<std::string> a_v{"KEEP"};
  const MyersOps result = detail::myers_ops(views(a_v), views(b_lines));
  const auto* d = std::get_if<size_t>(&result);
  ASSERT_NE(d, nullptr) << "250,000 rounds must exceed the trace budget";
  const size_t per_round = 3 + detail::TRACE_ROUND_OVERHEAD;
  const size_t expected = detail::MAX_TRACE_CELLS / per_round;
  EXPECT_LE(*d > expected ? *d - expected : expected - *d, 2u)
      << "gave up at round " << *d << ", expected ~" << expected;
}

TEST(diff_cmd, test_render_has_no_header_and_no_blank_line) {
  // The framing cost more than the change list saved on agent-sized
  // diffs: the header echoed two paths the caller typed, the blank line
  // bought nothing. What is left is the counts line and the listing.
  auto [out, code] = render_file_diff("a.txt", "b.txt", "a\nb\n", "a\nNEW\nb\n");
  EXPECT_EQ(code, 1);
  EXPECT_EQ(out, "+   2 NEW\n");
}

TEST(diff_cmd, test_render_beats_classic_diff_on_a_small_edit) {
  // The reason the chrome went: a one-line rewrite in a short file is the
  // diff an agent produces all day, and the condensed render has to win
  // it or `never_worse` hands back the classic diff every time.
  std::string content1;
  for (size_t i = 0; i < 40; ++i) content1 += fmt::format("line {} = {};\n", i, i);
  const std::string content2 = rtk::str::replace(content1, "line 20 = 20;", "line 20 = 21;");
  const FileComparison comparison = detail::compare_files(content1, content2);
  const std::string fallback = detail::classic_fallback(comparison);
  auto [rendered, code] = detail::render_diff(rtk::Path("a.txt"), rtk::Path("b.txt"), comparison);

  EXPECT_EQ(rendered, "~  21 line 20 = 20; → line 20 = 21;\n");
  EXPECT_LT(rendered.size(), fallback.size())
      << "condensed " << rendered.size() << " bytes must beat classic " << fallback.size()
      << " bytes:\n" << rendered << "\n" << fallback;
}

TEST(diff_cmd, test_render_counts_line_appears_once_the_listing_is_long) {
  std::string content1;
  for (size_t i = 0; i < 100; ++i) content1 += fmt::format("line {}\n", i);
  const std::string short_one = rtk::str::replace(content1, "line 5\n", "line 5 EDITED\n");
  auto [out, code] = render_file_diff("a.txt", "b.txt", content1, short_one);
  EXPECT_FALSE(rtk::str::contains(out, "modified\n"))
      << "one change needs no summary, got:\n" << out;

  std::string long_one = content1;
  for (size_t i = 0; i < detail::COUNTS_MIN_LISTED_LINES; ++i) {
    long_one = rtk::str::replace(long_one, fmt::format("line {}\n", i * 3),
                                 fmt::format("line {} EDITED\n", i * 3));
  }
  auto [out2, code2] = render_file_diff("a.txt", "b.txt", content1, long_one);
  EXPECT_TRUE(rtk::str::starts_with(
      out2, fmt::format("   +0 added, -0 removed, ~{} modified\n", detail::COUNTS_MIN_LISTED_LINES)))
      << "got:\n" << out2;
}

TEST(diff_cmd, test_render_invisible_difference_is_one_line) {
  auto [out, code] = render_file_diff("a.txt", "b.txt", "x\n", "x\r\n");
  EXPECT_EQ(code, 1);
  EXPECT_EQ(out,
            "files differ only in whitespace or line endings (line endings: 0 CRLF vs 1 CRLF)\n");
}

// --- render_file_diff (issue #2364 regression) ---

TEST(diff_cmd, test_render_modified_only_yaml_not_identical) {
  // "a: 1" vs "a: 2" is classified as modified (similarity > 0.5);
  // the identical check must not ignore modified-only diffs.
  auto [out, code] = render_file_diff("one.yaml", "two.yaml", "a: 1\n", "a: 2\n");
  EXPECT_FALSE(rtk::str::contains(out, "identical"))
      << "modified-only diff reported as identical:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "~   1 a: 1 → a: 2")) << "got:\n" << out;
  EXPECT_EQ(code, 1) << "differing files must exit 1 (diff convention)";
}

TEST(diff_cmd, test_render_crlf_difference_is_not_identical) {
  // `str::lines()` strips a trailing `\r`, so a CRLF-vs-LF file pair used
  // to collapse to identical line vectors and report "[ok] Files are
  // identical" with exit 0. `cmp` says these differ at byte 6.
  auto [out, code] = render_file_diff("a.txt", "b.txt", "keep1\nkeep2\nkeep3\n",
                                     "keep1\r\nkeep2\r\nkeep3\n");
  EXPECT_FALSE(rtk::str::contains(out, "identical"))
      << "CRLF-vs-LF reported as identical:\n" << out;
  EXPECT_EQ(code, 1) << "differing files must exit 1";
  EXPECT_TRUE(rtk::str::contains(out, "0 CRLF vs 2 CRLF")) << "got: " << out;
}

TEST(diff_cmd, test_render_trailing_newline_difference_is_not_identical) {
  // The other thing `lines()` normalizes: the final newline is optional.
  auto [out, code] = render_file_diff("a.txt", "b.txt", "keep1\nkeep2\n", "keep1\nkeep2");
  EXPECT_FALSE(rtk::str::contains(out, "identical"))
      << "trailing-newline diff reported as identical:\n" << out;
  EXPECT_EQ(code, 1);
  EXPECT_TRUE(rtk::str::contains(out, "trailing newline: present vs absent")) << "got: " << out;
}

TEST(diff_cmd, test_render_byte_identical_is_identical) {
  // The guard must not flip the true-identity case to a false positive.
  auto [out, code] = render_file_diff("a.txt", "b.txt", "keep1\nkeep2\n", "keep1\nkeep2\n");
  EXPECT_TRUE(rtk::str::contains(out, "[ok] Files are identical"));
  EXPECT_EQ(code, 0);
}

TEST(diff_cmd, test_render_partial_crlf_matches_reported_repro) {
  // The shape actually observed: a 200-line file where a Windows editor
  // touched 24 lines. Text identical, bytes differ, `cmp` exits 1.
  std::string plain, mixed;
  for (size_t i = 0; i < 200; ++i) {
    plain += fmt::format("line {} content here\n", i);
    mixed += (i >= 50 && i < 74) ? fmt::format("line {} content here\r\n", i)
                                 : fmt::format("line {} content here\n", i);
  }
  EXPECT_NE(plain, mixed) << "fixture must actually differ";

  auto [out, code] = render_file_diff("a.txt", "b.txt", plain, mixed);
  EXPECT_FALSE(rtk::str::contains(out, "identical")) << "got: " << out;
  EXPECT_EQ(code, 1) << "must exit 1 so a `diff` gate fails";
  EXPECT_TRUE(rtk::str::contains(out, "0 CRLF vs 24 CRLF")) << "got: " << out;
}

TEST(diff_cmd, test_render_modified_only_json_not_identical) {
  auto [out, code] = render_file_diff("j1.json", "j2.json", "{\"a\": 1}\n", "{\"a\": 2}\n");
  EXPECT_FALSE(rtk::str::contains(out, "identical"))
      << "modified-only diff reported as identical:\n" << out;
  EXPECT_EQ(code, 1);
}

TEST(diff_cmd, test_render_identical_files_exit_zero) {
  auto [out, code] = render_file_diff("a.yaml", "b.yaml", "a: 1\nb: 2\n", "a: 1\nb: 2\n");
  EXPECT_TRUE(rtk::str::contains(out, "[ok] Files are identical"));
  EXPECT_EQ(code, 0);
}

TEST(diff_cmd, test_render_added_removed_exit_one) {
  auto [out, code] = render_file_diff("t1.txt", "t2.txt", "x\n", "y\n");
  EXPECT_TRUE(rtk::str::contains(out, "-   1 x\n")) << "got:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "+   1 y\n")) << "got:\n" << out;
  EXPECT_EQ(code, 1);
}

/// git's `index` and `similarity index` lines are structure, not prose.
/// Counting one as a dropped line costs nothing on a git-only stream —
/// nothing consults the drop until a GNU echo has been seen — but a stream
/// carrying both producers then bails to raw on a section that parses.
TEST(diff_cmd, git_index_lines_are_structural_in_a_gnu_stream) {
  const std::string mixed =
      "diff -ru a/z.txt b/z.txt\n"
      "--- a/z.txt\t2026-09-08 00:00:00.000000000 +0000\n"
      "+++ b/z.txt\t2026-09-08 00:00:00.000000000 +0000\n"
      "@@ -1 +1 @@\n"
      "-one\n"
      "+two\n"
      "diff --git a/g.txt b/g.txt\n"
      "index 1234567..89abcde 100644\n"
      "--- a/g.txt\n"
      "+++ b/g.txt\n"
      "@@ -1 +1 @@\n"
      "-old\n"
      "+new\n";
  const std::optional<std::string> out = detail::condense_unified_diff_strict(mixed);
  ASSERT_TRUE(out.has_value()) << "both sections parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] b/z.txt")) << "GNU section: " << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] g.txt")) << "git section: " << *out;
}

/// The roots GNU diff was given are what an `Only in <dir>: <file>` line
/// splits on, so a directory holding `: ` keeps its name. Recorded once
/// each, and only when the pair has a root above its shared tail.
TEST(diff_cmd, gnu_roots_are_recorded_once_and_never_empty) {
  std::vector<std::string> set;
  detail::record_gnu_roots(set, "cd1/d: x/f.txt", "cd2/e: y/f.txt");
  ASSERT_EQ(set.size(), 2u);
  EXPECT_EQ(set[0], "cd1/d: x");
  EXPECT_EQ(set[1], "cd2/e: y");

  // Same roots again from a sibling file: still one entry each.
  detail::record_gnu_roots(set, "cd1/d: x/g.txt", "cd2/e: y/g.txt");
  ASSERT_EQ(set.size(), 2u);
  EXPECT_EQ(set[0], "cd1/d: x");
  EXPECT_EQ(set[1], "cd2/e: y");

  // A bare pair has no root above the shared tail, and a trailing slash
  // is not a root of its own.
  std::vector<std::string> bare;
  detail::record_gnu_roots(bare, "f.txt", "f.txt");
  detail::record_gnu_roots(bare, "/f.txt", "/f.txt");
  EXPECT_TRUE(bare.empty()) << debug_of(bare);
}

/// Every fixture is a real capture, so the detectors only ever see
/// well-formed lines there. These are the near misses they must reject:
/// a line one edit away from the shape, which prose can reach.
TEST(diff_cmd, detectors_reject_near_misses) {
  EXPECT_TRUE(detail::is_hg_echo("diff -r 0123456789ab -r 0123456789cd f.txt"));
  EXPECT_TRUE(detail::is_hg_echo("diff -r 0123456789ab f.txt"));
  EXPECT_FALSE(detail::is_hg_echo("diff -r zzzzzzzzzzzz -r 0123456789cd f.txt"));
  EXPECT_FALSE(detail::is_hg_echo("diff -r 0123456789ab -r zzzzzzzzzzzz f.txt"));
  EXPECT_FALSE(detail::is_hg_echo("diff -r 0123456789abcd -r 0123456789cd f.txt"));

  const std::string sha1 = rtk::str::repeat("a", 40);
  EXPECT_TRUE(detail::is_mbox_from(fmt::format("From {} Mon Sep 17 00:00:00 2001", sha1)));
  EXPECT_TRUE(detail::is_mbox_from(
      fmt::format("From {} Mon Sep 17 00:00:00 2001", rtk::str::repeat("b", 64))));
  EXPECT_FALSE(detail::is_mbox_from(
      fmt::format("From {} Mon Sep 17 00:00:00 2001", rtk::str::repeat("z", 40))));
  EXPECT_FALSE(detail::is_mbox_from(fmt::format("From {}", sha1)));
  EXPECT_FALSE(
      detail::is_mbox_from("From the reporter's description this looked like a parser bug, but"));

  EXPECT_TRUE(detail::is_submodule_range("Submodule sub 0123456..89abcde:"));
  EXPECT_TRUE(detail::is_submodule_range("Submodule sub 0123456..89abcde (rewind):"));
  EXPECT_FALSE(detail::is_submodule_range("Submodule sub zzzzzzz..89abcde:"));
  EXPECT_FALSE(detail::is_submodule_range("Submodule sub 0123456..zzzzzzz:"));
  EXPECT_FALSE(detail::is_submodule_range("Submodule sub 01234..89abcde:"));
  EXPECT_FALSE(detail::is_submodule_range("Submodule sub contains modified content"));
}

// --- condense_unified_diff ---

TEST(diff_cmd, test_condense_unified_diff_single_file) {
  const std::string diff =
      "diff --git a/src/main.rs b/src/main.rs\n"
      "--- a/src/main.rs\n"
      "+++ b/src/main.rs\n"
      "@@ -1,3 +1,4 @@\n"
      " fn main() {\n"
      "+    println!(\"hello\");\n"
      "     println!(\"world\");\n"
      " }\n";
  const std::string result = condense_unified_diff(diff);
  EXPECT_TRUE(rtk::str::contains(result, "src/main.rs"));
  EXPECT_TRUE(rtk::str::contains(result, "+1"));
  EXPECT_TRUE(rtk::str::contains(result, "println"));
}

TEST(diff_cmd, test_condense_unified_diff_multiple_files) {
  const std::string diff =
      "diff --git a/a.rs b/a.rs\n"
      "--- a/a.rs\n"
      "+++ b/a.rs\n"
      "@@ -0,0 +1 @@\n"
      "+added line\n"
      "diff --git a/b.rs b/b.rs\n"
      "--- a/b.rs\n"
      "+++ b/b.rs\n"
      "@@ -1 +0,0 @@\n"
      "-removed line\n";
  const std::string result = condense_unified_diff(diff);
  EXPECT_TRUE(rtk::str::contains(result, "[file] a.rs (+1 -0)"));
  EXPECT_TRUE(rtk::str::contains(result, "[file] b.rs (+0 -1)"));
}

TEST(diff_cmd, test_condense_unified_diff_markers_at_column_0) {
  // Indented markers make anchored greps (`^[+-]`) match nothing, so a
  // "was anything removed?" audit answers no while the content is there.
  //
  // Two files on purpose. A file's changes are flushed at two separate
  // sites: once per `+++` for the preceding file, once after the loop for
  // the last one. A single-file fixture only ever reaches the second, so
  // the first could be reverted with the whole suite still green.
  const std::string diff =
      "diff --git a/a.rs b/a.rs\n--- a/a.rs\n+++ b/a.rs\n@@ -1 +1 @@\n-fn old() {}\n+fn new() "
      "{}\ndiff --git a/b.rs b/b.rs\n--- a/b.rs\n+++ b/b.rs\n@@ -1 +1 @@\n-let x = "
      "1;\n+let x = 2;\n";
  const std::string result = condense_unified_diff(diff);
  for (const std::string_view want : {"-fn old() {}", "+fn new() {}", "-let x = 1;", "+let x = 2;"}) {
    bool found = false;
    for (const std::string_view l : rtk::str::lines(result)) {
      if (l == want) found = true;
    }
    EXPECT_TRUE(found) << "missing " << rtk::str::debug(want) << " at column 0 in:\n" << result;
  }
  // Match on leading whitespace rather than a single space: the indent
  // this guards against is two spaces, so `" +"` / `" -"` would never
  // fire and the assertion would pass on the very code it rejects.
  bool indented = false;
  for (const std::string_view l : rtk::str::lines(result)) {
    const std::string_view trimmed = rtk::str::trim_start(l);
    if (trimmed.size() != l.size() &&
        (rtk::str::starts_with(trimmed, '+') || rtk::str::starts_with(trimmed, '-'))) {
      indented = true;
    }
  }
  EXPECT_FALSE(indented) << "change lines must not be indented:\n" << result;
}

TEST(diff_cmd, test_condense_unified_diff_empty) {
  const std::string result = condense_unified_diff("");
  EXPECT_TRUE(result.empty());
}

// --- truncation accuracy ---

std::string make_large_unified_diff(size_t added, size_t removed) {
  std::vector<std::string> lines = {
      "diff --git a/config.yaml b/config.yaml",
      "--- a/config.yaml",
      "+++ b/config.yaml",
      fmt::format("@@ -1,{} +1,{} @@", removed, added),
  };
  for (size_t i = 0; i < removed; ++i) lines.push_back(fmt::format("-old_value_{}", i));
  for (size_t i = 0; i < added; ++i) lines.push_back(fmt::format("+new_value_{}", i));
  return rtk::str::join(lines, "\n");
}

TEST(diff_cmd, test_condense_unified_diff_large_no_false_overflow_indicator) {
  // All 200 changes are shown in full (never truncate diff content).
  // No misleading "... +N more" should appear.
  const std::string diff = make_large_unified_diff(100, 100);
  const std::string result = condense_unified_diff(diff);
  EXPECT_FALSE(rtk::str::contains(result, "more"))
      << "No overflow indicator expected when all lines are shown, got:\n" << result;
  EXPECT_TRUE(rtk::str::contains(result, "+new_value_99"))
      << "Last added line must be present (no truncation)";
  EXPECT_TRUE(rtk::str::contains(result, "-old_value_99"))
      << "Last removed line must be present (no truncation)";
}

TEST(diff_cmd, test_condense_unified_diff_no_false_overflow) {
  // Counter-case to the 200-change test above: no indicator at small sizes either.
  const std::string diff = make_large_unified_diff(4, 4);
  const std::string result = condense_unified_diff(diff);
  EXPECT_FALSE(rtk::str::contains(result, "more"))
      << "No overflow message expected for 8 changes, got:\n" << result;
}


// --- region parser: real-producer fixture corpus ---
//
// Every fixture is captured from a real binary — git 2.54 (Windows) and
// 2.47 (Debian), GNU diffutils 3.12 (Git for Windows) and 3.10 (Debian),
// Mercurial 7.0, Subversion 1.14, PowerShell 5.1 — never synthesized:
// synthetic fixtures with impossible hunk counts masked bugs for five
// review rounds (claudedocs/diff-classifier-review-2026-08-29.md).
// `git_diff_bom` is pinned through `condense_stdin` (the BOM strip lives
// there) and `git_format_patch_quoted_hunk` on its own; the raw-asserting
// captures are pinned in `raw_corpus_falls_back_byte_exact`.

/// `include_str!("../../../tests/fixtures/diff/x")`: read at run time from the
/// repository root, as every other translated fixture test does.
std::string corpus_fixture(std::string_view name) {
  return rtk::test::fixture(fmt::format("tests/fixtures/diff/{}_raw.txt", name));
}

std::vector<std::pair<std::string, std::string>> make_corpus() {
  std::vector<std::pair<std::string, std::string>> out;
  for (const std::string_view name : {
           "git_diff_multifile",           "git_diff_submodule_dirty",
           "git_diff_no_newline",          "hg_export",
           "hg_export_binary",             "git_diff_quotepath",
           "diff_ru_quoted_310",           "diff_ru_quoted_312_c",
           "diff_ru_quoted_312_utf8",      "svn_diff",
           "svn_diff_git",                 "git_diff_typechange",
           "git_diff_custom_prefix",       "diff_rus",
           "git_format_patch_submodule",   "diff_ru_312_apostrophe",
           "diff_ru_312_apostrophe_dirs",  "diff_ru_312_colon_dirs",
           "hg_diff",                      "diff_ru_dot",
           "git_diff_cc_binary",           "git_diff_mnemonic",
           "git_diff_ours_mnemonic",       "diff_ru_ab",
           "git_diff_latin1",              "git_log_p_stat",
           "hg_log_p",                     "git_show_format_B",
           "git_diff_submodule_dirty_moved", "git_show_cc_octopus",
           "git_diff_tree_combined",       "svn_diff_move",
           "diff_u_common_subdirs",
           // `git_format_patch_quoted_hunk` is pinned on its own: the replay
           // in property (a) opens a budget at the hunk the message quotes.
           "git_format_patch_interdiff",   "diff_u_label",
           "git_diff_emoji_rename",        "git_diff_no_index_dirs",
           "diff_ru_310_colon_dirs",       "hg_diff_nodates_tab",
           "git_diff_ours_newline",        "git_log_p_quoted_renames",
           "git_format_patch_no_stat_cover", "git_diff_no_prefix_rename",
           "git_diff_submodule_diff",      "git_log_numstat_p",
           "hg_log_p_template",            "diff_u_fr_no_newline",
           // `git_diff_color` is pinned on its own: property (a)'s replay
           // reads raw lines, and a coloured body line opens with ESC.
           "git_diff_u0",                  "git_diff_no_prefix",
           "git_diff_function_context",    "git_diff_rename_delete_binary",
           "git_log_p",                    "git_show_cc",
           "git_format_patch_single",      "git_format_patch_series",
           "git_format_patch_cover",       "diff_u",
           "diff_ru",                      "diff_rn",
           "diff_u_crlf",                  "git_diff_unmerged",
           "git_format_patch_sha256",      "git_diff_no_eol",
       }) {
    out.emplace_back(std::string(name), corpus_fixture(name));
  }
  return out;
}

/// Fixtures whose sections carry no hunks (notes only) — excluded from
/// the body-line survival replay, which asserts it finds body lines, but
/// still bound by the no-fallback and never-larger properties.
std::vector<std::pair<std::string, std::string>> make_hunkless_corpus() {
  std::vector<std::pair<std::string, std::string>> out;
  for (const std::string_view name : {
           "git_diff_copy",
           "git_diff_mode",
           "git_diff_submodule",
           "hg_export_binary_only",
           "diff_rq",
           "git_diff_no_index_no_prefix_bin",
           "git_diff_empty_new_deleted",
       }) {
    out.emplace_back(std::string(name), corpus_fixture(name));
  }
  return out;
}

const std::vector<std::pair<std::string, std::string>>& CORPUS() {
  static const std::vector<std::pair<std::string, std::string>> corpus = make_corpus();
  return corpus;
}

const std::vector<std::pair<std::string, std::string>>& HUNKLESS_CORPUS() {
  static const std::vector<std::pair<std::string, std::string>> corpus = make_hunkless_corpus();
  return corpus;
}

/// Property (c): the raw-passthrough safety net fires on ZERO corpus
/// fixtures — every real producer parses strictly.
TEST(diff_cmd, corpus_never_falls_back_to_raw) {
  for (const auto& [name, fixture] : CORPUS()) {
    EXPECT_TRUE(detail::condense_unified_diff_strict(fixture).has_value())
        << name << ": strict parse fell back to raw";
  }
  for (const auto& [name, fixture] : HUNKLESS_CORPUS()) {
    EXPECT_TRUE(detail::condense_unified_diff_strict(fixture).has_value())
        << name << ": strict parse fell back to raw";
  }
}

/// Property (a): every `+`/`-` hunk-body line in the input survives to
/// the output verbatim, at column 0.
///
/// Body lines are extracted here by replaying only the hunk budgets — a
/// deliberately dumber walk than the parser under test: it knows nothing
/// about prose, headers, or file sections beyond "a budget opened at
/// `@@`". The per-parent presence rule is the same one the parser uses
/// (there is no second formula for git's combined-diff columns), so the
/// oracle that keeps this walk honest is the header itself: git's counts
/// must be consumed exactly — over-consumption underflows and panics,
/// and under-consumption (a budget still owed when the next `@@`, file
/// header or EOF arrives) is asserted below.
TEST(diff_cmd, corpus_every_marked_body_line_survives) {
  for (const auto& [name, fixture] : CORPUS()) {
    const std::string out = condense_unified_diff(fixture);
    std::map<std::string, size_t> out_lines;
    for (const std::string_view l : rtk::str::split(out, '\n')) out_lines[std::string(l)] += 1;

    std::map<std::string, size_t> expected;
    std::optional<std::pair<std::vector<size_t>, size_t>> budget;
    for (const std::string_view raw : rtk::str::split(fixture, '\n')) {
      const std::string_view line = raw.substr(0, raw.size() - (rtk::str::ends_with(raw, '\r') ? 1 : 0));
      if (budget) {
        if (rtk::str::starts_with(line, '\\')) {
          continue;
        }
        std::vector<size_t>& old = budget->first;
        size_t& new_left = budget->second;
        const size_t parents = old.size();
        const std::vector<char32_t> chars = rtk::str::chars(rtk::str::take_chars(line, parents));
        bool ok = chars.size() == parents;
        for (const char32_t c : chars) {
          if (c != ' ' && c != '-' && c != '+') ok = false;
        }
        EXPECT_TRUE(ok) << name << ": budget still owed at a non-body line "
                        << rtk::str::debug(line) << " — the presence rule under-consumed";
        if (!ok) continue;
        bool in_result = true;
        for (const char32_t c : chars) {
          if (c == '-') in_result = false;
        }
        for (size_t k = 0; k < old.size(); ++k) {
          if (chars[k] == '-' || (chars[k] == ' ' && in_result)) old[k] -= 1;
        }
        if (in_result) new_left -= 1;
        bool marked = false;
        for (const char32_t c : chars) {
          if (c == '-' || c == '+') marked = true;
        }
        if (marked) expected[std::string(raw)] += 1;
        bool all_zero = true;
        for (const size_t n : old) {
          if (n != 0) all_zero = false;
        }
        if (new_left == 0 && all_zero) budget.reset();
        continue;
      }
      if (rtk::str::starts_with(line, "@@")) {
        const auto b = detail::parse_hunk_header(line);
        if (b) {
          bool all_zero = true;
          for (const size_t n : b->first) {
            if (n != 0) all_zero = false;
          }
          if (!(b->second == 0 && all_zero)) budget = b;
        }
      }
    }
    EXPECT_FALSE(budget.has_value()) << name << ": budget still owed at EOF — the presence rule under-consumed";
    EXPECT_FALSE(expected.empty()) << name << ": replay found no body lines — fixture or replay broken";
    for (const auto& [body, count] : expected) {
      const auto it = out_lines.find(body);
      const size_t got = it == out_lines.end() ? 0 : it->second;
      EXPECT_GE(got, count) << name << ": body line " << rtk::str::debug(body) << " (x" << count
                            << ") missing from output:\n" << out;
    }
  }
}

/// Property (b): each `[file]` counter equals the number of marked lines
/// rendered under it.
TEST(diff_cmd, corpus_counters_equal_rendered_lines) {
  for (const auto& [name, fixture] : CORPUS()) {
    const std::string out = condense_unified_diff(fixture);
    std::optional<std::pair<size_t, size_t>> counts;
    size_t added = 0, removed = 0;
    const auto check = [&](std::optional<std::pair<size_t, size_t>> c, size_t a, size_t r) {
      if (c) {
        EXPECT_EQ(c->first, a) << name << ": counter/content mismatch in:\n" << out;
        EXPECT_EQ(c->second, r) << name << ": counter/content mismatch in:\n" << out;
      }
    };
    for (const std::string_view line : rtk::str::split(out, '\n')) {
      if (rtk::str::starts_with(line, "[file] ")) {
        check(counts, added, removed);
        counts.reset();
        const std::optional<size_t> p = rtk::str::rfind(line, "(+");
        if (p) {
          if (std::optional<std::string_view> stripped = rtk::str::strip_suffix(line.substr(*p + 2), ')')) {
            if (std::optional<std::pair<std::string_view, std::string_view>> split =
                    rtk::str::split_once(*stripped, " -")) {
              const std::optional<size_t> a = rtk::str::parse<size_t>(split->first);
              const std::optional<size_t> r = rtk::str::parse<size_t>(split->second);
              if (a && r) counts = std::make_pair(*a, *r);
            }
          }
        }
        added = 0;
        removed = 0;
      } else if (rtk::str::starts_with(line, '+')) {
        added += 1;
      } else if (rtk::str::starts_with(line, '-')) {
        removed += 1;
      } else {
        // combined-diff lines may carry a leading space column
        const std::string_view trimmed = rtk::str::trim_start_matches(line, ' ');
        if (rtk::str::starts_with(trimmed, '-')) {
          removed += 1;
        } else if (rtk::str::starts_with(trimmed, '+')) {
          added += 1;
        }
      }
    }
    check(counts, added, removed);
  }
}

// --- region parser: the reproducers from the design brief ---

TEST(diff_cmd, sql_comment_removals_survive_and_are_counted) {
  // Reproducer 1: a removed line whose content starts `-- ` is `--- `
  // on the wire; the old prefix classifier read it as a file header and
  // dropped it.
  const std::string fixture = corpus_fixture("git_diff_multifile");
  const std::string out = condense_unified_diff(fixture);
  for (const std::string_view want : {"--- users table", "--- created 2024", "-  -- legacy column"}) {
    bool found = false;
    for (const std::string_view l : rtk::str::lines(out)) {
      if (l == want) found = true;
    }
    EXPECT_TRUE(found) << "missing " << rtk::str::debug(want) << " in:\n" << out;
  }
  EXPECT_TRUE(rtk::str::contains(out, "[file] schema.sql (+0 -3)"))
      << "schema.sql counter under-reports:\n" << out;
}

TEST(diff_cmd, plus_plus_content_line_is_not_a_file_header) {
  // Reproducer 2: an added line whose content starts `++` is `+++ ` on
  // the wire; the old classifier renamed the [file] label to it and
  // lost the line.
  const std::string fixture = corpus_fixture("git_diff_multifile");
  const std::string out = condense_unified_diff(fixture);
  bool found = false;
  for (const std::string_view l : rtk::str::lines(out)) {
    if (l == "+++ can also start a line") found = true;
  }
  EXPECT_TRUE(found) << "added ++ line lost:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "[file] notes.md (+1 -0)"))
      << "notes.md label corrupted:\n" << out;
  EXPECT_FALSE(rtk::str::contains(out, "[file] + can also start a line"))
      << "file label renamed to user content:\n" << out;
}

TEST(diff_cmd, format_patch_signature_and_prose_are_not_counted) {
  // Reproducer 3 + the round-5 lesson: the `-- ` signature is not a
  // removal, and unindented `- ` commit-message bullets (mbox prose)
  // neither count nor trigger the fallback.
  const std::string fixture = corpus_fixture("git_format_patch_single");
  const std::string out = condense_unified_diff(fixture);
  EXPECT_NE(out, fixture) << "format-patch fell back to raw";
  EXPECT_FALSE(rtk::str::contains(out, "-- \n")) << "signature counted as content:\n" << out;
  EXPECT_FALSE(rtk::str::contains(out, "- remove the"))
      << "mbox prose bullet leaked into output:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "[file] schema.sql (+0 -3)")) << "got:\n" << out;
}

TEST(diff_cmd, deletion_names_the_deleted_file_not_dev_null) {
  // Reproducer 7: `+++ /dev/null` must not become the display name.
  const std::string fixture = corpus_fixture("git_diff_rename_delete_binary");
  const std::string out = condense_unified_diff(fixture);
  EXPECT_TRUE(rtk::str::contains(out, "[file] doomed.txt (deleted) (+0 -3)"))
      << "deletion misnamed:\n" << out;
  EXPECT_FALSE(rtk::str::contains(out, "/dev/null")) << "got:\n" << out;
}

TEST(diff_cmd, copy_only_and_mode_only_sections_are_reported) {
  // Reproducer 8's remaining shapes: `git diff -C` copy sections and
  // pure mode changes carry no hunks and used to vanish.
  const std::string copy = corpus_fixture("git_diff_copy");
  const std::string copy_out = condense_unified_diff(copy);
  EXPECT_TRUE(rtk::str::contains(copy_out, "[file] copied_main.rs (copied from main.rs)"))
      << "got:\n" << copy_out;
  const std::string mode = corpus_fixture("git_diff_mode");
  const std::string mode_out = condense_unified_diff(mode);
  EXPECT_TRUE(rtk::str::contains(mode_out, "[file] main.rs (mode changed)")) << "got:\n" << mode_out;
}

TEST(diff_cmd, empty_new_and_deleted_files_are_reported_in_multi_file_streams) {
  // A hunkless `new file mode` / `deleted file mode` section (an empty
  // file added or removed) has no changes and no other note; without
  // its own arm it vanished silently whenever another file in the same
  // stream parsed cleanly.
  const std::string fixture = corpus_fixture("git_diff_empty_new_deleted");
  const std::string out = condense_unified_diff(fixture);
  EXPECT_TRUE(rtk::str::contains(out, "[file] empty_new.txt (new file)"))
      << "empty added file vanished:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "[file] empty_seed.txt (deleted)"))
      << "empty deleted file vanished:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "[file] main.rs (+1 -0)")) << "got:\n" << out;
}

TEST(diff_cmd, file_level_facts_survive_while_the_stream_condenses) {
  // GNU `diff -r` interleaves `Only in <dir>: <file>` and standalone
  // `Binary files X and Y differ` lines between file sections; both
  // used to vanish silently whenever a sibling file condensed.
  const std::string fixture = corpus_fixture("diff_ru");
  const std::string out = condense_unified_diff(fixture);
  EXPECT_TRUE(rtk::str::contains(out, "[file] b/newfile.txt (only in one side)"))
      << "Only-in fact vanished:\n" << out;
  // `diff -ru a b`: `a`/`b` are the roots diff was given, so every
  // name keeps them — the binary fact, the header pairs, `Only in`.
  EXPECT_TRUE(rtk::str::contains(out, "[file] b/img.bin (binary)"))
      << "standalone binary fact vanished:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "[file] b/f1.txt (+2 -1)")) << "got:\n" << out;
}

TEST(diff_cmd, unmerged_paths_are_reported) {
  // `git diff --ours` during a merge conflict opens with
  // `* Unmerged path <file>` BEFORE any file header — the fact arm
  // must fire in a plain stream's prologue.
  const std::string fixture = corpus_fixture("git_diff_unmerged");
  const std::string out = condense_unified_diff(fixture);
  // The fact line is followed by a full section for the same path;
  // the two fold into one entry so `[file]` counts stay honest.
  EXPECT_TRUE(rtk::str::contains(out, "[file] cfile.txt (unmerged) (+4 -0)"))
      << "unmerged fact not folded into its section:\n" << out;
  EXPECT_EQ(rtk::str::matches_count(out, "[file] cfile.txt"), 1u)
      << "unmerged path listed twice:\n" << out;
}

TEST(diff_cmd, submodule_log_headers_are_reported) {
  // `git diff --submodule=log` emits a `Submodule <name> <a>..<b>`
  // block whose indented body is prose; the header itself is a fact.
  const std::string fixture = corpus_fixture("git_diff_submodule");
  const std::string out = condense_unified_diff(fixture);
  // Only the path goes in the name slot — the shas and `(rewind)`
  // would leave a consumer unable to recover it; the range is the
  // fact, so it rides in the note.
  EXPECT_TRUE(rtk::str::contains(out, "[file] sub (submodule, e139196..b0ac9b1 rewind)"))
      << "submodule fact vanished or mis-sliced:\n" << out;
}

TEST(diff_cmd, translated_gnu_fact_lines_force_raw_instead_of_vanishing) {
  // GNU diff translates `Only in` and `Binary files` (git's own
  // `Binary files` line is never translated). Real capture:
  // `LC_ALL=fr_FR.UTF-8 diff -ru g1 g2`, diffutils 3.10. Dropping the
  // translated lines as prose lost three of five files while the
  // stream still returned `Some`.
  const std::string french = corpus_fixture("diff_ru_fr");
  EXPECT_FALSE(detail::condense_unified_diff_strict(french).has_value())
      << "translated fact lines were dropped silently";
  const std::string body =
      "diff -ru g1/f.txt g2/f.txt\n--- g1/f.txt\t2026-09-02 20:00:00.000000000 +0200\n+++ "
      "g2/f.txt\t2026-09-02 20:00:00.000000000 +0200\n@@ -1,2 +1,2 @@\n a\n-b\n+c\n";
  // A translated fact BEFORE the first `diff` echo counts once the
  // echo settles that this is a `diff -r` stream.
  const std::string leading = fmt::format("Seulement dans g1: onlyleft.txt\n{}", body);
  EXPECT_FALSE(detail::condense_unified_diff_strict(leading).has_value());
  // The English spelling of the same stream still parses in full.
  const std::string english = fmt::format(
      "Binary files g1/bin.dat and g2/bin.dat differ\n{}Only in g1: onlyleft.txt\nOnly in g2: "
      "onlyright.txt\n",
      body);
  const std::optional<std::string> out = detail::condense_unified_diff_strict(english);
  ASSERT_TRUE(out.has_value()) << "English diff -ru must parse";
  for (const std::string_view label : {"[file] g2/bin.dat (binary)", "[file] g2/f.txt (+1 -1)",
                                       "[file] g1/onlyleft.txt (only in one side)",
                                       "[file] g2/onlyright.txt (only in one side)"}) {
    EXPECT_TRUE(rtk::str::contains(*out, label)) << "missing " << label << ":\n" << *out;
  }
  // The echo is a context marker, not prose: a `git log -p` stream
  // whose prologue was dropped is unaffected because it has none.
  const std::string log =
      "commit 0123456789abcdef0123456789abcdef01234567\nAuthor: A <a@b>\n\n    subject\n\ndiff --git "
      "a/f b/f\n--- a/f\n+++ b/f\n@@ -1 +1 @@\n-x\n+y\n";
  EXPECT_TRUE(detail::condense_unified_diff_strict(log).has_value());
}

TEST(diff_cmd, dirty_submodule_fact_survives_beside_a_condensed_sibling) {
  // `git diff` (also `--submodule=log`) reports a dirty submodule as a
  // sha-less `Submodule <path> contains modified content` line; with
  // a condensed sibling in the stream it used to be dropped as prose.
  const std::string fixture = corpus_fixture("git_diff_submodule_dirty");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "real git diff must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] other.txt (+1 -0)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] sub (submodule, modified content)"))
      << "dirty-submodule fact vanished:\n" << *out;
  const std::optional<std::string> out2 = detail::condense_unified_diff_strict(
      rtk::str::replace(fixture, "modified content", "untracked content"));
  ASSERT_TRUE(out2.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out2, "(submodule, untracked content)")) << "got:\n" << *out2;
  // A submodule path containing `..` keeps its name: the range is
  // the LAST token holding `..`.
  const std::optional<std::string> out3 = detail::condense_unified_diff_strict(
      rtk::str::replace(fixture, "Submodule sub contains modified content",
                        "Submodule a..b e139196..b0ac9b1 (rewind):"));
  ASSERT_TRUE(out3.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out3, "[file] a..b (submodule, e139196..b0ac9b1 rewind)"))
      << "got:\n" << *out3;
}


TEST(diff_cmd, no_prefix_rename_keeps_gits_exact_path) {
  // `git diff -M --no-prefix`: the pair `--- b/src.txt` / `+++ b/dst.txt`
  // differs, which reads as prefixed and would strip a real `b/`
  // directory; `rename to` already named the file exactly.
  const std::string diff =
      "diff --git b/src.txt b/dst.txt\nsimilarity index 96%\nrename from b/src.txt\nrename to "
      "b/dst.txt\nindex e8823e1..10adcaf 100644\n--- b/src.txt\n+++ b/dst.txt\n@@ -28,3 +28,4 "
      "@@\n 28\n 29\n 30\n+31\n";
  const std::optional<std::string> out = detail::condense_unified_diff_strict(diff);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] b/dst.txt (renamed from b/src.txt) (+1 -0)"))
      << "got:\n" << *out;
  // `diff --cc X` carries one path, so it cannot settle the prefix
  // question; the pair does (`b/x` twice => a real `b/` directory).
  const std::string cc =
      "diff --cc b/x\nindex 1,2..3\n--- b/x\n+++ b/x\n@@@ -1,3 -1,3 +1,3 @@@\n  ctx one\n- "
      "conflict MAIN\n -conflict LEFT\n++conflict RESOLVED\n  ctx "
      "two\n";
  const std::optional<std::string> out2 = detail::condense_unified_diff_strict(cc);
  ASSERT_TRUE(out2.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out2, "[file] b/x (+1 -2)")) << "got:\n" << *out2;
}

TEST(diff_cmd, quoted_paths_are_dequoted_before_the_prefix_strip) {
  // `core.quotepath` (git's default) wraps a non-ASCII path in quotes
  // on every header line; the prefix strip has to see through them.
  const std::string diff =
      "diff --git \"a/caf\\303\\251.txt\" \"b/caf\\303\\251.txt\"\nindex "
      "587be6b..975fbec 100644\n--- \"a/caf\\303\\251.txt\"\n+++ \"b/caf\\303\\251.txt\"\n@@ -1 "
      "+1 @@\n-x\n+y\n";
  const std::optional<std::string> out = detail::condense_unified_diff_strict(diff);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] café.txt (+1 -1)")) << "got:\n" << *out;
  // The `diff --git` fallback name (no `+++` follows a binary section)
  // dequotes the same way.
  const std::string bin =
      "diff --git \"a/caf\\303\\251.bin\" \"b/caf\\303\\251.bin\"\nindex "
      "587be6b..975fbec 100644\nBinary files \"a/caf\\303\\251.bin\" and \"b/caf\\303\\251.bin\" "
      "differ\n";
  const std::optional<std::string> out2 = detail::condense_unified_diff_strict(bin);
  ASSERT_TRUE(out2.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out2, "[file] café.bin (binary)")) << "got:\n" << *out2;
  // `rename to` / `copy to` name the entry directly and are quoted the
  // same way; otherwise one file gets two spellings across a stream.
  const std::string ren =
      "diff --git \"a/caf\\303\\251.txt\" \"b/na\\303\\257ve.txt\"\nsimilarity index "
      "100%\nrename from \"caf\\303\\251.txt\"\nrename to \"na\\303\\257ve.txt\"\n";
  const std::optional<std::string> out3 = detail::condense_unified_diff_strict(ren);
  ASSERT_TRUE(out3.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out3, "[file] naïve.txt (renamed from café.txt)"))
      << "got:\n" << *out3;
}

TEST(diff_cmd, header_pair_without_a_hunk_is_never_consumed) {
  // A stray marked pair inside an open, hunkless git section is not a
  // header (git only ever emits `---`/`+++` before the first `@@`): it
  // is lost content and forces raw, instead of renaming the section
  // to `leftover added` and dropping both lines.
  const std::string diff =
      "diff --git a/x b/x\nold mode 100644\nnew mode 100755\n--- leftover removed\n+++ leftover "
      "added\ndiff --git a/o b/o\n--- a/o\n+++ b/o\n@@ -1 +1 @@\n-1\n+2\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(diff).has_value());
}

TEST(diff_cmd, fact_names_split_at_the_producer_boundary) {
  // GNU diff's `Only in <dir>: <file>` separator is the first `: `;
  // `Binary files X and Y differ` names the same path under two
  // roots, so a filename containing ` and ` must not be split.
  const std::string diff =
      "Only in docs: notes: draft.md\nBinary files a/black and white.png and b/black and "
      "white.png differ\nBinary files x.bin and y.bin differ\n--- a/f.txt\n+++ b/f.txt\n@@ -1 +1 "
      "@@\n-x\n+y\n";
  const std::optional<std::string> out = detail::condense_unified_diff_strict(diff);
  ASSERT_TRUE(out.has_value()) << "plain diff -r stream must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] docs/notes: draft.md (only in one side)"))
      << "got:\n" << *out;
  // GNU roots are directories, never prefixes: `b/` stays.
  EXPECT_TRUE(rtk::str::contains(*out, "[file] b/black and white.png (binary)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] y.bin (binary)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] f.txt (+1 -1)")) << "got:\n" << *out;
}

TEST(diff_cmd, sha256_format_patch_parses_with_64_hex_mbox_separator) {
  // SHA-256 repos emit 64-hex `From` separators; without accepting
  // them the whole stream fell back raw (the signature never earned
  // its rule-7 tolerance).
  const std::string fixture = corpus_fixture("git_format_patch_sha256");
  const std::string out = condense_unified_diff(fixture);
  EXPECT_NE(out, fixture) << "sha256 format-patch fell back to raw";
  EXPECT_TRUE(rtk::str::contains(out, "[file] f.txt (+1 -1)")) << "got:\n" << out;
  EXPECT_FALSE(rtk::str::contains(out, "- upper-case")) << "mbox prose bullet leaked:\n" << out;
}

TEST(diff_cmd, fact_lines_in_mbox_prose_stay_prose) {
  // A commit message can start a column-0 line with `Only in ` or
  // `Submodule `; inside an mbox message region those are prose, not
  // facts (rule 6 suppression).
  const std::string diff =
      "From 0e7632a01b00c70cbc9dafcf1f23c71fa6b10de1 Mon Sep 17 00:00:00 2001\nSubject: [PATCH] "
      "x\n\nOnly in b: spurious.txt\nSubmodule notes 1..2 were rewritten\n---\ndiff --git a/f "
      "b/f\n--- a/f\n+++ b/f\n@@ -1 +1 @@\n-x\n+y\n";
  const std::string out = condense_unified_diff(diff);
  EXPECT_TRUE(!rtk::str::contains(out, "spurious.txt") && !rtk::str::contains(out, "submodule"))
      << "mbox prose promoted to fact entries:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "[file] f (+1 -1)")) << "got:\n" << out;
}

TEST(diff_cmd, stray_header_pair_without_a_hunk_falls_back_to_raw) {
  // A lying budget can leave `--- x` / `+++ y` leftovers outside any
  // hunk; consuming them as a phantom file header would silently lose
  // both lines. A pair not followed by `@@` is not a header.
  const std::string diff =
      "--- a/f\n+++ b/f\n@@ -1 +1 @@\n-old\n+new\n--- stray removed\n+++ stray added\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(diff).has_value());
  EXPECT_EQ(condense_unified_diff(diff), diff);
}

TEST(diff_cmd, signature_tolerance_requires_an_mbox_stream) {
  // A bare `--` leftover in a plain (non-mbox) stream is stale-budget
  // evidence, not a signature; only format-patch streams (which always
  // open with `From <sha>`) earn the rule-6 exclusion.
  const std::string plain = "--- a/f\n+++ b/f\n@@ -1 +1 @@\n-old\n+new\n--\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(plain).has_value());
}

TEST(diff_cmd, short_line_inside_hunk_falls_back_to_raw) {
  // A line shorter than the prefix width while a budget is open is a
  // mangled patch (mailers strip trailing whitespace); guessing it into
  // context would silently absorb damage, so it must fall back.
  const std::string diff = "--- a/f\n+++ b/f\n@@ -1,2 +1,2 @@\n-old\n\n+new\n ctx\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(diff).has_value());
}

// --- condense_stdin: the decode -> parse -> guard pipeline ---

TEST(diff_cmd, stdin_colored_stream_parses_with_content_bytes_intact) {
  // Reproducer 9: `git diff --color` through a pipe used to condense to
  // a silently empty result. Structure is read through the stripped
  // view, so the stream parses and the label is clean; the body lines
  // are the user's bytes, escapes included — the parser cannot tell
  // git's colouring from escapes that are part of the content, and
  // fidelity outranks tidiness.
  const std::string colored =
      "\x1b[1mdiff --git a/x b/x\x1b[m\n\x1b[1m--- a/x\x1b[m\n\x1b[1m+++ b/x\x1b[m\n\x1b[36m@@ "
      "-1 +1 @@\x1b[m\n\x1b[31m-old_line_content\x1b[m\n\x1b[32m+new_line_content\x1b[m\n";
  const std::optional<std::string> out = detail::condense_stdin(colored);
  ASSERT_TRUE(out.has_value()) << "colored diff must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] x (+1 -1)")) << "got:\n" << *out;
  bool found = false;
  for (const std::string_view l : rtk::str::lines(*out)) {
    if (l == "\x1b[31m-old_line_content\x1b[m") found = true;
  }
  EXPECT_TRUE(found);
  // GNU `diff -u --color=always`: a bare header pair whose `@@` is
  // coloured, so rule 4's opens-a-hunk lookahead must read through
  // the stripped view too.
  const std::string gnu =
      "\x1b[1m--- n.txt\t2026-01-01\x1b[m\n\x1b[1m+++ n.txt\t2026-01-02\x1b[m\n\x1b[36m@@ -1 "
      "+1 @@\x1b[m\n\x1b[31m-old\x1b[m\n\x1b[32m+new\x1b[m\n";
  const std::optional<std::string> out2 = detail::condense_stdin(gnu);
  ASSERT_TRUE(out2.has_value()) << "coloured GNU diff must parse";
  EXPECT_TRUE(rtk::str::contains(*out2, "[file] n.txt (+1 -1)")) << "got:\n" << *out2;
}

TEST(diff_cmd, ansi_inside_content_lines_survives_verbatim) {
  // Escapes that are the *content* (snapshot fixtures of colouring
  // tools) were stripped along with git's decoration, so a reviewer
  // could not see whether the escapes were what changed. The file
  // path (`rtk diff a b`) was already byte-faithful on the same
  // content; the stdin path now is too.
  const std::string diff =
      "diff --git a/s b/s\n--- a/s\n+++ b/s\n@@ -1 +1 @@\n-\x1b[31merror\x1b[0m old\n+\x1b[31merror\x1b[0m "
      "new\n";
  const std::optional<std::string> out = detail::condense_stdin(diff);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] s (+1 -1)")) << "got:\n" << *out;
  bool old_found = false, new_found = false;
  for (const std::string_view l : rtk::str::lines(*out)) {
    if (l == "-\x1b[31merror\x1b[0m old") old_found = true;
    if (l == "+\x1b[31merror\x1b[0m new") new_found = true;
  }
  EXPECT_TRUE(old_found);
  EXPECT_TRUE(new_found);
  // And a CR that follows the content's own reset sequence still
  // counts as the line's CR for structural purposes.
  const std::string crlf = "--- a/s\n+++ b/s\n@@ -1 +1 @@\n-x\x1b[0m\r\n+y\x1b[0m\r\n";
  const std::string out2 = condense_unified_diff(crlf);
  bool cr_found = false;
  for (const std::string_view l : rtk::str::split(out2, '\n')) {
    if (l == "-x\x1b[0m\r") cr_found = true;
  }
  EXPECT_TRUE(cr_found) << "got:\n" << rtk::str::debug(out2);
}

TEST(diff_cmd, stdin_non_utf8_non_diff_falls_back_to_exact_bytes) {
  // Reproducer 10: non-UTF-8 stdin used to be a hard error. This pins
  // the no-panic, `None` answer on non-UTF-8 input that is not a
  // diff; the byte-fidelity gate itself is pinned by the diff-shaped
  // variant below.
  const std::string bytes = "not a diff at all \xff\xfe just text\n";
  EXPECT_FALSE(detail::condense_stdin(bytes).has_value());
}

TEST(diff_cmd, stdin_non_utf8_diff_takes_the_raw_bytes_path) {
  // Even a parseable diff falls back when its content bytes are not
  // UTF-8: condensing would rewrite the user's bytes to U+FFFD, and
  // byte fidelity outranks savings. (The base code hard-errored here;
  // raw passthrough is strictly better on both counts.)
  const std::string bytes =
      "diff --git a/x b/x\n--- a/x\n+++ b/x\n@@ -1 +1 @@\n-caf\xe9 old\n+caf\xe9 new\n";
  EXPECT_FALSE(detail::condense_stdin(bytes).has_value());
}

TEST(diff_cmd, binary_and_rename_only_files_are_reported) {
  // Reproducer 8: binary and rename-only sections used to vanish.
  const std::string fixture = corpus_fixture("git_diff_rename_delete_binary");
  const std::string out = condense_unified_diff(fixture);
  EXPECT_TRUE(rtk::str::contains(out, "[file] blob.bin (binary)")) << "got:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "[file] renamed_dst.txt (renamed from renamed_src.txt)"))
      << "got:\n" << out;
}

TEST(diff_cmd, combined_diff_hunks_parse_with_two_parents) {
  const std::string fixture = corpus_fixture("git_show_cc");
  const std::string out = condense_unified_diff(fixture);
  EXPECT_NE(out, fixture) << "combined diff fell back to raw";
  for (const std::string_view want :
       {"- conflict line MAIN", " -conflict line LEFT", "++conflict line RESOLVED"}) {
    bool found = false;
    for (const std::string_view l : rtk::str::lines(out)) {
      if (l == want) found = true;
    }
    EXPECT_TRUE(found) << "missing " << rtk::str::debug(want) << " in:\n" << out;
  }
  EXPECT_TRUE(rtk::str::contains(out, "[file] cfile.txt (+1 -2)")) << "got:\n" << out;
}

TEST(diff_cmd, no_newline_marker_survives_to_the_output) {
  // A trailing-newline-only change is `-content` / `+content` plus
  // `\ No newline at end of file`; dropping the marker leaves two
  // byte-identical lines and no witness of the actual difference.
  const std::string fixture = corpus_fixture("git_diff_no_eol");
  const std::string out = condense_unified_diff(fixture);
  EXPECT_NE(out, fixture) << "no-eol diff fell back to raw";
  bool found = false;
  for (const std::string_view l : rtk::str::lines(out)) {
    if (l == "\\ No newline at end of file") found = true;
  }
  EXPECT_TRUE(found) << "no-newline marker lost:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "[file] eol.txt (+1 -1)")) << "got:\n" << out;
}


/// Round trip against real producers: a file whose name needs quoting
/// (non-ASCII, an embedded `"`, a space, a tab) was created, the real
/// `git diff` / `diff -ru` was run, and the rendered `[file]` name must
/// be byte-equal to the actual filename under the producer's own root.
/// Table-driven so a missing decode and a spurious one both fail.
TEST(diff_cmd, rendered_names_round_trip_to_the_real_filenames) {
  struct Case {
    std::string name;
    std::string fixture_name;
    std::vector<std::string> labels;
  };
  const std::vector<Case> cases = {
      {"git_diff_quotepath",
       "git_diff_quotepath",
       {"[file] bin é.dat (binary)", "[file] café.txt (+1 -1)",
        "[file] naïve.txt (renamed from old é.txt)", "[file] quo\"te.txt (+1 -1)",
        "[file] sp ace.txt (+1 -1)", "[file] ta\tb.txt (+1 -1)"}},
      // diffutils 3.10: `Only in` / `Binary files` names bare, echo
      // and headers C-quoted; `diff -ru g1/ g2/` echoes `g1/:`.
      {"diff_ru_quoted_310",
       "diff_ru_quoted_310",
       {"[file] g2/bin é.dat (binary)", "[file] g2/c.txt (+1 -1)", "[file] g2/café.txt (+1 -1)",
        "[file] g2/only right.txt (only in one side)", "[file] g1/only é.txt (only in one side)",
        "[file] g2/quo\"te.txt (+1 -1)", "[file] g2/sp ace.txt (+1 -1)"}},
      // diffutils 3.12, C locale: `Only in` / `Binary files` names
      // shell-quoted with `$'\303\251'` for the non-ASCII bytes.
      {"diff_ru_quoted_312_c",
       "diff_ru_quoted_312_c",
       {"[file] g2/bin é.dat (binary)", "[file] g2/c.txt (+1 -1)", "[file] g2/café.txt (+1 -1)",
        "[file] g2/only right.txt (only in one side)", "[file] g1/only é.txt (only in one side)",
        "[file] g2/sp ace.txt (+1 -1)"}},
      // diffutils 3.12, UTF-8 locale: shell-quoted for the space only.
      {"diff_ru_quoted_312_utf8",
       "diff_ru_quoted_312_utf8",
       {"[file] g2/bin é.dat (binary)", "[file] g2/c.txt (+1 -1)", "[file] g2/café.txt (+1 -1)",
        "[file] g2/only right.txt (only in one side)", "[file] g1/only é.txt (only in one side)",
        "[file] g2/sp ace.txt (+1 -1)"}},
  };
  for (const Case& c : cases) {
    const std::optional<std::string> out =
        detail::condense_unified_diff_strict(corpus_fixture(c.fixture_name));
    ASSERT_TRUE(out.has_value()) << c.name << ": fell back to raw";
    for (const std::string& label : c.labels) {
      EXPECT_TRUE(rtk::str::contains(*out, label))
          << c.name << ": missing " << rtk::str::debug(label) << ":\n" << *out;
    }
    EXPECT_EQ(rtk::str::matches_count(*out, "[file] "), c.labels.size())
        << c.name << ": extra or missing entries:\n" << *out;
  }
}

TEST(diff_cmd, svn_index_sections_keep_every_file_including_binaries) {
  // Real `svn diff` (1.14.5): `Index: <path>` + `===` rule per file, a
  // binary as `Cannot display: file marked as a binary type.` with no
  // hunk. The binary section used to vanish as prose while its text
  // siblings condensed — the same silent-loss class as #3769.
  const std::string fixture = corpus_fixture("svn_diff");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "svn diff must parse";
  for (const std::string_view label :
       {"[file] b.dat (binary)", "[file] d.txt (+0 -1)", "[file] new.txt (+1 -0)",
        "[file] sp ace.txt (+1 -1)", "[file] sub/deep.txt (+1 -1)", "[file] t.txt (+1 -1)"}) {
    EXPECT_TRUE(rtk::str::contains(*out, label)) << "missing " << label << ":\n" << *out;
  }
  EXPECT_EQ(rtk::str::matches_count(*out, "[file] "), 6u) << "got:\n" << *out;
  // `svn diff --git` wraps git sections in the same `Index:` lines.
  const std::string git = corpus_fixture("svn_diff_git");
  const std::optional<std::string> git_out = detail::condense_unified_diff_strict(git);
  ASSERT_TRUE(git_out.has_value()) << "svn diff --git must parse";
  EXPECT_TRUE(rtk::str::contains(*git_out, "[file] b.dat (binary)")) << "got:\n" << *git_out;
  EXPECT_TRUE(rtk::str::contains(*git_out, "[file] t.txt (+1 -1)")) << "got:\n" << *git_out;
  EXPECT_EQ(rtk::str::matches_count(*git_out, "[file] "), 6u) << "got:\n" << *git_out;
  // A binary notice svn wrote in another language leaves the
  // `Index:` section empty: raw, never a vanished file.
  const std::string localized = rtk::str::replace(
      fixture, "Cannot display: file marked as a binary type.",
      "Impossible d'afficher : fichier considéré comme binaire.");
  EXPECT_FALSE(detail::condense_unified_diff_strict(localized).has_value());
  const std::string last =
      "Index: z.dat\n===================================================================\nImpossible "
      "d'afficher : fichier considéré comme binaire.\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(fmt::format("{}{}", fixture, last)).has_value())
      << "an unread Index section at EOF must force raw";
  // A property change is a header pair with no hunk and a `##` block:
  // rule 8 sends it raw (noise, not loss).
  const std::string prop = corpus_fixture("svn_diff_propchange");
  EXPECT_FALSE(detail::condense_unified_diff_strict(prop).has_value());
}

TEST(diff_cmd, paths_containing_b_slash_and_custom_prefixes_are_named_whole) {
  // Real `git diff` of a binary under a directory named `x b/`: the
  // `diff --git` fallback name used to cut at the last ` b/`.
  const std::string fixture = corpus_fixture("git_diff_typechange");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] x b/y.bin (binary)")) << "got:\n" << *out;
  // A symlink turned regular file is two sections for one path, as
  // git prints it.
  EXPECT_TRUE(rtk::str::contains(*out, "[file] link (deleted) (+0 -1)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] link (new file) (+1 -0)")) << "got:\n" << *out;
  // `--src-prefix=old/ --dst-prefix=new/`: the `diff --git X Y` line
  // settles the prefixes, whatever they are, and they are stripped
  // exactly — the same way git's own `diff_header_path` reads them.
  const std::string custom = corpus_fixture("git_diff_custom_prefix");
  const std::optional<std::string> custom_out = detail::condense_unified_diff_strict(custom);
  ASSERT_TRUE(custom_out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*custom_out, "[file] f.txt (+1 -1)")) << "got:\n" << *custom_out;
  EXPECT_TRUE(rtk::str::contains(*custom_out, "[file] x b/y.bin (binary)"))
      << "got:\n" << *custom_out;
  EXPECT_TRUE(rtk::str::contains(*custom_out, "[file] link (deleted) (+0 -1)"))
      << "got:\n" << *custom_out;
  // `diff.mnemonicPrefix` (`i/`, `w/`, `c/`, `o/`) is the same
  // mechanism; real capture, and one with `* Unmerged path` facts
  // that must fold into their `i/`…`/w/`… sections.
  const std::string mnemonic = corpus_fixture("git_diff_mnemonic");
  const std::optional<std::string> mnemonic_out = detail::condense_unified_diff_strict(mnemonic);
  ASSERT_TRUE(mnemonic_out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*mnemonic_out, "[file] indented.py (+1 -1)"))
      << "got:\n" << *mnemonic_out;
  const std::string ours = corpus_fixture("git_diff_ours_mnemonic");
  const std::optional<std::string> ours_out = detail::condense_unified_diff_strict(ours);
  ASSERT_TRUE(ours_out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*ours_out, "[file] b/inb.txt (unmerged) (+4 -0)"))
      << "got:\n" << *ours_out;
  EXPECT_TRUE(rtk::str::contains(*ours_out, "[file] café.txt (unmerged) (+4 -0)"))
      << "got:\n" << *ours_out;
  EXPECT_TRUE(rtk::str::contains(*ours_out, "[file] b/blob.bin (unmerged)"))
      << "got:\n" << *ours_out;
  EXPECT_EQ(rtk::str::matches_count(*ours_out, "[file] b/inb.txt"), 1u) << "got:\n" << *ours_out;
}

TEST(diff_cmd, combined_diff_of_a_binary_keeps_its_directory) {
  // Real `git diff` during a conflict on a binary under a directory
  // literally named `b/`: `diff --cc b/blob.bin` carries one
  // unprefixed path and no header pair, so nothing may strip `b/`.
  const std::string fixture = corpus_fixture("git_diff_cc_binary");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] b/blob.bin (binary)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] b/inb.txt (+5 -0)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] café.txt.bin (binary)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] say \"hi\".txt (+5 -0)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] tab\there.txt (+5 -0)")) << "got:\n" << *out;
  // A name holding a newline keeps git's own quoted spelling, with
  // the prefix stripped inside the quotes: one `[file]` line per
  // file, lossless, and spelled as `diff --cc` spelled it.
  EXPECT_TRUE(rtk::str::contains(*out, "[file] \"new\\nline.txt\" (+5 -0)")) << "got:\n" << *out;
  EXPECT_EQ(rtk::str::matches_count(*out, "[file] "), 11u) << "got:\n" << *out;
}

TEST(diff_cmd, hg_diff_echo_carries_one_revision) {
  // Real `hg diff` (not export): `diff -r <rev> <path>` with a single
  // `-r`, names with `a/`/`b/` prefixes, a tab and a `"` in names,
  // and hg's binary fact.
  const std::string fixture = corpus_fixture("hg_diff");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "hg diff must parse";
  for (const std::string_view label :
       {"[file] a and b.txt (+1 -1)", "[file] b/blob.bin (binary)", "[file] b/inb.txt (+1 -1)",
        "[file] back\\slash.txt (+1 -1)", "[file] café.txt (+1 -1)", "[file] colon: x.txt (+1 -1)",
        "[file] it's.txt (+1 -1)", "[file] say \"hi\".txt (+1 -1)",
        "[file] say \"hi\".txt.bin (binary)", "[file] tab\there.txt (+1 -1)",
        "[file] tab\there.txt.bin (binary)", "[file] trail .txt (+1 -1)"}) {
    EXPECT_TRUE(rtk::str::contains(*out, label)) << "missing " << rtk::str::debug(label) << ":\n"
                                                 << *out;
  }
  // `hg log -p`: a `changeset:` prologue at column 0 before every
  // changeset, then the two-`-r` echo; used to go raw on the latch.
  const std::string log = corpus_fixture("hg_log_p");
  const std::optional<std::string> log_out = detail::condense_unified_diff_strict(log);
  ASSERT_TRUE(log_out.has_value()) << "hg log -p must parse";
  EXPECT_TRUE(rtk::str::contains(*log_out, "[file] bin.dat (binary)")) << "got:\n" << *log_out;
  EXPECT_TRUE(rtk::str::contains(*log_out, "[file] f.txt (+1 -1)")) << "got:\n" << *log_out;
  EXPECT_TRUE(rtk::str::contains(*log_out, "[file] new.txt (+1 -0)")) << "got:\n" << *log_out;
  EXPECT_TRUE(rtk::str::contains(*log_out, "[file] old.txt (+0 -1)")) << "got:\n" << *log_out;
  EXPECT_FALSE(rtk::str::contains(*log_out, "summary")) << "hg prologue leaked:\n" << *log_out;
  // A binary-only changeset whose message has a marked, non-prose-
  // shaped line: hg's echo closes the region AND counts as reaching
  // its body, so rule 8's shape check does not send it raw.
  const std::string bin = corpus_fixture("hg_export_binary_only");
  const std::optional<std::string> bin_out = detail::condense_unified_diff_strict(bin);
  ASSERT_TRUE(bin_out.has_value()) << "must parse";
  EXPECT_EQ(*bin_out, "[file] b.dat (binary)");
}

TEST(diff_cmd, gnu_identical_and_differ_facts_are_entries) {
  // Real `diff -rus` / `diff -rq`: `Files X and Y are identical` and
  // `Files X and Y differ` share the `Binary files` shape.
  const std::string rus = corpus_fixture("diff_rus");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(rus);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] g2/c.txt (+1 -1)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] g2/s.txt (identical)")) << "got:\n" << *out;
  const std::string rq = corpus_fixture("diff_rq");
  const std::optional<std::string> rq_out = detail::condense_unified_diff_strict(rq);
  ASSERT_TRUE(rq_out.has_value()) << "must parse";
  EXPECT_EQ(*rq_out, "[file] g2/c.txt (differs)");
}

TEST(diff_cmd, a_leading_bom_does_not_hide_the_first_section) {
  // Real PowerShell 5.1 `git diff | Out-File -Encoding utf8`: a UTF-8
  // BOM in front of `diff --git`, CRLF line ends. The first section is
  // a binary, so nothing downstream re-opens it: without the strip
  // its `diff --git` line is prose and `blob.bin` has no entry.
  const std::string bom = corpus_fixture("git_diff_bom");
  ASSERT_TRUE(rtk::str::starts_with(bom, "\xEF\xBB\xBF"));
  ASSERT_TRUE(rtk::str::contains(bom, '\r'));
  const std::optional<std::string> out = detail::condense_stdin(bom);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::starts_with(*out, "[file] blob.bin (binary)\n")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] doomed.txt (deleted) (+0 -3)\n-line a\r\n"))
      << "CRLF content bytes must survive:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "(renamed from renamed_src.txt)")) << "got:\n" << *out;
}

TEST(diff_cmd, unquote_shell_decodes_every_segment_kind) {
  EXPECT_EQ(detail::unquote_shell("'only '$'\\303\\251''.txt'"), "only é.txt");
  EXPECT_EQ(detail::unquote_shell("'sp ace.txt'"), "sp ace.txt");
  EXPECT_EQ(detail::unquote_shell("$'\\x41\\e'"), "A\x1b");
  EXPECT_EQ(detail::unquote_shell("'it'\\''s'"), "it's");
  // diffutils >= 3.11 picks `"…"` for a name holding a `'`; only
  // `\"`, `\\`, `\$` and `` \` `` escape inside.
  EXPECT_EQ(detail::unquote_shell("\"Kyle's notes.txt\""), "Kyle's notes.txt");
  EXPECT_EQ(detail::unquote_shell("\"say \\\"hi\\\" \\$x\""), "say \"hi\" $x");
  EXPECT_EQ(detail::unquote_shell("bare.txt"), "bare.txt");
  // A decoded name that would split a `[file]` line, or is not
  // UTF-8, keeps the producer's own spelling.
  EXPECT_EQ(detail::unquote_shell("$'\\x41\\n'"), "$'\\x41\\n'");
  EXPECT_EQ(detail::dequote("\"a/new\\nline.txt\""), "\"a/new\\nline.txt\"");
  EXPECT_EQ(detail::dequote("\"a/caf\\351.txt\""), "\"a/caf\\351.txt\"");
  EXPECT_EQ(detail::dequote("\"a/quo\\\"te\\\\x\\t.txt\""), "a/quo\"te\\x\t.txt");
  EXPECT_EQ(detail::dequote("\"\\1\\12\""), "\"\\1\\12\"");
  EXPECT_EQ(detail::dequote("\"\\1\\7\""), "\x01\x07");
  EXPECT_EQ(detail::dequote("plain"), "plain");
  // The shared-tail split behind `diff --git X Y` and `Binary files
  // X and Y`: one path under two roots, at a `/` boundary only.
  EXPECT_EQ(detail::shared_tail("a/x/f", "b/x/f"), 4u);
  EXPECT_EQ(detail::shared_tail("./f", "../new/f"), 2u);
  EXPECT_EQ(detail::shared_tail("old/f", "bold/f"), 2u);
  EXPECT_EQ(detail::shared_tail("f", "new/f"), 1u);
  EXPECT_EQ(detail::shared_tail("f", "f"), 1u);
  EXPECT_FALSE(detail::shared_tail("x.bin", "y.bin").has_value());
  EXPECT_FALSE(detail::shared_tail("b.bin", "a and b.bin").has_value());
  EXPECT_EQ(detail::strip_timestamp("g1/ta\tb.txt\t2026-09-07 09:04:54 -0400"), "g1/ta\tb.txt");
  EXPECT_EQ(detail::strip_timestamp("a/tab\there.txt\tMon Sep 07 12:55:24 2026 +0000"),
            "a/tab\there.txt");
  EXPECT_EQ(detail::strip_timestamp("t.txt\t(revision 1)"), "t.txt");
  EXPECT_EQ(detail::strip_timestamp("a/sp ace.txt\t"), "a/sp ace.txt");
  EXPECT_EQ(detail::strip_timestamp("a/tab\tb.txt"), "a/tab\tb.txt");
}

TEST(diff_cmd, gnu_facts_the_parser_cannot_read_force_raw_even_after_an_entry) {
  // Real `LC_ALL=C diff -ru --no-dereference g1 g2` on trees holding a
  // fifo and a symlink: GNU sorts its output, so `Only in` parses
  // first and used to leave the latch unarmed; `b_fifo` and `b_link`
  // then vanished with no fallback.
  const std::string fixture = corpus_fixture("diff_ru_fifo_symlink");
  EXPECT_FALSE(detail::condense_unified_diff_strict(fixture).has_value());
  // The same hole, with a translated fact after an English one.
  const std::string mixed =
      "Only in g1: a_only.txt\nSeulement dans g2: b.txt\ndiff -ru g1/c.txt g2/c.txt\n--- "
      "g1/c.txt\n+++ g2/c.txt\n@@ -1 +1 @@\n-two\n+TWO\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(mixed).has_value());
  // And after a text section, with no echo left to arm anything.
  const std::string late =
      "diff -ru g1/c.txt g2/c.txt\n--- g1/c.txt\n+++ g2/c.txt\n@@ -1 +1 @@\n-two\n+TWO\nSymbolic "
      "links g1/l and g2/l differ\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(late).has_value());
}

TEST(diff_cmd, hg_export_with_a_binary_first_file_keeps_the_binary) {
  // Real `hg export tip` whose first changed file is binary: hg emits
  // its `diff -r` echo for it, then `Binary file bin.dat has changed`.
  // The message region used to stay open until the first header pair
  // and swallow the fact as prose.
  const std::string fixture = corpus_fixture("hg_export_binary");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] bin.dat (binary)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] f.txt (+1 -1)")) << "got:\n" << *out;
  // The fact arms are live inside the hg region as well, so the same
  // line without its echo is still a fact, not prose.
  const std::string no_echo = rtk::str::replace(
      fixture, "diff -r 344a53e211f0 -r f1f7989a6f4d bin.dat\n", "");
  const std::optional<std::string> out2 = detail::condense_unified_diff_strict(no_echo);
  ASSERT_TRUE(out2.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out2, "[file] bin.dat (binary)")) << "got:\n" << *out2;
}

TEST(diff_cmd, dirty_and_moved_submodule_is_one_entry) {
  // Real `git -c diff.ignoreSubmodules=none diff --submodule=log`: a
  // submodule that is untracked-dirty, modified-dirty and moved is
  // three lines — one path, one entry.
  const std::string fixture = corpus_fixture("git_diff_submodule_dirty_moved");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(
      *out, "[file] sub (submodule, untracked content, modified content, 7470085..66e6a8c)"))
      << "got:\n" << *out;
  EXPECT_EQ(rtk::str::matches_count(*out, "[file] sub"), 1u) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] o.txt (+1 -1)")) << "got:\n" << *out;
  // The direction qualifier rides along.
  const std::string diff =
      "Submodule café contains modified content\nSubmodule café e920674..659c607 (rewind):\n  < "
      "c2\ndiff --git a/o b/o\n--- a/o\n+++ b/o\n@@ -1 +1 @@\n-1\n+2\n";
  const std::optional<std::string> out2 = detail::condense_unified_diff_strict(diff);
  ASSERT_TRUE(out2.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(
      *out2, "[file] café (submodule, modified content, e920674..659c607 rewind)"))
      << "got:\n" << *out2;
  // Inside an mbox message the strict `<hex>..<hex>:` shape is a fact
  // too: `format-patch --submodule=log` puts it where a section goes.
  const std::string patch = corpus_fixture("git_format_patch_submodule");
  const std::optional<std::string> out3 = detail::condense_unified_diff_strict(patch);
  ASSERT_TRUE(out3.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out3, "[file] sub (submodule, e1269cf..4ef7e41)"))
      << "submodule bump in patch 1/2 vanished:\n" << *out3;
  EXPECT_TRUE(rtk::str::contains(*out3, "[file] t.txt (+1 -1)")) << "got:\n" << *out3;
  EXPECT_FALSE(rtk::str::contains(*out3, "s2")) << "log body leaked:\n" << *out3;
}

TEST(diff_cmd, word_diff_hunks_with_no_marked_line_fall_back_raw) {
  // Real `git diff --word-diff` where every hunk line is indented:
  // the inline `[-, -]{+, +}` markers sit behind the indent, so the
  // whole hunk is context by prefix and the file used to vanish
  // beside a binary sibling. A hunk that closes with no marked line
  // is not a unified-diff shape at all.
  const std::string fixture = corpus_fixture("git_diff_word_diff");
  EXPECT_FALSE(detail::condense_unified_diff_strict(fixture).has_value());
  // `-w` on a whitespace-only change: git omits the hunk entirely, so
  // an all-context hunk cannot come from there (real capture behind
  // `git_diff_truncated_raw.txt`, a `-w` stream).
}

TEST(diff_cmd, gnu_facts_sorted_before_the_first_arm_force_raw) {
  // GNU sorts its output: an unread fact (`File X is a directory
  // while file Y is a regular file`, a fifo line) may come BEFORE the
  // first `Only in` / `Files` line, and `-q` streams never carry an
  // echo, so those arms are the only thing that can settle it.
  const std::string dir_vs_file = corpus_fixture("diff_ru_dir_vs_file");
  EXPECT_FALSE(detail::condense_unified_diff_strict(dir_vs_file).has_value());
  const std::string fifo_first = corpus_fixture("diff_rq_fifo_first");
  EXPECT_FALSE(detail::condense_unified_diff_strict(fifo_first).has_value());
  const std::string bin_then_fr =
      "Binary files g1/b.bin and g2/b.bin differ\nSeulement dans g2: x.txt\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(bin_then_fr).has_value());
  // Each arm alone still condenses.
  const std::optional<std::string> one =
      detail::condense_unified_diff_strict("Files g1/c.txt and g2/c.txt differ\n");
  ASSERT_TRUE(one.has_value());
  EXPECT_EQ(*one, "[file] g2/c.txt (differs)");
}

TEST(diff_cmd, truncated_stream_ending_in_a_bare_header_forces_raw) {
  // Real `git diff -w | head -n 11`: the cut lands right after the
  // second file's `diff --git` + `index` lines. git never emits a
  // header-only section, so the file it names is lost content.
  const std::string fixture = corpus_fixture("git_diff_truncated");
  EXPECT_FALSE(detail::condense_unified_diff_strict(fixture).has_value());
  const std::string after_header =
      "diff --git a/f b/f\n--- a/f\n+++ b/f\n@@ -1 +1 @@\n-x\n+y\ndiff --git a/second "
      "b/second\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(after_header).has_value());
}


TEST(diff_cmd, diffutils_312_shell_quoting_round_trips) {
  // Real diffutils 3.12 captures: `"…"` for a name holding a `'`,
  // `$'\t'` for a tab, a quoted directory that itself holds `: `.
  const std::vector<std::pair<std::string, std::vector<std::string>>> cases = {
      {"diff_ru_312_apostrophe",
       {"[file] q2/Kyle's notes.txt (only in one side)", "[file] q2/bin's.dat (binary)",
        "[file] q2/it's.txt (+1 -1)", "[file] q2/ta\tb.txt (+1 -1)",
        "[file] q2/tab\tbin.dat (binary)"}},
      {"diff_ru_312_apostrophe_dirs",
       {"[file] Kyle's new/f.txt (+1 -1)", "[file] Kyle's new/only.txt (only in one side)"}},
      {"diff_ru_312_colon_dirs",
       {"[file] e: y/b.bin (binary)", "[file] e: y/f.txt (+1 -1)",
        "[file] e: y/only.txt (only in one side)"}},
      // Roots deeper than one component (`diff -ru . ../new`) and
      // roots literally named `a`/`b` (`diff -ru a b`).
      {"diff_ru_dot",
       {"[file] ../new/ lead.txt (", "[file] ../new/$'dollar.txt (", "[file] ../new/a/ina.txt (",
        "[file] ../new/a and b and c.txt (", "[file] ../new/a and b.bin (binary)",
        "[file] ../new/and/x and y.txt (", "[file] ../new/b/inb.txt (", "[file] ../new/café.bin (binary)",
        "[file] ./café.only (only in one side)", "[file] ../new/café.txt (",
        "[file] ../new/it's.bin (binary)", "[file] ../new/it's.only (only in one side)",
        "[file] ../new/it's.txt (", "[file] ../new/sp ace.txt (",
        "[file] ./x b/only and me.txt (only in one side)", "[file] ../new/x b/y.txt ("}},
      {"diff_ru_ab",
       {"[file] b/c.txt (+1 -1)", "[file] b/onlyb.txt (only in one side)",
        "[file] b/x/bin.dat (binary)"}},
  };
  for (const auto& [name, labels] : cases) {
    const std::optional<std::string> out = detail::condense_unified_diff_strict(corpus_fixture(name));
    ASSERT_TRUE(out.has_value()) << name << ": fell back to raw";
    for (const std::string& label : labels) {
      EXPECT_TRUE(rtk::str::contains(*out, label))
          << name << ": missing " << rtk::str::debug(label) << ":\n" << *out;
    }
    EXPECT_EQ(rtk::str::matches_count(*out, "[file] "), labels.size())
        << name << ": extra or missing entries:\n" << *out;
  }
}

TEST(diff_cmd, non_utf8_quoted_names_keep_gits_spelling) {
  // Real git on Latin-1 paths: `"a/caf\350.txt"` and `"a/caf\351.txt"`
  // are two files; decoding them lossily would collapse both to one
  // U+FFFD spelling. git's C-quoted form is kept whole instead.
  const std::string fixture = corpus_fixture("git_diff_latin1");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] \"caf\\350.txt\" (+1 -1)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] \"caf\\351.txt\" (+1 -1)")) << "got:\n" << *out;
  EXPECT_FALSE(rtk::str::contains(*out, "\uFFFD")) << "got:\n" << *out;
}

TEST(diff_cmd, git_stat_separator_and_format_b_prose_condense) {
  // Real `git log --stat -p`: a bare `---` between the message and
  // the diffstat used to read as lost content.
  const std::string stat = corpus_fixture("git_log_p_stat");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(stat);
  ASSERT_TRUE(out.has_value()) << "--stat -p must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] i.py (+1 -1)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] m.txt (mode changed)")) << "got:\n" << *out;
  // Real `git show --format=%B`: body prose starting with `diff `
  // used to arm the GNU latch and send the stream raw.
  const std::string b = corpus_fixture("git_show_format_B");
  const std::optional<std::string> b_out = detail::condense_unified_diff_strict(b);
  ASSERT_TRUE(b_out.has_value()) << "--format=%B must parse";
  EXPECT_EQ(*b_out, "[file] w.txt (+1 -0)\n+zz");
}

TEST(diff_cmd, combined_diffs_with_three_parents_parse) {
  // Real octopus merge: `@@@@` with three old ranges, via `git show
  // --cc` and via `git diff-tree -c` (`diff --combined`).
  for (const std::string_view name : {"git_show_cc_octopus", "git_diff_tree_combined"}) {
    const std::optional<std::string> out = detail::condense_unified_diff_strict(corpus_fixture(name));
    ASSERT_TRUE(out.has_value()) << name << " must parse";
    EXPECT_EQ(*out, "[file] x.txt (+1 -1)\n---2\n+++EVIL") << name;
  }
}

TEST(diff_cmd, svn_copy_target_without_content_is_listed) {
  // Real `svn diff` after `svn mv`: the target's `Index:` section is
  // empty by construction — listed, not raw, and not dropped.
  const std::string fixture = corpus_fixture("svn_diff_move");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] moved.txt (no content)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] t.txt (+0 -1)")) << "got:\n" << *out;
}

TEST(diff_cmd, common_subdirectories_line_is_dropped) {
  // Real `diff -u g1 g2` (no `-r`): informational, no file.
  const std::string fixture = corpus_fixture("diff_u_common_subdirs");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_EQ(*out, "[file] g2/c.txt (+1 -1)\n-two\n+TWO");
}

TEST(diff_cmd, mbox_prose_quoting_a_hunk_stays_prose) {
  // Real `git format-patch` whose message quotes an old hunk at
  // column 0: rule 5 leaves it prose (no section is open) and rule 8
  // exempts its marked lines.
  const std::string fixture = corpus_fixture("git_format_patch_quoted_hunk");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_EQ(rtk::str::matches_count(*out, "[file] "), 1u) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] f (+1 -1)")) << "got:\n" << *out;
  // A stat-ful patch whose FIRST section lost its headers while the
  // second survived: `past_diffstat` is what catches it.
  const std::string lost =
      "From 0e7632a01b00c70cbc9dafcf1f23c71fa6b10de1 Mon Sep 17 00:00:00 2001\nSubject: [PATCH] "
      "two files\n\n---\n x.txt | 2 +-\n y.txt | 2 +-\n 2 files changed, 2 insertions(+), 2 "
      "deletions(-)\n\n-a\n+b\ndiff --git a/y.txt b/y.txt\n--- a/y.txt\n+++ b/y.txt\n@@ -1 +1 "
      "@@\n-p\n+q\n-- \n2.54.0\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(lost).has_value());
  // `format-patch --interdiff`: the interdiff block is indented and
  // stays prose; `diff -u --label OLD --label NEW` names by label.
  const std::string inter = corpus_fixture("git_format_patch_interdiff");
  const std::optional<std::string> inter_out = detail::condense_unified_diff_strict(inter);
  ASSERT_TRUE(inter_out.has_value()) << "must parse";
  EXPECT_EQ(*inter_out, "[file] v.txt (new file) (+1 -0)\n+v2");
  const std::string label = corpus_fixture("diff_u_label");
  const std::optional<std::string> label_out = detail::condense_unified_diff_strict(label);
  ASSERT_TRUE(label_out.has_value()) << "must parse";
  EXPECT_EQ(*label_out, "[file] NEW (+1 -1)\n-two\n+TWO");
}

TEST(diff_cmd, non_ascii_names_never_panic_in_the_shared_tail_scan) {
  // Real `git diff --cached -M` with `core.quotepath=false` on a
  // rename between two emoji names: `😀` and `🙀` share trailing
  // bytes, and the byte-wise suffix scan used to slice mid-character
  // and abort the process — no output, not even the raw fallback.
  const std::string fixture = corpus_fixture("git_diff_emoji_rename");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_EQ(*out, "[file] 🙀.txt (renamed from 😀.txt) (+1 -0)\n+world");
  // The shared bytes of two different characters are not a tail.
  EXPECT_FALSE(detail::shared_tail("😀.txt", "🙀.txt").has_value());
  EXPECT_FALSE(detail::shared_tail("a/é.txt", "b/©.txt").has_value());
  EXPECT_EQ(detail::shared_tail("a/😀.txt", "b/😀.txt"), 9u);
  // GNU 3.12 shell-quotes the same bytes; `diff --no-index` under
  // `--no-prefix` names two unrelated binaries.
  const std::string gnu =
      "Binary files ''$'\\360\\237\\230\\200''.bin' and ''$'\\360\\237\\231\\200''.bin' "
      "differ\n";
  const std::optional<std::string> gnu_out = detail::condense_unified_diff_strict(gnu);
  ASSERT_TRUE(gnu_out.has_value());
  EXPECT_EQ(*gnu_out, "[file] 🙀.bin (binary)");
}

TEST(diff_cmd, no_index_paths_keep_their_directories) {
  // Real `git diff --no-index d1/f.txt d2/f.txt`: `a/d1/f.txt` vs
  // `b/d2/f.txt` — the prefix is one component, the rest is path.
  const std::string dirs = corpus_fixture("git_diff_no_index_dirs");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(dirs);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_EQ(*out, "[file] d2/f.txt (+1 -1)\n-one\n+two");
  // Real `git diff --no-index --no-prefix x.bin y.bin`: no shared
  // tail, no `b/` — the last word names it.
  const std::string bins = corpus_fixture("git_diff_no_index_no_prefix_bin");
  const std::optional<std::string> bins_out = detail::condense_unified_diff_strict(bins);
  ASSERT_TRUE(bins_out.has_value());
  EXPECT_EQ(*bins_out, "[file] y.bin (binary)");
}

TEST(diff_cmd, bare_only_in_with_a_colon_root_uses_the_streams_roots) {
  // Real diffutils 3.10 `diff -ru 'd: x' 'e: y'`: the `Only in` line
  // is bare, so `e: y: only.txt` is ambiguous on its own; the echo,
  // the header pair and the `Binary files` line already named the
  // roots, and the split follows them.
  const std::string fixture = corpus_fixture("diff_ru_310_colon_dirs");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  for (const std::string_view label : {"[file] e: y/b.bin (binary)", "[file] e: y/f.txt (+1 -1)",
                                       "[file] e: y/only.txt (only in one side)"}) {
    EXPECT_TRUE(rtk::str::contains(*out, label)) << "missing " << label << ":\n" << *out;
  }
  EXPECT_EQ(rtk::str::matches_count(*out, "[file] "), 3u) << "got:\n" << *out;
}

TEST(diff_cmd, tab_names_survive_hg_nodates) {
  // Real `hg diff --nodates` on `v<TAB>2.txt`: no timestamp follows
  // the tab, and `2.txt` is not timestamp-shaped.
  const std::string fixture = corpus_fixture("hg_diff_nodates_tab");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_EQ(*out, "[file] v\t2.txt (+1 -1)\n-two\n+TWO");
  EXPECT_EQ(detail::strip_timestamp("a/ta\tYes.txt"), "a/ta\tYes.txt");
  EXPECT_EQ(detail::strip_timestamp("a/v\t2.txt"), "a/v\t2.txt");
  EXPECT_EQ(detail::strip_timestamp("/dev/null\tThu Jan 01 00:00:00 1970 +0000"), "/dev/null");
}

TEST(diff_cmd, unmerged_fact_cut_by_a_newline_folds_into_its_section) {
  // Real `git diff --ours` on a conflicted `nl\nx.txt`: git prints
  // the fact line unquoted, so the newline splits it; the section
  // keeps the quoted spelling and the fact folds into it.
  const std::string fixture = corpus_fixture("git_diff_ours_newline");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] \"nl\\nx.txt\" (unmerged) (+4 -0)"))
      << "got:\n" << *out;
  EXPECT_FALSE(rtk::str::contains(*out, "[file] nl ")) << "phantom entry:\n" << *out;
  EXPECT_FALSE(rtk::str::contains(*out, "[file] \"b/nl"))
      << "prefix left inside the quotes:\n" << *out;
}

TEST(diff_cmd, quoted_names_have_one_spelling_across_a_stream) {
  // Real `git log -p` (Docker git 2.47) over renames of a Latin-1
  // name, a newline name, a `"`-leading name and a backslash name:
  // the retained quoted spelling never carries the prefix inside the
  // quotes, so `rename to` and the header pair agree.
  const std::string fixture = corpus_fixture("git_log_p_quoted_renames");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "(renamed from \"caf\\351.txt\")")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] \"caf\\351.txt\" (+1 -1)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "(renamed from \"nl\\nx.txt\")")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out,
                                 "[file] back\\slash2.txt (renamed from back\\slash.txt)"))
      << "got:\n" << *out;
  // The file that really lives under `b/` keeps exactly one `b/`.
  EXPECT_TRUE(rtk::str::contains(*out, "[file] \"b/caf\\351.txt\" (+1 -1)")) << "got:\n" << *out;
  EXPECT_FALSE(rtk::str::contains(*out, "\"b/b/")) << "prefix left inside the quotes:\n" << *out;
  EXPECT_FALSE(rtk::str::contains(*out, "\"a/")) << "prefix left inside the quotes:\n" << *out;
}

TEST(diff_cmd, real_captures_pin_the_remaining_producer_shapes) {
  // `git format-patch --stdout --no-stat --cover-letter -2`: the
  // `--no-stat` region is judged by shape (rule 8) — bullets and a
  // column-0 `--no-stat` stay prose, both sections render.
  const std::string no_stat = corpus_fixture("git_format_patch_no_stat_cover");
  const std::optional<std::string> no_stat_out = detail::condense_unified_diff_strict(no_stat);
  ASSERT_TRUE(no_stat_out.has_value());
  EXPECT_EQ(*no_stat_out,
            "[file] bin.dat (binary)\n[file] dst.txt (renamed from src.txt) (+1 -0)\n+three\n[file] "
            "f.txt (+1 -1)\n-b\n+B\n[file] f.txt (+1 -1)\n-c\n+C");
  // `git diff --cached --color=always`: git colours the marker and
  // the content separately; content lines keep their own bytes.
  const std::string color = corpus_fixture("git_diff_color");
  const std::optional<std::string> color_out = detail::condense_unified_diff_strict(color);
  ASSERT_TRUE(color_out.has_value());
  EXPECT_EQ(*color_out,
            "[file] bin.dat (binary)\n[file] dst.txt (renamed from src.txt) (+1 -0)\n\x1b[32m+\x1b[m"
            "\x1b[32mthree\x1b[m\n[file] f.txt (+1 -1)\n\x1b[31m-b\x1b[m\n\x1b[32m+\x1b[m\x1b[32mB"
            "\x1b[m");
  // `git diff --cached -M --no-prefix`: `diff --git src.txt dst.txt`
  // shares no tail; `rename to` names it and the pair may not.
  const std::string np = corpus_fixture("git_diff_no_prefix_rename");
  const std::optional<std::string> np_out = detail::condense_unified_diff_strict(np);
  ASSERT_TRUE(np_out.has_value()) << "must parse";
  EXPECT_TRUE(rtk::str::contains(*np_out, "[file] dst.txt (renamed from src.txt) (+1 -0)"))
      << "got:\n" << *np_out;
  // `--submodule=diff`: nested column-0 sections under the range.
  const std::string sd = corpus_fixture("git_diff_submodule_diff");
  const std::optional<std::string> sd_out = detail::condense_unified_diff_strict(sd);
  ASSERT_TRUE(sd_out.has_value());
  EXPECT_EQ(*sd_out,
            "[file] o.txt (+1 -1)\n-k\n+k2\n[file] sub (submodule, 0641fef..19e2e29)\n[file] "
            "sub/s.txt (+1 -1)\n-s\n+s2\n[file] sub/sb.bin (binary)");
  // `git log --numstat -p`: `-<TAB>-<TAB>b.bin` before the diff.
  const std::string ns = corpus_fixture("git_log_numstat_p");
  const std::optional<std::string> ns_out = detail::condense_unified_diff_strict(ns);
  ASSERT_TRUE(ns_out.has_value()) << "--numstat -p must parse";
  EXPECT_TRUE(rtk::str::contains(*ns_out, "[file] b.bin (binary)")) << "got:\n" << *ns_out;
  EXPECT_TRUE(rtk::str::contains(*ns_out, "[file] d/e/f (+1 -0)")) << "got:\n" << *ns_out;
  // `hg log -p --template '{node|short} {desc}\n'`: a prose prologue
  // with no `changeset:` line, then hg's echo — prose is not a fact.
  const std::string tmpl = corpus_fixture("hg_log_p_template");
  const std::optional<std::string> tmpl_out = detail::condense_unified_diff_strict(tmpl);
  ASSERT_TRUE(tmpl_out.has_value()) << "templated hg log must parse";
  EXPECT_TRUE(rtk::str::contains(*tmpl_out, "[file] bin.dat (binary)")) << "got:\n" << *tmpl_out;
  EXPECT_TRUE(rtk::str::contains(*tmpl_out, "[file] f.txt (+1 -1)")) << "got:\n" << *tmpl_out;
  // `LC_ALL=fr_FR.UTF-8 diff -u`: the marker is localized, position
  // decides — kept after `-x` and after `+y`.
  const std::string fr = corpus_fixture("diff_u_fr_no_newline");
  const std::optional<std::string> fr_out = detail::condense_unified_diff_strict(fr);
  ASSERT_TRUE(fr_out.has_value());
  EXPECT_EQ(*fr_out,
            "[file] n2 (+1 -1)\n-x\n\\ Pas de fin de ligne à la fin du fichier\n+y\n\\ Pas de fin de "
            "ligne à la fin du fichier");
  // A git binary section followed by another producer's header pair
  // (two streams concatenated): the pair opens its own section
  // rather than renaming the binary one and stealing its note.
  const std::string concat =
      "diff --git a/x.bin b/x.bin\nindex 1111111..2222222 100644\nBinary files a/x.bin and "
      "b/x.bin differ\n--- g1/m.txt\t2026-01-01 00:00:00.000000000 +0000\n+++ "
      "g2/m.txt\t2026-01-01 00:00:00.000000000 +0000\n@@ -1 +1 @@\n-x\n+y\n";
  const std::optional<std::string> concat_out = detail::condense_unified_diff_strict(concat);
  ASSERT_TRUE(concat_out.has_value());
  EXPECT_EQ(*concat_out, "[file] x.bin (binary)\n[file] g2/m.txt (+1 -1)\n-x\n+y");
  EXPECT_EQ(detail::unquote_shell("$'caf\\351.txt'"), "$'caf\\351.txt'");
}


TEST(diff_cmd, documented_bounds_hold) {
  // The doc comment's "noise, not loss" bounds, executable.
  // Rule 4: mbox prose quoting a whole well-formed header-plus-hunk
  // block fabricates a phantom entry.
  const std::string phantom =
      "From 0e7632a01b00c70cbc9dafcf1f23c71fa6b10de1 Mon Sep 17 00:00:00 2001\nSubject: [PATCH] "
      "x\n\nThe old change was:\n--- a/f\n+++ b/f\n@@ -1 +1 @@\n-x\n+y\n---\n g | 2 +-\n 1 file "
      "changed, 1 insertion(+), 1 deletion(-)\n\ndiff --git a/g b/g\n--- a/g\n+++ b/g\n@@ -1 +1 "
      "@@\n-p\n+q\n-- \n2.54.0\n";
  const std::optional<std::string> out = detail::condense_unified_diff_strict(phantom);
  ASSERT_TRUE(out.has_value()) << "noise, not raw";
  EXPECT_EQ(rtk::str::matches_count(*out, "[file] "), 2u) << "got:\n" << *out;
  // Rule 7: a stale `--` in a malformed mbox stream is swallowed.
  const std::string stale =
      "From 0e7632a01b00c70cbc9dafcf1f23c71fa6b10de1 Mon Sep 17 00:00:00 2001\nSubject: [PATCH] "
      "x\n\n---\n g | 2 +-\n 1 file changed, 1 insertion(+), 1 deletion(-)\n\ndiff --git a/g "
      "b/g\n--- a/g\n+++ b/g\n@@ -1 +1 @@\n-p\n+q\n--\n-- \n2.54.0\n";
  EXPECT_TRUE(detail::condense_unified_diff_strict(stale).has_value());
  // Rule 8: prose imitating a diffstat line ends the exemption early,
  // but format-patch's own `---` + diffstat right after is read as
  // the stat separator, so the patch still condenses; a marked line
  // between the two is lost content and falls back raw.
  const std::string fake_stat =
      "From 0e7632a01b00c70cbc9dafcf1f23c71fa6b10de1 Mon Sep 17 00:00:00 2001\nSubject: [PATCH] "
      "x\n\n rows | 3\n---\n g | 2 +-\n 1 file changed, 1 insertion(+), 1 deletion(-)\n\ndiff "
      "--git a/g b/g\n--- a/g\n+++ b/g\n@@ -1 +1 @@\n-p\n+q\n-- \n2.54.0\n";
  const std::optional<std::string> fake_out = detail::condense_unified_diff_strict(fake_stat);
  ASSERT_TRUE(fake_out.has_value()) << "noise, not raw";
  EXPECT_TRUE(rtk::str::contains(*fake_out, "[file] g (+1 -1)")) << "got:\n" << *fake_out;
  EXPECT_FALSE(detail::condense_unified_diff_strict(
                   rtk::str::replace(fake_stat, " rows | 3\n", " rows | 3\n-lost\n"))
                   .has_value());
  // Rule 8: a bodyless `--no-stat` region whose prose wraps a short
  // option to column 0 falls back raw.
  const std::string short_form =
      "From aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa Mon Sep 17 00:00:00 2001\nSubject: [PATCH "
      "1/2] one\n\nPass\n-p\nto it.\n-- \n2.54.0\n\nFrom bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb Mon "
      "Sep 17 00:00:00 2001\nSubject: [PATCH 2/2] two\n\ndiff --git a/y.txt b/y.txt\n--- a/y.txt\n+++ "
      "b/y.txt\n@@ -1 +1 @@\n-p\n+q\n-- \n2.54.0\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(short_form).has_value());
}

TEST(diff_cmd, overconsumed_budget_falls_back_to_raw) {
  // One more body line than the `@@` budget allows: the line is
  // budget-owed content the parser cannot place.
  const std::string diff = "--- a/f\n+++ b/f\n@@ -1,2 +1,1 @@\n-a\n+b\n+c\n-d\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(diff).has_value());
}

/// Real captures that MUST fall back raw: each pins a producer shape
/// the parser declines rather than guesses at.
TEST(diff_cmd, raw_corpus_falls_back_byte_exact) {
  for (const std::string_view name : {"diff_ru_fr", "diff_ru_fifo_symlink", "svn_diff_propchange",
                                      "git_diff_word_diff", "diff_ru_dir_vs_file",
                                      "diff_rq_fifo_first", "git_diff_truncated",
                                      "diff_ru_fr_fact_after_section"}) {
    const std::string fixture = corpus_fixture(name);
    EXPECT_FALSE(detail::condense_unified_diff_strict(fixture).has_value())
        << name << ": must fall back raw";
    EXPECT_EQ(condense_unified_diff(fixture), fixture) << name << ": not byte-exact";
  }
}

TEST(diff_cmd, hg_export_condenses_despite_its_prologue_and_diff_echo) {
  // Real `hg export tip` (Mercurial 7.0.1): `# …` headers and the
  // message at column 0, then a `diff -r <a> -r <b> <file>` echo before
  // each header pair. The prose used to latch `dropped_prologue`, and
  // the echo then turned it into a whole-stream raw fallback: 0%
  // savings for a whole producer. The changeset header now opens a
  // message region, like an mbox `From`.
  const std::string fixture = corpus_fixture("hg_export");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "hg export must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] f.txt (+1 -1)")) << "got:\n" << *out;
  EXPECT_TRUE(rtk::str::contains(*out, "[file] g.txt (+1 -0)")) << "got:\n" << *out;
  EXPECT_FALSE(rtk::str::contains(*out, "bullet")) << "message prose leaked:\n" << *out;
  // The message region ends at the first file header; the second
  // echo arrives outside it and still marks the `diff -r` context, so
  // an unread column-0 line after it forces raw as in any GNU stream.
  const std::string with_fact = fmt::format("{}Seulement dans b: h.txt\n", fixture);
  EXPECT_FALSE(detail::condense_unified_diff_strict(with_fact).has_value());
}

TEST(diff_cmd, no_newline_marker_stays_attached_to_the_line_it_describes) {
  // Real `git diff` of two files: `f.txt` changes its first line while
  // its unchanged last line lacks a newline (marker after a context
  // line), and `g.txt` gains a trailing newline (marker after `-y`).
  // The first marker used to land under `+A` and claim the ADDED line
  // had no newline; it must be dropped. The second is the witness of
  // a newline-only change and must stay right under `-y`.
  const std::string fixture = corpus_fixture("git_diff_no_newline");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(fixture);
  ASSERT_TRUE(out.has_value()) << "must parse";
  const std::vector<std::string_view> lines = rtk::str::lines(*out);
  size_t f = lines.size();
  for (size_t k = 0; k < lines.size(); ++k) {
    if (lines[k] == "[file] f.txt (+1 -1)") {
      f = k;
      break;
    }
  }
  ASSERT_LT(f, lines.size()) << "f.txt entry";
  ASSERT_LT(f + 2, lines.size());
  EXPECT_EQ(lines[f], "[file] f.txt (+1 -1)");
  EXPECT_EQ(lines[f + 1], "-a");
  EXPECT_EQ(lines[f + 2], "+A");
  ASSERT_LT(f + 3, lines.size());
  EXPECT_TRUE(rtk::str::starts_with(lines[f + 3], "[file] g.txt"))
      << "marker after a context line leaked under +A:\n" << *out;
  const size_t g = f + 3;
  ASSERT_LT(g + 3, lines.size());
  EXPECT_EQ(lines[g], "[file] g.txt (+1 -1)");
  EXPECT_EQ(lines[g + 1], "-y");
  EXPECT_EQ(lines[g + 2], "\\ No newline at end of file");
  EXPECT_EQ(lines[g + 3], "+y");
}

TEST(diff_cmd, crlf_content_bytes_survive_verbatim) {
  // Reproducer 11: `lines()` stripped the `\r`, so a CRLF-only change
  // rendered as two identical lines. Content is now byte-faithful.
  const std::string fixture = corpus_fixture("diff_u_crlf");
  const std::string out = condense_unified_diff(fixture);
  bool removed_cr = false, added_cr = false;
  for (const std::string_view l : rtk::str::split(out, '\n')) {
    if (l == "-change me\r") removed_cr = true;
    if (l == "+change me now\r") added_cr = true;
  }
  EXPECT_TRUE(removed_cr) << "CR byte lost from removed line:\n" << rtk::str::debug(out);
  EXPECT_TRUE(added_cr) << "CR byte lost from added line:\n" << rtk::str::debug(out);
}

TEST(diff_cmd, plain_diff_u_timestamps_do_not_pollute_the_name) {
  // Reproducer 12 (second half): `diff -u` appends `\t<timestamp>` to
  // the header names.
  const std::string fixture = corpus_fixture("diff_u");
  const std::string out = condense_unified_diff(fixture);
  const std::vector<std::string_view> out_lines = rtk::str::lines(out);
  const std::string_view label = out_lines.empty() ? std::string_view("") : out_lines[0];
  EXPECT_TRUE(rtk::str::starts_with(label, "[file] ") && !rtk::str::contains(label, "2026-"))
      << "timestamp leaked into name: " << label;
}

TEST(diff_cmd, b_prefix_is_stripped_exactly_once) {
  // Reproducer 12 (first half): `trim_start_matches("b/")` stripped
  // repeatedly, so `b/b/x.rs` (a file in a literal `b/` directory)
  // became `x.rs`.
  const std::string diff =
      "diff --git a/b/x.rs b/b/x.rs\n--- a/b/x.rs\n+++ b/b/x.rs\n@@ -1 +1 @@\n-old\n+new\n";
  const std::string out = condense_unified_diff(diff);
  EXPECT_TRUE(rtk::str::contains(out, "[file] b/x.rs (+1 -1)")) << "got:\n" << out;
}

TEST(diff_cmd, no_prefix_streams_keep_a_and_b_directories) {
  // `git diff --no-prefix` (or `diff.noprefix=true`) emits bare paths,
  // so a leading `a/` or `b/` is a directory, not a prefix to strip.
  // The `diff --git X Y` line settles it — `--no-prefix` repeats one
  // path — including for creations and deletions, where the header
  // pair has a `/dev/null` side and cannot decide on its own. Real
  // `git diff --cached --no-prefix` capture: a modify and a creation
  // under `b/`, a deletion under `a/`, and a path with a space (git
  // appends a tab to those header names).
  const std::string fixture = corpus_fixture("git_diff_no_prefix");
  const std::string out = condense_unified_diff(fixture);
  EXPECT_NE(out, fixture) << "--no-prefix stream fell back to raw";
  for (const std::string_view want : {"[file] a/y.rs (deleted) (+0 -1)",
                                      "[file] b/has space.txt (+1 -0)", "[file] b/x.rs (+1 -1)",
                                      "[file] b/z.rs (new file) (+1 -0)"}) {
    bool found = false;
    for (const std::string_view l : rtk::str::lines(out)) {
      if (l == want) found = true;
    }
    EXPECT_TRUE(found) << "missing " << rtk::str::debug(want) << " in:\n" << out;
  }
  // A prefixed pair with no `diff --git` line still strips once, an
  // unprefixed pair (`diff -u` of two files in a `b/` directory)
  // repeats the path and keeps it, and a prefixed path with a space
  // is still two distinct halves.
  const std::string bare_prefixed = "--- a/b/x.rs\n+++ b/b/x.rs\n@@ -1 +1 @@\n-old\n+new\n";
  EXPECT_TRUE(rtk::str::contains(condense_unified_diff(bare_prefixed), "[file] b/x.rs (+1 -1)"));
  const std::string bare_plain =
      "--- b/x.rs\t2026-01-01\n+++ b/x.rs\t2026-01-02\n@@ -1 +1 @@\n-old\n+new\n";
  EXPECT_TRUE(rtk::str::contains(condense_unified_diff(bare_plain), "[file] b/x.rs (+1 -1)"));
  const std::string spaced =
      "diff --git a/foo bar b/foo bar\n--- a/foo bar\t\n+++ b/foo bar\t\n@@ -1 +1 @@\n-old\n+new\n";
  EXPECT_TRUE(rtk::str::contains(condense_unified_diff(spaced), "[file] foo bar (+1 -1)"));
  // `diff --cc <path>` carries one path; a file named `a a` must not
  // read as `a` repeated.
  const std::string cc = "diff --cc a a\n--- a/a a\n+++ b/a a\n@@@ -1,1 -1,1 +1,1 @@@\n- x\n -y\n++z\n";
  const std::string cc_out = condense_unified_diff(cc);
  EXPECT_TRUE(rtk::str::contains(cc_out, "[file] a a (+1 -2)")) << "got:\n" << cc_out;
}

TEST(diff_cmd, backslash_line_away_from_a_hunk_is_prose) {
  // Rule 1b keeps the new-side `\ No newline` marker only on the line
  // right after the budget closes. A `\` line anywhere else outside a
  // hunk used to be appended to the section as if it were the marker,
  // rendering prose as diff content.
  const std::string diff =
      "--- a/f\n+++ b/f\n@@ -1 +1 @@\n-old\n+new\n\\ No newline at end of file\nsome trailing "
      "prose\n\\ this is prose, not a diff marker\n";
  const std::string out = condense_unified_diff(diff);
  EXPECT_TRUE(rtk::str::contains(out, "[file] f (+1 -1)")) << "got:\n" << out;
  bool marker = false;
  for (const std::string_view l : rtk::str::lines(out)) {
    if (l == "\\ No newline at end of file") marker = true;
  }
  EXPECT_TRUE(marker);
  EXPECT_FALSE(rtk::str::contains(out, "this is prose"))
      << "stray backslash line rendered as content:\n" << out;
}

TEST(diff_cmd, mbox_marked_lines_past_the_diffstat_fall_back_to_raw) {
  // A format-patch series with the second patch's `diff --git` /
  // `---` / `+++` / `@@` block stripped (a hand-edited patch, a mail
  // client's reflow). The orphaned hunk body sits in the mbox message
  // region past the diffstat, where the prose exemption used to
  // swallow it; nothing in the output suggested it was incomplete.
  const std::string series =
      "From fe6a6d0d8316535b5ac232f5d7cc6d227b187b9e Mon Sep 17 00:00:00 2001\nSubject: [PATCH "
      "1/2] one\n\n- a bullet in the message\n---\n x.txt | 2 +-\n 1 file changed, 1 insertion(+), "
      "1 deletion(-)\n\ndiff --git a/x.txt b/x.txt\n--- a/x.txt\n+++ b/x.txt\n@@ -1 +1 @@\n-a\n+b\n-- "
      "\n2.54.0\n\nFrom 0e7632a01b00c70cbc9dafcf1f23c71fa6b10de1 Mon Sep 17 00:00:00 "
      "2001\nSubject: [PATCH 2/2] two\n\n- another bullet\n---\n y.txt | 2 +-\n 1 file changed, 1 "
      "insertion(+), 1 deletion(-)\n\n-p\n+q\n-- \n2.54.0\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(series).has_value())
      << "orphaned hunk body in an mbox region was dropped";
  // The intact series (with the block restored) still parses, bullets
  // and separators included, and the signature is not counted.
  const std::string intact = rtk::str::replace(
      series, "\n-p\n+q\n",
      "\ndiff --git a/y.txt b/y.txt\n--- a/y.txt\n+++ b/y.txt\n@@ -1 +1 @@\n-p\n+q\n");
  const std::optional<std::string> out = detail::condense_unified_diff_strict(intact);
  ASSERT_TRUE(out.has_value()) << "intact series must parse";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] y.txt (+1 -1)")) << "got:\n" << *out;
  EXPECT_FALSE(rtk::str::contains(*out, "bullet")) << "got:\n" << *out;
  // Version notes between `---` and the diffstat (the kernel / b4
  // convention) are column-0 bullets past the separator; they must
  // stay prose, which is why the tolerance ends at the diffstat and
  // not at `---`.
  const std::string notes = rtk::str::replace(
      intact, "---\n y.txt | 2 +-", "---\nChanges in v2:\n- rebased\n- dropped the hack\n\n y.txt | 2 +-");
  const std::optional<std::string> notes_out = detail::condense_unified_diff_strict(notes);
  ASSERT_TRUE(notes_out.has_value()) << "version notes must stay prose";
  EXPECT_TRUE(rtk::str::contains(*notes_out, "[file] y.txt (+1 -1)")) << "got:\n" << *notes_out;
  EXPECT_FALSE(rtk::str::contains(*notes_out, "rebased")) << "got:\n" << *notes_out;
}

TEST(diff_cmd, a_prose_table_is_not_a_diffstat) {
  // A markdown table in the commit message is space-indented and holds
  // a ` | `, but it is prose: the bullet after it must stay prose too,
  // not read as a marked line past the diffstat.
  const std::string base =
      "From fe6a6d0d8316535b5ac232f5d7cc6d227b187b9e Mon Sep 17 00:00:00 2001\nSubject: [PATCH] "
      "one\n\n col | val\n --- | ---\n row | text\n- a bullet after the table\n---\nSTAT\n 1 file "
      "changed, 1 insertion(+), 1 deletion(-)\n\ndiff --git a/x.txt b/x.txt\n--- a/x.txt\n+++ "
      "b/x.txt\n@@ -1 +1 @@\n-a\n+b\n-- \n2.54.0\n";
  const std::optional<std::string> out =
      detail::condense_unified_diff_strict(rtk::str::replace(base, "STAT", " x.txt | 2 +-"));
  ASSERT_TRUE(out.has_value()) << "a table in the message must not force raw";
  EXPECT_TRUE(rtk::str::contains(*out, "[file] x.txt (+1 -1)")) << "got:\n" << *out;
  EXPECT_FALSE(rtk::str::contains(*out, "bullet")) << "got:\n" << *out;

  // Every diffstat shape format-patch emits still ends the tolerance,
  // so a marked line after one is still lost content. The bare count
  // covers a pure rename or mode change, which stats as `0`.
  for (const std::string_view stat :
       {" x.txt                        |   2 +-",
        " added.txt                    |   1 +",
        " img.png                      | Bin 7 -> 12 bytes",
        " img.png                      | Bin",
        " rename_me.txt => renamed.txt |   0",
        " {a => b}/file.txt            |   2 +-",
        " a | b.txt                    |   2 +-"}) {
    const std::string lost =
        rtk::str::replace(rtk::str::replace(base, "STAT", stat),
                          "\ndiff --git a/x.txt b/x.txt\n--- a/x.txt\n+++ b/x.txt\n@@ -1 +1 @@\n",
                          "\n");
    EXPECT_FALSE(detail::condense_unified_diff_strict(lost).has_value())
        << "marked line past the diffstat " << rtk::str::debug(stat) << " was dropped";
  }
}

TEST(diff_cmd, a_bodyless_region_is_judged_by_shape) {
  // `--no-stat` has no diffstat to end rule 8's tolerance, so a region
  // that never reaches a file header is settled at its close. An
  // orphaned hunk body is not bullet-shaped => raw.
  const std::string series =
      "From aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa Mon Sep 17 00:00:00 2001\nSubject: [PATCH "
      "1/2] one\n\nBODY\n-- \n2.54.0\n\nFrom bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb Mon Sep 17 "
      "00:00:00 2001\nSubject: [PATCH 2/2] two\n\ndiff --git a/y.txt b/y.txt\n--- a/y.txt\n+++ "
      "b/y.txt\n@@ -1 +1 @@\n-p\n+q\n-- \n2.54.0\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(rtk::str::replace(series, "BODY", "-a\n+b"))
                   .has_value())
      << "an orphaned no-stat body must fall back raw";
  // Closing at end of stream, not at a separator, judges it the same.
  const std::string last =
      "From bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb Mon Sep 17 00:00:00 2001\nSubject: [PATCH "
      "1/2] one\n\ndiff --git a/y.txt b/y.txt\n--- a/y.txt\n+++ b/y.txt\n@@ -1 +1 @@\n-p\n+q\n-- "
      "\n2.54.0\n\nFrom aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa Mon Sep 17 00:00:00 "
      "2001\nSubject: [PATCH 2/2] two\n\n-a\n+b\n-- \n2.54.0\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(last).has_value())
      << "an orphaned body at end of stream must fall back raw";

  // Bodyless by construction - a cover letter or an `--always` empty
  // commit - writes bullets, and bullets keep their shape.
  for (const std::string_view prose :
       {"- first, it changes a to b\n- second, it changes b to c",
        "Before and after:\n- old_value = 1\n+ new_value = 2",
        "A rule:\n---------\nand a bullet:\n- done",
        // Prose that wrapped a long option to column 0, which is how
        // 11.7% of this repo's marked-line messages break bullet shape.
        "The relevant invocation is\n--no-stat --cover-letter\nwhich changes nothing here."}) {
    const std::optional<std::string> out =
        detail::condense_unified_diff_strict(rtk::str::replace(series, "BODY", prose));
    ASSERT_TRUE(out.has_value()) << "a bodyless region of prose must not force raw";
    EXPECT_TRUE(rtk::str::contains(*out, "[file] y.txt (+1 -1)")) << "got:\n" << *out;
  }
}

TEST(diff_cmd, u0_and_omitted_counts_parse) {
  // `-U0` produces `@@ -3 +3 @@` (omitted count = 1) and zero-count
  // ranges like `@@ -5,0 +6 @@`.
  const std::string fixture = corpus_fixture("git_diff_u0");
  const std::string out = condense_unified_diff(fixture);
  EXPECT_NE(out, fixture) << "-U0 fell back to raw";
  EXPECT_TRUE(rtk::str::contains(out, "[file] main.rs (+2 -1)")) << "got:\n" << out;
}

// --- region parser: the safety net must fire on structural disagreement ---

TEST(diff_cmd, truncated_hunk_falls_back_to_raw) {
  // Reproducer 5 (budget owed at EOF): a stream cut mid-hunk must pass
  // through raw, not render a partial hunk as complete.
  const std::string fixture = corpus_fixture("git_diff_multifile");
  std::vector<std::string_view> head;
  const std::vector<std::string_view> all = rtk::str::split(fixture, '\n');
  for (size_t k = 0; k < 7 && k < all.size(); ++k) head.push_back(all[k]);  // ends inside the first hunk
  const std::string cut = rtk::str::join(head, "\n");
  EXPECT_FALSE(detail::condense_unified_diff_strict(cut).has_value())
      << "truncated hunk did not fall back";
  EXPECT_EQ(condense_unified_diff(cut), cut);
}

TEST(diff_cmd, understated_budget_falls_back_to_raw) {
  // Reproducer 5 (stale count, under-declared): leftover marked lines
  // after the budget closes are content outside any hunk.
  const std::string diff = "--- a/f\n+++ b/f\n@@ -1,1 +1,1 @@\n-old\n+new\n+leftover the budget missed\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(diff).has_value());
  EXPECT_EQ(condense_unified_diff(diff), diff);
}

TEST(diff_cmd, overstated_budget_falls_back_to_raw) {
  // Reproducer 5 (stale count, over-declared): the budget still owes
  // lines when the next file header arrives; the header's `d` fails the
  // body-prefix check.
  const std::string diff =
      "--- a/f\n+++ b/f\n@@ -1,3 +1,3 @@\n-old\n+new\ndiff --git a/g b/g\n--- a/g\n+++ "
      "b/g\n@@ -1 +1 @@\n-x\n+y\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(diff).has_value());
}

TEST(diff_cmd, truncated_prologue_marked_lines_fall_back_to_raw) {
  // A stream whose beginning was cut mid-hunk (a `head`-clipped
  // capture, a pipe that lost its first chunk) puts real hunk-body
  // lines before the first file header. They must force raw
  // passthrough, not be dropped as prologue prose while the intact
  // tail condenses into a complete-looking result.
  const std::string diff =
      "-lost removal\n+lost addition\ndiff --git a/f b/f\n--- a/f\n+++ b/f\n@@ -1 +1 @@\n-x\n+y\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(diff).has_value());
  EXPECT_EQ(condense_unified_diff(diff), diff);
}

TEST(diff_cmd, malformed_hunk_header_falls_back_to_raw) {
  const std::string diff = "--- a/f\n+++ b/f\n@@ garbage @@\n-old\n+new\n";
  EXPECT_FALSE(detail::condense_unified_diff_strict(diff).has_value());
}

TEST(diff_cmd, non_diff_input_passes_through) {
  // `--color` streams, --stat output, plain text: nothing recognizable
  // means raw passthrough, never a silently empty result.
  const std::string ansi = "\x1b[1mbold header\x1b[m\nplain text\n";
  EXPECT_EQ(condense_unified_diff(ansi), ansi);
  const std::string stat = " main.rs | 3 ++-\n 1 file changed, 2 insertions(+), 1 deletion(-)\n";
  EXPECT_EQ(condense_unified_diff(stat), stat);
}

TEST(diff_cmd, empty_zero_zero_hunk_closes_immediately) {
  // Reproducer 6: `@@ -0,0 +0,0 @@` owes nothing; the next line belongs
  // to the following region.
  const std::string diff =
      "--- a/f\n+++ b/f\n@@ -0,0 +0,0 @@\ndiff --git a/g b/g\n--- a/g\n+++ b/g\n@@ -1 +1 @@\n-x\n+y\n";
  const std::string out = condense_unified_diff(diff);
  EXPECT_TRUE(rtk::str::contains(out, "[file] g (+1 -1)")) << "got:\n" << out;
}

// --- token accounting (fidelity filter: content kept, metadata dropped) ---

TEST(diff_cmd, condensed_output_is_never_larger_than_input) {
  // This filter is a fidelity filter: it keeps every content line by
  // design, so its savings come only from dropped metadata and vary
  // widely with how metadata-heavy the diff is; on content-heavy
  // single-file diffs they can fall to single digits. The 20% admission bar in
  // CONTRIBUTING.md is asserted per-fixture on the metadata-heavy
  // streams in the test below; it is not guaranteed by construction
  // on content-heavy input. What must always hold: the output is never
  // larger than the input (the `never_worse` guard's contract,
  // verified here at the filter level).
  for (const auto& [name, fixture] : CORPUS()) {
    const std::string out = condense_unified_diff(fixture);
    EXPECT_LE(count_tokens(out), count_tokens(fixture)) << name << ": output grew";
  }
  for (const auto& [name, fixture] : HUNKLESS_CORPUS()) {
    const std::string out = condense_unified_diff(fixture);
    EXPECT_LE(count_tokens(out), count_tokens(fixture)) << name << ": output grew";
  }
}

TEST(diff_cmd, metadata_heavy_fixtures_clear_the_admission_bar) {
  // Pins the CONTRIBUTING.md 20% admission bar on the metadata-heavy
  // corpus fixtures so the percentages cited above can't rot into
  // fiction. Content-heavy fidelity fixtures (single-file `diff -u`
  // shapes) are deliberately absent: their savings are input-dependent
  // and only the never-larger property above binds them.
  for (const std::string_view name :
       {"git_log_p", "git_diff_multifile", "git_format_patch_single", "git_format_patch_series",
        "git_format_patch_cover", "git_format_patch_sha256"}) {
    std::string fixture;
    for (const auto& [n, f] : CORPUS()) {
      if (n == name) {
        fixture = f;
        break;
      }
    }
    ASSERT_FALSE(fixture.empty()) << "fixture listed in CORPUS";
    const std::string out = condense_unified_diff(fixture);
    const size_t input = count_tokens(fixture), output = count_tokens(out);
    // output <= 80% of input  <=>  savings >= 20%.
    EXPECT_LE(output * 5, input * 4)
        << name << ": savings below the 20% admission bar (" << input << " -> " << output
        << " tokens)";
  }
}

TEST(diff_cmd, test_no_truncation_large_diff) {
  // Verify compute_diff returns all changes without truncation
  std::vector<std::string> a, b;
  for (size_t i = 0; i < 500; ++i) {
    a.push_back(fmt::format("line_{}", i));
    b.push_back(i % 3 == 0 ? fmt::format("CHANGED_{}", i) : fmt::format("line_{}", i));
  }
  const DiffResult result = detail::compute_diff(views(a), views(b));

  EXPECT_GT(result.changes().size(), 100u) << "Expected 100+ changes, got "
                                            << result.changes().size();
  EXPECT_FALSE(result.changes().empty());
}

TEST(diff_cmd, test_format_diff_shows_all_changes) {
  std::vector<std::string> a, b;
  for (size_t i = 0; i < 100; ++i) {
    a.push_back(fmt::format("old_line_{}", i));
    b.push_back(fmt::format("new_line_{}", i));
  }
  const DiffResult diff = detail::compute_diff(views(a), views(b));
  const std::string output = detail::format_diff_changes(diff);

  EXPECT_TRUE(rtk::str::contains(output, "old_line_0")) << "should contain first change";
  EXPECT_TRUE(rtk::str::contains(output, "new_line_99")) << "should contain last change";
}

TEST(diff_cmd, test_long_lines_not_truncated) {
  const std::string long_line = rtk::str::repeat("x", 500);
  std::vector<std::string> a_v{long_line};
  std::vector<std::string> b_v{"short"};
  const DiffResult result = detail::compute_diff(views(a_v), views(b_v));
  const std::vector<DiffChange> changes = result.changes();
  ASSERT_FALSE(changes.empty());
  const auto& v = changes[0].value();
  size_t len = 0;
  if (const auto* r = std::get_if<DiffChange::Removed>(&v)) {
    len = r->text.size();
  } else if (const auto* a = std::get_if<DiffChange::Added>(&v)) {
    len = a->text.size();
  } else {
    len = std::get<DiffChange::Modified>(v).old.size();
  }
  EXPECT_EQ(len, 500u) << "Line was truncated!";
}


TEST(diff_cmd, test_render_crossed_pairing_carries_file2_line_numbers) {
  // Two similar lines swapped and both edited pair crosswise. Listed in
  // file1 order with one number each, they read as two in-place edits
  // and put `timeout = 60` on line 2 of file2, where `retries = 5` is.
  const std::string content1 = "server:\ntimeout = 30\nretries = 3\nhost = \"x\"\n";
  const std::string content2 = "server:\nretries = 5\ntimeout = 60\nhost = \"x\"\n";
  EXPECT_EQ(changes_of(content1, content2).modified, 2u) << "both pair";
  // Asserted through the render, not `format_diff_changes`: the legend
  // that has to describe `~ N→M` is composed a level up, and a test that
  // stops below it lets the two disagree.
  auto [out, code] = render_file_diff("a.txt", "b.txt", content1, content2);
  EXPECT_EQ(out,
            "   (~ N→M spans both files)\n"
            "~   2→3 timeout = 30 → timeout = 60\n"
            "~   3→2 retries = 3 → retries = 5\n");

  // A shift alone is inferable from order, so a rewrite after an
  // insertion keeps the single file1 number — and the legend keeps the
  // single-frame `~` wording that goes with it.
  auto [shifted, code2] = render_file_diff("a.txt", "b.txt", "a\nb\nlet x = 1;\n",
                                          "NEW\na\nb\nlet x = 2;\n");
  EXPECT_EQ(shifted, "   (~ = file 1; + = file 2)\n+   1 NEW\n~   3 let x = 1; → let x = 2;\n");
}

TEST(diff_cmd, test_render_frame_legend_names_the_crossed_shape) {
  // A crossed `~` carries file1→file2, so a legend calling `~` file 1 is
  // false about the line the reader is looking at, and gating the note on
  // a `+` being present dropped it entirely from a deletions-plus-
  // crossing render — two frames, unannounced.
  auto [deletions, c1] = render_file_diff(
      "a.txt", "b.txt",
      "a\nkey_1 = 1\nkey_2 = 2\nkey_3 = 3\ntimeout = 30\nretries = 3\nz\n",
      "a\nretries = 5\ntimeout = 60\nz\n");
  EXPECT_TRUE(rtk::str::contains(deletions, "   (- = file 1; ~ N→M spans both files)\n"))
      << "a crossing owes the note with no `+` on screen, got:\n" << deletions;
  EXPECT_FALSE(rtk::str::contains(deletions, "~ = file 1"))
      << "no plain `~` on screen to describe, got:\n" << deletions;

  auto [insertions, c2] = render_file_diff("a.txt", "b.txt", "a\ntimeout = 30\nretries = 3\nz\n",
                                          "a\nINS1\nINS2\nretries = 5\ntimeout = 60\nz\n");
  EXPECT_TRUE(rtk::str::contains(insertions, "   (+ = file 2; ~ N→M spans both files)\n"))
      << "got:\n" << insertions;
}

TEST(diff_cmd, test_render_frame_legend_separates_the_two_modified_shapes) {
  // One listing can carry `~ N→M` beside a plain `~ N`, with nothing in
  // the markers telling them apart. The legend names both forms so a
  // reader — or anything anchoring on `^~\s*(\d+)\s` — is told the
  // shape changes partway down.
  auto [out, code] = render_file_diff(
      "a.txt", "b.txt", "head\ntimeout = 30\nretries = 3\nmid\nvalue = alpha\ntail\n",
      "head\nretries = 5\ntimeout = 60\nmid\nvalue = beta\ntail\n");
  EXPECT_TRUE(rtk::str::contains(out, "   (~ = file 1; ~ N→M spans both files)\n"))
      << "both `~` shapes are on screen, got:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "~   2→3 ")) << "got:\n" << out;
  EXPECT_TRUE(rtk::str::contains(out, "~   5 ")) << "got:\n" << out;
}

/// Rebuild file2 from a condensed listing the way a reader would: `+` and
/// `~ N→M` lines sit at their stated file2 line, and everything else —
/// kept file1 lines and single-numbered `~` rewrites — fills the remaining
/// slots in file1 order. Also checks every stated line number against the
/// text it claims.
void replay_condensed(std::string_view listing, const std::vector<std::string>& a,
                     const std::vector<std::string>& b, std::vector<std::string>& out) {
  std::vector<bool> removed(a.size(), false);
  std::vector<std::optional<std::string>> rewritten(a.size());
  std::vector<std::optional<std::string>> fixed(b.size());

  for (const std::string_view line : rtk::str::lines(listing)) {
    if (line.empty()) {
      ADD_FAILURE() << "empty listing line";
      return;
    }
    const std::string_view marker = line.substr(0, 1);
    const std::string_view rest = rtk::str::trim_start(line.substr(1));
    const std::optional<std::pair<std::string_view, std::string_view>> split =
        rtk::str::split_once(rest, ' ');
    const std::string_view numbers = split ? split->first : rest;
    const std::string_view text = split ? split->second : std::string_view("");
    if (marker == "+") {
      const size_t l2 = rtk::str::parse<size_t>(numbers).value();
      if (l2 == 0 || l2 > b.size() || b[l2 - 1] != text) {
        ADD_FAILURE() << "+ names file2 at " << l2;
        return;
      }
      if (fixed[l2 - 1].has_value()) {
        ADD_FAILURE() << "slot " << l2 << " claimed twice";
        return;
      }
      fixed[l2 - 1] = std::string(text);
    } else if (marker == "-") {
      const size_t l1 = rtk::str::parse<size_t>(numbers).value();
      if (l1 == 0 || l1 > a.size() || a[l1 - 1] != text) {
        ADD_FAILURE() << "- names file1 at " << l1;
        return;
      }
      removed[l1 - 1] = true;
    } else if (marker == "~") {
      const std::optional<std::pair<std::string_view, std::string_view>> arrow =
          rtk::str::split_once(text, " → ");
      if (!arrow.has_value()) {
        ADD_FAILURE() << "no arrow in " << line;
        return;
      }
      const std::string_view old_text = arrow->first;
      const std::string_view new_text = arrow->second;
      if (std::optional<std::pair<std::string_view, std::string_view>> lr =
              rtk::str::split_once(numbers, "→")) {
        const size_t l1 = rtk::str::parse<size_t>(lr->first).value();
        const size_t l2 = rtk::str::parse<size_t>(lr->second).value();
        ASSERT_EQ(a[l1 - 1], old_text) << "~ names file1 at " << l1;
        ASSERT_EQ(b[l2 - 1], new_text) << "~ names file2 at " << l2;
        removed[l1 - 1] = true;
        if (fixed[l2 - 1].has_value()) {
        ADD_FAILURE() << "slot " << l2 << " claimed twice";
        return;
      }
        fixed[l2 - 1] = std::string(new_text);
      } else {
        const size_t l1 = rtk::str::parse<size_t>(numbers).value();
        if (l1 == 0 || l1 > a.size() || a[l1 - 1] != old_text) {
          ADD_FAILURE() << "~ names file1 at " << l1;
          return;
        }
        rewritten[l1 - 1] = std::string(new_text);
      }
    } else {
      ADD_FAILURE() << "unexpected marker " << marker << " in " << line;
      return;
    }
  }

  std::vector<std::string> stream;
  for (size_t i = 0; i < a.size(); ++i) {
    if (removed[i]) continue;
    stream.push_back(rewritten[i].has_value() ? *rewritten[i] : a[i]);
  }
  out.clear();
  size_t next = 0;
  for (size_t j = 0; j < b.size(); ++j) {
    if (fixed[j]) {
      out.push_back(*fixed[j]);
    } else {
      if (next >= stream.size()) {
        ADD_FAILURE() << "listing shorter than file2";
        return;
      }
      out.push_back(stream[next++]);
    }
  }
  EXPECT_EQ(next, stream.size()) << "listing longer than file2";
}

TEST(diff_cmd, test_condensed_listing_reconstructs_the_second_file) {
  // The pairing is by similarity and may cross; the render has to carry
  // enough numbers that a reader rebuilding file2 gets file2. A
  // small alphabet of similar lines makes crossings frequent, which a
  // realistic corpus does not.
  uint64_t seed = 0xc0ffee00ULL;
  size_t crossed = 0;
  for (int iter = 0; iter < 3000; ++iter) {
    const size_t n = static_cast<size_t>(lcg(seed) % 12);
    const size_t m = static_cast<size_t>(lcg(seed) % 12);
    const auto make_lines = [&seed](size_t k) {
      std::vector<std::string> out;
      for (size_t i = 0; i < k; ++i) {
        out.push_back(fmt::format("key{} = {}", lcg(seed) % 3, lcg(seed) % 5));
      }
      return out;
    };
    const std::vector<std::string> a_lines = make_lines(n);
    const std::vector<std::string> b_lines = make_lines(m);

    const DiffResult diff = detail::compute_diff(views(a_lines), views(b_lines));
    ASSERT_FALSE(diff.unaligned.has_value());
    for (const Hunk& h : diff.hunks) {
      if (h.pairs_cross()) crossed += 1;
    }
    const std::string listing = detail::format_diff_changes(diff);
    std::vector<std::string> rebuilt;
    replay_condensed(listing, a_lines, b_lines, rebuilt);
    EXPECT_EQ(rebuilt, b_lines) << "listing misstates file2:\n" << listing
                                << "\nfile1: " << debug_of(a_lines)
                                << "\nfile2: " << debug_of(b_lines);
  }
  EXPECT_GT(crossed, 100u) << "the generator must exercise crossings, saw " << crossed;
}

TEST(diff_cmd, test_render_byte_refusal_names_the_size_not_a_count) {
  // Within the count cap, over the byte cap. "1 lines ... too many to
  // list" reads as a bug; the refusal has to state the cap it hit.
  const std::string big1 = rtk::str::repeat("x", 1100000);
  const std::string big2 = rtk::str::repeat("y", 1100000);
  const std::string content1 = fmt::format("head\n{}\ntail\n", big1);
  const std::string content2 = fmt::format("head\n{}\ntail\n", big2);
  auto [out, code] = render_file_diff("a.txt", "b.txt", content1, content2);
  EXPECT_EQ(code, 1);
  // "1 line changed in a.txt", not "only in a.txt: 1 line": the counts
  // are pre-pairing, and these two lines are 99.99991% identical.
  EXPECT_EQ(out,
            "1 line changed in a.txt, 1 line changed in b.txt; 2.2MB of text, too large to list, use "
            "`rtk bypass diff` for the full text\n");

  // The one-sided path reaches the same budget through `DifferingLines`.
  const std::string appended = fmt::format("{}\n", rtk::str::repeat("z", 3000000));
  auto [out2, code2] = render_file_diff("a.txt", "b.txt", "", appended);
  EXPECT_EQ(code2, 1);
  EXPECT_EQ(out2,
            "1 line differs, 3.0MB of text, too large to list; use `rtk bypass diff` for the full "
            "text\n");
}

}  // namespace rtk::cmds::git::diff_cmd
