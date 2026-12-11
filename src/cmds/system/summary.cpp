//! Runs a command and produces a heuristic summary of its output.

#include "cmds/system/summary.hpp"

#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::system::summary {

/// Run a command and provide a heuristic summary
rtk::Result<int32_t> run(const std::vector<std::string>& command,
                         std::optional<std::string_view> shell, uint8_t verbose) {
  core::tracking::TimedExecution timer = core::tracking::TimedExecution::start();
  const std::string command_display = rtk::core::shell::display_command(command);
  const std::string_view program = rtk::core::shell::program_name(command, shell);

  if (verbose > 0) {
    rtk::io::eprintln("Running and summarizing: {}", command_display);
  }

  // A program that cannot be run is summarized like any other failed run,
  // carrying the code the shell RTK replaced would have returned.
  auto report_unrunnable = [&](const rtk::core::shell::Unrunnable& outcome) -> int32_t {
    const std::string summary = detail::summarize_output(outcome.message, command_display, false);
    const std::string_view shown = rtk::core::guard::never_worse(outcome.message, summary);
    rtk::io::println("{}", shown);
    timer.track(command_display, "rtk summary", outcome.message, shown);
    return outcome.code;
  };

  rtk::core::shell::Launch launch = RTK_TRY(
      rtk::core::shell::command_from_args(command, shell).context("Failed to prepare summary command"));
  if (auto* ready = std::get_if<rtk::core::shell::Ready>(&launch)) {
    rtk::Command& cmd = ready->command;
    const rtk::Result<rtk::core::stream::CaptureResult> captured =
        rtk::core::stream::exec_capture_unguarded(cmd);
    rtk::core::stream::CaptureResult result;
    if (captured.is_err()) {
      const rtk::Error error = captured.error().context("Failed to execute command");
      const std::optional<rtk::core::shell::Unrunnable> outcome =
          rtk::core::shell::spawn_failure(program, error);
      if (outcome.has_value()) {
        return report_unrunnable(*outcome);
      }
      return rtk::Err(error);
    }
    result = captured.value();

    const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

    const std::string summary = detail::summarize_output(raw, command_display, result.success());
    const std::string_view shown = rtk::core::guard::never_worse(raw, summary);
    rtk::io::println("{}", shown);
    timer.track(command_display, "rtk summary", raw, shown);
    return result.exit_code;
  }
  // `Launch::Unrunnable(outcome)`.
  return report_unrunnable(std::get<rtk::core::shell::Unrunnable>(launch));
}

