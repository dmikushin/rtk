// PHPUnit output filter.
//
// Parses PHPUnit's plain-text runner output and emits a compact summary:
// aggregate counts from the `Tests: X, Assertions: Y, Failures: Z.` line
// plus a bounded list of failures with their first two detail lines.
// Dot-progress lines and headers are stripped entirely.
#pragma once

#include "compat/result.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::php::phpunit_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// `pub(crate)` in Rust: `pipe_cmd` calls it directly.
std::string filter_phpunit_output(std::string_view output);

namespace detail {

// test-visible: private in Rust
bool is_numbered_failure_heading(std::string_view line);

// test-visible: private in Rust
/// `#[derive(Default)] struct Counts`.
struct Counts {
  size_t tests = 0;
  size_t assertions = 0;
  size_t failures = 0;
  size_t errors = 0;
  size_t skipped = 0;
};

// test-visible: private in Rust
Counts parse_counts(std::string_view output);

}  // namespace detail

}  // namespace rtk::cmds::php::phpunit_cmd
