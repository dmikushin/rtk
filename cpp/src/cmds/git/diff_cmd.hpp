// Compares two files and shows only the changed lines.
//
// Translation of src/cmds/git/diff_cmd.rs. `run` and `run_stdin` are the public
// entry points; everything else is private in Rust (reached by the file's own
// test module through `use super::*`) and lives in `namespace detail` here.
#pragma once

#include "compat/path.hpp"
#include "compat/regex.hpp"
#include "compat/result.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::cmds::git::diff_cmd {

/// Ultra-condensed diff - only changed lines, no context.
/// Returns the diff-convention exit code: 0 if identical, 1 if files differ,
/// 2 if an operand cannot be read.
rtk::Result<int32_t> run(const rtk::Path& file1, const rtk::Path& file2, uint8_t verbose);

/// Run diff from stdin (piped command output)
rtk::Result<rtk::Unit> run_stdin(uint8_t _verbose);

namespace detail {

/// `IDENTICAL_FILES_MESSAGE` — the verdict line for a byte-identical pair.
inline constexpr std::string_view IDENTICAL_FILES_MESSAGE = "[ok] Files are identical\n";

/// POSIX diff's "trouble" exit code: an operand could not be read at all
/// (missing, permission denied, is-a-directory). Distinct from 1, which says
/// the two files differ — the distinction a caller's `if diff a b` relies on.
inline constexpr int32_t DIFF_EXIT_TROUBLE = 2;


// `MBOX_DIFFSTAT_RE` and `MARKED_PROSE_RE` are private in Rust and reached by
// nothing outside this module, so they are function-local statics in diff_cmd.cpp.

/// One listed line of the condensed render, as a view into a hunk.
///
/// Every line is numbered in the file it comes from: `Removed` and `Modified`
/// in file1, `Added` in file2. The render's legend says so whenever the output
/// mixes the two frames.
// #[derive(Debug)]
/// `enum DiffChange<'a>` — an enum with data: the structs named after its
/// variants, held in a `std::variant` so the variants keep their Rust spelling.
/// `Debug` is printed only by the test module's `panic!(.. {:?} ..)`.
class DiffChange {
 public:
  /// A line only in file2.
  struct Added {
    size_t line2 = 0;
    std::string_view text;
  };

  /// A line only in file1.
  struct Removed {
    size_t line1 = 0;
    std::string_view text;
  };

  /// A line rewritten, similar enough to show as a single `~` line. `line1`
  /// is where `old` sits in file1 and `line2` where `new` sits in file2; the
  /// render prints `line2` only when the hunk's pairing crosses, since a
  /// shift alone is inferable from order and a crossing is not.
  struct Modified {
    size_t line1 = 0;
    size_t line2 = 0;
    std::string_view old;
    std::string_view new_;  // Rust: new (a C++ keyword)
  };

  DiffChange(Added v) : v_(v) {}             // NOLINT: DiffChange::Added
  DiffChange(Removed v) : v_(v) {}           // NOLINT: DiffChange::Removed
  DiffChange(Modified v) : v_(v) {}          // NOLINT: DiffChange::Modified

  /// The variant, for the `match` at the call sites.
  const std::variant<Added, Removed, Modified>& value() const { return v_; }

 private:
  std::variant<Added, Removed, Modified> v_;
};

/// One maximal run of differing lines.
///
/// `old` is a contiguous range of file1 starting at `start1`, `new` a
/// contiguous range of file2 starting at `start2`; one side may be empty but
/// not both. When a side is empty its start is the line the other side's run
/// would sit before, so `start - 1` is the anchor classic `diff` prints for an
/// append or a delete.
///
/// The lines on either side of a hunk are matched, which is what makes it the
/// unit both renderers group by. Classic `diff` prints one hunk per region,
/// and its format has no way to express which old line became which new line,
/// so rendering a pairing there asserted something the format cannot carry.
/// Only the condensed render reads `pairs`, and the hunk's bounds do not move
/// whichever pairing it chooses.
struct Hunk {
  size_t start1 = 0;
  size_t start2 = 0;
  std::vector<std::string> old;
  std::vector<std::string> new_;  // Rust: new (a C++ keyword)
  /// `(old index, new index)` for the lines that read as one rewritten line:
  /// similar enough to show as a single `~`. Sorted by old index. Every
  /// unpaired line lists as a `-` or a `+`.
  ///
  /// Not necessarily monotonic in the new index: the pairing is by
  /// similarity, so two similar lines swapped and both edited pair crosswise.
  /// See `pairs_cross`.
  std::vector<std::pair<size_t, size_t>> pairs;

  static Hunk at(size_t start1, size_t start2);

