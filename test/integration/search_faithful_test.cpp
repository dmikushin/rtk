// Engine-faithfulness contract: `rtk grep` runs grep and `rtk rg` runs rg, each
// with its own regex dialect and ignore semantics. rtk filters output noise only;
// it never substitutes one engine for the other (the bug this PR removes).
//
// Ported from tests/search_faithful_test.rs, which is `#![cfg(unix)]`: kept
// unconditionally, as PORTING.md's Platform section says.
//
// The Rust `fn rtk()` helper cannot keep its name: a function called `rtk` in
// this namespace makes every `rtk::` qualification in the file ambiguous with
// the namespace of that name, so it is `rtk_cmd()` here.

#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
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

/// grep/rg error text (e.g. "Is a directory") is localized; pin it so
/// assertions on that text mean the same thing in every contributor's shell.
rtk::Command rtk_cmd() {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.env("LC_ALL", "C");
  return cmd;
}

/// `child.kill().ok()`: the result is dropped on purpose.
void ignore_ok(rtk::Result<rtk::Unit> result) { (void)std::move(result).ok(); }

/// Run rtk with `input` fed on stdin; returns (stdout, exit_code).
std::pair<std::string, std::optional<int>> rtk_stdin(std::string_view input,
                                                     const std::vector<std::string>& args) {
  rtk::Command cmd = rtk_cmd();
  cmd.args(args).stdin(rtk::Stdio::piped()).stdout(rtk::Stdio::piped()).stderr(rtk::Stdio::piped());
  rtk::Child child = cmd.spawn().expect("spawn rtk");
  rtk::expect(child.take_stdin(), "stdin").write_all(input).expect("write stdin");
  rtk::Output out = std::move(child).wait_with_output().expect("wait");
  return {rtk::str::from_utf8_lossy(out.stdout_), out.status.code()};
}

/// The Rust helper reads the first line on a thread and waits for it with
/// `mpsc::recv_timeout`, so a match must arrive before stdin closes. The C++
/// twin is a thread with a `std::promise`: the line arrives through the future,
/// and a read error leaves the promise broken, which is Rust's dropped sender.
void assert_streams_before_stdin_closes(const std::vector<std::string>& args,
                                        std::string_view expected) {
  rtk::Command cmd = rtk_cmd();
  cmd.args(args).stdin(rtk::Stdio::piped()).stdout(rtk::Stdio::piped()).stderr(rtk::Stdio::piped());
  rtk::Child child = cmd.spawn().expect("spawn streaming search");
  std::optional<rtk::PipeWriter> stdin_pipe = child.take_stdin();
  ASSERT_TRUE(stdin_pipe.has_value()) << "stdin";
  std::optional<rtk::PipeReader> stdout_pipe = child.take_stdout();
  ASSERT_TRUE(stdout_pipe.has_value()) << "stdout";
  rtk::PipeWriter& stdin_ = *stdin_pipe;

  std::promise<std::string> promise;
  std::future<std::string> streamed_future = promise.get_future();
  // `std::thread::spawn(move || ..)` moves `child.stdout` into the closure and
  // drops it when the closure returns, so the read end closes before the wait
  // below; the reader is moved in here for the same reason.
  std::thread streamed_reader(
      [promise = std::move(promise), reader = std::move(*stdout_pipe)]() mutable {
        std::string line;
        rtk::Result<size_t> read = reader.read_line(line);
        // The Rust reader `.expect`s, which panics the thread and drops the sender.
        if (read.is_err()) return;
        promise.set_value(std::move(line));
      });
  stdout_pipe.reset();

  stdin_.write_all("ERROR live\n").expect("write match");
  // `stdin.flush()` is a no-op on `ChildStdin`, which is unbuffered.

  std::optional<std::string> line;
  if (streamed_future.wait_for(std::chrono::seconds(5)) == std::future_status::ready) {
    try {
      line = streamed_future.get();
    } catch (const std::future_error&) {
      // The broken promise the Rust `RecvError::Disconnected` is.
      line = std::nullopt;
    }
  }
  stdin_.close();
  stdin_pipe.reset();
  if (!line.has_value()) ignore_ok(child.kill());
  rtk::Result<rtk::ExitStatus> status = child.wait();
  streamed_reader.join();

  ASSERT_TRUE(status.is_ok()) << "wait for streaming search: " << status.error().to_string();
  ASSERT_TRUE(line.has_value()) << "match should be emitted before stdin closes";
  EXPECT_TRUE(rtk::str::contains(*line, expected)) << "unexpected output: " << *line;
  EXPECT_TRUE(status.value().success()) << "streaming search should exit successfully";
}

