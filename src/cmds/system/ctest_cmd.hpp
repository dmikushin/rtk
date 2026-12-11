// Compact CTest output while preserving failing-test details.
#pragma once

#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace rtk::cmds::system::ctest_cmd {

inline constexpr size_t MAX_SLOWEST = 3;
inline constexpr size_t MAX_FAILURE_LINES = rtk::core::truncate::CAP_WARNINGS;
inline constexpr size_t MAX_FAILURE_HEAD_LINES = 2;
inline constexpr size_t MAX_FAILED_LIST_LINES = rtk::core::truncate::CAP_LIST;
inline constexpr size_t MAX_DETECT_PREAMBLE_LINES = 4;
// Failure entries carry a header plus up to `MAX_FAILURE_LINES` detail lines each,
// so this list deviates below `CAP_LIST`; the single-line skipped and raw-trailer
// lists keep the full cap.
inline constexpr size_t MAX_FAILED_BLOCK_ENTRIES =
    rtk::core::truncate::reduced(rtk::core::truncate::CAP_LIST, 5);

// x/sync stats: the Rust `HashSet<usize>` over line indices. Rust's iteration
// order never reaches output — every use is a `contains`, a `rposition` over
// `lines`, or an `extend` that also keeps `lines`'s order — so an
// `std::unordered_set` keeps the same behaviour.
using LineSet = std::unordered_set<size_t>;

/// `#[derive(Debug, Clone)]`
struct TestCase {
  uint32_t number = 0;
  std::string name;
  std::string status;
  std::optional<std::string> reason;
  double duration = 0.0;
  size_t line_index = 0;
  std::optional<uint32_t> counter_total;
};

/// `#[derive(Debug)]`
struct ParsedTests {
  std::vector<TestCase> tests;
  std::vector<size_t> result_lines;
  std::optional<uint32_t> run_total;
};

/// `#[derive(Debug, Clone, Copy)]`
struct CtestSummary {
  size_t failed = 0;
  size_t total = 0;
};

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

bool should_passthrough(const std::vector<std::string>& args);

/// The `failed:` section as shown, the untruncated text behind it, and whether
/// anything was hidden (so one section-level tee is owed).
struct FailedSection {
  std::string rendered;
  std::string full;
  bool truncated = false;
};

/// Rust's `impl TestCase`: methods become free functions here, so that
/// `TestCase` stays an aggregate with Rust's default member initialisers.
bool is_passed(const TestCase& self);
bool is_disabled(const TestCase& self);
bool is_skipped(const TestCase& self);
bool is_failure(const TestCase& self);

std::string filter_ctest_output(std::string_view output);

bool looks_like_ctest_output(std::string_view output);

namespace detail {

// test-visible: private in Rust
bool dashboard_action_changes_output(const std::vector<std::string>& args);
// test-visible: private in Rust
std::vector<std::string> build_logical_lines(std::string_view output);
// test-visible: private in Rust
std::string format_no_tests(const std::vector<std::string>& rest);
// test-visible: private in Rust
bool is_no_tests_line(std::string_view line);
// test-visible: private in Rust
ParsedTests parse_tests(const std::vector<std::string>& lines);
// test-visible: private in Rust
std::optional<TestCase> parse_test_line(std::string_view line, size_t line_index);
// test-visible: private in Rust
std::pair<std::string, std::optional<std::string>> split_status_reason(std::string_view raw);
// test-visible: private in Rust
std::optional<CtestSummary> find_run_summary(const std::vector<std::string>& lines,
                                             const std::vector<TestCase>& tests,
                                             const LineSet& framing_lines,
                                             std::optional<uint32_t> run_total);
// test-visible: private in Rust
std::optional<CtestSummary> parse_summary(std::string_view line);
// test-visible: private in Rust
std::optional<double> parse_total_time(std::string_view line);
// test-visible: private in Rust
LineSet collect_framing_line_indices(const std::vector<std::string>& lines,
                                     const std::vector<TestCase>& tests,
                                     const std::vector<size_t>& result_lines);
// test-visible: private in Rust
std::string format_success(const std::vector<TestCase>& tests, std::optional<CtestSummary> summary,
                           std::optional<double> total_time);
// test-visible: private in Rust
std::string format_failure(const std::vector<std::string>& lines,
                           const std::vector<TestCase>& tests, const LineSet& framing_lines,
                           std::optional<CtestSummary> summary, std::optional<double> total_time);
// test-visible: private in Rust
void append_skipped_list(std::string& out, const std::vector<TestCase>& tests);
// test-visible: private in Rust
std::string format_meta(std::optional<double> total_time);
// test-visible: private in Rust
std::string format_seconds(double seconds);
// test-visible: private in Rust
std::vector<const TestCase*> slowest_tests(const std::vector<TestCase>& tests);
// test-visible: private in Rust
std::string format_failed_section(const std::vector<std::string>& lines,
                                  const std::vector<const TestCase*>& failed_tests,
                                  const LineSet& framing_lines);
// test-visible: private in Rust
FailedSection build_failed_section(const std::vector<std::string>& lines,
                                   const std::vector<const TestCase*>& failed_tests,
                                   const LineSet& framing_lines);
// test-visible: private in Rust
std::string format_failed_entry(const TestCase& test, const std::vector<std::string>& details);
// test-visible: private in Rust
std::vector<std::string> render_failure_block(const std::vector<std::string>& block);
// test-visible: private in Rust
std::vector<std::string> collect_failure_block(const std::vector<std::string>& lines,
                                               const TestCase& test, const LineSet& framing_lines);
// test-visible: private in Rust
std::optional<size_t> failed_trailer_start(const std::vector<std::string>& lines,
                                           const LineSet& framing_lines);
// test-visible: private in Rust
std::vector<std::string> collect_unparsed_failed_entries(
    const std::vector<std::string>& lines, const LineSet& framing_lines,
    const std::vector<const TestCase*>& parsed_failed_tests);
// test-visible: private in Rust
std::string format_unparsed_failed_section(const std::vector<std::string>& entries);
// test-visible: private in Rust
std::vector<std::string> collect_failed_trailer(const std::vector<std::string>& lines,
                                                const LineSet& framing_lines);
// test-visible: private in Rust
void trim_blank_edges(std::vector<std::string>& lines);

}  // namespace detail

}  // namespace rtk::cmds::system::ctest_cmd
