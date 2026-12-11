// Tests for src/cmds/system/env_cmd.rs. The module's tests exercise the four variable
// classifiers only; `run` reads the process environment, which the classifiers do not.
#include "cmds/system/env_cmd.hpp"

#include <gtest/gtest.h>

namespace {

using rtk::cmds::system::env_cmd::detail::is_cloud_var;
using rtk::cmds::system::env_cmd::detail::is_interesting_var;
using rtk::cmds::system::env_cmd::detail::is_lang_var;
using rtk::cmds::system::env_cmd::detail::is_tool_var;

}  // namespace

TEST(env_cmd, test_is_lang_var_rust) {
  EXPECT_TRUE(is_lang_var("RUST_LOG"));
  EXPECT_TRUE(is_lang_var("CARGO_HOME"));
  EXPECT_TRUE(is_lang_var("GOPATH"));
  EXPECT_TRUE(is_lang_var("NODE_ENV"));
}

TEST(env_cmd, test_is_lang_var_negative) {
  EXPECT_FALSE(is_lang_var("HOME"));
  EXPECT_FALSE(is_lang_var("PATH"));
  EXPECT_FALSE(is_lang_var("USER"));
}

TEST(env_cmd, test_is_cloud_var) {
  EXPECT_TRUE(is_cloud_var("AWS_ACCESS_KEY_ID"));
  EXPECT_TRUE(is_cloud_var("AZURE_CLIENT_ID"));
  EXPECT_TRUE(is_cloud_var("DOCKER_HOST"));
  EXPECT_TRUE(is_cloud_var("KUBERNETES_SERVICE_HOST"));
}

TEST(env_cmd, test_is_cloud_var_negative) {
  EXPECT_FALSE(is_cloud_var("HOME"));
  EXPECT_FALSE(is_cloud_var("RUST_LOG"));
}

TEST(env_cmd, test_is_tool_var) {
  EXPECT_TRUE(is_tool_var("EDITOR"));
  EXPECT_TRUE(is_tool_var("GIT_AUTHOR_NAME"));
  EXPECT_TRUE(is_tool_var("SSH_AUTH_SOCK"));
  EXPECT_TRUE(is_tool_var("CLAUDE_API_KEY"));
}

TEST(env_cmd, test_is_interesting_var) {
  EXPECT_TRUE(is_interesting_var("HOME"));
  EXPECT_TRUE(is_interesting_var("USER"));
  EXPECT_TRUE(is_interesting_var("LANG"));
  EXPECT_TRUE(is_interesting_var("TZ"));
  EXPECT_TRUE(is_interesting_var("PWD"));
}

TEST(env_cmd, test_is_interesting_var_negative) {
  EXPECT_FALSE(is_interesting_var("RANDOM_VAR"));
  EXPECT_FALSE(is_interesting_var("MY_CUSTOM_VAR"));
}
