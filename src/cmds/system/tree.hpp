// tree command - proxy to native tree with token-optimized output
//
// This module proxies to the native `tree` command and filters the output
// to reduce token usage while preserving structure visibility.
//
// Token optimization: automatically excludes noise directories via -I pattern
// unless -a flag is present (respecting user intent).
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::system::tree {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
std::string filter_tree_output(std::string_view raw);

}  // namespace detail

}  // namespace rtk::cmds::system::tree
