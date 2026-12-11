// Integration tests for the shared grep/rg compression filter: the GROUP path
// with context flags (-A/-B/-C) and the safety-net passthrough for flags (some
// grep-only like -I, some rg-only like --heading/-p) that break the NUL reparse.
//
// Ported from tests/search_compress_test.rs, which is `#![cfg(unix)]`: kept
// unconditionally, as PORTING.md's Platform section says.
//
// The Rust `fn rtk()` helper cannot keep its name: a function called `rtk` in
// this namespace makes every `rtk::` qualification in the file ambiguous with
// the namespace of that name, so it is `rtk_cmd()` here.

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

/// grep/rg messages are localized; pin the locale so assertions on engine text
/// hold in every contributor's shell.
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

/// `rtk grep` shells out to `grep`, never `rg` (`search.rs`: `Engine::Grep => "grep"`).
/// Guarding a grep-engine test on `rg_available()` makes it silently skip -- and
/// report success -- on a box without ripgrep, which is a false green.
bool grep_available() {
  rtk::Result<rtk::Output> out = rtk::Command("grep").arg("--version").output();
  return out.is_ok() && out.value().status.success();
}

/// The `(tempfile::TempDir, PathBuf)` `write_temp` hands back. A struct rather
/// than a `std::pair` so the test can read the path by name and leave the
/// directory to its destructor without an unused-binding warning.
struct TempFile {
  rtk::core::test_isolation::TempDir dir;
  rtk::Path path;
};

TempFile write_temp(std::string_view content) {
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::Path path = dir.path().join(rtk::Path("test.txt"));
  rtk::fs::write(path, content).expect("write");
  return TempFile{std::move(dir), std::move(path)};
}

/// `{:?}` of an `Option<i32>`: `Some(1)` / `None`.
std::string debug_optional_int(const std::optional<int>& value) {
  return value ? fmt::format("Some({})", *value) : std::string("None");
}

size_t count_tokens(std::string_view s) { return rtk::str::split_whitespace(s).size(); }

}  // namespace

// --- context compression (the gain win) ---

TEST(search_compress, single_file_context_shown_without_header) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!grep_available()) return;
  const std::string long_ = rtk::str::repeat("x", 120);
  const std::string content =
      fmt::format("before {0}\nMATCH {0}\nafter1 {0}\nafter2 {0}\nend {0}\n", long_);
  TempFile f = write_temp(content);
  rtk::Output out =
      rtk_cmd().args({"grep", "-A2", "MATCH", f.path.as_str()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(!rtk::str::contains(stdout_text, "matches in"))
      << "single-file search must not add a grouped header:\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "after1") &&
              rtk::str::contains(stdout_text, "after2"))
      << "after-context lines must be shown:\n" << stdout_text;
}

TEST(search_compress, after_context_uses_dash_separator_for_context_lines) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!grep_available()) return;
  TempFile f = write_temp("MATCH\nafter1\n");
  rtk::Output out =
      rtk_cmd().args({"grep", "-nA1", "MATCH", f.path.as_str()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  bool has_context_dash = false;
  for (std::string_view line : rtk::str::lines(stdout_text)) {
    if (rtk::str::contains(line, "-after1")) has_context_dash = true;
  }
  EXPECT_TRUE(has_context_dash) << "context lines must use dash separator:\n" << stdout_text;
}

TEST(search_compress, capped_single_file_shows_header) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!grep_available()) return;
  std::string filler;
  for (int i = 0; i < 40; ++i) filler += fmt::format("w{} ", i);
  std::string content;
  for (int i = 0; i < 60; ++i) content += fmt::format("foo {} {}\n", i, filler);
  TempFile f = write_temp(content);
  rtk::Output out = rtk_cmd().args({"grep", "foo", f.path.as_str()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(rtk::str::contains(stdout_text, "matches in"))
      << "header must show once capping compresses:\n" << stdout_text;
}

TEST(search_compress, true_no_match_exits_1) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!grep_available()) return;
  TempFile f = write_temp("hello world\n");
  rtk::Output out = rtk_cmd()
                        .args({"grep", "zzzz_no_match_xyz", f.path.as_str()})
                        .output()
                        .expect("rtk grep");

  EXPECT_EQ(out.status.code(), std::optional<int>(1)) << "true no-match must exit 1, not 0";
}

// --- safety net: flags that break the NUL-based reparse ---

TEST(search_compress, no_line_number_flag_produces_output_not_zero_matches) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  TempFile f = write_temp("hello world\n");
  rtk::Output out =
      rtk_cmd().args({"rg", "-N", "hello", f.path.as_str()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(!rtk::str::contains(stdout_text, "0 matches"))
      << "-N output must not be reported as '0 matches':\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "hello"))
      << "-N output must contain the matching line:\n" << stdout_text;
}

TEST(search_compress, no_filename_flag_produces_output_not_zero_matches) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!grep_available()) return;
  TempFile f = write_temp("hello world\n");
  rtk::Output out =
      rtk_cmd().args({"grep", "-I", "hello", f.path.as_str()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(!rtk::str::contains(stdout_text, "0 matches"))
      << "-I output must not be reported as '0 matches':\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "hello"))
      << "-I output must contain the matching line:\n" << stdout_text;
}

TEST(search_compress, heading_flag_produces_output_not_zero_matches) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  TempFile f = write_temp("hello world\n");
  rtk::Output out = rtk_cmd()
                        .args({"rg", "--heading", "hello", f.path.as_str()})
                        .output()
                        .expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(!rtk::str::contains(stdout_text, "0 matches"))
      << "--heading output must not be reported as '0 matches':\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "hello"))
      << "--heading output must contain the matching line:\n" << stdout_text;
}

