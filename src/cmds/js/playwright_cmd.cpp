// Port of src/cmds/js/playwright_cmd.rs.
#include "cmds/js/playwright_cmd.hpp"

#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/config.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"
#include "parser/mod.hpp"
#include "parser/types.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::js::playwright_cmd {

// ---- serde ----------------------------------------------------------------------

rtk::Result<PlaywrightError> PlaywrightError::from_json(const json::Value& v) {
  PlaywrightError out;
  out.message = RTK_TRY(json::field_or_default<std::string>(v, "message"));
  return out;
}

rtk::Result<PlaywrightAttempt> PlaywrightAttempt::from_json(const json::Value& v) {
  PlaywrightAttempt out;
  out.status = RTK_TRY(json::field<std::string>(v, "status"));
  out.errors = RTK_TRY(json::field_or_default<std::vector<PlaywrightError>>(v, "errors"));
  return out;
}

rtk::Result<PlaywrightExecution> PlaywrightExecution::from_json(const json::Value& v) {
  PlaywrightExecution out;
  out.status = RTK_TRY(json::field<std::string>(v, "status"));
  out.results = RTK_TRY(json::field_or_default<std::vector<PlaywrightAttempt>>(v, "results"));
  return out;
}

rtk::Result<PlaywrightSpec> PlaywrightSpec::from_json(const json::Value& v) {
  PlaywrightSpec out;
  out.title = RTK_TRY(json::field<std::string>(v, "title"));
  out.ok = RTK_TRY(json::field<bool>(v, "ok"));
  out.tests = RTK_TRY(json::field_or_default<std::vector<PlaywrightExecution>>(v, "tests"));
  return out;
}

rtk::Result<PlaywrightSuite> PlaywrightSuite::from_json(const json::Value& v) {
  PlaywrightSuite out;
  out.title = RTK_TRY(json::field<std::string>(v, "title"));
  out.file = RTK_TRY(json::field_or_default<std::optional<std::string>>(v, "file"));
  out.specs = RTK_TRY(json::field_or_default<std::vector<PlaywrightSpec>>(v, "specs"));
  out.suites = RTK_TRY(json::field_or_default<std::vector<PlaywrightSuite>>(v, "suites"));
  return out;
}

rtk::Result<PlaywrightStats> PlaywrightStats::from_json(const json::Value& v) {
  PlaywrightStats out;
  out.expected = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "expected")));
  out.unexpected = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "unexpected")));
  out.skipped = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "skipped")));
  /// Duration in milliseconds (float in real Playwright output)
  out.duration = RTK_TRY(json::field_or_default<double>(v, "duration"));
  return out;
}

rtk::Result<PlaywrightJsonOutput> PlaywrightJsonOutput::from_json(const json::Value& v) {
  PlaywrightJsonOutput out;
  out.stats = RTK_TRY(json::field<PlaywrightStats>(v, "stats"));
  out.suites = RTK_TRY(json::field_or_default<std::vector<PlaywrightSuite>>(v, "suites"));
  return out;
}

