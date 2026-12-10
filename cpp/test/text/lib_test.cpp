// Tests for cpp/src/text/lib.cpp, ported from `#[cfg(test)] mod tests` in
// text/src/lib.rs.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>
#include <string_view>
#include <vector>

#include "compat/str.hpp"
#include "text/lib.hpp"

namespace {

std::string numbered_lines(size_t n) {
  std::string out;
  for (size_t i = 0; i < n; ++i) {
    if (i != 0) out.push_back('\n');
    out.append(fmt::format("line {}", i));
  }
  return out;
}

}  // namespace

TEST(Text, truncate_short_and_exact_strings_pass_through) {
  EXPECT_EQ(rtk::text::truncate("hi", 10), "hi");
  EXPECT_EQ(rtk::text::truncate("hello", 5), "hello");
}

TEST(Text, truncate_cuts_on_characters_not_bytes) {
  EXPECT_EQ(rtk::text::truncate("hello world", 8), "hello...");
  EXPECT_EQ(rtk::text::truncate("привет мир", 7), "прив...");
}

TEST(Text, strip_ansi_removes_color_codes) {
  EXPECT_EQ(rtk::text::strip_ansi("\x1b[31mError\x1b[0m"), "Error");
  EXPECT_EQ(rtk::text::strip_ansi("plain"), "plain");
}

TEST(Text, smart_truncate_marker_count_is_exact) {
  const std::string content = numbered_lines(100);
  const std::string out = rtk::text::smart_truncate(content, 10);
  const std::vector<std::string_view> lines = rtk::str::lines(out);
  ASSERT_FALSE(lines.empty());
  const std::string_view last = lines.back();
  const size_t kept = lines.size() - 1;
  EXPECT_EQ(last, fmt::format("[{} more lines]", 100 - kept));
}

TEST(Text, smart_truncate_short_content_is_untouched) {
  const std::string content = "a\nb\nc";
  EXPECT_EQ(rtk::text::smart_truncate(content, 10), content);
}

TEST(Text, smart_truncate_zero_budget_shows_nothing) {
  EXPECT_EQ(rtk::text::smart_truncate("a\nb\nc", 0), "");
}

TEST(Text, estimates_round_up) {
  EXPECT_EQ(rtk::text::estimate_tokens(""), 0u);
  EXPECT_EQ(rtk::text::estimate_tokens("abcd"), 1u);
  EXPECT_EQ(rtk::text::estimate_tokens("abcde"), 2u);
  EXPECT_EQ(rtk::text::estimate_tokens("hello world"), 3u);
}
