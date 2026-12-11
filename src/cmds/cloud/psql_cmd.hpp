//! PostgreSQL client (psql) output compression.
//!
//! Detects table and expanded display formats, strips borders/padding,
//! and produces compact tab-separated or key=value output.
#pragma once

#include "compat/result.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::cloud::psql_cmd {

inline constexpr size_t MAX_TABLE_ROWS = rtk::core::truncate::CAP_LIST;
inline constexpr size_t MAX_EXPANDED_RECORDS = rtk::core::truncate::CAP_LIST;

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
std::string filter_psql_output(std::string_view output);

// test-visible: private in Rust
bool is_table_format(std::string_view output);

// test-visible: private in Rust
bool is_expanded_format(std::string_view output);

// test-visible: private in Rust
/// Filter psql table format:
/// - Strip separator lines (----+----)
/// - Strip (N rows) footer
/// - Trim column padding
/// - Output tab-separated
std::string filter_table(std::string_view output);

// test-visible: private in Rust
/// Filter psql expanded format:
/// Convert -[ RECORD N ]- blocks to one-liner key=val format
std::string filter_expanded(std::string_view output);

}  // namespace detail

}  // namespace rtk::cmds::cloud::psql_cmd
