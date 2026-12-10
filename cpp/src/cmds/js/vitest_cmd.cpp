// Port of src/cmds/js/vitest_cmd.rs.
#include "cmds/js/vitest_cmd.hpp"

#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/config.hpp"
#include "core/runner.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"
#include "parser/mod.hpp"
#include "parser/types.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::js::vitest_cmd {

// ---- serde ----------------------------------------------------------------------

rtk::Result<VitestTest> VitestTest::from_json(const json::Value& v) {
  VitestTest out;
  out.full_name = RTK_TRY(json::field<std::string>(v, "fullName"));
  out.status = RTK_TRY(json::field<std::string>(v, "status"));
  out.failure_messages = RTK_TRY(json::field<std::vector<std::string>>(v, "failureMessages"));
  return out;
}

rtk::Result<VitestTestFile> VitestTestFile::from_json(const json::Value& v) {
  VitestTestFile out;
  out.name = RTK_TRY(json::field<std::string>(v, "name"));
  out.assertion_results = RTK_TRY(json::field<std::vector<VitestTest>>(v, "assertionResults"));
  return out;
}

rtk::Result<VitestJsonOutput> VitestJsonOutput::from_json(const json::Value& v) {
  VitestJsonOutput out;
  out.test_results = RTK_TRY(json::field<std::vector<VitestTestFile>>(v, "testResults"));
  out.num_total_tests = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "numTotalTests")));
  out.num_passed_tests = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "numPassedTests")));
  out.num_failed_tests = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "numFailedTests")));
  out.num_pending_tests =
      static_cast<size_t>(RTK_TRY(json::field_or_default<uint64_t>(v, "numPendingTests")));
  return out;
}

namespace detail {

std::vector<parser::types::TestFailure> extract_failures_from_json(const VitestJsonOutput& json) {
  std::vector<parser::types::TestFailure> failures;

  for (const VitestTestFile& file : json.test_results) {
    for (const VitestTest& test : file.assertion_results) {
      if (test.status == "failed") {
        const std::string error_message = rtk::str::join(test.failure_messages, "\n");
        parser::types::TestFailure failure;
        failure.test_name = test.full_name;
        failure.file_path = file.name;
        failure.error_message = error_message;
        failure.stack_trace = std::nullopt;
        failures.push_back(std::move(failure));
      }
    }
  }

  return failures;
}

/// `static TESTS_RE: LazyLock<Regex>` — a function-local static, compiled once.
const rtk::Regex& tests_re() {
  static const rtk::Regex re(R"(Tests\s+(?:(\d+)\s+failed\s+\|\s+)?(\d+)\s+passed)");
  return re;
}

const rtk::Regex& duration_re() {
  static const rtk::Regex re(R"(Duration\s+([\d.]+)(ms|s))");
  return re;
}

/// Tier 2: Extract test statistics using regex (degraded mode)
std::optional<parser::types::TestResult> extract_stats_regex(std::string_view output) {
  const std::string clean_output = rtk::core::utils::strip_ansi(output);

  size_t passed = 0;
  size_t failed = 0;
  size_t total = 0;

  // Parse test counts
  if (std::optional<rtk::Captures> caps = tests_re().captures(clean_output)) {
    if (std::optional<rtk::Match> fail_str = caps->get(1)) {
      failed = rtk::str::parse<size_t>(fail_str->as_str()).value_or(0);
    }
    if (std::optional<rtk::Match> pass_str = caps->get(2)) {
      passed = rtk::str::parse<size_t>(pass_str->as_str()).value_or(0);
    }
    total = passed + failed;
  }

  // Parse duration
  std::optional<uint64_t> duration_ms;
  if (std::optional<rtk::Captures> caps = duration_re().captures(clean_output)) {
    std::optional<double> value = rtk::str::parse<double>((*caps)[1]);
    if (value) {
      const std::string_view unit = (*caps)[2];
      duration_ms = unit == "ms" ? static_cast<uint64_t>(*value)
                                 : static_cast<uint64_t>(*value * 1000.0);
    }
  }

  // Only return if we found valid data
  if (total > 0) {
    parser::types::TestResult result;
    result.total = total;
    result.passed = passed;
    result.failed = failed;
    result.skipped = 0;
    result.duration_ms = duration_ms;
    result.failures = extract_failures_regex(clean_output);
    return result;
  } else {
    return std::nullopt;
  }
}

/// Extract failures using regex
std::vector<parser::types::TestFailure> extract_failures_regex(std::string_view output) {
  std::vector<parser::types::TestFailure> failures;
  const std::vector<std::string_view> lines = rtk::str::lines(output);
  size_t i = 0;

  while (i < lines.size()) {
    const std::string_view line = lines[i];
    if (rtk::str::contains(line, "[x]") || rtk::str::contains(line, "FAIL")) {
      std::vector<std::string> error_lines{std::string(line)};
      i += 1;

      // Collect subsequent indented lines
      while (i < lines.size() && rtk::str::starts_with(lines[i], "  ")) {
        error_lines.push_back(std::string(rtk::str::trim(lines[i])));
        i += 1;
      }

      if (!error_lines.empty()) {
        parser::types::TestFailure failure;
        failure.test_name = error_lines[0];
        failure.file_path = std::string();
        // `error_lines[1..].join("\n")` — an empty slice for a one-line block.
        std::vector<std::string> rest;
        for (size_t k = 1; k < error_lines.size(); k++) rest.push_back(error_lines[k]);
        failure.error_message = rtk::str::join(rest, "\n");
        failure.stack_trace = std::nullopt;
        failures.push_back(std::move(failure));
      }
    } else {
      i += 1;
    }
  }

  return failures;
}

}  // namespace detail

