// Tests for src/parser/mod.rs.
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#include "compat/json.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "parser/mod.hpp"

namespace {

using rtk::parser::Degraded;
using rtk::parser::extract_json_object;
using rtk::parser::Full;
using rtk::parser::ParseResult;
using rtk::parser::Passthrough;
using rtk::parser::truncate_output;

TEST(parser, test_parse_result_tier) {
  ParseResult<int32_t> full = Full<int32_t>{42};
  EXPECT_EQ(full.tier(), 1);
  EXPECT_TRUE(full.is_ok());

  ParseResult<int32_t> degraded = Degraded<int32_t>{42, {"warning"}};
  EXPECT_EQ(degraded.tier(), 2);
  EXPECT_TRUE(degraded.is_ok());
  EXPECT_EQ(degraded.warnings().size(), 1u);

  ParseResult<int32_t> passthrough = Passthrough{"raw"};
  EXPECT_EQ(passthrough.tier(), 3);
  EXPECT_FALSE(passthrough.is_ok());
}

TEST(parser, test_parse_result_map) {
  ParseResult<int32_t> full = Full<int32_t>{42};
  ParseResult<int32_t> mapped = full.map([](int32_t x) { return x * 2; });
  EXPECT_EQ(mapped.tier(), 1);
  EXPECT_EQ(std::move(mapped).unwrap(), 84);

  ParseResult<int32_t> degraded = Degraded<int32_t>{42, {"warn"}};
  ParseResult<int32_t> mapped2 = degraded.map([](int32_t x) { return x * 2; });
  EXPECT_EQ(mapped2.tier(), 2);
  EXPECT_EQ(mapped2.warnings().size(), 1u);
  EXPECT_EQ(std::move(mapped2).unwrap(), 84);
}

TEST(parser, test_truncate_output) {
  std::string_view short_input = "hello";
  EXPECT_EQ(truncate_output(short_input, 10), "hello");

  std::string long_input = rtk::str::repeat("a", 1000);
  std::string truncated = truncate_output(long_input, 100);
  EXPECT_TRUE(rtk::str::contains(truncated, "[RTK:PASSTHROUGH]"));
  EXPECT_TRUE(rtk::str::contains(truncated, "1000 chars → 100 chars"));
}

TEST(parser, test_truncate_output_multibyte) {
  // Thai text: each char is 3 bytes
  std::string thai = rtk::str::repeat("สวัสดีครับ", 100);
  // Try truncating at a byte offset that might land mid-character
  std::string result = truncate_output(thai, 50);
  EXPECT_TRUE(rtk::str::contains(result, "[RTK:PASSTHROUGH]"));
  // Should be valid UTF-8 (no panic)
  EXPECT_TRUE(rtk::str::is_valid_utf8(result));
}

TEST(parser, test_truncate_output_emoji) {
  std::string emoji = rtk::str::repeat("🎉", 200);
  std::string result = truncate_output(emoji, 100);
  EXPECT_TRUE(rtk::str::contains(result, "[RTK:PASSTHROUGH]"));
}

TEST(parser, test_extract_json_object_clean) {
  std::string_view input = R"({"numTotalTests": 13, "numPassedTests": 13})";
  std::optional<std::string_view> extracted = extract_json_object(input);
  EXPECT_EQ(extracted, std::optional<std::string_view>(input));
}

TEST(parser, test_extract_json_object_with_pnpm_prefix) {
  std::string_view input = R"(
Scope: all 6 workspace projects
 WARN  deprecated inflight@1.0.6: This module is not supported

{"numTotalTests": 13, "numPassedTests": 13, "numFailedTests": 0}
)";
  std::string_view extracted = extract_json_object(input).value();
  EXPECT_TRUE(rtk::str::contains(extracted, "numTotalTests"));
  EXPECT_TRUE(rtk::str::starts_with(extracted, U'{'));
  EXPECT_TRUE(rtk::str::ends_with(extracted, U'}'));
}

TEST(parser, test_extract_json_object_with_dotenv_prefix) {
  std::string_view input = R"([dotenv] Loading environment variables from .env
[dotenv] Injected 5 variables

{"numTotalTests": 5, "testResults": [{"name": "test.js"}]}
)";
  std::string_view extracted = extract_json_object(input).value();
  EXPECT_TRUE(rtk::str::contains(extracted, "numTotalTests"));
  EXPECT_TRUE(rtk::str::contains(extracted, "testResults"));
}

