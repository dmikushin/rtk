// Tests for cpp/src/cmds/python/pip_cmd.cpp, translated from the `#[cfg(test)] mod tests`
// block of src/cmds/python/pip_cmd.rs.
#include "cmds/python/pip_cmd.hpp"

#include <gtest/gtest.h>

#include <string>

namespace {

using rtk::cmds::python::pip_cmd::detail::filter_pip_list;
using rtk::cmds::python::pip_cmd::detail::filter_pip_outdated;
using rtk::cmds::python::pip_cmd::detail::prog_label;

TEST(pip_cmd, test_prog_label_never_doubles_pip) {
  EXPECT_EQ(prog_label("pip"), "pip");
  EXPECT_EQ(prog_label("uv"), "uv pip");
}

TEST(pip_cmd, test_filter_pip_list) {
  const std::string output = R"([
  {"name": "requests", "version": "2.31.0"},
  {"name": "pytest", "version": "7.4.0"},
  {"name": "rich", "version": "13.0.0"}
])";

  const std::string result = filter_pip_list(output);
  EXPECT_TRUE(result.find("3 packages") != std::string::npos);
  EXPECT_TRUE(result.find("requests") != std::string::npos);
  EXPECT_TRUE(result.find("2.31.0") != std::string::npos);
  EXPECT_TRUE(result.find("pytest") != std::string::npos);
}

TEST(pip_cmd, test_filter_pip_list_empty) {
  const std::string output = "[]";
  const std::string result = filter_pip_list(output);
  EXPECT_TRUE(result.find("No packages installed") != std::string::npos);
}

TEST(pip_cmd, test_filter_pip_outdated_none) {
  const std::string output = "[]";
  const std::string result = filter_pip_outdated(output);
  EXPECT_TRUE(result.find("All packages up to date") != std::string::npos);
}

TEST(pip_cmd, test_filter_pip_outdated_some) {
  const std::string output = R"([
  {"name": "requests", "version": "2.31.0", "latest_version": "2.32.0"},
  {"name": "pytest", "version": "7.4.0", "latest_version": "8.0.0"}
])";

  const std::string result = filter_pip_outdated(output);
  EXPECT_TRUE(result.find("2 packages") != std::string::npos);
  EXPECT_TRUE(result.find("requests") != std::string::npos);
  EXPECT_TRUE(result.find("2.31.0 → 2.32.0") != std::string::npos);
  EXPECT_TRUE(result.find("pytest") != std::string::npos);
  EXPECT_TRUE(result.find("7.4.0 → 8.0.0") != std::string::npos);
}

}  // namespace
