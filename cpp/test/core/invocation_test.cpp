// Tests for cpp/src/core/invocation.cpp, ported from `#[cfg(test)] mod tests`
// in src/core/invocation.rs.
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>

#include "compat/result.hpp"
#include "core/invocation.hpp"

TEST(Invocation, invocation_id_stays_stable_and_event_ids_are_distinct) {
  // `let invocation = current().expect("invocation ID");`
  const std::string_view invocation = rtk::expect(rtk::core::invocation::current(), "invocation ID");
  EXPECT_EQ(rtk::core::invocation::current(), std::optional<std::string_view>(invocation));
  const std::optional<std::string> event = rtk::core::invocation::new_id();
  ASSERT_TRUE(event.has_value()) << "event ID";
  for (const std::string_view id : {invocation, std::string_view(*event)}) {
    EXPECT_EQ(id.size(), 32u);
    for (const char b : id) {
      EXPECT_TRUE((b >= '0' && b <= '9') || (b >= 'a' && b <= 'f'));
    }
  }
  EXPECT_NE(invocation, std::string_view(*event));
}
