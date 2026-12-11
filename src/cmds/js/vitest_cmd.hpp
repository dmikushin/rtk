// Filters Vitest test output to show only failures.
//
// Mapping notes:
//  * `VitestJsonOutput` / `VitestTestFile` / `VitestTest` are `#[derive(Deserialize)]`
//    structs, so each declares `static rtk::Result<T> from_json(const json::Value&)`
//    (compat/json.hpp). They are private in Rust — declared here only because the
//    parser that reads them is written against them.
//  * `impl OutputParser for VitestParser` is the concept `OutputParser` plus the
//    static `parse` (parser/mod.hpp): `VitestParser { using Output = TestResult;
//    static ParseResult<Output> parse(std::string_view); }`, called as
//    `VitestParser::parse(input)`.
//  * `struct TestInvocation { framework: &'static str, .. }` becomes
//    `std::string framework` — `'static` has no C++ spelling and the value is
//    always a literal.
//  * `render_test_output_with_hints<F, T>` takes its two closures by
//    `std::function`; `F: FnOnce`/`T: FnOnce` are one-shot either way.
//  * Items the test module reaches are declared in `namespace detail`.
#pragma once

#include "compat/json.hpp"
#include "compat/result.hpp"
#include "parser/mod.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::vitest_cmd {

// Rust declares VitestTestFile and VitestTest after the struct holding them;
// `std::vector<T>` may name an incomplete T as a member, so they are
// forward-declared first as parser/types.hpp does.
struct VitestTestFile;
struct VitestTest;

/// Vitest JSON output structures (tool-specific format)
struct VitestJsonOutput {
  std::vector<VitestTestFile> test_results;
  size_t num_total_tests = 0;
  size_t num_passed_tests = 0;
  size_t num_failed_tests = 0;
  size_t num_pending_tests = 0;

  static rtk::Result<VitestJsonOutput> from_json(const json::Value& v);
};

struct VitestTestFile {
  std::string name;
  std::vector<VitestTest> assertion_results;

  static rtk::Result<VitestTestFile> from_json(const json::Value& v);
};

struct VitestTest {
  std::string full_name;
  std::string status;
  std::vector<std::string> failure_messages;

  static rtk::Result<VitestTest> from_json(const json::Value& v);
};

/// Parser for Vitest JSON output
struct VitestParser {
  using Output = parser::types::TestResult;
  static parser::ParseResult<Output> parse(std::string_view input);
};

rtk::Result<int32_t> run_vitest(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_jest(const std::vector<std::string>& args, uint8_t verbose);

/// What `rtk vitest` or `rtk jest` spawns: the tool, the arguments it gets,
/// and whether the user's own reporter output is shown instead of parsed.
struct TestInvocation {
  std::string framework;  // Rust `&'static str`
  std::vector<std::string> args;
  bool passthrough = false;
};

/// The two constructor functions take the args before the hook strips them and
/// are private in Rust; the test module calls them, so they are `detail`.
namespace detail {

// test-visible: private in Rust
TestInvocation vitest_invocation(const std::vector<std::string>& args);

// test-visible: private in Rust
TestInvocation jest_invocation(const std::vector<std::string>& args);

// test-visible: private in Rust
bool should_skip_jest_arg(std::string_view arg);

// test-visible: private in Rust
bool should_skip_vitest_arg(std::string_view arg);

// test-visible: private in Rust
bool has_explicit_vitest_reporter(const std::vector<std::string>& args);

// test-visible: private in Rust
std::vector<parser::types::TestFailure> extract_failures_from_json(const VitestJsonOutput& json);

// test-visible: private in Rust
std::optional<parser::types::TestResult> extract_stats_regex(std::string_view output);

// test-visible: private in Rust
std::vector<parser::types::TestFailure> extract_failures_regex(std::string_view output);

/// `struct FormattedTestOutput` — private in Rust, reached by the test module.
struct FormattedTestOutput {
  std::string text;
  bool truncated = false;
  bool is_parse_failure = false;

  static FormattedTestOutput new_(std::string text);
  static FormattedTestOutput truncated_(std::string text);
  /// Marks this output as originating from a genuine Tier-3 parse failure
  /// (all parsing tiers failed), as opposed to an explicit user-requested
  /// passthrough (e.g. `--reporter=verbose`) which is not a failure.
  FormattedTestOutput parse_failure() &&;
};

// test-visible: private in Rust
FormattedTestOutput format_test_output(std::string_view framework, std::string_view stdout_,
                                       std::string_view combined, bool passthrough_requested,
                                       uint8_t verbose);

// test-visible: private in Rust
FormattedTestOutput format_passthrough_output(std::string_view raw);

// test-visible: private in Rust
FormattedTestOutput format_passthrough_output_with_limit(std::string_view raw, size_t max_chars);

// test-visible: private in Rust
std::string render_test_output(const FormattedTestOutput& filtered, std::string_view raw,
                               std::string_view tee_label, int32_t exit_code);

// test-visible: private in Rust
std::string render_test_output_with_hints(
    const FormattedTestOutput& filtered, std::string_view raw, std::string_view tee_label,
    int32_t exit_code, const std::function<std::optional<std::string>(std::string_view,
                                                                     std::string_view)>& force_hint,
    const std::function<std::optional<std::string>(std::string_view, std::string_view, int32_t)>&
        tee_hint);

// test-visible: private in Rust
rtk::Result<int32_t> run_framework_test(const TestInvocation& invocation, uint8_t verbose);

}  // namespace detail

}  // namespace rtk::cmds::js::vitest_cmd
