// Argv and explicit-shell wrappers over the shared err/test command runners in core.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::rust::runner {

/// Run a command and filter output to show only errors/warnings.
///
/// Arguments execute directly, preserving every boundary Clap parsed. With
/// `shell`, the single supplied script runs through that shell instead.
rtk::Result<int32_t> run_err(const std::vector<std::string>& command,
                             std::optional<std::string_view> shell, uint8_t verbose);

/// Run tests and show only failures.
///
/// Arguments execute directly, preserving every boundary Clap parsed. With
/// `shell`, the single supplied script runs through that shell instead.
rtk::Result<int32_t> run_test(const std::vector<std::string>& command,
                              std::optional<std::string_view> shell, uint8_t verbose);

}  // namespace rtk::cmds::rust::runner