namespace detail {

void collect_test_results(const std::vector<PlaywrightSuite>& suites, size_t& total,
                          std::vector<parser::types::TestFailure>& failures) {
  for (const PlaywrightSuite& suite : suites) {
    const std::string_view file_path = suite.file ? std::string_view(*suite.file)
                                                  : std::string_view(suite.title);

    for (const PlaywrightSpec& spec : suite.specs) {
      total += 1;

      if (!spec.ok) {
        // Find the first failed execution and its error message
        std::string error_msg = "Test failed";
        for (const PlaywrightExecution& t : spec.tests) {
          if (t.status != "unexpected") continue;
          const PlaywrightAttempt* found_attempt = nullptr;
          for (const PlaywrightAttempt& r : t.results) {
            if (r.status == "failed" || r.status == "timedOut") {
              found_attempt = &r;
              break;
            }
          }
          if (found_attempt != nullptr && !found_attempt->errors.empty()) {
            error_msg = found_attempt->errors.front().message;
          }
          break;
        }

        parser::types::TestFailure failure;
        failure.test_name = spec.title;
        failure.file_path = std::string(file_path);
        failure.error_message = std::move(error_msg);
        failure.stack_trace = std::nullopt;
        failures.push_back(std::move(failure));
      }
    }

    // Recurse into nested suites (describe blocks)
    collect_test_results(suite.suites, total, failures);
  }
}

const rtk::Regex& summary_re() {
  static const rtk::Regex re(R"((\d+)\s+(passed|failed|flaky|skipped))");
  return re;
}

const rtk::Regex& duration_re() {
  static const rtk::Regex re(R"(\((\d+(?:\.\d+)?)(ms|s|m)\))");
  return re;
}

/// Tier 2: Extract test statistics using regex (degraded mode)
std::optional<parser::types::TestResult> extract_playwright_regex(std::string_view output) {
  const std::string clean_output = rtk::core::utils::strip_ansi(output);

  size_t passed = 0;
  size_t failed = 0;
  size_t skipped = 0;

  // Parse summary counts
  for (const rtk::Captures& caps : summary_re().captures_iter(clean_output)) {
    const size_t count = rtk::str::parse<size_t>(caps[1]).value_or(0);
    const std::string_view kind = caps[2];
    if (kind == "passed") {
      passed = count;
    } else if (kind == "failed") {
      failed = count;
    } else if (kind == "skipped") {
      skipped = count;
    }
  }

  // Parse duration
  std::optional<uint64_t> duration_ms;
  if (std::optional<rtk::Captures> caps = duration_re().captures(clean_output)) {
    const std::optional<double> value = rtk::str::parse<double>((*caps)[1]);
    if (value) {
      const std::string_view unit = (*caps)[2];
      if (unit == "ms") {
        duration_ms = static_cast<uint64_t>(*value);
      } else if (unit == "s") {
        duration_ms = static_cast<uint64_t>(*value * 1000.0);
      } else if (unit == "m") {
        duration_ms = static_cast<uint64_t>(*value * 60000.0);
      } else {
        duration_ms = static_cast<uint64_t>(*value);
      }
    }
  }

  // Only return if we found valid data
  const size_t total = passed + failed + skipped;
  if (total > 0) {
    parser::types::TestResult result;
    result.total = total;
    result.passed = passed;
    result.failed = failed;
    result.skipped = skipped;
    result.duration_ms = duration_ms;
    result.failures = extract_failures_regex(clean_output);
    return result;
  } else {
    return std::nullopt;
  }
}

/// Extract failures using regex
std::vector<parser::types::TestFailure> extract_failures_regex(std::string_view output) {
  static const rtk::Regex test_pattern(R"([×✗]\s+.*?›\s+([^›]+\.spec\.[tj]sx?))");

  std::vector<parser::types::TestFailure> failures;

  for (const rtk::Captures& caps : test_pattern.captures_iter(output)) {
    if (std::optional<rtk::Match> spec = caps.get(1)) {
      parser::types::TestFailure failure;
      failure.test_name = std::string(caps[0]);
      failure.file_path = std::string(spec->as_str());
      failure.error_message = std::string();
      failure.stack_trace = std::nullopt;
      failures.push_back(std::move(failure));
    }
  }

  return failures;
}

}  // namespace detail

// ---- OutputParser ---------------------------------------------------------------

