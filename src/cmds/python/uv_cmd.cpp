//! Filters `uv run` output while preserving uv-managed environment semantics.
//!
//! `uv run` executes arbitrary programs, so on success its stdout and stderr are
//! the signal the caller asked for and are passed through unchanged. Collapsing a
//! successful run to a summary would discard the program's result with no way to
//! recover it. uv is silent unless it resolves or installs, so its own chatter is
//! left alone rather than stripped: suppressing it would also erase it from the
//! tee file, breaking recovery.
#include "cmds/python/uv_cmd.hpp"

#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"
#include "text/lib.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::python::uv_cmd {

namespace detail {

const rtk::Regex& PYTHON_FRAME_RE() {
  static const rtk::Regex re(R"(^\s*File ".*", line \d+.*$)");
  return re;
}
const rtk::Regex& PYTHON_EXCEPTION_RE() {
  static const rtk::Regex re(R"(^\s*[A-Za-z_][A-Za-z0-9_.]*(?:Error|Exception):)");
  return re;
}
const rtk::Regex& JS_FRAME_RE() {
  static const rtk::Regex re(R"(^\s*at .+:\d+:\d+.*$)");
  return re;
}
const std::vector<rtk::Regex>& ERROR_START_PATTERNS() {
  static const std::vector<rtk::Regex> patterns = {
      rtk::Regex(R"((?i)\berror\b)"),
      rtk::Regex(R"((?i)\bfailed\b)"),
      rtk::Regex(R"((?i)\bfailure\b)"),
      rtk::Regex(R"((?i)\bexception\b)"),
      rtk::Regex(R"((?i)\bpanic\b)"),
      rtk::Regex(R"((?i)\bwarn(?:ing)?\b)"),
      rtk::Regex(R"((?i)\bassert(?:ion)?\b)"),
      rtk::Regex(R"(^\s*FAILED\b)"),
      rtk::Regex(R"(^\s*ERROR\b)"),
      rtk::Regex(R"(^\s*E\s+)"),
      rtk::Regex(R"(^\s*Caused by:)"),
      rtk::Regex(R"(^\s*note:)"),
      rtk::Regex(R"(^\s*help:)"),
  };
  return patterns;
}

namespace {

constexpr size_t MAX_ERROR_CONTINUATION_LINES = rtk::core::truncate::CAP_WARNINGS;
constexpr size_t MAX_FALLBACK_TAIL_LINES = rtk::core::truncate::CAP_WARNINGS;
constexpr size_t MAX_PROGRAM_LINE_CHARS = 500;

bool is_traceback_start(std::string_view line) { return rtk::str::starts_with(line, "Traceback "); }

bool is_error_start(std::string_view line) {
  if (is_traceback_start(line) || PYTHON_FRAME_RE().is_match(line) ||
      PYTHON_EXCEPTION_RE().is_match(line) || JS_FRAME_RE().is_match(line)) {
    return true;
  }

  if (rtk::str::contains(line, "No module named ")) {
    return true;
  }

  for (const rtk::Regex& pattern : ERROR_START_PATTERNS()) {
    if (pattern.is_match(line)) {
      return true;
    }
  }
  return false;
}

bool is_error_continuation(std::string_view line) {
  const std::string_view trimmed = rtk::str::trim(line);
  return rtk::str::starts_with(line, ' ') || rtk::str::starts_with(line, '\t') ||
         rtk::str::starts_with(trimmed, '>') || rtk::str::starts_with(trimmed, '|') ||
         rtk::str::starts_with(trimmed, "During handling of the above exception") ||
         rtk::str::starts_with(trimmed, "The above exception") ||
         rtk::str::starts_with(trimmed, "Caused by:") || rtk::str::starts_with(trimmed, "note:") ||
         rtk::str::starts_with(trimmed, "help:") || PYTHON_FRAME_RE().is_match(trimmed) ||
         PYTHON_EXCEPTION_RE().is_match(trimmed) || JS_FRAME_RE().is_match(trimmed);
}

std::vector<std::string> dedupe_preserving_order(std::vector<std::string> lines) {
  std::vector<std::string> deduped;
  for (std::string& line : lines) {
    if (deduped.empty() || deduped.back() != line) {
      deduped.push_back(std::move(line));
    }
  }
  return deduped;
}

std::pair<std::vector<std::string>, size_t> collect_traceback_block(
    const std::vector<std::string_view>& lines, size_t start_idx) {
  std::vector<std::string> block{std::string(rtk::str::trim(lines[start_idx]))};
  std::vector<std::string> frames;
  std::vector<std::string> tail;
  size_t idx = start_idx + 1;

  while (idx < lines.size()) {
    const std::string_view trimmed = rtk::str::trim(lines[idx]);
    if (trimmed.empty()) {
      break;
    }

    if (PYTHON_FRAME_RE().is_match(trimmed)) {
      frames.push_back(rtk::core::utils::truncate(trimmed, 160));
    } else {
      tail.push_back(rtk::core::utils::truncate(trimmed, 200));
    }

    idx += 1;
  }

  for (size_t at = 0; at < frames.size() && at < MAX_TRACEBACK_FRAMES; at++) {
    block.push_back(frames[at]);
  }
  if (frames.size() > MAX_TRACEBACK_FRAMES) {
    block.push_back(fmt::format("... +{} more frames", frames.size() - MAX_TRACEBACK_FRAMES));
    const std::string full_traceback =
        rtk::str::join(std::vector<std::string_view>(lines.begin() + start_idx,
                                                     lines.begin() + idx),
                       "\n");
    if (std::optional<std::string> hint =
            rtk::core::tee::force_tee_hint(full_traceback, "uv-traceback")) {
      block.push_back(fmt::format("  {}", *hint));
    }
  }

  std::vector<std::string> tail_lines;
  {
    std::vector<std::string> reversed(tail.rbegin(), tail.rend());
    const size_t take = std::min<size_t>(2, reversed.size());
    tail_lines.assign(reversed.begin(), reversed.begin() + take);
    std::reverse(tail_lines.begin(), tail_lines.end());
  }
  for (std::string& line : tail_lines) {
    block.push_back(std::move(line));
  }

  return {dedupe_preserving_order(std::move(block)), idx};
}

std::pair<std::vector<std::string>, size_t> collect_error_block(
    const std::vector<std::string_view>& lines, size_t start_idx) {
  std::vector<std::string> block{rtk::core::utils::truncate(rtk::str::trim(lines[start_idx]), 200)};
  size_t continuation_count = 0;
  size_t idx = start_idx + 1;

  while (idx < lines.size()) {
    const std::string_view line = lines[idx];
    const std::string_view trimmed = rtk::str::trim(line);

    if (trimmed.empty() || !is_error_continuation(line)) {
      break;
    }

    continuation_count += 1;
    if (continuation_count <= MAX_ERROR_CONTINUATION_LINES) {
      block.push_back(rtk::core::utils::truncate(trimmed, 200));
    }

    idx += 1;
  }

  if (continuation_count > MAX_ERROR_CONTINUATION_LINES) {
    block.push_back(fmt::format("... +{} more lines",
                                continuation_count - MAX_ERROR_CONTINUATION_LINES));
    const std::string full_block =
        rtk::str::join(std::vector<std::string_view>(lines.begin() + start_idx,
                                                     lines.begin() + idx),
                       "\n");
    if (std::optional<std::string> hint =
            rtk::core::tee::force_tee_hint(full_block, "uv-error-block")) {
      block.push_back(fmt::format("  {}", *hint));
    }
  }

  return {dedupe_preserving_order(std::move(block)), idx};
}

/// Expects ANSI-stripped input.
std::string extract_diagnostics(std::string_view clean) {
  const std::vector<std::string_view> lines = rtk::str::lines(clean);
  std::vector<std::string> selected;
  size_t i = 0;

  while (i < lines.size()) {
    const std::string_view line = lines[i];
    const std::string_view trimmed = rtk::str::trim(line);

    if (trimmed.empty()) {
      i += 1;
      continue;
    }

    if (is_traceback_start(trimmed)) {
      std::pair<std::vector<std::string>, size_t> collected =
          collect_traceback_block(lines, i);
      selected.insert(selected.end(), collected.first.begin(), collected.first.end());
      selected.push_back(std::string());
      i = collected.second;
      continue;
    }

    if (is_error_start(trimmed)) {
      std::pair<std::vector<std::string>, size_t> collected = collect_error_block(lines, i);
      selected.insert(selected.end(), collected.first.begin(), collected.first.end());
      selected.push_back(std::string());
      i = collected.second;
      continue;
    }

    i += 1;
  }

  return std::string(rtk::str::trim(rtk::str::join(selected, "\n")));
}

std::string filter_successful_run(std::string_view stdout_, std::string_view stderr_) {
  // Distinct slugs: both streams can need a tee in the same run, and tee
  // filenames are second-resolution, so a shared slug would make the second
  // write clobber the first and leave one hint pointing at the other's bytes.
  const std::string payload = program_output(stdout_, TEE_SLUG_STDOUT);
  const std::string diagnostics = program_output(stderr_, TEE_SLUG_STDERR);

  const bool payload_empty = payload.empty();
  const bool diagnostics_empty = diagnostics.empty();
  if (payload_empty && diagnostics_empty) {
    return "ok";
  }
  if (!payload_empty && diagnostics_empty) {
    return payload;
  }
  if (payload_empty && !diagnostics_empty) {
    return diagnostics;
  }
  return fmt::format("{}\n{}", payload, diagnostics);
}

}  // namespace

std::string program_output(std::string_view text, std::string_view tee_slug) {
  constexpr size_t CAP_INVENTORY = rtk::core::truncate::CAP_INVENTORY;  // `use ..::{CAP_INVENTORY}`
  const std::string clean = rtk::core::utils::strip_ansi(text);
  const std::vector<std::string_view> lines = rtk::str::lines(clean);
  std::optional<size_t> last_content;
  for (size_t at = lines.size(); at > 0; at--) {
    if (!rtk::str::trim(lines[at - 1]).empty()) {
      last_content = at - 1;
      break;
    }
  }

  if (!last_content.has_value()) {
    return std::string();
  }
  const std::vector<std::string_view> kept(lines.begin(), lines.begin() + (*last_content + 1));
  std::vector<std::string> capped;
  capped.reserve(kept.size());
  for (std::string_view line : kept) {
    capped.push_back(rtk::core::utils::truncate(line, MAX_PROGRAM_LINE_CHARS));
  }
  bool line_was_cut = false;
  for (size_t at = 0; at < capped.size() && at < kept.size(); at++) {
    if (capped[at].size() != kept[at].size()) {
      line_was_cut = true;
      break;
    }
  }

  if (capped.size() <= CAP_INVENTORY) {
    const std::string out = rtk::str::join(capped, "\n");
    if (line_was_cut) {
      if (std::optional<std::string> hint =
              rtk::core::tee::force_tee_hint(clean, tee_slug)) {
        return fmt::format("{}\n{}", out, *hint);
      }
    }
    return out;
  }

  // A program's result is usually its last line, so keep both ends.
  const size_t head = CAP_INVENTORY / 2;
  const size_t tail = CAP_INVENTORY - head;
  const size_t omitted = capped.size() - CAP_INVENTORY;

  std::string out = rtk::str::join(std::vector<std::string_view>(capped.begin(), capped.begin() + head), "\n");
  out += fmt::format("\n... ({} lines omitted)\n", omitted);
  out += rtk::str::join(std::vector<std::string_view>(capped.end() - tail, capped.end()), "\n");

  // A cut in the head region sits before the tail offset, so `tail -n +N` skips it.
  bool head_line_was_cut = false;
  for (size_t at = 0; at < head && at < kept.size(); at++) {
    if (capped[at] != kept[at]) {
      head_line_was_cut = true;
      break;
    }
  }

  std::optional<std::string> hint;
  if (head_line_was_cut) {
    hint = rtk::core::tee::force_tee_hint(clean, tee_slug);
  } else {
    hint = rtk::core::tee::force_tee_tail_hint(clean, tee_slug, head + 1);
  }

  if (hint.has_value()) {
    out += fmt::format("\n{}", *hint);
  }

  return out;
}

bool runs_unfiltered(const std::vector<std::string>& args) {
  return args.empty() || args.front() != "run" ||
         rtk::core::runner::requests_help_args("uv", args);
}

std::string filter_uv_run_output(std::string_view output, std::string_view stdout_,
                                 std::string_view stderr_, int32_t exit_code) {
  if (exit_code == 0) {
    return filter_successful_run(stdout_, stderr_);
  }

  // On failure the streams are scanned merged: a Python traceback interleaves
  // stdout and stderr, and splitting it would break frame ordering.
  const std::string clean = rtk::core::utils::strip_ansi(output);
  const std::string extracted = extract_diagnostics(clean);
  if (!extracted.empty()) {
    return extracted;
  }

  std::vector<std::string> tail;
  for (std::string_view line : rtk::str::lines(clean)) {
    const std::string_view trimmed = rtk::str::trim(line);
    if (trimmed.empty()) {
      continue;
    }
    tail.push_back(rtk::core::utils::truncate(trimmed, 200));
  }

  // The exit code already carries the failure; restating it would only add
  // tokens, so the command's own message is returned untouched.
  const size_t skip = tail.size() > MAX_FALLBACK_TAIL_LINES ? tail.size() - MAX_FALLBACK_TAIL_LINES : 0;
  return rtk::str::join(std::vector<std::string_view>(tail.begin() + skip, tail.end()), "\n");
}

}  // namespace detail

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  const std::string args_display = rtk::core::shell::display_args(args);
  const std::string original_cmd = rtk::core::shell::with_args("uv", args_display);
  const std::string rtk_cmd = rtk::core::shell::with_args("rtk uv", args_display);

  rtk::Command cmd = rtk::core::utils::resolved_command("uv");
  cmd.args(args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: {}", original_cmd);
  }

  if (detail::runs_unfiltered(args)) {
    rtk::ExitStatus status = RTK_TRY(cmd.status().context("Failed to run uv"));
    timer.track_passthrough(original_cmd, rtk::core::tracking::passthrough_label(original_cmd));
    return rtk::core::utils::exit_code_from_status(status, "uv");
  }

  rtk::core::stream::StreamResult result =
      RTK_TRY(rtk::core::stream::run_streaming(cmd, rtk::core::stream::StdinMode::Inherit(),
                                               rtk::core::stream::FilterMode::CaptureOnly())
                  .context("Failed to run uv"));
  const std::string filtered =
      detail::filter_uv_run_output(result.raw, result.raw_stdout, result.raw_stderr,
                                   result.exit_code);

  const std::string shown =
      rtk::core::runner::print_with_hint(filtered, result.raw, result.raw, "uv", result.exit_code);
  timer.track(original_cmd, rtk_cmd, result.raw, shown);

  return result.exit_code;
}

}  // namespace rtk::cmds::python::uv_cmd
