//! Reads source files with optional language-aware filtering to strip boilerplate.

#include "cmds/system/read.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/shell.hpp"
#include "core/tracking.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <memory>
#include <optional>

namespace rtk::cmds::system::read {

using rtk::core::filter::FilterLevel;
using rtk::core::filter::Language;

namespace {

/// `format!("{:?}", lang)`: Rust's derive prints the bare variant name.
std::string debug_language(Language lang) {
  switch (lang) {
    case Language::Rust:
      return "Rust";
    case Language::Python:
      return "Python";
    case Language::JavaScript:
      return "JavaScript";
    case Language::TypeScript:
      return "TypeScript";
    case Language::Go:
      return "Go";
    case Language::C:
      return "C";
    case Language::Cpp:
      return "Cpp";
    case Language::Java:
      return "Java";
    case Language::Ruby:
      return "Ruby";
    case Language::Shell:
      return "Shell";
    case Language::Data:
      return "Data";
    case Language::Unknown:
      return "Unknown";
  }
  return "Unknown";
}

}  // namespace

rtk::Result<rtk::Unit> run(const rtk::Path& file, FilterLevel level,
                           std::optional<size_t> max_lines, std::optional<size_t> head_lines,
                           std::optional<size_t> tail_lines, bool line_numbers, uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("Reading: {} (filter: {})", file.display(),
                      rtk::core::filter::to_string(level));
  }

  // `head -n N` stops as soon as it has N lines. Reading the file whole first gives the same
  // answer on a regular file and no answer at all on a device node or a FIFO nobody closes,
  // which is reachable now that `head -n N` rewrites to this.
  if (level == FilterLevel::None && !line_numbers && head_lines.has_value()) {
    std::string window = RTK_TRY(detail::read_head_lines(file, *head_lines));
    RTK_TRY_VOID(rtk::io::stdout_write_all(window).context("Failed to write line window"));
    // The user asked for these lines, so the baseline is the window itself
    // (what `head -n N` would have printed), not the rest of the file.
    std::string window_lossy = rtk::str::from_utf8_lossy(window);
    timer.track(cat_label(file), "rtk read", window_lossy, window_lossy);
    return rtk::Ok();
  }

  // Read file content
  std::string bytes = RTK_TRY(
      rtk::fs::read(file).with_context([&] { return fmt::format("Failed to read file: {}", file.display()); }));
  if (std::optional<std::string_view> window = detail::raw_byte_window(
          bytes, level, max_lines, head_lines, tail_lines, line_numbers)) {
    RTK_TRY_VOID(rtk::io::stdout_write_all(*window).context("Failed to write raw bytes"));
    // A plain or windowed raw read is the baseline too: see `tracking_baseline`.
    std::string window_lossy = rtk::str::from_utf8_lossy(*window);
    timer.track(cat_label(file), "rtk read", window_lossy, window_lossy);
    return rtk::Ok();
  }
  std::string content;
  if (!rtk::str::is_valid_utf8(bytes)) {
    return rtk::Err(rtk::Error::msg(
        fmt::format("Failed to decode file: {}", file.display())));
  }
  content = std::move(bytes);

  // Detect language from extension
  Language lang = Language::Unknown;
  if (std::optional<std::string> e = file.extension()) {
    lang = rtk::core::filter::from_extension(*e);
  }

  if (verbose > 1) {
    // Rust's `{:?}` on the enum prints the bare variant name.
    rtk::io::eprintln("Detected language: {}", debug_language(lang));
  }

  // Apply filter
  std::unique_ptr<rtk::core::filter::FilterStrategy> filter =
      rtk::core::filter::get_filter(level);
  std::string filtered = filter->filter(content, lang);

  // Safety: if filter emptied a non-empty file, fall back to raw content
  if (rtk::str::trim(filtered).empty() && !rtk::str::trim(content).empty()) {
    rtk::io::eprintln(
        "rtk: warning: filter produced empty output for {} ({} bytes), showing raw content",
        file.display(), content.size());
    filtered = content;
  }

  if (verbose > 0) {
    size_t original_lines = rtk::str::lines(content).size();
    size_t filtered_lines = rtk::str::lines(filtered).size();
    double reduction =
        original_lines > 0
            ? (static_cast<double>(original_lines - filtered_lines) /
               static_cast<double>(original_lines)) *
                  100.0
            : 0.0;
    rtk::io::eprintln("Lines: {} -> {} ({:.1f}% reduction)", original_lines, filtered_lines,
                      reduction);
  }

