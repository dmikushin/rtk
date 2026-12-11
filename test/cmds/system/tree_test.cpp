// Tests for cmds/system/tree.cpp, translated from `#[cfg(test)] mod tests` in
// src/cmds/system/tree.rs. Inputs, assertions and assertion messages are the
// Rust ones.
#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "cmds/system/constants.hpp"
#include "cmds/system/tree.hpp"
#include "compat/str.hpp"

namespace {

using rtk::cmds::system::tree::detail::filter_tree_output;

TEST(tree, test_filter_removes_summary) {
  const std::string input =
      ".\n├── src\n│   └── main.rs\n└── Cargo.toml\n\n2 directories, 3 files\n";
  const std::string output = filter_tree_output(input);
  EXPECT_TRUE(!rtk::str::contains(output, "directories"));
  EXPECT_TRUE(!rtk::str::contains(output, "files"));
  EXPECT_TRUE(rtk::str::contains(output, "main.rs"));
  EXPECT_TRUE(rtk::str::contains(output, "Cargo.toml"));
}

TEST(tree, test_filter_preserves_structure) {
  const std::string input =
      ".\n├── src\n│   ├── main.rs\n│   └── lib.rs\n└── tests\n    └── test.rs\n";
  const std::string output = filter_tree_output(input);
  EXPECT_TRUE(rtk::str::contains(output, "├──"));
  EXPECT_TRUE(rtk::str::contains(output, "│"));
  EXPECT_TRUE(rtk::str::contains(output, "└──"));
  EXPECT_TRUE(rtk::str::contains(output, "main.rs"));
  EXPECT_TRUE(rtk::str::contains(output, "test.rs"));
}

TEST(tree, test_filter_handles_empty) {
  const std::string input = "";
  const std::string output = filter_tree_output(input);
  EXPECT_EQ(output, "\n");
}

TEST(tree, test_filter_removes_trailing_empty_lines) {
  const std::string input = ".\n├── file.txt\n\n\n";
  const std::string output = filter_tree_output(input);
  EXPECT_EQ(rtk::str::matches_count(output, "\n"), 2u);  // Root + file.txt + final newline
}

TEST(tree, test_filter_summary_variations) {
  // Test different summary formats
  const std::vector<std::pair<std::string, std::string>> inputs = {
      {".\n└── file.txt\n\n0 directories, 1 file\n", "1 file"},
      {".\n└── file.txt\n\n1 directory, 0 files\n", "1 directory"},
      {".\n└── file.txt\n\n10 directories, 25 files\n", "25 files"},
  };

  for (const auto& [input, summary_fragment] : inputs) {
    const std::string output = filter_tree_output(input);
    EXPECT_TRUE(!rtk::str::contains(output, summary_fragment))
        << "Should remove summary '" << summary_fragment << "' from output";
    EXPECT_TRUE(rtk::str::contains(output, "file.txt"))
        << "Should preserve file.txt in output";
  }
}

TEST(tree, test_noise_dirs_constant) {
  // Verify NOISE_DIRS contains expected patterns
  const auto& noise = rtk::cmds::system::constants::NOISE_DIRS;
  auto has = [&](std::string_view want) {
    return std::find(noise.begin(), noise.end(), want) != noise.end();
  };
  EXPECT_TRUE(has("node_modules"));
  EXPECT_TRUE(has(".git"));
  EXPECT_TRUE(has("target"));
  EXPECT_TRUE(has("__pycache__"));
  EXPECT_TRUE(has(".next"));
  EXPECT_TRUE(has("dist"));
  EXPECT_TRUE(has("build"));
}

}  // namespace
