// Helpers of src/discover/registry.rs's `#[cfg(test)] mod tests` that both halves
// of that module's tests use. The Rust module defines them once at its top and
// both halves reach them through `use super::*`; the C++ split into
// registry_test.cpp and registry_2_test.cpp has to share them through a header,
// so they are `inline` here.
#pragma once

#include "discover/registry.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::discover::registry {

/// Rust:
///
/// ```ignore
/// fn rewrite_command_no_prefixes(cmd: &str, excluded: &[String]) -> Option<String> {
///     super::rewrite_command(cmd, excluded, &[])
/// }
/// ```
///
/// The test module never configures transparent prefixes, so every rewrite it
/// exercises goes through the built-in wrapper and shell-keyword prefixes only.
inline std::optional<std::string> rewrite_command_no_prefixes(
    std::string_view cmd, const std::vector<std::string>& excluded) {
  return rewrite_command(cmd, excluded, {});
}

}  // namespace rtk::discover::registry
