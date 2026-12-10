// Filters Prettier output to show only files that need formatting.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::prettier_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// Filter Prettier output - show only files that need formatting
std::string filter_prettier_output(std::string_view output);

}  // namespace rtk::cmds::js::prettier_cmd
