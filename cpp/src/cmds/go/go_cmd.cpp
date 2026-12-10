// Filters Go command output — test results, build errors, vet warnings.
//
// Items the Rust file keeps private and its test module names (`GoTool`, `go_tool_from_name`,
// `match_go_tool`, `has_golangci_format_flag`, `filter_go_build_with_exit`, `filter_go_vet`,
// `is_go_build_error_line`, `compact_package_name`) are `detail` declarations in the header
// with their bodies here, in the Rust file's order.
//
// `serde_json::from_str::<GoTestEvent>` is `rtk::json::from_str` plus the `from_json` written
// out by hand (the derive has no C++ counterpart), reproducing serde's rules for these eight
// fields: `Action` is required, the other seven are `Option<..>` and so absent-or-null → None.

#include "cmds/go/go_cmd.hpp"

#include "cmds/go/golangci_cmd.hpp"
#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rtk::cmds::go::go_cmd {

namespace {

using rtk::core::utils::truncate;

// #[derive(Debug, Deserialize)]
// #[allow(dead_code)]
struct GoTestEvent {
  std::optional<std::string> time;        // "Time"
  std::string action;                     // "Action"
  std::optional<std::string> package;     // "Package"
  std::optional<std::string> test;        // "Test"
  std::optional<std::string> output;      // "Output"
  std::optional<double> elapsed;          // "Elapsed"
  std::optional<std::string> import_path; // "ImportPath"
  std::optional<std::string> failed_build;  // "FailedBuild"
};

/// `serde_json::from_str::<GoTestEvent>(line)`: `Err` for a syntax error, a non-object, a
/// missing `Action` or a mistyped field.
rtk::Result<GoTestEvent> go_test_event_from_json(std::string_view line) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(line);
  if (parsed.is_err()) return rtk::Err(std::move(parsed).error());
  const rtk::json::Value& v = parsed.value();
  RTK_TRY_VOID(rtk::json::expect_object(v));

  GoTestEvent event;
  event.action = RTK_TRY(rtk::json::field<std::string>(v, "Action"));
  event.time = RTK_TRY(rtk::json::field_opt<std::string>(v, "Time"));
  event.package = RTK_TRY(rtk::json::field_opt<std::string>(v, "Package"));
  event.test = RTK_TRY(rtk::json::field_opt<std::string>(v, "Test"));
  event.output = RTK_TRY(rtk::json::field_opt<std::string>(v, "Output"));
  event.elapsed = RTK_TRY(rtk::json::field_opt<double>(v, "Elapsed"));
  event.import_path = RTK_TRY(rtk::json::field_opt<std::string>(v, "ImportPath"));
  event.failed_build = RTK_TRY(rtk::json::field_opt<std::string>(v, "FailedBuild"));
  return event;
}

// #[derive(Debug, Default)]
struct PackageResult {
  size_t pass = 0;
  size_t fail = 0;
  size_t skip = 0;
  bool build_failed = false;
  std::vector<std::string> build_errors;
  std::vector<std::pair<std::string, std::vector<std::string>>> failed_tests;  // (test_name, output_lines)
  bool package_failed = false;  // package-level failure (timeout, signal, etc.)
  std::vector<std::string> package_fail_output;  // output lines collected before the package fail
  std::optional<std::string> fuzz_summary;
};

rtk::Result<int32_t> forwarded_help(std::string_view subcommand,
                                    const std::vector<std::string>& args, uint8_t verbose) {
  std::vector<std::string> forwarded;
  forwarded.push_back(std::string(subcommand));
  forwarded.insert(forwarded.end(), args.begin(), args.end());
  return rtk::core::runner::run_passthrough("go", forwarded, verbose);
}

bool is_pipe_test_action(std::string_view action) {
  return action == "start" || action == "run" || action == "pause" || action == "cont" ||
         action == "pass" || action == "bench" || action == "fail" || action == "output" ||
         action == "skip";
}

