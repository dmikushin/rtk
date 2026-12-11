// Reads MSBuild binary log files and extracts errors and test results.
//
// Mapping notes:
//  * `flate2::read::GzDecoder` has no compat header: the .cpp inflates the
//    gzip stream with zlib's `inflateInit2(15 + 16)`, the same call
//    `core/retriever.cpp` makes, so no new dependency enters the tree.
//  * `std::collections::HashSet<(String, String, u32, u32, String)>` is a
//    `std::unordered_set` of a key struct with a defaulted `operator==`;
//    the sets only answer `insert`'s bool, never iterate, so no order can
//    reach the output.
//  * `struct BinReader` keeps its `Cursor<&[u8]>` as a `std::string_view` plus
//    a position: `Cursor`'s `set_position` past the end is the one thing the
//    Rust code relies on, and `read_exact` already bounds-checks before it.
//  * `write_7bit_i32`'s `i32` and the record-kind constants are private in
//    Rust but the test module builds raw records with them, so they sit in
//    `namespace detail`.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rtk::cmds::dotnet::binlog {

struct BinlogIssue {
  std::string code;
  std::string file;
  uint32_t line = 0;
  uint32_t column = 0;
  std::string message;

  bool operator==(const BinlogIssue&) const = default;
};

struct BuildSummary {
  bool succeeded = false;
  size_t project_count = 0;
  std::vector<BinlogIssue> errors;
  std::vector<BinlogIssue> warnings;
  std::optional<std::string> duration_text;
};

struct FailedTest {
  std::string name;
  std::vector<std::string> details;

  bool operator==(const FailedTest&) const = default;
};

struct TestSummary {
  size_t passed = 0;
  size_t failed = 0;
  size_t skipped = 0;
  size_t total = 0;
  size_t project_count = 0;
  std::vector<FailedTest> failed_tests;
  std::optional<std::string> duration_text;
};

struct RestoreSummary {
  size_t restored_projects = 0;
  size_t warnings = 0;
  size_t errors = 0;
  std::optional<std::string> duration_text;
};

rtk::Result<BuildSummary> parse_build(const rtk::Path& binlog_path);

rtk::Result<TestSummary> parse_test(const rtk::Path& binlog_path);

rtk::Result<RestoreSummary> parse_restore(const rtk::Path& binlog_path);

std::string scrub_sensitive_env_vars(std::string_view input);

BuildSummary parse_build_from_text(std::string_view text);

TestSummary parse_test_from_text(std::string_view text);

RestoreSummary parse_restore_from_text(std::string_view text);

std::pair<std::vector<BinlogIssue>, std::vector<BinlogIssue>> parse_restore_issues_from_text(
    std::string_view text);

/// `(code, file, line, column, message)`, the key both de-duplicating scans insert into.
///
/// Private in Rust (an inline tuple type); the two functions below are the only users, so
/// this alias exists only to keep their signatures readable.
namespace detail {

// test-visible: private in Rust
inline constexpr int32_t RECORD_END_OF_FILE = 0;
// test-visible: private in Rust
inline constexpr int32_t RECORD_BUILD_STARTED = 1;
// test-visible: private in Rust
inline constexpr int32_t RECORD_BUILD_FINISHED = 2;
// test-visible: private in Rust
inline constexpr int32_t RECORD_PROJECT_STARTED = 3;
// test-visible: private in Rust
inline constexpr int32_t RECORD_PROJECT_FINISHED = 4;
// test-visible: private in Rust
inline constexpr int32_t RECORD_ERROR = 9;
// test-visible: private in Rust
inline constexpr int32_t RECORD_WARNING = 10;
// test-visible: private in Rust
inline constexpr int32_t RECORD_MESSAGE = 11;
// test-visible: private in Rust
inline constexpr int32_t RECORD_CRITICAL_BUILD_MESSAGE = 13;
// test-visible: private in Rust
inline constexpr int32_t RECORD_PROJECT_IMPORT_ARCHIVE = 17;
// test-visible: private in Rust
inline constexpr int32_t RECORD_NAME_VALUE_LIST = 23;
// test-visible: private in Rust
inline constexpr int32_t RECORD_STRING = 24;

// test-visible: private in Rust
inline constexpr int32_t FLAG_BUILD_EVENT_CONTEXT = 1 << 0;
// test-visible: private in Rust
inline constexpr int32_t FLAG_MESSAGE = 1 << 2;
// test-visible: private in Rust
inline constexpr int32_t FLAG_TIMESTAMP = 1 << 5;
// test-visible: private in Rust
inline constexpr int32_t FLAG_ARGUMENTS = 1 << 14;
// test-visible: private in Rust
inline constexpr int32_t FLAG_IMPORTANCE = 1 << 15;
// test-visible: private in Rust
inline constexpr int32_t FLAG_EXTENDED = 1 << 16;

// test-visible: private in Rust
inline constexpr int32_t STRING_RECORD_START_INDEX = 10;

// test-visible: private in Rust
std::vector<BinlogIssue> select_best_issues(std::vector<BinlogIssue> primary,
                                            std::vector<BinlogIssue> fallback);

// test-visible: private in Rust
size_t issues_quality_score(const std::vector<BinlogIssue>& issues);

// test-visible: private in Rust
size_t issue_quality_score(const BinlogIssue& issue);

// test-visible: private in Rust
bool is_contextual_issue(const BinlogIssue& issue);

// test-visible: private in Rust
bool is_suspicious_issue(const BinlogIssue& issue);

// test-visible: private in Rust
std::vector<BinlogIssue> extract_binary_like_issues(std::string_view text);

// test-visible: private in Rust
bool is_likely_diagnostic_code(std::string_view code);

}  // namespace detail

}  // namespace rtk::cmds::dotnet::binlog
