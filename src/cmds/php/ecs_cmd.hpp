// EasyCodingStandard output filter.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::php::ecs_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// `pub(crate)` in Rust: `pipe_cmd` calls it directly.
std::string filter_ecs_output(std::string_view output);

}  // namespace rtk::cmds::php::ecs_cmd
