// RSpec test runner filter.
//
// Injects `--format json` to get structured output, parses it to show only
// failures. Falls back to a state-machine text parser when JSON is unavailable
// (e.g., user specified `--format documentation`) or when injected JSON output
// fails to parse.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::ruby::rspec_cmd {

// ── Public entry point ───────────────────────────────────────────────────────

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// ── Noise stripping ─────────────────────────────────────────────────────────

// test-visible: private in Rust
/// Remove noise lines: Spring preloader, SimpleCov, DEPRECATION warnings,
/// "Finished in" timing line, and Capybara screenshot details (keep path only).
std::string strip_noise(std::string_view output);

// ── Output filtering ─────────────────────────────────────────────────────────

// test-visible: private in Rust
std::string filter_rspec_output(std::string_view output);

// test-visible: private in Rust
/// State machine text fallback parser for when JSON is unavailable.
std::string filter_rspec_text(std::string_view output);

}  // namespace detail

}  // namespace rtk::cmds::ruby::rspec_cmd