  /// Whether some pair's new line sits above another pair's while its old
  /// line sits below.
  ///
  /// The condensed render lists `~` lines in file1 order. When the pairs are
  /// monotonic, that is also file2 order, and a reader rebuilding file2 puts
  /// each new text where the old one was. When they cross, that rebuild puts
  /// the new texts in the wrong file2 order: swapping `timeout` and `retries`
  /// while editing both rendered as two in-place edits, and the file they
  /// described did not exist. Such a hunk renders each `~` with its file2
  /// line too, which is the only case where order does not already say it.
  bool pairs_cross() const;

  /// The condensed listing of this hunk: `~` and `-` lines in file1 order,
  /// then the unpaired `+` lines in file2 order.
  std::vector<DiffChange> changes() const;
};

/// Why a pair produced no change list.
// #[derive(Debug, PartialEq, Eq)]
/// `enum Unaligned` — an enum with data, as a `std::variant` of the structs
/// named after its variants. `Debug` is printed only by the test module's
/// `panic!`/`assert!` messages; `PartialEq` is the defaulted `operator==`,
/// which `std::variant`'s own `==` needs on each nested struct.
class Unaligned {
 public:
  /// Which half of the listing budget a refusal hit.
  ///
  /// The render has to name it: a refusal on bytes reaches the same message as a
  /// refusal on count, and "1 lines ... too many to list" for two 3MB single-line
  /// files reads as a bug rather than a budget. The count cap wins when both are
  /// exceeded, since the count is what the reader would have to scan.
  // #[derive(Debug, PartialEq, Eq)]
  class ListingCap {
   public:
    /// More differing positions than `POSITIONAL_CHANGE_CAP`.
    struct Count {
      bool operator==(const Count&) const = default;
    };

    /// Within the count cap, but the listed text would hold this many bytes,
    /// over `POSITIONAL_BYTE_CAP`.
    struct Bytes {
      size_t bytes = 0;
      bool operator==(const Bytes&) const = default;
    };

    ListingCap(Count v) : v_(v) {}   // NOLINT: ListingCap::Count
    ListingCap(Bytes v) : v_(v) {}   // NOLINT: ListingCap::Bytes

    const std::variant<Count, Bytes>& value() const { return v_; }
    bool operator==(const ListingCap&) const = default;

   private:
    std::variant<Count, Bytes> v_;
  };

  /// The differing lines could be counted exactly — one side is empty, or the
  /// lengths are equal — and there are too many of them, or they hold too
  /// much text, to be worth listing.
  struct DifferingLines {
    size_t count = 0;
    ListingCap over{ListingCap::Count{}};
    bool operator==(const DifferingLines&) const = default;
  };

  /// Unequal lengths past the trace budget. Nothing was counted, so the only
  /// figures stated are a floor and where the differences are.
  ///
  /// `differing_floor` comes from the round the aligner gave up at: every
  /// shorter script failed, so at least that many lines differ. `first` is the
  /// first differing line in both files, `last1` and `last2` the last in each.
  ///
  /// Line bounds, not a magnitude: the region between the first and last
  /// difference is unrelated to how much changed inside it, so a number
  /// shaped like a count would swing by orders of magnitude on the same
  /// amount of change.
  struct RegionBounds {
    size_t differing_floor = 0;
    size_t first = 0;
    size_t last1 = 0;
    size_t last2 = 0;
    bool operator==(const RegionBounds&) const = default;
  };

  /// The pair aligned, but the change list it implies is too long or too
  /// large to build. Both sides are stated because the script knows them
  /// exactly and a single figure would not: `removed` lines of file1 have no
  /// counterpart in file2, and `added` lines of file2 none in file1.
  ///
  /// Not the number of listed lines: the runs have not been paired yet, and a
  /// pairing turns two script steps into one `~`. `removed + added` bounds
  /// that count from above, which is what the budget needs.
  struct EditScript {
    size_t removed = 0;
    size_t added = 0;
    ListingCap over{ListingCap::Count{}};
    bool operator==(const EditScript&) const = default;
  };

  Unaligned(DifferingLines v) : v_(std::move(v)) {}  // NOLINT: Unaligned::DifferingLines
  Unaligned(RegionBounds v) : v_(v) {}               // NOLINT: Unaligned::RegionBounds
  Unaligned(EditScript v) : v_(std::move(v)) {}      // NOLINT: Unaligned::EditScript

  const std::variant<DifferingLines, RegionBounds, EditScript>& value() const { return v_; }
  bool operator==(const Unaligned&) const = default;

 private:
  std::variant<DifferingLines, RegionBounds, EditScript> v_;
};

/// `ListingCap` is named `Unaligned::ListingCap` in Rust too (it is a sibling
/// `enum`, referenced as `ListingCap`); this alias keeps the Rust spelling at
/// the call sites.
using ListingCap = Unaligned::ListingCap;

struct DiffResult {
  size_t added = 0;
  size_t removed = 0;
  size_t modified = 0;
  std::vector<Hunk> hunks;
  /// Set when no change list was produced, either because the pair could not
  /// be aligned or because the list would be too large to be worth building.
  /// `hunks` is empty by design and the counts are zero because none were
  /// computed.
  std::optional<Unaligned> unaligned;
  /// Set when the changes were paired by line position rather than aligned,
  /// which happens past `MAX_TRACE_CELLS` on equal-length inputs.
  bool positional = false;

