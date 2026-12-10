// Port of src/cmds/ruby/rake_cmd.rs.
#include "cmds/ruby/rake_cmd.hpp"

#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"
#include "text/lib.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rtk::cmds::ruby::rake_cmd {

namespace {

constexpr size_t MAX_RAKE_FAILURES = rtk::core::truncate::CAP_WARNINGS;

}  // namespace

namespace detail {

/// Decide whether to use `rake test` or `rails test` based on args.
///
/// `rake test` only supports a single file via `TEST=path` and ignores positional
/// file args. When any positional test file paths are detected, we switch to
/// `rails test` which handles single files, multiple files, and line-number
/// syntax (`file.rb:15`) natively.
std::pair<std::string_view, std::vector<std::string>> select_runner(
    const std::vector<std::string>& args) {
  const bool has_test_subcommand = !args.empty() && args.front() == "test";
  if (!has_test_subcommand) {
    return {"rake", args};
  }

  std::vector<const std::string*> after_test;
  for (size_t i = 1; i < args.size(); ++i) after_test.push_back(&args[i]);

  std::vector<const std::string*> positional_files;
  for (const std::string* a : after_test) {
    if (!rtk::str::contains(*a, '=') && !rtk::str::starts_with(*a, '-') &&
        looks_like_test_path(*a)) {
      positional_files.push_back(a);
    }
  }

  const bool needs_rails = !positional_files.empty();

  if (needs_rails) {
    return {"rails", args};
  } else {
    return {"rake", args};
  }
}

bool looks_like_test_path(std::string_view arg) {
  std::vector<std::string_view> parts = rtk::str::split(arg, ':');
  std::string_view path = parts.empty() ? arg : parts.front();
  return rtk::str::ends_with(path, ".rb") || rtk::str::starts_with(path, "test/") ||
         rtk::str::starts_with(path, "spec/") || rtk::str::contains(path, "_test.rb") ||
         rtk::str::contains(path, "_spec.rb");
}

namespace {

/// `fn is_failure_header` / `fn build_minitest_summary`: private, defined after
/// their caller in Rust's order, so forward declared here (inside `detail`, where
/// their definitions live).
bool is_failure_header(std::string_view line);
std::string build_minitest_summary(std::string_view summary,
                                   const std::vector<std::string>& failures);

}  // namespace

}  // namespace detail

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  std::pair<std::string_view, std::vector<std::string>> selected = detail::select_runner(args);
  const std::string_view tool = selected.first;
  const std::vector<std::string>& effective_args = selected.second;
  rtk::Command cmd = rtk::core::utils::ruby_exec(tool);
  for (const auto& arg : effective_args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: {} {}", cmd.get_program(), rtk::str::join(effective_args, " "));
  }

  const std::string args_display = rtk::core::shell::display_args(args);
  return rtk::core::runner::run_filtered(std::move(cmd), "rake", args_display,
                                         detail::filter_minitest_output,
                                         rtk::core::runner::RunOptions::with_tee("rake"));
}

