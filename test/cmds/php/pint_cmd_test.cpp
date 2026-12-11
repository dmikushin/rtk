// Tests for cmds/php/pint_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/php/pint_cmd.rs. Inputs, assertions and assertion messages are
// the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>
#include <vector>

#include "cmds/php/pint_cmd.hpp"
#include "compat/str.hpp"

namespace {

using rtk::cmds::php::pint_cmd::filter_pint_json;

TEST(pint_cmd, test_pint_empty_is_ok) { EXPECT_EQ(filter_pint_json(""), "pint: ok"); }

TEST(pint_cmd, test_pint_no_files_is_ok) {
  EXPECT_EQ(filter_pint_json(R"({"files":[]})"), "pint: ok");
}

TEST(pint_cmd, test_pint_single_file) {
  const std::string json =
      R"({"files":[{"name":"app/Foo.php","appliedFixers":["no_unused_imports","ordered_imports"]}]})";
  const std::string result = filter_pint_json(json);
  EXPECT_TRUE(rtk::str::contains(result, "2 changes in 1 files")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "app/Foo.php (2)")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "no_unused_imports")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "ordered_imports")) << "got: " << result;
}

TEST(pint_cmd, test_pint_current_schema_path_fixers) {
  // Pint >= ~1.14 emits path/fixers instead of name/appliedFixers.
  // Without aliases this fell back to raw output (no compression).
  const std::string json =
      R"({"result":"fail","files":[{"path":"app/Foo.php","fixers":["concat_space","ordered_imports"]}]})";
  const std::string result = filter_pint_json(json);
  EXPECT_TRUE(rtk::str::contains(result, "2 changes in 1 files")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "app/Foo.php (2)")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "concat_space")) << "got: " << result;
}

TEST(pint_cmd, test_pint_sorted_by_count_desc) {
  const std::string json = R"({"files":[
            {"name":"a.php","appliedFixers":["x"]},
            {"name":"b.php","appliedFixers":["x","y","z"]},
            {"name":"c.php","appliedFixers":["x","y"]}
        ]})";
  const std::string result = filter_pint_json(json);
  const std::optional<size_t> pos_b = rtk::str::find(result, "b.php");
  const std::optional<size_t> pos_c = rtk::str::find(result, "c.php");
  const std::optional<size_t> pos_a = rtk::str::find(result, "a.php");
  ASSERT_TRUE(pos_b.has_value());
  ASSERT_TRUE(pos_c.has_value());
  ASSERT_TRUE(pos_a.has_value());
  EXPECT_TRUE(*pos_b < *pos_c && *pos_c < *pos_a) << "got: " << result;
}

TEST(pint_cmd, test_pint_file_truncation) {
  std::vector<std::string> files;
  for (size_t i = 1; i <= 20; ++i) {
    files.push_back(fmt::format(R"({{"name":"f{}.php","appliedFixers":["x"]}})", i));
  }
  const std::string json = fmt::format(R"({{"files":[{}]}})", rtk::str::join(files, ","));
  const std::string result = filter_pint_json(json);
  EXPECT_TRUE(rtk::str::contains(result, "20 changes in 20 files")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "+5 more files")) << "got: " << result;
}

TEST(pint_cmd, test_pint_rule_truncation) {
  const std::string json =
      R"({"files":[{"name":"f.php","appliedFixers":["a","b","c","d","e","f","g"]}]})";
  const std::string result = filter_pint_json(json);
  EXPECT_TRUE(rtk::str::contains(result, "  - a\n")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "  - e\n")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "  - f\n")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "+2 more rules")) << "got: " << result;
}

TEST(pint_cmd, test_pint_file_without_fixers_key) {
  // PHP-CS-Fixer omits applied_fixers when there's nothing to report;
  // the entry must still parse rather than fall back to raw output.
  const std::string json = R"({"files":[{"name":"x.php"}]})";
  const std::string result = filter_pint_json(json);
  EXPECT_TRUE(rtk::str::contains(result, "0 changes in 1 files")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "x.php (0)")) << "got: " << result;
}

TEST(pint_cmd, test_pint_invalid_json_falls_back) {
  const std::string result = filter_pint_json("Laravel Pint v1.13.6\n\n... some text ...");
  EXPECT_FALSE(rtk::str::contains(result, "pint: ok")) << "got: " << result;
}

}  // namespace
