// Compact wget output.

#include "cmds/cloud/wget_cmd.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <optional>
#include <string>
#include <utility>

namespace rtk::cmds::cloud::wget_cmd {

using detail::compact_url;
using detail::extract_filename_from_output;
using detail::format_size;
using detail::get_file_size;
using detail::parse_error;
using detail::truncate_line;

/// Compact wget - strips progress bars, shows only result
rtk::Result<int32_t> run(std::string_view url, const std::vector<std::string>& args,
                         uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("wget: {}", url);
  }

  // Run wget normally but capture output to parse it
  std::vector<std::string> cmd_args;

  // Add user args
  for (const auto& arg : args) {
    cmd_args.push_back(arg);
  }
  cmd_args.push_back(std::string(url));

  rtk::Command cmd = rtk::core::utils::resolved_command("wget");
  cmd.args(cmd_args);
  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run wget"));

  std::string raw_output = fmt::format("{}\n{}", result.stderr, result.stdout);

  if (result.success()) {
    std::string filename = extract_filename_from_output(result.stderr, url, args);
    uint64_t size = get_file_size(filename);
    std::string msg =
        fmt::format("{} ok | {} | {}", compact_url(url), filename, format_size(size));
    std::string_view shown = rtk::core::guard::never_worse(raw_output, msg);
    rtk::io::println("{}", shown);
    timer.track(fmt::format("wget {}", rtk::core::shell::quote_word(url)), "rtk wget", raw_output,
                shown);
  } else {
    std::string error = parse_error(result.stderr, result.stdout);
    std::string msg = fmt::format("{} FAILED: {}", compact_url(url), error);
    std::string_view shown = rtk::core::guard::never_worse(raw_output, msg);
    rtk::io::println("{}", shown);
    timer.track(fmt::format("wget {}", rtk::core::shell::quote_word(url)), "rtk wget", raw_output,
                shown);
    return result.exit_code;
  }

  return 0;
}

/// Run wget and output to stdout (for piping)
rtk::Result<int32_t> run_stdout(std::string_view url, const std::vector<std::string>& args,
                                uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("wget: {} -> stdout", url);
  }

  std::vector<std::string> cmd_args = {"-q", "-O", "-"};
  for (const auto& arg : args) {
    cmd_args.push_back(arg);
  }
  cmd_args.push_back(std::string(url));

  rtk::Command cmd = rtk::core::utils::resolved_command("wget");
  cmd.args(cmd_args);
  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run wget"));

  if (result.success()) {
    std::vector<std::string_view> lines = rtk::str::lines(result.stdout);
    size_t total = lines.size();

    std::string rtk_output;
    if (total > 20) {
      rtk_output += fmt::format("{} ok | {} lines | {}\n", compact_url(url), total,
                                format_size(static_cast<uint64_t>(result.stdout.size())));
      rtk_output += "first 10 lines:\n";
      for (size_t i = 0; i < lines.size() && i < 10; ++i) {
        rtk_output += fmt::format("{}\n", truncate_line(lines[i], 100));
      }
      rtk_output += fmt::format("... +{} more lines", total - 10);
    } else {
      rtk_output += fmt::format("{} ok | {} lines\n", compact_url(url), total);
      for (const auto& line : lines) {
        rtk_output += fmt::format("{}\n", line);
      }
    }
    std::string_view shown = rtk::core::guard::never_worse(result.stdout, rtk_output);
    rtk::io::print("{}", shown);
    timer.track(fmt::format("wget -O - {}", rtk::core::shell::quote_word(url)), "rtk wget -o",
                result.stdout, shown);
  } else {
    std::string error = parse_error(result.stderr, "");
    std::string msg = fmt::format("{} FAILED: {}", compact_url(url), error);
    std::string_view shown = rtk::core::guard::never_worse(result.stderr, msg);
    rtk::io::println("{}", shown);
    timer.track(fmt::format("wget -O - {}", rtk::core::shell::quote_word(url)), "rtk wget -o",
                result.stderr, shown);
    return result.exit_code;
  }

  return 0;
}

