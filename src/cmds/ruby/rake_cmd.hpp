// Minitest output filter for `rake test` and `rails test`.
//
// Parses the standard Minitest output format produced by both `rake test` and
// `rails test`, filtering down to failures/errors and the summary line.
// Uses `ruby_exec("rake")` to auto-detect `bundle exec`.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rtk::cmds::ruby::rake_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// Decide whether to use `rake test` or `rails test` based on args.
///
/// `rake test` only supports a single file via `TEST=path` and ignores positional
/// file args. When any positional test file paths are detected, we switch to
/// `rails test` which handles single files, multiple files, and line-number
/// syntax (`file.rb:15`) natively.
///
/// Rust returns `(&'static str, Vec<String>)`; the borrowed name is a
/// `std::string_view` into a string literal, which lives as long.
std::pair<std::string_view, std::vector<std::string>> select_runner(
    const std::vector<std::string>& args);

// test-visible: private in Rust
bool looks_like_test_path(std::string_view arg);

// test-visible: private in Rust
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
std::string filter_minitest_output(std::string_view output);

// test-visible: private in Rust
std::tuple<size_t, size_t, size_t, size_t, size_t> parse_minitest_summary(std::string_view summary);

}  // namespace detail

}  // namespace rtk::cmds::ruby::rake_cmd