parser::ParseResult<PlaywrightParser::Output> PlaywrightParser::parse(std::string_view input) {
  // Tier 1: Try JSON parsing
  rtk::Result<PlaywrightJsonOutput> json_result = rtk::json::from_str(input).and_then(
      [](const json::Value& value) { return PlaywrightJsonOutput::from_json(value); });
  if (json_result.is_ok()) {
    const PlaywrightJsonOutput& json = json_result.value();
    std::vector<parser::types::TestFailure> failures;
    size_t total = 0;
    detail::collect_test_results(json.suites, total, failures);

    parser::types::TestResult result;
    result.total = total;
    result.passed = json.stats.expected;
    result.failed = json.stats.unexpected;
    result.skipped = json.stats.skipped;
    result.duration_ms = static_cast<uint64_t>(json.stats.duration);
    result.failures = std::move(failures);

    return parser::Full<parser::types::TestResult>{std::move(result)};
  } else {
    // Tier 2: Try regex extraction
    std::optional<parser::types::TestResult> result = detail::extract_playwright_regex(input);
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

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  // Skip `which playwright` — it can find pyenv shims or other non-Node
  // binaries. Always resolve through the package manager.
  const std::string_view pm = rtk::core::utils::detect_package_manager();
  rtk::Command cmd = [&] {
    if (pm == "pnpm") {
      rtk::Command c = rtk::core::utils::resolved_command("pnpm");
      c.arg("exec").arg("--").arg("playwright");
      return c;
    } else if (pm == "yarn") {
      rtk::Command c = rtk::core::utils::resolved_command("yarn");
      c.arg("exec").arg("--").arg("playwright");
      return c;
    } else {
      rtk::Command c = rtk::core::utils::resolved_command("npx");
      c.arg("--no-install").arg("--").arg("playwright");
      return c;
    }
  }();

  // Only inject --reporter=json for `playwright test` runs
  const bool is_test = !args.empty() && args[0] == "test";
  if (is_test) {
    cmd.arg("test");
    cmd.arg("--reporter=json");
    // Strip user's --reporter to avoid conflicts with our forced JSON
    for (size_t i = 1; i < args.size(); i++) {
      if (!rtk::str::starts_with(args[i], "--reporter")) {
        cmd.arg(args[i]);
      }
    }
  } else {
    for (const std::string& arg : args) {
      cmd.arg(arg);
    }
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: playwright {}", rtk::str::join(args, " "));
  }

  rtk::core::stream::CaptureResult result = RTK_TRY(
      rtk::core::stream::exec_capture(cmd).context(
          "Failed to run playwright (try: npm install -g playwright)"));

  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

  // Parse output using PlaywrightParser
  parser::ParseResult<parser::types::TestResult> parse_result =
      PlaywrightParser::parse(result.stdout);
  const parser::FormatMode mode = parser::from_verbosity(verbose);
  const uint8_t tier = parse_result.tier();

  std::string filtered;
  if (const auto* full = parse_result.full()) {
    if (verbose > 0) {
      rtk::io::eprintln("playwright test (Tier 1: Full JSON parse)");
    }
    filtered = full->data.format(mode);
  } else if (const auto* degraded = parse_result.degraded()) {
    if (verbose > 0) {
      parser::emit_degradation_warning("playwright", rtk::str::join(degraded->warnings, ", "));
    }
    filtered = degraded->data.format(mode);
  } else {
    parser::emit_passthrough_warning("playwright", "All parsing tiers failed");
    // Truncate the combined stdout+stderr (`raw`), not the parser's
    // stdout-only truncated output — otherwise a stderr-only failure
    // (empty stdout) shows nothing, and the guard has no way to
    // recover content that was never in `filtered` to begin with.
    filtered = parser::truncate_passthrough(raw);
  }

  const std::optional<std::string> hint =
      rtk::core::tee::tee_and_hint(raw, "playwright", result.exit_code);
  const std::string shown = rtk::core::runner::emit_guarded(
      filtered, hint ? std::optional<std::string_view>(*hint) : std::nullopt, raw);

  const std::string tracked =
      rtk::core::shell::with_args("playwright", rtk::core::shell::display_args(args));
  if (tier == 3) {
    // Tier 3 is a genuine parse failure, not token savings — record it
    // as such instead of feeding it into the savings timer.
    rtk::core::tracking::record_parse_failure_silent(tracked, "All parsing tiers failed",
                                                     !rtk::str::trim(shown).empty());
    const std::string label = rtk::core::tracking::passthrough_label(tracked);
    timer.track_passthrough(tracked, label);
  } else {
    timer.track(tracked, fmt::format("rtk {}", tracked), raw, shown);
  }

  // Preserve exit code for CI/CD
  if (!result.success()) {
    return result.exit_code;
  }

  return 0;
}

}  // namespace rtk::cmds::js::playwright_cmd