bool rg_available() {
  // `Command::new("rg").env("LC_ALL", "C").arg("--version")`: not isolated, the
  // question is only whether this machine has rg.
  rtk::Result<rtk::Output> out = rtk::Command("rg").env("LC_ALL", "C").arg("--version").output();
  return out.is_ok() && out.value().status.success();
}

/// The `(tempfile::TempDir, PathBuf)` `write_temp` hands back.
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

size_t count_tokens(std::string_view s) { return rtk::str::split_whitespace(s).size(); }

/// `{:?}` of an `Option<i32>`: `Some(1)` / `None`.
std::string debug_optional_int(const std::optional<int>& value) {
  return value ? fmt::format("Some({})", *value) : std::string("None");
}

}  // namespace

// --- regex dialect: the single most important regression guard ---

// Covers #2253 (matches silently rewritten when grep was routed through rg),
// #2301 (rg routed to BSD grep, wrong dialect) and #545 (savings can't be faked
// against a foreign engine's output).
TEST(search_faithful, grep_and_rg_use_their_own_regex_dialect) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  // "alpha" holds "al" and "gamma" holds "ga", but neither line ever contains
  // the literal string "al|ga".
  TempFile f = write_temp("alpha\ngamma\n");
  const std::string p = f.path.display();

  // grep BRE: a bare `|` is a literal pipe, so "al|ga" matches nothing -> exit 1.
  rtk::Output g = rtk_cmd().args({"grep", "al|ga", p}).output().expect("rtk grep");
  EXPECT_EQ(g.status.code(), std::optional<int>(1))
      << "grep must treat | as a literal pipe (0 matches), proving no rg substitution:\n"
      << rtk::str::from_utf8_lossy(g.stdout_);

  // rg: `|` is alternation, so "al|ga" matches both lines -> exit 0.
  rtk::Output r = rtk_cmd().args({"rg", "al|ga", p}).output().expect("rtk rg");
  EXPECT_EQ(r.status.code(), std::optional<int>(0))
      << "rg must treat | as alternation (matches), proving it runs rg, not grep";
  const std::string r_out = rtk::str::from_utf8_lossy(r.stdout_);
  EXPECT_TRUE(rtk::str::contains(r_out, "alpha") && rtk::str::contains(r_out, "gamma"))
      << "rg alternation must match both lines:\n" << r_out;
}

// --- ignore semantics: rg stays lean, grep -r descends (the node_modules flood fix) ---

// Covers #2606 (rg must keep .gitignore/binary skipping) and #2064 (forced
// --no-ignore-vcs made rg read node_modules and dump minified files).
TEST(search_faithful, rg_honors_ignore_files_grep_does_not) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  // `.ignore` is rg-native and applies without a surrounding git repo.
  rtk::fs::write(dir.path().join(rtk::Path(".ignore")), "skip.txt\n").expect("write");
  rtk::fs::write(dir.path().join(rtk::Path("skip.txt")), "NEEDLE here\n").expect("write");
  rtk::fs::write(dir.path().join(rtk::Path("keep.txt")), "NEEDLE here\n").expect("write");
  const std::string path = dir.path().display();

  // rg respects the ignore file: skip.txt must not appear (no forced --no-ignore-vcs).
  rtk::Output r = rtk_cmd().args({"rg", "NEEDLE", path}).output().expect("rtk rg");
  const std::string r_out = rtk::str::from_utf8_lossy(r.stdout_);
  EXPECT_TRUE(rtk::str::contains(r_out, "keep.txt"))
      << "rg must match the non-ignored file:\n" << r_out;
  EXPECT_TRUE(!rtk::str::contains(r_out, "skip.txt"))
      << "rg must honor .ignore and skip skip.txt (no forced --no-ignore-vcs flood):\n" << r_out;

  // grep knows nothing of ignore files: -r descends and matches both.
  rtk::Output g = rtk_cmd().args({"grep", "-rn", "NEEDLE", path}).output().expect("rtk grep");
  const std::string g_out = rtk::str::from_utf8_lossy(g.stdout_);
  EXPECT_TRUE(rtk::str::contains(g_out, "keep.txt") && rtk::str::contains(g_out, "skip.txt"))
      << "grep -r must descend into every file, ignoring .ignore:\n" << g_out;
}

