// End-to-end coverage for `Commands::Test` routing.
//
// `rtk test` doubles as a wrapper around a test runner and as the POSIX `test`
// utility. The unit tests in `main.rs` cover `is_native_test_expression` on its
// own; these run the binary so an inverted or removed branch in the `Commands::Test`
// arm fails here instead of shipping.
//
// Ported from tests/native_test_expression_test.rs, which is `#![cfg(unix)]`:
// kept unconditionally, as PORTING.md's Platform section says.

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "core/test_isolation.hpp"
#include "support/integration.hpp"

namespace {

using rtk::core::test_isolation::TempDir;

// The Rust test spawns `env!("CARGO_BIN_EXE_rtk")`, which the cargo build always
// produces; a C++ build restricted with RTK_ONLY has no binary, so these skip.
constexpr const char* kNoBinary = "rtk binary not built";

int32_t exit_code(const rtk::Path& cwd, const std::vector<std::string>& args) {
  rtk::Output out = rtk::test::rtk_command()
                        .env("LC_ALL", "C")
                        .env("HOME", cwd.join(rtk::Path("home")).display())
                        .args(args)
                        .current_dir(cwd.display())
                        .output()
                        .expect("spawn rtk");
  // `Option::expect` on the exit code: killed by a signal is a panic.
  return rtk::expect(out.status.code(), "rtk exited via signal");
}

TempDir fixture() {
  // `tempfile::TempDir::new()`; the other tests in the tree take
  // `test_isolation::tempdir()` (the same type, inside the suite's scratch
  // directory), which keeps this test's files out of the shared temp root.
  TempDir dir = rtk::test::tempdir();
  rtk::fs::create_dir(dir.path().join(rtk::Path("home"))).expect("create home");
  rtk::fs::create_dir(dir.path().join(rtk::Path("adir"))).expect("create adir");
  rtk::fs::write(dir.path().join(rtk::Path("afile")), "").expect("create afile");
  return dir;
}

}  // namespace

// A native expression must reach the system `test`, whose exit code is the answer.
// Routing it through the shell wrapper instead yields `sh: 0: Illegal option -d`
// and exit 2 for every one of these.
TEST(native_test_expression, native_expressions_carry_the_test_exit_code) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = fixture();
  const rtk::Path& cwd = dir.path();

  EXPECT_EQ(exit_code(cwd, {"test", "-d", "adir"}), 0);
  EXPECT_EQ(exit_code(cwd, {"test", "-d", "nodir"}), 1);
  EXPECT_EQ(exit_code(cwd, {"test", "-f", "afile"}), 0);
  EXPECT_EQ(exit_code(cwd, {"test", "-f", "nofile"}), 1);
  EXPECT_EQ(exit_code(cwd, {"test", "-e", "adir"}), 0);
}

// `!` negates, so these are the cases the shell wrapper answered backwards
// rather than loudly: it reported "not a directory" as true for a directory
// that exists, because `-d` was a missing command and `!` inverted its 127.
TEST(native_test_expression, negated_expressions_are_not_answered_backwards) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = fixture();
  const rtk::Path& cwd = dir.path();

  EXPECT_EQ(exit_code(cwd, {"test", "!", "-d", "adir"}), 1);
  EXPECT_EQ(exit_code(cwd, {"test", "!", "-d", "nodir"}), 0);
}

// `!` and `(` are shell syntax as well as `test` syntax. They mark a native
// expression only when what they apply to is one, so a command behind `!` still
// runs under the shell and keeps the exit code negation it had before.
TEST(native_test_expression, bang_before_a_command_still_runs_the_command) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = fixture();
  const rtk::Path& cwd = dir.path();

  EXPECT_EQ(exit_code(cwd, {"test", "!", "false"}), 0);
  EXPECT_EQ(exit_code(cwd, {"test", "!", "true"}), 1);
}

// Argument boundaries survive: the passthrough passes argv through, where the
// shell wrapper re-split a joined string and saw three arguments here.
TEST(native_test_expression, native_expressions_keep_argument_boundaries) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = fixture();
  rtk::fs::write(dir.path().join(rtk::Path("a file")), "").expect("create spaced file");

  EXPECT_EQ(exit_code(dir.path(), {"test", "-f", "a file"}), 0);
}

// The other direction: a command to run under the test filter still goes to the
// filter, not to the system `test`, which would reject it as too many arguments.
TEST(native_test_expression, commands_still_reach_the_test_runner) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = fixture();

  EXPECT_EQ(exit_code(dir.path(), {"test", "echo", "hello"}), 0);
}
