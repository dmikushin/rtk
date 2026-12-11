// Laravel Artisan output cleanup helpers.
#pragma once

#include "cmds/php/utils.hpp"

#include <string>
#include <string_view>

namespace rtk::cmds::php::artisan_cmd {

std::string filter_artisan_output(std::string_view output);

std::string filter_artisan_test_output(std::string_view output, utils::PhpTestRunner runner);

}  // namespace rtk::cmds::php::artisan_cmd
