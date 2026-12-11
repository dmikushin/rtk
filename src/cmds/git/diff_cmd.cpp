// Translation of src/cmds/git/diff_cmd.rs.
#include "cmds/git/diff_cmd.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/shell.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

using namespace std::string_view_literals;  // NOLINT: ".."sv at a few call sites

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rtk::cmds::git::diff_cmd {

namespace detail {

namespace {

/// `MBOX_DIFFSTAT_RE`: a format-patch diffstat body line.
const rtk::Regex& MBOX_DIFFSTAT_RE() {
  static const rtk::Regex re(R"(^ .+\| *(?:\d+(?: [-+]+)?|Bin\b.*) *$)");
  return re;
}

/// `MARKED_PROSE_RE`: column-0 marked shapes a commit message writes.
const rtk::Regex& MARKED_PROSE_RE() {
  static const rtk::Regex re(R"(^(?:[-+] \S|-+\s*$|--[A-Za-z]))");
  return re;
}

}  // namespace

// ---- types ------------------------------------------------------------------

Hunk Hunk::at(size_t start1, size_t start2) {
  Hunk h;
  h.start1 = start1;
  h.start2 = start2;
  return h;
}

bool Hunk::pairs_cross() const {
  for (size_t i = 0; i + 1 < pairs.size(); ++i) {
    if (pairs[i + 1].second < pairs[i].second) return true;
  }
  return false;
}

std::vector<DiffChange> Hunk::changes() const {
  std::vector<DiffChange> out;
  out.reserve(old.size() + new_.size());
  std::vector<bool> paired_new(new_.size(), false);
  for (const auto& p : pairs) paired_new[p.second] = true;

  size_t next_pair = 0;
  for (size_t i = 0; i < old.size(); ++i) {
    const std::string& o = old[i];
    // Rust's `pairs.peek()` with a guard: the pairing is sorted by old index,
    // so a single forward cursor is the same walk.
    if (next_pair < pairs.size() && pairs[next_pair].first == i) {
      const size_t j = pairs[next_pair].second;
      ++next_pair;
      out.push_back(DiffChange::Modified{start1 + i, start2 + j, o, new_[j]});
    } else {
      out.push_back(DiffChange::Removed{start1 + i, o});
    }
  }
  for (size_t j = 0; j < new_.size(); ++j) {
    if (!paired_new[j]) out.push_back(DiffChange::Added{start2 + j, new_[j]});
  }
  return out;
}

std::vector<DiffChange> DiffResult::changes() const {
  std::vector<DiffChange> out;
  for (const Hunk& h : hunks) {
    std::vector<DiffChange> c = h.changes();
    out.insert(out.end(), c.begin(), c.end());
  }
  return out;
}

size_t DiffResult::crossed_modified() const {
  size_t sum = 0;
  for (const Hunk& h : hunks) {
    if (h.pairs_cross()) sum += h.pairs.size();
  }
  return sum;
}

DiffResult DiffResult::from_hunks(std::vector<Hunk> hunks, bool positional) {
  size_t added = 0, removed = 0, modified = 0;
  for (const Hunk& hunk : hunks) {
    modified += hunk.pairs.size();
    removed += hunk.old.size() - hunk.pairs.size();
    added += hunk.new_.size() - hunk.pairs.size();
  }
  DiffResult r;
  r.added = added;
  r.removed = removed;
  r.modified = modified;
  r.hunks = std::move(hunks);
  r.unaligned = std::nullopt;
  r.positional = positional;
  return r;
}

bool HunkBudget::exhausted() const {
  bool all_old_zero = true;
  for (size_t n : old_left) {
    if (n != 0) {
      all_old_zero = false;
      break;
    }
  }
  return new_left == 0 && all_old_zero;
}
}  // namespace detail
}  // namespace rtk::cmds::git::diff_cmd

namespace rtk::cmds::git::diff_cmd {

// ---- run --------------------------------------------------------------------

Result<int32_t> run(const Path& file1, const Path& file2, uint8_t verbose) {
  core::tracking::TimedExecution timer = core::tracking::TimedExecution::start();
  std::string command =
      fmt::format("diff {}", core::shell::display_args({file1.to_string_lossy(), file2.to_string_lossy()}));

  if (verbose > 0) {
    io::eprintln("Comparing: {} vs {}", file1.display(), file2.display());
  }

  // Read bytes first so non-UTF-8 data is not mistaken for an I/O failure.
  std::string bytes1, bytes2;
  {
    Result<std::string> first = fs::read(file1);
    if (first.is_err()) {
      const Error& error = first.error();
      std::string message = fmt::format("rtk diff: {}: {}", file1.display(), error.to_string());
      io::eprintln("{}", message);
      timer.track(command, "rtk diff", message, message);
      return int32_t{detail::DIFF_EXIT_TROUBLE};
    }
    Result<std::string> second = fs::read(file2);
    if (second.is_err()) {
      const Error& error = second.error();
      std::string message = fmt::format("rtk diff: {}: {}", file2.display(), error.to_string());
      io::eprintln("{}", message);
      timer.track(command, "rtk diff", message, message);
      return int32_t{detail::DIFF_EXIT_TROUBLE};
    }
    bytes1 = std::move(first).value();
    bytes2 = std::move(second).value();
  }

  std::string_view content1, content2;
  if (str::is_valid_utf8(bytes1) && str::is_valid_utf8(bytes2)) {
    content1 = bytes1;
    content2 = bytes2;
  } else {
    const bool different = bytes1 != bytes2;
    std::string message =
        different ? fmt::format("Binary files {} and {} differ\n", file1.display(), file2.display())
                  : std::string();
    io::print("{}", message);
    timer.track(command, "rtk diff", message, message);
    return static_cast<int32_t>(different ? 1 : 0);
  }
  const std::string both_files = fmt::format("{}\n---\n{}", content1, content2);

  const detail::FileComparison comparison = detail::compare_files(content1, content2);
  const std::string fallback = detail::classic_fallback(comparison);
  auto [rtk, exit_code] = detail::render_diff(file1, file2, comparison);
  const std::string_view shown = detail::select_file_diff_output(comparison, fallback, both_files, rtk);
  io::print("{}", shown);
  timer.track(command, "rtk diff", detail::tracking_baseline(fallback, both_files, shown), shown);
  return exit_code;
}

// ---- run_stdin --------------------------------------------------------------

Result<Unit> run_stdin(uint8_t _verbose) {
  core::tracking::TimedExecution timer = core::tracking::TimedExecution::start();

  // Bytes, not String: piped diffs are not guaranteed UTF-8 (patches quote
  // the target file's bytes). Non-UTF-8 input takes the raw-bytes branch
  // below — never a hard error, and never a lossy re-encode of content.
  const std::string bytes = RTK_TRY(io::stdin_read_to_end().context("Failed to read diff from stdin"));

  std::optional<std::string> condensed = detail::condense_stdin(bytes);
  if (condensed) {
    io::println("{}", *condensed);
    timer.track("diff (stdin)", "rtk diff (stdin)", str::from_utf8_lossy(bytes), *condensed);
  } else {
    // Structural fallback: the caller's exact bytes (plus println!
    // parity — a terminating newline when the input lacked one).
    RTK_TRY_VOID(io::stdout_write_all(bytes).context("Failed to write raw diff to stdout"));
    if (!bytes.empty() && !str::ends_with(bytes, "\n")) {
      RTK_TRY_VOID(io::stdout_write_all("\n").context("Failed to write raw diff to stdout"));
    }
    const std::string raw = str::from_utf8_lossy(bytes);
    timer.track("diff (stdin)", "rtk diff (stdin)", raw, raw);
  }

  return Ok();
}

}  // namespace rtk::cmds::git::diff_cmd