TEST(search_compress, pretty_flag_produces_output_not_zero_matches) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  TempFile f = write_temp("hello world\n");
  rtk::Output out =
      rtk_cmd().args({"rg", "-p", "hello", f.path.as_str()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(!rtk::str::contains(stdout_text, "0 matches"))
      << "-p output must not be reported as '0 matches':\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "hello"))
      << "-p output must contain the matching line:\n" << stdout_text;
}

// --- shape flags: passthrough, no NUL leak ---

TEST(search_compress, column_flag_output_has_no_nul) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  TempFile f = write_temp("hello world\n");
  rtk::Output out =
      rtk_cmd().args({"rg", "--column", "hello", f.path.as_str()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(!rtk::str::contains(stdout_text, char32_t(0)))
      << "--column output must not contain NUL:\n" << rtk::str::debug(stdout_text);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "hello"))
      << "--column output must contain the match:\n" << stdout_text;
}

// --- token savings (the compression gain) ---

// Covers #545: grep savings are measured against the real grep output.
TEST(search_compress, bulky_grep_yields_token_savings) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available() || !grep_available()) return;
  std::string filler;
  for (int i = 0; i < 50; ++i) filler += fmt::format("word{} ", i);
  std::string content;
  for (int i = 0; i < 60; ++i) content += fmt::format("MATCH line {} {}\n", i, filler);
  TempFile f = write_temp(content);

  rtk::Output raw = rtk::test::native_command("rg")
                        .env("LC_ALL", "C")
                        .args({"-nH", "MATCH", f.path.as_str()})
                        .output()
                        .expect("rg");
  const size_t raw_tokens = count_tokens(rtk::str::from_utf8_lossy(raw.stdout_));

  rtk::Output out =
      rtk_cmd().args({"grep", "MATCH", f.path.as_str()}).output().expect("rtk grep");
  const size_t rtk_tokens = count_tokens(rtk::str::from_utf8_lossy(out.stdout_));

  const double savings =
      100.0 - (static_cast<double>(rtk_tokens) / static_cast<double>(raw_tokens) * 100.0);
  EXPECT_TRUE(savings >= 50.0) << fmt::format(
      "expected >=50% token savings, got {:.1f}% (raw={}, rtk={})", savings, raw_tokens,
      rtk_tokens);
}

// --- grep-only syntax falls back to system grep (#2543) ---

TEST(search_compress, grep_only_flags_fall_back_to_system_grep) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!grep_available()) return;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::fs::write(dir.path().join(rtk::Path("a.java")), "DRAFT in java\n").expect("write");
  rtk::fs::write(dir.path().join(rtk::Path("b.txt")), "DRAFT in text\n").expect("write");
  const std::string path = dir.path().display();

  rtk::Output out = rtk_cmd()
                        .args({"grep", "-rn", "DRAFT", "--include=*.java", path})
                        .output()
                        .expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(rtk::str::contains(stdout_text, "a.java"))
      << "--include=*.java should match the java file:\n" << stdout_text;
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "b.txt"))
      << "--include=*.java should exclude the txt file:\n" << stdout_text;
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "grep failed") &&
              !rtk::str::contains(stdout_text, "unrecognized"))
      << "rg-incompatible flag must fall back to grep, not error:\n" << stdout_text;
}

// --- never-worse guard: small greps must not cost more than plain grep ---

TEST(search_compress, small_grep_not_worse_than_plain) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!grep_available()) return;
  TempFile f = write_temp("foo\n");
  rtk::Output out = rtk_cmd().args({"grep", "foo", f.path.as_str()}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(rtk::str::trim(stdout_text) == "foo")
      << "single-file grep must equal plain `grep` (content only, no position/filename):\n"
      << stdout_text;
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "matches in"))
      << "header that costs more than raw must be dropped:\n" << stdout_text;
}

// --- a numeric pattern must not bind to rtk's removed `-l` short ---

