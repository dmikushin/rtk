//! Filters Next.js build output down to route metrics and bundle sizes.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::next_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// Filter Next.js build output - extract routes, bundles, warnings
std::string filter_next_build(std::string_view output);

// test-visible: private in Rust
/// Extract time from build output (e.g., "Compiled in 34.2s")
std::optional<std::string> extract_time(std::string_view line);

}  // namespace detail

}  // namespace rtk::cmds::js::next_cmd
