//! Deduplicates repeated log lines and shows counts instead.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace rtk::cmds::system::log_cmd {

/// Filter and deduplicate log output
rtk::Result<rtk::Unit> run_file(const rtk::Path& file, uint8_t verbose);

/// Filter logs from stdin
rtk::Result<rtk::Unit> run_stdin(uint8_t verbose);

/// For use by other modules
std::string run_stdin_str(std::string_view content);

namespace detail {

/// `analyze_logs` — private in Rust, reached by this file's test module through `use super::*`.
// test-visible: private in Rust
std::string analyze_logs(std::string_view content);

}  // namespace detail

}  // namespace rtk::cmds::system::log_cmd