std::optional<GoTestEvent> pipe_event(std::string_view line) {
  rtk::Result<GoTestEvent> parsed = go_test_event_from_json(line);
  if (parsed.is_err()) return std::nullopt;
  const GoTestEvent event = std::move(parsed).value();
  const bool supported = [&] {
    if (event.action == "build-output") {
      return event.import_path.has_value() && event.output.has_value();
    }
    if (event.action == "build-fail") {
      return event.import_path.has_value();
    }
    const std::string_view action = event.action;
    return is_pipe_test_action(action) && (action != "output" || event.output.has_value());
  }();
  if (supported && is_pipe_test_action(event.action) && !event.package.has_value() &&
      !event.test.has_value() && !event.output.has_value()) {
    // Package-less lifecycle records can contain just Action/Time/Elapsed.
    // Unknown fields on a metadata-only log must not lose their diagnostics
    // merely because the log uses the same verb or timestamp as test2json.
    rtk::Result<rtk::json::Value> fields = rtk::json::from_str(line);
    if (fields.is_err()) return std::nullopt;
    const rtk::json::Value::object_t* object = rtk::json::as_object(fields.value());
    if (object == nullptr) return std::nullopt;
    for (const auto& entry : *object) {
      const std::string_view key = entry.first;
      if (!(key == "Action" || key == "Time" || key == "Elapsed")) {
        return std::nullopt;
      }
    }
  }
  if (!supported) return std::nullopt;
  return event;
}

bool pipe_test_evidence(const GoTestEvent& event) {
  // test2json may omit both Package and Time. Bare lifecycle records are
  // accepted within a stream, but a lone {"Action":"pass"} is not evidence.
  return is_pipe_test_action(event.action) &&
         (event.package.has_value() || event.test.has_value() || event.time.has_value() ||
          event.output.has_value() || event.elapsed.has_value());
}

std::string_view pipe_event_line(size_t index, std::string_view line) {
  if (index == 0) {
    return rtk::str::trim(rtk::str::strip_prefix(line, "\uFEFF").value_or(line));
  } else {
    return rtk::str::trim(line);
  }
}

std::string format_go_build_failure(std::string_view output, int32_t exit_code) {
  std::vector<std::string> lines;
  for (const std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);
    if (!trimmed.empty()) lines.push_back(std::string(trimmed));
  }

  if (lines.empty()) {
    return fmt::format("Go build: failed (exit {})", exit_code);
  }

  std::string result;
  result.append(fmt::format("Go build: failed (exit {})\n", exit_code));
  result.append("═══════════════════════════════════════\n");

  constexpr size_t MAX_GO_BUILD_ERRORS = rtk::core::truncate::CAP_ERRORS;
  for (size_t i = 0; i < lines.size() && i < MAX_GO_BUILD_ERRORS; ++i) {
    result.append(fmt::format("{}. {}\n", i + 1, truncate(lines[i], 120)));
  }

  if (lines.size() > MAX_GO_BUILD_ERRORS) {
    result.append(fmt::format("\n… +{} more output lines\n", lines.size() - MAX_GO_BUILD_ERRORS));
  }

  return std::string(rtk::str::trim(result));
}

/// Detect golangci-lint major version when invoked via `go tool`.
/// Returns 1 on any failure (safe fallback — v1 behaviour).
uint32_t detect_go_tool_golangci_version() {
  rtk::Command cmd = rtk::core::utils::resolved_command("go");
  cmd.arg("tool").arg("golangci-lint").arg("--version");

  rtk::Result<rtk::core::stream::CaptureResult> captured =
      rtk::core::stream::exec_capture_unguarded(cmd);
  if (captured.is_err()) return 1;
  const rtk::core::stream::CaptureResult& r = captured.value();
  const std::string_view version_text =
      rtk::str::trim(r.stdout).empty() ? std::string_view(r.stderr) : std::string_view(r.stdout);
  return golangci_cmd::parse_major_version(version_text);
}

