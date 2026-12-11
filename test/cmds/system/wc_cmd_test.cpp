// Port of the `#[cfg(test)] mod tests` block of src/cmds/system/wc_cmd.rs.

#include "cmds/system/wc_cmd.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using rtk::cmds::system::wc_cmd::detail::detect_mode;
using rtk::cmds::system::wc_cmd::detail::filter_wc_output;
using rtk::cmds::system::wc_cmd::detail::find_common_prefix;
using rtk::cmds::system::wc_cmd::WcMode;

std::vector<std::string_view> views(const std::vector<std::string>& owned) {
  std::vector<std::string_view> out;
  out.reserve(owned.size());
  for (const auto& s : owned) out.push_back(s);
  return out;
}

TEST(wc_cmd, test_single_file_full) {
  std::string_view raw = "      30      96     978 scripts/find_duplicate_attrs.py\n";
  std::string result = filter_wc_output(raw, WcMode::Full);
  EXPECT_EQ(result, "30L 96W 978B");
}

TEST(wc_cmd, test_single_file_lines_only) {
  std::string_view raw = "      30 scripts/find_duplicate_attrs.py\n";
  std::string result = filter_wc_output(raw, WcMode::Lines);
  EXPECT_EQ(result, "30");
}

TEST(wc_cmd, test_single_file_words_only) {
  std::string_view raw = "      96 scripts/find_duplicate_attrs.py\n";
  std::string result = filter_wc_output(raw, WcMode::Words);
  EXPECT_EQ(result, "96");
}

TEST(wc_cmd, test_stdin_full) {
  std::string_view raw = "      30      96     978\n";
  std::string result = filter_wc_output(raw, WcMode::Full);
  EXPECT_EQ(result, "30L 96W 978B");
}

TEST(wc_cmd, test_stdin_lines) {
  std::string_view raw = "      30\n";
  std::string result = filter_wc_output(raw, WcMode::Lines);
  EXPECT_EQ(result, "30");
}

TEST(wc_cmd, test_multi_file_lines) {
  std::string_view raw = "      30 src/main.rs\n      50 src/lib.rs\n      80 total\n";
  std::string result = filter_wc_output(raw, WcMode::Lines);
  EXPECT_EQ(result, "30 main.rs\n50 lib.rs\nΣ 80");
}

TEST(wc_cmd, test_multi_file_full) {
  std::string_view raw =
      "      30      96     978 src/main.rs\n      50     120    1500 src/lib.rs\n      80     "
      "216    2478 total\n";
  std::string result = filter_wc_output(raw, WcMode::Full);
  EXPECT_EQ(result, "30L 96W 978B main.rs\n50L 120W 1500B lib.rs\nΣ 80L 216W 2478B");
}

TEST(wc_cmd, test_detect_mode_full) {
  std::vector<std::string> args = {"file.py"};
  EXPECT_EQ(detect_mode(args), WcMode::Full);
}

TEST(wc_cmd, test_detect_mode_lines) {
  std::vector<std::string> args = {"-l", "file.py"};
  EXPECT_EQ(detect_mode(args), WcMode::Lines);
}

TEST(wc_cmd, test_detect_mode_mixed) {
  std::vector<std::string> args = {"-lw", "file.py"};
  EXPECT_EQ(detect_mode(args), WcMode::Mixed);
}

TEST(wc_cmd, test_detect_mode_separate_flags) {
  std::vector<std::string> args = {"-l", "-w", "file.py"};
  EXPECT_EQ(detect_mode(args), WcMode::Mixed);
}

TEST(wc_cmd, test_common_prefix) {
  std::vector<std::string> owned = {"src/main.rs", "src/lib.rs", "src/utils.rs"};
  std::vector<std::string_view> paths = views(owned);
  EXPECT_EQ(find_common_prefix(paths), "src/");
}

TEST(wc_cmd, test_no_common_prefix) {
  std::vector<std::string> owned = {"main.rs", "lib.rs"};
  std::vector<std::string_view> paths = views(owned);
  EXPECT_EQ(find_common_prefix(paths), "");
}

TEST(wc_cmd, test_deep_common_prefix) {
  std::vector<std::string> owned = {"src/cmd/wc.rs", "src/cmd/ls.rs"};
  std::vector<std::string_view> paths = views(owned);
  EXPECT_EQ(find_common_prefix(paths), "src/cmd/");
}

TEST(wc_cmd, test_empty) {
  std::string_view raw = "";
  std::string result = filter_wc_output(raw, WcMode::Full);
  EXPECT_EQ(result, "");
}

}  // namespace
