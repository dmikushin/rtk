// Regression tests for #5192: BusyBox/non-GNU grep rejecting RTK's injected
// parse flags on both file and piped stdin paths. The fake rejects what BusyBox
// 1.36 rejects, `--null` and `--line-buffered`, and accepts `-I` as it does.
//
// Ported from tests/grep_busybox_fallback_test.rs, which is `#![cfg(unix)]`:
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
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "core/utils.hpp"
#include "support/integration.hpp"

namespace {

// The Rust helper has no `rtk_binary_is_built()` check of its own — the Rust
// build guarantees the binary through `env!("CARGO_BIN_EXE_rtk")`. A C++ build
// restricted with RTK_ONLY has no binary at all, so every spawn test here skips
// instead of failing; the suite that runs this file builds it.
constexpr const char* kNoBinary = "rtk binary not built";

/// `std::fs::write` then `permissions().set_mode(0o755)`: the script is made
/// executable by the caller's mode, as `compat/fs.hpp` exposes it directly.
void install_executable(const rtk::Path& path, std::string_view script) {
  rtk::fs::write(path, script).expect("write the wrapper script");
  rtk::fs::metadata(path).expect("stat the wrapper script");
  rtk::fs::set_permissions(path, 0755).expect("make the wrapper executable");
}

/// Hands every run that does not use a rejected flag to the host grep, found
/// on this process's own `PATH` and passed in `RTK_TEST_REAL_GREP`.
void install_fake_busybox_grep(const rtk::Path& bin_dir) {
  const std::string script =
      "#!/bin/sh\n"
      "for arg in \"$@\"; do\n"
      "  case \"$arg\" in\n"
      "    --line-buffered|--null)\n"
      "      echo \"/bin/grep: unrecognized option: ${arg#--}\" >&2\n"
      "      exit 2\n"
      "      ;;\n"
      "  esac\n"
      "done\n"
      "exec \"$RTK_TEST_REAL_GREP\" \"$@\"\n";
  install_executable(bin_dir.join(rtk::Path("grep")), script);
}

/// A grep that replays what GNU grep printed for one search and logs each run
/// to `$RTK_TEST_GREP_DIR/runs`, so a test can tell a single search from a
/// search followed by the verbatim rerun on any host, BusyBox included.
void install_recorded_grep(const rtk::Path& bin_dir, std::string_view stdout_bytes,
                           std::string_view stderr_text, int exit) {
  rtk::fs::write(bin_dir.join(rtk::Path("stdout")), stdout_bytes)
      .expect("write the recorded stdout");
  rtk::fs::write(bin_dir.join(rtk::Path("stderr")), stderr_text)
      .expect("write the recorded stderr");
  const std::string script =
      fmt::format("#!/bin/sh\n"
                  "echo run >> \"$RTK_TEST_GREP_DIR/runs\"\n"
                  "cat \"$RTK_TEST_GREP_DIR/stdout\"\n"
                  "cat \"$RTK_TEST_GREP_DIR/stderr\" >&2\n"
                  "exit {}\n",
                  exit);
  install_executable(bin_dir.join(rtk::Path("grep")), script);
}

size_t runs(const rtk::Path& bin_dir) {
  // `std::fs::read_to_string(bin_dir.join("runs")).map_or(0, |s| s.lines().count())`
  rtk::Result<std::string> text = rtk::fs::read_to_string(bin_dir.join(rtk::Path("runs")));
  if (text.is_err()) return 0;
  return rtk::str::lines(text.value()).size();
}

rtk::Command rtk_with_fake_grep(const rtk::Path& bin_dir) {
  // `std::env::var("PATH").unwrap_or_default()`: the developer's own `PATH`,
  // which the fake's directory is put in front of. Read directly, as
  // `test/integration/stderr_only_failure_test.cpp` does: the isolation scan
  // covers `src/`, and this is the environment the child is handed.
  const char* path = std::getenv("PATH");
  const std::string orig_path = path != nullptr ? std::string(path) : std::string();
  const std::string new_path = fmt::format("{}:{}", bin_dir.display(), orig_path);
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.env("LC_ALL", "C").env("PATH", new_path).env("RTK_TEST_GREP_DIR", bin_dir.display());
  // Only the fake BusyBox grep hands over to the host grep; the recorded one does not.
  //
  // `which::which("grep")` then `std::path::absolute`: the first hit on the
  // developer's `PATH`, made absolute. `utils::resolve_binary` is the tree's
  // `which`, which searches `PATH` and answers an absolute path.
  rtk::Result<rtk::PathBuf> real_grep = rtk::core::utils::resolve_binary("grep");
  if (real_grep.is_ok()) cmd.env("RTK_TEST_REAL_GREP", real_grep.value().display());
  return cmd;
}

}  // namespace

