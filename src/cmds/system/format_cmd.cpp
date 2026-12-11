#include "cmds/system/format_cmd.hpp"

#include "cmds/js/prettier_cmd.hpp"
#include "cmds/python/ruff_cmd.hpp"
#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/user_dirs.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::system::format_cmd {

namespace detail {

/// Detect formatter from project files or explicit argument
std::string detect_formatter(const std::vector<std::string>& args) {
  return detect_formatter_in_dir(args, rtk::core::user_dirs::in_working_dir("."));
}

/// Detect formatter with explicit directory (for testing)
std::string detect_formatter_in_dir(const std::vector<std::string>& args, const rtk::Path& dir) {
  // Check if first arg is a known formatter
  if (!args.empty()) {
    const std::string& first_arg = args[0];
    if (first_arg == "prettier" || first_arg == "black" || first_arg == "ruff" ||
        first_arg == "biome") {
      return first_arg;
    }
  }

  // Auto-detect from project files
  // Priority: pyproject.toml > package.json > fallback
  const rtk::Path pyproject_path = dir.join("pyproject.toml");
  if (pyproject_path.exists()) {
    // Read pyproject.toml to detect formatter
    if (rtk::Result<std::string> content = rtk::fs::read_to_string(pyproject_path)) {
      const std::string& text = content.value();
      // Check for [tool.black] section
      if (rtk::str::contains(text, "[tool.black]")) {
        return "black";
      }
      // Check for [tool.ruff.format] section
      if (rtk::str::contains(text, "[tool.ruff.format]") || rtk::str::contains(text, "[tool.ruff]")) {
        return "ruff";
      }
    }
  }

  // Check for package.json or prettier config
  if (dir.join("package.json").exists() || dir.join(".prettierrc").exists() ||
      dir.join(".prettierrc.json").exists() || dir.join(".prettierrc.js").exists()) {
    return "prettier";
  }

  // Fallback: try ruff -> black -> prettier in order
  return "ruff";
}

/// Filter black output - show files that need formatting
std::string filter_black_output(std::string_view output) {
  std::vector<std::string> files_to_format;
  size_t files_unchanged = 0;
  size_t files_would_reformat = 0;
  bool all_done = false;
  bool oh_no = false;

  for (std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);
    const std::string lower = rtk::str::to_lowercase(trimmed);

    // Check for "would reformat" lines
    if (rtk::str::starts_with(lower, "would reformat:")) {
      // Extract filename from "would reformat: path/to/file.py"
      const std::vector<std::string_view> parts = rtk::str::split(trimmed, ':');
      if (parts.size() > 1) {
        files_to_format.push_back(std::string(rtk::str::trim(parts[1])));
      }
    }

    // Parse summary line like "2 files would be reformatted, 3 files would be left unchanged."
    if (rtk::str::contains(lower, "would be reformatted") ||
        rtk::str::contains(lower, "would be left unchanged")) {
      // Split by comma to handle both parts
      for (std::string_view part : rtk::str::split(trimmed, ',')) {
        const std::string part_lower = rtk::str::to_lowercase(part);
        const std::vector<std::string_view> words = rtk::str::split_whitespace(part);

        if (rtk::str::contains(part_lower, "would be reformatted")) {
          // Parse "X file(s) would be reformatted"
          for (size_t i = 0; i < words.size(); ++i) {
            const std::string_view word = words[i];
            if ((word == "file" || word == "files") && i > 0) {
              if (std::optional<size_t> count = rtk::str::parse<size_t>(words[i - 1])) {
                files_would_reformat = *count;
                break;
              }
            }
          }
        }

        if (rtk::str::contains(part_lower, "would be left unchanged")) {
          // Parse "X file(s) would be left unchanged"
          for (size_t i = 0; i < words.size(); ++i) {
            const std::string_view word = words[i];
            if ((word == "file" || word == "files") && i > 0) {
              if (std::optional<size_t> count = rtk::str::parse<size_t>(words[i - 1])) {
                files_unchanged = *count;
                break;
              }
            }
          }
        }
      }
    }

    // Check for "left unchanged" (standalone)
    if (rtk::str::contains(lower, "left unchanged") &&
        !rtk::str::contains(lower, "would be")) {
      const std::vector<std::string_view> words = rtk::str::split_whitespace(trimmed);
      for (size_t i = 0; i < words.size(); ++i) {
        const std::string_view word = words[i];
        if ((word == "file" || word == "files") && i > 0) {
          if (std::optional<size_t> count = rtk::str::parse<size_t>(words[i - 1])) {
            files_unchanged = *count;
            break;
          }
        }
      }
    }

    // Check for success/failure indicators
    if (rtk::str::contains(lower, "all done!") || rtk::str::contains(lower, "all done ✨")) {
      all_done = true;
    }
    if (rtk::str::contains(lower, "oh no!")) {
      oh_no = true;
    }
  }

  // Build output
  std::string result;

  // Determine if all files are formatted
  const bool needs_formatting = !files_to_format.empty() || files_would_reformat > 0 || oh_no;

