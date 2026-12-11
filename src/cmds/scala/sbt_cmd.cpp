// Filters SBT (Scala) test, compile and run output.
//
// `#[cfg(test)] use super::*` reaches the eight `LazyLock<Regex>` statics and the three
// `filter_sbt_*` functions, so those are `detail` declarations in the header with their bodies
// here. Everything the Rust file keeps private and no test names (`is_integration_test_cmd`,
// `is_test_task`, `is_scoped_task`, `run_task`, `FailureBlock`) is in the anonymous namespace
// below, in the Rust file's order.
//
// `filter: fn(&str) -> String` is a plain function pointer: the three `filter_sbt_*` functions
// are the only values ever passed, and `CaptureFilter`'s `std::function` accepts one.

#include "cmds/scala/sbt_cmd.hpp"

#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::scala::sbt_cmd {

namespace {

using rtk::core::utils::truncate;

/// The `═` rule the failure and error reports are headed with (39 of them, as in Rust).
constexpr std::string_view SEP = "═══════════════════════════════════════";

/// Returns true if `s` is a scoped SBT task (e.g. `Test/test`, `it/Test/compile`).
bool is_scoped_task(std::string_view s) {
  return !rtk::str::starts_with(s, '-') &&
         (rtk::str::contains(s, "/") || rtk::str::contains(s, ":"));
}

}  // namespace

