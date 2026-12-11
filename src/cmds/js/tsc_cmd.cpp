// Port of src/cmds/js/tsc_cmd.rs.
//
// Ordering notes (the Rust code sorts HashMap iteration order and prints it):
//  * `code_counts.sort_by(|a, b| b.1.cmp(a.1))` and the `by_file` / `by_code`
//    sorts are `sort_by` in Rust, which is *stable*. Ties therefore follow the
//    HashMap's randomised iteration order, i.e. are unspecified on both sides;
//    `std::stable_sort` with the same key is used so nothing else drifts.
//  * `counts.sort_by(...)` in `TscHandler::format_summary` is the same shape.
#include "cmds/js/tsc_cmd.hpp"

#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rtk::cmds::js::tsc_cmd {

namespace {

/// Cap on the non-empty lines kept when RTK cannot parse failure output. With
/// tee disabled (`RTK_TEE=0`, `config.tee.enabled = false`) these lines are the
/// only surviving copy of the failure.
constexpr size_t MAX_UNPARSED_LINES = rtk::core::truncate::CAP_WARNINGS;
/// tsc and npx print the cause first (`Unknown compiler option`, `This is not
/// the tsc command`) and boilerplate after it, so spending the whole cap on a
/// tail would drop the cause.
constexpr size_t MAX_UNPARSED_HEAD_LINES =
    rtk::core::truncate::reduced(MAX_UNPARSED_LINES, 5);

const rtk::Regex& tsc_error() {
  static const rtk::Regex re(
      R"(^(.+?)\((\d+),(\d+)\):\s+(error|warning)\s+(TS\d+):\s+(.+)$)");
  return re;
}

/// `--pretty` layout: `file:line:col - error TSxxxx: message` (ANSI already stripped).
const rtk::Regex& tsc_pretty_error() {
  static const rtk::Regex re(R"(^(.+?):(\d+):(\d+)\s+-\s+(error|warning)\s+(TS\d+):\s+(.+)$)");
  return re;
}

const rtk::Regex& tsc_global_error() {
  static const rtk::Regex re(R"(^(error|warning)\s+(TS\d+):\s+(.+)$)");
  return re;
}

}  // namespace