// ---- OutputParser ---------------------------------------------------------------

parser::ParseResult<VitestParser::Output> VitestParser::parse(std::string_view input) {
  // Tier 1: Try JSON parsing (with extraction fallback for pnpm/dotenv prefixes)
  rtk::Result<VitestJsonOutput> json_result = rtk::json::from_str(input).and_then(
      [](const json::Value& value) { return VitestJsonOutput::from_json(value); });
  if (json_result.is_err()) {
    const rtk::Error first_err = json_result.error();
    // Fallback: Try extracting JSON object from prefixed output
    if (std::optional<std::string_view> extracted = parser::extract_json_object(input)) {
      json_result = rtk::json::from_str(*extracted).and_then(
          [](const json::Value& value) { return VitestJsonOutput::from_json(value); });
    } else {
      json_result = rtk::Err(first_err);
    }
  }

  if (json_result.is_ok()) {
    const VitestJsonOutput& json = json_result.value();
    std::vector<parser::types::TestFailure> failures = detail::extract_failures_from_json(json);

    parser::types::TestResult result;
    result.total = json.num_total_tests;
    result.passed = json.num_passed_tests;
    result.failed = json.num_failed_tests;
    result.skipped = json.num_pending_tests;
    result.duration_ms = std::nullopt;
    result.failures = std::move(failures);

    return parser::Full<parser::types::TestResult>{std::move(result)};
  } else {
    // Tier 2: Try regex extraction (only fires if user overrides --reporter flag)
    std::optional<parser::types::TestResult> result = detail::extract_stats_regex(input);
    if (result) {
      return parser::Degraded<parser::types::TestResult>{
          std::move(*result),
          {fmt::format("JSON parse failed: {}", json_result.error().to_string())}};
    } else {
      // Tier 3: Passthrough
      return parser::Passthrough{parser::truncate_passthrough(input)};
    }
  }
}

