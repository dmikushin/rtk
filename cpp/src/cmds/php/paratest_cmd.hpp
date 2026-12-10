// ParaTest runner filter.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace rtk::cmds::php::paratest_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

}  // namespace rtk::cmds::php::paratest_cmd
