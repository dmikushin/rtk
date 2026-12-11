//! Runs a command and produces a heuristic summary of its output.
#pragma once

#include "compat/result.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::system::summary {

inline constexpr size_t MAX_SUMMARY_LIST = rtk::core::truncate::CAP_WARNINGS;
inline constexpr size_t MAX_SUMMARY_KEYS = rtk::core::truncate::CAP_WARNINGS;

/// Run a command and provide a heuristic summary
rtk::Result<int32_t> run(const std::vector<std::string>& command,
                         std::optional<std::string_view> shell, uint8_t verbose);

namespace detail {

/// `#[derive(Debug)] enum OutputType` — no data, so an `enum class`.
// test-visible: private in Rust
enum class OutputType {
  TestResults,
  BuildOutput,
  LogOutput,
  ListOutput,
  JsonOutput,
  Generic,
};

// test-visible: private in Rust
std::string summarize_output(std::string_view output, std::string_view command, bool success);

// test-visible: private in Rust
OutputType detect_output_type(std::string_view output, std::string_view command);

// test-visible: private in Rust
void summarize_tests(std::string_view output, std::vector<std::string>& result);

// test-visible: private in Rust
void summarize_build(std::string_view output, std::vector<std::string>& result);

// test-visible: private in Rust
void summarize_logs_quick(std::string_view output, std::vector<std::string>& result);

// test-visible: private in Rust
void summarize_list(std::string_view output, std::vector<std::string>& result);

// test-visible: private in Rust
void summarize_json(std::string_view output, std::vector<std::string>& result);

// test-visible: private in Rust
void summarize_generic(std::string_view output, std::vector<std::string>& result);

// test-visible: private in Rust
std::optional<size_t> extract_number(std::string_view text, std::string_view after);

}  // namespace detail

}  // namespace rtk::cmds::system::summary
