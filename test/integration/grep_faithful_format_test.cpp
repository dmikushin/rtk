// For un-capped searches `rtk grep X` must be byte-identical to `grep X`.
// Every scenario runs twice, with and without `-n`, so both the presence and
// the absence of the line number are pinned: grep prints one only when asked,
// and the filename only when it would itself. Covers content and regex edge
// cases (colons, digits, shell metachars, unicode, colon-in-path) that must
// never be misparsed.
//
// Ported from tests/grep_faithful_format_test.rs, which is `#![cfg(unix)]`:
// kept unconditionally, as PORTING.md's Platform section says.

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

std::pair<std::string, std::optional<int>> rtk_grep(const std::vector<std::string>& args) {
  std::vector<std::string> a{"grep"};
  a.insert(a.end(), args.begin(), args.end());
  rtk::Output out = rtk::test::rtk_command().args(a).output().expect("rtk");
  return {rtk::str::from_utf8_lossy(out.stdout_), out.status.code()};
}

std::pair<std::string, std::optional<int>> grep_plain(const std::vector<std::string>& args) {
  rtk::Output out = rtk::test::native_command("grep").args(args).output().expect("grep");
  return {rtk::str::from_utf8_lossy(out.stdout_), out.status.code()};
}

/// `{:?}` of a slice of arguments, as Rust's `{args:?}` prints it.
std::string debug_args(const std::vector<std::string>& args) {
  std::string out = "[";
  for (size_t i = 0; i < args.size(); ++i) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(args[i]);
  }
  out += "]";
  return out;
}

void assert_eq_grep(const std::vector<std::string>& args) {
  auto [rtk_out, rc] = rtk_grep(args);
  auto [grep_out, gc] = grep_plain(args);
  EXPECT_EQ(rtk_out, grep_out) << "stdout mismatch for " << debug_args(args);
  EXPECT_EQ(rc, gc) << "exit code mismatch for " << debug_args(args);
}

void assert_eq_grep_with_and_without_n(const std::vector<std::string>& args) {
  assert_eq_grep(args);
  std::vector<std::string> with_n{"-n"};
  with_n.insert(with_n.end(), args.begin(), args.end());
  assert_eq_grep(with_n);
}

/// A file list (`-l`/`-L`) is the one passthrough RTK reshapes: when two or more paths share
/// a directory, that prefix is folded into a `<prefix> (N files)` header. Rebuild the paths
/// from the header and require the result to equal grep's list, path for path and in order;
/// with fewer than two paths there is no header and the output must be byte-identical.
void assert_eq_grep_file_list(const std::vector<std::string>& args) {
  auto [rtk_out, rc] = rtk_grep(args);
  auto [grep_out, gc] = grep_plain(args);
  EXPECT_EQ(rc, gc) << "exit code mismatch for " << debug_args(args);
  const std::vector<std::string_view> lines = rtk::str::lines(rtk_out);
  std::string unfolded = rtk_out;
  // `rtk.lines().next().and_then(|h| h.strip_suffix(" files)"))`
  if (!lines.empty()) {
    const std::optional<std::string_view> head = rtk::str::strip_suffix(lines[0], " files)");
    if (head) {
      // `head.rsplit_once(" (")`: the prefix, and the count.
      const std::optional<std::pair<std::string_view, std::string_view>> split =
          rtk::str::rsplit_once(*head, " (");
      if (!split) {
        ADD_FAILURE() << "header shape for " << debug_args(args);
        return;
      }
      const std::string prefix(split->first);
      const std::optional<size_t> n = rtk::str::parse<size_t>(split->second);
      ASSERT_TRUE(n.has_value()) << "count for " << debug_args(args);
      const size_t tail_count = lines.size() - 1;
      EXPECT_EQ(tail_count, *n) << "count for " << debug_args(args);
      unfolded.clear();
      for (size_t i = 1; i < lines.size(); ++i) {
        unfolded += fmt::format("{}{}\n", prefix, lines[i]);
      }
    }
  }
  EXPECT_EQ(unfolded, grep_out)
      << "file list mismatch for " << debug_args(args) << ":\n" << rtk_out;
}

std::string write(const rtk::Path& dir, std::string_view name, std::string_view body) {
  const rtk::Path p = dir.join(rtk::Path(name));
  rtk::fs::write(p, body).expect("write");
  return p.display();
}

}  // namespace

TEST(grep_faithful_format, single_multi_recursive_and_h_match_grep) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f1 = write(d.path(), "f1.txt", "apple\nzebra apple\nbanana\n");
  const std::string f2 = write(d.path(), "f2.txt", "apricot\n");
  assert_eq_grep_with_and_without_n({"apple", f1});  // single: no filename
  assert_eq_grep_with_and_without_n({"a", f1, f2});  // multi: filename
  assert_eq_grep_with_and_without_n({"-H", "apple", f1});  // -H forces filename
  assert_eq_grep_with_and_without_n({"-r", "a", d.path().display()});
}

