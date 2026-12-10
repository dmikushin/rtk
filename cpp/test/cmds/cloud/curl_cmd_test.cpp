// Tests for cpp/src/cmds/cloud/curl_cmd.cpp, ported from `#[cfg(test)] mod tests`
// in src/cmds/cloud/curl_cmd.rs.
#include <gtest/gtest.h>

#include <string>

#include "cmds/cloud/curl_cmd.hpp"
#include "compat/str.hpp"

namespace curl = rtk::cmds::cloud::curl_cmd;

TEST(curl_cmd, test_filter_curl_json_small_no_tee_hint) {
  const std::string output = R"({"r2Ready":true,"status":"ok"})";
  auto result = curl::detail::filter_curl_output(output, true);
  EXPECT_EQ(result.view(), output);
  EXPECT_TRUE(!result.tee_hint.has_value());
}

TEST(curl_cmd, test_filter_curl_non_json) {
  const std::string output = "Hello, World!\nThis is plain text.";
  auto result = curl::detail::filter_curl_output(output, true);
  EXPECT_EQ(result.view(), output);
}

TEST(curl_cmd, test_filter_curl_long_output_truncated) {
  const std::string lng = rtk::str::repeat("x", 1000);
  auto result = curl::detail::filter_curl_output(lng, true);
  EXPECT_TRUE(rtk::str::starts_with(result.view(), 'x'));
  EXPECT_TRUE(rtk::str::contains(result.view(), "bytes total"));
  EXPECT_TRUE(rtk::str::contains(result.view(), "1000"));
  EXPECT_LT(result.view().size(), 600u);
  EXPECT_TRUE(result.tee_hint.has_value()) << "TTY truncation must emit a hint";
}

TEST(curl_cmd, test_filter_curl_multibyte_boundary) {
  const std::string content = rtk::str::repeat("a", 499) + "é";
  auto result = curl::detail::filter_curl_output(content, true);
  EXPECT_TRUE(rtk::str::contains(result.view(), "bytes total"));
  EXPECT_LT(result.view().size(), 600u);
}

TEST(curl_cmd, test_filter_curl_exact_500_bytes) {
  const std::string content = rtk::str::repeat("a", 500);
  auto result = curl::detail::filter_curl_output(content, true);
  EXPECT_TRUE(rtk::str::contains(result.view(), "bytes total"));
}

// --- #1536: large JSON must remain parseable for downstream tools ---

TEST(curl_cmd, test_filter_curl_large_json_object_passthrough) {
  const std::string payload = rtk::str::repeat("x", 600);
  const std::string json = fmt::format(R"({{"data":"{}"}})", payload);
  auto result = curl::detail::filter_curl_output(json, true);
  EXPECT_TRUE(!rtk::str::contains(result.view(), "bytes total"));
  EXPECT_TRUE(rtk::str::starts_with(result.view(), '{'));
  EXPECT_TRUE(rtk::str::ends_with(result.view(), '}'));
  EXPECT_TRUE(!result.tee_hint.has_value());
}

TEST(curl_cmd, test_filter_curl_large_json_array_passthrough) {
  std::vector<std::string> items;
  for (int i = 0; i < 50; ++i) {
    items.push_back(fmt::format(R"({{"id":{},"name":"item-{:04}"}})", i, i));
  }
  const std::string body = rtk::str::join(items, ",");
  const std::string json = fmt::format("[{}]", body);
  EXPECT_GE(json.size(), curl::MAX_RESPONSE_SIZE) << "fixture must exceed cap, got " << json.size();
  auto result = curl::detail::filter_curl_output(json, true);
  EXPECT_TRUE(!rtk::str::contains(result.view(), "bytes total"));
  EXPECT_TRUE(rtk::str::starts_with(result.view(), '['));
  EXPECT_TRUE(rtk::str::ends_with(result.view(), ']'));
}