TEST(search_compress, numeric_pattern_with_files_with_matches_flag) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!grep_available()) return;
  // The pattern MUST parse as a usize for this test to gate anything. With
  // `-l` bound to `--max-len: usize`, a non-numeric pattern makes clap fail,
  // and run_fallback then re-runs raw grep and prints the right answer -- so
  // a word pattern passes with or without the fix. A numeric pattern instead
  // binds silently: `-l 8080` sets max_len=8080, leaving the first filename
  // as the pattern and the second as the only path. No error, no fallback,
  // wrong answer.
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::fs::write(dir.path().join(rtk::Path("hit.txt")), "listen on port 8080 today\n")
      .expect("write");
  rtk::fs::write(dir.path().join(rtk::Path("miss.txt")), "nothing numeric here\n").expect("write");
  const rtk::Path hit = dir.path().join(rtk::Path("hit.txt"));
  const rtk::Path miss = dir.path().join(rtk::Path("miss.txt"));

  rtk::Output out = rtk_cmd()
                        .args({"grep", "-l", "8080", hit.as_str(), miss.as_str()})
                        .output()
                        .expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(out.status.success())
      << fmt::format("`grep -l <number>` must find the match (#2628); status={} stderr={}",
                     debug_optional_int(out.status.code()),
                     rtk::str::from_utf8_lossy(out.stderr_));
  EXPECT_TRUE(rtk::str::contains(stdout_text, "hit.txt"))
      << "-l must report the file containing 8080:\n" << stdout_text;
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "miss.txt"))
      << "-l must not report the non-matching file:\n" << stdout_text;
}

// --- #2628: rtk's own long options still bind after the short forms were removed ---

TEST(search_compress, max_len_long_option_still_binds_to_rtk) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!grep_available()) return;
  // The other half of #2628: dropping the `-l` short must not stop the long
  // form from reaching rtk's truncation. Needs a bulky match set -- a small
  // result passes through uncompressed under the never-worse-than-plain
  // guard, so a one-line file would prove nothing either way.
  std::string body;
  for (int i = 0; i < 60; ++i) body += fmt::format("MATCH {} {}\n", i, rtk::str::repeat("x", 400));
  TempFile f = write_temp(body);
  const std::string file = f.path.display();

  // Measure matched lines only. rtk's own trailer ("+N more ... [see
  // remaining: tail ...]") is fixed-width chrome that --max-len does not
  // govern, and it is the longest line in either run.
  const auto widest_match = [](const std::vector<std::string>& args) -> size_t {
    rtk::Output out = rtk_cmd().args(args).output().expect("rtk grep");
    EXPECT_TRUE(out.status.success()) << "stderr=" << rtk::str::from_utf8_lossy(out.stderr_);
    const std::string text = rtk::str::from_utf8_lossy(out.stdout_);
    size_t widest = 0;
    for (std::string_view line : rtk::str::lines(text)) {
      if (rtk::str::starts_with(line, "MATCH ")) {
        const size_t width = rtk::str::char_count(line);
        if (width > widest) widest = width;
      }
    }
    return widest;
  };

  const size_t narrow = widest_match({"grep", "--max-len", "40", "MATCH", file});
  const size_t default_ = widest_match({"grep", "MATCH", file});

  EXPECT_TRUE(narrow > 0 && default_ > 0) << "expected matched lines in both runs";
  EXPECT_TRUE(narrow < default_) << fmt::format(
      "--max-len must still bind after the short form was removed (narrow={}, default={})", narrow,
      default_);
}

// --- #2543: bundled files-with-matches cluster (-rln / -ln) lists files, not "0 matches" ---

TEST(search_compress, bundled_files_with_matches_cluster_lists_files) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!grep_available()) return;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "TODO alpha\n").expect("write");
  rtk::fs::write(dir.path().join(rtk::Path("b.txt")), "TODO beta\n").expect("write");
  rtk::fs::write(dir.path().join(rtk::Path("c.txt")), "nothing here\n").expect("write");
  const std::string path = dir.path().display();

  rtk::Output out =
      rtk_cmd().args({"grep", "-rln", "TODO", path}).output().expect("rtk grep");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(!rtk::str::contains(stdout_text, "0 matches"))
      << "-rln must list files, not report a false '0 matches' (#2543):\n" << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "a.txt") &&
              rtk::str::contains(stdout_text, "b.txt"))
      << "-rln must list every matching file:\n" << stdout_text;
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "c.txt"))
      << "-rln must not list non-matching files:\n" << stdout_text;
}

// A match inside a binary file is noise (grep prints only a "binary file matches"
// notice); skip it by default, but `-a` lets the agent opt back into the content.
TEST(search_compress, binary_match_is_skipped_unless_text_requested) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path p = dir.path().join(rtk::Path("blob.bin"));
  // `b"SECRET\x00\x01binary\xff\xfe"`: C++'s `\x` takes every hex digit it can,
  // where Rust's takes exactly two, so the literal is built in two pieces.
  std::string bytes("SECRET\0\x01", 8);
  bytes += std::string("binary\xff\xfe", 8);
  rtk::fs::write(p, bytes).expect("write");
  const std::string path = p.display();

  rtk::Output out = rtk_cmd().args({"grep", "SECRET", path}).output().expect("rtk");
  EXPECT_EQ(out.status.code(), std::optional<int>(1))
      << "binary match must be skipped as noise by default";
  EXPECT_TRUE(out.stdout_.empty()) << "no binary content by default";

  rtk::Output out_a = rtk_cmd().args({"grep", "-a", "SECRET", path}).output().expect("rtk -a");
  EXPECT_EQ(out_a.status.code(), std::optional<int>(0)) << "-a must surface the match";
  EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(out_a.stdout_), "SECRET"))
      << "-a must show the binary content";
}