TEST(grep_faithful_format, directory_action_after_recursion_keeps_the_filename) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f = write(d.path(), "f1.txt", "apple\nzebra apple\nbanana\n");
  auto [recursive, recursive_code] = rtk_grep({"-rn", "apple", f});
  (void)recursive_code;  // `let (recursive, _)`
  EXPECT_EQ(recursive, fmt::format("{}:1:apple\n{}:2:zebra apple\n", f, f));
  for (const std::vector<std::string>& flags :
       std::vector<std::vector<std::string>>{
           {"-rn", "-d", "read"},
           {"-rn", "-d", "skip"},
           {"-rnd", "read"},
           {"-Rn", "--directories=skip"},
           {"-n", "-d", "recurse", "-d", "read"},
       }) {
    std::vector<std::string> args = flags;
    args.push_back("apple");
    args.push_back(f);
    auto [out, code] = rtk_grep(args);
    EXPECT_EQ(out, recursive) << "stdout for " << debug_args(args);
    EXPECT_EQ(code, std::optional<int>(0)) << "exit code for " << debug_args(args);
  }
}

TEST(grep_faithful_format, no_match_matches_grep) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f = write(d.path(), "f.txt", "hello\n");
  assert_eq_grep_with_and_without_n({"zzz_no_match_xyz", f});  // empty stdout, exit 1
}

TEST(grep_faithful_format, nasty_content_is_not_misparsed) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f = write(d.path(), "n.txt",
                              "12:34 looks like a line number\n"
                              "a::b::c ClassRegistry::init('x')\n"
                              "port :8080: here\n"
                              "$(rm -rf /) `whoami` && echo\n"
                              "\u4e2d\u6587 \u30c6\u30b9\u30c8 \u0645\u0631\u062d\u0628\u0627\n");
  assert_eq_grep_with_and_without_n({":", f});
  assert_eq_grep_with_and_without_n({"ClassRegistry", f});
  assert_eq_grep_with_and_without_n({"\u4e2d\u6587", f});
  assert_eq_grep_with_and_without_n({"whoami", f});
}

TEST(grep_faithful_format, regex_metacharacters_match_grep) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f = write(d.path(), "r.txt", "a.b\naxb\nfoo.bar\n[x]\n");
  assert_eq_grep_with_and_without_n({"a.b", f});  // . is any-char
  assert_eq_grep_with_and_without_n({"-F", "a.b", f});  // fixed-string
  assert_eq_grep_with_and_without_n({"^foo", f});  // anchor
  assert_eq_grep_with_and_without_n({"-E", "ax?b", f});  // ERE
}

TEST(grep_faithful_format, context_flags_match_grep) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f = write(d.path(), "c.txt", "x\nMATCH\ny\nz\n");
  assert_eq_grep_with_and_without_n({"-A1", "MATCH", f});
  assert_eq_grep_with_and_without_n({"-B1", "MATCH", f});
  assert_eq_grep_with_and_without_n({"-C1", "MATCH", f});
}

TEST(grep_faithful_format, context_group_separator_matches_grep) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f = write(d.path(), "sep.txt", "match A\nfill1\nfill2\nfill3\nmatch B\n");
  assert_eq_grep_with_and_without_n({"-A1", "match", f});
}

// #1436: a single-file `-n` search with `::` content and a BRE pattern with
// literal `()` must equal grep exactly — no broadened matches, and no synthetic
// `[file]` bucket from splitting on `::`.
TEST(grep_faithful_format, issue_1436_colons_and_literal_parens) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f = write(
      d.path(), "shell.php",
      "use Util\\ClassRegistry;\nclass Foo {\n    public function run() {\n        $this->m = "
      "ClassRegistry::init('Collections.QueueProcess');\n        try {\n            deleteRow($id);\n"
      "            $this->delete();\n        } catch (\\Exception $e) {\n        } finally {}\n    }\n"
      "    private function delete() {}\n}\n");
  assert_eq_grep_with_and_without_n(
      {"private function delete\\|try\\|catch\\|finally\\|delete()", f});
  assert_eq_grep_with_and_without_n({"init", f});  // ClassRegistry::init must stay one intact line
}

// #1436 (comments): a leading `^` anchor must stay scoped to the given file
// (tenequm), and a line ending in `:` (Python `if x:`) must keep full content
// (BTCAlchemist).
TEST(grep_faithful_format, issue_1436_anchor_scope_and_trailing_colon) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f = write(d.path(), "code.rs", "pub fn a\nprivate b\npub fn c\n");
  const std::string py = write(d.path(), "t.py", "x = 1\nif crypto >= MAX_CRYPTO:\nclass Foo:\n");
  assert_eq_grep_with_and_without_n({"^pub", f});  // anchored pattern must not escape the path
  assert_eq_grep_with_and_without_n({"MAX_CRYPTO", py});  // trailing-colon line kept intact
  assert_eq_grep_with_and_without_n({"class", py});
}

