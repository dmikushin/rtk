// Port of tests/rewrite_shell_wrapper_test.rs.
//
// One TEST(rewrite_shell_wrapper, <rust_test_name>) per `#[test]`. The Rust
// file is not gated on the platform and has no `#[cfg(windows)]` test, so
// nothing is dropped. Every test spawns the built `rtk`, so a build without the
// binary skips (rtk::test::rtk_binary_is_built()).

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"

namespace {

/// `tempfile::TempDir`: the scratch directory the helpers hand out, dropped
/// at the end of a test. Aliased as `cpp/test/integration/diff_byte_accuracy_test.cpp` does.
using rtk::core::test_isolation::TempDir;

/// `{command}` in an assertion message.
std::string context(std::string_view command) {
  return fmt::format("{}", rtk::str::debug(command));
}

/// The `rewrite` helper of the Rust file. The Rust version names its scratch
/// directory through `tempfile::tempdir()`, which is `rtk::test::tempdir()`.
rtk::Output rewrite(std::string_view command) {
  TempDir home = rtk::test::tempdir();
  return rtk::test::rtk_command()
      .args({"rewrite", command})
      .current_dir(home.path().display())
      .env("HOME", home.path().display())
      .env("XDG_CONFIG_HOME", home.path().display())
      .output()
      .expect("run rtk rewrite");
}

/// `String::from_utf8_lossy(&output.stdout)`.
std::string stdout_text(const rtk::Output& out) { return rtk::str::from_utf8_lossy(out.stdout_); }

}  // namespace

TEST(rewrite_shell_wrapper, bash_command_string_rewrites_inner_commands) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const rtk::Output output = rewrite(R"(bash -c "head foo && grep -R bar .")");

  EXPECT_EQ(output.status.code(), std::optional<int>(0));
  EXPECT_EQ(stdout_text(output), R"(bash -c "rtk read foo --head-lines 10 && rtk grep -R bar .")");
  EXPECT_TRUE(output.stderr_.empty());
}

TEST(rewrite_shell_wrapper, zsh_command_string_rewrites_inner_commands) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const rtk::Output output = rewrite("zsh -c 'git status; cargo test'");

  EXPECT_EQ(output.status.code(), std::optional<int>(0));
  EXPECT_EQ(stdout_text(output), "zsh -c 'rtk git status; rtk cargo test'");
  EXPECT_TRUE(output.stderr_.empty());
}

TEST(rewrite_shell_wrapper, fish_command_string_rewrites_portable_inner_commands) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const rtk::Output output = rewrite("fish -c 'git status; cargo test'");

  EXPECT_EQ(output.status.code(), std::optional<int>(0));
  EXPECT_EQ(stdout_text(output), "fish -c 'rtk git status; rtk cargo test'");
  EXPECT_TRUE(output.stderr_.empty());
}

TEST(rewrite_shell_wrapper, fish_specific_inner_script_passes_through) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const rtk::Output output = rewrite("fish -c 'git status; and cargo test'");

  EXPECT_EQ(output.status.code(), std::optional<int>(1));
  EXPECT_TRUE(output.stdout_.empty());
  EXPECT_TRUE(output.stderr_.empty());
}

/// `&|` and `&!` are single operators in zsh — background and disown. The
/// shared lexer reads each as two tokens, so a rewrite re-emits them spaced:
/// `cmd & | …` is a parse error there, and `cmd & ! …` negates the next
/// command, turning a failing script into a successful one. Both pass through.
TEST(rewrite_shell_wrapper, zsh_specific_inner_script_passes_through) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  for (std::string_view command : {"zsh -c 'cargo build &| tail -3'",
                                   "zsh -c 'ls &! ls /nonexistent'", "zsh -c 'ls&!ls /nonexistent'"}) {
    const rtk::Output output = rewrite(command);

    EXPECT_EQ(output.status.code(), std::optional<int>(1)) << context(command);
    EXPECT_TRUE(output.stdout_.empty()) << context(command);
    EXPECT_TRUE(output.stderr_.empty()) << context(command);
  }
}

TEST(rewrite_shell_wrapper, unsafe_inner_script_passes_through_without_output) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const rtk::Output output = rewrite("bash -c 'git status $(whoami)'");

  EXPECT_EQ(output.status.code(), std::optional<int>(1));
  EXPECT_TRUE(output.stdout_.empty());
  EXPECT_TRUE(output.stderr_.empty());
}
