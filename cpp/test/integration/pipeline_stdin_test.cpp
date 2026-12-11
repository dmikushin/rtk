// Port of tests/pipeline_stdin_test.rs, whose `#![cfg(unix)]` at the top of the
// crate drops nothing: every test here is Unix-only in the Rust tree too.
//
// One TEST(pipeline_stdin, <rust_fn_name>) per `#[test]`, in the Rust file's
// order, with the same inputs and the same assertions. The helper the file's
// top defines (`run_with_stdin`) is `run_with_stdin` below.
#include <gtest/gtest.h>

#include <csignal>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "support/integration.hpp"

namespace {

// Rust's runtime ignores SIGPIPE at startup, so `write_all` to a pipe whose
// reader has gone reports EPIPE instead of killing the writer. The googletest
// harness has no such startup, so this is what keeps the write observable: for
// as long as the guard lives, a write to a closed pipe returns the error.
class IgnoreSigpipe {
 public:
  IgnoreSigpipe() {
    struct sigaction ignore {};
    ignore.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ignore, &previous_);
  }
  IgnoreSigpipe(const IgnoreSigpipe&) = delete;
  IgnoreSigpipe& operator=(const IgnoreSigpipe&) = delete;
  ~IgnoreSigpipe() { sigaction(SIGPIPE, &previous_, nullptr); }

 private:
  struct sigaction previous_ {};
};

// `run_with_stdin(command, input)`: piped stdin, stdout and stderr, the input
// written and the pipe closed, then the child waited for.
rtk::Output run_with_stdin(rtk::Command command, std::string_view input) {
  command.stdin(rtk::Stdio::piped()).stdout(rtk::Stdio::piped()).stderr(rtk::Stdio::piped());
  rtk::Child child = std::move(command).spawn().expect("spawn command");
  std::optional<rtk::PipeWriter> stdin_ = child.take_stdin();
  // `child.stdin.take().expect("piped stdin")`
  if (!stdin_) rtk::panic("piped stdin");
  {
    IgnoreSigpipe guard;
    // A command that rejects its arguments exits before it reads stdin, so this
    // write races that exit: EPIPE is a normal outcome, not a failure. What the
    // caller asserts on is the exit status, which survives either way.
    rtk::Result<rtk::Unit> written = stdin_->write_all(input);
    if (written.is_err()) {
      const rtk::IoError* io = written.error().io();
      if (io == nullptr || io->kind != rtk::IoErrorKind::BrokenPipe) {
        rtk::panic("write stdin: " + written.error().to_string_debug());
      }
    }
  }
  stdin_.reset();  // drop(stdin)
  return std::move(child).wait_with_output().expect("wait for command");
}

}  // namespace

TEST(pipeline_stdin, early_exit_preserves_output_and_status_when_stdin_is_closed) {
  // More than a pipe buffer ensures the writer observes the closed reader,
  // regardless of whether the child exits before or during write_all.
  const std::string input(8 * 1024 * 1024, 'x');
  rtk::Command command("sh");
  command.args({"-c", "printf 'early exit\\n'; exit 7"});
  const rtk::Output output = run_with_stdin(std::move(command), input);

  EXPECT_EQ(output.status.code(), std::optional<int>(7));
  EXPECT_EQ(output.stdout_, std::string("early exit\n"));
}

TEST(pipeline_stdin, wc_reads_piped_stdin) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::Command command = rtk::test::rtk_command();
  command.args({"wc", "-l"});
  const rtk::Output output = run_with_stdin(std::move(command), "alpha\nbeta\n");

  EXPECT_TRUE(output.status.success());
  EXPECT_EQ(std::string(rtk::str::trim(output.stdout_)), "2");
}

TEST(pipeline_stdin, wc_preserves_native_failure_exit_code) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const char* invalid_option = "--definitely-invalid-rtk-test-option";
  rtk::Command rtk = rtk::test::rtk_command();
  rtk.args({"wc", invalid_option});
  const rtk::Output rtk_output = run_with_stdin(std::move(rtk), "input\n");

  rtk::Command native = rtk::test::native_command("wc");
  native.arg(invalid_option);
  const rtk::Output native_output = run_with_stdin(std::move(native), "input\n");

  EXPECT_FALSE(rtk_output.status.success());
  EXPECT_EQ(rtk_output.status.code(), native_output.status.code());
}
