//! Reads source files with optional language-aware filtering to strip boilerplate.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"
#include "core/filter.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::system::read {

rtk::Result<rtk::Unit> run(const rtk::Path& file, rtk::core::filter::FilterLevel level,
                           std::optional<size_t> max_lines, std::optional<size_t> head_lines,
                           std::optional<size_t> tail_lines, bool line_numbers, uint8_t verbose);

rtk::Result<rtk::Unit> run_stdin(rtk::core::filter::FilterLevel level,
                                 std::optional<size_t> max_lines,
                                 std::optional<size_t> head_lines,
                                 std::optional<size_t> tail_lines, bool line_numbers,
                                 uint8_t verbose);

/// The tracked command for reading `file`, with the path quoted as one word.
std::string cat_label(const rtk::Path& file);

namespace detail {

// test-visible: private in Rust
std::string format_with_line_numbers(std::string_view content);

// test-visible: private in Rust
/// The raw side `timer.track` compares the shown output against.
///
/// `--max-lines`, `--head-lines` and `--tail-lines` are the user choosing to
/// see less of the file, not rtk compressing it, so a window the output was
/// cut to is applied to the baseline as well. Without this, one windowed read
/// of a large file books the whole unshown remainder as a saving.
///
/// The baseline must describe the same span as what was printed, or the row
/// books a saving that never happened (or a negative one). Three cases, in
/// order:
///
/// 1. `shown` is `raw` itself (`never_worse` fell back to the unfiltered
///    content): nothing was compressed, the baseline is what was shown.
/// 2. The window removed nothing from the filtered content (`window_cut` is
///    false, which covers the no-window read): the user would have read the
///    whole file, so the baseline is `raw` and the saving is the filter's.
/// 3. The window did cut: the baseline is the raw content cut to the same
///    window (`windowed_raw`), never smaller than `shown`, so a row cannot go
///    negative when the two sides truncate differently.
///
/// The windowed baseline is only ever recorded, never printed.
///
/// Rust returns `Cow<'a, str>`, borrowed from `raw` or `shown` in the first two cases; the
/// std::string returned here is that same text, owned.
std::string tracking_baseline(std::string_view raw, std::string_view shown, bool window_cut,
                              const std::function<std::string()>& windowed_raw);

// test-visible: private in Rust
/// The raw content cut to the window the output was cut to, formatted the
/// way the output was: the baseline of case 3 in [`tracking_baseline`].
std::string windowed_raw(std::string_view content, std::optional<size_t> max_lines,
                         std::optional<size_t> head_lines, std::optional<size_t> tail_lines,
                         bool line_numbers);

// test-visible: private in Rust
std::string apply_line_window(std::string_view content, std::optional<size_t> max_lines,
                              std::optional<size_t> head_lines,
                              std::optional<size_t> tail_lines);

// test-visible: private in Rust
/// How much is pulled from the file at a time. Only the lines asked for are ever read, so the
/// chunk bounds how far past the `n`th newline that read can reach.
inline constexpr size_t READ_CHUNK = 8192;

// test-visible: private in Rust
/// The first `n` newline-terminated lines of `file`, read in chunks and stopped at the `n`th
/// newline so an endless source is never read past what was asked for. Short input, or input
/// whose last line is unterminated, comes back whole, matching [`head_window`].
///
/// Only the unfiltered head window is served this way. A filter level or `--line-numbers`
/// still needs the file whole -- `--tail-lines` inherently so -- and none of those is reachable
/// from a `head` rewrite, which is what made this path the one that had to stop early.
rtk::Result<std::string> read_head_lines(const rtk::Path& file, size_t n);

// test-visible: private in Rust
/// First `n` lines, sliced on byte offsets rather than round-tripped through
/// `lines()`, so CRLF endings and an unterminated final line survive verbatim.
/// `\n` is ASCII, so valid UTF-8 input also stays valid after slicing.
std::string_view head_window(std::string_view content, size_t n);

// test-visible: private in Rust
/// Last `n` lines, byte-sliced for the same fidelity reasons as `head_window`.
/// A trailing newline terminates the final line instead of starting a new one,
/// so it is excluded before counting separators backwards — otherwise `n` would
/// select one line too few for newline-terminated input.
std::string_view tail_window(std::string_view content, size_t n);

// test-visible: private in Rust
/// The slice to write out verbatim, or `None` when a later step needs a `&str`:
/// a filter level, line numbers, or `--max-lines` (counted on filtered text).
/// Head and tail windows slice on byte offsets, so they stay here, and so does a
/// plain read — that is what lets `rtk read` handle a file or a stdin stream that
/// is not valid UTF-8.
///
/// Rust returns `Option<&[u8]>`; the slice is `std::optional<std::string_view>`, nullopt for
/// `None` and an empty view (never a null pointer) for `Some(&[])`.
std::optional<std::string_view> raw_byte_window(std::string_view content,
                                                rtk::core::filter::FilterLevel level,
                                                std::optional<size_t> max_lines,
                                                std::optional<size_t> head_lines,
                                                std::optional<size_t> tail_lines,
                                                bool line_numbers);

// test-visible: private in Rust
std::optional<std::string_view> byte_line_window(std::string_view content,
                                                 std::optional<size_t> head_lines,
                                                 std::optional<size_t> tail_lines);

}  // namespace detail

}  // namespace rtk::cmds::system::read