namespace detail {

std::string summarize_output(std::string_view output, std::string_view command, bool success) {
  const std::vector<std::string_view> lines = rtk::str::lines(output);
  std::vector<std::string> result;

  // Status
  const std::string_view status_icon = success ? "[ok]" : "[FAIL]";
  result.push_back(fmt::format("{} Command: {}", status_icon, rtk::text::truncate(command, 60)));
  result.push_back(fmt::format("   {} lines of output", lines.size()));
  result.push_back("");

  // Detect type of output and summarize accordingly
  const OutputType output_type = detect_output_type(output, command);

  switch (output_type) {
    case OutputType::TestResults:
      summarize_tests(output, result);
      break;
    case OutputType::BuildOutput:
      summarize_build(output, result);
      break;
    case OutputType::LogOutput:
      summarize_logs_quick(output, result);
      break;
    case OutputType::ListOutput:
      summarize_list(output, result);
      break;
    case OutputType::JsonOutput:
      summarize_json(output, result);
      break;
    case OutputType::Generic:
      summarize_generic(output, result);
      break;
  }

  return rtk::str::join(result, "\n");
}

OutputType detect_output_type(std::string_view output, std::string_view command) {
  const std::string cmd_lower = rtk::str::to_lowercase(command);
  const std::string out_lower = rtk::str::to_lowercase(output);

  if (rtk::str::contains(cmd_lower, "test") ||
      (rtk::str::contains(out_lower, "passed") && rtk::str::contains(out_lower, "failed"))) {
    return OutputType::TestResults;
  } else if (rtk::str::contains(cmd_lower, "build") || rtk::str::contains(cmd_lower, "compile") ||
             rtk::str::contains(out_lower, "compiling")) {
    return OutputType::BuildOutput;
  } else if (rtk::str::contains(out_lower, "error:") || rtk::str::contains(out_lower, "warn:") ||
             rtk::str::contains(out_lower, "[info]")) {
    return OutputType::LogOutput;
  } else if (rtk::str::starts_with(rtk::str::trim_start(output), '{') ||
             rtk::str::starts_with(rtk::str::trim_start(output), '[')) {
    return OutputType::JsonOutput;
  } else {
    bool all_list_like = true;
    for (const std::string_view l : rtk::str::lines(output)) {
      if (!(l.size() < 200 && (rtk::str::contains(l, '\t')
                                   ? false
                                   : rtk::str::split_whitespace(l).size() < 10))) {
        all_list_like = false;
        break;
      }
    }
    if (all_list_like) return OutputType::ListOutput;
  }
  return OutputType::Generic;
}

void summarize_tests(std::string_view output, std::vector<std::string>& result) {
  result.push_back("Test Results:");

  size_t passed = 0;
  size_t failed = 0;
  size_t skipped = 0;
  std::vector<std::string> failures;

  for (const std::string_view line : rtk::str::lines(output)) {
    const std::string lower = rtk::str::to_lowercase(line);
    if (rtk::str::contains(lower, "passed") || rtk::str::contains(lower, "✓") ||
        rtk::str::contains(lower, "ok")) {
      // Try to extract number
      const std::optional<size_t> n = extract_number(lower, "passed");
      if (n.has_value()) {
        passed = *n;
      } else {
        passed += 1;
      }
    }
    if (rtk::str::contains(lower, "failed") || rtk::str::contains(lower, "[x]") ||
        rtk::str::contains(lower, "fail")) {
      const std::optional<size_t> n = extract_number(lower, "failed");
      if (n.has_value()) {
        failed = *n;
      }
      if (!rtk::str::contains(line, "0 failed")) {
        failures.push_back(std::string(line));
      }
    }
    if (rtk::str::contains(lower, "skipped") || rtk::str::contains(lower, "ignored")) {
      const std::optional<size_t> n1 = extract_number(lower, "skipped");
      const std::optional<size_t> n = n1.has_value() ? n1 : extract_number(lower, "ignored");
      if (n.has_value()) {
        skipped = *n;
      }
    }
  }

  result.push_back(fmt::format("   [ok] {} passed", passed));
  if (failed > 0) {
    result.push_back(fmt::format("   [FAIL] {} failed", failed));
  }
  if (skipped > 0) {
    result.push_back(fmt::format("   skip {} skipped", skipped));
  }

  if (!failures.empty()) {
    result.push_back("");
    result.push_back("   Failures:");
    for (size_t i = 0; i < failures.size() && i < 5; ++i) {
      result.push_back(fmt::format("   • {}", rtk::text::truncate(failures[i], 70)));
    }
  }
}

void summarize_build(std::string_view output, std::vector<std::string>& result) {
  result.push_back("Build Summary:");

  size_t errors = 0;
  size_t warnings = 0;
  size_t compiled = 0;
  std::vector<std::string> error_msgs;

  for (const std::string_view line : rtk::str::lines(output)) {
    const std::string lower = rtk::str::to_lowercase(line);
    if (rtk::str::contains(lower, "error") && !rtk::str::contains(lower, "0 error")) {
      errors += 1;
      if (error_msgs.size() < 5) {
        error_msgs.push_back(std::string(line));
      }
    }
    if (rtk::str::contains(lower, "warning") && !rtk::str::contains(lower, "0 warning")) {
      warnings += 1;
    }
    if (rtk::str::contains(lower, "compiling") || rtk::str::contains(lower, "compiled")) {
      compiled += 1;
    }
  }

  if (compiled > 0) {
    result.push_back(fmt::format("   {} crates/files compiled", compiled));
  }
  if (errors > 0) {
    result.push_back(fmt::format("   [error] {} errors", errors));
  }
  if (warnings > 0) {
    result.push_back(fmt::format("   [warn] {} warnings", warnings));
  }
  if (errors == 0 && warnings == 0) {
    result.push_back("   [ok] Build successful");
  }

  if (!error_msgs.empty()) {
    result.push_back("");
    result.push_back("   Errors:");
    for (const std::string& e : error_msgs) {
      result.push_back(fmt::format("   • {}", rtk::text::truncate(e, 70)));
    }
  }
}

void summarize_logs_quick(std::string_view output, std::vector<std::string>& result) {
  result.push_back("Log Summary:");

  size_t errors = 0;
  size_t warnings = 0;
  size_t info = 0;

  for (const std::string_view line : rtk::str::lines(output)) {
    const std::string lower = rtk::str::to_lowercase(line);
    if (rtk::str::contains(lower, "error") || rtk::str::contains(lower, "fatal")) {
      errors += 1;
    } else if (rtk::str::contains(lower, "warn")) {
      warnings += 1;
    } else if (rtk::str::contains(lower, "info")) {
      info += 1;
    }
  }

  result.push_back(fmt::format("   [error] {} errors", errors));
  result.push_back(fmt::format("   [warn] {} warnings", warnings));
  result.push_back(fmt::format("   [info] {} info", info));
}

void summarize_list(std::string_view output, std::vector<std::string>& result) {
  std::vector<std::string_view> lines;
  for (const std::string_view l : rtk::str::lines(output)) {
    if (!rtk::str::trim(l).empty()) lines.push_back(l);
  }
  result.push_back(fmt::format("List ({} items):", lines.size()));

  for (size_t i = 0; i < lines.size() && i < MAX_SUMMARY_LIST; ++i) {
    result.push_back(fmt::format("   • {}", rtk::text::truncate(lines[i], 70)));
  }
  if (lines.size() > MAX_SUMMARY_LIST) {
    result.push_back(fmt::format("   ... +{} more", lines.size() - MAX_SUMMARY_LIST));
  }
}

void summarize_json(std::string_view output, std::vector<std::string>& result) {
  result.push_back("JSON Output:");

  // Try to parse and show structure
  const rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(output);
  if (parsed.is_ok()) {
    const rtk::json::Value& value = parsed.value();
    const rtk::json::Value::array_t* arr = rtk::json::as_array(value);
    const rtk::json::Value::object_t* obj = rtk::json::as_object(value);
    if (arr != nullptr) {
      result.push_back(fmt::format("   Array with {} items", arr->size()));
    } else if (obj != nullptr) {
      result.push_back(fmt::format("   Object with {} keys:", obj->size()));
      size_t i = 0;
      for (const auto& [key, _] : *obj) {
        if (i >= MAX_SUMMARY_KEYS) break;
        result.push_back(fmt::format("   • {}", key));
        ++i;
      }
      if (obj->size() > MAX_SUMMARY_KEYS) {
        result.push_back(fmt::format("   ... +{} more keys", obj->size() - MAX_SUMMARY_KEYS));
      }
    } else {
      result.push_back(fmt::format("   {}", rtk::text::truncate(rtk::json::to_string(value), 100)));
    }
  } else {
    result.push_back("   (Invalid JSON)");
  }
}

void summarize_generic(std::string_view output, std::vector<std::string>& result) {
  const std::vector<std::string_view> lines = rtk::str::lines(output);

  result.push_back("Output:");

  // First few lines
  for (size_t i = 0; i < lines.size() && i < 5; ++i) {
    if (!rtk::str::trim(lines[i]).empty()) {
      result.push_back(fmt::format("   {}", rtk::text::truncate(lines[i], 75)));
    }
  }

  if (lines.size() > 10) {
    result.push_back("   ...");
    // Last few lines
    for (size_t i = lines.size() - 3; i < lines.size(); ++i) {
      if (!rtk::str::trim(lines[i]).empty()) {
        result.push_back(fmt::format("   {}", rtk::text::truncate(lines[i], 75)));
      }
    }
  }
}

std::optional<size_t> extract_number(std::string_view text, std::string_view after) {
  // `Regex::new(&format!(r"(\d+)\s*{}", after))`: the pattern is built at run time, so it is
  // compiled here rather than held in a function-local static.
  const rtk::Result<rtk::Regex> re =
      rtk::Regex::new_(fmt::format(R"((\d+)\s*{}))", after));
  if (re.is_err()) return std::nullopt;
  const std::optional<rtk::Captures> caps = re.value().captures(text);
  if (!caps.has_value()) return std::nullopt;
  const std::optional<rtk::Match> m = caps->get(1);
  if (!m.has_value()) return std::nullopt;
  return rtk::str::parse<size_t>(m->as_str());
}

}  // namespace detail

}  // namespace rtk::cmds::system::summary
