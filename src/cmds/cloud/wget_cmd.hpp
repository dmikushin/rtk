// Compact wget output.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::cloud::wget_cmd {

/// Compact wget - strips progress bars, shows only result
rtk::Result<int32_t> run(std::string_view url, const std::vector<std::string>& args, uint8_t verbose);

/// Run wget and output to stdout (for piping)
rtk::Result<int32_t> run_stdout(std::string_view url, const std::vector<std::string>& args,
                                uint8_t verbose);

namespace detail {

// test-visible: private in Rust
std::string extract_filename_from_output(std::string_view stderr_, std::string_view url,
                                         const std::vector<std::string>& args);

// test-visible: private in Rust
uint64_t get_file_size(std::string_view filename);

// test-visible: private in Rust
std::string format_size(uint64_t bytes);

// test-visible: private in Rust
std::string compact_url(std::string_view url);

// test-visible: private in Rust
std::string parse_error(std::string_view stderr_, std::string_view stdout_);

// test-visible: private in Rust
std::string truncate_line(std::string_view line, size_t max);

}  // namespace detail

}  // namespace rtk::cmds::cloud::wget_cmd