namespace rtk::cmds::git::diff_cmd {
namespace detail {

// ---- comparison -------------------------------------------------------------

FileComparison compare_files(std::string_view content1, std::string_view content2) {
  // Byte equality is the only safe basis for claiming identity, and it must be
  // checked before `lines()` touches the input. `str::lines()` strips a
  // trailing `\r` and treats the final newline as optional, so a CRLF-vs-LF or
  // missing-trailing-newline difference collapses to identical line vectors.
  // Reporting "identical" with exit 0 for files that differ silently passes
  // any verification gate built on `diff`.
  if (content1 == content2) {
    return FileComparison::Identical{};
  }

  const std::vector<std::string_view> lines1 = str::lines(content1);
  const std::vector<std::string_view> lines2 = str::lines(content2);
  DiffResult diff = compute_diff(lines1, lines2);

  if (!diff.unaligned.has_value() && diff.hunks.empty()) {
    // Bytes differ, lines don't: the difference is exactly what `lines()`
    // normalizes away. Name it rather than rendering an empty change list.
    return FileComparison::InvisibleDifference{
        describe_invisible_difference(content1, content2)};
  }

  return FileComparison::Lines{std::move(diff)};
}

std::string classic_fallback(const FileComparison& comparison) {
  if (const auto* diff = std::get_if<FileComparison::Lines>(&comparison.value())) {
    if (!diff->diff.unaligned.has_value()) return format_classic_diff(diff->diff);
  }
  return std::string();
}

std::string_view tracking_baseline(std::string_view fallback, std::string_view both_files,
                                  std::string_view shown) {
  if (!fallback.empty()) {
    return fallback;
  }

  // No classic diff to measure against, so the dump of both files stands in
  // as the output that would otherwise have to be read. Two near-empty files
  // can make that dump cheaper than the verdict line, which would book a loss
  // against the cheapest possible answer.
  if (core::tracking::estimate_tokens(both_files) >= core::tracking::estimate_tokens(shown)) {
    return both_files;
  }
  return shown;
}

std::string_view select_file_diff_output(const FileComparison& comparison,
                                        std::string_view fallback, std::string_view both_files,
                                        std::string_view rendered) {
  if (std::holds_alternative<FileComparison::Identical>(comparison.value())) {
    // `diff` prints nothing here, so there is no raw output to be worse
    // than: the verdict line is the whole answer.
    return rendered;
  }
  if (std::holds_alternative<FileComparison::InvisibleDifference>(comparison.value())) {
    // The raw fallback here is two blobs that look the same, which is the
    // outcome the message exists to prevent, so fewer bytes does not make
    // it the better answer. Shown unconditionally: the message competes
    // with no change list — it fires only when the bytes differ and
    // `lines()` cannot see it — and it has a floor of its own that a fixed
    // allowance above raw cannot clear for a one-line pair. `guard.rs`
    // names this exception.
    return rendered;
  }
  const auto* lines = std::get_if<FileComparison::Lines>(&comparison.value());
  if (lines != nullptr && lines->diff.unaligned.has_value()) {
    // No change list means no classic diff, so the refusal is measured
    // against the dump it is refusing to replace.
    return core::guard::never_worse(both_files, rendered);
  }
  return core::guard::never_worse(fallback, rendered);
}

std::string count_lines(size_t n) {
  if (n == 1) {
    return "1 line";
  }
  return fmt::format("{} lines", n);
}

std::string format_megabytes(size_t bytes) {
  return fmt::format("{:.1f}MB", static_cast<double>(bytes) / 1000000.0);
}

std::pair<std::string, int32_t> render_diff(const Path& file1, const Path& file2,
                                           const FileComparison& comparison) {
  DiffResult diff;
  if (std::holds_alternative<FileComparison::Identical>(comparison.value())) {
    return {std::string(IDENTICAL_FILES_MESSAGE), 0};
  }
  if (const auto* inv =
          std::get_if<FileComparison::InvisibleDifference>(&comparison.value())) {
    return {fmt::format("{}\n", inv->cause), 1};
  }
  diff = std::get<FileComparison::Lines>(comparison.value()).diff;

  if (diff.unaligned.has_value()) {
    const auto& u = diff.unaligned->value();
    if (const auto* d = std::get_if<Unaligned::DifferingLines>(&u)) {
      // The refusal states the cap it hit. A byte refusal can name one
      // line, and "1 lines differ, too many to list" is self-contradictory.
      const char* verb = d->count == 1 ? "differs" : "differ";
      std::string reason;
      if (std::holds_alternative<ListingCap::Count>(d->over.value())) {
        reason = "too many to list";
      } else {
        reason = fmt::format("{} of text, too large to list",
                            format_megabytes(std::get<ListingCap::Bytes>(d->over.value()).bytes));
      }
      return {fmt::format("{} {}, {}; use `rtk bypass diff` for the full text\n",
                          count_lines(d->count), verb, reason),
              1};
    }
    if (const auto* r = std::get_if<Unaligned::RegionBounds>(&u)) {
      // The floor is measured, not derived from the constant: every script
      // shorter than the round the aligner gave up at was tried and
      // failed, and an in-place rewrite is two operations. Where the
      // differences sit is stated as line bounds in each file, because the
      // size of that region is not a count of anything and a figure shaped
      // like one invites reading it as the amount of change.
      return {fmt::format(
                  "at least {} lines differ, too different to align line by line\ndifferences fall "
                  "between lines {}-{} of {} and {}-{} of {}; use `rtk bypass diff` for the full "
                  "text\n",
                  r->differing_floor, r->first, r->last1, file1.display(), r->first, r->last2,
                  file2.display()),
              1};
    }
    const auto& e = std::get<Unaligned::EditScript>(u);
    // Neither count opens the line: a leading `-` or `+` would read as
    // a listed line to anything anchoring on the markers.
    //
    // "changed in", not "only in": the counts are pre-pairing, so a
    // rewrite that would have listed as one `~` is one line a side
    // here. That read as a budget while the figures were large, but a
    // byte refusal makes them small and concrete — `1 line` against
    // `1 line` for two 1.1MB minified files differing by a character —
    // and "only in" then claims a non-membership false in both halves.
    // "changed" states what is known without pairing them.
    std::string reason;
    if (std::holds_alternative<ListingCap::Count>(e.over.value())) {
      reason = "too many to list";
    } else {
      reason = fmt::format("{} of text, too large to list",
                          format_megabytes(std::get<ListingCap::Bytes>(e.over.value()).bytes));
    }
    return {fmt::format(
                "{} changed in {}, {} changed in {}; {}, use `rtk bypass diff` for the full text\n",
                count_lines(e.removed), file1.display(), count_lines(e.added), file2.display(),
                reason),
            1};
  }

  // No `file1 -> file2` header and no blank line: the caller typed both
  // paths, and on an agent-sized diff the framing cost more than the change
  // list saved against `diff`. The counts line is owed only once the listing
  // is long enough to need a summary; below that it is the whole margin.
  // It keeps its indent so it cannot be mistaken for a listed line.
  const std::string listing = format_diff_changes(diff);
  std::string rtk;
  if (str::lines(listing).size() >= COUNTS_MIN_LISTED_LINES) {
    rtk += fmt::format("   +{} added, -{} removed, ~{} modified\n", diff.added, diff.removed,
                      diff.modified);
  }
  if (diff.positional) {
    // The pairing is by line position, not by alignment. Saying so is the
    // difference between a non-minimal diff and a misleading one.
    rtk += "   paired by line position: too different to align\n";
  }
  if (std::optional<std::string> legend = frame_legend(diff)) {
    rtk += *legend;
  }
  rtk += listing;
  return {rtk, 1};
}

// ---- frame_legend, invisible difference -------------------------------------

std::optional<std::string> frame_legend(const DiffResult& diff) {
  if (diff.positional) {
    return std::nullopt;
  }
  const size_t crossed = diff.crossed_modified();
  std::vector<std::string> clauses;

  std::vector<std::string> file1_markers;
  if (diff.removed > 0) {
    file1_markers.push_back("-");
  }
  if (diff.modified > crossed) {
    file1_markers.push_back("~");
  }
  if (!file1_markers.empty()) {
    clauses.push_back(fmt::format("{} = file 1", str::join(file1_markers, ",")));
  }
  if (diff.added > 0) {
    clauses.push_back("+ = file 2");
  }
  if (crossed > 0) {
    clauses.push_back("~ N→M spans both files");
  }

  // A crossed `~` mixes frames on its own; anything else needs a second
  // clause beside it before there is a misread to prevent.
  if (crossed == 0 && clauses.size() < 2) {
    return std::nullopt;
  }
  return fmt::format("   ({})\n", str::join(clauses, "; "));
}

std::vector<size_t> crlf_line_numbers(std::string_view content) {
  // Only the newline-terminated part has line terminators to classify.
  // `split` hands back an unterminated tail as its own segment, so a file
  // ending in a bare `\r` would otherwise count a CRLF that isn't there.
  std::string_view terminated;
  if (std::optional<size_t> i = str::rfind(content, '\n')) {
    terminated = content.substr(0, *i + 1);
  } else {
    terminated = "";
  }
  std::vector<size_t> out;
  const std::vector<std::string_view> segments = str::split(terminated, '\n');
  for (size_t i = 0; i < segments.size(); ++i) {
    if (str::ends_with(segments[i], '\r')) out.push_back(i + 1);
  }
  return out;
}

std::string describe_invisible_difference(std::string_view content1, std::string_view content2) {
  const std::vector<size_t> crlf1 = crlf_line_numbers(content1);
  const std::vector<size_t> crlf2 = crlf_line_numbers(content2);
  const bool nl1 = str::ends_with(content1, '\n');
  const bool nl2 = str::ends_with(content2, '\n');

  std::vector<std::string> notes;
  if (crlf1.size() != crlf2.size()) {
    notes.push_back(fmt::format("line endings: {} CRLF vs {} CRLF", crlf1.size(), crlf2.size()));
  } else if (crlf1 != crlf2) {
    // Equal counts, different placement. Printing the counts alone would
    // show the same number on both sides, which reads as "no difference".
    size_t line = 0;
    for (size_t i = 0; i < crlf1.size() && i < crlf2.size(); ++i) {
      if (crlf1[i] != crlf2[i]) {
        line = std::min(crlf1[i], crlf2[i]);
        break;
      }
    }
    notes.push_back(fmt::format("line endings: {} CRLF on each side, first differing at line {}",
                                crlf1.size(), line));
  }
  if (nl1 != nl2) {
    notes.push_back(fmt::format("trailing newline: {} vs {}", nl1 ? "present" : "absent",
                                nl2 ? "present" : "absent"));
  }
  if (notes.empty()) {
    // Defensive: `lines()` normalizes only the `\r` before a newline and
    // the final newline, so one of the checks above should have fired.
    notes.push_back("cause outside the line-ending and trailing-newline checks");
  }

  // Opens with develop's wording so the phrase callers and tests match on
  // survives, then names the measured cause instead of stopping at "no
  // line-content change". Deliberately avoids the word "identical": that
  // string is the signal for the true-identity case, and a reader (or grep)
  // scanning for it must not match a report about files that differ.
  return fmt::format("files differ only in whitespace or line endings ({})", str::join(notes, "; "));
}

}  // namespace detail
}  // namespace rtk::cmds::git::diff_cmd

namespace rtk::cmds::git::diff_cmd {
namespace detail {

std::string format_diff_changes(const DiffResult& diff) {
  std::string out;
  for (const Hunk& hunk : diff.hunks) {
    const bool crossed = hunk.pairs_cross();
    for (const DiffChange& change : hunk.changes()) {
      const auto& v = change.value();
      if (const auto* a = std::get_if<DiffChange::Added>(&v)) {
        out += fmt::format("+{:4} {}\n", a->line2, a->text);
      } else if (const auto* r = std::get_if<DiffChange::Removed>(&v)) {
        out += fmt::format("-{:4} {}\n", r->line1, r->text);
      } else {
        const auto& m = std::get<DiffChange::Modified>(v);
        if (crossed) {
          out += fmt::format("~{:4}→{} {} → {}\n", m.line1, m.line2, m.old, m.new_);
        } else {
          out += fmt::format("~{:4} {} → {}\n", m.line1, m.old, m.new_);
        }
      }
    }
  }
  return out;
}

std::string format_line_range(size_t start, size_t end) {
  if (start == end) {
    return fmt::format("{}", start);
  }
  return fmt::format("{},{}", start, end);
}

std::string format_classic_diff(const DiffResult& diff) {
  std::string out;
  for (const Hunk& hunk : diff.hunks) {
    const bool old_empty = hunk.old.empty();
    const bool new_empty = hunk.new_.empty();
    if (old_empty && new_empty) continue;
    // `format_line_range(hunk.start1, hunk.start1 + hunk.old.len() - 1)`: a usize
    // subtraction, so it wraps in release and panics in debug on an empty side.
    // Only the arms that need it are taken, exactly as in Rust.
    if (old_empty && !new_empty) {
      out += fmt::format("{}a{}\n", hunk.start1 - 1,
                         format_line_range(hunk.start2, hunk.start2 + hunk.new_.size() - 1));
    } else if (!old_empty && new_empty) {
      out += fmt::format("{}d{}\n",
                         format_line_range(hunk.start1, hunk.start1 + hunk.old.size() - 1),
                         hunk.start2 - 1);
    } else {
      out += fmt::format("{}c{}\n",
                         format_line_range(hunk.start1, hunk.start1 + hunk.old.size() - 1),
                         format_line_range(hunk.start2, hunk.start2 + hunk.new_.size() - 1));
    }
    for (const std::string& line : hunk.old) {
      out += fmt::format("< {}\n", line);
    }
    if (!hunk.old.empty() && !hunk.new_.empty()) {
      out += "---\n";
    }
    for (const std::string& line : hunk.new_) {
      out += fmt::format("> {}\n", line);
    }
  }
  return out;
}

}  // namespace detail
}  // namespace rtk::cmds::git::diff_cmd

namespace rtk::cmds::git::diff_cmd {
namespace detail {

namespace {

/// `a.iter().chain(b.iter()).map(|l| l.len())`, the one-sided listing budget.
class SizesFromLines {
 public:
  SizesFromLines(const std::vector<std::string_view>& a, const std::vector<std::string_view>& b)
      : a_(a), b_(b) {}

  bool next() {
    if (i_ < a_.size()) {
      cur_ = a_[i_++].size();
      return true;
    }
    if (j_ < b_.size()) {
      cur_ = b_[j_++].size();
      return true;
    }
    return false;
  }
  size_t current() const { return cur_; }

 private:
  const std::vector<std::string_view>& a_;
  const std::vector<std::string_view>& b_;
  size_t i_ = 0;
  size_t j_ = 0;
  size_t cur_ = 0;
};

/// `a.iter().zip(b.iter()).filter(|(x, y)| x != y).map(|(x, y)| x.len() + y.len())`.
class SizesFromPairs {
 public:
  SizesFromPairs(const std::vector<std::string_view>& a, const std::vector<std::string_view>& b)
      : a_(a), b_(b) {}

  bool next() {
    while (i_ < a_.size() && i_ < b_.size()) {
      const size_t k = i_++;
      if (a_[k] != b_[k]) {
        cur_ = a_[k].size() + b_[k].size();
        return true;
      }
    }
    return false;
  }
  size_t current() const { return cur_; }

 private:
  const std::vector<std::string_view>& a_;
  const std::vector<std::string_view>& b_;
  size_t i_ = 0;
  size_t cur_ = 0;
};

}  // namespace

DiffResult unaligned(Unaligned reason) {
  DiffResult r;
  r.added = 0;
  r.removed = 0;
  r.modified = 0;
  r.hunks = std::vector<Hunk>{};
  r.unaligned = std::move(reason);
  r.positional = false;
  return r;
}

/// Refuse to build a change list that is too long or too large, naming the
/// exact number of differing lines instead.
///
/// `sizes` yields one entry per differing position the list would report,
/// holding the bytes that position contributes — both halves of a replacement,
/// since one carries the old text and the new. Both callers know the count
/// exactly — one side is empty, or the two sides are the same length — so the
/// refusal states a measured number rather than a bound. The third listing
/// path, an aligned edit script, is guarded by `script_too_large`.
template <typename Sizes>
std::optional<DiffResult> too_much_to_list(Sizes sizes) {
  size_t count = 0;
  size_t bytes = 0;
  while (sizes.next()) {
    count += 1;
    bytes += sizes.current();
  }
  std::optional<ListingCap> over = over_listing_budget(count, bytes);
  if (!over) return std::nullopt;
  return unaligned(Unaligned::DifferingLines{count, *over});
}

std::optional<ListingCap> over_listing_budget(size_t count, size_t bytes) {
  if (count > POSITIONAL_CHANGE_CAP) {
    return ListingCap{ListingCap::Count{}};
  }
  if (bytes > POSITIONAL_BYTE_CAP) {
    return ListingCap{ListingCap::Bytes{bytes}};
  }
  return std::nullopt;
}

std::optional<DiffResult> script_too_large(const std::vector<Op>& ops) {
  size_t removed = 0, added = 0, bytes = 0;
  for (const Op& op : ops) {
    const auto& v = op.value();
    if (const auto* d = std::get_if<Op::Del>(&v)) {
      removed += 1;
      bytes += d->text.size();
    } else if (const auto* i = std::get_if<Op::Ins>(&v)) {
      added += 1;
      bytes += i->text.size();
    }
  }
  std::optional<ListingCap> over = over_listing_budget(removed + added, bytes);
  if (!over) return std::nullopt;
  return unaligned(Unaligned::EditScript{removed, added, *over});
}

Hunk one_sided_hunk(const std::vector<std::string_view>& a,
                    const std::vector<std::string_view>& b, size_t offset) {
  Hunk h;
  h.start1 = offset + 1;
  h.start2 = offset + 1;
  for (const std::string_view l : a) h.old.push_back(std::string(l));
  for (const std::string_view l : b) h.new_.push_back(std::string(l));
  h.pairs = std::vector<std::pair<size_t, size_t>>{};
  return h;
}

DiffResult positional_hunks(const std::vector<std::string_view>& a,
                            const std::vector<std::string_view>& b, size_t offset) {
  std::vector<Hunk> hunks;
  std::optional<Hunk> open;

  const size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i) {
    const std::string_view old = a[i];
    const std::string_view newv = b[i];
    if (old == newv) {
      if (open) {
        hunks.push_back(std::move(*open));
        open.reset();
      }
      continue;
    }
    if (!open) open = Hunk::at(offset + i + 1, offset + i + 1);
    if (similarity(old, newv) > REWRITE_SIMILARITY) {
      const size_t index = open->old.size();
      open->pairs.push_back({index, index});
    }
    open->old.push_back(std::string(old));
    open->new_.push_back(std::string(newv));
  }
  if (open) {
    hunks.push_back(std::move(*open));
  }