/// Run `go tool golangci-lint` and filter its output via the golangci JSON filter.
/// Reusing parts of golangci_cmd.
rtk::Result<int32_t> run_go_tool_golangci_lint(const std::vector<std::string>& args,
                                               uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  const uint32_t version = detect_go_tool_golangci_version();

  rtk::Command cmd = rtk::core::utils::resolved_command("go");
  cmd.arg("tool").arg("golangci-lint");

  const bool has_format = detail::has_golangci_format_flag(args);

  if (!has_format) {
    if (version >= 2) {
      cmd.arg("run").arg("--output.json.path").arg("stdout");
    } else {
      cmd.arg("run").arg("--out-format=json");
    }
  } else {
    cmd.arg("run");
  }

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    if (version >= 2) {
      rtk::io::eprintln("Running: go tool golangci-lint run --output.json.path stdout");
    } else {
      rtk::io::eprintln("Running: go tool golangci-lint run --out-format=json");
    }
  }

  rtk::core::stream::CaptureResult capture =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run go tool golangci-lint"));
  const std::string& stdout_ = capture.stdout;
  const std::string& stderr_ = capture.stderr;
  const int32_t exit_code = capture.exit_code;
  const std::string raw = fmt::format("{}\n{}", stdout_, stderr_);

  // v2 outputs JSON on first line + trailing text; v1 outputs just JSON
  const std::string json_output = [&]() -> std::string {
    if (version >= 2) {
      const std::vector<std::string_view> lines = rtk::str::lines(stdout_);
      return std::string(lines.empty() ? std::string_view("") : lines[0]);
    } else {
      return stdout_;
    }
  }();

  const std::string filtered = golangci_cmd::filter_golangci_json(json_output, version);
  const std::string_view shown = rtk::core::guard::never_worse(raw, filtered);
  rtk::io::println("{}", shown);

  if (!rtk::str::trim(stderr_).empty() && verbose > 0) {
    rtk::io::eprintln("{}", rtk::str::trim(stderr_));
  }

  timer.track("go tool golangci-lint", "rtk go tool golangci-lint", raw, shown);

  // golangci-lint: exit 0 = clean, exit 1 = lint issues found (not an error),
  // exit 2+ = config/build error, None = killed by signal (OOM, SIGKILL)
  return exit_code == 1 ? 0 : exit_code;
}

bool is_go_test_location_line(std::string_view line) {
  if (const std::optional<std::pair<std::string_view, std::string_view>> parts =
          rtk::str::split_once(line, ".go:")) {
    const std::string_view rest = parts->second;
    const std::optional<char32_t> first = rtk::str::first_char(rest);
    return first.has_value() && rtk::str::is_ascii_digit(*first);
  } else {
    return false;
  }
}

bool is_go_test_failure_line(std::string_view line) {
  const std::string lower = rtk::str::to_lowercase(line);

  return rtk::str::starts_with(lower, "panic:") || rtk::str::starts_with(lower, "error:") ||
         rtk::str::contains(lower, " error:") || rtk::str::contains(lower, "expected") ||
         rtk::str::contains(lower, "got") || rtk::str::contains(lower, "want") ||
         rtk::str::contains(lower, "actual") || rtk::str::contains(lower, "assert") ||
         rtk::str::contains(lower, "mismatch") || rtk::str::contains(lower, "unexpected") ||
         rtk::str::contains(lower, "fatal") || rtk::str::starts_with(line, "at ");
}

std::vector<std::string> select_go_test_failure_lines(const std::vector<std::string>& outputs) {
  std::vector<std::string> relevant;
  bool keep_next_context_line = false;

  for (const std::string& line : outputs) {
    const std::string_view trimmed = rtk::str::trim(line);

    if (trimmed.empty() || rtk::str::starts_with(trimmed, "=== RUN") ||
        rtk::str::starts_with(trimmed, "--- FAIL") || rtk::str::starts_with(trimmed, "--- PASS")) {
      keep_next_context_line = false;
      continue;
    }

    const bool is_location = is_go_test_location_line(trimmed);
    const bool is_failure = is_go_test_failure_line(trimmed);

    if (is_location || is_failure || keep_next_context_line) {
      relevant.push_back(std::string(trimmed));
      keep_next_context_line = is_location;
    } else {
      keep_next_context_line = false;
    }

    if (relevant.size() >= 5) {
      break;
    }
  }

  if (relevant.empty()) {
    for (const std::string& raw : outputs) {
      const std::string_view line = rtk::str::trim(raw);
      if (!line.empty() && !rtk::str::starts_with(line, "=== RUN") &&
          !rtk::str::starts_with(line, "--- FAIL") && !rtk::str::starts_with(line, "--- PASS")) {
        relevant.push_back(std::string(line));
        break;
      }
    }
  }

  return relevant;
}