TEST(parser, test_extract_json_object_nested_braces) {
  std::string_view input = R"(prefix text
{"numTotalTests": 2, "testResults": [{"name": "test", "data": {"nested": true}}]}
)";
  std::string_view extracted = extract_json_object(input).value();
  EXPECT_TRUE(rtk::str::contains(extracted, "\"nested\": true"));
  EXPECT_TRUE(rtk::str::starts_with(extracted, U'{'));
  EXPECT_TRUE(rtk::str::ends_with(extracted, U'}'));
}

TEST(parser, test_extract_json_object_no_json) {
  std::string_view input = "Just plain text with no JSON";
  std::optional<std::string_view> extracted = extract_json_object(input);
  EXPECT_EQ(extracted, std::nullopt);
}

TEST(parser, test_extract_json_object_string_with_braces) {
  std::string_view input =
      R"({"numTotalTests": 1, "message": "test {should} not confuse parser"})";
  std::string_view extracted = extract_json_object(input).value();
  EXPECT_TRUE(rtk::str::contains(extracted, "test {should} not confuse parser"));
  EXPECT_EQ(extracted, input);
}

TEST(parser, test_extract_json_object_cjk_values) {
  std::string_view input = R"({"name": "테스트", "결과": "성공", "count": 3})";
  std::string_view extracted = extract_json_object(input).value();
  EXPECT_EQ(extracted, input);
}

TEST(parser, test_extract_json_object_emoji_values) {
  std::string_view input = R"({"status": "🎉 passed", "icon": "✅", "count": 1})";
  std::string_view extracted = extract_json_object(input).value();
  EXPECT_EQ(extracted, input);
}

TEST(parser, test_extract_json_object_cjk_prefix) {
  std::string_view input =
      "빌드 출력 시작\n경고: 사용되지 않음\n\n{\"numTotalTests\": 5, \"passed\": true}\n";
  std::string_view extracted = extract_json_object(input).value();
  EXPECT_TRUE(rtk::str::contains(extracted, "numTotalTests"));
  EXPECT_TRUE(rtk::str::starts_with(extracted, U'{'));
  EXPECT_TRUE(rtk::str::ends_with(extracted, U'}'));
}

TEST(parser, test_extract_json_object_mixed_multibyte_nested) {
  std::string_view input = R"({"results": [{"名前": "テスト1", "data": {"emoji": "🚀"}}]})";
  std::string_view extracted = extract_json_object(input).value();
  EXPECT_EQ(extracted, input);
}

TEST(parser, test_extract_json_object_crlf_multibyte_prefix) {
  std::string_view input = "ligne un\r\n ligne deux\r\n fin é\r\n{\"a\": 1}\r\n";
  EXPECT_EQ(extract_json_object(input), std::optional<std::string_view>(R"({"a": 1})"));
}

TEST(parser, test_extract_json_object_line_endings_and_unicode) {
  const std::vector<std::string_view> objects = {
      R"({"a": 1})",
      R"({"message": "café 中文 🚀 {\"quoted\"}", "nested": {"ok": true}})",
      R"({"numTotalTests": 1, "message": "café 中文 🚀", "nested": {"ok": true}})",
  };
  const std::vector<std::pair<std::string_view, std::string_view>> eols = {
      {"\n", "\n"}, {"\r\n", "\r\n"}, {"\r\n", "\n"}};
  // "\u{2003}" is EM SPACE, which char::is_whitespace accepts (trim_start).
  const std::vector<std::string_view> prefixes = {"", "build output", "café 中文 🚀"};
  const std::vector<std::string_view> indents = {"", " \t", "\u2003"};
  const std::vector<std::string_view> suffixes = {"", "\r\ntrailing 中文 🚀 output"};
  for (const auto& [first_eol, second_eol] : eols) {
    for (std::string_view prefix : prefixes) {
      for (std::string_view indent : indents) {
        for (std::string_view object : objects) {
          for (std::string_view suffix : suffixes) {
            std::string input = fmt::format("{}{}warning{}{}{}", prefix, first_eol, second_eol,
                                            indent, object);
            input += suffix;
            std::string_view extracted = extract_json_object(input).value();
            EXPECT_EQ(extracted, object) << "input: " << rtk::str::debug(input);
            rtk::json::Value parsed = rtk::json::from_str(extracted).value();
            EXPECT_TRUE(parsed.is_object());
          }
        }
      }
    }
  }
}

TEST(parser, test_extract_json_object_incomplete_crlf_fallback) {
  for (std::string_view input :
       {"café\r\n中文\r\nno object here 🚀", "café\r\n中文\r\n  {\"nested\": {\"ok\": true}",
        "café\r\n中文\r\n  {\"message\": \"unterminated 🚀"}) {
    EXPECT_EQ(extract_json_object(input), std::nullopt)
        << "input: " << rtk::str::debug(std::string(input));
  }
}

}  // namespace