  /// The condensed listing across every hunk, in file order. The render
  /// walks the hunks itself, since a crossed pairing is a hunk property.
  /// `#[cfg(test)] fn changes(&self)` in Rust: the test module calls it.
  // test-visible: private in Rust
  std::vector<DiffChange> changes() const;

  /// How many of `modified` render as `~ N→M` rather than as a single
  /// file1 number, i.e. sit in a hunk whose pairing crosses.
  size_t crossed_modified() const;

  /// Counts derived from the hunks: a pair is one rewritten line, and every
  /// unpaired line on either side is one removal or one addition.
  static DiffResult from_hunks(std::vector<Hunk> hunks, bool positional);
};

/// What comparing the two files established, before anything is rendered.
///
/// The discriminator matters more than it looks. An empty change list is not a
/// synonym for "identical": it is also what a difference `str::lines()` cannot
/// see produces, and what every refusal to build an over-budget listing
/// produces. Routing any of those through the identical branch reports two
/// different files as the same and exits 0, which is the bug this module exists
/// to close.
/// `enum FileComparison` — an enum with data, as a `std::variant` of the
/// structs named after its variants.
class FileComparison {
 public:
  /// Byte-identical.
  struct Identical {
    bool operator==(const Identical&) const = default;
  };

  /// The bytes differ but `lines()` does not. Carries the description of the
  /// cause, since only the file contents can supply it.
  struct InvisibleDifference {
    std::string cause;
  };

  /// A line-level comparison ran. Either it produced a change list, or it
  /// refused to build one and said why in `DiffResult::unaligned`.
  struct Lines {
    DiffResult diff;
  };

  FileComparison(Identical v) : v_(v) {}                           // NOLINT: FileComparison::Identical
  FileComparison(InvisibleDifference v) : v_(std::move(v)) {}      // NOLINT
  FileComparison(Lines v) : v_(std::move(v)) {}                    // NOLINT: FileComparison::Lines

  const std::variant<Identical, InvisibleDifference, Lines>& value() const { return v_; }

 private:
  std::variant<Identical, InvisibleDifference, Lines> v_;
};

/// One edit-script step, in the trimmed middle's coordinates. Line numbers are
/// not stored: `ops_to_hunks` walks the script with a cursor in each file, and
/// every step advances one or both, so each hunk's position falls out of the
/// walk.
///
/// `Keep` is a run of matched lines, which is what separates one hunk from the
/// next: a deletion at line 1 and an insertion at line 41 must not fold into a
/// change neither file contains. It carries a count rather than one entry per
/// line because it holds no data, and one entry per unchanged line made the
/// script scale with the file rather than with the change — 45MB of `Keep` for
/// a million-line pair with 700 rewrites.
/// `enum Op` — an enum with data, as a `std::variant` of the structs named
/// after its variants.
class Op {
 public:
  struct Del {
    std::string text;
  };
  struct Ins {
    std::string text;
  };
  struct Keep {
    size_t run = 0;
  };

  Op(Del v) : v_(std::move(v)) {}    // NOLINT: Op::Del
  Op(Ins v) : v_(std::move(v)) {}    // NOLINT: Op::Ins
  Op(Keep v) : v_(v) {}              // NOLINT: Op::Keep

  const std::variant<Del, Ins, Keep>& value() const { return v_; }

 private:
  std::variant<Del, Ins, Keep> v_;
};

/// What an alignment produced.
/// `enum Aligned` — an enum with data, as a `std::variant` of the structs named
/// after its variants.
class Aligned {
 public:
  /// The edit script, in forward order.
  struct Script {
    std::vector<Op> ops;
  };

  /// The pair aligned, but the script has more steps than the listing budget
  /// admits. Both counts are exact without building it: the script has `d`
  /// steps and deletions minus insertions is the length difference.
  struct TooManySteps {
    size_t removed = 0;
    size_t added = 0;
  };

  Aligned(Script v) : v_(std::move(v)) {}            // NOLINT: Aligned::Script
  Aligned(TooManySteps v) : v_(v) {}                 // NOLINT: Aligned::TooManySteps

  const std::variant<Script, TooManySteps>& value() const { return v_; }

