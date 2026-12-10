// Tests for cpp/src/core/truncate.hpp, ported from `#[cfg(test)] mod tests` in
// src/core/truncate.rs. `reduced` is `constexpr` in the header (the Rust is a
// `pub const fn`), so this file has no library to link beyond the caps.
#include <gtest/gtest.h>

#include <cstddef>
#include <limits>

#include "core/truncate.hpp"

TEST(Truncate, reduced_preserves_current_values) {
  EXPECT_EQ(rtk::core::truncate::reduced(rtk::core::truncate::CAP_WARNINGS, 5), 5u);
  EXPECT_EQ(rtk::core::truncate::reduced(rtk::core::truncate::CAP_LIST, 5), 15u);
}

TEST(Truncate, reduced_falls_back_to_cap_when_offset_too_large) {
  EXPECT_EQ(rtk::core::truncate::reduced(4, 5), 4u);
  EXPECT_EQ(rtk::core::truncate::reduced(5, 5), 5u);
}

TEST(Truncate, reduced_honors_zero_cap) { EXPECT_EQ(rtk::core::truncate::reduced(0, 5), 0u); }

// Sweep every plausible (cap, by) a future config could produce and assert
// the invariants that make caps safe: the result never wraps past `cap`, and
// the offset never empties a non-zero cap. `usize::MAX` covers a wraparound bug.
TEST(Truncate, reduced_is_underflow_safe_across_all_inputs) {
  const size_t offs[] = {0u, 1u, 5u, 10u, 64u, std::numeric_limits<size_t>::max()};
  for (size_t cap = 0; cap <= 64; ++cap) {
    for (const size_t by : offs) {
      const size_t r = rtk::core::truncate::reduced(cap, by);
      EXPECT_LE(r, cap) << "reduced(" << cap << ", " << by << ") = " << r << " exceeds cap (wrapped)";
      if (cap == 0) {
        EXPECT_EQ(r, 0u) << "zero cap must stay zero";
      } else {
        EXPECT_GE(r, 1u) << "reduced(" << cap << ", " << by << ") = " << r
                         << " emptied a non-zero cap";
      }
      if (by < cap) {
        EXPECT_EQ(r, cap - by) << "exact deviation must be preserved";
      }
    }
  }
}
