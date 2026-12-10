//! Filters pytest output to show only failures and the summary line.
#include "cmds/python/pytest_cmd.hpp"

#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/config.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/tee.hpp"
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

namespace rtk::cmds::python::pytest_cmd {

namespace detail {

const rtk::Regex& PYTEST_SUMMARY_RE() {
  static const rtk::Regex re(
      R"re(^(?:=+\s*)?\d+ [^,\r\n=]+?(?:, \d+ [^,\r\n=]+?)* in \d+(?:\.\d+)?(?:s| seconds)(?: \((?:\d+ days?, )?\d+:\d{2}:\d{2}\))?(?:\s*=+)?$)re");
  return re;
}

/// Read only by `build_pytest_summary`, which lives outside `detail` in C++ because Rust
/// declares it as a private free function after `filter_pytest_output`.
constexpr size_t MAX_TRACEBACK_LINES = 3;
constexpr size_t MAX_ERROR_LINES = 4;

// Private in Rust and reached by no test module, so they stay in the .cpp; C++ needs them
// declared ahead of `filter_pytest_output`, which calls them before their definitions.
bool is_error_line(std::string_view line);
bool is_block_header(std::string_view line);
std::optional<std::string_view> frame_file(std::string_view line);
bool is_captured_section(std::string_view line);
std::string build_pytest_summary(std::string_view summary,
                                 const std::vector<std::string>& _test_files,
                                 const std::vector<std::string>& failures,
                                 const std::vector<std::string>& xfail_lines);

std::vector<std::string_view> injected_args(const std::vector<std::string>& args) {
  using rtk::core::arg_tokenizer::Token;
  using rtk::core::arg_tokenizer::TokenKind;
  const std::vector<Token> tokens = rtk::core::arg_tokenizer::tokenize_grammar(args, PYTEST_GRAMMAR);
  std::optional<std::string_view> tb;
  for (const Token& t : tokens) {
    if (t.kind == TokenKind::Long && t.text == "tb") {
      if (std::optional<std::string_view> value = t.value(tokens)) {
        tb = value;  // `.next_back()`: the last match wins
      }
    }
  }
  const auto has_flag = [&](std::string_view short_, std::string_view long_) {
    for (const Token& t : tokens) {
      if ((t.kind == TokenKind::Short && t.text == short_) ||
          (t.kind == TokenKind::Long && t.text == long_)) {
        return true;
      }
    }
    return false;
  };
  const bool has_quiet_flag = has_flag("q", "quiet");
  const bool has_report_flag = has_flag("r", "report-chars");

  std::vector<std::string_view> injected;
  if (!tb.has_value()) {
    injected.push_back("--tb=short");
  }
  if (!has_quiet_flag) {
    injected.push_back("-q");
  }
  // Surface xfailed/xpassed (and their reasons) in the short summary section
  // so the compact output can report expected failures and — crucially —
  // unexpected passes (XPASS), which signal a behavior change.
  if (!has_report_flag) {
    injected.push_back(tb == std::optional<std::string_view>("no") ? "-rfExX" : "-rxX");
  }
  return injected;
}

}  // namespace detail

std::string filter_pytest_output(std::string_view output_in) {
  using detail::ParseState;

  // pytest colors its summary even when piped (force-color CI/venv setups), and the
  // `N passed` / FAILURES anchors below never match through ANSI codes. The parser owns
  // the stripping, as `filter_phpunit_output` does, so no caller carries a precondition.
  const std::string cleaned = rtk::core::utils::strip_ansi(output_in);
  const std::string_view output = cleaned;
  ParseState state = ParseState::Header;
  std::vector<std::string> test_files;
  std::vector<std::string> failures;
  std::vector<std::string> current_failure;
  std::vector<std::string> xfail_lines;
  std::string summary_line;

  for (std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);

    // State transitions
    if (rtk::str::starts_with(trimmed, "===") && rtk::str::contains(trimmed, "test session starts")) {
      state = ParseState::Header;
      continue;
      // pytest prints setup/teardown/collection errors in an ERRORS section
      // shaped like FAILURES, so both feed the same failure blocks.
    } else if (rtk::str::starts_with(trimmed, "===") &&
               (rtk::str::contains(trimmed, "FAILURES") || rtk::str::contains(trimmed, "ERRORS"))) {
      state = ParseState::Failures;
      if (!current_failure.empty()) {
        failures.push_back(rtk::str::join(current_failure, "\n"));
        current_failure.clear();
      }
      continue;
    } else if (rtk::str::starts_with(trimmed, "===") &&
               rtk::str::contains(trimmed, "short test summary")) {
      state = ParseState::Summary;
      // Save current failure if any
      if (!current_failure.empty()) {
        failures.push_back(rtk::str::join(current_failure, "\n"));
        current_failure.clear();
      }
      continue;
    } else if (detail::PYTEST_SUMMARY_RE().is_match(trimmed)) {
      summary_line = std::string(trimmed);
      continue;
    }

    // Process based on state
    switch (state) {
      case ParseState::Header:
        if (rtk::str::starts_with(trimmed, "collected")) {
          state = ParseState::TestProgress;
        }
        break;
      case ParseState::TestProgress:
        // Lines like "tests/test_foo.py ....  [ 40%]"
        if (!trimmed.empty() && !rtk::str::starts_with(trimmed, "===") &&
            (rtk::str::contains(trimmed, ".py") || rtk::str::contains(trimmed, "%]"))) {
          test_files.push_back(std::string(trimmed));
        }
        break;
      case ParseState::Failures: {
        // Collect failure details
        if (rtk::str::starts_with(trimmed, "===") &&
            rtk::str::trim(rtk::str::trim_matches(trimmed, U'=')) == "warnings summary") {
          if (!current_failure.empty()) {
            failures.push_back(rtk::str::join(current_failure, "\n"));
            current_failure.clear();
          }
          state = ParseState::TestProgress;
        } else if (detail::is_block_header(trimmed)) {
          // New failure section
          if (!current_failure.empty()) {
            failures.push_back(rtk::str::join(current_failure, "\n"));
            current_failure.clear();
          }
          current_failure.push_back(std::string(trimmed));
        } else if (!trimmed.empty() && !rtk::str::starts_with(trimmed, "===")) {
          current_failure.push_back(std::string(rtk::str::trim_end(line)));
        }
        break;
      }
      case ParseState::Summary:
        // FAILED test lines
        if (rtk::str::starts_with(trimmed, "FAILED") || rtk::str::starts_with(trimmed, "ERROR")) {
          failures.push_back(std::string(trimmed));
        } else if (rtk::str::starts_with(trimmed, "XFAIL") ||
                   rtk::str::starts_with(trimmed, "XPASS")) {
          xfail_lines.push_back(std::string(trimmed));
        }
        break;
    }
  }

