// Shared helpers for the PHP tool wrappers: Composer-aware command
// construction, ANSI/control stripping, and test-runner detection.
#pragma once

#include "compat/process.hpp"

#include <string>
#include <string_view>

namespace rtk::cmds::php::utils {

rtk::Command php_tool_command(std::string_view tool);

std::string strip_ansi_and_controls(std::string_view input);

/// `#[derive(Debug, Clone, Copy, PartialEq, Eq)]`. A scoped enum is copyable and
/// comparable by default in C++; its Debug form is the variant name, which
/// `php_cmd`'s verbose line prints.
enum class PhpTestRunner {
  Pest,
  Phpunit,
  Unknown,
};

PhpTestRunner detect_php_test_runner();

}  // namespace rtk::cmds::php::utils
