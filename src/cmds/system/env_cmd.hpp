//! Filters environment variables, compacting noise.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace rtk::cmds::system::env_cmd {

/// Show filtered environment variables
rtk::Result<rtk::Unit> run(std::optional<std::string_view> filter, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
bool is_lang_var(std::string_view key);
// test-visible: private in Rust
bool is_cloud_var(std::string_view key);
// test-visible: private in Rust
bool is_tool_var(std::string_view key);
// test-visible: private in Rust
bool is_interesting_var(std::string_view key);

}  // namespace detail

}  // namespace rtk::cmds::system::env_cmd
