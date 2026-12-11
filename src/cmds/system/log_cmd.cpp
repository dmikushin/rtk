//! Deduplicates repeated log lines and shows counts instead.

#include "cmds/system/log_cmd.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/shell.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// `super::read::cat_label` is `cmds/system/read.rs`. The fallback below is Rust's one-line
// body for a build of this file before that module's header lands.
#if __has_include("cmds/system/read.hpp")
#include "cmds/system/read.hpp"
#define RTK_LOG_HAVE_READ 1
#endif

namespace rtk::cmds::system::log_cmd {

namespace {

#ifdef RTK_LOG_HAVE_READ
using rtk::cmds::system::read::cat_label;
#else
std::string cat_label(const rtk::Path& file) {
  return fmt::format("cat {}", rtk::core::shell::quote_word(file.to_string_lossy()));
}
#endif

const rtk::Regex& TIMESTAMP_RE() {
  static const rtk::Regex re(R"(^\d{4}[-/]\d{2}[-/]\d{2}[T ]\d{2}:\d{2}:\d{2}[.,]?\d*\s*)");
  return re;
}
const rtk::Regex& UUID_RE() {
  static const rtk::Regex re(
      R"([0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12})");
  return re;
}
const rtk::Regex& HEX_RE() {
  static const rtk::Regex re(R"(0x[0-9a-fA-F]+)");
  return re;
}
const rtk::Regex& NUM_RE() {
  static const rtk::Regex re(R"(\b\d{4,}\b)");
  return re;
}
const rtk::Regex& PATH_RE() {
  static const rtk::Regex re(R"(/[\w./\-]+)");
  return re;
}

}  // namespace

namespace detail {

// C++ needs a declaration before the call, where Rust's `fn` items are visible throughout the
// module: `analyze_logs` reaches `normalize_log_line`, whose body sits below it in the Rust file.
std::string normalize_log_line(std::string_view line, const rtk::Regex& timestamp_re,
                               const rtk::Regex& uuid_re, const rtk::Regex& hex_re,
                               const rtk::Regex& num_re, const rtk::Regex& path_re);

}  // namespace detail

/// Filter and deduplicate log output
rtk::Result<rtk::Unit> run_file(const rtk::Path& file, uint8_t verbose) {
  core::tracking::TimedExecution timer = core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("Analyzing log: {}", file.display());
  }

  std::string content = RTK_TRY(rtk::fs::read_to_string(file));
  const std::string result = detail::analyze_logs(content);
  const std::string_view shown = rtk::core::guard::never_worse(content, result);
  rtk::io::println("{}", shown);
  timer.track(cat_label(file), "rtk log", content, shown);
  return rtk::Ok();
}

/// Filter logs from stdin
rtk::Result<rtk::Unit> run_stdin(uint8_t /*_verbose*/) {
  core::tracking::TimedExecution timer = core::tracking::TimedExecution::start();

  std::string content;
  const std::vector<rtk::Result<std::string>> lines = rtk::io::stdin_lines();
  for (const rtk::Result<std::string>& line : lines) {
    content.append(RTK_TRY(line));
    content.push_back('\n');
  }

  const std::string result = detail::analyze_logs(content);
  const std::string_view shown = rtk::core::guard::never_worse(content, result);
  rtk::io::println("{}", shown);

  timer.track("log (stdin)", "rtk log (stdin)", content, shown);

  return rtk::Ok();
}

/// For use by other modules
std::string run_stdin_str(std::string_view content) { return detail::analyze_logs(content); }

