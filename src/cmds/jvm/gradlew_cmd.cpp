// Port of src/cmds/jvm/gradlew_cmd.rs.
#include "cmds/jvm/gradlew_cmd.hpp"

#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::jvm::gradlew_cmd {

namespace {

// ── Shared regex patterns (used across multiple filters) ─────────────────────

const rtk::Regex& TASK_LINE() {
  static const rtk::Regex re(R"(^> Task :)");
  return re;
}
const rtk::Regex& TRY_SECTION() {
  static const rtk::Regex re(R"(^\* Try:|^> Run with --|^> Get more help at)");
  return re;
}
const rtk::Regex& BUILD_STATUS() {
  static const rtk::Regex re(R"(^BUILD (SUCCESSFUL|FAILED))");
  return re;
}
const rtk::Regex& ACTIONABLE() {
  static const rtk::Regex re(R"(^\d+ actionable tasks?)");
  return re;
}

/// Returns the Gradle executable: prefers `./gradlew` (wrapper), falls back to `gradle`.
std::string gradlew_binary() {
  if (rtk::Path("./gradlew").exists()) {
    return "./gradlew";
  }
  return "gradle";
}

/// Builds a Gradle `Command`.
///
/// Local wrappers (`./gradlew`, `gradlew.bat`) are passed as string literals so
/// semgrep's `dynamic-command-execution` rule stays happy. The `gradle` system
/// binary is resolved via `resolved_command("gradle")` for PATHEXT support on
/// Windows (`.CMD`/`.BAT` shims) — matches how cargo, golangci-lint, etc. do it.
rtk::Command new_gradle_command(const std::vector<std::string>& args) {
  rtk::Command cmd = [&]() -> rtk::Command {
    if (rtk::Path("./gradlew").exists()) {
      return rtk::Command(std::string("./gradlew"));
    }
    return rtk::core::utils::resolved_command("gradle");
  }();
  cmd.args(args);
  return cmd;
}

// ── Build filter predicate ────────────────────────────────────────────────────

const rtk::Regex& DAEMON_LINE() {
  static const rtk::Regex re(
      R"(^(Starting a Gradle Daemon|Daemon will be stopped|Reusing configuration cache|Calculating task graph|> Configure project|Deprecated Gradle features|You can use|For more on this|Configuration cache entry))");
  return re;
}
const rtk::Regex& PROGRESS() {
  static const rtk::Regex re(
      "^\\s*\\d+%|^Downloading|^Configuring|^Resolving|^\\[Incubating\\]|^Wrote HTML report|^class \\S+ could not|^\\[android-");
  return re;
}
const rtk::Regex& ERROR_LINE() {
  static const rtk::Regex re(
      R"((?i)(^FAILURE:|^\* What went wrong:|^\* Where:|> Could not|e: |error:|^Execution failed|Lint found \d+ error))");
  return re;
}
// Compiler + gradle warnings: kotlinc emits "w: ", javac/gradle "warning:" or "Warning:"
const rtk::Regex& WARN_LINE() {
  static const rtk::Regex re(R"(^(w: |warning:|Warning:|WARNING:))");
  return re;
}
const rtk::Regex& BUILD_SCAN() {
  static const rtk::Regex re(R"(gradle\.com/s/|Publishing build scan)");
  return re;
}

const rtk::Regex& FAILED_LINE() {
  static const rtk::Regex re(R"(FAILED$| FAILED )");
  return re;
}
const rtk::Regex& PASSED_SKIPPED() {
  static const rtk::Regex re(R"( PASSED$| SKIPPED$)");
  return re;
}
const rtk::Regex& SUMMARY_LINE() {
  static const rtk::Regex re(
      R"(\d+ tests? completed|\d+ tests? failed|There were failing tests|See the report at)");
  return re;
}

const rtk::Regex& INSTRUMENTATION_STATUS() {
  static const rtk::Regex re(R"(^INSTRUMENTATION_STATUS[_CODE]*:)");
  return re;
}
const rtk::Regex& INSTRUMENTATION_RESULT() {
  static const rtk::Regex re(R"(^INSTRUMENTATION_RESULT:)");
  return re;
}
const rtk::Regex& INSTRUMENTATION_CODE() {
  static const rtk::Regex re(R"(^INSTRUMENTATION_CODE:)");
  return re;
}
const rtk::Regex& STARTING_TESTS() {
  static const rtk::Regex re(R"(^Starting \d+ tests? on )");
  return re;
}
const rtk::Regex& INSTALLING_APK() {
  static const rtk::Regex re(R"(^Installing APK)");
  return re;
}

// Android lint errors: src/main/java/Foo.kt:45: Error: message [IssueId]
const rtk::Regex& ANDROID_LINT_ERROR() {
  static const rtk::Regex re(R"([^:]+:\d+:.*[Ee]rror:.*\[)");
  return re;
}
// Android lint warnings: src/main/java/Foo.kt:89: Warning: message [IssueId]
const rtk::Regex& ANDROID_LINT_WARNING() {
  static const rtk::Regex re(R"([^:]+:\d+:.*[Ww]arning:.*\[)");
  return re;
}
// ktlint: file:line:col: Lint error > message
const rtk::Regex& KTLINT_VIOLATION() {
  static const rtk::Regex re(R"([^:]+:\d+:\d+:.*[Ll]int)");
  return re;
}
// detekt: file:line:col: error - message
const rtk::Regex& DETEKT_VIOLATION() {
  static const rtk::Regex re(R"([^:]+:\d+:\d+:.*error)");
  return re;
}
// Summary lines
const rtk::Regex& LINT_SUMMARY_LINE() {
  static const rtk::Regex re(R"(\d+ (issues?|errors?|warnings?))");
  return re;
}
// Strip report path lines (too long)
const rtk::Regex& REPORT_LINE() {
  static const rtk::Regex re(R"(Wrote (HTML|XML|text) report|file://|/build/reports/lint)");
  return re;
}

}  // namespace