// --- token savings: rg path compresses as much as the grep path ---

// Covers #545: rg savings are measured against the real rg output, not a
// substituted engine's inflated result.
TEST(search_faithful, bulky_rg_yields_token_savings) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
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

  rtk::Output out = rtk_cmd().args({"rg", "MATCH", f.path.as_str()}).output().expect("rtk rg");
  const size_t rtk_tokens = count_tokens(rtk::str::from_utf8_lossy(out.stdout_));

  const double savings =
      100.0 - (static_cast<double>(rtk_tokens) / static_cast<double>(raw_tokens) * 100.0);
  EXPECT_TRUE(savings >= 50.0) << fmt::format(
      "expected >=50% rg token savings, got {:.1f}% (raw={}, rtk={})", savings, raw_tokens,
      rtk_tokens);
}

// --- engine-specific flags reach their own engine ---

// `-E` selects grep's extended regex; the flag must reach grep, never be swallowed
// as ripgrep's `--encoding` (#2253) or routed to the wrong engine (#2167).
TEST(search_faithful, grep_dash_e_selects_extended_regex) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  TempFile f = write_temp("alpha\ngamma\n");
  const std::string p = f.path.display();

  // Plain BRE: bare `|` is literal -> no match, exit 1.
  rtk::Output bre = rtk_cmd().args({"grep", "al|ga", p}).output().expect("rtk grep");
  EXPECT_EQ(bre.status.code(), std::optional<int>(1)) << "BRE | must stay literal";

  // -E (ERE): `|` is alternation -> both lines match, exit 0.
  rtk::Output ere = rtk_cmd().args({"grep", "-E", "al|ga", p}).output().expect("rtk grep -E");
  EXPECT_EQ(ere.status.code(), std::optional<int>(0))
      << "grep -E must enable ERE alternation, proving -E reaches grep and is not read as rg "
         "--encoding";
  const std::string out = rtk::str::from_utf8_lossy(ere.stdout_);
  EXPECT_TRUE(rtk::str::contains(out, "alpha") && rtk::str::contains(out, "gamma"))
      << "grep -E alternation must match both lines:\n" << out;
}

// rg's `-g/--glob` filters the file set; it must reach rg with correct ordering,
// not be mangled by a grep that has no such flag (#1824, #2167).
TEST(search_faithful, rg_glob_flag_filters_the_file_set) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::fs::write(dir.path().join(rtk::Path("a.rs")), "NEEDLE in rust\n").expect("write");
  rtk::fs::write(dir.path().join(rtk::Path("b.txt")), "NEEDLE in text\n").expect("write");
  const std::string path = dir.path().display();

  rtk::Output out = rtk_cmd().args({"rg", "-g", "*.rs", "NEEDLE", path}).output().expect("rtk rg -g");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "a.rs"))
      << "rg -g '*.rs' must match the rust file:\n" << stdout_text;
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "b.txt"))
      << "rg -g '*.rs' must exclude files outside the glob:\n" << stdout_text;
}

// --- piped stdin: read the pipe, never inject a path ---

TEST(search_faithful, grep_reads_piped_stdin) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  auto [out, code] = rtk_stdin("alpha\nmatch me here\nomega\n", {"grep", "match"});
  EXPECT_EQ(code, std::optional<int>(0))
      << fmt::format("stdin match must exit 0, got {}:\n{}", debug_optional_int(code), out);
  EXPECT_TRUE(rtk::str::contains(out, "match me here"))
      << "grep must read stdin and emit the match:\n" << out;
  EXPECT_TRUE(!rtk::str::contains(out, "Is a directory"))
      << "RTK must not inject '.' and break a stdin pipe:\n" << out;
}