  std::string windowed = detail::apply_line_window(filtered, max_lines, head_lines, tail_lines);
  bool window_cut = windowed != filtered;
  filtered = windowed;

  std::string raw;
  std::string rtk_output;
  if (line_numbers) {
    raw = detail::format_with_line_numbers(content);
    rtk_output = detail::format_with_line_numbers(filtered);
  } else {
    raw = content;
    rtk_output = filtered;
  }
  std::string_view shown = rtk::core::guard::never_worse(raw, rtk_output);
  rtk::io::print("{}", shown);
  timer.track(
      cat_label(file), "rtk read",
      detail::tracking_baseline(raw, shown, window_cut, [&] {
        return detail::windowed_raw(content, max_lines, head_lines, tail_lines, line_numbers);
      }),
      shown);
  return rtk::Ok();
}

rtk::Result<rtk::Unit> run_stdin(FilterLevel level, std::optional<size_t> max_lines,
                                 std::optional<size_t> head_lines,
                                 std::optional<size_t> tail_lines, bool line_numbers,
                                 uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("Reading from stdin (filter: {})", rtk::core::filter::to_string(level));
  }

  // Read from stdin
  std::string bytes = RTK_TRY(rtk::io::stdin_read_to_end().context("Failed to read from stdin"));
  if (std::optional<std::string_view> window = detail::raw_byte_window(
          bytes, level, max_lines, head_lines, tail_lines, line_numbers)) {
    RTK_TRY_VOID(rtk::io::stdout_write_all(*window).context("Failed to write raw bytes"));
    std::string window_lossy = rtk::str::from_utf8_lossy(*window);
    timer.track("cat - (stdin)", "rtk read -", window_lossy, window_lossy);
    return rtk::Ok();
  }
  std::string content;
  if (!rtk::str::is_valid_utf8(bytes)) {
    return rtk::Err(rtk::Error::msg("Failed to decode stdin"));
  }
  content = std::move(bytes);

  // No file extension, so use Unknown language
  Language lang = Language::Unknown;

  if (verbose > 1) {
    rtk::io::eprintln("Language: {} (stdin has no extension)", debug_language(lang));
  }

  // Apply filter
  std::unique_ptr<rtk::core::filter::FilterStrategy> filter =
      rtk::core::filter::get_filter(level);
  std::string filtered = filter->filter(content, lang);

  if (verbose > 0) {
    size_t original_lines = rtk::str::lines(content).size();
    size_t filtered_lines = rtk::str::lines(filtered).size();
    double reduction =
        original_lines > 0
            ? (static_cast<double>(original_lines - filtered_lines) /
               static_cast<double>(original_lines)) *
                  100.0
            : 0.0;
    rtk::io::eprintln("Lines: {} -> {} ({:.1f}% reduction)", original_lines, filtered_lines,
                      reduction);
  }

  std::string windowed = detail::apply_line_window(filtered, max_lines, head_lines, tail_lines);
  bool window_cut = windowed != filtered;
  filtered = windowed;

  std::string raw;
  std::string rtk_output;
  if (line_numbers) {
    raw = detail::format_with_line_numbers(content);
    rtk_output = detail::format_with_line_numbers(filtered);
  } else {
    raw = content;
    rtk_output = filtered;
  }
  std::string_view shown = rtk::core::guard::never_worse(raw, rtk_output);
  rtk::io::print("{}", shown);

  timer.track(
      "cat - (stdin)", "rtk read -",
      detail::tracking_baseline(raw, shown, window_cut, [&] {
        return detail::windowed_raw(content, max_lines, head_lines, tail_lines, line_numbers);
      }),
      shown);
  return rtk::Ok();
}

/// The tracked command for reading `file`, with the path quoted as one word.
std::string cat_label(const rtk::Path& file) {
  return fmt::format("cat {}", rtk::core::shell::quote_word(file.to_string_lossy()));
}

