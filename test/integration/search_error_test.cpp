// Error/exit faithfulness: rtk surfaces the engine's own stderr and propagates
// its exit code, adding nothing (no synthetic "search failed" line). An engine
// error (exit >=2) must never look like a silent no-match (#2465 / #1436).
//
// Ported from tests/search_error_test.rs, which is `#![cfg(unix)]`: kept
// unconditionally, as PORTING.md's Platform section says.
//
// The Rust `fn rtk(args)` helper cannot keep its name: a function called `rtk`
// in this namespace makes every `rtk::` qualification in the file ambiguous
// with the namespace of that name, so it is `rtk_output()` here.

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
#include "core/test_isolation.hpp"
#include "support/integration.hpp"

namespace {

// The Rust helper has no `rtk_binary_is_built()` check of its own — the Rust
// build guarantees the binary through `env!("CARGO_BIN_EXE_rtk")`. A C++ build
// restricted with RTK_ONLY has no binary at all, so every spawn test here skips
// instead of failing; the suite that runs this file builds it.
constexpr const char* kNoBinary = "rtk binary not built";

rtk::Output rtk_output(const std::vector<std::string>& args) {
  return rtk::test::rtk_command().env("LC_ALL", "C").args(args).output().expect("rtk");
}

std::optional<int> grep_exit(const std::vector<std::string>& args) {
  return rtk::test::native_command("grep")
      .env("LC_ALL", "C")
      .args(args)
      .output()
      .expect("grep")
      .status.code();
}

bool rg_available() {
  rtk::Result<rtk::Output> out = rtk::Command("rg").arg("--version").output();
  return out.is_ok() && out.value().status.success();
}

/// The `(tempfile::TempDir, String)` `write_temp` hands back.
struct TempFile {
  rtk::core::test_isolation::TempDir dir;
  std::string path;
};

TempFile write_temp(std::string_view content) {
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  rtk::Path p = d.path().join(rtk::Path("ok.txt"));
  rtk::fs::write(p, content).expect("write");
  return TempFile{std::move(d), p.display()};
}

}  // namespace

TEST(search_error, file_not_found_propagates_exit_and_surfaces_error) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const rtk::Path missing = d.path().join(rtk::Path("nope.txt"));
  const std::string m = missing.display();
  rtk::Output out = rtk_output({"grep", "fn", m});
  EXPECT_EQ(out.status.code(), grep_exit({"fn", m})) << "exit must match grep";
  const std::string stderr_text = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_text, "No such file"))
      << "the engine's error must be surfaced:\n" << stderr_text;
  EXPECT_TRUE(!rtk::str::contains(stderr_text, "search failed"))
      << "no synthetic line:\n" << stderr_text;
}

TEST(search_error, bad_regex_surfaces_error_never_silent_no_match) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempFile f = write_temp("fn alpha\n");
  rtk::Output out = rtk_output({"grep", "[", f.path});
  EXPECT_EQ(out.status.code(), std::optional<int>(2))
      << "a bad regex must propagate exit 2, not a silent exit-1 no-match";
  const std::string stderr_text = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(!stderr_text.empty()) << "the engine error must surface";
  EXPECT_TRUE(!rtk::str::contains(stderr_text, "search failed"))
      << "nothing added:\n" << stderr_text;
}

TEST(search_error, partial_match_with_error_surfaces_both) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempFile f = write_temp("fn alpha\nfn beta\n");
  rtk::core::test_isolation::TempDir d2 = rtk::test::tempdir();
  const rtk::Path missing = d2.path().join(rtk::Path("nope.txt"));
  rtk::Output out = rtk_output({"grep", "fn", f.path, missing.display()});
  EXPECT_EQ(out.status.code(), std::optional<int>(2)) << "the error exit must propagate";
  EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(out.stderr_), "No such file"))
      << "the file error must surface alongside the matches";
  EXPECT_TRUE(!out.stdout_.empty())
      << "the matches from the readable file must still be shown";
}

TEST(search_error, no_match_stays_exit_1_and_empty) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempFile f = write_temp("fn alpha\n");
  rtk::Output out = rtk_output({"grep", "zzzz_no_match", f.path});
  EXPECT_EQ(out.status.code(), std::optional<int>(1)) << "no-match is exit 1";
  EXPECT_TRUE(out.stdout_.empty() && out.stderr_.empty()) << "no-match emits nothing";
}

TEST(search_error, rg_bad_regex_surfaces_error_exit_2) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  TempFile f = write_temp("GET /objects/{path}\n");
  rtk::Output out = rtk_output({"rg", "a|{path}", f.path});
  EXPECT_EQ(out.status.code(), std::optional<int>(2))
      << "rg's regex parse error must propagate exit 2";
  EXPECT_TRUE(!rtk::str::contains(rtk::str::from_utf8_lossy(out.stderr_), "search failed"))
      << "nothing added";
}