namespace detail {

bool filter_build_line(std::string_view line) {
  // Always strip these
  if (TASK_LINE().is_match(line) || DAEMON_LINE().is_match(line) || PROGRESS().is_match(line) ||
      TRY_SECTION().is_match(line)) {
    return false;
  }

  // Always keep these
  return BUILD_STATUS().is_match(line) || ACTIONABLE().is_match(line) ||
         ERROR_LINE().is_match(line) || WARN_LINE().is_match(line) ||
         BUILD_SCAN().is_match(line) ||
         rtk::str::trim(line).empty();  // preserve blank lines that separate error sections
}

/// Returns true if an `at ...` stack frame belongs to a test framework
/// (JUnit, Gradle runner, reflection) rather than user code.
bool is_framework_frame(std::string_view trimmed) {
  return rtk::str::starts_with(trimmed, "at org.junit.") ||
         rtk::str::starts_with(trimmed, "at junit.") ||
         rtk::str::starts_with(trimmed, "at java.lang.reflect.") ||
         rtk::str::starts_with(trimmed, "at sun.reflect.") ||
         rtk::str::starts_with(trimmed, "at org.gradle.");
}

std::string filter_test(std::string_view output) {
  if (output.empty()) {
    return std::string();
  }

  std::vector<std::string_view> result_lines;
  bool in_failure_block = false;

  for (std::string_view line : rtk::str::lines(output)) {
    // Skip always-noise lines
    if (TASK_LINE().is_match(line) || TRY_SECTION().is_match(line)) {
      continue;
    }

    // Build summary lines always kept
    if (BUILD_STATUS().is_match(line) || ACTIONABLE().is_match(line) ||
        SUMMARY_LINE().is_match(line)) {
      result_lines.push_back(line);
      continue;
    }

    // PASSED/SKIPPED per-test lines — strip
    if (PASSED_SKIPPED().is_match(line)) {
      in_failure_block = false;
      continue;
    }

    // FAILED per-test lines — keep + enter failure block for stack trace
    if (FAILED_LINE().is_match(line)) {
      in_failure_block = true;
      result_lines.push_back(line);
      continue;
    }

    // Stack trace lines following a failure
    if (in_failure_block) {
      const std::string_view trimmed = rtk::str::trim(line);
      if (rtk::str::starts_with(trimmed, "java.") || rtk::str::starts_with(trimmed, "kotlin.")) {
        // Exception class + message — always keep
        result_lines.push_back(line);
      } else if (rtk::str::starts_with(trimmed, "at ")) {
        // Skip framework frames, keep first user-code frame
        if (!is_framework_frame(trimmed)) {
          result_lines.push_back(line);
          in_failure_block = false;
        }
      } else if (!trimmed.empty()) {
        in_failure_block = false;
      }
    }
  }

  const std::string filtered = rtk::str::join(result_lines, "\n");

  // Guarantee non-empty output
  if (rtk::str::trim(filtered).empty()) {
    if (rtk::str::contains(output, "BUILD SUCCESSFUL")) {
      return std::string("ok ✓ (no test output — add testLogging to build.gradle for details)");
    }
    return std::string(rtk::str::trim(output));
  }

  return filtered;
}

std::string filter_connected(std::string_view output) {
  if (output.empty()) {
    return std::string();
  }

  // Special case: no device
  if (rtk::str::contains(output, "No connected devices!")) {
    return std::string(
        "connectedAndroidTest failed: No connected devices! Start an emulator or connect a "
        "device.");
  }

  std::vector<std::string_view> result_lines;

  for (std::string_view line : rtk::str::lines(output)) {
    if (INSTRUMENTATION_STATUS().is_match(line) || INSTRUMENTATION_RESULT().is_match(line) ||
        INSTRUMENTATION_CODE().is_match(line) || STARTING_TESTS().is_match(line) ||
        INSTALLING_APK().is_match(line) || TASK_LINE().is_match(line) ||
        TRY_SECTION().is_match(line)) {
      continue;
    }
    result_lines.push_back(line);
  }

  // After stripping instrumentation noise, connected test output uses the same
  // PASSED/FAILED line format as unit tests — delegate to filter_test.
  const std::string joined = rtk::str::join(result_lines, "\n");
  const std::string filtered = filter_test(joined);

  if (rtk::str::trim(filtered).empty()) {
    return std::string("ok ✓ (connected tests passed)");
  }
  return filtered;
}

std::string filter_lint(std::string_view output) {
  if (output.empty()) {
    return std::string();
  }

  // Android lint emits violation + code snippet + caret + explanation,
  // separated from the next violation by a blank line. We keep up to 3
  // non-empty context lines so the LLM sees what code is wrong without
  // having to open the file.
  constexpr size_t MAX_CONTEXT_LINES = 3;

  std::vector<std::string_view> result_lines;
  size_t context_remaining = 0;

  for (std::string_view line : rtk::str::lines(output)) {
    if (TASK_LINE().is_match(line) || TRY_SECTION().is_match(line) ||
        REPORT_LINE().is_match(line)) {
      context_remaining = 0;
      continue;
    }

    const bool is_android_lint =
        ANDROID_LINT_ERROR().is_match(line) || ANDROID_LINT_WARNING().is_match(line);

    if (BUILD_STATUS().is_match(line) || ACTIONABLE().is_match(line) ||
        LINT_SUMMARY_LINE().is_match(line) || is_android_lint ||
        KTLINT_VIOLATION().is_match(line) || DETEKT_VIOLATION().is_match(line)) {
      result_lines.push_back(line);
      // Only Android lint violations have multi-line context;
      // ktlint/detekt/summary lines are single-line.
      context_remaining = is_android_lint ? MAX_CONTEXT_LINES : 0;
      continue;
    }

    if (context_remaining > 0) {
      if (rtk::str::trim(line).empty()) {
        // Blank line terminates the context block
        context_remaining = 0;
      } else {
        result_lines.push_back(line);
        context_remaining -= 1;
      }
    }
  }

  const std::string filtered = rtk::str::join(result_lines, "\n");

  if (rtk::str::trim(filtered).empty()) {
    if (rtk::str::contains(output, "BUILD SUCCESSFUL")) {
      return std::string("ok ✓ lint passed");
    }
    return std::string(rtk::str::trim(output));
  }

  return filtered;
}

std::string filter_dependencies(std::string_view output) {
  if (output.empty()) {
    return std::string();
  }

  std::vector<std::pair<std::string, std::vector<std::string>>> configs;
  std::string current_config;
  std::vector<std::string> current_deps;
  size_t total_deps = 0;

  for (std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);

    // Skip noise
    if (trimmed.empty() || TASK_LINE().is_match(trimmed) || TRY_SECTION().is_match(trimmed) ||
        BUILD_STATUS().is_match(trimmed) || ACTIONABLE().is_match(trimmed) ||
        rtk::str::starts_with(trimmed, "Downloading") ||
        rtk::str::starts_with(trimmed, "Download ") ||
        rtk::str::starts_with(trimmed, "Starting a Gradle") || trimmed == "No dependencies" ||
        trimmed == "(n)") {
      continue;
    }

    // Configuration header: "compileClasspath - Compile classpath for source set 'main'."
    // Not indented, not a tree line, contains " - "
    if (!rtk::str::starts_with(trimmed, '+') && !rtk::str::starts_with(trimmed, '|') &&
        !rtk::str::starts_with(trimmed, '\\') && !rtk::str::starts_with(trimmed, ' ') &&
        rtk::str::contains(trimmed, " - ")) {
      if (!current_config.empty() && !current_deps.empty()) {
        configs.emplace_back(current_config, current_deps);
      }
      const std::vector<std::string_view> split = rtk::str::split(trimmed, " - ");
      current_config =
          split.empty() ? std::string(trimmed) : std::string(split.front());
      current_deps = std::vector<std::string>();
      continue;
    }

    // Top-level dependencies only (first level of the tree).
    // Check the *untrimmed* line — top-level deps start at column 0,
    // transitive deps are indented (e.g., "|    +---" or "     \---").
    if ((rtk::str::starts_with(line, "+---") || rtk::str::starts_with(line, "\\---")) &&
        !current_config.empty()) {
      const std::string dep =
          std::string(rtk::str::trim_start_matches(
                          rtk::str::trim_start_matches(trimmed, "+--- "), "\\--- "));
      current_deps.push_back(dep);
      total_deps += 1;
    }
  }

