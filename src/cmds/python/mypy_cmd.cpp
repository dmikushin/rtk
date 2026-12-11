//! Filters mypy type-checking output, grouping errors by file.
#include "cmds/python/mypy_cmd.hpp"

#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/utils.hpp"
#include "text/lib.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rtk::cmds::python::mypy_cmd {

namespace {

constexpr std::string_view MYPY_CLEAN = "mypy: No issues found";

struct MypyError {
  std::string file;
  size_t line;
  std::string code;
  std::string message;
  std::vector<std::string> context_lines;
};

}  // namespace

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  const bool has_mypy = rtk::core::utils::tool_exists("mypy");
  rtk::Command cmd =
      has_mypy ? rtk::core::utils::resolved_command("mypy")
               : rtk::core::utils::resolved_command("python3");
  if (!has_mypy) {
    cmd.arg("-m").arg("mypy");
  }

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: mypy {}", rtk::str::join(args, " "));
  }

  return rtk::core::runner::run_filtered_with_exit(
      std::move(cmd), "mypy", rtk::core::shell::display_args(args),
      [](std::string_view raw, int32_t exit_code) {
        const std::string clean = rtk::core::utils::strip_ansi(raw);
        const std::string filtered = filter_mypy_output(clean);
        // Nothing recognised on a failed run means mypy never type-checked.
        if (exit_code != 0 && filtered == MYPY_CLEAN) {
          return std::string(rtk::str::trim(clean));
        }
        return filtered;
      },
      rtk::core::runner::RunOptions{});
}

std::string filter_mypy_output(std::string_view output) {
  // file.py:12: error: Message [error-code]
  // file.py:12:5: error: Message [error-code]
  // `static MYPY_DIAG: LazyLock<Regex>`: a function-local static.
  static const rtk::Regex MYPY_DIAG(
      R"(^(.+?):(\d+)(?::\d+)?: (error|warning|note): (.+?)(?:\s+\[(.+)\])?$)");

  const std::vector<std::string_view> lines = rtk::str::lines(output);
  std::vector<MypyError> errors;
  std::vector<std::string> fileless_lines;
  size_t i = 0;

  while (i < lines.size()) {
    const std::string_view line = lines[i];

    // Skip mypy's own summary line
    if (rtk::str::starts_with(line, "Found ") && rtk::str::contains(line, " error")) {
      i += 1;
      continue;
    }
    // Skip "Success: no issues found"
    if (rtk::str::starts_with(line, "Success:")) {
      i += 1;
      continue;
    }

    std::optional<rtk::Captures> caps = MYPY_DIAG.captures(line);
    if (caps.has_value()) {
      const std::string_view severity = (*caps)[3];
      std::string file((*caps)[1]);
      const std::optional<size_t> line_num_parsed = rtk::str::parse<size_t>((*caps)[2]);
      const size_t line_num = line_num_parsed.has_value() ? *line_num_parsed : 0;
      std::string message((*caps)[4]);
      std::string code;
      if (std::optional<rtk::Match> m = caps->get(5)) {
        code = std::string(m->as_str());
      }

      if (severity == "note") {
        // Attach note to preceding error if same file and line
        if (!errors.empty() && errors.back().file == file) {
          errors.back().context_lines.push_back(message);
          i += 1;
          continue;
        }
        // Standalone note with no parent -- display as fileless
        fileless_lines.push_back(std::string(line));
        i += 1;
        continue;
      }

      MypyError err{std::move(file), line_num, std::move(code), std::move(message), {}};

      // Capture continuation note lines
      i += 1;
      while (i < lines.size()) {
        std::optional<rtk::Captures> next_caps = MYPY_DIAG.captures(lines[i]);
        if (next_caps.has_value() && (*next_caps)[3] == "note" &&
            (*next_caps)[1] == err.file) {
          const std::string note_msg((*next_caps)[4]);
          err.context_lines.push_back(note_msg);
          i += 1;
          continue;
        }
        break;
      }

      errors.push_back(std::move(err));
    } else if (rtk::str::contains(line, "error:") && !rtk::str::trim(line).empty()) {
      // File-less error (config errors, import errors)
      fileless_lines.push_back(std::string(line));
      i += 1;
    } else {
      i += 1;
    }
  }

  // No errors at all
  if (errors.empty() && fileless_lines.empty()) {
    if (rtk::str::contains(output, "Success: no issues found") ||
        rtk::str::contains(output, "no issues found")) {
      return std::string(MYPY_CLEAN);
    }
    return std::string(MYPY_CLEAN);
  }

  // Group by file
  std::unordered_map<std::string, std::vector<const MypyError*>> by_file;
  for (const MypyError& err : errors) {
    by_file[err.file].push_back(&err);
  }

  // Count by error code
  std::unordered_map<std::string, size_t> by_code;
  for (const MypyError& err : errors) {
    if (!err.code.empty()) {
      by_code[err.code] += 1;
    }
  }

  std::string result;

  // File-less errors first
  for (const std::string& line : fileless_lines) {
    result += line;
    result += '\n';
  }
  if (!fileless_lines.empty() && !errors.empty()) {
    result += '\n';
  }

  if (!errors.empty()) {
    result += fmt::format("mypy: {} errors in {} files\n", errors.size(), by_file.size());

    // Top error codes summary (only when 2+ distinct codes)
    std::vector<std::pair<const std::string*, const size_t*>> code_counts;
    for (const auto& [code, count] : by_code) {
      code_counts.emplace_back(&code, &count);
    }
    std::stable_sort(code_counts.begin(), code_counts.end(), [](const auto& a, const auto& b) {
      return *b.second < *a.second;
    });

    if (code_counts.size() > 1) {
      std::vector<std::string> codes_str;
      for (size_t at = 0; at < code_counts.size() && at < 5; at++) {
        codes_str.push_back(fmt::format("{} ({}x)", *code_counts[at].first,
                                        *code_counts[at].second));
      }
      result += fmt::format("Top codes: {}\n\n", rtk::str::join(codes_str, ", "));
    }

    // Files sorted by error count (most errors first)
    std::vector<std::pair<const std::string*, const std::vector<const MypyError*>*>> files_sorted;
    for (const auto& [file, file_errors] : by_file) {
      files_sorted.emplace_back(&file, &file_errors);
    }
    std::stable_sort(files_sorted.begin(), files_sorted.end(), [](const auto& a, const auto& b) {
      return a.second->size() > b.second->size();
    });

    for (const auto& [file, file_errors] : files_sorted) {
      result += fmt::format("{} ({} errors)\n", *file, file_errors->size());

      for (const MypyError* err : *file_errors) {
        if (err->code.empty()) {
          result += fmt::format("  L{}: {}\n", err->line, rtk::core::utils::truncate(err->message, 120));
        } else {
          result += fmt::format("  L{}: [{}] {}\n", err->line, err->code,
                                rtk::core::utils::truncate(err->message, 120));
        }
        for (const std::string& ctx : err->context_lines) {
          result += fmt::format("    {}\n", rtk::core::utils::truncate(ctx, 120));
        }
      }
      result += '\n';
    }
  }

  return std::string(rtk::str::trim(result));
}

}  // namespace rtk::cmds::python::mypy_cmd