TEST(grep_faithful_format, colon_in_filename_matches_grep) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f1 = write(d.path(), "weird:name.txt", "hit\n");
  const std::string f2 = write(d.path(), "other.txt", "hit\n");
  assert_eq_grep_with_and_without_n({"hit", f1, f2});  // colon in a path must not fool the parser
}

TEST(grep_faithful_format, case_insensitive_and_invert_match_grep) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f = write(d.path(), "i.txt", "Apple\nbanana\nAPPLE\n");
  assert_eq_grep_with_and_without_n({"-i", "apple", f});
  assert_eq_grep_with_and_without_n({"-v", "apple", f});
}

TEST(grep_faithful_format, piped_stdin_matches_grep) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string input = "apple\nzebra\napple pie\n";
  // `let feed = |cmd: &mut Command| { .. }`
  const auto feed = [&input](rtk::Command& cmd) -> std::string {
    cmd.stdin(rtk::Stdio::piped()).stdout(rtk::Stdio::piped()).stderr(rtk::Stdio::piped());
    rtk::Child c = cmd.spawn().expect("spawn");
    rtk::expect(c.take_stdin(), "stdin").write_all(input).unwrap();
    return rtk::str::from_utf8_lossy(std::move(c).wait_with_output().unwrap().stdout_);
  };
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{{"apple"}, {"-n", "apple"}}) {
    std::vector<std::string> rtk_args{"grep"};
    rtk_args.insert(rtk_args.end(), args.begin(), args.end());
    rtk::Command rtk_line = rtk::test::rtk_command();
    rtk_line.args(rtk_args);
    const std::string rtk_out = feed(rtk_line);
    rtk::Command grep_line = rtk::test::native_command("grep");
    grep_line.args(args);
    const std::string grep_out = feed(grep_line);
    EXPECT_EQ(rtk_out, grep_out) << "piped stdin mismatch for " << debug_args(args);
  }
}

// Regression: `-m` is GNU grep's --max-count (stop after N matches), not RTK's
// --max display cap. RTK must forward `-m N` to grep so the scan actually stops
// at N — i.e. `rtk grep -m N` equals `grep -m N` (checked with and without -n).
// Covers `-m` leading and trailing. With the short bound to --max, `-m` was
// swallowed and never reached grep, so the output diverged.
TEST(grep_faithful_format, dash_m_max_count_matches_grep_n) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f = write(d.path(), "m.txt", "hit1\nhit2\nhit3\nhit4\nhit5\n");
  assert_eq_grep_with_and_without_n({"-m", "2", "hit", f});  // -m leading
  assert_eq_grep_with_and_without_n({"hit", f, "-m", "3"});  // -m trailing
  assert_eq_grep_with_and_without_n({"-m", "9", "hit", f});  // N >= total: no truncation, all 5
}

// `--max-count` is per file, so the multi-file case is the one that motivates the
// fix: each file must be independently capped and the grouped output must still
// equal `grep -m N` (with and without -n).
TEST(grep_faithful_format, dash_m_max_count_is_per_file_like_grep_n) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f1 = write(d.path(), "a.txt", "hit\nhit\nhit\n");
  const std::string f2 = write(d.path(), "b.txt", "hit\nhit\nhit\n");
  assert_eq_grep_with_and_without_n({"-m", "2", "hit", f1, f2});  // 2 per file, both files
}

// Regression: the `-l` short used to be bound to RTK's --max-len, so `grep -l PAT`
// made clap read PAT as a usize and error out (0% savings via raw fallback).
// `-l` is GNU grep's --files-with-matches; `rtk grep -l` must list exactly what
// `grep -l` lists (explicit file args => deterministic order), modulo the shared-prefix
// fold. Also covers `-l` trailing (arg-order sensitivity) and `-L` (--files-without-match).
TEST(grep_faithful_format, dash_l_and_dash_cap_l_match_grep) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir d = rtk::test::tempdir();
  const std::string f1 = write(d.path(), "hit1.txt", "alpha\ntenant_id here\n");
  const std::string f2 = write(d.path(), "miss.txt", "nothing to see\n");
  const std::string f3 = write(d.path(), "hit2.txt", "tenant_id again\n");
  const std::string f4 = write(d.path(), "port.txt", "listen on 8080\n");

  assert_eq_grep_file_list({"-l", "tenant_id", f1, f2, f3});  // -l leading (the token that broke)
  assert_eq_grep_file_list({"tenant_id", f1, f2, f3, "-l"});  // -l trailing
  assert_eq_grep_file_list({"-L", "tenant_id", f1, f2, f3});  // -L files-without-match

  // A numeric pattern is the only form that failed silently: bound to `usize`,
  // `-l` swallowed it as max_len and read the first path as the pattern, so rtk
  // printed nothing and exited 1 while grep listed the file. A non-numeric
  // pattern stops at clap's parse error and falls back to raw grep, which is
  // byte-identical here and so invisible to the assertions above.
  assert_eq_grep_file_list({"-l", "8080", f4, f2});
  assert_eq_grep_file_list({"-L", "8080", f4, f2});
}
