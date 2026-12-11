// Filters Playwright E2E test output to show only failures.
//
// Mapping notes:
//  * The `#[derive(Debug, Deserialize)]` structs declare
//    `static rtk::Result<T> from_json(const json::Value&)` per compat/json.hpp.
//    They are private in Rust; they are here because the parser is written
//    against them. `PlaywrightSuite` holds `std::vector<PlaywrightSuite>`
//    (a recursive type), which needs only the incomplete type at member
//    declaration — the same forward declaration parser/types.hpp uses.
//  * `impl OutputParser for PlaywrightParser` is the concept plus the static
//    `parse` (parser/mod.hpp).
//  * Private helpers the test module calls live in `namespace detail`.
#pragma once

#include "compat/json.hpp"
#include "compat/result.hpp"
#include "parser/mod.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::playwright_cmd {

// `PlaywrightJsonOutput` holds `PlaywrightStats` by value while Rust declares the
// latter after it; C++ needs the layout, so Stats comes first and only the
// vector element (`PlaywrightSuite`) is forward-declared, as parser/types.hpp
// does for `TestFailure`.
struct PlaywrightSuite;

struct PlaywrightStats {
  size_t expected = 0;
  size_t unexpected = 0;
  size_t skipped = 0;
  /// Duration in milliseconds (float in real Playwright output)
  double duration = 0.0;

  static rtk::Result<PlaywrightStats> from_json(const json::Value& v);
};

/// Matches real Playwright JSON reporter output (suites → specs → tests → results)
struct PlaywrightJsonOutput {
  PlaywrightStats stats;
  std::vector<PlaywrightSuite> suites;

  static rtk::Result<PlaywrightJsonOutput> from_json(const json::Value& v);
};

/// File-level or describe-level suite
struct PlaywrightSuite {
  std::string title;
  std::optional<std::string> file;
  /// Individual test specs (test functions)
  std::vector<struct PlaywrightSpec> specs;
  /// Nested describe blocks
  std::vector<PlaywrightSuite> suites;

  static rtk::Result<PlaywrightSuite> from_json(const json::Value& v);
};

/// A single test function (may run in multiple browsers/projects)
struct PlaywrightSpec {
  std::string title;
  /// Overall pass/fail status across all projects
  bool ok = false;
  /// Per-project/browser executions
  std::vector<struct PlaywrightExecution> tests;

  static rtk::Result<PlaywrightSpec> from_json(const json::Value& v);
};

/// A test execution in a specific browser/project
struct PlaywrightExecution {
  /// "expected", "unexpected", "skipped", "flaky"
  std::string status;
  std::vector<struct PlaywrightAttempt> results;

  static rtk::Result<PlaywrightExecution> from_json(const json::Value& v);
};

/// A single attempt/result for a test execution
struct PlaywrightAttempt {
  /// "passed", "failed", "timedOut", "interrupted"
  std::string status;
  /// Error details (array in Playwright >= v1.30)
  std::vector<struct PlaywrightError> errors;

  static rtk::Result<PlaywrightAttempt> from_json(const json::Value& v);
};

struct PlaywrightError {
  std::string message;

  static rtk::Result<PlaywrightError> from_json(const json::Value& v);
};

/// Parser for Playwright JSON output
struct PlaywrightParser {
  using Output = parser::types::TestResult;
  static parser::ParseResult<Output> parse(std::string_view input);
};

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
void collect_test_results(const std::vector<PlaywrightSuite>& suites, size_t& total,
                          std::vector<parser::types::TestFailure>& failures);

// test-visible: private in Rust
std::optional<parser::types::TestResult> extract_playwright_regex(std::string_view output);

// test-visible: private in Rust
std::vector<parser::types::TestFailure> extract_failures_regex(std::string_view output);

}  // namespace detail

}  // namespace rtk::cmds::js::playwright_cmd