 private:
  std::variant<Script, TooManySteps> v_;
};

/// `Result<Aligned, usize>` (Rust): alternative 0 is `Ok(Aligned)`,
/// alternative 1 is `Err(d)` — the round the trace gave up at.
using MyersOps = std::variant<Aligned, size_t>;

/// Cap on the aligner's trace, counted in `i32` cells.
///
/// The trace is the only part of the alignment that grows: round `d` records
/// the furthest-reaching `x` on the diagonals that could still be on an optimal
/// path, and the backtrack walks those records. It is one flat vector, and
/// each round's record is its snapshot plus `TRACE_ROUND_OVERHEAD` cells of
/// bookkeeping, so the count here is the allocation: 1,000,000 cells is 4MB,
/// whatever shape the pair has.
///
/// Counting cells rather than the edit distance is what lets a lopsided pair
/// through. A one-line file against a five-thousand-line one needs `d = 4999`,
/// but at most one deletion is possible, so each round's window is a few
/// diagonals wide and the whole trace is ~25,000 cells. An edit-distance cap
/// refused that pair and reported an alignment it could have produced in one
/// pass as too different to align.
///
/// A pair whose lengths are close gets the full window, which is where the
/// budget is spent: each round costs `d + 4` cells, so the trace is quadratic
/// in the amount of change and 1,000,000 cells stop the search at `d = 1410`.
/// That is ~705 scattered rewritten lines, the worst case for the window;
/// contiguous change narrows it and reaches further. Past the budget equal
/// lengths fall back to a positional comparison, which cannot run out of it,
/// and unequal ones report bounds.
///
/// ~705 changed lines is the number this constant is really choosing, and it is
/// chosen against `POSITIONAL_CHANGE_CAP` rather than in isolation: an aligner
/// that refuses an order of magnitude below what the listing path prints is a
/// cliff, not a budget. A rewritten line is one listed line and an unpaired
/// one is two, so the aligner tops out within a factor of ~3 of the 5,000-line
/// listing cap. Storing only the diagonals the backtrack reads — every other
/// slot, since a round computes one parity and the backtrack reads the other —
/// is what buys half of that reach at no cost in memory.
///
/// The remaining headroom is bounded by RTK's own budgets rather than by the
/// algorithm. 4MB of trace against the 5MB in CLAUDE.md, and the search that
/// fills it costs ~7ms of user time against the 10ms there. Both are spent
/// only by a pair that actually changed that much; a typical diff never
/// allocates a second round. Doubling the constant doubles both and buys 1.41x
/// the reach.
///
/// The cap is on the amount of change, never on the size of the files or on how
/// far apart the edits sit: two lines changed 2000 lines apart cost `d = 4`,
/// whatever the file's length.
inline constexpr size_t MAX_TRACE_CELLS = 1'000'000;

/// Cells each round adds to the trace besides its snapshot: the first diagonal
/// the snapshot covers, and the snapshot's length so the backtrack can walk
/// records from the end. Stored inline, so a round costs exactly what the
/// budget charges it — a separate `Vec` per round cost 24 bytes of header plus
/// an allocation each, and on a lopsided pair with a three-diagonal window that
/// was 5.8x the cells being counted.
inline constexpr size_t TRACE_ROUND_OVERHEAD = 2;

/// Cap on the differing positions either listing path will name.
///
/// Not a cap on rendered lines: a position whose two texts are too dissimilar
/// to read as one `~` prints a `-` and a `+`, so 5,000 positions can render as
/// up to 10,000 lines. `POSITIONAL_BYTE_CAP` is what bounds the memory; this
/// one bounds how much a reader is asked to scan. Past it the pair is not a
/// diff anyone reads line by line, and the exact count says more than the list
/// would.
inline constexpr size_t POSITIONAL_CHANGE_CAP = 5'000;

/// Cap on the bytes those positions may hold.
///
/// A count says nothing about line length, and each listed line is cloned into
/// an `Op` and again into the render. Five thousand ten-thousand-character
/// lines are inside the count cap and cost hundreds of megabytes, so the byte
/// budget is what actually bounds the listing.
inline constexpr size_t POSITIONAL_BYTE_CAP = 2'000'000;

/// Jaccard similarity of two lines' character sets above which they read as
/// one line rewritten rather than one removed and one added.
inline constexpr double REWRITE_SIMILARITY = 0.5;

/// Largest `old x new` a hunk may have and still be paired by similarity.
///
/// Above it the pairing is positional. An ordinary hunk is a line or two a
/// side, so the bound is not reached by the diffs this render is for; it exists
/// to keep a wholly rewritten block from scoring every line against every
/// other, where position is as good a guess as any.
inline constexpr size_t PAIRING_CELL_CAP = 256;

/// Listed lines from which the render opens with the counts line.
///
/// The condensed body beats classic `diff` by a few bytes per isolated edit,
/// so a 37-byte summary erases that margin on any diff of a dozen changes or
/// fewer — the size an agent produces all day. A screenful is where a reader
/// stops counting markers and a summary starts saving a scan, and there the
/// line is a small fraction of the listing.
inline constexpr size_t COUNTS_MIN_LISTED_LINES = 20;

FileComparison compare_files(std::string_view content1, std::string_view content2);

/// What `diff` itself would have printed, or the empty string when there is no
/// such output to compare against.
///
/// A classic diff exists exactly when a change list was built. Identical files
/// make `diff` print nothing, an invisible difference has no lines to list, and
/// a refused listing has no changes to format — for those three the baseline
/// and the guard both fall back to the dump of both files.
std::string classic_fallback(const FileComparison& comparison);

/// Baseline the savings are measured against: what `diff` itself would have
/// printed, so the recorded ratio compares like with like and can never go
/// negative -- the guard already caps the shown output at the fallback.
std::string_view tracking_baseline(std::string_view fallback, std::string_view both_files,
                                   std::string_view shown);

std::string_view select_file_diff_output(const FileComparison& comparison,
                                         std::string_view fallback, std::string_view both_files,
                                         std::string_view rendered);

/// Renders the condensed file comparison and returns it with the
/// diff-convention exit code (0 = identical, 1 = differences found).
std::pair<std::string, int32_t> render_diff(const rtk::Path& file1, const rtk::Path& file2,
                                            const FileComparison& comparison);

std::string count_lines(size_t n);

/// Only reached past `POSITIONAL_BYTE_CAP`, so one decimal of megabytes is
/// never rounding a small figure to zero.
std::string format_megabytes(size_t bytes);

/// The note explaining which file each marker is numbered in, or `None` when
/// the output has only one frame and needs no note.
///
/// Most lines are numbered in the file they come from: `-` and a single-number
/// `~` in file1, `+` in file2. A crossed hunk's `~ N→M` is the exception — it
/// carries both — so it is a two-frame marker by itself and is named as its
/// own clause. Naming it separately also keeps the two `~` shapes apart when
/// both are on screen, which nothing else in the listing does.
///
/// The note is owed whenever the output mixes frames: a `+` beside a `-` or a
/// single-numbered `~`, or any crossed `~` at all. Keying the second half on
/// `added` alone left a deletions-plus-crossing render bare, mixing two frames
/// unannounced. Output drawn from one file only (`+` alone, `-` alone, plain
/// `~` alone) has one frame.
///
/// It names the markers actually on screen rather than a fixed `-` and `+`.
/// The note exists solely to stop a line-number misread, so one that describes
/// output the reader is not looking at — announcing a `-` frame with no lines
/// in it while saying nothing about the `~` lines that are there — is worse
/// than none.
///
/// It names the files by argument position rather than by path. The caller
/// typed both paths, and with them in it the note was the most expensive line
/// on the screen: two fixture paths cost more than the change list saved
/// against `diff`, which is the same reason the render has no header.
///
/// The positional fallback numbers both halves of a pair from the same
/// position, so there is one frame there and the note would misdescribe it as
/// two.
std::optional<std::string> frame_legend(const DiffResult& diff);

/// 1-based numbers of the lines that `content` terminates with CRLF.
///
/// Positions, not a count: two files can hold the same number of CRLF
/// terminators at different lines, and a count alone cannot tell them apart.
std::vector<size_t> crlf_line_numbers(std::string_view content);

/// Describe a difference that a line-based diff cannot see.
///
/// Reached only when the bytes differ but `lines()` yields identical vectors,
/// which narrows the cause to the two things `lines()` normalizes: a `\r`
/// before the newline, and the presence of the final newline. Rendering the
/// usual `~ 12 foo → foo` change list here would show two visually identical
/// strings, so state the cause instead.
///
/// Returns the cause alone; the caller supplies the `file1 -> file2` header.
std::string describe_invisible_difference(std::string_view content1, std::string_view content2);

/// Filter a piped stream. `None` means the caller emits its input bytes
/// exactly: non-UTF-8 input takes that path, so content that is not valid
/// UTF-8 survives byte for byte.
std::optional<std::string> condense_stdin(std::string_view bytes);

std::string format_diff_changes(const DiffResult& diff);

/// What `diff` itself prints for the same comparison: one `NcM`, `NaM` or
/// `NdM` hunk per changed region, all `<` lines, then `---`, then all `>`
/// lines.
///
/// Grouped by region rather than by the pairing the condensed render chose.
/// Classic format cannot express a pairing, so splitting a region into an
/// `NcM` plus a trailing `NaM` asserted one implicitly, and that assertion is
/// not always supportable. The region bounds alone determine this output,
/// which is also what makes it the right `never_worse` baseline: an inflated
/// fallback is an easier bar for the condensed render to clear.
///
/// Every hunk header names a position in each file, and after an insertion the
/// two files' numbering no longer agrees, so each hunk carries both. Deriving
/// one frame from the other silently mislabels every hunk past the first shift.
std::string format_classic_diff(const DiffResult& diff);

std::string format_line_range(size_t start, size_t end);

/// Diff two line sequences.
///
/// The original implementation compared **positionally** (`lines1[i]` vs
/// `lines2[i]` for i in 0..max_len), so a single inserted line desynchronized
/// every line after it: each subsequent pair compared unrelated lines, the whole
/// tail rendered as changed, and the output grew large enough that the
/// `never_worse` guard discarded it and dumped both files concatenated instead
/// of showing one insertion.
DiffResult compute_diff(const std::vector<std::string_view>& lines1,
                        const std::vector<std::string_view>& lines2);

/// A result carrying no change list, only the reason there is none. The counts
/// are zero because none were computed, not because nothing changed.
DiffResult unaligned(Unaligned reason);

/// Which cap a change list naming `count` differing positions and holding
/// `bytes` bytes of text exceeds, or `None` when it is worth building.
std::optional<ListingCap> over_listing_budget(size_t count, size_t bytes);

/// Refuse an aligned edit script whose change list would hold too many bytes,
/// stating the two counts the script knows exactly instead.
///
/// The third listing path, and the one the band made reachable. While the cap
/// was on the edit distance, a large script meant the aligner had already given
/// up; a banded window keeps the trace cheap while `d` grows, so a one-line file
/// against a 60,000-line one now aligns and would build 59,999 changes — 11x
/// `POSITIONAL_CHANGE_CAP` — from an input the empty-file case refuses at the
/// same size for free.
///
/// The count half of the budget is spent before the script exists: `myers_ops`
/// knows the edit distance the moment it reaches the end, and refuses there
/// rather than materialising a script it is about to throw away. What is left
/// here is the byte half, which genuinely needs the text. `ops` is already
/// built, so this is a pass over what is in hand, and the bytes are exact: each
/// step's text is moved into a hunk and cloned once more into the render.
std::optional<DiffResult> script_too_large(const std::vector<Op>& ops);

/// The single hunk for a pair where one side is empty: every line of the other
/// side, in order. `offset` maps middle-relative indices back to file line
/// numbers after prefix trimming, and is also where the empty side's run would
/// sit — the empty middle consumes nothing, so the whole run follows the
/// trimmed prefix in both files.
Hunk one_sided_hunk(const std::vector<std::string_view>& a,
                    const std::vector<std::string_view>& b, size_t offset);

/// Pair line `i` of each side, grouping runs of differing positions into hunks.
/// Only valid when the two sides are the same length, which is what makes every
/// pair a rewrite in place rather than a shift.
DiffResult positional_hunks(const std::vector<std::string_view>& a,
                            const std::vector<std::string_view>& b, size_t offset);

/// Myers' greedy edit script: `O((n + m) * d)` in the edit distance `d`, so the
/// cost tracks how much changed rather than how large the files are.
///
/// `Err(d)` when the trace would exceed `MAX_TRACE_CELLS`, carrying the round
/// it gave up at: rounds below it all failed, so the edit distance is at least
/// `d`.
///
/// Cost grows with `d`, but each round still scans the band and runs snakes
/// across the input, so wall time grows with the file length at a fixed `d`.
/// The bound this function keeps is on the trace, not on the total work.
MyersOps myers_ops(const std::vector<std::string_view>& a, const std::vector<std::string_view>& b);

/// Walk the trace back from `(n, m)` to the origin, emitting the edit script in
/// forward order. `rounds` is the number of records in `trace`; the last one
/// belongs to the round that reached the end.
std::vector<Op> myers_backtrack(const std::vector<int32_t>& trace, size_t rounds,
                                const std::vector<std::string_view>& a,
                                const std::vector<std::string_view>& b);

/// Fold the edit script into hunks: one per maximal run of steps with no
/// matched line between them.
///
/// The deletions in such a run are consecutive file1 lines and the insertions
/// consecutive file2 lines, whatever order the script interleaves them in, so
/// the run's bounds are the hunk's. `Op::Keep` is the separator: a deletion at
/// line 1 and an insertion at line 41 stay in different hunks because the 39
/// matched lines between them are in the script.
///
/// `offset` is the trimmed prefix's length, so the cursors start there and
/// every hunk is numbered in its file rather than in the middle.
DiffResult ops_to_hunks(std::vector<Op> ops, size_t offset);

/// Which old lines of a hunk were rewritten into which new lines.
///
/// Best similarity first, not position. Pairing `old[p]` with `new[p]` was
/// wrong whenever a run had unequal deletion and insertion counts, because an
/// insertion at the head of the run shifted every pairing after it, and the
/// similarity threshold cannot repair a wrong pair: a rewritten line usually
/// clears 0.5 against the line inserted beside it too, so the positionally
/// first candidate passed. Taking the highest-scoring pairs greedily claims
/// fewer rewrites that never happened at no cost in output size, which depends
/// on how many pairs there are and not on which.
///
/// Greedy rather than an optimal assignment on purpose: maximising the total
/// similarity accepts individually wrong matches to raise the sum. Nearer the
/// diagonal breaks ties — a character-set score cannot separate `value = 9`
/// from `value = 2` as rewrites of `value = 1` — then old-then-new index so the
/// result is deterministic.
///
/// The pairs may cross: two similar lines swapped and both edited pair each
/// old line with the new line it resembles, not the one at its position.
/// Refusing crossed candidates would keep the render's line numbers implicit
/// at the cost of 6.8% of rewrite pairings on crossing-prone content, so the
/// render carries the second line number for a crossed hunk instead.
std::vector<std::pair<size_t, size_t>> pair_rewrites(const std::vector<std::string>& old,
                                                     const std::vector<std::string>& new_);

double similarity(std::string_view a, std::string_view b);

/// Jaccard index of two character sets; 1.0 for two empty sets by convention.
double jaccard(const std::unordered_set<char32_t>& a, const std::unordered_set<char32_t>& b);

/// One parsed file section of the stream.
struct FileEntry {
  std::string name;
  size_t added = 0;
  size_t removed = 0;
  std::vector<std::string> changes;
  std::vector<std::string> notes;
  /// A `rename from X` seen while this section's header was still open.
  std::optional<std::string> rename_from;
  /// True once a `@@` hunk header was accepted for this section. Gates the
  /// header-pair rule: a `---`/`+++` pair renames a hunkless section in
  /// place (git's extended header precedes them) but flushes one that
  /// already carries hunks (plain `diff -u` concatenates files that way).
  bool saw_hunk = false;
  /// The prefixes this section's `---`/`+++` names carry, as the
  /// `diff --git X Y` line settled them: `("a", "b")` by default,
  /// `("i", "w")` etc. under `diff.mnemonicPrefix` or `--src-prefix`/
  /// `--dst-prefix`, `("", "")` for `--no-prefix` (X == Y) and for
  /// producers that never prefix (GNU diff, svn). `None` for a section
  /// opened by a header pair alone, where the pair itself decides.
  std::optional<std::pair<std::string, std::string>> prefixes;
  /// Opened by a `diff --git` line. Such a section that closes with
  /// nothing parsed — no hunk, no note — is a stream cut off right after
  /// its header (git never emits one) → the stream falls back raw.
  bool from_git = false;
  /// Opened by an svn `Index: <path>` line. Such a section that closes
  /// with nothing parsed is either a copy/move target svn has nothing to
  /// show for (`(no content)`) or a file svn described in words the
  /// parser did not read (a localized binary notice) → raw; `unread`
  /// tells the two apart.
  bool from_index = false;
  bool unread = false;

