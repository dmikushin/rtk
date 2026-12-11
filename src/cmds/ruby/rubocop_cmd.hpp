// RuboCop linter filter.
//
// Injects `--format json` for structured output, parses offenses grouped by
// file and sorted by severity. Falls back to text parsing for autocorrect mode,
// when the user specifies a custom format, or when injected JSON output fails
// to parse.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::ruby::rubocop_cmd {

// ── Public entry point ───────────────────────────────────────────────────────

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// ── JSON filtering ───────────────────────────────────────────────────────────

// test-visible: private in Rust
/// Rank severity for ordering: lower = more severe.
uint8_t severity_rank(std::string_view severity);

// test-visible: private in Rust
std::string filter_rubocop_json(std::string_view output);

// ── Text fallback ────────────────────────────────────────────────────────────

// test-visible: private in Rust
std::string filter_rubocop_text(std::string_view output);

// test-visible: private in Rust
/// Compact Ruby file path by finding the nearest Rails convention directory
/// and stripping the absolute path prefix.
std::string compact_ruby_path(std::string_view path);

}  // namespace detail

}  // namespace rtk::cmds::ruby::rubocop_cmd
