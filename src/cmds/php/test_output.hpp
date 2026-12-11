// Shared compact output filtering for PHP test runners.
#pragma once

#include <string>
#include <string_view>

namespace rtk::cmds::php::test_output {

std::string filter_test_runner_output(std::string_view output);

}  // namespace rtk::cmds::php::test_output
