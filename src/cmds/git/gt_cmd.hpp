//! Filters Graphite (gt) CLI output for stacking workflows.
#pragma once

#include "compat/result.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::git::gt_cmd {

rtk::Result<int32_t> run_log(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_submit(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_sync(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_restack(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_create(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_branch(const std::vector<std::string>& args, uint8_t verbose);

/// Rust: `pub fn run_other(args: &[OsString], verbose: u8)` — `OsString` is `std::string` here,
/// so the argument is an ordinary `&[String]`.
rtk::Result<int32_t> run_other(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

/// `const MAX_LOG_ENTRIES: usize = reduced(CAP_LIST, 5)` — gt log entries are multi-line; trim
/// the list cap to keep token savings above 60%.
// test-visible: private in Rust
inline constexpr size_t MAX_LOG_ENTRIES = rtk::core::truncate::reduced(rtk::core::truncate::CAP_LIST, 5);

// test-visible: private in Rust
std::string filter_gt_log_entries(std::string_view input);

// test-visible: private in Rust
std::string filter_gt_submit(std::string_view input);

// test-visible: private in Rust
std::string filter_gt_sync(std::string_view input);

// test-visible: private in Rust
std::string filter_gt_restack(std::string_view input);

// test-visible: private in Rust
std::string filter_gt_create(std::string_view input);

// test-visible: private in Rust
bool is_graph_node(std::string_view line);

// test-visible: private in Rust
std::string extract_branch_name(std::string_view line);

}  // namespace detail

}  // namespace rtk::cmds::git::gt_cmd