namespace detail {

/// Match default, `--pretty`, and file-less TypeScript diagnostics without allocating.
std::optional<Diagnostic> parse_diagnostic(std::string_view line) {
  if (std::optional<rtk::Captures> caps = tsc_error().captures(line)) {
    std::optional<rtk::Match> code = caps->get(5);
    std::optional<rtk::Match> message = caps->get(6);
    if (!code || !message) return std::nullopt;
    Diagnostic diagnostic;
    diagnostic.file = caps->get(1) ? std::optional<std::string_view>(caps->get(1)->as_str())
                                   : std::nullopt;
    diagnostic.line = caps->get(2) ? std::optional<std::string_view>(caps->get(2)->as_str())
                                   : std::nullopt;
    diagnostic.code = code->as_str();
    diagnostic.message = message->as_str();
    return diagnostic;
  }
  if (std::optional<rtk::Captures> caps = tsc_pretty_error().captures(line)) {
    std::optional<rtk::Match> code = caps->get(5);
    std::optional<rtk::Match> message = caps->get(6);
    if (!code || !message) return std::nullopt;
    Diagnostic diagnostic;
    diagnostic.file = caps->get(1) ? std::optional<std::string_view>(caps->get(1)->as_str())
                                   : std::nullopt;
    diagnostic.line = caps->get(2) ? std::optional<std::string_view>(caps->get(2)->as_str())
                                   : std::nullopt;
    diagnostic.code = code->as_str();
    diagnostic.message = message->as_str();
    return diagnostic;
  }
  std::optional<rtk::Captures> caps = tsc_global_error().captures(line);
  if (!caps) return std::nullopt;
  std::optional<rtk::Match> code = caps->get(2);
  std::optional<rtk::Match> message = caps->get(3);
  if (!code || !message) return std::nullopt;
  Diagnostic diagnostic;
  diagnostic.file = std::nullopt;
  diagnostic.line = std::nullopt;
  diagnostic.code = code->as_str();
  diagnostic.message = message->as_str();
  return diagnostic;
}

void push_dump_line(std::string& summary, std::string_view line) {
  summary += rtk::core::utils::truncate(line, 120);
  summary += '\n';
}

std::string clean_line(std::string_view line) {
  if (rtk::str::contains(line, U'\x1b')) {
    return rtk::core::utils::strip_ansi(line);
  }
  return std::string(line);
}

TscHandler TscHandler::new_() { return TscHandler{}; }

/// `--pretty` wraps every field in ANSI escapes; strip them once so
/// matching and the emitted block both see plain text.
std::string TscHandler::normalize_line(std::string_view line) const { return clean_line(line); }

bool TscHandler::should_skip(std::string_view line) {
  return rtk::str::starts_with(line, "Found ");
}

bool TscHandler::is_block_start(std::string_view line) {
  if (std::optional<Diagnostic> diagnostic = parse_diagnostic(line)) {
    error_count += 1;
    if (diagnostic->file) {
      files.insert(std::string(*diagnostic->file));
    }
    code_counts[std::string(diagnostic->code)] += 1;
    return true;
  }
  return false;
}

bool TscHandler::is_block_continuation(std::string_view line,
                                       const std::vector<std::string>& /*block*/) {
  return rtk::str::starts_with(line, "  ") || rtk::str::starts_with(line, U'\t');
}

std::optional<std::string> TscHandler::format_summary(int32_t exit_code, std::string_view raw) const {
  if (error_count == 0) {
    if (exit_code == 0) {
      return std::string("TypeScript: No errors found\n");
    }
    // tsc failed without one diagnostic RTK understands (missing binary,
    // no project, unparseable output). "No errors found" would be a
    // false green, so surface the failure with both ends of the raw
    // output.
    std::string summary = fmt::format(
        "TypeScript: compiler exited with code {}, but RTK parsed no diagnostics\n", exit_code);

    if (raw.size() < rtk::core::tee::MIN_TEE_SIZE) {
      for (std::string_view line : rtk::str::lines(raw)) {
        const std::string cleaned = clean_line(line);
        if (rtk::str::trim(cleaned).empty()) {
          continue;
        }
        push_dump_line(summary, cleaned);
      }
      return summary;
    }

    const size_t head_len = std::min(MAX_UNPARSED_HEAD_LINES, MAX_UNPARSED_LINES);
    const size_t tail_len = MAX_UNPARSED_LINES - head_len;
    std::vector<std::string> head;
    head.reserve(head_len);
    std::deque<std::string> tail;
    size_t total = 0;

    for (std::string_view line : rtk::str::lines(raw)) {
      const std::string cleaned = clean_line(line);
      if (rtk::str::trim(cleaned).empty()) {
        continue;
      }
      total += 1;
      if (head.size() < head_len) {
        head.push_back(cleaned);
        continue;
      }
      if (tail_len == 0) {
        continue;
      }
      if (tail.size() == tail_len) {
        tail.pop_front();
      }
      tail.push_back(cleaned);
    }

    const size_t hidden = total - head.size() - tail.size();
    for (const std::string& line : head) {
      push_dump_line(summary, line);
    }
    if (hidden > 0) {
      summary += fmt::format("... +{} more lines\n", hidden);
    }
    for (const std::string& line : tail) {
      push_dump_line(summary, line);
    }
    return summary;
  }

  std::string result;
  if (files.empty()) {
    result = fmt::format("TypeScript: {} errors\n", error_count);
  } else {
    result = fmt::format("TypeScript: {} errors in {} files\n", error_count, files.size());
  }

  if (code_counts.size() > 1) {
    std::vector<std::pair<std::string, size_t>> counts(code_counts.begin(), code_counts.end());
    std::stable_sort(counts.begin(), counts.end(),
                     [](const auto& a, const auto& b) { return b.second < a.second; });
    std::vector<std::string> codes_str;
    const size_t take = std::min<size_t>(counts.size(), 5);
    for (size_t i = 0; i < take; i++) {
      codes_str.push_back(fmt::format("{} ({}x)", counts[i].first, counts[i].second));
    }
    result += fmt::format("Top codes: {}\n", rtk::str::join(codes_str, ", "));
  }

  return result;
}

}  // namespace detail

namespace {

/// `struct TsError` — private in Rust, local to `filter_tsc_output`.
struct TsError {
  std::optional<std::string> file;
  std::optional<size_t> line;
  std::string code;
  std::string message;
  std::vector<std::string> context_lines;
};

}  // namespace