std::string format_fuzz_summary(const std::unordered_map<std::string, PackageResult>& packages,
                                size_t total_pass, size_t total_fuzz) {
  std::string result = fmt::format("Go test: {} passed, {} fuzz in {} packages\n", total_pass,
                                   total_fuzz, packages.size());
  std::vector<std::pair<const std::string*, const std::string*>> fuzzed;
  for (const auto& [pkg, r] : packages) {
    if (r.fuzz_summary.has_value()) {
      fuzzed.emplace_back(&pkg, &*r.fuzz_summary);
    }
  }
  // Rust: `fuzzed.sort()` on `(&String, &String)` pairs — by package, then by summary.
  std::sort(fuzzed.begin(), fuzzed.end(), [](const auto& a, const auto& b) {
    if (*a.first != *b.first) return *a.first < *b.first;
    return *a.second < *b.second;
  });
  for (const auto& [package, summary] : fuzzed) {
    result.append(fmt::format("{}\n  {}\n", detail::compact_package_name(*package), *summary));
  }
  return std::string(rtk::str::trim(result));
}

}  // namespace

namespace detail {

std::optional<GoTool> go_tool_from_name(std::string_view name) {
  if (name == "golangci-lint") return GoTool::GolangciLint;
  return std::nullopt;
}

std::optional<std::pair<GoTool, std::span<const std::string>>> match_go_tool(
    const std::vector<std::string>& args) {
  if (!args.empty() && args[0] == "tool" && args.size() > 1) {
    if (const std::optional<GoTool> tool = go_tool_from_name(args[1])) {
      return std::make_pair(*tool, std::span<const std::string>(args).subspan(2));
    }
  }
  return std::nullopt;
}

bool has_golangci_format_flag(std::span<const std::string> args) {
  for (const std::string& raw : args) {
    const std::string_view s = raw;
    if (s == "--out-format" || rtk::str::starts_with(s, "--out-format=") ||
        s == "--output.json.path" || rtk::str::starts_with(s, "--output.json.path=")) {
      return true;
    }
  }
  return false;
}

std::string filter_go_build_with_exit(std::string_view output, int32_t exit_code) {
  std::vector<std::string> errors;

  for (const std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);
    if (is_go_build_error_line(trimmed)) {
      errors.push_back(std::string(trimmed));
    }
  }

  if (errors.empty()) {
    if (exit_code == 0) {
      return std::string("Go build: Success");
    } else {
      return format_go_build_failure(output, exit_code);
    }
  }

  std::string result;
  result.append(fmt::format("Go build: {} errors\n", errors.size()));

  constexpr size_t MAX_GO_BUILD_ERRORS = rtk::core::truncate::CAP_ERRORS;
  for (size_t i = 0; i < errors.size() && i < MAX_GO_BUILD_ERRORS; ++i) {
    result.append(fmt::format("{}. {}\n", i + 1, truncate(errors[i], 120)));
  }

  if (errors.size() > MAX_GO_BUILD_ERRORS) {
    result.append(fmt::format("\n… +{} more errors\n", errors.size() - MAX_GO_BUILD_ERRORS));
    const std::string all_errors = rtk::str::join(errors, "\n");
    if (const std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
            all_errors, "go-build", MAX_GO_BUILD_ERRORS + 1)) {
      result.append(fmt::format("  {}\n", *hint));
    }
  }

  return std::string(rtk::str::trim(result));
}

std::string filter_go_vet(std::string_view output) {
  std::vector<std::string> issues;

  for (const std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);

    // Collect issue lines (vet reports issues with file:line:col format)
    if (!trimmed.empty() && !rtk::str::starts_with(trimmed, '#') &&
        rtk::str::contains(trimmed, ".go:")) {
      issues.push_back(std::string(trimmed));
    }
  }

  if (issues.empty()) {
    return std::string("Go vet: No issues found");
  }

  std::string result;
  result.append(fmt::format("Go vet: {} issues\n", issues.size()));

  constexpr size_t MAX_GO_VET_ISSUES = rtk::core::truncate::CAP_ERRORS;
  for (size_t i = 0; i < issues.size() && i < MAX_GO_VET_ISSUES; ++i) {
    result.append(fmt::format("{}. {}\n", i + 1, truncate(issues[i], 120)));
  }

  if (issues.size() > MAX_GO_VET_ISSUES) {
    result.append(fmt::format("\n… +{} more issues\n", issues.size() - MAX_GO_VET_ISSUES));
    const std::string all_issues = rtk::str::join(issues, "\n");
    if (const std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
            all_issues, "go-vet", MAX_GO_VET_ISSUES + 1)) {
      result.append(fmt::format("  {}\n", *hint));
    }
  }

  return std::string(rtk::str::trim(result));
}