  // Flush last config
  if (!current_config.empty() && !current_deps.empty()) {
    configs.emplace_back(current_config, current_deps);
  }

  if (configs.empty()) {
    if (rtk::str::contains(output, "BUILD SUCCESSFUL")) {
      return std::string("ok ✓ no dependencies");
    }
    return std::string(rtk::str::trim(output));
  }

  std::string result = fmt::format("{} top-level dependencies across {} configurations\n",
                                   total_deps, configs.size());

  constexpr size_t MAX_GRADLE_DEPS = rtk::core::truncate::CAP_LIST;
  for (const auto& config : configs) {
    const std::string& cfg = config.first;
    const std::vector<std::string>& deps = config.second;
    result += fmt::format("\n{} ({}):\n", cfg, deps.size());
    for (size_t i = 0; i < deps.size() && i < MAX_GRADLE_DEPS; ++i) {
      result += fmt::format("  {}\n", deps[i]);
    }
    if (deps.size() > MAX_GRADLE_DEPS) {
      result += fmt::format("  ... +{} more\n", deps.size() - MAX_GRADLE_DEPS);
    }
  }

  return std::string(rtk::str::trim_end(result));
}

GradlewTask detect_task(const std::vector<std::string>& args) {
  // Use the last non-flag, non-clean task to determine the filter.
  // Example: `clean assembleDebug` → Build (last non-clean task).
  // Note: for mixed-task invocations like `test assemble`, last wins.
  std::string task;
  for (const std::string& a : args) {
    if (rtk::str::starts_with(a, '-')) {
      continue;
    }
    std::string lowered = rtk::str::to_lowercase(a);
    if (lowered == "clean") {
      continue;
    }
    task = std::move(lowered);
  }

  if (rtk::str::contains(task, "connected")) {
    return GradlewTask::ConnectedTest;
  } else if (rtk::str::contains(task, "test")) {
    return GradlewTask::Test;
  } else if (rtk::str::contains(task, "assemble") || rtk::str::contains(task, "build") ||
             rtk::str::contains(task, "bundle") || rtk::str::contains(task, "install")) {
    return GradlewTask::Build;
  } else if (rtk::str::contains(task, "lint") || rtk::str::contains(task, "ktlint") ||
             rtk::str::contains(task, "detekt")) {
    return GradlewTask::Lint;
  } else if (task == "check") {
    return GradlewTask::Test;
  } else if (rtk::str::contains(task, "dependencies")) {
    return GradlewTask::Dependencies;
  } else if (task.empty()) {
    // Only "clean" was passed (filtered out above) → treat as Build to filter task noise
    return GradlewTask::Build;
  } else {
    return GradlewTask::Other;
  }
}

}  // namespace detail

