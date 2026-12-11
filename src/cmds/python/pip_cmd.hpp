//! Filters pip and uv package manager output.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::python::pip_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// `base_cmd` is already "pip" on the plain path, so a hardcoded "pip" after
/// it doubled up as "pip pip list" (#4050).
std::string_view prog_label(std::string_view base_cmd);

// test-visible: private in Rust
std::string filter_pip_list(std::string_view output);

// test-visible: private in Rust
std::string filter_pip_outdated(std::string_view output);

}  // namespace detail

}  // namespace rtk::cmds::python::pip_cmd