TEST(curl_cmd, test_filter_curl_large_json_bare_string_passthrough) {
  // Bare top-level JSON string — e.g. an /api/token endpoint returning "<long-token>".
  const std::string token = rtk::str::repeat("z", 800);
  const std::string json = fmt::format(R"("{}")", token);
  auto result = curl::detail::filter_curl_output(json, true);
  EXPECT_TRUE(!rtk::str::contains(result.view(), "bytes total"));
  EXPECT_TRUE(rtk::str::starts_with(result.view(), '"'));
  EXPECT_TRUE(rtk::str::ends_with(result.view(), '"'));
}

// --- #1282: pipes / redirects (non-TTY) must receive full body ---

TEST(curl_cmd, test_filter_curl_pipe_no_truncation_for_non_json) {
  const std::string lng = rtk::str::repeat("x", 1000);
  auto result = curl::detail::filter_curl_output(lng, false);
  EXPECT_TRUE(!rtk::str::contains(result.view(), "bytes total"));
  EXPECT_EQ(result.view().size(), 1000u);
  EXPECT_TRUE(!result.tee_hint.has_value());
}

TEST(curl_cmd, test_filter_curl_pipe_no_truncation_for_json) {
  const std::string payload = rtk::str::repeat("y", 600);
  const std::string json = fmt::format(R"({{"data":"{}"}})", payload);
  auto result = curl::detail::filter_curl_output(json, false);
  EXPECT_TRUE(!rtk::str::contains(result.view(), "bytes total"));
  EXPECT_TRUE(rtk::str::ends_with(result.view(), '}'));
  EXPECT_TRUE(!result.tee_hint.has_value());
}

// --- Cow optimization: passthrough must not allocate ---

TEST(curl_cmd, test_filter_curl_passthrough_is_borrowed) {
  // Passthrough paths return Cow::Borrowed to avoid copying multi-MB bodies.
  const std::string pipe_payload = rtk::str::repeat("x", 2000);
  auto pipe_result = curl::detail::filter_curl_output(pipe_payload, false);
  EXPECT_TRUE(pipe_result.is_borrowed());

  const std::string json_payload = fmt::format("[{}]", rtk::str::repeat("1,", 300));
  auto json_result = curl::detail::filter_curl_output(json_payload, true);
  EXPECT_TRUE(json_result.is_borrowed());
}

// --- is_binary tests ----------------------------------------------------

TEST(curl_cmd, test_is_binary_gzip_magic_is_not_utf8) {
  // gzip magic 1f 8b — 0x8b is an invalid UTF-8 continuation byte
  const char bytes[] = {0x1f, char(0x8b), 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03};
  EXPECT_TRUE(curl::detail::is_binary(std::string_view(bytes, sizeof(bytes))));
}

TEST(curl_cmd, test_is_binary_valid_utf8_text_is_not_binary) {
  EXPECT_TRUE(!curl::detail::is_binary(R"({"key": "value"})"));
  EXPECT_TRUE(!curl::detail::is_binary("<!DOCTYPE html>\n<html><body>Hi</body></html>"));
  EXPECT_TRUE(!curl::detail::is_binary("Plain ASCII text"));
  EXPECT_TRUE(!curl::detail::is_binary("Héllo wörld — emojis 🚀 ✓"));
}

TEST(curl_cmd, test_is_binary_empty_is_not_binary) {
  // Empty input is technically valid UTF-8 and trivially safe to filter.
  EXPECT_TRUE(!curl::detail::is_binary(""));
}

TEST(curl_cmd, test_is_binary_text_with_nul_is_not_binary) {
  // NUL is valid UTF-8 (U+0000). Unusual in HTTP responses but the
  // function honors UTF-8 strictly — caller can still filter such
  // content safely. The bug we're fixing is only invalid UTF-8 bytes.
  EXPECT_TRUE(!curl::detail::is_binary(std::string_view("text with\0embedded nul", 22)));
}
