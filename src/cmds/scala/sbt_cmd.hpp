// Filters SBT (Scala) test, compile and run output.
//
// Mapping notes:
//  * `static TEST_SUMMARY_RE: LazyLock<Regex>` and its five siblings are the `const rtk::Regex&`
//    functions of `namespace detail` below: a static reached through a function-local static,
//    and in `detail` because the file's own test module reaches them through `use super::*`.
//  * `fn filter_sbt_test`/`filter_sbt_compile`/`filter_sbt_run` are private in Rust, but they
//    are the `filter: fn(&str) -> String` values handed to `run_task`, which is a plain
//    function pointer, and the test module calls them directly — so they are in `detail` too.
//  * `is_integration_test_cmd`, `is_test_task`, `is_scoped_task`, `run_task` and `FailureBlock`
//    are private and no test names them, so they stay in the `.cpp`'s anonymous namespace.
//  * `run`, `run_test`, `run_compile`, `run_run` and `run_other` are `pub` and are called from
//    lib.rs.
#pragma once

#include "compat/regex.hpp"
#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::scala::sbt_cmd {

rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_compile(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_run(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_other(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// Matches the ScalaTest summary line:
/// Tests: succeeded N, failed N, canceled N, ignored N, pending N
const rtk::Regex& TEST_SUMMARY_RE();

// test-visible: private in Rust
/// Matches the munit summary line (also used by discipline-munit / ZIO Test):
/// `[info] Passed: Total N, Failed N, Errors N, Passed N`
/// `[info] Failed: Total N, Failed N, Errors N, Passed N`
const rtk::Regex& MUNIT_SUMMARY_RE();

// test-visible: private in Rust
/// Matches suite count line:
/// Suites: completed N, aborted N
const rtk::Regex& SUITE_SUMMARY_RE();

// test-visible: private in Rust
/// Matches the "Run completed in" timing line
const rtk::Regex& RUN_TIME_RE();

// test-visible: private in Rust
/// Matches `[info] Compiling N Scala source(s)`
const rtk::Regex& COMPILE_COUNT_RE();

// test-visible: private in Rust
/// Matches `[success] Total time: Ns`
const rtk::Regex& SUCCESS_TIME_RE();

// test-visible: private in Rust
/// Matches `[error]` lines
const rtk::Regex& ERROR_RE();

// test-visible: private in Rust
/// Lines that are SBT noise (loading, resolving, downloading, etc.)
const rtk::Regex& NOISE_RE();

// test-visible: private in Rust
/// Integration test subcommand patterns (sbt configuration/task notation).
/// These produce ScalaTest output and should use the same filtering as `sbt test`.
bool is_integration_test_cmd(std::string_view subcommand);

// test-visible: private in Rust
bool is_test_task(std::string_view subcommand);

// test-visible: private in Rust
/// Filter SBT test output (ScalaTest format).
///
/// On success: compact single-line summary.
/// On failure: show each failed test with its detail lines (works for native
/// ScalaTest assertion failures, Mockito Scala verification failures, and
/// ScalaMock expectation failures — all of which emit details as `[info]` lines).
std::string filter_sbt_test(std::string_view output);

// test-visible: private in Rust
/// Filter SBT compile output.
///
/// On success: compact summary with source count and time.
/// On failure: show all `[error]` lines.
std::string filter_sbt_compile(std::string_view output);

// test-visible: private in Rust
/// Filter SBT run output — light filtering.
///
/// Strips SBT preamble noise, keeps actual program output.
std::string filter_sbt_run(std::string_view output);

}  // namespace detail

}  // namespace rtk::cmds::scala::sbt_cmd