  bool header_only() const { return !saw_hunk && changes.empty(); }
  bool is_empty() const { return changes.empty() && notes.empty(); }
};

/// The line as the parser reads it for structural decisions: ANSI escapes
/// removed (a `--color` stream wraps every line, marker included) and a
/// trailing CR dropped (CRLF streams). Content lines are pushed from the raw
/// line, never from this view, so escapes and CRs that are part of the
/// user's content survive verbatim.
///
/// Rust returns `Cow<'_, str>`; C++ returns the bytes in both cases.
std::string structural(std::string_view raw);

/// Remaining line budget of an open hunk, from its `@@ -a,b +c,d @@` header
/// (one `old_left` slot per parent; `@@@` combined headers carry two or more).
struct HunkBudget {
  std::vector<size_t> old_left;
  size_t new_left = 0;
  /// `-`/`+` lines consumed so far. A hunk that closes with none is not a
  /// shape any unified-diff producer emits (whitespace-ignoring modes
  /// suppress the hunk instead); it is `--word-diff` output whose inline
  /// markers all sit behind an indent, booked as context → `None`.
  size_t marked = 0;

  bool exhausted() const;
};

/// hg's per-file echo: `diff -r <12 hex> -r <12 hex> <path>` from `hg
/// export` / `hg log -p`, `diff -r <12 hex> <path>` from `hg diff`.
bool is_hg_echo(std::string_view line);

/// git's `Submodule <path> <hex>..<hex>[ (<how>)]:` header in its strict
/// shape — the one form of the fact admitted inside an mbox message.
bool is_submodule_range(std::string_view line);

/// True for the mbox `From <sha> <date>` separator `git format-patch` puts
/// before each patch. The sha is 40 hex digits in SHA-1 repos and 64 in
/// SHA-256 repos; both are accepted.
bool is_mbox_from(std::string_view line);

/// Decode C-style quoting: the `"…"` git wraps around a path under
/// `core.quotepath` (the default for any non-ASCII byte, and always for `"`,
/// `\` and control characters), and the same form GNU diff uses on its
/// `diff …` echo and `---`/`+++` lines. `\ooo` octal bytes, `\"`, `\\` and
/// the C control escapes are decoded so the name is the file's own —
/// `caf\303\251.txt` is a name nothing downstream can open. An unquoted
/// string is returned as is. A name whose decoding is not UTF-8, or would
/// split a `[file]` line (a newline), keeps git's quoted spelling, whole.
std::string dequote(std::string_view s);

/// Decode GNU diff's shell quoting on `Only in` and `Binary files` names
/// (diffutils >= 3.11; 3.10 prints them bare): a run of `'literal'` segments,
/// `$'…'` ANSI-C segments (`\ooo`, `\xHH`, `\\`, `\'`, control escapes),
/// `"…"` segments (chosen when the name holds a `'`; only `\"`, `\\`, `\$`
/// and `` \` `` escape inside), a bare `\'` between segments, and bare
/// characters — `'only '$'\303\251''.txt'` is `only é.txt`, `"Kyle's
/// notes.txt"` is `Kyle's notes.txt`. A string that does not open with a
/// quote, or whose decoding is not UTF-8 or would split a `[file]` line,
/// is returned as is.
std::string unquote_shell(std::string_view s);

/// Byte offset of the first `quote` in `s` not preceded by a backslash
/// (`s.len()` if none). Escapes are ASCII, so the offset is a char boundary.
size_t unescaped_quote(std::string_view s, uint8_t quote);

/// Byte length of the shell-quoted word that opens `s` — the run of `'…'`,
/// `$'…'`, `"…"` and bare-`\x` segments up to the first unquoted character
/// — or `None` when `s` does not open with a quote. Lets `Only in <dir>:
/// <file>` find the `: ` after a quoted directory that itself contains one.
std::optional<size_t> shell_word_len(std::string_view s);

/// Decode backslash escapes into bytes: `\ooo` (1–3 octal digits), `\xHH`
/// (ANSI-C only), `\a \b \e \f \n \r \t \v`, and `\<c>` for any other `<c>`
/// (`\"`, `\'`, `\\`). `None` when the bytes are not UTF-8 — the caller
/// keeps the producer's own spelling then, which is lossless.
std::optional<std::string> decode_backslashes(std::string_view s, bool ansi_c);

/// Name a section from its `---`/`+++` pair (already timestamp-stripped and
/// as printed — quoting is decoded here). `prefixes` are the directories
/// the `diff --git` line settled, or `None` for a pair on its own, where
/// the pair decides: two different names are git's `a/`/`b/` prefixes, the
/// same name twice is `--no-prefix`.
std::string header_name(std::string_view minus, std::string_view plus,
                        std::optional<std::pair<std::string_view, std::string_view>> prefixes);

/// Strip `<prefix>/` from a name — inside the quotes when the name kept
/// git's quoted spelling (`"b/nl\nx.txt"` → `"nl\nx.txt"`), so one file
/// has one spelling across a stream whichever line named it.
std::string strip_quoted_prefix(std::string_view side, std::string_view prefix);

/// Drop the timestamp GNU diff, hg and svn append after a tab on `---`/`+++`
/// lines (`\t2026-09-07 …`, `\tMon Sep 07 …`, `\t(revision 1)`), and the
/// bare tab git appends after a name containing a space. Split on the LAST
/// tab, and only when what follows is timestamp-shaped: a name containing a
/// tab (diffutils 3.10 prints it bare) is not cut.
std::string_view strip_timestamp(std::string_view s);

/// The tail X and Y share at a `/` boundary (or one whole side), as a byte
/// length: `a/x/f` and `b/x/f` share `/x/f`; `./f` and `../new/f` share
/// `/f`; `x.bin` and `y.bin` share nothing. GNU diff and git both name the
/// same path under two roots, so this is what tells the X/Y boundary from
/// a ` and ` or a space inside a name, and what the roots are.
std::optional<size_t> shared_tail(std::string_view x, std::string_view y);

/// Record the roots GNU diff was given, taken from a pair of paths it printed
/// for the same file. What precedes the shared tail is that side's root; an
/// `Only in <dir>: <file>` line later splits on whichever of these it starts
/// with, which is how a directory holding `: ` keeps its name. A root already
/// held is not recorded twice, and a pair with no root above the shared tail
/// records nothing.
void record_gnu_roots(std::vector<std::string>& set, std::string_view x, std::string_view y);

/// Parse `@@ -a[,b] +c[,d] @@ ...` (and `@@@ -a,b -c,d +e,f @@@ ...` with one
/// `-` range per parent) into per-parent old-line budgets and the new-line
/// budget. Omitted counts default to 1 per the unified-diff spec.
std::optional<std::pair<std::vector<size_t>, size_t>> parse_hunk_header(std::string_view line);

/// Region parser for unified-diff streams. Splits the input into
/// (prose)(file-header)(hunk)* regions and classifies lines only within their
/// region; `None` means the stream disagreed with its own structure and the
/// caller must fall back to raw passthrough.
///
/// The detector-precedence rule list that follows this declaration in Rust is
/// reproduced verbatim at the definition in diff_cmd.cpp.
std::optional<std::string> condense_unified_diff_strict(std::string_view diff);

}  // namespace detail

}  // namespace rtk::cmds::git::diff_cmd
