//! Filters pytest output to show only failures and the summary line.
#pragma once

#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::python::pytest_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// `pub(crate) fn filter_pytest_output` — reached by `pipe_cmd` as well as this module.
std::string filter_pytest_output(std::string_view output);

namespace detail {

// test-visible: private in Rust
inline constexpr size_t MAX_XFAIL = rtk::core::truncate::CAP_WARNINGS;
// test-visible: private in Rust
inline constexpr size_t MAX_PYTEST_FAILURES = rtk::core::truncate::CAP_WARNINGS;
// test-visible: private in Rust
/// `static PYTEST_SUMMARY_RE: LazyLock<Regex>` — a function-local static behind accessor,
/// as `compat/regex.hpp` prescribes.
const rtk::Regex& PYTEST_SUMMARY_RE();

/// `#[derive(Debug, PartialEq)] enum ParseState` — a fieldless enum, so an `enum class`.
enum class ParseState {
  Header,
  TestProgress,
  Failures,
  Summary,
};

/// The pytest flags that take a value, so a value is never read as flags of its own
/// (`-rfEq` asks for the report characters `fEq`; it does not ask for quiet output).
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Flag PYTEST_VALUE_FLAGS[] = {
    rtk::core::arg_tokenizer::Flag::short_("c").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::short_("k").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::short_("m").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::short_("o").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::short_("p").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::short_("r").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::long_("tb").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::short_("W").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
};
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::FlagTable PYTEST_VALUE_FLAG_TABLES[] = {
    PYTEST_VALUE_FLAGS};
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Grammar PYTEST_GRAMMAR =
    rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix,
                                            PYTEST_VALUE_FLAG_TABLES);

// test-visible: private in Rust
std::vector<std::string_view> injected_args(const std::vector<std::string>& args);

// test-visible: private in Rust
inline constexpr std::string_view PYTEST_NO_TESTS = "Pytest: No tests collected";
// test-visible: private in Rust
inline constexpr int32_t PYTEST_EXIT_NO_TESTS = 5;

/// `#[derive(Default)] struct PytestCounts`.
// test-visible: private in Rust
struct PytestCounts {
  size_t passed = 0;
  size_t failed = 0;
  size_t skipped = 0;
  size_t xfailed = 0;
  size_t xpassed = 0;
  size_t errors = 0;
  std::optional<std::string> duration;

  bool operator==(const PytestCounts&) const = default;
};

// test-visible: private in Rust
PytestCounts parse_summary_line(std::string_view summary);

// test-visible: private in Rust
std::optional<std::string> parse_duration(std::string_view summary);

}  // namespace detail

}  // namespace rtk::cmds::python::pytest_cmd