bool is_go_build_error_line(std::string_view line) {
  const std::string_view trimmed = rtk::str::trim(line);
  if (trimmed.empty()) {
    return false;
  }

  const std::string lower = rtk::str::to_lowercase(trimmed);

  // Go download/progress lines often contain package names like pkg/errors,
  // xerrors, or multierror. These are not compilation failures.
  if (rtk::str::starts_with(lower, "go: downloading ") ||
      rtk::str::starts_with(lower, "go: finding ") ||
      rtk::str::starts_with(lower, "go: extracting ")) {
    return false;
  }

  // Package headers are context, not errors by themselves.
  if (rtk::str::starts_with(trimmed, '#')) {
    return false;
  }

  // Canonical compiler/config error locations: file:line:col: ...
  const bool is_go_config_location =
      !rtk::str::starts_with(lower, "go: ") &&
      (rtk::str::contains(lower, "go.mod:") || rtk::str::contains(lower, "go.work:") ||
       rtk::str::contains(lower, "go.sum:"));
  if (rtk::str::contains(trimmed, ".go:") || is_go_config_location) {
    return true;
  }

  // Some compiler/module failures do not include a file.go:line:col location.
  static const std::vector<std::string_view> non_file_error_prefixes = {
      "undefined: ",
      "cannot use ",
      "cannot find package ",
      "no required module provides package ",
      "missing go.sum entry for module providing package ",
      "found packages ",
      "go: go.mod file not found in current directory or any parent directory",
      "go: cannot load module ",
      "go: build failed",
      "go: error ",
      "error: ",
      "pattern ",
      "go: updates to go.mod needed",
      "go: inconsistent vendoring",
      "no go files in ",
  };

  for (const std::string_view prefix : non_file_error_prefixes) {
    if (rtk::str::starts_with(lower, prefix)) return true;
  }
  return rtk::str::contains(lower, "import cycle not allowed") ||
         rtk::str::contains(lower, "build constraints exclude all go files") ||
         rtk::str::contains(lower, "function main is undeclared in the main package");
}

std::string compact_package_name(std::string_view package) {
  // Remove common module prefixes like github.com/user/repo/
  if (const std::optional<size_t> pos = rtk::str::rfind(package, '/')) {
    return std::string(package.substr(*pos + 1));
  } else {
    return std::string(package);
  }
}

}  // namespace detail

rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose) {
  if (rtk::core::runner::requests_help_args("go", args)) {
    return forwarded_help("test", args, verbose);
  }
  rtk::Command cmd = rtk::core::utils::resolved_command("go");
  cmd.arg("test");

  bool skip_json = false;
  for (const std::string& arg : args) {
    if (arg == "-json" || rtk::str::starts_with(arg, "-bench")) {
      skip_json = true;
      break;
    }
  }

  if (!skip_json) {
    cmd.arg("-json");
  }

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: go test {}{}", !skip_json ? "-json " : "", rtk::str::join(args, " "));
  }

  if (skip_json) {
    return rtk::core::runner::run_filtered(
        cmd, "go test", rtk::core::shell::display_args(args),
        [](std::string_view s) { return std::string(s); },
        rtk::core::runner::RunOptions::stdout_only().tee("go_test"));
  }
  return rtk::core::runner::run_filtered(
      cmd, "go test", rtk::core::shell::display_args(args),
      [](std::string_view s) { return filter_go_test_json(s); },
      rtk::core::runner::RunOptions::stdout_only().tee("go_test"));
}

rtk::Result<int32_t> run_build(const std::vector<std::string>& args, uint8_t verbose) {
  if (rtk::core::runner::requests_help_args("go", args)) {
    return forwarded_help("build", args, verbose);
  }
  rtk::Command cmd = rtk::core::utils::resolved_command("go");
  cmd.arg("build");

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: go build {}", rtk::str::join(args, " "));
  }

  return rtk::core::runner::run_filtered_with_exit(
      cmd, "go build", rtk::core::shell::display_args(args),
      [](std::string_view s, int32_t exit_code) { return detail::filter_go_build_with_exit(s, exit_code); },
      rtk::core::runner::RunOptions::with_tee("go_build"));
}

