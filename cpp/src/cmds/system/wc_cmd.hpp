/// Compact filter for `wc` — strips redundant paths and alignment padding.
///
/// Compression examples:
/// - `wc file.py`     → `30L 96W 978B`
/// - `wc -l file.py`  → `30`
/// - `wc -w file.py`  → `96`
/// - `wc -c file.py`  → `978`
/// - `wc -l *.py`     → table with common path prefix stripped
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::system::wc_cmd {

/// Which columns the user requested
//
// `#[derive(Debug, PartialEq)]` — a scoped enum is comparable by default in C++.
enum class WcMode {
  /// Default: lines, words, bytes (3 columns)
  Full,
  /// Lines only (-l)
  Lines,
  /// Words only (-w)
  Words,
  /// Bytes only (-c)
  Bytes,
  /// Chars only (-m)
  Chars,
  /// Multiple flags combined — keep compact format
  Mixed,
};

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
WcMode detect_mode(const std::vector<std::string>& args);

// test-visible: private in Rust
std::string filter_wc_output(std::string_view raw, const WcMode& mode);

// test-visible: private in Rust
/// Format a single wc output line (one file or stdin)
std::string format_single_line(std::string_view line, const WcMode& mode);

// test-visible: private in Rust
/// Format multiple files as a compact table
std::string format_multi_line(const std::vector<std::string_view>& lines, const WcMode& mode);

// test-visible: private in Rust
/// Find common directory prefix among paths
std::string find_common_prefix(const std::vector<std::string_view>& paths);

// test-visible: private in Rust
/// Strip common prefix from a path
std::string_view strip_prefix(std::string_view path, std::string_view prefix);

}  // namespace detail

}  // namespace rtk::cmds::system::wc_cmd
