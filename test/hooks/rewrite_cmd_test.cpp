// Ported from the `#[cfg(test)] mod tests` of src/hooks/rewrite_cmd.rs.
//
// The last three tests call `registry::rewrite_command`, whose .cpp does not
// exist yet, so this file links only once src/discover/registry.cpp does.

#include "hooks/rewrite_cmd.hpp"

#include "compat/path.hpp"
#include "discover/registry.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using rtk::hooks::rewrite_cmd::detail::tee_read_slug;

// `fn rewrite_command_no_prefixes(cmd: &str) -> Option<String>`
std::optional<std::string> rewrite_command_no_prefixes(std::string_view cmd) {
  return rtk::discover::registry::rewrite_command(cmd, {}, {});
}

}  // namespace

TEST(rewrite_cmd, test_tee_read_slug_detects_tail_hint_command) {
  const rtk::Path dir("/home/u/.local/share/rtk/tee");
  const char* cmd = "tail -n +52 /home/u/.local/share/rtk/tee/1755590000_docker-images.log";
  EXPECT_EQ(tee_read_slug(cmd, dir),
            (std::optional<std::pair<std::string, std::string>>{std::make_pair(
                std::string("docker-images"),
                std::string("/home/u/.local/share/rtk/tee/1755590000_docker-images.log"))}));
}

TEST(rewrite_cmd, test_tee_read_slug_detects_quoted_and_grep) {
  const rtk::Path dir("/home/u/.local/share/rtk/tee");
  const char* cmd = R"(grep error "/home/u/.local/share/rtk/tee/1755590000_cargo_test.log")";
  std::optional<std::pair<std::string, std::string>> found = tee_read_slug(cmd, dir);
  std::optional<std::string> slug;
  if (found) slug = found->first;
  EXPECT_EQ(slug, std::optional<std::string>("cargo_test"));
}

TEST(rewrite_cmd, test_tee_read_slug_ignores_non_readers) {
  const rtk::Path dir("/home/u/.local/share/rtk/tee");
  for (const char* cmd :
       {"rm /home/u/.local/share/rtk/tee/1755590000_x.log", "ls /home/u/.local/share/rtk/tee",
        "mv /home/u/.local/share/rtk/tee/1755590000_x.log /tmp/"}) {
    EXPECT_EQ(tee_read_slug(cmd, dir), std::nullopt) << cmd;
  }
}

TEST(rewrite_cmd, test_tee_read_slug_ignores_logs_outside_tee_dir) {
  const rtk::Path dir("/home/u/.local/share/rtk/tee");
  EXPECT_EQ(tee_read_slug("cat /var/log/app_server.log", dir), std::nullopt);
  EXPECT_EQ(tee_read_slug("tail -f ./build_1234_out.log", dir), std::nullopt);
}

TEST(rewrite_cmd, test_tee_read_slug_requires_epoch_prefix) {
  const rtk::Path dir("/home/u/.local/share/rtk/tee");
  EXPECT_EQ(tee_read_slug("cat /home/u/.local/share/rtk/tee/notes_perso.log", dir), std::nullopt);
}

TEST(rewrite_cmd, test_tee_read_slug_reader_with_absolute_path) {
  const rtk::Path dir("/home/u/.local/share/rtk/tee");
  const char* cmd = "/usr/bin/tail -n +5 /home/u/.local/share/rtk/tee/17_gh-prs.log";
  std::optional<std::pair<std::string, std::string>> found = tee_read_slug(cmd, dir);
  std::optional<std::string> slug;
  if (found) slug = found->first;
  EXPECT_EQ(slug, std::optional<std::string>("gh-prs"));
}

TEST(rewrite_cmd, test_run_supported_command_succeeds) {
  EXPECT_TRUE(rewrite_command_no_prefixes("git status").has_value());
}

TEST(rewrite_cmd, test_run_unsupported_returns_none) {
  EXPECT_FALSE(rewrite_command_no_prefixes("htop").has_value());
}

TEST(rewrite_cmd, test_run_already_rtk_returns_some) {
  EXPECT_EQ(rewrite_command_no_prefixes("rtk git status"),
            std::optional<std::string>(std::string("rtk git status")));
}
