// `-l` / `-L` / `--files` passthrough folds the directory prefix every path shares into a
// `<prefix> (N files)` header. Any other shape flag on top of the list leaves it verbatim.
//
// Ported from tests/search_file_list_fold_test.rs, which is `#![cfg(unix)]`: kept
// unconditionally, as PORTING.md's Platform section says.
//
// The Rust `fn rtk()` helper cannot keep its name: a function called `rtk` in
// this namespace makes every `rtk::` qualification in the file ambiguous with
// the namespace of that name, so it is `rtk_cmd()` here.

#include <gtest/gtest.h>

#include <algorithm>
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

rtk::Command rtk_cmd() {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.env("RTK_NO_TRACK", "1");
  return cmd;
}

bool rg_available() {
  rtk::Result<rtk::Output> out = rtk::Command("rg").arg("--version").output();
  return out.is_ok() && out.value().status.success();
}

/// `<root>/src/a/foo.rs`, `<root>/src/a/bar.rs`, `<root>/src/b/baz.rs` all contain `needle`;
/// `<root>/src/b/none.rs` does not.
rtk::core::test_isolation::TempDir fixture() {
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path src = dir.path().join(rtk::Path("src"));
  rtk::fs::create_dir_all(src.join(rtk::Path("a"))).unwrap();
  rtk::fs::create_dir_all(src.join(rtk::Path("b"))).unwrap();
  rtk::fs::write(src.join(rtk::Path("a/foo.rs")), "needle\n").unwrap();
  rtk::fs::write(src.join(rtk::Path("a/bar.rs")), "needle\n").unwrap();
  rtk::fs::write(src.join(rtk::Path("b/baz.rs")), "needle\n").unwrap();
  rtk::fs::write(src.join(rtk::Path("b/none.rs")), "hay\n").unwrap();
  return dir;
}

std::string src_prefix(const rtk::Path& root) { return fmt::format("{}/src/", root.display()); }

}  // namespace

TEST(search_file_list_fold, grep_l_folds_shared_prefix_into_header) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = fixture();
  const rtk::Path src = dir.path().join(rtk::Path("src"));
  rtk::Output out =
      rtk_cmd().args({"grep", "-rl", "needle", src.display()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(out.status.code(), std::optional<int>(0))
      << "stderr: " << rtk::str::from_utf8_lossy(out.stderr_);

  const std::string prefix = src_prefix(dir.path());
  const std::vector<std::string_view> all_lines = rtk::str::lines(stdout_text);
  const auto first = all_lines.begin();
  ASSERT_TRUE(first != all_lines.end()) << "header missing:\n" << stdout_text;
  EXPECT_EQ(*first, fmt::format("{} (3 files)", prefix))
      << "header must name the shared prefix and the count:\n" << stdout_text;

  std::vector<std::string> tails;
  for (auto it = std::next(first); it != all_lines.end(); ++it) tails.emplace_back(*it);
  std::sort(tails.begin(), tails.end());
  EXPECT_EQ(tails, (std::vector<std::string>{"a/bar.rs", "a/foo.rs", "b/baz.rs"})) << stdout_text;
  EXPECT_TRUE(!rtk::str::contains(stdout_text, fmt::format("{}a/", prefix)))
      << "no path may keep the folded prefix:\n" << stdout_text;
}

TEST(search_file_list_fold, grep_big_l_folds_too) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = fixture();
  const rtk::Path src = dir.path().join(rtk::Path("src"));
  rtk::Output out =
      rtk_cmd().args({"grep", "-rL", "needle", src.display()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  // Only one file lacks the needle: a single line has no prefix to fold, so the path
  // prints in full, exactly as grep printed it.
  EXPECT_EQ(rtk::str::trim_end(stdout_text), src.join(rtk::Path("b/none.rs")).display())
      << stdout_text;

  // Add a second non-matching file and the fold kicks in.
  rtk::fs::write(src.join(rtk::Path("a/none.rs")), "hay\n").unwrap();
  rtk::Output out2 =
      rtk_cmd().args({"grep", "-rL", "needle", src.display()}).output().expect("rtk grep");
  const std::string stdout_text2 = rtk::str::from_utf8_lossy(out2.stdout_);
  EXPECT_TRUE(rtk::str::starts_with(stdout_text2, fmt::format("{} (2 files)\n", src_prefix(dir.path()))))
      << stdout_text2;
}

TEST(search_file_list_fold, single_file_list_line_is_verbatim) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = fixture();
  const rtk::Path only = dir.path().join(rtk::Path("src/a/foo.rs"));
  rtk::Output out =
      rtk_cmd().args({"grep", "-l", "needle", only.display()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(rtk::str::trim_end(stdout_text), only.display()) << stdout_text;
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "files)"))
      << "no header for one line:\n" << stdout_text;
}

TEST(search_file_list_fold, null_joined_list_is_verbatim) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = fixture();
  const rtk::Path src = dir.path().join(rtk::Path("src"));
  rtk::Output out = rtk_cmd()
                        .args({"grep", "-rl", "--null", "needle", src.display()})
                        .output()
                        .expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, char32_t(0)))
      << "--null output must stay NUL-joined:\n" << rtk::str::debug(stdout_text);
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "files)"))
      << "no header under --null:\n" << rtk::str::debug(stdout_text);
  EXPECT_EQ(rtk::str::matches_count(stdout_text, src_prefix(dir.path())), 3u)
      << "every path keeps its full prefix under -Z:\n" << rtk::str::debug(stdout_text);
}