  // Save last failure if any
  if (!current_failure.empty()) {
    failures.push_back(rtk::str::join(current_failure, "\n"));
  }

  // Build compact output
  return detail::build_pytest_summary(summary_line, test_files, failures, xfail_lines);
}

namespace detail {

std::string build_pytest_summary(std::string_view summary,
                                 const std::vector<std::string>& _test_files,
                                 const std::vector<std::string>& failures,
                                 const std::vector<std::string>& xfail_lines) {
  const PytestCounts counts = parse_summary_line(summary);
  const size_t passed = counts.passed;
  const size_t failed = counts.failed;
  const size_t skipped = counts.skipped;
  const size_t xfailed = counts.xfailed;
  const size_t xpassed = counts.xpassed;
  const size_t errors = counts.errors;
  const std::optional<std::string>& duration = counts.duration;

  if (passed == 0 && failed == 0 && skipped == 0 && xfailed == 0 && xpassed == 0 && errors == 0) {
    return std::string(PYTEST_NO_TESTS);
  }

  const bool extras_present =
      skipped > 0 || xfailed > 0 || xpassed > 0 || !xfail_lines.empty();
  const std::string duration_suffix =
      duration.has_value() ? fmt::format(" in {}", *duration) : std::string();

  if (failed == 0 && errors == 0 && passed > 0 && !extras_present) {
    return fmt::format("Pytest: {} passed{}", passed, duration_suffix);
  }

  std::string result;
  result += fmt::format("Pytest: {} passed, {} failed", passed, failed);
  if (skipped > 0) {
    result += fmt::format(", {} skipped", skipped);
  }
  if (xfailed > 0) {
    result += fmt::format(", {} xfailed", xfailed);
  }
  if (xpassed > 0) {
    result += fmt::format(", {} xpassed", xpassed);
  }
  if (errors > 0) {
    const std::string_view noun = errors == 1 ? "error" : "errors";
    result += fmt::format(", {} {}", errors, noun);
  }
  result += duration_suffix;
  result += '\n';

  // Surface xfail/xpass entries (with their reasons) — XPASS in particular
  // signals that something expected-to-fail now passes.
  if (!xfail_lines.empty()) {
    result += "\nExpected-failure outcomes:\n";
    for (size_t at = 0; at < xfail_lines.size() && at < MAX_XFAIL; at++) {
      result += fmt::format("  {}\n", rtk::core::utils::truncate(xfail_lines[at], 120));
    }
    if (xfail_lines.size() > MAX_XFAIL) {
      result += fmt::format("  … +{} more\n", xfail_lines.size() - MAX_XFAIL);
      const std::string all_xfail = rtk::str::join(xfail_lines, "\n");
      if (std::optional<std::string> hint =
              rtk::core::tee::force_tee_tail_hint(all_xfail, "pytest-xfail", MAX_XFAIL + 1)) {
        result += fmt::format("  {}\n", *hint);
      }
    }
  }

  if (failures.empty()) {
    return std::string(rtk::str::trim(result));
  }

  // Show failures (limit to key information)
  result += "\nFailures:\n";

  for (size_t i = 0; i < failures.size() && i < MAX_PYTEST_FAILURES; i++) {
    const std::string& failure = failures[i];
    // Extract test name and key error info
    const std::vector<std::string_view> lines = rtk::str::lines(failure);

    // First line is usually test name (after ___)
    if (!lines.empty()) {
      const std::string_view first_line = lines.front();
      if (is_block_header(first_line)) {
        // Extract test name between ___
        const std::string_view test_name =
            rtk::str::trim(rtk::str::trim_matches(first_line, U'_'));
        // ERRORS section headers read "ERROR at setup of test_x" / "ERROR collecting x.py"
        std::optional<std::string_view> what = rtk::str::strip_prefix(test_name, "ERROR ");
        if (what.has_value()) {
          result += fmt::format("{}. [ERROR] {}\n", i + 1, *what);
        } else {
          result += fmt::format("{}. [FAIL] {}\n", i + 1, test_name);
        }
      } else if (rtk::str::starts_with(first_line, "FAILED") ||
                 rtk::str::starts_with(first_line, "ERROR")) {
        // Summary format: "FAILED tests/test_foo.py::test_bar - AssertionError"
        const std::vector<std::string_view> parts = rtk::str::split(first_line, " - ");
        if (!parts.empty()) {
          const std::string_view test_path = parts.front();
          std::string_view label;
          std::string_view test_name;
          if (std::optional<std::string_view> name = rtk::str::strip_prefix(test_path, "ERROR ")) {
            label = "ERROR";
            test_name = *name;
          } else {
            label = "FAIL";
            test_name = rtk::str::trim_start_matches(test_path, "FAILED ");
          }
          result += fmt::format("{}. [{}] {}\n", i + 1, label, test_name);
        }
        if (parts.size() > 1) {
          result += fmt::format("     {}\n", rtk::core::utils::truncate(parts[1], 100));
        }
        continue;
      }
    }

    // Show relevant error lines (assertions, errors, file locations)
    std::vector<std::string_view> body;
    bool collecting = false;
    if (!lines.empty() && is_block_header(lines.front())) {
      body.assign(lines.begin() + 1, lines.end());
      collecting = rtk::str::contains(lines.front(), " ERROR collecting ");
    } else {
      body = lines;
      collecting = false;
    }
    size_t traceback_end = body.size();
    for (size_t at = 0; at < body.size(); at++) {
      if (is_captured_section(body[at])) {
        traceback_end = at;
        break;
      }
    }
    const std::vector<std::string_view> traceback(body.begin(),
                                                  body.begin() + static_cast<std::ptrdiff_t>(traceback_end));
    const auto frame = [](std::string_view l) {
      return !is_error_line(l) && frame_file(l).has_value();
    };
    std::optional<size_t> location;
    for (size_t at = traceback.size(); at > 0; at--) {
      if (frame(traceback[at - 1])) {
        location = at - 1;
        break;
      }
    }
    std::optional<std::string_view> location_file;
    if (location.has_value()) {
      location_file = frame_file(traceback[*location]);
    }
    std::optional<size_t> anchor;
    for (size_t at = 0; at < traceback.size(); at++) {
      if (frame(traceback[at])) {
        const bool same_file = frame_file(traceback[at]) == location_file;
        if (!(collecting || same_file)) {
          anchor = at;
        }
        break;
      }
    }
    size_t error_total = 0;
    for (std::string_view l : traceback) {
      if (is_error_line(l)) error_total++;
    }
    const size_t error_shown = std::min(error_total, MAX_ERROR_LINES);
    const size_t error_head = error_shown / 2;
    const size_t error_tail_start = error_total - (error_shown - error_head);
    size_t context_left = MAX_TRACEBACK_LINES > (error_shown + (location.has_value() ? 1 : 0) +
                                                 (anchor.has_value() ? 1 : 0))
                              ? MAX_TRACEBACK_LINES - (error_shown +
                                                       (location.has_value() ? 1 : 0) +
                                                       (anchor.has_value() ? 1 : 0))
                              : 0;
    size_t error_index = 0;
    for (size_t index = 0; index < body.size(); index++) {
      const std::string_view line = body[index];
      bool show = false;
      if (index < traceback_end && is_error_line(line)) {
        error_index += 1;
        if (error_index == error_head + 1 && error_tail_start > error_head) {
          const size_t hidden = error_tail_start - error_head;
          const std::string_view noun = hidden == 1 ? "line" : "lines";
          result += fmt::format("     … +{} more E {}\n", hidden, noun);
        }
        show = error_index <= error_head || error_index > error_tail_start;
      } else if (std::optional<size_t>(index) == location ||
                 std::optional<size_t>(index) == anchor) {
        show = true;
      } else {
        const std::string_view trimmed = rtk::str::trim(line);
        const std::string line_lower = rtk::str::to_lowercase(line);
        const bool is_relevant = rtk::str::starts_with(trimmed, U'>') ||
                                 rtk::str::starts_with(trimmed, U'E') ||
                                 rtk::str::contains(line_lower, "assert") ||
                                 rtk::str::contains(line_lower, "error") ||
                                 rtk::str::contains(line, ".py:");
        const bool fits = is_relevant && context_left > 0;
        if (fits) {
          context_left -= 1;
        }
        show = fits;
      }
      if (show) {
        result += fmt::format("     {}\n", rtk::core::utils::truncate(rtk::str::trim(line), 100));
      }
    }

    if (i + 1 < failures.size()) {
      result += '\n';
    }
  }

  if (failures.size() > MAX_PYTEST_FAILURES) {
    result += fmt::format("\n… +{} more failures\n", failures.size() - MAX_PYTEST_FAILURES);
    const std::string all_failures = rtk::str::join(failures, "\n\n");
    if (std::optional<std::string> hint =
            rtk::core::tee::force_tee_hint(all_failures, "pytest-failures")) {
      result += fmt::format("  {}\n", *hint);
    }
  }

  return std::string(rtk::str::trim(result));
}

}  // namespace detail

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  const bool has_pytest = rtk::core::utils::tool_exists("pytest");
  rtk::Command cmd =
      has_pytest ? rtk::core::utils::resolved_command("pytest")
                 : rtk::core::utils::resolved_command("python");
  if (!has_pytest) {
    cmd.arg("-m").arg("pytest");
  }

  const std::vector<std::string_view> injected = detail::injected_args(args);
  cmd.args(injected);
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: pytest {} {}", rtk::str::join(injected, " "),
                      rtk::str::join(args, " "));
  }

  return rtk::core::runner::run_filtered_with_exit(
      std::move(cmd), "pytest", rtk::core::shell::display_args(args),
      [](std::string_view raw, int32_t exit_code) {
        const std::string filtered = filter_pytest_output(raw);
        // Any other failure parsed as empty means the run broke before reporting.
        if (exit_code != 0 && exit_code != detail::PYTEST_EXIT_NO_TESTS &&
            filtered == detail::PYTEST_NO_TESTS) {
          return rtk::core::utils::truncate(rtk::str::trim(rtk::core::utils::strip_ansi(raw)),
                                            rtk::core::config::limits().passthrough_max_chars);
        }
        return filtered;
      },
      rtk::core::runner::RunOptions::stdout_only().tee("pytest"));
}

