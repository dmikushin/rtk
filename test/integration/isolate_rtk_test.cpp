// Port of tests/isolate_rtk_test.rs: a child of an isolated command, and so
// every tool an isolated rtk runs, inherits nothing from the developer's shell
// that isolation drops. A shell exports options, files to source and functions
// that change what a shell script does, and which of them it has must not
// decide a test's result.
//
// One TEST(isolate_rtk, <rust_test_name>) per `#[test]`, in the Rust file's
// order. The Rust file's `PRINT_ENVIRONMENT` and `key` have `#[cfg(windows)]`
// arms; PORTING.md drops Windows, so only the `#[cfg(not(windows))]` arm is
// kept (`env`). The lower-case Windows comparison `key` does drops with it, so
// `key` is the identity (see the comment there).

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/args.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "support/integration.hpp"

namespace {

constexpr const char* kNoBinary = "rtk binary not built";

/// A command that prints its environment as `NAME=value` lines. The Windows
/// `["cmd", "/D", "/C", "set"]` arm drops with PORTING.md's Platform section.
const std::vector<std::string> PRINT_ENVIRONMENT = {"env"};

/// A variable name as the platform compares it: Windows ignores case, and
/// that arm drops, so a name is compared as spelt.
std::string key(std::string_view name) { return std::string(name); }

/// Defined by the child itself when its environment has none: cmd.exe sets
/// `PROMPT`, and on macOS the CoreFoundation rtk links sets
/// `__CF_USER_TEXT_ENCODING`, which the printer rtk runs then inherits. The
/// `cfg!(windows)` half drops; `cfg!(target_os = "macos")` becomes
/// `#ifdef __APPLE__`.
bool defined_by_the_child(std::string_view name) {
  bool defined = false;
#if defined(__APPLE__)
  defined = defined || name == "__CF_USER_TEXT_ENCODING";
#endif
  return defined;
}

/// Runs `cmd`, which ends in printing the environment its last child gets, and
/// checks that none of what this process inherited and isolation dropped is in
/// it.
void assert_isolated(rtk::Command& cmd) {
  std::set<std::string> set;
  for (const auto& [name, value] : cmd.get_envs()) {
    if (value) set.insert(key(name));
  }
  std::set<std::string> dropped;
  // `std::env::vars_os()`: every variable this process inherited.
  for (const auto& [name, value] : rtk::env::vars()) {
    (void)value;
    const std::string k = key(name);
    if (set.find(k) == set.end()) dropped.insert(k);
  }
  // Clearing shows only if this process inherited something isolation leaves out.
  EXPECT_FALSE(dropped.empty()) << "this process inherited nothing that isolation leaves out";

  const rtk::Output out = cmd.output().expect("run the environment printer");
  EXPECT_TRUE(out.status.success()) << rtk::str::from_utf8_lossy(out.stderr_);
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  std::vector<std::pair<std::string, std::string>> child;
  for (std::string_view line : rtk::str::lines(stdout_)) {
    const std::optional<std::pair<std::string_view, std::string_view>> split =
        rtk::str::split_once(line, '=');
    if (!split) continue;
    const std::string name = key(split->first);
    if (name.empty()) continue;
    child.emplace_back(name, std::string(split->second));
  }

  // What isolation sets is there, so the printer's output is being read, and
  // rtk's data goes to the scratch directory.
  std::optional<std::string> db;
  for (const auto& [name, value] : child) {
    if (name == key("RTK_DB_PATH")) db = value;
  }
  ASSERT_TRUE(db.has_value()) << "RTK_DB_PATH missing from the child's environment";
  EXPECT_TRUE(rtk::Path(*db).starts_with(rtk::test::scratch_dir()))
      << "RTK_DB_PATH=" << rtk::str::debug(*db) << " outside "
      << rtk::test::scratch_dir().display();
  std::vector<std::string> leaked;
  for (const auto& [name, value] : child) {
    (void)value;
    if (dropped.find(name) != dropped.end() && !defined_by_the_child(name)) leaked.push_back(name);
  }
  std::sort(leaked.begin(), leaked.end());
  // `{leaked:?}`, Rust's Debug of a `Vec<String>`: `["A", "B"]`.
  std::string debug = "[";
  for (size_t i = 0; i < leaked.size(); ++i) {
    if (i != 0) debug += ", ";
    debug += rtk::str::debug(leaked[i]);
  }
  debug += "]";
  EXPECT_TRUE(leaked.empty()) << "the child inherited these from the developer's shell: " << debug;
}

/// `Command::new(PRINT_ENVIRONMENT[0])` followed by `cmd.args(&PRINT_ENVIRONMENT[1..])`.
rtk::Command print_environment_command() {
  rtk::Command cmd(PRINT_ENVIRONMENT[0]);
  for (size_t i = 1; i < PRINT_ENVIRONMENT.size(); ++i) cmd.arg(PRINT_ENVIRONMENT[i]);
  return cmd;
}

}  // namespace

TEST(isolate_rtk, an_isolated_child_inherits_nothing_isolation_drops) {
  rtk::Command cmd = print_environment_command();
  rtk::test::isolate_rtk(cmd);
  assert_isolated(cmd);
}

TEST(isolate_rtk, a_native_tool_inherits_nothing_isolation_drops) {
  rtk::Command cmd = rtk::test::native_command(PRINT_ENVIRONMENT[0]);
  for (size_t i = 1; i < PRINT_ENVIRONMENT.size(); ++i) cmd.arg(PRINT_ENVIRONMENT[i]);
  assert_isolated(cmd);
}

TEST(isolate_rtk, a_compared_git_inherits_nothing_isolation_drops) {
  rtk::Command cmd = print_environment_command();
  rtk::test::isolate_git(cmd);
  assert_isolated(cmd);
}

/// A test that isolates the git rtk runs as it does its own still gets rtk's data pinned.
TEST(isolate_rtk, an_rtk_command_isolated_for_git_keeps_its_data_pinned) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("proxy").args(PRINT_ENVIRONMENT);
  rtk::test::isolate_git(cmd);
  assert_isolated(cmd);
}

TEST(isolate_rtk, a_tool_rtk_runs_inherits_nothing_isolation_drops) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("proxy").args(PRINT_ENVIRONMENT);
  assert_isolated(cmd);
}
