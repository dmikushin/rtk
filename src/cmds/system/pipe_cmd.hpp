//! Filters piped stdin through one of the tools' output filters (`rtk pipe`).
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace rtk::cmds::system::pipe_cmd {

/// Rust's `fn(&str) -> String`: the shape of every filter this module dispatches to.
using FilterFn = std::string (*)(std::string_view);

/// `resolve_filter(name: &str) -> Option<fn(&str) -> String>`
std::optional<FilterFn> resolve_filter(std::string_view name);

/// `auto_detect_filter(input: &str) -> fn(&str) -> String`
FilterFn auto_detect_filter(std::string_view input);

/// `run(filter_name: Option<&str>, passthrough: bool)`
rtk::Result<rtk::Unit> run(std::optional<std::string_view> filter_name, bool passthrough);

namespace detail {

// Every wrapper below is private in Rust and reached by this file's test module
// through `use super::*`.

// test-visible: private in Rust
std::string go_test_wrapper(std::string_view input);

// test-visible: private in Rust
std::string git_status_wrapper(std::string_view input);

// test-visible: private in Rust
std::string git_log_wrapper(std::string_view input);

// test-visible: private in Rust
std::string git_diff_wrapper(std::string_view input);

// test-visible: private in Rust
std::string phpstan_wrapper(std::string_view input);

// test-visible: private in Rust
std::string pint_wrapper(std::string_view input);

// test-visible: private in Rust
std::string vitest_wrapper(std::string_view input);

/// Rust returns borrows of `line` (`Option<(&str, &str, &str)>`); the C++ return holds views into
/// it, so keep `line` alive as long as the result.
// test-visible: private in Rust
std::optional<std::tuple<std::string_view, std::string_view, std::string_view>>
parse_pipe_grep_line(std::string_view line);

// test-visible: private in Rust
std::string pipe_grep_slug(size_t idx, std::string_view path);

// test-visible: private in Rust
std::string grep_wrapper(std::string_view input);

// test-visible: private in Rust
std::string find_wrapper(std::string_view input);

// test-visible: private in Rust
std::string identity_filter(std::string_view input);

// test-visible: private in Rust
std::string apply_filter(FilterFn filter_fn, std::string_view input);

}  // namespace detail

}  // namespace rtk::cmds::system::pipe_cmd
