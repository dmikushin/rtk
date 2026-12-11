// Global truncation caps shared by every filter. See `src/core/README.md`
// ("Truncation Caps") for the cap classes, config policy, and deviation rules.
#pragma once

#include <cstddef>

namespace rtk::core::truncate {

/// Errors: most actionable, shown the most.
inline constexpr size_t CAP_ERRORS = 20;
/// Warnings and test failures: lower signal density than errors.
inline constexpr size_t CAP_WARNINGS = 10;
/// Flat lists (PRs, services, packages): one line per item.
inline constexpr size_t CAP_LIST = 20;
/// Inventories (`pip list`, `docker images`): exhaustive lookups.
inline constexpr size_t CAP_INVENTORY = 50;

/// A cap reduced for a verbose data class. Falls back to `cap` when `by >= cap`
/// so a deviation can never empty the list; `0` stays `0`. `const fn`, underflow-safe.
constexpr size_t reduced(size_t cap, size_t by) {
  if (by < cap) {
    return cap - by;
  } else {
    return cap;
  }
}

}  // namespace rtk::core::truncate