std::string filter_tsc_output(std::string_view output) {
  std::vector<TsError> errors;
  const std::string clean_output = detail::clean_line(output);
  const std::vector<std::string_view> lines = rtk::str::lines(clean_output);
  size_t i = 0;

  while (i < lines.size()) {
    const std::string_view line = lines[i];
    if (std::optional<detail::Diagnostic> diagnostic = detail::parse_diagnostic(line)) {
      TsError err;
      err.file = diagnostic->file ? std::optional<std::string>(std::string(*diagnostic->file))
                                  : std::nullopt;
      err.line = diagnostic->line ? rtk::str::parse<size_t>(*diagnostic->line) : std::nullopt;
      err.code = std::string(diagnostic->code);
      err.message = std::string(diagnostic->message);
      err.context_lines = std::vector<std::string>();

      // Capture continuation lines (indented context from tsc)
      i += 1;
      while (i < lines.size()) {
        const std::string_view next = lines[i];
        if (!next.empty() && (rtk::str::starts_with(next, "  ") || rtk::str::starts_with(next, U'\t')) &&
            !detail::parse_diagnostic(next)) {
          err.context_lines.push_back(std::string(rtk::str::trim(next)));
          i += 1;
        } else {
          break;
        }
      }

      errors.push_back(std::move(err));
    } else {
      i += 1;
    }
  }

  if (errors.empty()) {
    if (rtk::str::contains(clean_output, "Found 0 errors")) {
      return "TypeScript: No errors found";
    }
    return "TypeScript compilation completed";
  }

  std::vector<const TsError*> global_errors;
  for (const TsError& err : errors) {
    if (!err.file) global_errors.push_back(&err);
  }

  // Group file-scoped diagnostics without counting the global bucket as a file.
  std::unordered_map<std::string, std::vector<const TsError*>> by_file;
  for (const TsError& err : errors) {
    if (err.file) {
      by_file[*err.file].push_back(&err);
    }
  }

  // Count by error code for summary
  std::unordered_map<std::string, size_t> by_code;
  for (const TsError& err : errors) {
    by_code[err.code] += 1;
  }

  std::string result;
  if (by_file.empty()) {
    result = fmt::format("TypeScript: {} errors\n", errors.size());
  } else {
    result = fmt::format("TypeScript: {} errors in {} files\n", errors.size(), by_file.size());
  }

  // Top error codes summary (compact, one line)
  std::vector<std::pair<std::string, size_t>> code_counts(by_code.begin(), by_code.end());
  std::stable_sort(code_counts.begin(), code_counts.end(),
                   [](const auto& a, const auto& b) { return b.second < a.second; });

  if (code_counts.size() > 1) {
    std::vector<std::string> codes_str;
    const size_t take = std::min<size_t>(code_counts.size(), 5);
    for (size_t k = 0; k < take; k++) {
      codes_str.push_back(fmt::format("{} ({}x)", code_counts[k].first, code_counts[k].second));
    }
    result += fmt::format("Top codes: {}\n\n", rtk::str::join(codes_str, ", "));
  }

  if (!global_errors.empty()) {
    result += fmt::format("global ({} errors)\n", global_errors.size());
    for (const TsError* err : global_errors) {
      result += fmt::format("  {} {}\n", err->code, rtk::core::utils::truncate(err->message, 120));
      for (const std::string& ctx : err->context_lines) {
        result += fmt::format("    {}\n", rtk::core::utils::truncate(ctx, 120));
      }
    }
    result += '\n';
  }

  // Files sorted by error count (most errors first)
  std::vector<std::pair<std::string, std::vector<const TsError*>>> files_sorted(by_file.begin(),
                                                                              by_file.end());
  std::stable_sort(files_sorted.begin(), files_sorted.end(),
                   [](const auto& a, const auto& b) { return b.second.size() < a.second.size(); });

  // Show every error per file — no limits
  for (const auto& [file, file_errors] : files_sorted) {
    result += fmt::format("{} ({} errors)\n", file, file_errors.size());

    for (const TsError* err : file_errors) {
      result += fmt::format("  L{}: {} {}\n", err->line.value_or(0), err->code,
                            rtk::core::utils::truncate(err->message, 120));
      for (const std::string& ctx : err->context_lines) {
        result += fmt::format("    {}\n", rtk::core::utils::truncate(ctx, 120));
      }
    }
    result += '\n';
  }

  return std::string(rtk::str::trim(result));
}

rtk::Result<int32_t> run(std::optional<std::string_view> runner,
                         const std::vector<std::string>& args, uint8_t verbose) {
  const bool tsc_exists = rtk::core::utils::tool_exists("tsc");

  // Fetch, not Fail: `npx tsc` fetched before this routing existed, and
  // rtk filters output rather than changing what a command does.
  rtk::Command cmd = rtk::core::utils::tool_exec(runner, "tsc", rtk::core::utils::MissingTool::Fetch);

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    const std::string via =
        tsc_exists ? std::string("tsc")
                   : fmt::format("{} tsc",
                                 rtk::core::utils::exec_runner(runner,
                                                               rtk::core::utils::MissingTool::Fetch));
    rtk::io::eprintln("Running: {} {}", via, rtk::str::join(args, " "));
  }

  return rtk::core::runner::run_streamed(
      std::move(cmd), "tsc", rtk::core::shell::display_args(args),
      std::make_unique<rtk::core::stream::BlockStreamFilter<detail::TscHandler>>(
          detail::TscHandler::new_()),
      rtk::core::runner::RunOptions::with_tee("tsc"));
}

}  // namespace rtk::cmds::js::tsc_cmd
