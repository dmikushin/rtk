// Ported from the `#[cfg(test)] mod tests` of src/cmds/js/next_cmd.rs.
#include "cmds/js/next_cmd.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <string>

namespace {

using rtk::cmds::js::next_cmd::detail::extract_time;
using rtk::cmds::js::next_cmd::detail::filter_next_build;

}  // namespace

TEST(next_cmd, test_filter_next_build) {
  const std::string output = R"(
   ▲ Next.js 15.2.0

   Creating an optimized production build ...
✓ Compiled successfully
✓ Linting and checking validity of types
✓ Collecting page data
○ /                            1.2 kB        132 kB
● /dashboard                   2.5 kB        156 kB
○ /api/auth                    0.5 kB         89 kB

Route (app)                    Size     First Load JS
┌ ○ /                          1.2 kB        132 kB
├ ● /dashboard                 2.5 kB        156 kB
└ ○ /api/auth                  0.5 kB         89 kB

○  (Static)  prerendered as static content
●  (SSG)     prerendered as static HTML
λ  (Server)  server-side renders at runtime

✓ Built in 34.2s
)";
  const std::string result = filter_next_build(output);
  EXPECT_TRUE(result.find("Next.js Build") != std::string::npos);
  EXPECT_TRUE(result.find("routes") != std::string::npos);
  // Should filter verbose logs
  EXPECT_FALSE(result.find("Creating an optimized") != std::string::npos);
}

TEST(next_cmd, test_extract_time) {
  EXPECT_EQ(extract_time("Built in 34.2s"), std::optional<std::string>("34.2s"));
  EXPECT_EQ(extract_time("Compiled in 1250ms"), std::optional<std::string>("1250ms"));
  EXPECT_EQ(extract_time("No time here"), std::nullopt);
}
