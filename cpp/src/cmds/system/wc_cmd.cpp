//! Compact filter for `wc` — strips redundant paths and alignment padding.

#include "cmds/system/wc_cmd.hpp"

#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/utils.hpp"

#include <optional>

namespace rtk::cmds::system::wc_cmd {

using detail::detect_mode;
using detail::filter_wc_output;

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command("wc");
  rtk::core::utils::child_args(cmd, args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: wc {}", rtk::str::join(args, " "));
  }

  WcMode mode = detail::detect_mode(args);

  // No file operands → wc reads from stdin. Forward rtk's stdin to the child
  // so `cat file | rtk wc` counts the piped data instead of reporting zero.
  bool reads_stdin = true;
  for (const auto& a : args) {
    if (!rtk::str::starts_with(a, "-")) {
      reads_stdin = false;
      break;
    }
  }
  rtk::core::runner::RunOptions opts = reads_stdin
                                           ? rtk::core::runner::RunOptions::stdout_only()
                                                 .inherit_stdin()
                                           : rtk::core::runner::RunOptions::stdout_only();

  return rtk::core::runner::run_filtered(
      std::move(cmd), "wc", rtk::core::shell::display_args(args),
      [&mode](std::string_view stdout_) { return detail::filter_wc_output(stdout_, mode); },
      std::move(opts));
}

