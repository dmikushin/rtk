// Port of src/cmds/js/prettier_cmd.rs.
#include "cmds/js/prettier_cmd.hpp"

#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::prettier_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::package_manager_exec("prettier");

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: prettier {}", rtk::str::join(args, " "));
  }

  return rtk::core::runner::run_filtered(
      std::move(cmd), "prettier", rtk::core::shell::display_args(args),
      [](std::string_view output) { return filter_prettier_output(output); },
      rtk::core::runner::RunOptions::stdout_only());
}

/// Filter Prettier output - show only files that need formatting
std::string filter_prettier_output(std::string_view output) {
  // #221: empty or whitespace-only output means prettier didn't run
  if (rtk::str::trim(output).empty()) {
    return "Error: prettier produced no output";
  }

  std::vector<std::string> files_to_format;
  size_t files_checked = 0;
  bool is_check_mode = true;

  for (std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);

    // Detect check mode vs write mode
    if (rtk::str::contains(trimmed, "Checking formatting")) {
      is_check_mode = true;
    }

    // Count files that need formatting (check mode)
    if (!trimmed.empty() && !rtk::str::starts_with(trimmed, "Checking") &&
        !rtk::str::starts_with(trimmed, "All matched") &&
        !rtk::str::starts_with(trimmed, "Code style") &&
        !rtk::str::contains(trimmed, "[warn]") && !rtk::str::contains(trimmed, "[error]") &&
        (rtk::str::ends_with(trimmed, ".ts") || rtk::str::ends_with(trimmed, ".tsx") ||
         rtk::str::ends_with(trimmed, ".js") || rtk::str::ends_with(trimmed, ".jsx") ||
         rtk::str::ends_with(trimmed, ".json") || rtk::str::ends_with(trimmed, ".md") ||
         rtk::str::ends_with(trimmed, ".css") || rtk::str::ends_with(trimmed, ".scss"))) {
      files_to_format.push_back(std::string(trimmed));
    }

    // Count total files checked
    if (rtk::str::contains(trimmed, "All matched files use Prettier")) {
      const std::vector<std::string_view> words = rtk::str::split_whitespace(trimmed);
      if (!words.empty()) {
        if (std::optional<size_t> count = rtk::str::parse<size_t>(words[0])) {
          files_checked = *count;
        }
      }
    }
  }

  // Check if all files are formatted
  if (files_to_format.empty() && rtk::str::contains(output, "All matched files use Prettier")) {
    return "Prettier: All files formatted correctly";
  }

  // Check if files were written (write mode)
  if (rtk::str::contains(output, "modified") || rtk::str::contains(output, "formatted")) {
    is_check_mode = false;
  }

  std::string result;

  if (is_check_mode) {
    // Check mode: show files that need formatting
    if (files_to_format.empty()) {
      result += "Prettier: All files formatted correctly\n";
    } else {
      result += fmt::format("Prettier: {} files need formatting\n", files_to_format.size());

      constexpr size_t MAX_PRETTIER_FILES = rtk::core::truncate::CAP_WARNINGS;
      const size_t shown =
          files_to_format.size() < MAX_PRETTIER_FILES ? files_to_format.size() : MAX_PRETTIER_FILES;
      for (size_t i = 0; i < shown; i++) {
        result += fmt::format("{}. {}\n", i + 1, files_to_format[i]);
      }

      if (files_to_format.size() > MAX_PRETTIER_FILES) {
        result += fmt::format("\n... +{} more files\n", files_to_format.size() - MAX_PRETTIER_FILES);
      }

      if (files_checked > 0) {
        result += fmt::format("\n{} files already formatted\n",
                              files_checked - files_to_format.size());
      }
    }
  } else {
    // Write mode: show what was formatted
    result += fmt::format("Prettier: {} files formatted\n", files_to_format.size());
  }

  return std::string(rtk::str::trim(result));
}

}  // namespace rtk::cmds::js::prettier_cmd
