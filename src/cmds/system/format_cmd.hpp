// Runs code formatters (Prettier, Ruff) and shows only files that changed.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::system::format_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// Detect formatter from project files or explicit argument
std::string detect_formatter(const std::vector<std::string>& args);
// test-visible: private in Rust
/// Detect formatter with explicit directory (for testing)
std::string detect_formatter_in_dir(const std::vector<std::string>& args, const rtk::Path& dir);
// test-visible: private in Rust
/// Filter black output - show files that need formatting
std::string filter_black_output(std::string_view output);
// test-visible: private in Rust
/// Compact file path (remove common prefixes)
std::string compact_path(std::string_view path);

}  // namespace detail

}  // namespace rtk::cmds::system::format_cmd