namespace detail {

bool is_integration_test_cmd(std::string_view subcommand) {
  return subcommand == "it:test" || subcommand == "IntegrationTest/test" ||
         subcommand == "integration-test/test" ||
         (rtk::str::ends_with(subcommand, ":test") || rtk::str::ends_with(subcommand, "/test"));
}

namespace {

/// `task.rsplit(['/', ':']).next()`: the piece after the last `/` or `:`.
std::string_view after_last_scope_separator(std::string_view task) {
  const size_t at = task.find_last_of("/:");
  if (at == std::string_view::npos) return task;
  return task.substr(at + 1);
}

}  // namespace

bool is_test_task(std::string_view subcommand) {
  const std::vector<std::string_view> words = rtk::str::split_whitespace(subcommand);
  const std::string_view first = words.empty() ? subcommand : words[0];
  const std::string_view task = after_last_scope_separator(first);
  return task == "testOnly" || task == "testQuick";
}

const rtk::Regex& TEST_SUMMARY_RE() {
  static const rtk::Regex re(
      R"(Tests: succeeded (\d+), failed (\d+), canceled (\d+), ignored (\d+), pending (\d+))");
  return re;
}

const rtk::Regex& MUNIT_SUMMARY_RE() {
  static const rtk::Regex re(
      R"(^\[info\] (?:Passed|Failed): Total \d+, Failed (\d+), Errors (\d+), Passed (\d+))");
  return re;
}

const rtk::Regex& SUITE_SUMMARY_RE() {
  static const rtk::Regex re(R"(Suites: completed (\d+), aborted (\d+))");
  return re;
}

const rtk::Regex& RUN_TIME_RE() {
  static const rtk::Regex re(R"(Run completed in (\d+) seconds?)");
  return re;
}

const rtk::Regex& COMPILE_COUNT_RE() {
  static const rtk::Regex re(R"(\[info\] Compiling (\d+) Scala source)");
  return re;
}

const rtk::Regex& SUCCESS_TIME_RE() {
  static const rtk::Regex re(R"(\[success\] Total time: (\d+) s)");
  return re;
}

const rtk::Regex& ERROR_RE() {
  static const rtk::Regex re(R"(^\[error\])");
  return re;
}

const rtk::Regex& NOISE_RE() {
  static const rtk::Regex re(
      R"(^\[info\] (welcome to sbt|loading |set current project|Updating |Resolved |Fetching |downloading |Done ))");
  return re;
}

std::string filter_sbt_test(std::string_view output) {
  uint32_t succeeded = 0;
  uint32_t failed = 0;
  uint32_t ignored = 0;
  uint32_t canceled = 0;
  uint32_t pending = 0;
  uint32_t suites = 0;
  std::optional<uint32_t> run_time_secs;
  bool has_summary = false;

  /// A single test failure with its name and detail lines captured from the output.
  struct FailureBlock {
    std::string name;
    std::vector<std::string> details;
  };

  std::vector<FailureBlock> failures;
  std::vector<std::string> failed_suites;
  std::vector<std::string> error_lines;
  // true while we are inside the detail block of a failed test
  bool in_failure_detail = false;

  for (const std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);

    // --- Summary lines (always reset failure-detail mode) ---

    if (const std::optional<rtk::Captures> caps = TEST_SUMMARY_RE().captures(trimmed)) {
      succeeded = rtk::str::parse<uint32_t>((*caps)[1]).value_or(0);
      failed = rtk::str::parse<uint32_t>((*caps)[2]).value_or(0);
      canceled = rtk::str::parse<uint32_t>((*caps)[3]).value_or(0);
      ignored = rtk::str::parse<uint32_t>((*caps)[4]).value_or(0);
      pending = rtk::str::parse<uint32_t>((*caps)[5]).value_or(0);
      has_summary = true;
      in_failure_detail = false;
      continue;
    }
    if (const std::optional<rtk::Captures> caps = MUNIT_SUMMARY_RE().captures(trimmed)) {
      const uint32_t munit_failed = rtk::str::parse<uint32_t>((*caps)[1]).value_or(0);
      const uint32_t errors = rtk::str::parse<uint32_t>((*caps)[2]).value_or(0);
      succeeded = rtk::str::parse<uint32_t>((*caps)[3]).value_or(0);
      failed = munit_failed + errors;
      has_summary = true;
      in_failure_detail = false;
      continue;
    }
    if (const std::optional<rtk::Captures> caps = SUITE_SUMMARY_RE().captures(trimmed)) {
      suites = rtk::str::parse<uint32_t>((*caps)[1]).value_or(0);
      in_failure_detail = false;
      continue;
    }
    if (const std::optional<rtk::Captures> caps = RUN_TIME_RE().captures(trimmed)) {
      run_time_secs = rtk::str::parse<uint32_t>((*caps)[1]);
      in_failure_detail = false;
      continue;
    }

    // --- Failed test header: "- test name *** FAILED ***" ---

    if (rtk::str::contains(trimmed, "*** FAILED ***")) {
      const std::string name =
          std::string(rtk::str::trim(rtk::str::trim_start_matches(
              rtk::str::trim(rtk::str::strip_prefix(
                                 rtk::str::strip_suffix(trimmed, " *** FAILED ***").value_or(trimmed),
                                 "[info]")
                                 .value_or(trimmed)),
              "-")));
      failures.push_back(FailureBlock{name, std::vector<std::string>()});
      in_failure_detail = true;
      continue;
    }

    // --- Detail lines inside a failure block ---
    //
    // ScalaTest places failure details as [info] lines with deeper
    // indentation (4+ spaces after "[info]"). This covers:
    //   - native assertion messages  ("42 was not equal to 43")
    //   - Mockito verification msgs  ("org.mockito.exceptions.verification...")
    //   - ScalaMock expectation msgs ("Unexpected call: ...")
    //
    // A line with shallower indentation (new test case or section header)
    // signals the end of the detail block.

    if (in_failure_detail) {
      if (const std::optional<std::string_view> after_info =
              rtk::str::strip_prefix(trimmed, "[info]")) {
        if (rtk::str::starts_with(*after_info, "    ")) {
          const std::string_view detail = rtk::str::trim(*after_info);
          if (!detail.empty()) {
            // Skip raw JVM stack frames — they add noise without signal.
            // Keep Mockito "-> at" pointers and ScalaMock locations
            // (they include the file:line reference).
            const bool is_stack_frame =
                rtk::str::starts_with(detail, "at ") || rtk::str::starts_with(detail, "...");
            if (!is_stack_frame && !failures.empty() && failures.back().details.size() < 4) {
              failures.back().details.push_back(std::string(detail));
            }
          }
          continue;
        } else {
          // Shallower indentation → back to normal test output
          in_failure_detail = false;
        }
      } else {
        in_failure_detail = false;
      }
    }

    // --- [error] lines: collect failed suite names, drop sbt boilerplate ---

    if (ERROR_RE().is_match(trimmed)) {
      const std::string_view text =
          rtk::str::trim(rtk::str::strip_prefix(trimmed, "[error] ").value_or(trimmed));
      if (text.empty() || rtk::str::starts_with(text, "Total time:") ||
          rtk::str::contains(text, "TestsFailedException") ||
          rtk::str::contains(text, "compileIncremental")) {
        continue;
      }
      // "Failed tests:" header + class names → collect separately
      if (text == "Failed tests:") {
        continue;  // the header is implicit from context
      }
      if (rtk::str::starts_with(text, "com.") || rtk::str::starts_with(text, "org.") ||
          rtk::str::starts_with(text, "  ")) {
        failed_suites.push_back(std::string(rtk::str::trim_start(text)));
      } else {
        error_lines.push_back(std::string(text));
      }
    }
  }

  // --- Fallback: no summary line found ---

  if (!has_summary) {
    if (!error_lines.empty()) {
      std::string result = std::string("sbt test: errors\n");
      result.append(SEP);
      result.push_back('\n');
      for (size_t i = 0; i < error_lines.size() && i < 20; ++i) {
        result.append(fmt::format("  {}\n", truncate(error_lines[i], 120)));
      }
      return std::string(rtk::str::trim(result));
    }
    if (rtk::str::trim(output).empty()) {
      return std::string();
    }
    return std::string(output);
  }