namespace detail {

std::string analyze_logs(std::string_view content) {
  std::vector<std::string> result;
  std::unordered_map<std::string, size_t> error_counts;
  std::unordered_map<std::string, size_t> warn_counts;
  std::unordered_map<std::string, size_t> info_counts;
  std::vector<std::string> unique_errors;
  std::vector<std::string> unique_warnings;
  size_t unclassified_count = 0;
  std::vector<std::string> examples;
  // Leave room for error and warning details when the log is mostly routine output.
  constexpr size_t MAX_OTHER_EXAMPLES = rtk::core::truncate::reduced(rtk::core::truncate::CAP_WARNINGS, 7);

  // Use module-level LazyLock regexes for normalization

  for (const std::string_view line : rtk::str::lines(content)) {
    const std::string line_lower = rtk::str::to_lowercase(line);

    // Normalize for deduplication
    const std::string normalized =
        normalize_log_line(line, TIMESTAMP_RE(), UUID_RE(), HEX_RE(), NUM_RE(), PATH_RE());

    // Categorize. The error bucket also covers severity labels above ERROR
    // (CRITICAL, FATAL, ALERT, EMERGENCY, SEVERE, PANIC) — these are the most
    // important lines in a log and were previously dropped as noise when they
    // didn't literally contain "error".
    if (rtk::str::contains(line_lower, "error") || rtk::str::contains(line_lower, "fatal") ||
        rtk::str::contains(line_lower, "panic") || rtk::str::contains(line_lower, "critical") ||
        rtk::str::contains(line_lower, "alert") || rtk::str::contains(line_lower, "emerg") ||
        rtk::str::contains(line_lower, "severe")) {
      size_t& count = error_counts[normalized];
      if (count == 0) {
        unique_errors.push_back(std::string(line));
      }
      count += 1;
    } else if (rtk::str::contains(line_lower, "warn") || rtk::str::contains(line_lower, "notice")) {
      size_t& count = warn_counts[normalized];
      if (count == 0) {
        unique_warnings.push_back(std::string(line));
      }
      count += 1;
    } else if (rtk::str::contains(line_lower, "info")) {
      info_counts[normalized] += 1;
    } else if (!rtk::str::trim(line).empty()) {
      unclassified_count += 1;
      if (examples.size() < MAX_OTHER_EXAMPLES &&
          std::find(examples.begin(), examples.end(), line) == examples.end()) {
        examples.push_back(std::string(line));
      }
    }
  }

  // Summary
  size_t total_errors = 0;
  for (const auto& [_, count] : error_counts) total_errors += count;
  size_t total_warnings = 0;
  for (const auto& [_, count] : warn_counts) total_warnings += count;
  size_t total_info = 0;
  for (const auto& [_, count] : info_counts) total_info += count;

  result.push_back("Log Summary");
  result.push_back(fmt::format("   [error] {} errors ({} unique)", total_errors, error_counts.size()));
  result.push_back(fmt::format("   [warn] {} warnings ({} unique)", total_warnings, warn_counts.size()));
  result.push_back(fmt::format("   [info] {} info messages", total_info));
  if (unclassified_count > 0) {
    const std::string_view unit = unclassified_count == 1 ? "line" : "lines";
    result.push_back(fmt::format("   [other] {} unclassified {}", unclassified_count, unit));
    for (const std::string& line : examples) {
      result.push_back(fmt::format("      {}", rtk::text::truncate(line, 100)));
    }
  }
  result.push_back("");

  // Errors with counts
  if (!unique_errors.empty()) {
    result.push_back("[ERRORS]");

    // Sort by count
    std::vector<std::pair<std::string, size_t>> error_list(error_counts.begin(),
                                                          error_counts.end());
    // `sort_by(|a, b| b.1.cmp(a.1))`: descending by count. Rust's `sort_by` is stable, so
    // equal counts keep HashMap iteration order there; here ties fall back to the normalized
    // text so the output is reproducible (Rust's order is randomised — see PORTING.md).
    std::sort(error_list.begin(), error_list.end(), [](const auto& a, const auto& b) {
      if (a.second != b.second) return a.second > b.second;
      return a.first < b.first;
    });

    constexpr size_t MAX_LOG_ERRORS = rtk::core::truncate::CAP_WARNINGS;
    for (size_t i = 0; i < error_list.size() && i < MAX_LOG_ERRORS; ++i) {
      const std::string& normalized = error_list[i].first;
      const size_t count = error_list[i].second;
      // Find original message
      std::string_view original = normalized;
      for (const std::string& e : unique_errors) {
        if (normalize_log_line(e, TIMESTAMP_RE(), UUID_RE(), HEX_RE(), NUM_RE(), PATH_RE()) ==
            normalized) {
          original = e;
          break;
        }
      }

      const std::string truncated =
          original.size() > 100 ? fmt::format("{}...", rtk::str::take_chars(original, 97))
                                : std::string(original);

      if (count > 1) {
        result.push_back(fmt::format("   [×{}] {}", count, truncated));
      } else {
        result.push_back(fmt::format("   {}", truncated));
      }
    }

    if (error_list.size() > MAX_LOG_ERRORS) {
      result.push_back(fmt::format("   ... +{} more unique errors", error_list.size() - MAX_LOG_ERRORS));
    }
    result.push_back("");
  }

  // Warnings with counts
  if (!unique_warnings.empty()) {
    result.push_back("[WARNINGS]");

    std::vector<std::pair<std::string, size_t>> warn_list(warn_counts.begin(), warn_counts.end());
    std::sort(warn_list.begin(), warn_list.end(), [](const auto& a, const auto& b) {
      if (a.second != b.second) return a.second > b.second;
      return a.first < b.first;
    });

    // warnings are lower severity than errors — show fewer.
    constexpr size_t MAX_LOG_WARNS = rtk::core::truncate::reduced(rtk::core::truncate::CAP_WARNINGS, 5);
    for (size_t i = 0; i < warn_list.size() && i < MAX_LOG_WARNS; ++i) {
      const std::string& normalized = warn_list[i].first;
      const size_t count = warn_list[i].second;
      std::string_view original = normalized;
      for (const std::string& w : unique_warnings) {
        if (normalize_log_line(w, TIMESTAMP_RE(), UUID_RE(), HEX_RE(), NUM_RE(), PATH_RE()) ==
            normalized) {
          original = w;
          break;
        }
      }

      const std::string truncated =
          original.size() > 100 ? fmt::format("{}...", rtk::str::take_chars(original, 97))
                                : std::string(original);

      if (count > 1) {
        result.push_back(fmt::format("   [×{}] {}", count, truncated));
      } else {
        result.push_back(fmt::format("   {}", truncated));
      }
    }

    if (warn_list.size() > MAX_LOG_WARNS) {
      result.push_back(fmt::format("   ... +{} more unique warnings", warn_list.size() - MAX_LOG_WARNS));
    }
  }

  return rtk::str::join(result, "\n");
}

std::string normalize_log_line(std::string_view line, const rtk::Regex& timestamp_re,
                               const rtk::Regex& uuid_re, const rtk::Regex& hex_re,
                               const rtk::Regex& num_re, const rtk::Regex& path_re) {
  std::string normalized = timestamp_re.replace_all(line, "");
  normalized = uuid_re.replace_all(normalized, "<UUID>");
  normalized = hex_re.replace_all(normalized, "<HEX>");
  normalized = num_re.replace_all(normalized, "<NUM>");
  normalized = path_re.replace_all(normalized, "<PATH>");
  return std::string(rtk::str::trim(normalized));
}

}  // namespace detail

}  // namespace rtk::cmds::system::log_cmd