TEST(search_file_list_fold, count_with_list_is_verbatim) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = fixture();
  const rtk::Path src = dir.path().join(rtk::Path("src"));
  rtk::Output out =
      rtk_cmd().args({"grep", "-rlc", "needle", src.display()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "files)")) << "no header under -c:\n" << stdout_text;
  // GNU grep lets -l win over -c, BSD grep prints both; either way rtk forwards it as is.
  rtk::Output raw = rtk::test::native_command("grep")
                        .args({"-rlc", "needle", src.display()})
                        .output()
                        .expect("grep");
  EXPECT_EQ(stdout_text, rtk::str::from_utf8_lossy(raw.stdout_));
}

TEST(search_file_list_fold, no_match_list_exits_1_with_empty_stdout) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = fixture();
  const rtk::Path src = dir.path().join(rtk::Path("src"));
  rtk::Output out =
      rtk_cmd().args({"grep", "-rl", "absent", src.display()}).output().expect("rtk grep");
  EXPECT_EQ(out.status.code(), std::optional<int>(1));
  EXPECT_TRUE(out.stdout_.empty()) << rtk::str::debug(rtk::str::from_utf8_lossy(out.stdout_));
}

TEST(search_file_list_fold, rg_l_and_files_fold) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  rtk::core::test_isolation::TempDir dir = fixture();
  const rtk::Path src = dir.path().join(rtk::Path("src"));
  const std::string prefix = src_prefix(dir.path());

  rtk::Output out =
      rtk_cmd().args({"rg", "-l", "needle", src.display()}).output().expect("rtk rg");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::starts_with(stdout_text, fmt::format("{} (3 files)\n", prefix)))
      << stdout_text;

  rtk::Output out2 = rtk_cmd().args({"rg", "--files", src.display()}).output().expect("rtk rg");
  const std::string stdout_text2 = rtk::str::from_utf8_lossy(out2.stdout_);
  EXPECT_TRUE(rtk::str::starts_with(stdout_text2, fmt::format("{} (4 files)\n", prefix)))
      << stdout_text2;
  const std::vector<std::string_view> all_lines = rtk::str::lines(stdout_text2);
  std::vector<std::string> tails;
  for (auto it = all_lines.begin(); it != all_lines.end(); ++it) {
    if (it != all_lines.begin()) tails.emplace_back(*it);
  }
  std::sort(tails.begin(), tails.end());
  EXPECT_EQ(tails, (std::vector<std::string>{"a/bar.rs", "a/foo.rs", "b/baz.rs", "b/none.rs"}));
}

TEST(search_file_list_fold, rg_l_from_piped_stdin_is_verbatim) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  rtk::Command cmd = rtk_cmd();
  cmd.args({"rg", "-l", "needle"}).stdin(rtk::Stdio::piped()).stdout(rtk::Stdio::piped());
  rtk::Child child = cmd.spawn().expect("spawn");
  rtk::expect(child.take_stdin(), "stdin").write_all("needle\n").unwrap();
  rtk::Output out = std::move(child).wait_with_output().unwrap();
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(rtk::str::trim_end(stdout_text), "<stdin>") << stdout_text;
}