  if (!needs_formatting && (all_done || files_unchanged > 0)) {
    // All files formatted correctly
    result += "Format (black): All files formatted";
    if (files_unchanged > 0) {
      result += fmt::format(" ({} files checked)", files_unchanged);
    }
  } else if (needs_formatting) {
    // Files need formatting
    const size_t count = !files_to_format.empty() ? files_to_format.size() : files_would_reformat;

    result += fmt::format("Format (black): {} files need formatting\n", count);

    if (!files_to_format.empty()) {
      constexpr size_t MAX_FORMAT_FILES = rtk::core::truncate::CAP_WARNINGS;
      for (size_t i = 0; i < files_to_format.size() && i < MAX_FORMAT_FILES; ++i) {
        result += fmt::format("{}. {}\n", i + 1, compact_path(files_to_format[i]));
      }

      if (files_to_format.size() > MAX_FORMAT_FILES) {
        result += fmt::format("\n... +{} more files\n", files_to_format.size() - MAX_FORMAT_FILES);
      }
    }

    if (files_unchanged > 0) {
      result += fmt::format("\n{} files already formatted\n", files_unchanged);
    }

    result += "\n[hint] Run `black .` to format these files\n";
  } else {
    // Fallback: show raw output
    result += rtk::str::trim(output);
  }

  return std::string(rtk::str::trim(result));
}

/// Compact file path (remove common prefixes)
std::string compact_path(std::string_view path) {
  const std::string path_ = rtk::str::replace(path, '\\', "/");

  std::optional<size_t> pos = rtk::str::rfind(path_, "/src/");
  if (pos) {
    return fmt::format("src/{}", rtk::str::slice(path_, *pos + 5));
  }
  pos = rtk::str::rfind(path_, "/lib/");
  if (pos) {
    return fmt::format("lib/{}", rtk::str::slice(path_, *pos + 5));
  }
  pos = rtk::str::rfind(path_, "/tests/");
  if (pos) {
    return fmt::format("tests/{}", rtk::str::slice(path_, *pos + 7));
  }
  pos = rtk::str::rfind(path_, '/');
  if (pos) {
    return std::string(rtk::str::slice(path_, *pos + 1));
  }
  return path_;
}

}  // namespace detail

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  // Detect formatter
  const std::string formatter = detail::detect_formatter(args);

  // Determine start index for actual arguments
  const size_t start_idx = (!args.empty() && args[0] == formatter)
                               ? 1  // Skip formatter name if it was explicitly provided
                               : 0;  // Use all args if formatter was auto-detected

  if (verbose > 0) {
    rtk::io::eprintln("Detected formatter: {}", formatter);
    rtk::io::eprintln("Arguments: {}",
                      rtk::str::join(std::vector<std::string_view>(args.begin() + static_cast<std::ptrdiff_t>(start_idx), args.end()), " "));
  }

  // Build command based on formatter
  rtk::Command cmd = [&]() {
    if (formatter == "prettier") return rtk::core::utils::package_manager_exec("prettier");
    if (formatter == "black" || formatter == "ruff") {
      return rtk::core::utils::resolved_command(formatter);
    }
    if (formatter == "biome") return rtk::core::utils::package_manager_exec("biome");
    return rtk::core::utils::resolved_command(formatter);
  }();

  // Add formatter-specific flags
  const std::vector<std::string> user_args(args.begin() + static_cast<std::ptrdiff_t>(start_idx),
                                           args.end());

  if (formatter == "black") {
    bool has_check_or_diff = false;
    for (const auto& a : user_args) {
      if (a == "--check" || a == "--diff") {
        has_check_or_diff = true;
        break;
      }
    }
    if (!has_check_or_diff) cmd.arg("--check");
  } else if (formatter == "ruff") {
    if (user_args.empty() || !rtk::str::starts_with(user_args[0], "format")) {
      cmd.arg("format");
    }
  }

  // Add user arguments
  for (const auto& arg : user_args) {
    cmd.arg(arg);
  }

  // Default to current directory if no path specified
  bool all_dashes = true;
  for (const auto& a : user_args) {
    if (!rtk::str::starts_with(a, '-')) {
      all_dashes = false;
      break;
    }
  }
  if (all_dashes) {
    cmd.arg(".");
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: {} {}", formatter, rtk::str::join(user_args, " "));
  }

  rtk::core::stream::CaptureResult result = RTK_TRY(
      rtk::core::stream::exec_capture(cmd).context(fmt::format(
          "Failed to run {0}. Is it installed? Try: pip install {0} (or npm/pnpm for JS "
          "formatters)",
          formatter)));

  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

  // Dispatch to appropriate filter based on formatter
  std::string filtered;
  if (formatter == "prettier") {
    filtered = rtk::cmds::js::prettier_cmd::filter_prettier_output(raw);
  } else if (formatter == "ruff") {
    filtered = rtk::cmds::python::ruff_cmd::filter_ruff_format(raw);
  } else if (formatter == "black") {
    filtered = detail::filter_black_output(raw);
  } else {
    filtered = std::string(rtk::str::trim(raw));
  }

  const std::string_view shown = rtk::core::guard::never_worse(raw, filtered);
  rtk::io::println("{}", shown);

  const std::string tracked = rtk::core::shell::with_args(
      formatter, rtk::core::shell::display_args(user_args));
  timer.track(tracked, fmt::format("rtk format {}", tracked), raw, shown);

  return result.exit_code;
}

}  // namespace rtk::cmds::system::format_cmd