namespace detail {

std::string format_with_line_numbers(std::string_view content) {
  std::vector<std::string_view> lines = rtk::str::lines(content);
  size_t width = fmt::format("{}", lines.size()).size();
  std::string out;
  for (size_t i = 0; i < lines.size(); i++) {
    out += fmt::format("{:>{}}\t{}\n", i + 1, width, lines[i]);
  }
  return out;
}

std::string tracking_baseline(std::string_view raw, std::string_view shown, bool window_cut,
                              const std::function<std::string()>& windowed_raw) {
  if (shown == raw || !window_cut) {
    return std::string(raw);
  }
  std::string windowed = windowed_raw();
  if (rtk::core::tracking::estimate_tokens(windowed) <
      rtk::core::tracking::estimate_tokens(shown)) {
    return std::string(shown);
  }
  return windowed;
}

std::string windowed_raw(std::string_view content, std::optional<size_t> max_lines,
                         std::optional<size_t> head_lines, std::optional<size_t> tail_lines,
                         bool line_numbers) {
  std::string windowed = apply_line_window(content, max_lines, head_lines, tail_lines);
  if (line_numbers) {
    return format_with_line_numbers(windowed);
  }
  return windowed;
}

std::string apply_line_window(std::string_view content, std::optional<size_t> max_lines,
                              std::optional<size_t> head_lines,
                              std::optional<size_t> tail_lines) {
  if (std::optional<std::string_view> window = byte_line_window(content, head_lines, tail_lines)) {
    return rtk::str::from_utf8_lossy(*window);
  }

  if (max_lines.has_value()) {
    return rtk::core::filter::smart_truncate(content, *max_lines);
  }

  return std::string(content);
}

rtk::Result<std::string> read_head_lines(const rtk::Path& file, size_t n) {
  rtk::fs::File handle = RTK_TRY(rtk::fs::open(file).with_context(
      [&] { return fmt::format("Failed to read file: {}", file.display()); }));
  std::string window;
  std::array<char, READ_CHUNK> chunk{};
  size_t seen = 0;
  while (seen < n) {
    // `handle.read(&mut chunk)`: compat's File exposes the descriptor, and a full
    // read_to_end would defeat the point of stopping at the `n`th newline.
    ssize_t read = ::read(handle.fd(), chunk.data(), chunk.size());
    if (read < 0) {
      // `fs::read`, which this replaces, retries this itself; a bare `read` does not,
      // and turning a signal into a failed read would lose the window entirely.
      if (errno == EINTR) {
        continue;
      }
      return rtk::Err(rtk::Error::from_errno(errno).context(
          fmt::format("Failed to read file: {}", file.display())));
    }
    size_t bytes_read = static_cast<size_t>(read);
    if (bytes_read == 0) {
      break;
    }
    for (size_t index = 0; index < bytes_read; index++) {
      char byte = chunk[index];
      window.push_back(byte);
      if (byte == '\n') {
        seen += 1;
        if (seen == n) {
          break;
        }
      }
    }
  }
  return window;
}

std::string_view head_window(std::string_view content, size_t n) {
  if (n == 0) {
    return std::string_view();
  }
  size_t seen = 0;
  for (size_t idx = 0; idx < content.size(); idx++) {
    if (content[idx] == '\n') {
      seen += 1;
      if (seen == n) {
        return content.substr(0, idx + 1);
      }
    }
  }
  return content;
}

std::string_view tail_window(std::string_view content, size_t n) {
  if (n == 0) {
    return std::string_view();
  }
  size_t search_end = content.empty() ? 0 : (content.back() == '\n' ? content.size() - 1 : content.size());
  size_t seen = 0;
  for (size_t index = search_end; index > 0; index--) {
    size_t idx = index - 1;
    if (content[idx] == '\n') {
      seen += 1;
      if (seen == n) {
        return content.substr(idx + 1);
      }
    }
  }
  return content;
}

std::optional<std::string_view> raw_byte_window(std::string_view content, FilterLevel level,
                                                std::optional<size_t> max_lines,
                                                std::optional<size_t> head_lines,
                                                std::optional<size_t> tail_lines,
                                                bool line_numbers) {
  if (level != FilterLevel::None || line_numbers) {
    return std::nullopt;
  }
  if (std::optional<std::string_view> window = byte_line_window(content, head_lines, tail_lines)) {
    return window;
  }
  if (!max_lines.has_value()) {
    return content;
  }
  return std::nullopt;
}

std::optional<std::string_view> byte_line_window(std::string_view content,
                                                 std::optional<size_t> head_lines,
                                                 std::optional<size_t> tail_lines) {
  if (head_lines.has_value()) {
    return head_window(content, *head_lines);
  } else {
    if (tail_lines.has_value()) {
      return tail_window(content, *tail_lines);
    }
    return std::nullopt;
  }
}

}  // namespace detail

}  // namespace rtk::cmds::system::read
