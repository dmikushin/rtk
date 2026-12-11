//! Compacts Angular build table padding without discarding bundles or diagnostics.
//
// Only the two private items this file's own test module reaches through
// `use super::*` (`should_filter`, `filter_build`) are declared in `detail`;
// `run_build`, `workspace_may_watch`, `known_builders`, `contains_watch`,
// `SIZE`, `cells`, `header_columns`, `is_row` and `compact_line` stay in the
// `.cpp`'s anonymous namespace, as Rust keeps them private.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::ng_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
bool should_filter(const std::vector<std::string>& args);

// test-visible: private in Rust
std::string filter_build(std::string_view output);

}  // namespace detail

}  // namespace rtk::cmds::js::ng_cmd
