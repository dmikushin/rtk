// Port of tests/gain_failures_project_test.rs.
//
// Integration tests: `rtk gain --failures --project` CLI wiring.
//
// Unit tests in `analytics::gain` exercise `render_failures` directly, but
// `gain::run` must also forward `project_scope` into `show_failures`.

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"

namespace {

std::vector<std::pair<std::string, std::string>> isolating_env(const rtk::Path& home) {
  return {
      {"HOME", home.as_str()},
      {"RTK_DB_PATH", home.join(rtk::Path("rtk.db")).as_str()},
      {"XDG_CONFIG_HOME", home.join(rtk::Path(".config")).as_str()},
      {"XDG_DATA_HOME", home.join(rtk::Path(".local")).join(rtk::Path("share")).as_str()},
  };
}

rtk::Output run_rtk(const std::vector<std::string>& args, const rtk::Path& cwd, const rtk::Path& home) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.args(args).current_dir(cwd.as_str());
  for (const auto& [name, value] : isolating_env(home)) cmd.env(name, value);
  cmd.env("LC_ALL", "C");
  return cmd.output().expect("spawn rtk");
}

TEST(gain_failures_project_test, test_gain_failures_project_cli_scoping) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto tmp = rtk::test::tempdir();
  const rtk::Path home = tmp.path().join(rtk::Path("home"));
  const rtk::Path proj_a = tmp.path().join(rtk::Path("proj_a"));
  const rtk::Path proj_a_sub = proj_a.join(rtk::Path("sub"));
  const rtk::Path proj_b_sub = tmp.path().join(rtk::Path("proj_b")).join(rtk::Path("sub"));
  const rtk::Path empty_dir = tmp.path().join(rtk::Path("empty"));
  for (const rtk::Path* dir : {&home, &proj_a, &proj_a_sub, &proj_b_sub, &empty_dir}) {
    rtk::fs::create_dir_all(*dir).expect("create test dir");
  }

  // Record one parse failure in each directory through the CLI binary.
  for (const auto& [dir, cmd_name] :
       std::vector<std::pair<rtk::Path, std::string>>{
           {proj_a, "nonexistent_cmd_a"},
           {proj_a_sub, "nonexistent_cmd_a_sub"},
           {proj_b_sub, "nonexistent_cmd_b_sub"},
       }) {
    const rtk::Output out = run_rtk({cmd_name}, dir, home);
    EXPECT_FALSE(out.status.success())
        << "missing binary " << cmd_name << " should exit nonzero";
  }

  // Unscoped view lists all three projects with distinct full-path labels.
  const rtk::Output unscoped = run_rtk({"gain", "--failures"}, proj_a, home);
  EXPECT_TRUE(unscoped.status.success());
  const std::string unscoped_out = rtk::str::from_utf8_lossy(unscoped.stdout_);
  EXPECT_TRUE(rtk::str::contains(unscoped_out, "RTK Parse Failures\n"))
      << "expected unscoped title: " << unscoped_out;
  EXPECT_FALSE(rtk::str::contains(unscoped_out, "Scope:"))
      << "unscoped view must not print Scope: " << unscoped_out;
  EXPECT_TRUE(rtk::str::contains(unscoped_out, "nonexistent_cmd_a"));
  EXPECT_TRUE(rtk::str::contains(unscoped_out, "nonexistent_cmd_a_sub"));
  EXPECT_TRUE(rtk::str::contains(unscoped_out, "nonexistent_cmd_b_sub"));

  // Scoped view from proj_a includes proj_a and proj_a/sub, excludes proj_b/sub.
  const rtk::Output scoped = run_rtk({"gain", "--failures", "--project"}, proj_a, home);
  EXPECT_TRUE(scoped.status.success());
  const std::string scoped_out = rtk::str::from_utf8_lossy(scoped.stdout_);
  EXPECT_TRUE(rtk::str::contains(scoped_out, "RTK Parse Failures (Project Scope)"))
      << "expected scoped title: " << scoped_out;
  EXPECT_TRUE(rtk::str::contains(scoped_out, "Scope:"))
      << "expected Scope line: " << scoped_out;
  EXPECT_FALSE(rtk::str::contains(scoped_out, "nonexistent_cmd_b_sub"))
      << "sibling project must be excluded: " << scoped_out;
  std::optional<std::string_view> sub_line;
  for (std::string_view line : rtk::str::lines(scoped_out)) {
    if (rtk::str::contains(line, "[FAIL]") && rtk::str::contains(line, "nonexistent_cmd_a_sub")) {
      sub_line = line;
      break;
    }
  }
  ASSERT_TRUE(sub_line.has_value()) << "subdir row present";
  EXPECT_TRUE(rtk::str::contains(*sub_line, "(sub)"))
      << "subdir row must carry (sub) label: " << *sub_line;
  std::optional<std::string_view> root_line;
  for (std::string_view line : rtk::str::lines(scoped_out)) {
    if (rtk::str::contains(line, "[FAIL]") && rtk::str::contains(line, "nonexistent_cmd_a") &&
        !rtk::str::contains(line, "nonexistent_cmd_a_sub")) {
      root_line = line;
      break;
    }
  }
  ASSERT_TRUE(root_line.has_value()) << "root row present";
  EXPECT_FALSE(rtk::str::contains(*root_line, '('))
      << "scope root row must not carry a label: " << *root_line;

  // Scoped view from a directory with no failures prints the scoped empty message.
  const rtk::Output empty = run_rtk({"gain", "--failures", "--project"}, empty_dir, home);
  EXPECT_TRUE(empty.status.success());
  EXPECT_EQ(rtk::str::from_utf8_lossy(empty.stdout_),
            std::string("No parse failures recorded for this project.\n"));
}

}  // namespace