  return DiffResult::from_hunks(std::move(hunks), true);
}

DiffResult compute_diff(const std::vector<std::string_view>& lines1,
                        const std::vector<std::string_view>& lines2) {
  // Common prefix and suffix carry no information and dominate real diffs.
  size_t lo = 0;
  while (lo < lines1.size() && lo < lines2.size() && lines1[lo] == lines2[lo]) {
    lo += 1;
  }
  size_t hi1 = lines1.size();
  size_t hi2 = lines2.size();
  while (hi1 > lo && hi2 > lo && lines1[hi1 - 1] == lines2[hi2 - 1]) {
    hi1 -= 1;
    hi2 -= 1;
  }

  const std::vector<std::string_view> a =
      std::vector<std::string_view>(lines1.begin() + static_cast<ptrdiff_t>(lo),
                                    lines1.begin() + static_cast<ptrdiff_t>(hi1));
  const std::vector<std::string_view> b =
      std::vector<std::string_view>(lines2.begin() + static_cast<ptrdiff_t>(lo),
                                    lines2.begin() + static_cast<ptrdiff_t>(hi2));

  if (a.empty() && b.empty()) {
    return DiffResult::from_hunks(std::vector<Hunk>{}, false);
  }

  // A pure insertion or deletion needs no search: after trimming, one side is
  // empty and the script is a single run. Myers would spend the whole trace
  // budget reaching `(n, m)` here, so without this an appended chunk — or an
  // empty file against a populated one — reports as too different to align.
  if (a.empty() || b.empty()) {
    std::optional<DiffResult> refused = too_much_to_list(SizesFromLines(a, b));
    if (refused) return std::move(*refused);
    std::vector<Hunk> hunks;
    hunks.push_back(one_sided_hunk(a, b, lo));
    return DiffResult::from_hunks(std::move(hunks), false);
  }

  const MyersOps aligned = myers_ops(a, b);
  if (const auto* ok = std::get_if<Aligned>(&aligned)) {
    if (const auto* script = std::get_if<Aligned::Script>(&ok->value())) {
      std::optional<DiffResult> refused = script_too_large(script->ops);
      if (refused) return std::move(*refused);
      return ops_to_hunks(script->ops, lo);
    }
    const auto& too_many = std::get<Aligned::TooManySteps>(ok->value());
    return unaligned(Unaligned::EditScript{too_many.removed, too_many.added,
                                           ListingCap{ListingCap::Count{}}});
  }
  const size_t gave_up_at = std::get<size_t>(aligned);

  if (a.size() == b.size()) {
    // Too much change for an alignment, but equal lengths make pairing by
    // position a valid edit script: it reconstructs file2 and every line
    // number names the text it claims. It is not minimal — a deletion at
    // the top and an insertion at the bottom keep the lengths equal and
    // report every line between them as rewritten — so the render says the
    // pairing is positional rather than presenting it as an alignment.
    //
    // Counting first costs one pass and no allocation, which is what keeps
    // two wholly different 100,000-line files from building a 200,000-line
    // change list nobody asked for.
    std::optional<DiffResult> refused = too_much_to_list(SizesFromPairs(a, b));
    if (refused) return std::move(*refused);
    return positional_hunks(a, b, lo);
  }

  // `gave_up_at.div_ceil(2)`.
  return unaligned(Unaligned::RegionBounds{(gave_up_at + 1) / 2, lo + 1, hi1, hi2});
}

}  // namespace detail
}  // namespace rtk::cmds::git::diff_cmd

namespace rtk::cmds::git::diff_cmd {
namespace detail {

MyersOps myers_ops(const std::vector<std::string_view>& a, const std::vector<std::string_view>& b) {
  const int32_t n = static_cast<int32_t>(a.size());
  const int32_t m = static_cast<int32_t>(b.size());
  // Deleting all of `a` and inserting all of `b` always reaches the target,
  // so the search never needs a longer script than this.
  const size_t max_d = a.size() + b.size();

  // `v[k + vo]` is the furthest `x` reached on diagonal `k = x - y`. `k` runs
  // over `[-m, n]`, and the extra slot on each side absorbs the `k +/- 1`
  // reads at the window edges.
  const int32_t vo = m + 1;
  std::vector<int32_t> v(static_cast<size_t>(n + m + 3), 0);
  // Round `d` records `v` over the diagonals it is about to extend, plus one
  // on each side for what the extension reads, before it runs. That window is
  // what the backtrack walks. One flat vector: each record is the first
  // diagonal it covers, the snapshot, then the snapshot's length, so the
  // backtrack can walk records from the end and the budget below charges
  // exactly the cells stored.
  std::vector<int32_t> trace;
  size_t rounds = 0;

  for (size_t d = 0; d <= max_d; ++d) {
    const int32_t di = static_cast<int32_t>(d);
    // Only the diagonals that could still be on an optimal path. Reaching
    // `k` at round `d` costs `(d + k) / 2` deletions and `(d - k) / 2`
    // insertions, and neither can exceed the side it consumes. On a lopsided
    // pair that window stays a few diagonals wide however large `d` grows,
    // which is what keeps the trace affordable where an edit-distance cap
    // gave up on a trivial alignment.
    const int32_t lo = std::max(-di, di - 2 * m);
    const int32_t hi = std::min(di, 2 * n - di);
    if (hi < lo) {
      break;
    }

    // Round `d` computes only the diagonals with `d`'s parity, and the
    // backtrack reads this snapshot only at the opposite parity — the
    // values round `d - 1` left behind, which is what a step back from
    // `k` lands on. Storing every other slot is not a sampling: the ones
    // skipped are the ones round `d` is about to overwrite and nothing
    // ever reads from here.
    const size_t slots = static_cast<size_t>((hi - lo) / 2 + 2);
    if (trace.size() + slots + TRACE_ROUND_OVERHEAD > MAX_TRACE_CELLS) {
      return MyersOps(std::in_place_index<1>, d);
    }

    trace.push_back(lo - 1);
    int32_t ks = lo - 1;
    while (ks <= hi + 1) {
      trace.push_back(v[static_cast<size_t>(ks + vo)]);
      ks += 2;
    }
    trace.push_back(static_cast<int32_t>(slots));
    rounds += 1;

    int32_t k = lo;
    while (k <= hi) {
      const size_t ki = static_cast<size_t>(k + vo);
      int32_t x = (k == -di || (k != di && v[ki - 1] < v[ki + 1])) ? v[ki + 1] : v[ki - 1] + 1;
      int32_t y = x - k;
      while (x < n && y < m && a[static_cast<size_t>(x)] == b[static_cast<size_t>(y)]) {
        x += 1;
        y += 1;
      }
      v[ki] = x;
      if (x >= n && y >= m) {
        // The script has `d` steps, and deletions minus insertions is
        // `n - m`, so both counts are known before a single line is
        // cloned. Refusing here is what keeps a one-line file against
        // 40,000 long ones — a shape the band aligns comfortably — from
        // materialising a script only to throw it away.
        const size_t deletions = static_cast<size_t>((di + n - m) / 2);
        const size_t insertions = static_cast<size_t>((di - n + m) / 2);
        if (deletions + insertions > POSITIONAL_CHANGE_CAP) {
          return MyersOps(Aligned::TooManySteps{deletions, insertions});
        }
        return MyersOps(Aligned::Script{myers_backtrack(trace, rounds, a, b)});
      }
      k += 2;
    }
  }

  return MyersOps(std::in_place_index<1>, max_d);
}

std::vector<Op> myers_backtrack(const std::vector<int32_t>& trace, size_t rounds,
                                const std::vector<std::string_view>& a,
                                const std::vector<std::string_view>& b) {
  std::vector<Op> ops;
  int32_t x = static_cast<int32_t>(a.size());
  int32_t y = static_cast<int32_t>(b.size());
  size_t end = trace.size();

  for (size_t d = rounds; d-- > 0;) {
    const int32_t di = static_cast<int32_t>(d);
    // Records are read from the end: the last cell is the snapshot's
    // length, the snapshot precedes it, and the cell before that is the
    // first diagonal the snapshot covers.
    const size_t slots = static_cast<size_t>(trace[end - 1]);
    const size_t v_begin = end - 1 - slots;
    const size_t v_end = end - 1;
    const int32_t base = trace[end - 2 - slots];
    end -= slots + TRACE_ROUND_OVERHEAD;

    const auto at = [&](int32_t k) -> int32_t {
      // `base` is `lo - 1`, and the snapshot steps by two from there, so
      // only diagonals of `base`'s parity are held. Every read below is
      // at that parity; anything else is off the band, where the
      // furthest-reaching `x` is still the initial 0.
      const int32_t i = k - base;
      if (i < 0 || i % 2 != 0) {
        return 0;
      }
      const size_t idx = static_cast<size_t>(i / 2);
      if (v_begin + idx >= v_end) return 0;
      return trace[v_begin + idx];
    };

    const int32_t k = x - y;
    const int32_t prev_k = (k == -di || (k != di && at(k - 1) < at(k + 1))) ? k + 1 : k - 1;
    const int32_t prev_x = at(prev_k);
    const int32_t prev_y = prev_x - prev_k;

    // The snake: matched lines between the previous step and this point.
    const int32_t keep = std::min(x - prev_x, y - prev_y);
    if (keep > 0) {
      ops.push_back(Op::Keep{static_cast<size_t>(keep)});
      x -= keep;
      y -= keep;
    }
    if (d > 0) {
      // A step consumes one side only.
      if (x == prev_x) {
        ops.push_back(Op::Ins{std::string(b[static_cast<size_t>(y - 1)])});
      } else {
        ops.push_back(Op::Del{std::string(a[static_cast<size_t>(x - 1)])});
      }
    }
    x = prev_x;
    y = prev_y;
  }

  std::reverse(ops.begin(), ops.end());
  return ops;
}

DiffResult ops_to_hunks(std::vector<Op> ops, size_t offset) {
  std::vector<Hunk> hunks;
  std::optional<Hunk> open;
  // Lines of each file consumed so far, so a hunk opens at `cursor + 1` in
  // both files whichever side its first step is on.
  size_t cursor1 = offset;
  size_t cursor2 = offset;

  for (Op& op : ops) {
    const auto& v = op.value();
    if (const auto* keep = std::get_if<Op::Keep>(&v)) {
      if (open) {
        hunks.push_back(std::move(*open));
        open.reset();
      }
      cursor1 += keep->run;
      cursor2 += keep->run;
    } else if (auto* del = std::get_if<Op::Del>(&v)) {
      if (!open) open = Hunk::at(cursor1 + 1, cursor2 + 1);
      open->old.push_back(del->text);
      cursor1 += 1;
    } else {
      auto& ins = std::get<Op::Ins>(v);
      if (!open) open = Hunk::at(cursor1 + 1, cursor2 + 1);
      open->new_.push_back(ins.text);
      cursor2 += 1;
    }
  }
  if (open) {
    hunks.push_back(std::move(*open));
  }

  for (Hunk& hunk : hunks) {
    hunk.pairs = pair_rewrites(hunk.old, hunk.new_);
  }
  return DiffResult::from_hunks(std::move(hunks), false);
}

std::vector<std::pair<size_t, size_t>> pair_rewrites(const std::vector<std::string>& old,
                                                    const std::vector<std::string>& new_) {
  if (old.empty() || new_.empty()) {
    return std::vector<std::pair<size_t, size_t>>{};
  }
  std::vector<std::unordered_set<char32_t>> old_sets;
  old_sets.reserve(old.size());
  for (const std::string& l : old) {
    const std::vector<char32_t> cs = str::chars(l);
    old_sets.emplace_back(cs.begin(), cs.end());
  }
  std::vector<std::unordered_set<char32_t>> new_sets;
  new_sets.reserve(new_.size());
  for (const std::string& l : new_) {
    const std::vector<char32_t> cs = str::chars(l);
    new_sets.emplace_back(cs.begin(), cs.end());
  }

  std::vector<std::pair<size_t, size_t>> pairs;
  if (old.size() * new_.size() > PAIRING_CELL_CAP) {
    const size_t n = std::min(old_sets.size(), new_sets.size());
    for (size_t i = 0; i < n; ++i) {
      if (jaccard(old_sets[i], new_sets[i]) > REWRITE_SIMILARITY) {
        pairs.push_back({i, i});
      }
    }
    return pairs;
  }

  std::vector<std::tuple<double, size_t, size_t>> candidates;
  for (size_t i = 0; i < old_sets.size(); ++i) {
    for (size_t j = 0; j < new_sets.size(); ++j) {
      const double score = jaccard(old_sets[i], new_sets[j]);
      if (score > REWRITE_SIMILARITY) {
        candidates.emplace_back(score, i, j);
      }
    }
  }
  // `q.0.total_cmp(&p.0)` then `p.1.abs_diff(p.2).cmp(..)` then `(p.1, p.2)`: a
  // descending score, then the nearer diagonal, then old-then-new index.
  std::sort(candidates.begin(), candidates.end(),
            [](const std::tuple<double, size_t, size_t>& p,
               const std::tuple<double, size_t, size_t>& q) {
              const double ps = std::get<0>(p), qs = std::get<0>(q);
              if (ps != qs) return qs < ps;
              const size_t pi = std::get<1>(p), pj = std::get<2>(p);
              const size_t qi = std::get<1>(q), qj = std::get<2>(q);
              const size_t pd = pi > pj ? pi - pj : pj - pi;
              const size_t qd = qi > qj ? qi - qj : qj - qi;
              if (pd != qd) return pd < qd;
              if (pi != qi) return pi < qi;
              return pj < qj;
            });

  std::vector<bool> used_old(old.size(), false);
  std::vector<bool> used_new(new_.size(), false);
  for (const auto& c : candidates) {
    const size_t i = std::get<1>(c);
    const size_t j = std::get<2>(c);
    if (used_old[i] || used_new[j]) {
      continue;
    }
    used_old[i] = true;
    used_new[j] = true;
    pairs.push_back({i, j});
  }
  std::sort(pairs.begin(), pairs.end());
  return pairs;
}

double similarity(std::string_view a, std::string_view b) {
  const std::vector<char32_t> ac = str::chars(a);
  const std::unordered_set<char32_t> a_chars(ac.begin(), ac.end());
  const std::vector<char32_t> bc = str::chars(b);
  const std::unordered_set<char32_t> b_chars(bc.begin(), bc.end());
  return jaccard(a_chars, b_chars);
}

double jaccard(const std::unordered_set<char32_t>& a, const std::unordered_set<char32_t>& b) {
  size_t intersection = 0;
  for (char32_t c : a) {
    if (b.count(c) != 0) intersection += 1;
  }
  const size_t union_size = a.size() + b.size() - intersection;
  if (union_size == 0) {
    return 1.0;
  }
  return static_cast<double>(intersection) / static_cast<double>(union_size);
}

}  // namespace detail
}  // namespace rtk::cmds::git::diff_cmd