namespace detail {

bool is_error_line(std::string_view line) {
  std::optional<std::string_view> rest = rtk::str::strip_prefix(line, "E ");
  return rest.has_value() && !rtk::str::starts_with(rtk::str::trim_start(*rest), "= ");
}

bool is_block_header(std::string_view line) {
  const std::string_view no_underscores = rtk::str::trim_start_matches(line, U'_');
  std::optional<std::string_view> after_space = rtk::str::strip_prefix(no_underscores, U' ');
  if (!after_space.has_value()) {
    return false;
  }
  std::optional<std::string_view> title =
      rtk::str::strip_suffix(rtk::str::trim_end_matches(*after_space, U'_'), U' ');
  if (!title.has_value()) {
    return false;
  }
  for (char32_t c : rtk::str::chars(*title)) {
    if (c != U'_' && !rtk::str::is_whitespace(c)) {
      return true;
    }
  }
  return false;
}

std::optional<std::string_view> frame_file(std::string_view line) {
  if (!line.empty()) {
    const std::pair<char32_t, size_t> first = rtk::str::decode_at(line, 0);
    if (rtk::str::is_whitespace(first.first) || first.first == U'>') {
      return std::nullopt;
    }
  }
  std::optional<size_t> at;
  for (size_t index : rtk::str::match_indices(line, ".py:")) {
    const std::string_view after = rtk::str::slice(line, index + 4);
    if (!after.empty()) {
      const std::pair<char32_t, size_t> c = rtk::str::decode_at(after, 0);
      if (rtk::str::is_ascii_digit(c.first)) {
        at = index;
        break;
      }
    }
  }
  if (!at.has_value()) {
    return std::nullopt;
  }
  const std::string_view file = rtk::str::slice(line, 0, *at + 3);
  if (rtk::str::contains(file, " = ")) {
    return std::nullopt;
  }
  return file;
}

bool is_captured_section(std::string_view line) {
  return rtk::str::starts_with(line, "---") && rtk::str::contains(line, " Captured ");
}

std::optional<std::string> parse_duration(std::string_view summary) {
  const std::string_view unwrapped =
      rtk::str::trim(rtk::str::trim_matches(rtk::str::trim(summary), U'='));
  const std::optional<std::pair<std::string_view, std::string_view>> in_split =
      rtk::str::rsplit_once(unwrapped, " in ");
  if (!in_split.has_value()) {
    return std::nullopt;
  }
  const std::string_view duration_tail = in_split->second;
  const std::vector<std::string_view> words = rtk::str::split_whitespace(duration_tail);
  if (words.empty()) {
    return std::nullopt;
  }
  const std::string_view duration = words.front();
  std::optional<std::string_view> seconds;
  if (std::optional<std::string_view> stripped = rtk::str::strip_suffix(duration, U's')) {
    seconds = stripped;
  } else if (words.size() > 1 && words[1] == "seconds") {
    seconds = duration;
  } else {
    return std::nullopt;
  }
  if (!rtk::str::parse<double>(*seconds).has_value()) {
    return std::nullopt;
  }
  return fmt::format("{}s", *seconds);
}

PytestCounts parse_summary_line(std::string_view summary) {
  PytestCounts counts;
  counts.duration = parse_duration(summary);

  // Parse lines like "=== 4 passed, 1 failed, 2 xfailed, 1 xpassed in 0.50s ==="
  for (std::string_view part : rtk::str::split(summary, U',')) {
    const std::vector<std::string_view> words = rtk::str::split_whitespace(part);
    for (size_t i = 0; i < words.size(); i++) {
      if (i == 0) {
        continue;
      }
      const std::optional<size_t> n = rtk::str::parse<size_t>(words[i - 1]);
      if (!n.has_value()) {
        continue;
      }
      const std::string_view word = words[i];
      // Order matters: "xpassed"/"xfailed" contain "passed"/"failed".
      if (rtk::str::contains(word, "xpassed")) {
        counts.xpassed = *n;
      } else if (rtk::str::contains(word, "xfailed")) {
        counts.xfailed = *n;
      } else if (rtk::str::contains(word, "passed")) {
        counts.passed = *n;
      } else if (rtk::str::contains(word, "failed")) {
        counts.failed = *n;
      } else if (rtk::str::contains(word, "skipped")) {
        counts.skipped = *n;
      } else if (rtk::str::starts_with(word, "error")) {
        counts.errors = *n;
      }
    }
  }

  return counts;
}

}  // namespace detail

}  // namespace rtk::cmds::python::pytest_cmd
