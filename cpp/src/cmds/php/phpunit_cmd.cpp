// Port of src/cmds/php/phpunit_cmd.rs.
#include "cmds/php/phpunit_cmd.hpp"

#include "cmds/php/utils.hpp"
#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"

#include <fmt/format.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::php::phpunit_cmd {

namespace detail {

namespace {

constexpr size_t MAX_FAILURES_SHOWN = 10;
constexpr size_t MAX_DETAIL_LINES_PER_FAILURE = 2;

// PHPUnit prints each failure heading as "N) Class::method". Anchor to that
// exact shape so detail lines that merely start with a digit and contain ')'
// (e.g. "5 of 10 assertions passed in Foo::bar()") don't split a block.
const rtk::Regex& FAILURE_HEADING_RE() {
  static const rtk::Regex r(R"(^\d+\) \S)");
  return r;
}

}  // namespace

bool is_numbered_failure_heading(std::string_view line) { return FAILURE_HEADING_RE().is_match(line); }

std::string build_success_with_skipped(std::string_view output) {
  const Counts counts = parse_counts(output);
  if (counts.skipped > 0) {
    return fmt::format("PHPUnit: {} tests, {} assertions, {} skipped", counts.tests,
                       counts.assertions, counts.skipped);
  } else {
    return fmt::format("PHPUnit: {} tests, {} assertions", counts.tests, counts.assertions);
  }
}

std::string build_phpunit_summary(std::string_view output,
                                  const std::vector<std::vector<std::string>>& failures) {
  const Counts counts = parse_counts(output);

  // PHPUnit separates failures (assertion mismatches) from errors (thrown
  // exceptions); report them distinctly rather than lumping under "failures".
  std::string result = fmt::format("PHPUnit: {} tests, {} assertions, {} failures", counts.tests,
                                   counts.assertions, counts.failures);
  if (counts.errors > 0) {
    result += fmt::format(", {} errors", counts.errors);
  }
  result.push_back('\n');

  for (size_t i = 0; i < failures.size() && i < MAX_FAILURES_SHOWN; ++i) {
    const std::vector<std::string>& failure_lines = failures[i];
    if (!failure_lines.empty()) {
      result += fmt::format("\n{}\n", failure_lines.front());
    }
    for (size_t j = 1; j < failure_lines.size() && j <= MAX_DETAIL_LINES_PER_FAILURE; ++j) {
      result += fmt::format("  {}\n", failure_lines[j]);
    }
  }

  if (failures.size() > MAX_FAILURES_SHOWN) {
    result += fmt::format("\n... +{} more failures\n", failures.size() - MAX_FAILURES_SHOWN);
  }

  return std::string(rtk::str::trim(result));
}

Counts parse_counts(std::string_view output) {
  Counts counts{};

  for (std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);
    if (!rtk::str::starts_with(trimmed, "Tests:")) {
      continue;
    }

    for (std::string_view part : rtk::str::split(trimmed, ',')) {
      const std::vector<std::string_view> words = rtk::str::split_whitespace(part);
      const std::string_view key = words.empty() ? std::string_view("") : words[0];
      const std::string_view raw_val = words.size() > 1 ? words[1] : std::string_view("");
      const std::string_view val_text = rtk::str::trim_end_matches(raw_val, ".");
      const size_t val = rtk::str::parse<size_t>(val_text).value_or(0);

      if (key == "Tests:") {
        counts.tests = val;
      } else if (key == "Assertions:") {
        counts.assertions = val;
      } else if (rtk::str::starts_with(key, "Failures")) {
        counts.failures += val;
      } else if (rtk::str::starts_with(key, "Errors")) {
        counts.errors += val;
      } else if (rtk::str::starts_with(key, "Skipped")) {
        counts.skipped = val;
      }
    }
  }

  return counts;
}

}  // namespace detail

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = utils::php_tool_command("phpunit");
  cmd.args(args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: phpunit {}", rtk::str::join(args, " "));
  }

  const std::string args_display = rtk::core::shell::display_args(args);
  return rtk::core::runner::run_filtered(std::move(cmd), "phpunit", args_display,
                                         filter_phpunit_output,
                                         rtk::core::runner::RunOptions::stdout_only().tee("phpunit"));
}

std::string filter_phpunit_output(std::string_view output) {
  // PHPUnit colorizes its result line and progress with ANSI under
  // `--colors=always`; without stripping, the "OK ("/"FAILURES!"/"Tests:"
  // anchors below never match and real counts are lost.
  const std::string cleaned = utils::strip_ansi_and_controls(output);
  output = cleaned;

  std::vector<std::vector<std::string>> failures;
  std::vector<std::string> current;
  bool in_failures = false;

  for (std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);

    if (rtk::str::starts_with(trimmed, "OK (")) {
      return fmt::format("PHPUnit: {}", trimmed);
    }

    if (rtk::str::starts_with(trimmed, "OK, but")) {
      return detail::build_success_with_skipped(output);
    }

    if ((rtk::str::starts_with(trimmed, "There was") ||
         rtk::str::starts_with(trimmed, "There were")) &&
        (rtk::str::contains(trimmed, "failure") || rtk::str::contains(trimmed, "error"))) {
      in_failures = true;
      continue;
    }

    if (trimmed == "FAILURES!" || trimmed == "ERRORS!") {
      if (!current.empty()) {
        failures.push_back(std::move(current));
        current = std::vector<std::string>();
      }
      in_failures = false;
      continue;
    }

    if (in_failures) {
      if (detail::is_numbered_failure_heading(trimmed)) {
        if (!current.empty()) {
          failures.push_back(std::move(current));
          current = std::vector<std::string>();
        }
        current.push_back(std::string(trimmed));
      } else if (!trimmed.empty()) {
        current.push_back(std::string(trimmed));
      }
    }
  }

  if (!current.empty()) {
    failures.push_back(std::move(current));
  }

  if (failures.empty()) {
    const detail::Counts counts = detail::parse_counts(output);
    if (counts.tests > 0) {
      return fmt::format("PHPUnit: {} tests, {} assertions", counts.tests, counts.assertions);
    }
    return "PHPUnit: ok";
  }

  return detail::build_phpunit_summary(output, failures);
}

}  // namespace rtk::cmds::php::phpunit_cmd