namespace rtk::cmds::git::diff_cmd {
namespace detail {

namespace {

/// `s.bytes().all(|b| b.is_ascii_hexdigit())`
bool all_ascii_hexdigit(std::string_view s) {
  for (char ch : s) {
    if (!str::is_ascii_hexdigit(static_cast<unsigned char>(ch))) return false;
  }
  return true;
}

/// `b[..n].iter().all(|c| c.is_ascii_hexdigit())`
bool prefix_ascii_hexdigit(std::string_view s, size_t n) {
  return all_ascii_hexdigit(s.substr(0, n));
}

}  // namespace

// ---- structural view ---------------------------------------------------------

std::string structural(std::string_view raw) {
  // Rust returns a Cow: borrowed when nothing changes. C++ returns the bytes.
  std::string view;
  const bool owned = str::contains(raw, '\x1b');
  if (owned) {
    view = core::utils::strip_ansi(raw);
  } else {
    view = std::string(raw);
  }
  if (str::ends_with(view, '\r')) {
    view.pop_back();
  }
  return view;
}

// ---- producer detectors ------------------------------------------------------

bool is_hg_echo(std::string_view line) {
  const auto hex12 = [](std::string_view s) { return s.size() == 12 && all_ascii_hexdigit(s); };
  const std::vector<std::string_view> t = str::splitn(line, 6, ' ');
  const auto at = [&](size_t i) -> std::optional<std::string_view> {
    if (i < t.size()) return t[i];
    return std::nullopt;
  };
  const std::optional<std::string_view> a1 = at(0), a2 = at(1), a3 = at(2), a4 = at(3),
                                     a5 = at(4), a6 = at(5);
  if (a1 && a2 && a3 && a4 && a5 && a6) {
    if (*a1 == "diff" && *a2 == "-r" && *a4 == "-r") return hex12(*a3) && hex12(*a5);
  }
  if (a1 && a2 && a3 && a4) {
    if (*a1 == "diff" && *a2 == "-r") return hex12(*a3);
  }
  return false;
}

bool is_submodule_range(std::string_view line) {
  std::optional<std::string_view> rest = str::strip_prefix(line, "Submodule "sv);
  if (!rest) {
    return false;
  }
  rest = str::strip_suffix(*rest, ':');
  if (!rest) {
    return false;
  }
  std::string_view r = *rest;
  std::optional<std::pair<std::string_view, std::string_view>> q = str::rsplit_once(r, " (");
  if (q && str::ends_with(q->second, ')')) {
    r = q->first;
  }
  const auto hex = [](std::string_view s) { return s.size() >= 7 && all_ascii_hexdigit(s); };
  const std::vector<std::string_view> parts = str::rsplit(r, ' ');
  if (parts.empty()) return false;
  std::optional<std::pair<std::string_view, std::string_view>> range =
      str::split_once(parts[0], ".."sv);
  if (!range) return false;
  return hex(range->first) && hex(str::trim_start_matches(range->second, '.'));
}

bool is_mbox_from(std::string_view line) {
  const std::optional<std::string_view> rest = str::strip_prefix(line, "From ");
  if (!rest) return false;
  const std::string_view s = *rest;
  for (const size_t n : {size_t{40}, size_t{64}}) {
    if (s.size() > n && prefix_ascii_hexdigit(s, n) && s[n] == ' ') return true;
  }
  return false;
}

// ---- quoting -----------------------------------------------------------------

std::optional<std::string> decode_backslashes(std::string_view s, bool ansi_c) {
  const std::string_view b = s;
  std::string out;
  out.reserve(b.size());
  size_t i = 0;
  while (i < b.size()) {
    if (b[i] != '\\' || i + 1 >= b.size()) {
      out.push_back(b[i]);
      i += 1;
      continue;
    }
    const unsigned char c = static_cast<unsigned char>(b[i + 1]);
    i += 2;
    if (c >= '0' && c <= '7') {
      uint32_t v = static_cast<uint32_t>(c - '0');
      size_t n = 1;
      while (n < 3 && i < b.size() && b[i] >= '0' && b[i] <= '7') {
        v = v * 8 + static_cast<uint32_t>(static_cast<unsigned char>(b[i]) - '0');
        i += 1;
        n += 1;
      }
      out.push_back(static_cast<char>(static_cast<uint8_t>(v)));
    } else if (c == 'x' && ansi_c) {
      uint32_t v = 0;
      size_t n = 0;
      while (n < 2 && i < b.size() && str::is_ascii_hexdigit(static_cast<unsigned char>(b[i]))) {
        const std::optional<uint32_t> digit =
            str::to_digit(static_cast<char32_t>(static_cast<unsigned char>(b[i])), 16);
        v = v * 16 + digit.value_or(0);
        i += 1;
        n += 1;
      }
      if (n == 0) {
        out.append("\\x");
      } else {
        out.push_back(static_cast<char>(static_cast<uint8_t>(v)));
      }
    } else if (c == 'a') {
      out.push_back(7);
    } else if (c == 'b') {
      out.push_back(8);
    } else if (c == 'e' && ansi_c) {
      out.push_back(27);
    } else if (c == 'f') {
      out.push_back(12);
    } else if (c == 'n') {
      out.push_back('\n');
    } else if (c == 'r') {
      out.push_back('\r');
    } else if (c == 't') {
      out.push_back('\t');
    } else if (c == 'v') {
      out.push_back(11);
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  if (!str::is_valid_utf8(out)) return std::nullopt;
  return out;
}

std::string dequote(std::string_view s) {
  std::optional<std::string_view> quote = str::strip_prefix(s, '"');
  std::optional<std::string_view> inner;
  if (quote) inner = str::strip_suffix(*quote, '"');
  if (inner && str::contains(*inner, '\\')) {
    std::optional<std::string> d = decode_backslashes(*inner, false);
    // A name a `[file]` line cannot carry (a newline would split
    // the label) or that is not UTF-8 keeps git's own lossless
    // spelling rather than a decoded one that lies.
    if (d && !str::contains(*d, '\n') && !str::contains(*d, '\r')) return *d;
    return std::string(s);
  }
  if (inner) return std::string(*inner);
  return std::string(s);
}

size_t unescaped_quote(std::string_view s, uint8_t quote) {
  size_t i = 0;
  while (i < s.size() && static_cast<uint8_t>(s[i]) != quote) {
    i += static_cast<uint8_t>(s[i]) == '\\' ? 2 : 1;
  }
  return std::min(i, s.size());
}

std::string unquote_shell(std::string_view s) {
  if (!(str::starts_with(s, '\'') || str::starts_with(s, "$'") || str::starts_with(s, '"'))) {
    return std::string(s);
  }
  std::string out;
  out.reserve(s.size());
  std::string_view rest = s;
  while (!rest.empty()) {
    if (std::optional<std::string_view> ansi = str::strip_prefix(rest, "$'")) {
      const size_t end = unescaped_quote(*ansi, '\'');
      std::optional<std::string> d = decode_backslashes(ansi->substr(0, end), true);
      if (!d) return std::string(s);
      out += *d;
      rest = ansi->substr(std::min(end + 1, ansi->size()));
    } else if (std::optional<std::string_view> dq = str::strip_prefix(rest, '"')) {
      const size_t end = unescaped_quote(*dq, '"');
      const std::string_view seg = dq->substr(0, end);
      size_t k = 0;
      while (k < seg.size()) {
        const std::pair<char32_t, size_t> dec = str::decode_at(seg, k);
        const char32_t c = dec.first;
        const size_t w = dec.second;
        k += w;
        if (c == '\\') {
          if (k < seg.size()) {
            const std::pair<char32_t, size_t> ed = str::decode_at(seg, k);
            const char32_t e = ed.first;
            k += ed.second;
            if (e == '"' || e == '\\' || e == '$' || e == '`') {
              out += str::from_char(e);
            } else {
              out.push_back('\\');
              out += str::from_char(e);
            }
          } else {
            out.push_back('\\');
          }
        } else {
          out += str::from_char(c);
        }
      }
      rest = dq->substr(std::min(end + 1, dq->size()));
    } else if (std::optional<std::string_view> sq = str::strip_prefix(rest, '\'')) {
      const std::optional<size_t> e = str::find(*sq, '\'');
      const size_t end = e.value_or(sq->size());
      out += sq->substr(0, end);
      rest = sq->substr(std::min(end + 1, sq->size()));
    } else if (std::optional<std::string_view> bs = str::strip_prefix(rest, '\\')) {
      // A bare `\'` between segments is how the shell style spells a
      // single quote: `'it'\''s'`.
      if (!bs->empty()) {
        const std::pair<char32_t, size_t> dec = str::decode_at(*bs, 0);
        out += str::from_char(dec.first);
        rest = bs->substr(dec.second);
      } else {
        rest = *bs;
      }
    } else {
      const std::optional<size_t> e = str::find_if(rest, [](char32_t c) {
        return c == '\'' || c == '\\' || c == '"';
      });
      const size_t end = e.value_or(rest.size());
      out += rest.substr(0, end);
      rest = rest.substr(end);
    }
  }
  if (str::contains(out, '\n') || str::contains(out, '\r')) {
    return std::string(s);
  }
  return out;
}

std::optional<size_t> shell_word_len(std::string_view s) {
  if (!(str::starts_with(s, '\'') || str::starts_with(s, "$'") || str::starts_with(s, '"'))) {
    return std::nullopt;
  }
  size_t i = 0;
  for (;;) {
    const std::string_view rest = s.substr(i);
    if (std::optional<std::string_view> ansi = str::strip_prefix(rest, "$'")) {
      i += 2 + std::min(unescaped_quote(*ansi, '\'') + 1, ansi->size());
    } else if (std::optional<std::string_view> dq = str::strip_prefix(rest, '"')) {
      i += 1 + std::min(unescaped_quote(*dq, '"') + 1, dq->size());
    } else if (std::optional<std::string_view> sq = str::strip_prefix(rest, '\'')) {
      const std::optional<size_t> e = str::find(*sq, '\'');
      i += 1 + (e ? *e + 1 : sq->size());
    } else if (std::optional<std::string_view> bs = str::strip_prefix(rest, '\\')) {
      size_t w = 0;
      if (!bs->empty()) w = str::decode_at(*bs, 0).second;
      i += 1 + w;
    } else {
      return i;
    }
  }
}

// ---- header names ------------------------------------------------------------

std::string strip_quoted_prefix(std::string_view side, std::string_view prefix) {
  if (prefix.empty()) {
    return std::string(side);
  }
  const auto strip = [](std::string_view s, std::string_view p) -> std::optional<std::string_view> {
    std::optional<std::string_view> r = str::strip_prefix(s, p);
    if (!r) return std::nullopt;
    return str::strip_prefix(*r, '/');
  };
  if (std::optional<std::string_view> inner = str::strip_prefix(side, '"')) {
    if (std::optional<std::string_view> rest = strip(*inner, prefix)) {
      return std::string("\"") + std::string(*rest);
    }
    return std::string(side);
  }
  const std::optional<std::string_view> r = strip(side, prefix);
  return std::string(r.value_or(side));
}

std::string header_name(std::string_view minus, std::string_view plus,
                        std::optional<std::pair<std::string_view, std::string_view>> prefixes) {
  const std::string minus_d = dequote(minus);
  const std::string plus_d = dequote(plus);
  std::string_view px, py;
  if (prefixes) {
    px = prefixes->first;
    py = prefixes->second;
  } else if (minus_d != plus_d) {
    px = "a";
    py = "b";
  } else {
    px = "";
    py = "";
  }
  if (plus_d == "/dev/null") {
    return strip_quoted_prefix(minus_d, px);
  }
  return strip_quoted_prefix(plus_d, py);
}

std::string_view strip_timestamp(std::string_view s) {
  // The shapes real producers append: nothing (git, after a name with a
  // space), `(revision 1)` / `(working copy)` / `(nonexistent)` (svn),
  // `2026-09-07 09:04:54.7 -0400` (GNU), `Mon Sep 07 12:55:24 2026 +0000`
  // (hg, with dates). A name such as `v\t2.txt` or `ta\tYes.txt` under
  // `hg diff --nodates` / `--git` matches none of them.
  const auto timestamp_shaped = [](std::string_view t) {
    const size_t len = t.size();
    const auto byte = [&](size_t i) { return static_cast<uint8_t>(t[i]); };
    const auto all_digits = [&](size_t from, size_t to) {
      for (size_t i = from; i < to; ++i) {
        if (!str::is_ascii_digit(static_cast<unsigned char>(t[i]))) return false;
      }
      return true;
    };
    const auto all_alpha = [&](size_t from, size_t to) {
      for (size_t i = from; i < to; ++i) {
        if (!str::is_ascii_alphabetic(static_cast<unsigned char>(t[i]))) return false;
      }
      return true;
    };
    return t.empty() || str::starts_with(t, '(') ||
           (len >= 10 && all_digits(0, 4) && byte(4) == '-' && byte(7) == '-' &&
            (len == 10 || byte(10) == ' ')) ||
           (len > 8 && all_alpha(0, 3) && byte(3) == ' ' && all_alpha(4, 7) && byte(7) == ' ' &&
            str::is_ascii_digit(static_cast<unsigned char>(t[8])));
  };
  std::optional<std::pair<std::string_view, std::string_view>> split = str::rsplit_once(s, '\t');
  if (split && timestamp_shaped(split->second)) return split->first;
  return s;
}

std::optional<size_t> shared_tail(std::string_view x, std::string_view y) {
  size_t n = 0;
  while (n < x.size() && n < y.size() && x[x.size() - 1 - n] == y[y.size() - 1 - n]) {
    n += 1;
  }
  // Two different multi-byte characters can share trailing bytes (`😀`
  // and `🙀`, `é` and `©`): back off to a character boundary on both.
  while (n > 0 && !(str::is_char_boundary(x, x.size() - n) && str::is_char_boundary(y, y.size() - n))) {
    n -= 1;
  }
  if (n == 0) {
    return std::nullopt;
  }
  // One whole side is the tail: the other must hold it under a `/`.
  const auto at_boundary = [n](std::string_view b) {
    return n == b.size() || b[b.size() - 1 - n] == '/';
  };
  if ((n == x.size() && at_boundary(y)) || (n == y.size() && at_boundary(x))) {
    return n;
  }
  // Otherwise back off to the first `/` inside the common suffix.
  const std::string_view tail = x.substr(x.size() - n);
  const std::optional<size_t> p = str::find(tail, '/');
  if (!p) return std::nullopt;
  const size_t m = n - *p;
  if (m > 1) return m;
  return std::nullopt;
}

void record_gnu_roots(std::vector<std::string>& set, std::string_view x, std::string_view y) {
  const std::optional<size_t> n = shared_tail(x, y);
  if (!n) {
    return;
  }
  for (const std::string_view side : {x, y}) {
    const std::string root = std::string(str::trim_end_matches(side.substr(0, side.size() - *n), '/'));
    bool held = false;
    for (const std::string& r : set) {
      if (r == root) {
        held = true;
        break;
      }
    }
    if (!root.empty() && !held) {
      set.push_back(root);
    }
  }
}

std::optional<std::pair<std::vector<size_t>, size_t>> parse_hunk_header(std::string_view line) {
  const auto parse_range = [](std::string_view tok, char32_t sign) -> std::optional<size_t> {
    std::optional<std::string_view> t = str::strip_prefix(tok, sign);
    if (!t) return std::nullopt;
    std::optional<std::pair<std::string_view, std::string_view>> split = str::split_once(*t, ',');
    if (split) {
      if (!str::parse<size_t>(split->first)) return std::nullopt;
      std::optional<size_t> count = str::parse<size_t>(split->second);
      if (!count) return std::nullopt;
      return *count;
    }
    if (!str::parse<size_t>(*t)) return std::nullopt;
    return size_t{1};
  };

  size_t ats = 0;
  while (ats < line.size() && line[ats] == '@') ats += 1;
  // 2..=9: parents beyond 8 (an implausible octopus) fall back to raw.
  if (!(ats >= 2 && ats <= 9)) {
    return std::nullopt;
  }
  const size_t parents = ats - 1;
  std::vector<std::string_view> toks;
  for (const std::string_view t : str::split(line.substr(ats), ' ')) {
    if (!t.empty()) toks.push_back(t);
  }
  size_t next = 0;
  std::vector<size_t> old_left;
  old_left.reserve(parents);
  for (size_t i = 0; i < parents; ++i) {
    if (next >= toks.size()) return std::nullopt;
    std::optional<size_t> r = parse_range(toks[next++], '-');
    if (!r) return std::nullopt;
    old_left.push_back(*r);
  }
  if (next >= toks.size()) return std::nullopt;
  std::optional<size_t> new_left = parse_range(toks[next++], '+');
  if (!new_left) return std::nullopt;
  if (next >= toks.size()) return std::nullopt;
  const std::string_view close = toks[next++];
  if (close.size() != ats) return std::nullopt;
  for (char ch : close) {
    if (ch != '@') return std::nullopt;
  }
  return std::pair<std::vector<size_t>, size_t>{old_left, *new_left};
}

}  // namespace detail
}  // namespace rtk::cmds::git::diff_cmd

namespace rtk::cmds::git::diff_cmd {
namespace detail {

namespace {

/// `flush(entries, current)`: `None` when the section closing is one the
/// stream cannot account for.
std::optional<Unit> flush(std::vector<FileEntry>& entries, std::optional<FileEntry>& current) {
  if (current) {
    FileEntry e = std::move(*current);
    current.reset();
    if (e.is_empty()) {
      if (e.from_git || (e.from_index && e.unread)) {
        return std::nullopt;
      }
      if (e.from_index) {
        // A copy/move target svn has nothing to show for.
        e.notes.push_back("no content");
      } else {
        return Unit{};
      }
    }
    // During a merge `git diff` emits `* Unmerged path X` AND a
    // full section for X; fold the fact into the section so a
    // consumer counting `[file]` lines sees X once. git prints that
    // fact line unquoted, so a name holding a newline arrives cut
    // at the newline while the section keeps the quoted spelling:
    // fold when the fact is the head of the decoded section name.
    const auto same_file = [&](const FileEntry& p) {
      if (p.name == e.name) return true;
      std::optional<std::string_view> q = str::strip_prefix(e.name, '"');
      if (!q) return false;
      std::optional<std::string_view> inner = str::strip_suffix(*q, '"');
      if (!inner) return false;
      std::optional<std::string> d = decode_backslashes(*inner, false);
      if (!d) return false;
      return str::starts_with(*d, fmt::format("{}\n", p.name));
    };
    if (!entries.empty() && entries.back().notes == std::vector<std::string>{"unmerged"} &&
        same_file(entries.back())) {
      entries.pop_back();
      e.notes.insert(e.notes.begin(), "unmerged");
    }
    entries.push_back(std::move(e));
  }
  return Unit{};
}

/// `line.strip_prefix(pre).and_then(|r| r.strip_suffix(suf))`
std::optional<std::string_view> between(std::string_view line, std::string_view pre,
                                        std::string_view suf) {
  std::optional<std::string_view> r = str::strip_prefix(line, pre);
  if (!r) return std::nullopt;
  return str::strip_suffix(*r, suf);
}

}  // namespace

// Region parser for unified-diff streams. Splits the input into
// (prose)(file-header)(hunk)* regions and classifies lines only within their
// region; `None` means the stream disagreed with its own structure and the
// caller must fall back to raw passthrough.
//
// Detector precedence, total order — earlier rules own the line:
//
// 1. Inside a hunk, the `@@` line budget owns every line. An invalid body
//    prefix, a budget over-consumed by one more body line, or EOF with
//    budget still owed → `None`. (Hunks close the moment the budget hits
//    zero, so a `@@` or file header arriving while a hunk is open is itself
//    budget-owed → the invalid-prefix arm returns `None`.) The
//    `\ No newline at end of file` marker consumes no budget. It describes
//    the line directly above it, so it is kept as content exactly when
//    that line was emitted — in-hunk after a `-`/`+` line, or on the line
//    right after the budget closed on one — because it is the only
//    witness of a newline-only change. After a context line, which the
//    output never carries, it is dropped: kept, it would sit under the
//    last marked line and describe the wrong one. A hunk that closes
//    with no `-`/`+` line at all is not a shape any unified-diff producer
//    emits (whitespace-ignoring modes suppress the hunk): it is
//    `--word-diff` / `--color-words` output whose inline markers sit
//    behind an indent, booked as context → `None`.
//    1b. The new-side marker lands on the line right after its hunk's
//    budget closed and is kept by the same test; a `\` line anywhere
//    else is prose (its text is localized, so position decides).
// 2. An mbox `From <sha>` separator, an `hg export` changeset header
//    (`# HG changeset patch`) or an `hg log -p` `changeset:` line resets
//    to the prose prologue. The hg region differs in two ways: rule 6's
//    fact arms stay live in it (hg emits nothing that needs suppressing,
//    and a lost fact outranks a phantom entry), and hg's own `diff -r`
//    echo closes it (rule 3b) and counts as reaching its body — every hg
//    file gets one, binary files included.
// 3. `diff --git` / `diff --cc` opens a file section (git extended headers
//    such as `rename`/`Binary files`/mode lines annotate it). `diff --git
//    X Y` names one path under two prefixes — `a/`/`b/` by default,
//    `i/`/`w/`/`c/`/`o/` under `diff.mnemonicPrefix`, anything under
//    `--src-prefix`/`--dst-prefix`, none under `--no-prefix` (X == Y) —
//    so the sides are split where they share a tail at a `/` boundary,
//    what precedes the tail on each side is that side's prefix, and the
//    header pair strips exactly those. `diff --cc` / `--combined` carry
//    one unprefixed path, kept whole. A section opened by `diff --git`
//    that closes with nothing behind it — no hunk, no note — is a stream
//    cut off right after its header (git never emits one) → `None`.
//    3b. A `diff -<opts> X Y` line that is not git's — GNU diff's per-file
//    echo when it compares directories, or hg's `diff -r <rev> [-r <rev>]
//    <file>` — is consumed as the mark of a `diff -r` stream (rule 9); it
//    is keyed on `diff -` because every echo carries an option and a
//    commit body line under `--format=%B` that starts with `diff ` does
//    not. Inside an mbox message region only hg's form is read; a
//    GNU-shaped echo there is prose, like rule 6's facts. hg's form also
//    closes an hg message region. After a GNU echo the roots diff was
//    given are directories, so header pairs keep them whole and the
//    roots are remembered for rule 6; hg prefixes `a/`/`b/` like git.
//    3c. svn's `Index: <path>` opens a file section; its `===` rule and
//    `svn:mime-type = …` lines are prose, `Cannot display: file marked as
//    a binary type.` is its binary note, and the header pair or `diff
//    --git` line that follows names it again. An `Index:` section that
//    closes with nothing parsed is a copy/move target svn has nothing to
//    show for — `(no content)` — unless a column-0 line was dropped
//    inside it, which is svn describing that file in words the parser
//    did not read → `None`. (Bound: an svn property change is a header
//    pair with no hunk followed by a `## -a,b +c,d ##` block, so rule 8
//    sends the stream raw — noise, not loss.)
// 4. A `--- X` line immediately followed by `+++ Y` whose next line opens
//    a hunk — as every real producer's does — is a file header: it names
//    a still-hunkless section in place (unless git's `rename to`/`copy
//    to` already named it exactly), or opens a new section. A pair with
//    no hunk behind it is never consumed, open section or not: it falls
//    to rules 7-9, so stray marked lines are never swallowed as a phantom
//    header. The timestamp GNU diff, hg and svn append after a tab is
//    dropped first (the LAST tab, and only when timestamp-shaped, so a
//    bare tab in a name survives), then names are dequoted
//    (`core.quotepath` wraps a non-ASCII path in `"…"`), then the
//    prefixes the section's `diff --git` line settled are stripped — or,
//    for a pair on its own, `a/`/`b/` when the two names differ and
//    nothing when they repeat (`--no-prefix`) or the pair follows a GNU
//    echo (roots, not prefixes). This is what ends the prose prologue —
//    the prologue is positional (everything before the first file
//    header), never keyed on line values. (Bound: mbox prose quoting an unindented, well-formed
//    header-plus-hunk block still fabricates a phantom entry — noise, not
//    loss, since any budget disagreement in it falls back raw.)
// 5. `@@` after a file header opens a hunk; a malformed `@@` line there is
//    `None`. Before any file section (a hunk quoted in commit prose) it
//    stays prose.
// 6. File-level facts producers emit outside hunks become note-only
//    entries: `Only in <dir>: <file>` and standalone `Binary files X and Y
//    differ` (GNU `diff -r`), `* Unmerged path <file>` (`git diff --ours`
//    et al. during a merge; folded into the section git emits for the
//    same path right after it), `Submodule <path> <a>..<b>` headers and
//    `Submodule <path> contains … content` dirty lines. GNU names its
//    files under the roots diff was given, never under prefixes, so
//    `Only in` and `Binary files X and Y` keep those roots whole (`Only in
//    g1/: x` is `g1/x`), matching the sibling header pairs; the X/Y
//    boundary of `Binary files X and Y` is the ` and ` where the sides
//    share the longest tail at a `/` boundary, so a filename containing
//    ` and ` is not cut. A bare (diffutils 3.10) `Only in` whose text
//    holds more than one `: ` splits at the root the stream already
//    named on its echo, header pairs or `Binary files` lines, else at
//    the first. The GNU arms read the English spelling only — GNU diff
//    translates its lines (git translates none of its own) — and a
//    translated one is caught by rule 9, never dropped; any GNU arm
//    firing marks the stream as GNU's for rule 9. Names are decoded per
//    producer: git C-quotes (`"caf\303\251.txt"`, `dequote`) on every
//    line it names a file, GNU diff C-quotes its echo and header lines
//    but shell-quotes `Only in` / `Binary files` names from diffutils
//    3.11 on (`'only '$'\303\251''.txt'`, `"Kyle's notes.txt"`,
//    `unquote_shell`; a quoted directory may itself hold `: `, so the
//    `Only in` split follows the quoting) and prints them bare before,
//    and `* Unmerged path` / `Submodule` lines are never quoted. A
//    decoded name that would split a `[file]` line (a newline) or is not
//    UTF-8 keeps the producer's own spelling, which is lossless. hg's
//    `Binary file <path> has changed` is a binary fact, GNU's `Files X
//    and Y are identical` (`-s`) / `differ` (`-q`) are facts by the same
//    `X and Y` shape, and `Common subdirectories: X and Y` (`diff` on
//    directories without `-r`) is informational and dropped. A submodule
//    both dirty and moved gets two lines and one entry. These arms are
//    suppressed inside an mbox message region (from a `From <sha>`
//    separator to that patch's first file header), where column-0 prose
//    is indistinguishable from them by value — except git's own
//    `Submodule <path> <hex>..<hex>[ (<how>)]:` in that strict shape,
//    which `format-patch --submodule=log` puts where a file section
//    would go.
// 7. In a stream that carried an mbox `From <sha>` separator, a line of
//    exactly `--`/`-- ` outside a hunk is the format-patch signature
//    separator: prose. This is the single value-keyed exclusion, kept
//    because every patch `git format-patch` emits ends with one; its body
//    (`2.54.0`) is unmarked and needs no region. Streams that never had an
//    mbox separator (plain `git diff`, `diff -u`) get no such tolerance —
//    a bare `--` there falls to rule 8. (Bound: in a malformed mbox stream
//    a stale-budget leftover of exactly `--` is swallowed as a signature;
//    every other leftover value still falls through.)
// 8. Any other `+`/`-` marked line outside a hunk is evidence of a stale
//    or under-declared budget → `None`, with one exemption: inside an mbox
//    message region (rule 2 separator to that patch's first file header),
//    up to format-patch's diffstat, column-0 marked lines are commit
//    prose — bullet lists, quoted hunks, the `---` separator, version
//    notes between it and the diffstat. From the first diffstat line
//    ([`MBOX_DIFFSTAT_RE`]) on, nothing but diffstat precedes the file
//    header, so a marked line there is a hand-edited or reflowed patch's
//    lost content and falls back raw. That covers a stat-ful patch
//    whichever of its file sections lost its headers, first or last.
//    The stream-start prologue earns no exemption at all: a marked line
//    before the first file header of a never-mbox stream is a
//    head-truncated stream's lost content — with one positional
//    exception: a bare `---` directly followed by a diffstat line is the
//    separator `git log --stat -p` / `git show --stat -p` put between
//    the message and the stat, and a `-<TAB>-<TAB><path>` row is `git
//    log --numstat -p`'s binary-file count; lost content never looks
//    like either.
//    A `--no-stat` patch has no diffstat to end the tolerance, so there
//    the exemption is provisional: it is settled when the region closes
//    (the next rule 2 separator, or end of stream), and only for a region
//    that never reached a file header. Such a region is either bodyless
//    by construction — a cover letter, an `--always` empty commit — or a
//    patch whose whole body lost its headers, and only the second kind is
//    loss. A region that quotes whole hunks in its message is never
//    judged, because it does reach its own file header. The two are told
//    apart by shape, per [`MARKED_PROSE_RE`]: if any line the region
//    exempted is not a prose shape → `None`. (Bounds: a message whose own
//    prose imitates a diffstat line (` name | 3`) ends the exemption
//    early; format-patch's own `---` + diffstat is still read as the
//    stat separator, so only a marked line between the two sends the
//    stream raw — noise, not loss; and an
//    orphaned body whose every marked line happens to be prose-shaped is
//    still dropped, as is a `--no-stat` region that lost one section's
//    headers but kept another's; and a bodyless region whose prose wraps
//    a *short* option to column 0 falls back raw — noise, not loss.)
// 9. Everything else is prose and is dropped — except in a GNU `diff -r`
//    stream, recognised by the per-file `diff <opts> X Y` echo GNU diff
//    prints whenever it compares directories (rule 3b). Such a stream
//    carries no prose, so a column-0 line no arm read there (a translated
//    `Only in`/`Binary files`, a `File X is a fifo …` note) is a fact the
//    parser cannot read: `None`, since dropping it would lose a whole
//    file silently. A line dropped before the stream was known to be
//    GNU's counts the same way once it is, wherever in the stream it was
//    dropped — GNU sorts its output, so an `Only in` or a text section
//    may well parse before the fact it could not read, and the `diff`
//    echo or a fact arm may settle the question only afterwards. hg's
//    echo does not count a prologue drop against the stream (`hg log -p
//    --template` prose is not a fact). (Bounds, noise not loss: a
//    column-0 line of prose shaped `diff -u old new` outside a message
//    region reads as a GNU echo and sends a git stream raw; a templated
//    multi-changeset `hg log -p` goes raw at its second changeset
//    header; a bare two-file `diff -u a/f b/f` with no echo cannot be
//    told from git's `a/`/`b/` prefixes and is stripped; a slash-less
//    or multi-component `--src-prefix`/`--dst-prefix` is cut at the
//    first `/`, so such names keep or lose a component inconsistently.)
//
// Every rule reads the line through [`structural`] (ANSI- and CR-stripped);
// content is pushed from the raw line, so a `--color` stream parses while
// escapes that are part of the user's content survive verbatim.
std::optional<std::string> condense_unified_diff_strict(std::string_view diff) {
  std::vector<std::string_view> lines = str::split(diff, '\n');
  if (!lines.empty() && lines.back().empty()) {
    lines.pop_back();
  }

  std::vector<FileEntry> entries;
  std::optional<FileEntry> current;
  std::optional<HunkBudget> hunk;
  // Index of the line right after the last hunk's budget closed: the only
  // place a `\ No newline` marker can legitimately sit (rules 1 and 1b):
  // one-past the index of the last line pushed as content.
  std::optional<size_t> emitted_at;
  // Signature tolerance (rule 7) is earned by an mbox separator.
  bool seen_mbox_from = false;
  // True from a `From <sha>` separator to that patch's first file header:
  // the only region where column-0 prose can imitate the rule-6 facts.
  bool in_mbox_message = false;
  // True once the mbox message region reached format-patch's diffstat
  // (` <path> | N +-` lines): nothing but more diffstat sits between it
  // and the file header, so a column-0 marked line there is lost content,
  // not prose. Keyed on the diffstat rather than the `---` separator
  // because version notes (`Changes in v2:` + bullets) conventionally go
  // between the two, and on the per-file count-and-signs shape rather
  // than the `N files changed` summary because the latter is localized.
  // Load-bearing beyond the diffstat: it is the parser's only mid-region
  // check, so it alone catches a stat-ful patch whose FIRST section lost
  // its headers while a later one survived — that region does reach a
  // file header, so no region-close check can ever see it.
  bool past_diffstat = false;
  // Rule 9's two facts about a GNU `diff -r` stream: whether it has been
  // recognised as one (its per-file `diff <opts> X Y` echo, or a GNU fact
  // line, was seen — a stream that carries no prose, so an unread
  // column-0 line there is a fact in a language the parser does not
  // speak), and whether a column-0 line was already dropped as prose
  // before that was settled. GNU sorts its output, so either may come
  // first.
  bool gnu_diff_r = false;
  bool dropped_line = false;
  // Which producer's echo was seen: GNU diff names files under the roots
  // it was given (nothing to strip); hg prefixes `a/`/`b/` like git.
  bool gnu_roots = false;
  bool hg_stream = false;
  // GNU diff specifically (its echo or one of its fact lines): the only
  // producer whose prose-free stream turns an earlier dropped line into
  // a lost fact. hg's prologue (`hg log -p --template`) is prose.
  bool gnu_stream = false;
  // The two roots GNU diff was given, as its C-quoted echo / header pairs
  // and `Binary files X and Y` lines reveal them (`d: x` and `e: y`), so
  // a bare diffutils 3.10 `Only in e: y: only.txt` splits at the root
  // the stream already named rather than at the first `: `.
  std::vector<std::string> gnu_root_set;
  // An `hg export` message region (rule 2): prose-exempt like an mbox
  // message, but rule 6's fact arms stay live in it, and hg's own
  // `diff -r <a> -r <b> <file>` echo — not a header pair — closes it.
  bool in_hg_message = false;
  // Rule 8's two facts about the open message region, which settle the
  // exemption for a region the diffstat never bounded: whether it reached
  // a file header (then its exempted lines are prose by position and are
  // never judged), and whether any line it exempted broke prose shape.
  bool region_reached_body = false;
  bool region_exempt_nonprose = false;

  size_t i = 0;
  while (i < lines.size()) {
    const std::string_view raw = lines[i];
    // Structural decisions read the ANSI-stripped, CR-stripped view;
    // content lines are pushed raw so the user's bytes survive verbatim.
    const std::string view = structural(raw);
    const std::string_view line = view;
    i += 1;

  // Rule 1: the open hunk's budget owns the line.
    if (hunk) {
      if (str::starts_with(line, '\\')) {
        // "\ No newline at end of file": consumes no budget. It
        // describes the line right above it, so it is kept only
        // when that line was itself emitted — then a trailing-
        // newline-only change keeps its witness. After a context
        // line (which is never rendered) it would land under the
        // last `-`/`+` line and describe the wrong one: dropped.
        if (emitted_at && *emitted_at == i - 1) {
          if (current) {
            current->changes.push_back(std::string(raw));
          }
          emitted_at = i;
        }
        continue;
      }
      const size_t parents = hunk->old_left.size();
      // A line shorter than the prefix width, or with any non-marker
      // prefix column, contradicts the open budget: fall back rather
      // than guess (a padding tolerance here would silently consume
      // mangled lines as context). Markers are ASCII, so the byte view
      // is exact and allocation-free.
      if (line.size() < parents) {
        return std::nullopt;
      }
      const std::string_view prefix = line.substr(0, parents);
      for (char ch : prefix) {
        if (ch != ' ' && ch != '-' && ch != '+') {
          return std::nullopt;
        }
      }
      const bool in_result = !str::contains(prefix, '-');
      for (size_t k = 0; k < hunk->old_left.size(); ++k) {
        // Present in parent k: removed relative to it, or unchanged
        // and present in the result (a ' ' column on a line some
        // other parent removed is filler, not presence).
        if (prefix[k] == '-' || (prefix[k] == ' ' && in_result)) {
          if (hunk->old_left[k] == 0) return std::nullopt;
          hunk->old_left[k] -= 1;
        }
      }
      if (in_result) {
        if (hunk->new_left == 0) return std::nullopt;
        hunk->new_left -= 1;
      }
      if (!current) return std::nullopt;
      if (str::contains(prefix, '-')) {
        current->removed += 1;
        current->changes.push_back(std::string(raw));
        emitted_at = i;
        hunk->marked += 1;
      } else if (str::contains(prefix, '+')) {
        current->added += 1;
        current->changes.push_back(std::string(raw));
        emitted_at = i;
        hunk->marked += 1;
      }
      if (hunk->exhausted()) {
        // A hunk with no marked line at all is `--word-diff` /
        // `--color-words` output whose inline markers sit behind
        // an indent: its change was just booked as context.
        if (hunk->marked == 0) {
          return std::nullopt;
        }
        hunk.reset();
      }
      continue;
    }

    // Rule 1b: the new-side no-newline marker lands on the line right
    // after its hunk's budget closed; it belongs to that hunk's section
    // and is kept when the closing line was emitted (rule 1's placement
    // test). Anywhere else a `\` line is prose (rule 9): the marker's
    // text is localized by GNU diff, so position, not value, decides.
    if (str::starts_with(line, '\\')) {
      if (emitted_at && *emitted_at == i - 1) {
        if (current) {
          current->changes.push_back(std::string(raw));
        }
        emitted_at = i;
      }
      continue;
    }

    // Rule 2: mbox patch separator → back to the prose prologue. An
    // `hg export` changeset header, or `hg log -p`'s `changeset:` line,
    // opens the same kind of message region: hg's headers and message
    // precede its `diff -r` echo.
    if (is_mbox_from(line) || line == "# HG changeset patch" ||
        str::starts_with(line, "changeset:")) {
      // Rule 8's shape check: the region this separator closes is judged.
      if (region_exempt_nonprose && !region_reached_body) {
        return std::nullopt;
      }
      if (!flush(entries, current)) return std::nullopt;
      seen_mbox_from = true;
      in_mbox_message = true;
      in_hg_message = !is_mbox_from(line);
      past_diffstat = false;
      region_reached_body = false;
      region_exempt_nonprose = false;
      continue;
    }

    // Rule 3: git file section with extended headers.
    std::optional<std::string_view> git_rest = str::strip_prefix(line, "diff --git ");
    if (!git_rest) git_rest = str::strip_prefix(line, "diff --cc ");
    if (!git_rest) git_rest = str::strip_prefix(line, "diff --combined ");
    if (git_rest) {
      const std::string_view rest = *git_rest;
      // An svn `Index:` line names the same file this header opens.
      if (current && current->from_index && current->is_empty()) {
        current.reset();
      }
      if (!flush(entries, current)) return std::nullopt;
      in_mbox_message = false;
      in_hg_message = false;
      region_reached_body = true;
      // `diff --cc`/`--combined` carry one unprefixed path; the pair
      // (`--- a/P` / `+++ b/P`) decides the prefixes for that one.
      // `diff --git X Y` names one path under two prefixes — `a/`/`b/`
      // by default, `i/`/`w/` etc. under `diff.mnemonicPrefix` or
      // `--src-prefix`/`--dst-prefix`, none under `--no-prefix` (X ==
      // Y) — so the split is the space where the sides share a tail
      // at a `/` boundary (a path containing ` b/` is not cut there),
      // and what precedes the tail on each side is that side's
      // prefix. Only a rename has no such split, and `rename to`
      // names it exactly. The name here is a fallback the `+++`
      // header refines.
      std::string name;
      std::optional<std::pair<std::string, std::string>> prefixes;
      if (!str::starts_with(line, "diff --git ")) {
        name = dequote(rest);
      } else {
        // `rest.match_indices(' ')` split into candidate pairs, filtered to the
        // sides that stayed unquoted, scored by the shared tail, max by length.
        std::optional<std::tuple<std::string, std::string, size_t>> best;
        for (const size_t p : str::match_indices(rest, " ")) {
          const std::string x = dequote(rest.substr(0, p));
          const std::string y = dequote(rest.substr(p + 1));
          if (str::starts_with(x, '"') || str::starts_with(y, '"')) continue;
          const std::optional<size_t> n = shared_tail(x, y);
          if (!n) continue;
          // `max_by_key`: the LAST maximum wins.
          if (!best || *n >= std::get<2>(*best)) best = std::make_tuple(x, y, *n);
        }
        if (best) {
          const std::string& x = std::get<0>(*best);
          const std::string& y = std::get<1>(*best);
          const size_t n = std::get<2>(*best);
          // A git prefix is one path component (`a/`, `w/`,
          // `--src-prefix=old/`); what the sides do not share
          // beyond it is path (`git diff --no-index d1/f d2/f`
          // → `a/d1/f.txt` `b/d2/f.txt`), not prefix.
          const auto root = [n](std::string_view s) {
            std::string_view head = s.substr(0, s.size() - n);
            std::optional<std::string_view> trimmed = str::strip_suffix(head, '/');
            head = trimmed.value_or(head);
            const std::vector<std::string_view> comps = str::split(head, '/');
            if (comps.empty()) return std::string();
            return std::string(comps[0]);
          };
          const std::string px = root(x);
          const std::string py = root(y);
          name = header_name(x, y, std::make_pair(std::string_view(px), std::string_view(py)));
          prefixes = std::make_pair(px, py);
        } else {
          // A rename (`rename to` names it exactly) or two
          // unrelated paths (`--no-index --no-prefix x y`):
          // the `b/`-prefixed side, else the last word.
          std::optional<size_t> at = str::rfind(rest, " b/");
          if (!at) at = str::rfind(rest, " \"b/");
          if (!at) at = str::rfind(rest, ' ');
          const std::string y = at ? dequote(rest.substr(*at + 1)) : std::string(rest);
          name = strip_quoted_prefix(y, "b");
        }
      }
      FileEntry e;
      e.name = std::move(name);
      e.prefixes = std::move(prefixes);
      e.from_git = true;
      current = std::move(e);
      continue;
    }
    if (current && current->header_only()) {
      FileEntry& e = *current;
      if (str::starts_with(line, "Binary files ") || line == "GIT binary patch" ||
          line == "Cannot display: file marked as a binary type.") {
        e.notes.push_back("binary");
        continue;
      }
      // Structural, not prose: must not count as a dropped line.
      if (str::starts_with(line, "index ") || str::starts_with(line, "similarity index ") ||
          str::starts_with(line, "dissimilarity index ")) {
        continue;
      }
      if (std::optional<std::string_view> from = str::strip_prefix(line, "rename from ")) {
        e.rename_from = dequote(*from);
        continue;
      }
      if (std::optional<std::string_view> to = str::strip_prefix(line, "rename to ")) {
        e.name = dequote(*to);
        const std::string from = e.rename_from ? *e.rename_from : std::string();
        e.rename_from.reset();
        e.notes.push_back(fmt::format("renamed from {}", from));
        continue;
      }
      if (std::optional<std::string_view> from = str::strip_prefix(line, "copy from ")) {
        e.rename_from = dequote(*from);
        continue;
      }
      if (std::optional<std::string_view> to = str::strip_prefix(line, "copy to ")) {
        e.name = dequote(*to);
        const std::string from = e.rename_from ? *e.rename_from : std::string();
        e.rename_from.reset();
        e.notes.push_back(fmt::format("copied from {}", from));
        continue;
      }
      if (str::starts_with(line, "old mode ") || str::starts_with(line, "new mode ")) {
        bool held = false;
        for (const std::string& n : e.notes) {
          if (n == "mode changed") {
            held = true;
            break;
          }
        }
        if (!held) {
          e.notes.push_back("mode changed");
          continue;
        }
      }
      // Without these two arms, a hunkless empty-file section has no
      // changes and no notes and would vanish at flush.
      if (str::starts_with(line, "new file mode ")) {
        e.notes.push_back("new file");
        continue;
      }
      if (str::starts_with(line, "deleted file mode ")) {
        e.notes.push_back("deleted");
        continue;
      }
    }

    // Rule 3b: GNU diff's per-file command echo (`diff -ru X Y`, printed
    // whenever it compares directories) marks a `diff -r` stream. Such
    // a stream carries no prose, so a column-0 line rule 9 already
    // dropped before this echo was a fact it could not read. hg's echo
    // (`diff -r <rev> -r <rev> <file>`) is the same mark, and it is
    // what closes an `hg export` message region — every hg file,
    // binary ones included, gets one.
    // Keyed on `diff -`: every echo carries an option (`-u`, `-r`,
    // `--recursive`; hg's `-r`), and a commit body line that starts
    // with `diff ` under `--format=%B` does not.
    if (str::starts_with(line, "diff -") && (!in_mbox_message || is_hg_echo(line))) {
      if (is_hg_echo(line)) {
        hg_stream = true;
        // The region this echo closes reached its body.
        region_reached_body = true;
      } else {
        gnu_roots = true;
        gnu_stream = true;
      }
      gnu_diff_r = true;
      in_mbox_message = false;
      in_hg_message = false;
      continue;
    }

    // Rule 3c: svn's `Index: <path>` opens a file section (its `===`
    // rule and `svn:mime-type = …` lines are prose; the header pair or
    // a `diff --git` line that follows names it again). An `Index:`
    // section that closes with nothing parsed is either a copy/move
    // target svn has nothing to show for — `(no content)` — or, when a
    // column-0 line was dropped inside it, a file svn described in
    // words the parser did not read → `None`.
    {
      std::optional<std::string_view> path = str::strip_prefix(line, "Index: ");
      if (path && !in_mbox_message) {
        if (!flush(entries, current)) return std::nullopt;
        FileEntry e;
        e.name = std::string(*path);
        e.prefixes = std::make_pair(std::string(), std::string());
        e.from_index = true;
        current = std::move(e);
        continue;
      }
    }

    // Rule 4: `--- X` + `+++ Y` header pair.
    if (std::optional<std::string_view> minus_line = str::strip_prefix(line, "--- ")) {
      std::optional<std::string> next_view;
      std::optional<std::string_view> next;
      if (i < lines.size()) {
        next_view = structural(lines[i]);
        next = std::string_view(*next_view);
      }
      std::optional<std::string_view> plus_opt;
      if (next) plus_opt = str::strip_prefix(*next, "+++ ");
      if (plus_opt) {
        const std::string_view plus_line = *plus_opt;
        // A pair must be followed by a hunk header — every real
        // producer emits one, git included (`---`/`+++` only ever
        // precede the first `@@`). Without this gate a stray marked
        // pair (a lying budget's leftovers) would be consumed as a
        // phantom header and its two lines lost; gated, it falls
        // through to rule 8 instead.
        bool opens_hunk = false;
        if (i + 1 < lines.size()) {
          const std::string ahead = structural(lines[i + 1]);
          opens_hunk = str::starts_with(ahead, "@@");
        }
        if (opens_hunk) {
          const std::string_view minus = strip_timestamp(*minus_line);
          const std::string_view plus = strip_timestamp(plus_line);
          // A binary section never has a pair: a pair after one is
          // another producer's next file, not a rename in place.
          if (current && current->header_only()) {
            bool binary = false;
            for (const std::string& n : current->notes) {
              if (n == "binary") {
                binary = true;
                break;
              }
            }
            if (binary) {
              if (!flush(entries, current)) return std::nullopt;
            }
          }
          if (gnu_roots && !hg_stream) {
            // The roots GNU diff was given, for `Only in` (rule 6).
            const std::string x = dequote(minus);
            const std::string y = dequote(plus);
            record_gnu_roots(gnu_root_set, x, y);
          }
          if (current && current->header_only()) {
            FileEntry& e = *current;
            // `rename to`/`copy to` is git's exact path; the pair
            // under `--no-prefix` would re-derive it wrongly.
            bool named_exactly = false;
            for (const std::string& n : e.notes) {
              if (str::starts_with(n, "renamed from ") || str::starts_with(n, "copied from ")) {
                named_exactly = true;
                break;
              }
            }
            if (!named_exactly) {
              std::optional<std::pair<std::string_view, std::string_view>> p;
              if (e.prefixes) {
                p = std::make_pair(std::string_view(e.prefixes->first),
                                   std::string_view(e.prefixes->second));
              }
              e.name = header_name(minus, plus, p);
            }
          } else {
            if (!flush(entries, current)) return std::nullopt;
            // A pair on its own after a GNU echo names files
            // under the roots diff was given — `a`/`b` there
            // are directories; hg (and a bare pair) prefix.
            std::optional<std::pair<std::string_view, std::string_view>> p;
            if (gnu_roots && !hg_stream) p = std::make_pair(std::string_view(""), std::string_view(""));
            FileEntry e;
            e.name = header_name(minus, plus, p);
            if (p) e.prefixes = std::make_pair(std::string(), std::string());
            current = std::move(e);
          }
          in_mbox_message = false;
          in_hg_message = false;
          region_reached_body = true;
          i += 1;  // consume the `+++` line too
          continue;
        }
      }
    }

    // Rule 5: hunk header.
    if (str::starts_with(line, "@@")) {
      std::optional<std::pair<std::vector<size_t>, size_t>> parsed = parse_hunk_header(line);
      if (parsed && current) {
        current->saw_hunk = true;
        HunkBudget h;
        h.old_left = parsed->first;
        h.new_left = parsed->second;
        h.marked = 0;
        // `@@ -0,0 +0,0 @@` closes before it opens.
        if (!h.exhausted()) {
          hunk = std::move(h);
        }
        continue;
      }
      if (parsed) continue;  // quoted hunk in prose, no file section
      if (current) return std::nullopt;
      continue;
    }

    // Rule 6: file-level facts outside hunks, suppressed in mbox prose
    // (an hg message region keeps them live: hg emits nothing that
    // needs suppressing, and losing a fact outranks a phantom entry;
    // git's own `Submodule` fact is admitted in strict shape: `git
    // format-patch --submodule=log` puts it where a file section
    // would go, and no prose line ends in `<hex>..<hex>:`).
    if (!in_mbox_message || in_hg_message || is_submodule_range(line)) {
      if (std::optional<std::string_view> rest_opt = str::strip_prefix(line, "Only in ")) {
        const std::string_view rest = *rest_opt;
        // GNU diff's separator is the `: ` right after the
        // directory; a filename may carry its own. The directory is
        // echoed as given (`diff -ru g1/ g2/` → `Only in g1/:`), and
        // diffutils >= 3.11 shell-quotes both parts — a quoted
        // directory may itself contain `: `, so the split follows
        // the quoting when there is any.
        // Bare (diffutils 3.10) with more than one `: `: the root
        // the stream already named wins over the first `: `.
        std::optional<std::pair<std::string_view, std::string_view>> split;
        const std::optional<size_t> wl = shell_word_len(rest);
        if (wl && str::starts_with(rest.substr(*wl), ": ")) {
          split = std::make_pair(rest.substr(0, *wl), rest.substr(*wl + 2));
        } else {
          for (const size_t p : str::match_indices(rest, ": ")) {
            const std::string_view dir = rest.substr(0, p);
            bool hit = false;
            for (const std::string& r : gnu_root_set) {
              if (r == str::trim_end_matches(dir, '/')) {
                hit = true;
                break;
              }
            }
            if (hit) {
              split = std::make_pair(dir, rest.substr(p + 2));
              break;
            }
          }
          if (!split) split = str::split_once(rest, ": "sv);
        }
        if (split) {
          const std::string dir = unquote_shell(split->first);
          const std::string name =
              fmt::format("{}/{}", str::trim_end_matches(dir, '/'), unquote_shell(split->second));
          if (!flush(entries, current)) return std::nullopt;
          FileEntry e;
          e.name = name;
          e.notes = std::vector<std::string>{"only in one side"};
          entries.push_back(std::move(e));
          gnu_diff_r = true;
          gnu_stream = true;
          continue;
        }
      }
      // `diff` without `-r` on two directories: informational, no file.
      if (str::starts_with(line, "Common subdirectories: ")) {
        gnu_diff_r = true;
        gnu_stream = true;
        continue;
      }
      // hg's binary fact, which follows its own `diff -r` echo.
      {
        std::optional<std::string_view> path;
        if (std::optional<std::string_view> r = str::strip_prefix(line, "Binary file ")) {
          path = str::strip_suffix(*r, " has changed");
        }
        if (path) {
          if (!flush(entries, current)) return std::nullopt;
          FileEntry e;
          e.name = std::string(*path);
          e.notes = std::vector<std::string>{"binary"};
          entries.push_back(std::move(e));
          continue;
        }
      }
      // Standalone GNU `diff -r` forms; the git `Binary files` form
      // attaches to its open `diff --git` section in the
      // extended-header block above. `-s` reports identical files and
      // `-q` differing ones by the same `X and Y` shape.
      std::optional<std::pair<std::string_view, std::string_view>> fact;
      for (const auto& arm : {std::make_tuple("Binary files ", " differ", "binary"),
                              std::make_tuple("Files ", " are identical", "identical"),
                              std::make_tuple("Files ", " differ", "differs")}) {
        std::optional<std::string_view> pair = between(line, std::get<0>(arm), std::get<1>(arm));
        if (pair) {
          fact = std::make_pair(*pair, std::string_view(std::get<2>(arm)));
          break;
        }
      }
      if (fact) {
        const std::string_view pair = fact->first;
        const std::string_view note = fact->second;
        // `diff -r` names X and Y as the same path under two roots
        // (`.` and `../new`, `src/old` and `src/new`), so the ` and `
        // at the X/Y boundary is the one where the sides share the
        // longest tail at a `/` boundary — a filename containing
        // ` and ` is then not split. diffutils >= 3.11 shell-quotes
        // these names, so each side is decoded first. The roots are
        // directories GNU diff was given, never prefixes: nothing is
        // stripped, which matches the sibling header pairs.
        std::optional<std::pair<std::string, std::string>> xy;
        std::optional<size_t> best_n;
        for (const size_t p : str::match_indices(pair, " and ")) {
          const std::string x = unquote_shell(pair.substr(0, p));
          const std::string y = unquote_shell(pair.substr(p + 5));
          const std::optional<size_t> n = shared_tail(x, y);
          if (!n) continue;
          // `max_by_key`: the LAST maximum wins.
          if (!best_n || *n >= *best_n) {
            best_n = *n;
            xy = std::make_pair(std::move(x), std::move(y));
          }
        }
        if (!xy) {
          if (std::optional<std::pair<std::string_view, std::string_view>> r =
                  str::rsplit_once(pair, " and "sv)) {
            xy = std::make_pair(unquote_shell(r->first), unquote_shell(r->second));
          }
        }
        std::string x, y;
        if (xy) {
          x = xy->first;
          y = xy->second;
        } else {
          x = std::string(pair);
          y = std::string(pair);
        }
        record_gnu_roots(gnu_root_set, x, y);
        const std::string name =
            header_name(x, y, std::make_pair(std::string_view(""), std::string_view("")));
        if (!flush(entries, current)) return std::nullopt;
        FileEntry e;
        e.name = name;
        e.notes = std::vector<std::string>{std::string(note)};
        entries.push_back(std::move(e));
        gnu_diff_r = true;
        gnu_stream = true;
        continue;
      }
      if (std::optional<std::string_view> path = str::strip_prefix(line, "* Unmerged path ")) {
        if (!flush(entries, current)) return std::nullopt;
        FileEntry e;
        e.name = std::string(*path);
        e.notes = std::vector<std::string>{"unmerged"};
        entries.push_back(std::move(e));
        continue;
      }
      if (std::optional<std::string_view> rest_opt = str::strip_prefix(line, "Submodule ")) {
        const std::string_view rest = *rest_opt;
        // `Submodule <path> contains [untracked and ]modified content`
        // (a dirty submodule, no sha range) or `Submodule <path>
        // <a>..<b> (<how>):` — the LAST token holding `..` is the
        // range, so a path containing `..` keeps its name. Only the
        // path belongs in the name slot.
        std::optional<std::pair<std::string, std::string>> fact2;
        if (std::optional<std::pair<std::string_view, std::string_view>> r =
                str::rsplit_once(rest, " contains "sv)) {
          if (str::ends_with(r->second, " content")) {
            fact2 = std::make_pair(std::string(r->first), std::string(r->second));
          }
        }
        if (!fact2) {
          const std::vector<std::string_view> toks = str::split(rest, ' ');
          std::optional<size_t> pos;
          for (size_t k = toks.size(); k-- > 0;) {
            if (str::contains(toks[k], "..")) {
              pos = k;
              break;
            }
          }
          if (pos && *pos > 0) {
            // The range and its direction qualifier —
            // `(rewind)`, `(new submodule)` — are the
            // fact: keep them in the note.
            std::vector<std::string_view> range_toks(toks.begin() + static_cast<ptrdiff_t>(*pos),
                                                     toks.end());
            std::string range = str::join(range_toks, " ");
            range = std::string(str::trim_end_matches(range, ':'));
            range = str::replace(range, "(", "");
            range = str::replace(range, ")", "");
            std::vector<std::string_view> name_toks(toks.begin(),
                                                    toks.begin() + static_cast<ptrdiff_t>(*pos));
            fact2 = std::make_pair(str::join(name_toks, " "), range);
          }
        }
        if (fact2) {
          const std::string name = fact2->first;
          const std::string what = fact2->second;
          if (!flush(entries, current)) return std::nullopt;
          // A submodule both dirty and moved gets two lines; one
          // path, one entry.
          bool folded = false;
          if (!entries.empty()) {
            FileEntry& prev = entries.back();
            if (prev.name == name && prev.changes.empty() && !prev.notes.empty() &&
                prev.notes.front() == "submodule") {
              prev.notes.push_back(what);
              folded = true;
            }
          }
          if (!folded) {
            FileEntry e;
            e.name = name;
            e.notes = std::vector<std::string>{"submodule", what};
            entries.push_back(std::move(e));
          }
          continue;
        }
      }
    }

    // Rule 7: format-patch signature separator, only in mbox streams.
    if (seen_mbox_from && (line == "--" || line == "-- ")) {
      continue;
    }

    // Rule 8: content outside any hunk → stale budget, fall back. Only
    // the mbox message region is exempt, and only up to format-patch's
    // diffstat: past it nothing but diffstat precedes the file header,
    // so a marked line there — like one in the stream-start prologue —
    // is a truncated or hand-edited stream's lost content. Before the
    // diffstat, and in a `--no-stat` region that has none, the exemption
    // is provisional: the region's close settles it by shape.
    if (str::starts_with(line, '+') || str::starts_with(line, '-')) {
      if (!in_mbox_message || past_diffstat) {
        // `git log --stat -p` / `git show --stat -p` put a bare
        // `---` between the message and the diffstat; the indented
        // ` <path> | N +-` (or ` N files changed`) line right after
        // it is the tell, and lost content never looks like that.
        bool stat_follows = false;
        if (line == "---" && i < lines.size()) {
          const std::string n = structural(lines[i]);
          stat_follows = MBOX_DIFFSTAT_RE().is_match(n) ||
                         (str::starts_with(n, ' ') && str::contains(n, " file") &&
                          str::contains(n, " changed"));
        }
        if (stat_follows) {
          continue;
        }
        // `git log --numstat -p` puts `-<TAB>-<TAB><path>` rows
        // (binary files) before the diff; lost content never
        // carries that tab-separated count shape.
        if (str::starts_with(line, "-\t-\t")) {
          continue;
        }
        return std::nullopt;
      }
      region_exempt_nonprose = region_exempt_nonprose || !MARKED_PROSE_RE().is_match(line);
    }

    // Rule 9: prose. A diffstat line in the mbox message region ends
    // rule 8's tolerance.
    if (in_mbox_message && MBOX_DIFFSTAT_RE().is_match(line)) {
      past_diffstat = true;
    }
    // In a GNU `diff -r` stream there is no prose: GNU diff translates
    // `Only in` and `Binary files` (git does not) and has facts no arm
    // reads (`File X is a fifo …`, `Symbolic links X and Y differ`), so
    // a column-0 line dropped here is a fact, and dropping it would lose
    // a whole file silently. Until the stream is known to be GNU's,
    // remember that a drop happened — wherever it happened: GNU sorts
    // its output, so an entry may well have parsed before it.
    if (!in_mbox_message && !line.empty() && !str::starts_with(line, ' ')) {
      if (gnu_diff_r) {
        return std::nullopt;
      }
      dropped_line = true;
      // Rule 3c: words inside an open, still-empty `Index:` section
      // (its `===` rule is not words).
      if (current && current->from_index && current->is_empty()) {
        bool all_eq = true;
        for (char ch : line) {
          if (ch != '=') {
            all_eq = false;
            break;
          }
        }
        current->unread = current->unread || !all_eq;
      }
    }
  }

  // Budget owed at EOF.
  if (hunk) {
    return std::nullopt;
  }
  // Rule 9: the stream turned out to be GNU diff's after a column-0 line
  // had already been dropped — a fact the parser could not read.
  if (gnu_stream && dropped_line) {
    return std::nullopt;
  }
  // Rule 8's shape check: end of stream closes the last message region.
  if (region_exempt_nonprose && !region_reached_body) {
    return std::nullopt;
  }
  if (!flush(entries, current)) return std::nullopt;

  if (entries.empty()) {
    // Nothing recognizable as a diff (plain text, --stat output, empty
    // input): pass through rather than emitting nothing.
    return std::nullopt;
  }

  std::vector<std::string> out;
  for (const FileEntry& e : entries) {
    std::string label;
    if (e.notes.empty()) {
      label = fmt::format("[file] {} (+{} -{})", e.name, e.added, e.removed);
    } else if (e.changes.empty()) {
      label = fmt::format("[file] {} ({})", e.name, str::join(e.notes, ", "));
    } else {
      label = fmt::format("[file] {} ({}) (+{} -{})", e.name, str::join(e.notes, ", "), e.added,
                         e.removed);
    }
    out.push_back(label);
    // Column 0: anchored greps (`^[+-]`) must match these. (Holds for
    // uncoloured input; a `--color` stream's body lines are its own
    // bytes and open with git's colour escape — fidelity outranks it.)
    for (const std::string& c : e.changes) out.push_back(c);
  }
  return str::join(out, "\n");
}

std::optional<std::string> condense_stdin(std::string_view bytes) {
  if (!str::is_valid_utf8(bytes)) return std::nullopt;
  // PowerShell 5.1's `>` writes a BOM; without this the first `diff
  // --git` line is prose and a binary first section names itself wrong.
  std::string_view input = bytes;
  if (std::optional<std::string_view> stripped = str::strip_prefix(input, "\uFEFF")) input = *stripped;
  std::optional<std::string> condensed = condense_unified_diff_strict(input);
  if (!condensed) return std::nullopt;
  if (core::tracking::estimate_tokens(*condensed) <= core::tracking::estimate_tokens(input)) {
    return condensed;
  }
  return std::nullopt;
}

}  // namespace detail

}  // namespace rtk::cmds::git::diff_cmd
