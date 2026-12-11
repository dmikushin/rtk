// Regressions from the #2333 grep overhaul: -A/-B/-C must keep context lines,
// -c/-o must not leak ripgrep's NUL separator.
//
// Ported from tests/grep_context_test.rs, which is `#![cfg(unix)]`: kept
// unconditionally, as PORTING.md's Platform section says.
//
// The Rust `fn rtk()` helper cannot keep its name: a function called `rtk` in
// this namespace makes every `rtk::` qualification in the file ambiguous with
// the namespace of that name, so it is `rtk_cmd()` here.

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "support/integration.hpp"

namespace {

// The Rust helper has no `rtk_binary_is_built()` check of its own — the Rust
// build guarantees the binary through `env!("CARGO_BIN_EXE_rtk")`. A C++ build
// restricted with RTK_ONLY has no binary at all, so every spawn test here skips
// instead of failing; the suite that runs this file builds it.
constexpr const char* kNoBinary = "rtk binary not built";

/// grep/rg messages are localized; pin the locale so assertions on engine
/// text hold in every contributor's shell.
rtk::Command rtk_cmd() {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.env("LC_ALL", "C");
  return cmd;
}

bool rg_available() {
  // `Command::new("rg").env("LC_ALL", "C").arg("--version")`: not isolated, the
  // question is only whether this machine has rg.
  rtk::Result<rtk::Output> out = rtk::Command("rg").env("LC_ALL", "C").arg("--version").output();
  return out.is_ok() && out.value().status.success();
}

}  // namespace

TEST(grep_context, after_context_lines_are_shown) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path f = dir.path().join(rtk::Path("ctx.txt"));
  rtk::fs::write(f, "before1\nbefore2\nMATCHME\nafter1\nafter2\nafter3\n").unwrap();
  rtk::Output out =
      rtk_cmd().args({"grep", "-A2", "MATCHME", f.display()}).output().unwrap();
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "after1"))
      << "missing after-context line 1:\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "after2"))
      << "missing after-context line 2:\n" << stdout_text;
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "after3"))
      << "leaked beyond -A2:\n" << stdout_text;
}

TEST(grep_context, before_context_lines_are_shown) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path f = dir.path().join(rtk::Path("ctx.txt"));
  rtk::fs::write(f, "before1\nbefore2\nMATCHME\nafter1\n").unwrap();
  rtk::Output out = rtk_cmd().args({"grep", "-B1", "MATCHME", f.display()}).output().unwrap();
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "before2"))
      << "missing before-context line:\n" << stdout_text;
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "before1"))
      << "leaked beyond -B1:\n" << stdout_text;
}

TEST(grep_context, count_output_has_no_nul_separator) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path f = dir.path().join(rtk::Path("nul.txt"));
  rtk::fs::write(f, "TODO one\nnope\nTODO two\n").unwrap();
  rtk::Output out = rtk_cmd().args({"grep", "-c", "TODO", f.display()}).output().unwrap();
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(!rtk::str::contains(stdout_text, char32_t(0)))
      << "NUL leaked into -c output: " << rtk::str::debug(stdout_text);
  EXPECT_TRUE(rtk::str::contains(stdout_text, U'2'))
      << "count missing from -c output: " << rtk::str::debug(stdout_text);
}

TEST(grep_context, group_separator_between_non_adjacent_matches) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path f = dir.path().join(rtk::Path("sep.txt"));
  rtk::fs::write(f,
                 "alpha match here\nfiller 1\nfiller 2\nfiller 3\nfiller 4\nfiller 5\nbeta "
                 "match here\n")
      .unwrap();

  rtk::Output out = rtk_cmd().args({"grep", "-A1", "match", f.display()}).output().unwrap();
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(rtk::str::contains(stdout_text, "--"))
      << "missing group separator between non-adjacent match blocks:\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "alpha match here"))
      << "first match must be present:\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "beta match here"))
      << "second match must be present:\n" << stdout_text;
}

TEST(grep_context, no_separator_without_context_flag) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path f = dir.path().join(rtk::Path("nosep.txt"));
  rtk::fs::write(f, "match line 1\nfiller\nfiller\nfiller\nmatch line 2\nfiller\nfiller\nmatch line 3\n")
      .unwrap();

  rtk::Output out = rtk_cmd().args({"grep", "-n", "match", f.display()}).output().unwrap();
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(!rtk::str::contains(stdout_text, "--"))
      << "plain grep without -A/-B/-C must not insert -- separators:\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "match line 1"))
      << "first match must be present:\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "match line 3"))
      << "third match must be present:\n" << stdout_text;
}

TEST(grep_context, only_matching_output_has_no_nul_separator) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path f = dir.path().join(rtk::Path("nul.txt"));
  rtk::fs::write(f, "TODO one\nnope\nTODO two\n").unwrap();
  rtk::Output out = rtk_cmd().args({"grep", "-o", "TODO", f.display()}).output().unwrap();
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(!rtk::str::contains(stdout_text, char32_t(0)))
      << "NUL leaked into -o output: " << rtk::str::debug(stdout_text);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "TODO"))
      << "match missing from -o output: " << rtk::str::debug(stdout_text);
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "1:TODO"))
      << "line-number prefix leaked into -o output: " << rtk::str::debug(stdout_text);
}