rtk::Result<int32_t> run_vet(const std::vector<std::string>& args, uint8_t verbose) {
  if (rtk::core::runner::requests_help_args("go", args)) {
    return forwarded_help("vet", args, verbose);
  }
  rtk::Command cmd = rtk::core::utils::resolved_command("go");
  cmd.arg("vet");

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: go vet {}", rtk::str::join(args, " "));
  }

  return rtk::core::runner::run_filtered(
      cmd, "go vet", rtk::core::shell::display_args(args),
      [](std::string_view s) { return detail::filter_go_vet(s); },
      rtk::core::runner::RunOptions::with_tee("go_vet"));
}

rtk::Result<int32_t> run_other(const std::vector<std::string>& args, uint8_t verbose) {
  if (args.empty()) {
    RTK_BAIL("go: no subcommand specified");
  }

  // Intercept: `go tool <known>` invocations for filtered output
  if (const std::optional<std::pair<detail::GoTool, std::span<const std::string>>> matched =
          detail::match_go_tool(args)) {
    const std::vector<std::string> tool_args(matched->second.begin(), matched->second.end());
    switch (matched->first) {
      case detail::GoTool::GolangciLint:
        return run_go_tool_golangci_lint(tool_args, verbose);
    }
  }

  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  const std::string subcommand = args[0];
  rtk::Command cmd = rtk::core::utils::resolved_command("go");
  cmd.arg(subcommand);

  for (size_t i = 1; i < args.size(); ++i) {
    cmd.arg(args[i]);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: go {} ...", subcommand);
  }

  const rtk::core::stream::CaptureResult captured =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).with_context(
          [&] { return fmt::format("Failed to run go {}", subcommand); }));
  const std::string raw = fmt::format("{}\n{}", captured.stdout, captured.stderr);

  rtk::io::print("{}", captured.stdout);
  rtk::io::eprint("{}", captured.stderr);

  const std::string label = fmt::format("go {}", rtk::core::shell::quote_word(subcommand));
  timer.track(label, fmt::format("rtk {}", label), raw,
              raw);  // No filtering for unsupported commands

  return captured.exit_code;
}

bool is_go_test_json(std::string_view input) {
  const std::vector<std::string_view> lines = rtk::str::lines(input);
  for (size_t index = 0; index < lines.size(); ++index) {
    const std::string_view line = pipe_event_line(index, lines[index]);
    if (line.empty() || rtk::str::starts_with(line, "go: downloading ")) {
      continue;
    }
    const std::optional<GoTestEvent> event = pipe_event(line);
    if (!event.has_value()) {
      return false;
    }
    if (pipe_test_evidence(*event)) {
      return true;
    }
  }
  return false;
}

std::string filter_go_test_pipe(std::string_view input) {
  struct Record {
    std::string_view raw;
    std::string_view line;
    std::optional<GoTestEvent> event;
  };
  std::vector<Record> records;
  {
    const std::vector<std::string_view> raw_lines = rtk::str::split_inclusive(input, '\n');
    records.reserve(raw_lines.size());
    for (size_t index = 0; index < raw_lines.size(); ++index) {
      const std::string_view raw = raw_lines[index];
      const std::string_view line = pipe_event_line(index, raw);
      records.push_back(Record{raw, line, pipe_event(line)});
    }
  }
  bool any = false;
  for (const Record& record : records) {
    if (record.event.has_value() && pipe_test_evidence(*record.event)) {
      any = true;
      break;
    }
  }
  if (!any) {
    return std::string(input);
  }

  // The reducer renders build output only for a matching package-level fail.
  // Unmatched build records must not disappear beside otherwise valid tests.
  std::unordered_set<std::string_view> failed_packages;
  bool repeated_build_failure = false;
  for (const Record& record : records) {
    if (!record.event.has_value()) continue;
    const GoTestEvent& event = *record.event;
    if (event.action == "fail" && !event.test.has_value() && event.failed_build.has_value()) {
      const std::string_view package = event.package.has_value()
                                           ? std::string_view(*event.package)
                                           : std::string_view("unknown");
      if (!failed_packages.insert(package).second) {
        repeated_build_failure = true;
      }
    }
  }
  std::unordered_map<std::string, size_t> represented_builds;
  for (size_t index = 0; index < records.size(); ++index) {
    const Record& record = records[index];
    if (!record.event.has_value()) continue;
    const GoTestEvent& event = *record.event;
    if (!(event.action == "fail" && !event.test.has_value())) continue;
    if (event.failed_build.has_value()) {
      // Rust collects into a `HashMap`, which keeps the LAST index for a repeated path.
      represented_builds[*event.failed_build] = index;
    }
  }
  // A later build failure for the same package can replace earlier errors in
  // the reducer. Retain all build records when that representation is lossy.
  if (repeated_build_failure) {
    represented_builds.clear();
  }
  std::string events;
  std::string residual;
  bool has_residual = false;
  for (size_t index = 0; index < records.size(); ++index) {
    const Record& record = records[index];
    const bool consumed = [&] {
      if (!record.event.has_value()) return false;
      const GoTestEvent& event = *record.event;
      if (event.action == "build-output" || event.action == "build-fail") {
        if (!event.import_path.has_value()) return false;
        const auto it = represented_builds.find(*event.import_path);
        return it != represented_builds.end() && index < it->second;
      } else {
        return true;
      }
    }();
    if (consumed) {
      events.append(record.line);
      events.push_back('\n');
    } else {
      // This also keeps CRLF and an unterminated final fragment intact.
      residual.append(record.raw);
      has_residual = has_residual || !record.line.empty();
    }
  }
  std::string shown = filter_go_test_json(events);
  if (has_residual) {
    shown.push_back('\n');
    shown.append(residual);
  }
  return shown;
}