TEST(grep_busybox_fallback, busybox_grep_file_search_falls_back_to_passthrough) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path bin_dir = dir.path().join(rtk::Path("bin"));
  rtk::fs::create_dir(bin_dir).unwrap();
  install_fake_busybox_grep(bin_dir);

  const rtk::Path file = dir.path().join(rtk::Path("a.txt"));
  rtk::fs::write(file, "hello world\nbye\n").unwrap();

  rtk::Output out = rtk_with_fake_grep(bin_dir)
                        .args({"grep", "hello", file.display()})
                        .output()
                        .unwrap();
  EXPECT_TRUE(out.status.success())
      << fmt::format("expected exit 0, got {}, stderr={}",
                     out.status.code() ? fmt::format("Some({})", *out.status.code())
                                       : std::string("None"),
                     rtk::str::from_utf8_lossy(out.stderr_));
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "hello world"))
      << "stdout=" << rtk::str::debug(stdout_text);
}

TEST(grep_busybox_fallback, busybox_grep_piped_stdin_falls_back_to_passthrough) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path bin_dir = dir.path().join(rtk::Path("bin"));
  rtk::fs::create_dir(bin_dir).unwrap();
  install_fake_busybox_grep(bin_dir);

  rtk::Command cmd = rtk_with_fake_grep(bin_dir);
  cmd.args({"grep", "hello"})
      .stdin(rtk::Stdio::piped())
      .stdout(rtk::Stdio::piped())
      .stderr(rtk::Stdio::piped());
  rtk::Child child = cmd.spawn().unwrap();
  rtk::expect(child.take_stdin(), "stdin")
      .write_all("hello from stdin\nother line\n")
      .unwrap();
  rtk::Output out = std::move(child).wait_with_output().unwrap();
  EXPECT_TRUE(out.status.success())
      << fmt::format("expected exit 0, got {}, stderr={}",
                     out.status.code() ? fmt::format("Some({})", *out.status.code())
                                       : std::string("None"),
                     rtk::str::from_utf8_lossy(out.stderr_));
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "hello from stdin"))
      << "stdout=" << rtk::str::debug(stdout_text);
}

TEST(grep_busybox_fallback, busybox_grep_preserves_genuine_error_exit_code) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path bin_dir = dir.path().join(rtk::Path("bin"));
  rtk::fs::create_dir(bin_dir).unwrap();
  install_fake_busybox_grep(bin_dir);

  const rtk::Path file = dir.path().join(rtk::Path("a.txt"));
  const rtk::Path missing = dir.path().join(rtk::Path("missing.txt"));
  rtk::fs::write(file, "hello\n").unwrap();

  rtk::Output out = rtk_with_fake_grep(bin_dir)
                        .args({"grep", "hello", file.display(), missing.display()})
                        .output()
                        .unwrap();
  EXPECT_EQ(out.status.code(), std::optional<int>(2));
  const std::string stderr_text = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_text, "missing.txt"))
      << "stderr=" << rtk::str::debug(stderr_text);
}

/// A genuine error after a match keeps rtk's own output and is not searched
/// again, even when its message carries the unsupported-option wording: the
/// missing operand here is named `invalid option`. The recorded streams are GNU
/// grep 3.12's for `rtk grep hello a.txt 'invalid option'`. Carried over from
/// #5199 (`genuine_late_error_is_not_re_run`, by @helmipradita).
TEST(grep_busybox_fallback, genuine_late_error_is_not_re_run) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path bin_dir = dir.path().join(rtk::Path("bin"));
  rtk::fs::create_dir(bin_dir).expect("create the bin dir");
  // `b"a.txt\x001:hello world\n"`: C++'s `\x` takes every hex digit it can,
  // where Rust's takes exactly two, so the NUL byte is spelled as a string.
  install_recorded_grep(bin_dir, std::string("a.txt\0" "1:hello world\n", 20),
                        "grep: invalid option: No such file or directory\n", 2);

  rtk::Output out = rtk_with_fake_grep(bin_dir)
                        .current_dir(dir.path().display())
                        .args({"grep", "hello", "a.txt", "invalid option"})
                        .output()
                        .expect("run rtk grep");

  EXPECT_EQ(out.status.code(), std::optional<int>(2)) << "the engine's exit code";
  EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(out.stdout_), "hello world"));
  EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(out.stderr_), "invalid option"));
  EXPECT_EQ(runs(bin_dir), 1u) << "the search must run once";
}

/// A genuine error with no match, and no unsupported-option wording, is not
/// searched again either (GNU grep 3.12's streams for
/// `rtk grep absent a.txt missing.txt`).
TEST(grep_busybox_fallback, genuine_error_without_match_is_not_re_run) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path bin_dir = dir.path().join(rtk::Path("bin"));
  rtk::fs::create_dir(bin_dir).expect("create the bin dir");
  install_recorded_grep(bin_dir, "", "grep: missing.txt: No such file or directory\n", 2);

  rtk::Output out = rtk_with_fake_grep(bin_dir)
                        .current_dir(dir.path().display())
                        .args({"grep", "absent", "a.txt", "missing.txt"})
                        .output()
                        .expect("run rtk grep");

  EXPECT_EQ(out.status.code(), std::optional<int>(2)) << "the engine's exit code";
  EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(out.stderr_), "missing.txt"));
  EXPECT_EQ(runs(bin_dir), 1u) << "the search must run once";
}