namespace detail {

WcMode detect_mode(const std::vector<std::string>& args) {
  std::vector<std::string_view> flags;
  for (const auto& a : args) {
    if (rtk::str::starts_with(a, "-")) flags.push_back(a);
  }

  if (flags.empty()) {
    return WcMode::Full;
  }

  // Collect all single-char flags (handles combined flags like -lw)
  bool has_l = false;
  bool has_w = false;
  bool has_c = false;
  bool has_m = false;
  int flag_count = 0;

  for (const auto& flag : flags) {
    // `flag.chars().skip(1)`: skip exactly one char (ASCII '-' for a flag token).
    std::vector<char32_t> chars = rtk::str::chars(flag);
    for (size_t index = 1; index < chars.size(); index++) {
      switch (chars[index]) {
        case 'l':
          has_l = true;
          flag_count += 1;
          break;
        case 'w':
          has_w = true;
          flag_count += 1;
          break;
        case 'c':
          has_c = true;
          flag_count += 1;
          break;
        case 'm':
          has_m = true;
          flag_count += 1;
          break;
        default:
          break;
      }
    }
  }

  if (flag_count == 0) {
    return WcMode::Full;
  }
  if (flag_count > 1) {
    return WcMode::Mixed;
  }

  if (has_l) {
    return WcMode::Lines;
  } else if (has_w) {
    return WcMode::Words;
  } else if (has_c) {
    return WcMode::Bytes;
  } else if (has_m) {
    return WcMode::Chars;
  } else {
    return WcMode::Full;
  }
}

std::string filter_wc_output(std::string_view raw, const WcMode& mode) {
  std::vector<std::string_view> lines = rtk::str::lines(rtk::str::trim(raw));

  if (lines.empty()) {
    return std::string();
  }

  // Single file (one output line, no "total")
  if (lines.size() == 1) {
    return format_single_line(lines[0], mode);
  }

  // Multiple files — compact table
  return format_multi_line(lines, mode);
}

/// Format a single wc output line (one file or stdin)
std::string format_single_line(std::string_view line, const WcMode& mode) {
  std::vector<std::string_view> parts = rtk::str::split_whitespace(line);

  switch (mode) {
    case WcMode::Lines:
    case WcMode::Words:
    case WcMode::Bytes:
    case WcMode::Chars:
      // First number is the only requested column
      return parts.empty() ? std::string() : std::string(parts.front());
    case WcMode::Full:
      if (parts.size() >= 3) {
        return fmt::format("{}L {}W {}B", parts[0], parts[1], parts[2]);
      } else {
        return std::string(rtk::str::trim(line));
      }
    case WcMode::Mixed: {
      // Strip file path, keep numbers only
      if (parts.size() >= 2) {
        bool last_is_path = !rtk::str::parse<uint64_t>(parts.back()).has_value();
        if (last_is_path) {
          std::vector<std::string_view> nums(parts.begin(), parts.end() - 1);
          return rtk::str::join(nums, " ");
        } else {
          return rtk::str::join(parts, " ");
        }
      } else {
        return std::string(rtk::str::trim(line));
      }
    }
  }
  return std::string();
}

/// Format multiple files as a compact table
std::string format_multi_line(const std::vector<std::string_view>& lines, const WcMode& mode) {
  std::vector<std::string> result;

  // Find common directory prefix to shorten paths
  std::vector<std::string_view> paths;
  for (const auto& line : lines) {
    std::vector<std::string_view> parts = rtk::str::split_whitespace(line);
    if (!parts.empty() && parts.back() != "total") paths.push_back(parts.back());
  }

  std::string common_prefix = find_common_prefix(paths);

  for (const auto& line : lines) {
    std::vector<std::string_view> parts = rtk::str::split_whitespace(line);
    if (parts.empty()) {
      continue;
    }

    bool is_total = parts.back() == "total";

    switch (mode) {
      case WcMode::Lines:
      case WcMode::Words:
      case WcMode::Bytes:
      case WcMode::Chars:
        if (is_total) {
          result.push_back(fmt::format("Σ {}", parts.empty() ? std::string_view("0") : parts.front()));
        } else {
          std::string_view name =
              strip_prefix(parts.empty() ? std::string_view("") : parts.back(), common_prefix);
          result.push_back(fmt::format("{} {}", parts.empty() ? std::string_view("0") : parts.front(),
                                       name));
        }
        break;
      case WcMode::Full:
        if (is_total) {
          result.push_back(
              fmt::format("Σ {}L {}W {}B",
                          parts.empty() ? std::string_view("0") : parts.front(),
                          parts.size() > 1 ? parts[1] : std::string_view("0"),
                          parts.size() > 2 ? parts[2] : std::string_view("0")));
        } else if (parts.size() >= 4) {
          std::string_view name = strip_prefix(parts[3], common_prefix);
          result.push_back(fmt::format("{}L {}W {}B {}", parts[0], parts[1], parts[2], name));
        } else {
          result.push_back(std::string(rtk::str::trim(line)));
        }
        break;
      case WcMode::Mixed:
        if (is_total) {
          std::vector<std::string_view> nums(parts.begin(), parts.end() - 1);
          result.push_back(fmt::format("Σ {}", rtk::str::join(nums, " ")));
        } else if (parts.size() >= 2) {
          bool last_is_path = !rtk::str::parse<uint64_t>(parts.back()).has_value();
          if (last_is_path) {
            std::string_view name =
                strip_prefix(parts.empty() ? std::string_view("") : parts.back(), common_prefix);
            std::vector<std::string_view> nums(parts.begin(), parts.end() - 1);
            result.push_back(fmt::format("{} {}", rtk::str::join(nums, " "), name));
          } else {
            result.push_back(rtk::str::join(parts, " "));
          }
        } else {
          result.push_back(std::string(rtk::str::trim(line)));
        }
        break;
    }
  }

  return rtk::str::join(result, "\n");
}

/// Find common directory prefix among paths
std::string find_common_prefix(const std::vector<std::string_view>& paths) {
  if (paths.size() <= 1) {
    return std::string();
  }

  std::string_view first = paths[0];
  std::optional<size_t> pos = rtk::str::rfind(first, '/');
  if (!pos.has_value()) {
    return std::string();
  }
  std::string_view prefix = first.substr(0, *pos + 1);

  bool all = true;
  for (const auto& p : paths) {
    if (!rtk::str::starts_with(p, prefix)) {
      all = false;
      break;
    }
  }
  if (all) {
    return std::string(prefix);
  }

  // Try shorter prefixes by removing right-most segments
  std::string candidate(prefix);
  while (!candidate.empty()) {
    bool every = true;
    for (const auto& p : paths) {
      if (!rtk::str::starts_with(p, candidate)) {
        every = false;
        break;
      }
    }
    if (every) {
      return candidate;
    }
    std::optional<size_t> trimmed = rtk::str::rfind(std::string_view(candidate).substr(0, candidate.size() - 1), '/');
    if (trimmed.has_value()) {
      candidate.resize(*trimmed + 1);
    } else {
      return std::string();
    }
  }
  return std::string();
}

/// Strip common prefix from a path
std::string_view strip_prefix(std::string_view path, std::string_view prefix) {
  if (prefix.empty()) {
    return path;
  }
  std::optional<std::string_view> rest = rtk::str::strip_prefix(path, prefix);
  return rest.has_value() ? *rest : path;
}

}  // namespace detail

}  // namespace rtk::cmds::system::wc_cmd
