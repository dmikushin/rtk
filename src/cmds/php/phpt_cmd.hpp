// Filters `php run-tests.php` output to a compact summary with failure diffs.
//
// php-src and PHP extensions use `run-tests.php` to drive their .phpt test suite.
// A full run prints one `TEST N/M [path]STATUS description [path]` line per test
// and, for each failure, a `========DIFF========` block showing expected vs actual
// output. On a 5000-test run this is ~1.3 MB of output dominated by PASS chatter.
//
// This filter keeps the environment header, the aggregate counts, and a bounded
// number of failure diffs; it drops the per-test PASS/SKIP lines entirely.
#pragma once

#include "compat/result.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::php::phpt_cmd {

constexpr size_t MAX_FAILURES_SHOWN = 20;
constexpr size_t MAX_DIFF_LINES_PER_FAILURE = 6;

/// `#[derive(Debug, Clone, Copy, PartialEq, Eq)]`.
enum class Status {
  Pass,
  Fail,
  Skip,
  Bork,
  Warn,
  Leak,
  Xfail,
  Xleak,
};

/// `#[derive(Default, Debug, Clone)]`.
struct Counts {
  size_t pass = 0;
  size_t fail = 0;
  size_t skip = 0;
  size_t bork = 0;
  size_t warn = 0;
  size_t leak = 0;
  size_t xfail = 0;
  size_t xleak = 0;

  void inc(Status s);

  size_t total() const;

  // XFAIL/XLEAK are expected results, not failures — mirrors run-tests.php,
  // which reports them under "Expected fail"/"Expected leak", not "Tests failed".
  size_t broken_total() const;
};

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// `pub(crate)` in Rust: only this file's tests call it today.
std::string filter_phpt_output(std::string_view raw);

/// The file's own tests reach these through `use super::*`.
namespace detail {

// test-visible: private in Rust
/// run-tests.php prints the DIFF block only when the caller passes --show-diff or
/// --show-all (or selects a single test). Every other --show-* switch (--show-slow,
/// --show-mem, --show-out, …) leaves failures diff-less, so they must not suppress
/// the --show-diff we inject.
bool args_already_show_diff(const std::vector<std::string>& args);

// test-visible: private in Rust
/// `#[derive(Default, Debug)] struct EnvInfo`.
struct EnvInfo {
  std::string version;
  std::string sapi;
  std::string os;
};

// test-visible: private in Rust
/// `#[derive(Debug)] struct Failure`.
struct Failure {
  std::string path;
  std::string description;
  // Capped at MAX_DIFF_LINES_PER_FAILURE; `diff_total` keeps the full count
  // so the "+N more diff lines" overflow note stays accurate.
  std::vector<std::string> diff;
  size_t diff_total = 0;
};

// test-visible: private in Rust
/// `#[derive(Default, Debug)] struct Parsed`.
struct Parsed {
  EnvInfo env;
  Counts scanned_counts;
  std::optional<Counts> summary_counts;
  std::optional<size_t> total_tests;
  std::optional<double> time_seconds;
  std::vector<Failure> failures;

  bool looks_like_run_tests() const;
};

// test-visible: private in Rust
Parsed parse(std::string_view stripped);

// test-visible: private in Rust
std::string after_colon(std::string_view s);

// test-visible: private in Rust
std::string build_summary(const Parsed& p);

}  // namespace detail

}  // namespace rtk::cmds::php::phpt_cmd