  const std::string time_str = run_time_secs.has_value() ? fmt::format("{}s", *run_time_secs) : "";

  // --- All passed ---

  if (failed == 0 && canceled == 0) {
    std::string summary = fmt::format("sbt test: {} passed", succeeded);
    if (ignored > 0) {
      summary.append(fmt::format(", {} ignored", ignored));
    }
    if (pending > 0) {
      summary.append(fmt::format(", {} pending", pending));
    }
    if (suites > 0) {
      summary.append(fmt::format(" ({} suites", suites));
      if (!time_str.empty()) {
        summary.append(fmt::format(", {}", time_str));
      }
      summary.push_back(')');
    } else if (!time_str.empty()) {
      summary.append(fmt::format(" ({})", time_str));
    }
    return summary;
  }

  // --- Failures present ---

  std::string result = fmt::format("sbt test: {} passed, {} failed", succeeded, failed);
  if (canceled > 0) {
    result.append(fmt::format(", {} canceled", canceled));
  }
  if (ignored > 0) {
    result.append(fmt::format(", {} ignored", ignored));
  }
  if (!time_str.empty()) {
    result.append(fmt::format(" ({})", time_str));
  }
  result.push_back('\n');
  result.append(SEP);
  result.push_back('\n');

  for (const FailureBlock& block : failures) {
    result.append(fmt::format("  [FAIL] {}\n", truncate(block.name, 120)));
    for (const std::string& detail : block.details) {
      result.append(fmt::format("         {}\n", truncate(detail, 120)));
    }
  }

  // Failed suite class names (useful for navigation)
  if (!failed_suites.empty()) {
    result.push_back('\n');
    for (const std::string& suite : failed_suites) {
      result.append(fmt::format("  {}\n", suite));
    }
  }

  // Any remaining [error] lines (e.g. build-level errors)
  if (!error_lines.empty()) {
    result.push_back('\n');
    for (size_t i = 0; i < error_lines.size() && i < 10; ++i) {
      result.append(fmt::format("  {}\n", truncate(error_lines[i], 120)));
    }
  }

  return std::string(rtk::str::trim(result));
}

std::string filter_sbt_compile(std::string_view output) {
  // Nothing in, nothing out (Transparency: never emit tokens the command didn't).
  if (rtk::str::trim(output).empty()) {
    return std::string();
  }

  uint32_t source_count = 0;
  std::optional<uint32_t> total_time_secs;
  std::vector<std::string> error_lines;
  bool has_success = false;

  for (const std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);

    // Count compiled sources
    if (const std::optional<rtk::Captures> caps = COMPILE_COUNT_RE().captures(trimmed)) {
      source_count += rtk::str::parse<uint32_t>((*caps)[1]).value_or(0);
      continue;
    }

    // Parse success time
    if (const std::optional<rtk::Captures> caps = SUCCESS_TIME_RE().captures(trimmed)) {
      total_time_secs = rtk::str::parse<uint32_t>((*caps)[1]);
      has_success = true;
      continue;
    }

    // Collect [error] lines
    if (ERROR_RE().is_match(trimmed)) {
      const std::string_view error_text =
          rtk::str::strip_prefix(trimmed, "[error] ").value_or(trimmed);
      if (!error_text.empty()) {
        error_lines.push_back(std::string(error_text));
      }
    }
  }

  // Compilation errors
  if (!error_lines.empty()) {
    std::string result = fmt::format("sbt compile: {} errors\n", error_lines.size());
    result.append(SEP);
    result.push_back('\n');

    for (size_t i = 0; i < error_lines.size() && i < 30; ++i) {
      result.append(fmt::format("{}. {}\n", i + 1, truncate(error_lines[i], 120)));
    }

    if (error_lines.size() > 30) {
      result.append(fmt::format("\n... +{} more errors\n", error_lines.size() - 30));
    }

    return std::string(rtk::str::trim(result));
  }

  // Success
  if (has_success || source_count > 0) {
    std::string summary = std::string("sbt compile: ");
    if (source_count > 0) {
      summary.append(fmt::format("{} sources", source_count));
    } else {
      summary.append("Success");
    }
    if (total_time_secs.has_value()) {
      summary.append(fmt::format(" ({}s)", *total_time_secs));
    }
    return summary;
  }

  // Fallback: nothing recognized
  return std::string("sbt compile: Success");
}