using detail::detect_task;
using detail::filter_build_line;
using detail::filter_connected;
using detail::filter_dependencies;
using detail::filter_lint;
using detail::filter_test;

/// `StreamFilter` for build mode: keeps lines for which `filter_build_line` returns true.
class BuildLineFilter : public rtk::core::stream::StreamFilter {
 public:
  std::optional<std::string> feed_line(std::string_view line) override {
    if (filter_build_line(line)) {
      return fmt::format("{}\n", line);
    }
    return std::nullopt;
  }

  std::string flush() override { return std::string(); }
};

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  for (const std::string& a : args) {
    if (a == "--stacktrace" || a == "--info" || a == "--debug" || a == "--full-stacktrace") {
      const std::vector<std::string> osargs(args.begin(), args.end());
      return rtk::core::runner::run_passthrough(gradlew_binary(), osargs, verbose);
    }
  }

  rtk::Command cmd = new_gradle_command(args);
  const std::string args_display = rtk::core::shell::display_args(args);
  const std::string_view tool = gradlew_binary();

  switch (detect_task(args)) {
    case GradlewTask::Build:
      return rtk::core::runner::run_streamed(
          std::move(cmd), tool, args_display,
          std::make_unique<BuildLineFilter>(),
          rtk::core::runner::RunOptions::with_tee("gradlew_build"));
    case GradlewTask::Test:
      return rtk::core::runner::run_filtered(
          std::move(cmd), tool, args_display, filter_test,
          rtk::core::runner::RunOptions::with_tee("gradlew_test"));
    case GradlewTask::ConnectedTest:
      return rtk::core::runner::run_filtered(
          std::move(cmd), tool, args_display, filter_connected,
          rtk::core::runner::RunOptions::with_tee("gradlew_connected"));
    case GradlewTask::Lint:
      return rtk::core::runner::run_filtered(
          std::move(cmd), tool, args_display, filter_lint,
          rtk::core::runner::RunOptions::with_tee("gradlew_lint"));
    case GradlewTask::Dependencies:
      return rtk::core::runner::run_filtered(
          std::move(cmd), tool, args_display, filter_dependencies,
          rtk::core::runner::RunOptions::with_tee("gradlew_deps"));
    case GradlewTask::Other: {
      const std::vector<std::string> osargs(args.begin(), args.end());
      return rtk::core::runner::run_passthrough(gradlew_binary(), osargs, verbose);
    }
  }
  return 0;
}

}  // namespace rtk::cmds::jvm::gradlew_cmd
