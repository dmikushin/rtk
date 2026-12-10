// Tests for cpp/src/core/guard.cpp, ported from `#[cfg(test)] mod tests` in
// src/core/guard.rs.
#include <gtest/gtest.h>

#include <string>

#include "compat/str.hpp"
#include "core/guard.hpp"

TEST(Guard, keeps_filtered_when_smaller) {
  const std::string raw = rtk::str::repeat("a", 400);
  EXPECT_EQ(rtk::core::guard::never_worse(raw, "ok"), "ok");
}

TEST(Guard, falls_back_to_raw_when_filtered_bigger) {
  const std::string raw = "{}";
  const std::string filtered = "{\n  \"pretty\": true\n}";
  EXPECT_EQ(rtk::core::guard::never_worse(raw, filtered), raw);
}

TEST(Guard, tie_keeps_filtered) { EXPECT_EQ(rtk::core::guard::never_worse("abcd", "wxyz"), "wxyz"); }

TEST(Guard, token_boundary_follows_estimate_tokens) {
  EXPECT_EQ(rtk::core::guard::never_worse("abcd", "abcde"), "abcd");
  EXPECT_EQ(rtk::core::guard::never_worse("abcdefgh", "ijklmnop"), "ijklmnop");
}

TEST(Guard, empty_raw_returns_raw) { EXPECT_EQ(rtk::core::guard::never_worse("", "0 matches"), ""); }

TEST(Guard, empty_filtered_returns_filtered) { EXPECT_EQ(rtk::core::guard::never_worse("data", ""), ""); }

TEST(Guard, both_empty_returns_filtered) { EXPECT_EQ(rtk::core::guard::never_worse("", ""), ""); }