namespace detail {

TestInvocation vitest_invocation(const std::vector<std::string>& args) {
  const bool passthrough = has_explicit_vitest_reporter(args);
  std::vector<std::string> effective{"run"};

  if (!passthrough) {
    effective.push_back("--reporter=json");
  }

  for (const std::string& arg : args) {
    if (should_skip_vitest_arg(arg)) {
      continue;
    }
    effective.push_back(arg);
  }

  TestInvocation invocation;
  invocation.framework = "vitest";
  invocation.args = std::move(effective);
  invocation.passthrough = passthrough;
  return invocation;
}

TestInvocation jest_invocation(const std::vector<std::string>& args) {
  // jest has no `run` subcommand and would read a leading `run` as a path
  // pattern; rtk drops it by the same convention as the `jest run` rewrite
  // rule. A later `run` is forwarded: a flag value (`-t run`) or a pattern.
  //
  // `args.split_first()`: `Some((first, rest)) if first == "run"` → the tail.
  std::vector<std::string> remaining(args);
  if (!remaining.empty() && remaining.front() == "run") {
    remaining.erase(remaining.begin());
  }
  std::vector<std::string> effective{
      // Force non-watch mode
      "--no-watch",
      // Enable JSON structured output
      "--json"};
  for (const std::string& arg : remaining) {
    if (!should_skip_jest_arg(arg)) {
      effective.push_back(arg);
    }
  }
  TestInvocation invocation;
  invocation.framework = "jest";
  invocation.args = std::move(effective);
  invocation.passthrough = false;
  return invocation;
}

bool should_skip_jest_arg(std::string_view arg) {
  return rtk::str::starts_with(arg, "--json") || rtk::str::starts_with(arg, "--reporter") ||
         rtk::str::starts_with(arg, "--watch");
}

FormattedTestOutput FormattedTestOutput::new_(std::string text) {
  FormattedTestOutput out;
  out.text = std::move(text);
  out.truncated = false;
  out.is_parse_failure = false;
  return out;
}

FormattedTestOutput FormattedTestOutput::truncated_(std::string text) {
  FormattedTestOutput out;
  out.text = std::move(text);
  out.truncated = true;
  out.is_parse_failure = false;
  return out;
}

FormattedTestOutput FormattedTestOutput::parse_failure() && {
  is_parse_failure = true;
  return std::move(*this);
}

bool has_explicit_vitest_reporter(const std::vector<std::string>& args) {
  for (const std::string& arg : args) {
    if (arg == "--reporter" || rtk::str::starts_with(arg, "--reporter=")) return true;
  }
  return false;
}

bool should_skip_vitest_arg(std::string_view arg) {
  return arg == "run" || rtk::str::starts_with(arg, "--json") ||
         rtk::str::starts_with(arg, "--watch");
}

FormattedTestOutput format_test_output(std::string_view framework, std::string_view stdout_,
                                      std::string_view combined, bool passthrough_requested,
                                      uint8_t verbose) {
  if (passthrough_requested) {
    return format_passthrough_output(combined);
  }

  parser::ParseResult<parser::types::TestResult> parse_result = VitestParser::parse(stdout_);
  const parser::FormatMode mode = parser::from_verbosity(verbose);
  if (const auto* full = parse_result.full()) {
    if (verbose > 0) {
      rtk::io::eprintln("{} run (Tier 1: Full JSON parse)", framework);
    }
    return FormattedTestOutput::new_(full->data.format(mode));
  }
  if (const auto* degraded = parse_result.degraded()) {
    if (verbose > 0) {
      parser::emit_degradation_warning(framework, rtk::str::join(degraded->warnings, ", "));
    }
    return FormattedTestOutput::new_(degraded->data.format(mode));
  }
  parser::emit_passthrough_warning(framework, "All parsing tiers failed");
  // Build from the combined stdout+stderr, not stdout alone —
  // otherwise a stderr-only failure (empty/near-empty stdout)
  // produces no visible output at all.
  return format_passthrough_output(combined).parse_failure();
}

FormattedTestOutput format_passthrough_output(std::string_view raw) {
  const size_t max_chars = rtk::core::config::limits().passthrough_max_chars;
  return format_passthrough_output_with_limit(raw, max_chars);
}

FormattedTestOutput format_passthrough_output_with_limit(std::string_view raw, size_t max_chars) {
  const std::string text = parser::truncate_output(raw, max_chars);

  if (rtk::str::char_count(raw) > max_chars) {
    return FormattedTestOutput::truncated_(text);
  } else {
    return FormattedTestOutput::new_(text);
  }
}

std::string render_test_output_with_hints(
    const FormattedTestOutput& filtered, std::string_view raw, std::string_view tee_label,
    int32_t exit_code, const std::function<std::optional<std::string>(std::string_view,
                                                                    std::string_view)>& force_hint,
    const std::function<std::optional<std::string>(std::string_view, std::string_view, int32_t)>&
        tee_hint) {
  const std::optional<std::string> hint =
      filtered.truncated ? force_hint(raw, tee_label) : tee_hint(raw, tee_label, exit_code);

  return rtk::core::runner::with_hint(filtered.text,
                                      hint ? std::optional<std::string_view>(*hint) : std::nullopt);
}

std::string render_test_output(const FormattedTestOutput& filtered, std::string_view raw,
                               std::string_view tee_label, int32_t exit_code) {
  return render_test_output_with_hints(
      filtered, raw, tee_label, exit_code,
      [](std::string_view content, std::string_view slug) {
        return rtk::core::tee::force_tee_hint(content, slug);
      },
      [](std::string_view content, std::string_view slug, int32_t code) {
        return rtk::core::tee::tee_and_hint(content, slug, code);
      });
}

rtk::Result<int32_t> run_framework_test(const TestInvocation& invocation, uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();
  const std::string& framework = invocation.framework;
  rtk::Command cmd = rtk::core::utils::package_manager_exec(framework);
  cmd.args(invocation.args);

  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context(
          fmt::format("Failed to run {}", framework)));
  const std::string combined = result.combined();

  const FormattedTestOutput filtered =
      format_test_output(framework, result.stdout, combined, invocation.passthrough, verbose);
  const std::string tee_label = fmt::format("{}_run", framework);

  const std::string rendered = render_test_output(filtered, combined, tee_label, result.exit_code);
  const std::string shown =
      rtk::core::runner::emit_guarded(rendered, std::nullopt, combined);

  const std::string cmd_label = fmt::format("{} run", framework);
  if (filtered.is_parse_failure) {
    // Genuine Tier-3 parse failure — not token savings — record it as
    // such instead of feeding it into the savings timer.
    rtk::core::tracking::record_parse_failure_silent(
        cmd_label, "All parsing tiers failed", !rtk::str::trim(shown).empty());
    const std::string label = rtk::core::tracking::passthrough_label(cmd_label);
    timer.track_passthrough(cmd_label, label);
  } else {
    timer.track(cmd_label, fmt::format("rtk {} run", framework), combined, shown);
  }

  if (!result.success()) {
    return result.exit_code;
  }
  return 0;
}

}  // namespace detail

rtk::Result<int32_t> run_vitest(const std::vector<std::string>& args, uint8_t verbose) {
  return detail::run_framework_test(detail::vitest_invocation(args), verbose);
}

rtk::Result<int32_t> run_jest(const std::vector<std::string>& args, uint8_t verbose) {
  return detail::run_framework_test(detail::jest_invocation(args), verbose);
}

}  // namespace rtk::cmds::js::vitest_cmd