TEST(search_faithful, grep_streams_matches_before_stdin_closes) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  assert_streams_before_stdin_closes({"grep", "ERROR"}, "ERROR live");
}

TEST(search_faithful, rg_streams_matches_before_stdin_closes) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (rg_available()) assert_streams_before_stdin_closes({"rg", "ERROR"}, "ERROR live");
}

TEST(search_faithful, grep_passthrough_streams_before_stdin_closes) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  assert_streams_before_stdin_closes({"grep", "-o", "ERROR"}, "ERROR");
}

TEST(search_faithful, rg_passthrough_streams_before_stdin_closes) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (rg_available()) assert_streams_before_stdin_closes({"rg", "-o", "ERROR"}, "ERROR");
}

TEST(search_faithful, rg_reads_piped_stdin_without_flooding_cwd) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  // `fn` matches thousands of repo lines; reading stdin must yield only the pipe.
  auto [out, code] = rtk_stdin("fn stdin_only_line\n", {"rg", "fn"});
  EXPECT_EQ(code, std::optional<int>(0))
      << fmt::format("stdin match must exit 0, got {}:\n{}", debug_optional_int(code), out);
  EXPECT_TRUE(rtk::str::contains(out, "stdin_only_line"))
      << "rg must read stdin and emit the match:\n" << out;
  EXPECT_TRUE(!rtk::str::contains(out, ".rs:") && !rtk::str::contains(out, "src/"))
      << "rg must read stdin, not flood the working tree:\n" << out;
}

TEST(search_faithful, grep_counts_piped_stdin_via_passthrough) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `-c` routes to the passthrough path; it must still read the pipe, not null stdin.
  auto [out, code] = rtk_stdin("hit\nmiss\nhit\n", {"grep", "-c", "hit"});
  EXPECT_EQ(code, std::optional<int>(0))
      << fmt::format("stdin count must exit 0, got {}:\n{}", debug_optional_int(code), out);
  EXPECT_EQ(rtk::str::trim(out), "2") << "grep -c must count matches from stdin:\n" << out;
}

// --- pattern-less commands run instead of being blocked ---

TEST(search_faithful, rg_type_list_passes_through) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  rtk::Output out = rtk_cmd().args({"rg", "--type-list"}).output().expect("rtk rg");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  const std::string stderr_text = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_EQ(out.status.code(), std::optional<int>(0)) << "--type-list must exit 0";
  EXPECT_TRUE(rtk::str::lines(stdout_text).size() > 10)
      << "--type-list must produce the real type list:\n" << stdout_text;
  EXPECT_TRUE(!rtk::str::contains(stdout_text, "pattern required") &&
              !rtk::str::contains(stderr_text, "pattern required"))
      << "valid pattern-less command must not be blocked:\n" << stdout_text << stderr_text;
  EXPECT_TRUE(!rtk::str::contains(stderr_text, "rtk grep:"))
      << "an rg command must never be labelled 'rtk grep:':\n" << stderr_text;
}

TEST(search_faithful, rg_files_lists_the_given_dir) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::fs::write(dir.path().join(rtk::Path("only_here.txt")), "x\n").expect("write");
  const std::string path = dir.path().display();

  rtk::Output out = rtk_cmd().args({"rg", "--files", path}).output().expect("rtk rg");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(out.status.code(), std::optional<int>(0)) << "--files must exit 0";
  EXPECT_TRUE(rtk::str::contains(stdout_text, "only_here.txt"))
      << "--files must list the given dir, not the cwd:\n" << stdout_text;
}

// #1436 (jhagberg): a pattern rg rejects must surface rg's error (exit 2), never
// be swallowed into a silent "0 matches" (exit 1) that reads as a clean no-match.
TEST(search_faithful, rg_surfaces_regex_error_not_silent_zero) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  TempFile f = write_temp("GET /objects/{path}\nfilePath: x\n");
  rtk::Output out = rtk_cmd()
                        .args({"rg", "objects|{path}", f.path.as_str()})
                        .output()
                        .expect("rtk rg");
  EXPECT_EQ(out.status.code(), std::optional<int>(2))
      << "an rg regex parse error must surface as exit 2, not a silent 0/1";
}