std::string filter_sbt_run(std::string_view output) {
  std::vector<std::string_view> result_lines;

  for (const std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);

    // Skip empty lines at the start
    if (trimmed.empty() && result_lines.empty()) {
      continue;
    }

    // Skip SBT noise lines
    if (NOISE_RE().is_match(trimmed)) {
      continue;
    }

    // Skip [info] Compiling lines
    if (COMPILE_COUNT_RE().is_match(trimmed)) {
      continue;
    }

    // Skip [info] running ... preamble
    if (rtk::str::starts_with(trimmed, "[info] running ") ||
        rtk::str::starts_with(trimmed, "[info] Running ")) {
      continue;
    }

    // Strip [info] prefix from program output
    if (const std::optional<std::string_view> content = rtk::str::strip_prefix(trimmed, "[info] ")) {
      result_lines.push_back(*content);
    } else if (const std::optional<std::string_view> content =
                   rtk::str::strip_prefix(trimmed, "[success] ")) {
      // Skip success time line
      if (rtk::str::starts_with(*content, "Total time:")) {
        continue;
      }
      result_lines.push_back(*content);
    } else if (ERROR_RE().is_match(trimmed)) {
      const std::string_view error_text =
          rtk::str::strip_prefix(trimmed, "[error] ").value_or(trimmed);
      result_lines.push_back(error_text);
    } else {
      result_lines.push_back(trimmed);
    }
  }

  return std::string(rtk::str::trim(rtk::str::join(result_lines, "\n")));
}

}  // namespace detail

namespace {

using detail::filter_sbt_compile;
using detail::filter_sbt_run;
using detail::filter_sbt_test;
using detail::is_integration_test_cmd;
using detail::is_test_task;

/// Run an SBT task through the shared runner (never_worse cap, tee hint, tracking,
/// and exit-code propagation all handled centrally).
///
/// A scoped task passed as the first arg (e.g. `Test/test`, `exampleJVM/run`) is used
/// verbatim so sbt runs the right configuration scope; otherwise `default_task` is used.
rtk::Result<int32_t> run_task(const std::vector<std::string>& args, std::string_view default_task,
                              std::string (*filter)(std::string_view), std::string_view tee_label,
                              uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command("sbt");

  std::string_view sbt_task;
  std::span<const std::string> rest;
  if (!args.empty() && is_scoped_task(args[0])) {
    sbt_task = args[0];
    rest = std::span<const std::string>(args).subspan(1);
  } else {
    sbt_task = default_task;
    rest = std::span<const std::string>(args);
  }
  cmd.arg(std::string(sbt_task));
  for (const std::string& arg : rest) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: sbt {} {}", sbt_task, rtk::str::join(rest, " "));
  }

  std::vector<std::string_view> words;
  words.push_back(sbt_task);
  for (const std::string& arg : rest) words.push_back(arg);

  return rtk::core::runner::run_filtered(cmd, "sbt", rtk::core::shell::display_args(words), filter,
                                         rtk::core::runner::RunOptions::with_tee(tee_label));
}

}  // namespace

rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose) {
  return run_task(args, "test", detail::filter_sbt_test, "sbt_test", verbose);
}

rtk::Result<int32_t> run_compile(const std::vector<std::string>& args, uint8_t verbose) {
  return run_task(args, "compile", detail::filter_sbt_compile, "sbt_compile", verbose);
}

rtk::Result<int32_t> run_run(const std::vector<std::string>& args, uint8_t verbose) {
  return run_task(args, "run", detail::filter_sbt_run, "sbt_run", verbose);
}

rtk::Result<int32_t> run_other(const std::vector<std::string>& args, uint8_t verbose) {
  if (args.empty()) {
    RTK_BAIL("sbt: no subcommand specified");
  }

  const std::string subcommand = args[0];

  // Integration test commands (it:test, IntegrationTest/test, etc.) produce standard
  // ScalaTest output — filter them like `sbt test`, through the shared runner so the
  // never_worse cap and tee hint apply (an unrecognized output would otherwise be
  // reprinted verbatim plus the hint, i.e. more than the raw command produced).
  if (is_integration_test_cmd(subcommand) || is_test_task(subcommand)) {
    rtk::Command cmd = rtk::core::utils::resolved_command("sbt");
    cmd.arg(subcommand);
    for (size_t i = 1; i < args.size(); ++i) {
      cmd.arg(args[i]);
    }

    if (verbose > 0) {
      rtk::io::eprintln("Running: sbt {} ...", subcommand);
    }

    const std::string_view tee_label = is_integration_test_cmd(subcommand) ? "sbt_it_test"
                                                                          : "sbt_test";

    return rtk::core::runner::run_filtered(
        cmd, "sbt", rtk::core::tracking::args_display(args), detail::filter_sbt_test,
        rtk::core::runner::RunOptions::with_tee(tee_label));
  }

  // Any other subcommand: pass through unfiltered (still tracked, exit code propagated).
  return rtk::core::runner::run_passthrough("sbt", args, verbose);
}

}  // namespace rtk::cmds::scala::sbt_cmd
