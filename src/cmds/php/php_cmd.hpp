// PHP command filter: syntax-check summaries and generic cleanup.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::php::php_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// The file's own tests reach these through `use super::*`.
namespace detail {

// test-visible: private in Rust
std::string filter_php_lint_output(std::string_view output);

// test-visible: private in Rust
std::string filter_php_output(std::string_view output);

}  // namespace detail

}  // namespace rtk::cmds::php::php_cmd