namespace detail {

namespace {

enum class ParseState {
  Header,
  Running,
  Failures,
  Summary,  // `#[allow(dead_code)]` in Rust
};

}  // namespace

/// Parse Minitest output using a state machine.
///
/// Minitest produces output like:
/// ```text
/// Run options: --seed 12345
///
/// # Running:
///
/// ..F..E..
///
/// Finished in 0.123456s, 64.8 runs/s
///
///   1) Failure:
/// TestSomething#test_that_fails [/path/to/test.rb:15]:
/// Expected: true
///   Actual: false
///
/// 8 runs, 7 assertions, 1 failures, 1 errors, 0 skips
/// ```
std::string filter_minitest_output(std::string_view output) {
  const std::string clean = rtk::core::utils::strip_ansi(output);
  ParseState state = ParseState::Header;
  std::vector<std::string> failures;
  std::vector<std::string> current_failure;
  std::string summary_line;

  for (std::string_view line : rtk::str::lines(clean)) {
    std::string_view trimmed = rtk::str::trim(line);

    // Detect summary line anywhere (it's always last meaningful line)
    // Handles both "N runs, N assertions, ..." and "N tests, N assertions, ..."
    if ((rtk::str::contains(trimmed, " runs,") || rtk::str::contains(trimmed, " tests,")) &&
        rtk::str::contains(trimmed, " assertions,")) {
      summary_line = std::string(trimmed);
      continue;
    }

    // State transitions — handle both standard Minitest and minitest-reporters
    if (trimmed == "# Running:" || rtk::str::starts_with(trimmed, "Started with run options")) {
      state = ParseState::Running;
      continue;
    }

    if (rtk::str::starts_with(trimmed, "Finished in ")) {
      state = ParseState::Failures;
      continue;
    }

    switch (state) {
      case ParseState::Header:
      case ParseState::Running:
        // Skip seed line, blank lines, progress dots
        continue;
      case ParseState::Failures:
        if (is_failure_header(trimmed)) {
          if (!current_failure.empty()) {
            failures.push_back(rtk::str::join(current_failure, "\n"));
            current_failure.clear();
          }
          current_failure.push_back(std::string(trimmed));
        } else if (trimmed.empty() && !current_failure.empty()) {
          failures.push_back(rtk::str::join(current_failure, "\n"));
          current_failure.clear();
        } else if (!trimmed.empty()) {
          current_failure.push_back(std::string(line));
        }
        break;
      case ParseState::Summary:
        break;
    }
  }

  // Save last failure if any
  if (!current_failure.empty()) {
    failures.push_back(rtk::str::join(current_failure, "\n"));
  }

  return build_minitest_summary(summary_line, failures);
}

namespace {

bool is_failure_header(std::string_view line) {
  static const rtk::Regex RE_FAILURE(R"(^\d+\)\s+(Failure|Error):$)");

  return RE_FAILURE.is_match(line);
}

std::string build_minitest_summary(std::string_view summary,
                                   const std::vector<std::string>& failures) {
  size_t runs, assertions, fail_count, error_count, skips;
  std::tie(runs, assertions, fail_count, error_count, skips) = parse_minitest_summary(summary);

  if (runs == 0 && summary.empty()) {
    return "rake test: no tests ran";
  }

  if (fail_count == 0 && error_count == 0) {
    std::string msg = fmt::format("ok rake test: {} runs, 0 failures", runs);
    if (skips > 0) {
      msg += fmt::format(", {} skips", skips);
    }
    return msg;
  }

  std::string result;
  result += fmt::format("rake test: {} runs, {} failures, {} errors", runs, fail_count,
                        error_count);
  if (skips > 0) {
    result += fmt::format(", {} skips", skips);
  }
  result.push_back('\n');

  if (failures.empty()) {
    return std::string(rtk::str::trim(result));
  }

  result.push_back('\n');

  for (size_t i = 0; i < failures.size() && i < MAX_RAKE_FAILURES; ++i) {
    std::vector<std::string_view> lines = rtk::str::lines(failures[i]);
    // First line is like "  1) Failure:" or "  1) Error:"
    if (!lines.empty()) {
      result += fmt::format("{}. {}\n", i + 1, rtk::str::trim(lines.front()));
    }
    // Remaining lines contain test name, file:line, assertion message
    for (size_t j = 1; j < lines.size() && j <= 4; ++j) {
      std::string_view trimmed = rtk::str::trim(lines[j]);
      if (!trimmed.empty()) {
        result += fmt::format("   {}\n", rtk::core::utils::truncate(trimmed, 120));
      }
    }
    if (i < std::min(failures.size(), MAX_RAKE_FAILURES) - 1) {
      result.push_back('\n');
    }
  }

  if (failures.size() > MAX_RAKE_FAILURES) {
    result += fmt::format("\n... +{} more failures\n", failures.size() - MAX_RAKE_FAILURES);
  }

  return std::string(rtk::str::trim(result));
}

}  // namespace

std::tuple<size_t, size_t, size_t, size_t, size_t> parse_minitest_summary(std::string_view summary) {
  size_t runs = 0;
  size_t assertions = 0;
  size_t failures = 0;
  size_t errors = 0;
  size_t skips = 0;

  for (std::string_view part_raw : rtk::str::split(summary, ',')) {
    std::string_view part = rtk::str::trim(part_raw);
    std::vector<std::string_view> words = rtk::str::split_whitespace(part);
    if (words.size() >= 2) {
      if (std::optional<size_t> n = rtk::str::parse<size_t>(words[0])) {
        std::string_view kind = rtk::str::trim_end_matches(words[1], ',');
        if (kind == "runs" || kind == "run" || kind == "tests" || kind == "test") {
          runs = *n;
        } else if (kind == "assertions" || kind == "assertion") {
          assertions = *n;
        } else if (kind == "failures" || kind == "failure") {
          failures = *n;
        } else if (kind == "errors" || kind == "error") {
          errors = *n;
        } else if (kind == "skips" || kind == "skip") {
          skips = *n;
        }
      }
    }
  }

  return {runs, assertions, failures, errors, skips};
}

}  // namespace detail

}  // namespace rtk::cmds::ruby::rake_cmd
