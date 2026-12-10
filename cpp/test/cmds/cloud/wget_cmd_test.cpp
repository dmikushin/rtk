// Tests for cpp/src/cmds/cloud/wget_cmd.cpp, ported from `#[cfg(test)] mod tests`
// in src/cmds/cloud/wget_cmd.rs.
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "cmds/cloud/wget_cmd.hpp"
#include "compat/str.hpp"

namespace wget = rtk::cmds::cloud::wget_cmd;

TEST(wget_cmd, test_compact_url_strips_protocol) {
  EXPECT_EQ(wget::detail::compact_url("https://example.com/file.zip"), "example.com/file.zip");
  EXPECT_EQ(wget::detail::compact_url("http://example.com/file.zip"), "example.com/file.zip");
}

TEST(wget_cmd, test_compact_url_truncates_long_url) {
  const std::string lng =
      "https://example.com/very/long/path/that/exceeds/fifty/characters/file.zip";
  std::string result = wget::detail::compact_url(lng);
  EXPECT_TRUE(rtk::str::contains(result, "...")) << "Long URL should be truncated with ...";
  EXPECT_LT(result.size(), lng.size());
}

TEST(wget_cmd, test_compact_url_short_unchanged) {
  const std::string short_url = "https://x.com/f";
  EXPECT_EQ(wget::detail::compact_url(short_url), "x.com/f");
}

TEST(wget_cmd, test_format_size_zero) { EXPECT_EQ(wget::detail::format_size(0), "?"); }

TEST(wget_cmd, test_format_size_bytes) { EXPECT_EQ(wget::detail::format_size(512), "512B"); }

TEST(wget_cmd, test_format_size_kilobytes) {
  std::string result = wget::detail::format_size(2048);
  EXPECT_TRUE(rtk::str::ends_with(result, "KB")) << "Expected KB, got " << result;
}

TEST(wget_cmd, test_format_size_megabytes) {
  std::string result = wget::detail::format_size(2 * 1024 * 1024);
  EXPECT_TRUE(rtk::str::ends_with(result, "MB")) << "Expected MB, got " << result;
}

TEST(wget_cmd, test_parse_error_404) {
  EXPECT_EQ(wget::detail::parse_error("HTTP request failed: 404", ""), "404 Not Found");
}

TEST(wget_cmd, test_parse_error_dns) {
  EXPECT_EQ(wget::detail::parse_error("unable to resolve host example.com", ""),
            "DNS lookup failed");
}

TEST(wget_cmd, test_parse_error_ssl) {
  EXPECT_EQ(wget::detail::parse_error("SSL certificate verification failed", ""),
            "SSL/TLS error");
}

TEST(wget_cmd, test_parse_error_unknown) {
  EXPECT_EQ(wget::detail::parse_error("", ""), "Unknown error");
}

TEST(wget_cmd, test_truncate_line_short) {
  EXPECT_EQ(wget::detail::truncate_line("hello", 10), "hello");
}

TEST(wget_cmd, test_truncate_line_exact) {
  EXPECT_EQ(wget::detail::truncate_line("hello", 5), "hello");
}

TEST(wget_cmd, test_truncate_line_long) {
  std::string result = wget::detail::truncate_line("hello world this is long", 10);
  EXPECT_TRUE(rtk::str::ends_with(result, "..."));
  EXPECT_LE(result.size(), 10u);
}

TEST(wget_cmd, test_extract_filename_from_output_flag) {
  const std::vector<std::string> args = {"-O", "myfile.zip"};
  EXPECT_EQ(wget::detail::extract_filename_from_output("", "https://example.com/x", args),
            "myfile.zip");
}

TEST(wget_cmd, test_extract_filename_from_url_fallback) {
  std::string result =
      wget::detail::extract_filename_from_output("", "https://example.com/file.tar.gz", {});
  EXPECT_EQ(result, "file.tar.gz");
}

TEST(wget_cmd, test_extract_filename_empty_url_fallback) {
  std::string result = wget::detail::extract_filename_from_output("", "https://example.com/", {});
  EXPECT_EQ(result, "index.html");
}
