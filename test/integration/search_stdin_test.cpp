// Which stdin the engines actually read. These run in CI as integration tests rather than
// `#[ignore]`d unit tests: cargo guarantees a built binary here, so the fix they
// cover is exercised by `cargo test --all` instead of only by a flag nobody passes.
//
// Ported from tests/search_stdin_test.rs, which is `#![cfg(unix)]`: kept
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

rtk::Command rtk_cmd() {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.env("LC_ALL", "C");
  return cmd;
}

/// Each test guards on the engine it actually drives -- guarding an rg test on grep (or the
/// reverse) turns a missing tool into a silent pass rather than a skip.
bool engine_available(std::string_view engine) {
  rtk::Result<rtk::Output> out = rtk::Command(std::string(engine)).arg("--version").output();
  return out.is_ok() && out.value().status.success();
}

}  // namespace

TEST(search_stdin, rg_shows_filenames_when_stdin_is_not_a_pipe) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!engine_available("rg")) return;
  // `rtk rg -z foo < /dev/null` in a multi-file dir used to drop filenames: stdin being a
  // non-terminal, non-pipe redirect was misread as "the engine reads stdin," routing into the
  // streaming path, which can't discover "multiple files" the way the buffered path does.
  // Real rg searches the cwd here, not stdin.
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "foo one\n").expect("test setup");
  rtk::fs::write(dir.path().join(rtk::Path("b.txt")), "foo two\n").expect("test setup");

  rtk::Output output = rtk_cmd()
                           .args({"rg", "-z", "foo"})
                           .current_dir(dir.path().display())
                           .stdin(rtk::Stdio::null())
                           .output()
                           .expect("failed to run rtk rg");

  const std::string stdout_text = rtk::str::from_utf8_lossy(output.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "a.txt")) << "filename missing: " << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "b.txt")) << "filename missing: " << stdout_text;
}

TEST(search_stdin, a_single_matching_file_still_gets_its_name) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!engine_available("rg")) return;
  // The engine walked the cwd itself, so the filename is the only way to place the match --
  // real rg prints it even when exactly one file matched.
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::fs::write(dir.path().join(rtk::Path("only.txt")), "foo here\n").expect("test setup");
  rtk::fs::write(dir.path().join(rtk::Path("other.txt")), "nothing\n").expect("test setup");

  rtk::Output output = rtk_cmd()
                           .args({"rg", "foo"})
                           .current_dir(dir.path().display())
                           .stdin(rtk::Stdio::null())
                           .output()
                           .expect("failed to run rtk rg");

  const std::string stdout_text = rtk::str::from_utf8_lossy(output.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "only.txt")) << "filename missing: " << stdout_text;
}

TEST(search_stdin, both_engines_read_a_redirected_file_on_stdin) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // A regular file on stdin *is* read by both engines (rg's own is_readable_stdin counts
  // files and sockets, not just FIFOs), so the search must return that file's match rather
  // than the cwd's.
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "foo from the cwd\n").expect("test setup");
  // The fixture lives outside the searched directory: inside it, an engine that ignored
  // stdin and walked the cwd would still print "foo from stdin" and the test would pass.
  rtk::core::test_isolation::TempDir elsewhere = rtk::test::tempdir();
  const rtk::Path piped = elsewhere.path().join(rtk::Path("piped.log"));
  rtk::fs::write(piped, "foo from stdin\n").expect("test setup");

  for (const std::string_view engine : {"grep", "rg"}) {
    if (!engine_available(engine)) continue;
    // `stdin(std::fs::File::open(&piped))`: the descriptor is handed to the
    // child, which is what `Stdio::from(File)` does.
    rtk::fs::File file = rtk::fs::open(piped).expect("test setup");
    rtk::Output output = rtk_cmd()
                             .args({std::string(engine), "foo"})
                             .current_dir(dir.path().display())
                             .stdin(rtk::Stdio::from_fd(file.fd()))
                             .output()
                             .expect("failed to run rtk");

    const std::string stdout_text = rtk::str::from_utf8_lossy(output.stdout_);
    EXPECT_TRUE(rtk::str::contains(stdout_text, "foo from stdin"))
        << engine << " did not read stdin: " << stdout_text;
    EXPECT_TRUE(!rtk::str::contains(stdout_text, "foo from the cwd"))
        << engine << " walked the cwd instead of reading stdin: " << stdout_text;
  }
}
