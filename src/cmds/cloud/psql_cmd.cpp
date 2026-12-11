//! PostgreSQL client (psql) output compression.

#include "cmds/cloud/psql_cmd.hpp"

#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/utils.hpp"

#include <optional>
#include <string>
#include <utility>

namespace rtk::cmds::cloud::psql_cmd {

namespace {

const rtk::Regex& EXPANDED_RECORD() {
  static const rtk::Regex re(R"(-\[ RECORD \d+ \]-)");
  return re;
}
const rtk::Regex& SEPARATOR() {
  static const rtk::Regex re(R"(^[-+]+$)");
  return re;
}
const rtk::Regex& ROW_COUNT() {
  static const rtk::Regex re(R"(^\(\d+ rows?\)$)");
  return re;
}
const rtk::Regex& RECORD_HEADER() {
  static const rtk::Regex re(R"(^-\[ RECORD (\d+) \]-)");
  return re;
}

}  // namespace

// Edge cases vs previous manual implementation:
// - On failure: stderr is no longer eprinted on the success path (only on failure via early_exit)
// - On success: tracking raw includes stderr (previously stdout-only, but stderr is empty on success)
// - Tee hint uses merged stdout+stderr as raw (was stdout-only)
rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command("psql");
  for (const auto& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: psql {}", rtk::str::join(args, " "));
  }

  return rtk::core::runner::run_filtered(
      std::move(cmd), "psql", rtk::core::shell::display_args(args), detail::filter_psql_output,
      rtk::core::runner::RunOptions::stdout_only().tee("psql").early_exit_on_failure());
}

namespace detail {

std::string filter_psql_output(std::string_view output) {
  if (rtk::str::trim(output).empty()) {
    return std::string();
  }

  if (is_expanded_format(output)) {
    return filter_expanded(output);
  } else if (is_table_format(output)) {
    return filter_table(output);
  } else {
    // Passthrough: COPY results, notices, etc.
    return std::string(output);
  }
}

bool is_table_format(std::string_view output) {
  for (std::string_view line : rtk::str::lines(output)) {
    std::string_view trimmed = rtk::str::trim(line);
    if (rtk::str::contains(trimmed, "-+-") || rtk::str::contains(trimmed, "---+---")) {
      return true;
    }
  }
  return false;
}

bool is_expanded_format(std::string_view output) { return EXPANDED_RECORD().is_match(output); }

/// Filter psql table format:
/// - Strip separator lines (----+----)
/// - Strip (N rows) footer
/// - Trim column padding
/// - Output tab-separated
std::string filter_table(std::string_view output) {
  std::vector<std::string> result;
  size_t data_rows = 0;
  size_t total_rows = 0;

  for (std::string_view line : rtk::str::lines(output)) {
    std::string_view trimmed = rtk::str::trim(line);

    // Skip separator lines
    if (SEPARATOR().is_match(trimmed)) {
      continue;
    }

    // Skip row count footer
    if (ROW_COUNT().is_match(trimmed)) {
      continue;
    }

    // Skip empty lines
    if (trimmed.empty()) {
      continue;
    }

    // This is a data or header row with | delimiters
    if (rtk::str::contains(trimmed, '|')) {
      total_rows += 1;
      // First row is header, don't count it as data
      if (total_rows > 1) {
        data_rows += 1;
      }

      if (data_rows <= MAX_TABLE_ROWS || total_rows == 1) {
        std::vector<std::string> cols;
        for (std::string_view c : rtk::str::split(trimmed, '|')) {
          cols.emplace_back(rtk::str::trim(c));
        }
        result.push_back(rtk::str::join(cols, "\t"));
      }
    } else {
      // Non-table line (e.g., command output like SET, NOTICE)
      result.push_back(std::string(trimmed));
    }
  }

  if (data_rows > MAX_TABLE_ROWS) {
    result.push_back(fmt::format("... +{} more rows", data_rows - MAX_TABLE_ROWS));
  }

  return rtk::str::join(result, "\n");
}

/// Filter psql expanded format:
/// Convert -[ RECORD N ]- blocks to one-liner key=val format
std::string filter_expanded(std::string_view output) {
  std::vector<std::string> result;
  std::vector<std::string> current_pairs;
  std::optional<std::string> current_record;
  size_t record_count = 0;

  for (std::string_view line : rtk::str::lines(output)) {
    std::string_view trimmed = rtk::str::trim(line);

    if (ROW_COUNT().is_match(trimmed)) {
      continue;
    }

    std::optional<rtk::Captures> caps = RECORD_HEADER().captures(trimmed);
    if (caps) {
      // Flush previous record
      if (current_record.has_value()) {
        if (record_count <= MAX_EXPANDED_RECORDS) {
          result.push_back(
              fmt::format("{} {}", *current_record, rtk::str::join(current_pairs, " ")));
        }
        current_pairs.clear();
      }
      record_count += 1;
      current_record = fmt::format("[{}]", (*caps)[1]);
    } else if (rtk::str::contains(trimmed, '|') && current_record.has_value()) {
      // key | value line
      std::vector<std::string_view> parts = rtk::str::splitn(trimmed, 2, '|');
      if (parts.size() == 2) {
        std::string_view key = rtk::str::trim(parts[0]);
        std::string_view val = rtk::str::trim(parts[1]);
        current_pairs.push_back(fmt::format("{}={}", key, val));
      }
    } else if (trimmed.empty()) {
      continue;
    } else if (!current_record.has_value()) {
      // Non-record line before any record (notices, etc.)
      result.push_back(std::string(trimmed));
    }
  }

  // Flush last record
  if (current_record.has_value() && record_count <= MAX_EXPANDED_RECORDS) {
    result.push_back(fmt::format("{} {}", *current_record, rtk::str::join(current_pairs, " ")));
  }

  if (record_count > MAX_EXPANDED_RECORDS) {
    result.push_back(fmt::format("... +{} more records", record_count - MAX_EXPANDED_RECORDS));
  }

  return rtk::str::join(result, "\n");
}

}  // namespace detail

}  // namespace rtk::cmds::cloud::psql_cmd
