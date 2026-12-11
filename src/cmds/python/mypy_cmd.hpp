//! Filters mypy type-checking output, grouping errors by file.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::python::mypy_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

std::string filter_mypy_output(std::string_view output);

}  // namespace rtk::cmds::python::mypy_cmd