namespace detail {

std::string extract_filename_from_output(std::string_view stderr_, std::string_view url,
                                         const std::vector<std::string>& args) {
  // Check for -O argument first
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "-O" || arg == "--output-document") {
      if (i + 1 < args.size()) {
        return args[i + 1];
      }
    }
    if (std::optional<std::string_view> name = rtk::str::strip_prefix(arg, "-O")) {
      return std::string(*name);
    }
  }

  // Parse wget output for "Sauvegarde en" or "Saving to"
  for (std::string_view line : rtk::str::lines(stderr_)) {
    // French: Sauvegarde en : « filename »
    if (rtk::str::contains(line, "Sauvegarde en") || rtk::str::contains(line, "Saving to")) {
      // Use char-based parsing to handle Unicode properly
      std::vector<char32_t> chars = rtk::str::chars(line);
      std::optional<size_t> start_idx;
      std::optional<size_t> end_idx;

      for (size_t i = 0; i < chars.size(); ++i) {
        char32_t c = chars[i];
        if (c == U'«' || (c == U'\'' && !start_idx.has_value())) {
          start_idx = i;
        }
        if (c == U'»' || (c == U'\'' && start_idx.has_value())) {
          end_idx = i;
        }
      }

      if (start_idx.has_value() && end_idx.has_value() && *end_idx > *start_idx + 1) {
        std::string filename;
        for (size_t i = *start_idx + 1; i < *end_idx; ++i) {
          filename += rtk::str::from_char(chars[i]);
        }
        return std::string(rtk::str::trim(filename));
      }
    }
  }

  // Fallback: extract from URL
  std::string_view path = url;
  {
    std::vector<std::string_view> parts = rtk::str::rsplit(url, "://");
    if (!parts.empty()) {
      path = parts.front();
    }
  }
  std::string_view filename = "index.html";
  {
    std::vector<std::string_view> parts = rtk::str::rsplit(path, '/');
    if (!parts.empty()) {
      filename = parts.front();
    }
  }
  {
    std::vector<std::string_view> parts = rtk::str::split(filename, '?');
    if (!parts.empty()) {
      filename = parts.front();
    }
  }

  if (filename.empty() || !rtk::str::contains(filename, '.')) {
    return "index.html";
  } else {
    return std::string(filename);
  }
}

uint64_t get_file_size(std::string_view filename) {
  // `std::fs::metadata(filename).map(|m| m.len()).unwrap_or(0)`
  rtk::Result<rtk::fs::Metadata> meta = rtk::fs::metadata(rtk::Path(std::string(filename)));
  return meta.is_ok() ? meta.value().len : 0;
}

std::string format_size(uint64_t bytes) {
  if (bytes == 0) {
    return "?";
  }
  if (bytes < 1024) {
    return fmt::format("{}B", bytes);
  } else if (bytes < 1024 * 1024) {
    return fmt::format("{:.1f}KB", static_cast<double>(bytes) / 1024.0);
  } else if (bytes < 1024 * 1024 * 1024) {
    return fmt::format("{:.1f}MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else {
    return fmt::format("{:.1f}GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
  }
}

std::string compact_url(std::string_view url) {
  // Remove protocol
  std::string_view without_proto = url;
  if (std::optional<std::string_view> s = rtk::str::strip_prefix(url, "https://")) {
    without_proto = *s;
  } else if (std::optional<std::string_view> s = rtk::str::strip_prefix(url, "http://")) {
    without_proto = *s;
  }

  // Truncate if too long
  if (rtk::str::char_count(without_proto) <= 50) {
    return std::string(without_proto);
  } else {
    std::vector<char32_t> chars = rtk::str::chars(without_proto);
    std::string prefix;
    for (size_t i = 0; i < 25; ++i) {
      prefix += rtk::str::from_char(chars[i]);
    }
    std::string suffix;
    for (size_t i = chars.size() - 20; i < chars.size(); ++i) {
      suffix += rtk::str::from_char(chars[i]);
    }
    return fmt::format("{}...{}", prefix, suffix);
  }
}

std::string parse_error(std::string_view stderr_, std::string_view stdout_) {
  // Common wget error patterns
  std::string combined = fmt::format("{}\n{}", stderr_, stdout_);

  if (rtk::str::contains(combined, "404")) {
    return "404 Not Found";
  }
  if (rtk::str::contains(combined, "403")) {
    return "403 Forbidden";
  }
  if (rtk::str::contains(combined, "401")) {
    return "401 Unauthorized";
  }
  if (rtk::str::contains(combined, "500")) {
    return "500 Server Error";
  }
  if (rtk::str::contains(combined, "Connection refused")) {
    return "Connection refused";
  }
  if (rtk::str::contains(combined, "unable to resolve") ||
      rtk::str::contains(combined, "Name or service not known")) {
    return "DNS lookup failed";
  }
  if (rtk::str::contains(combined, "timed out")) {
    return "Connection timed out";
  }
  if (rtk::str::contains(combined, "SSL") || rtk::str::contains(combined, "certificate")) {
    return "SSL/TLS error";
  }

  // Return first meaningful line
  for (std::string_view line : rtk::str::lines(stderr_)) {
    std::string_view trimmed = rtk::str::trim(line);
    if (!trimmed.empty() && !rtk::str::starts_with(trimmed, "--")) {
      if (trimmed.size() > 60) {
        std::string t = rtk::str::take_chars(trimmed, 60);
        return fmt::format("{}...", t);
      }
      return std::string(trimmed);
    }
  }

  return "Unknown error";
}

std::string truncate_line(std::string_view line, size_t max) {
  if (line.size() <= max) {
    return std::string(line);
  } else {
    std::string t = rtk::str::take_chars(line, max > 3 ? max - 3 : 0);
    return fmt::format("{}...", t);
  }
}

}  // namespace detail

}  // namespace rtk::cmds::cloud::wget_cmd