std::string filter_go_test_json(std::string_view output) {
  std::unordered_map<std::string, PackageResult> packages;
  // (package, test) -> outputs
  std::map<std::pair<std::string, std::string>, std::vector<std::string>> current_test_output;
  std::unordered_map<std::string, std::vector<std::string>> build_output;  // import_path -> error lines

  for (const std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);
    if (trimmed.empty()) {
      continue;
    }

    rtk::Result<GoTestEvent> parsed = go_test_event_from_json(trimmed);
    if (parsed.is_err()) continue;  // Skip non-JSON lines
    const GoTestEvent event = std::move(parsed).value();

    // Handle build-output/build-fail events (use ImportPath, no Package)
    if (event.action == "build-output") {
      if (event.import_path.has_value() && event.output.has_value()) {
        const std::string text(rtk::str::trim_end(*event.output));
        if (!text.empty()) {
          build_output[*event.import_path].push_back(text);
        }
      }
      continue;
    }
    if (event.action == "build-fail") {
      // build-fail has ImportPath — we'll handle it when the package-level fail arrives
      continue;
    }

    const std::string package = event.package.value_or("unknown");
    PackageResult& pkg_result = packages[package];

    if (event.action == "pass" && event.test.has_value()) {
      pkg_result.pass += 1;
    } else if (event.action == "fail") {
      if (event.test.has_value()) {
        // Individual test failure
        pkg_result.fail += 1;

        // Collect output for failed test
        const std::pair<std::string, std::string> key{package, *event.test};
        std::vector<std::string> outputs;
        if (const auto it = current_test_output.find(key); it != current_test_output.end()) {
          outputs = std::move(it->second);
          current_test_output.erase(it);
        }
        pkg_result.failed_tests.emplace_back(*event.test, std::move(outputs));
      } else if (event.failed_build.has_value()) {
        // Package-level build failure
        pkg_result.build_failed = true;
        // Collect build errors from the import path
        if (const auto it = build_output.find(*event.failed_build); it != build_output.end()) {
          pkg_result.build_errors = std::move(it->second);
          build_output.erase(it);
        }
      } else {
        // Package-level failure without a specific test or build error
        // (timeout, signal kill, panic before test execution, etc.)
        pkg_result.package_failed = true;
      }
    } else if (event.action == "skip" && event.test.has_value()) {
      pkg_result.skip += 1;
    } else if (event.action == "output") {
      if (event.output.has_value()) {
        const std::string& output_text = *event.output;
        if (event.test.has_value()) {
          // Keep the package's last fuzz progress line: Go prints the final stats there
          if (rtk::str::starts_with(output_text, "fuzz: elapsed:")) {
            pkg_result.fuzz_summary = std::string(rtk::str::trim_end(output_text));
          }
          // Collect output for current test
          const std::pair<std::string, std::string> key{package, *event.test};
          current_test_output[key].push_back(std::string(rtk::str::trim_end(output_text)));
        } else {
          // Package-level output (timeout messages, signal info, etc.)
          const std::string_view trimmed_output = rtk::str::trim(output_text);
          if (!trimmed_output.empty()) {
            pkg_result.package_fail_output.push_back(std::string(trimmed_output));
          }
        }
      }
    }
    // run, pause, cont, etc.: nothing to do
  }

  // Build summary
  const size_t total_packages = packages.size();
  size_t total_pass = 0;
  size_t total_fail = 0;
  size_t total_skip = 0;
  size_t total_build_fail = 0;
  for (const auto& [name, p] : packages) {
    total_pass += p.pass;
    total_fail += p.fail;
    total_skip += p.skip;
    if (p.build_failed) total_build_fail += 1;
  }
  // Only count package-level fails for packages with no individual test or build failures.
  // go test -json emits a trailing package-level {"action":"fail"} after any test failure
  // too, but that event is just a cascade — the individual test failures are already counted.
  size_t total_pkg_fail = 0;
  for (const auto& [name, p] : packages) {
    if (p.package_failed && p.fail == 0 && !p.build_failed) total_pkg_fail += 1;
  }

  const bool has_failures = total_fail > 0 || total_build_fail > 0 || total_pkg_fail > 0;

  if (!has_failures && total_pass == 0) {
    return std::string("Go test: No tests found");
  }

  size_t total_fuzz = 0;
  for (const auto& [name, p] : packages) {
    if (p.fuzz_summary.has_value()) total_fuzz += 1;
  }
  if (!has_failures && total_fuzz > 0) {
    return format_fuzz_summary(packages, total_pass, total_fuzz);
  }

  if (!has_failures) {
    return fmt::format("Go test: {} passed in {} packages", total_pass, total_packages);
  }

  std::string result;
  result.append(fmt::format("Go test: {} passed, {} failed", total_pass,
                            total_fail + total_build_fail + total_pkg_fail));
  if (total_skip > 0) {
    result.append(fmt::format(", {} skipped", total_skip));
  }
  result.append(fmt::format(" in {} packages\n", total_packages));

  // Show package-level failures first (timeouts, signals, panics).
  // Skip packages that already have individual test-level failures — those are displayed
  // in the per-package section below and the package-level event is just a cascade.
  for (const auto& [package, pkg_result] : packages) {
    if (!pkg_result.package_failed || pkg_result.fail > 0 || pkg_result.build_failed) {
      continue;
    }

    result.append(fmt::format("\n{} [FAIL]\n", detail::compact_package_name(package)));

    for (const std::string& line : pkg_result.package_fail_output) {
      const std::string_view trimmed = rtk::str::trim(line);
      if (!trimmed.empty()) {
        result.append(fmt::format("  {}\n", truncate(trimmed, 120)));
      }
    }
  }

  // Show build failures
  for (const auto& [package, pkg_result] : packages) {
    if (!pkg_result.build_failed) {
      continue;
    }

    result.append(fmt::format("\n{} [build failed]\n", detail::compact_package_name(package)));

    for (const std::string& line : pkg_result.build_errors) {
      const std::string_view trimmed = rtk::str::trim(line);
      // Skip the "# package" header line
      if (!rtk::str::starts_with(trimmed, '#') && !trimmed.empty()) {
        result.append(fmt::format("  {}\n", truncate(trimmed, 120)));
      }
    }
  }

  // Show failed tests grouped by package
  for (const auto& [package, pkg_result] : packages) {
    if (pkg_result.fail == 0) {
      continue;
    }

    result.append(fmt::format("\n{} ({} passed, {} failed)\n", detail::compact_package_name(package),
                              pkg_result.pass, pkg_result.fail));

    for (const auto& [test, outputs] : pkg_result.failed_tests) {
      result.append(fmt::format("  [FAIL] {}\n", test));

      for (const std::string& line : select_go_test_failure_lines(outputs)) {
        result.append(fmt::format("     {}\n", truncate(line, 100)));
      }
    }
  }

  return std::string(rtk::str::trim(result));
}

std::string filter_go_build(std::string_view output) {
  return detail::filter_go_build_with_exit(output, 0);
}

}  // namespace rtk::cmds::go::go_cmd
