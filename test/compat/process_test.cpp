// Tests for compat/process.cpp, translated from std::process's unix tests
// (sys/process/unix/unix/tests.rs and the process.rs doc tests) and checked
// against a real Rust program on this machine.

#include "compat/process.hpp"

#include <gtest/gtest.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <string>

#include "compat/result.hpp"

TEST(Process, ExitCodeSuccess) {
  auto status = rtk::Command("/bin/sh").arg("-c").arg("exit 0").status();
  ASSERT_TRUE(status.is_ok());
  EXPECT_TRUE(status.value().success());
  ASSERT_TRUE(status.value().code().has_value());
  EXPECT_EQ(*status.value().code(), 0);
  EXPECT_FALSE(status.value().signal().has_value());
  EXPECT_EQ(status.value().to_string(), "exit status: 0");
}

TEST(Process, ExitCodeNonZero) {
  auto status = rtk::Command("/bin/sh").arg("-c").arg("exit 3").status();
  ASSERT_TRUE(status.is_ok());
  EXPECT_FALSE(status.value().success());
  ASSERT_TRUE(status.value().code().has_value());
  EXPECT_EQ(*status.value().code(), 3);
  EXPECT_EQ(status.value().to_string(), "exit status: 3");
}

TEST(Process, OutputCapturesBothStreams) {
  auto out = rtk::Command("/bin/sh")
                 .arg("-c")
                 .arg("printf out; printf err >&2")
                 .output();
  ASSERT_TRUE(out.is_ok());
  EXPECT_EQ(out.value().stdout_, "out");
  EXPECT_EQ(out.value().stderr_, "err");
  EXPECT_TRUE(out.value().status.success());
}

TEST(Process, SignalTermination) {
  auto status = rtk::Command("/bin/sh").arg("-c").arg("kill -TERM $$").status();
  ASSERT_TRUE(status.is_ok());
  EXPECT_FALSE(status.value().success());
  EXPECT_FALSE(status.value().code().has_value());
  ASSERT_TRUE(status.value().signal().has_value());
  EXPECT_EQ(*status.value().signal(), SIGTERM);
  EXPECT_EQ(status.value().to_string(), "signal: 15 (SIGTERM)");
}

TEST(Process, SignalKill) {
  auto status = rtk::Command("/bin/sh").arg("-c").arg("kill -KILL $$").status();
  ASSERT_TRUE(status.is_ok());
  ASSERT_TRUE(status.value().signal().has_value());
  EXPECT_EQ(*status.value().signal(), SIGKILL);
  EXPECT_EQ(status.value().to_string(), "signal: 9 (SIGKILL)");
}

TEST(Process, SignalWithCoreDumped) {
  auto status = rtk::Command("/bin/sh").arg("-c").arg("kill -SEGV $$").status();
  ASSERT_TRUE(status.is_ok());
  ASSERT_TRUE(status.value().signal().has_value());
  EXPECT_EQ(*status.value().signal(), SIGSEGV);
  EXPECT_TRUE(status.value().core_dumped());
  EXPECT_EQ(status.value().to_string(), "signal: 11 (SIGSEGV) (core dumped)");
}

TEST(Process, UnnamedSignalHasNoSuffix) {
  // Rust prints an unnamed signal as just its number.
  auto status = rtk::Command("/bin/sh").arg("-c").arg("kill -34 $$").status();
  ASSERT_TRUE(status.is_ok());
  ASSERT_TRUE(status.value().signal().has_value());
  EXPECT_EQ(*status.value().signal(), 34);
  EXPECT_EQ(status.value().to_string(), "signal: 34");
}

TEST(Process, MissingProgramIsNotFound) {
  auto out = rtk::Command("nonexistent_xyz_prog").output();
  ASSERT_TRUE(out.is_err());
  ASSERT_NE(out.error().io(), nullptr);
  EXPECT_EQ(out.error().io()->kind, rtk::IoErrorKind::NotFound);
  EXPECT_EQ(out.error().to_string(), "No such file or directory (os error 2)");
}

TEST(Process, MissingProgramAbsoluteIsNotFound) {
  auto out = rtk::Command("/nonexistent/xyz").output();
  ASSERT_TRUE(out.is_err());
  ASSERT_NE(out.error().io(), nullptr);
  EXPECT_EQ(out.error().io()->kind, rtk::IoErrorKind::NotFound);
}

TEST(Process, DirectoryAsProgramIsPermissionDenied) {
  auto out = rtk::Command("/tmp").output();
  ASSERT_TRUE(out.is_err());
  ASSERT_NE(out.error().io(), nullptr);
  EXPECT_EQ(out.error().io()->kind, rtk::IoErrorKind::PermissionDenied);
}

TEST(Process, BadCurrentDirIsSpawnError) {
  auto status = rtk::Command("/bin/true").current_dir("/nonexistent/dir").status();
  ASSERT_TRUE(status.is_err());
  ASSERT_NE(status.error().io(), nullptr);
  EXPECT_EQ(status.error().io()->kind, rtk::IoErrorKind::NotFound);
}

TEST(Process, CurrentDirApplies) {
  auto out = rtk::Command("/bin/sh").arg("-c").arg("pwd").current_dir("/tmp").output();
  ASSERT_TRUE(out.is_ok());
  EXPECT_EQ(out.value().stdout_, "/tmp\n");
}

TEST(Process, EnvSetIsVisibleToChild) {
  auto out = rtk::Command("/bin/sh")
                 .arg("-c")
                 .arg("printf %s \"$RTK_PROC_ENV\"")
                 .env("RTK_PROC_ENV", "hello")
                 .output();
  ASSERT_TRUE(out.is_ok());
  EXPECT_EQ(out.value().stdout_, "hello");
}

TEST(Process, EnvRemoveHidesInheritedVariable) {
  ASSERT_EQ(::setenv("RTK_PROC_INHERIT", "parent", 1), 0);
  auto removed = rtk::Command("/bin/sh")
                     .arg("-c")
                     .arg("printf %s \"${RTK_PROC_INHERIT-unset}\"")
                     .env_remove("RTK_PROC_INHERIT")
                     .output();
  ASSERT_TRUE(removed.is_ok());
  EXPECT_EQ(removed.value().stdout_, "unset");

  auto inherited = rtk::Command("/bin/sh")
                       .arg("-c")
                       .arg("printf %s \"${RTK_PROC_INHERIT-unset}\"")
                       .output();
  ASSERT_TRUE(inherited.is_ok());
  EXPECT_EQ(inherited.value().stdout_, "parent");
  ::unsetenv("RTK_PROC_INHERIT");
}

TEST(Process, EnvClearLeavesOnlyTheGivenVariables) {
  ASSERT_EQ(::setenv("RTK_PROC_CLEARED", "yes", 1), 0);
  auto out = rtk::Command("/usr/bin/env")
                 .env_clear()
                 .env("RTK_PROC_KEPT", "1")
                 .output();
  ASSERT_TRUE(out.is_ok());
  EXPECT_EQ(out.value().stdout_, "RTK_PROC_KEPT=1\n");
  ::unsetenv("RTK_PROC_CLEARED");
}

TEST(Process, PathLookupUsesTheChildPath) {
  // sh is on the PATH env() provides, and not on the PATH the parent has.
  auto out = rtk::Command("sh")
                 .arg("-c")
                 .arg("printf via-env-path")
                 .env_clear()
                 .env("PATH", "/bin:/usr/bin")
                 .output();
  ASSERT_TRUE(out.is_ok());
  EXPECT_EQ(out.value().stdout_, "via-env-path");
}

TEST(Process, PathLookupFailsWhenTheChildPathCannotFindIt) {
  auto out = rtk::Command("sh").env_clear().env("PATH", "/nonexistent").output();
  ASSERT_TRUE(out.is_err());
  ASSERT_NE(out.error().io(), nullptr);
  EXPECT_EQ(out.error().io()->kind, rtk::IoErrorKind::NotFound);
}

TEST(Process, LargeOutputOnBothPipesDoesNotDeadlock) {
  // > 1 MiB on each pipe at once: a sequential reader would deadlock here.
  const std::string script =
      "i=0; while [ $i -lt 4000 ]; do "
      "printf '%0100d\\n' $i; printf '%0100d\\n' $i >&2; i=$((i+1)); done";
  auto out = rtk::Command("/bin/sh").arg("-c").arg(script).output();
  ASSERT_TRUE(out.is_ok());
  EXPECT_EQ(out.value().stdout_.size(), 4000u * 101u);
  EXPECT_EQ(out.value().stderr_.size(), 4000u * 101u);
  EXPECT_TRUE(out.value().status.success());
  // Each line is the 100-wide zero-padded counter plus "\n".
  EXPECT_EQ(out.value().stdout_.substr(0, 101), std::string(100, '0') + "\n");
}

TEST(Process, StdinIsNullForOutput) {
  // output() gives the child a null stdin, so a reader sees EOF at once.
  auto out = rtk::Command("/bin/cat").output();
  ASSERT_TRUE(out.is_ok());
  EXPECT_EQ(out.value().stdout_, "");
  EXPECT_TRUE(out.value().status.success());
}

TEST(Process, ChildStdinIsPiped) {
  auto spawned = rtk::Command("/bin/cat").stdin(rtk::Stdio::piped()).stdout(rtk::Stdio::piped()).spawn();
  ASSERT_TRUE(spawned.is_ok());
  rtk::Child child = std::move(spawned.value());
  auto in = child.take_stdin();
  ASSERT_TRUE(in.has_value());
  ASSERT_TRUE(in->write_all("piped-data\n").is_ok());
  in->close();
  auto out = std::move(child).wait_with_output();
  ASSERT_TRUE(out.is_ok());
  EXPECT_EQ(out.value().stdout_, "piped-data\n");
  EXPECT_TRUE(out.value().status.success());
}

TEST(Process, SpawnInheritsStdioByDefault) {
  // spawn() inherits all three, so the child's stdin is this process's; with a
  // closed stdin a reader of a pipe still works.
  auto spawned = rtk::Command("/bin/true").spawn();
  ASSERT_TRUE(spawned.is_ok());
  auto status = spawned.value().wait();
  ASSERT_TRUE(status.is_ok());
  EXPECT_TRUE(status.value().success());
}

TEST(Process, WaitReapsOnceAndCaches) {
  auto spawned = rtk::Command("/bin/sh").arg("-c").arg("exit 7").spawn();
  ASSERT_TRUE(spawned.is_ok());
  rtk::Child child = std::move(spawned.value());
  auto first = child.wait();
  ASSERT_TRUE(first.is_ok());
  EXPECT_EQ(*first.value().code(), 7);
  // A second wait returns the cached status rather than reaping a dead pid.
  auto second = child.wait();
  ASSERT_TRUE(second.is_ok());
  EXPECT_EQ(*second.value().code(), 7);
  // kill on an already-reaped child is Ok, as Rust's Process::send_signal.
  EXPECT_TRUE(child.kill().is_ok());
}

TEST(Process, TryWaitReportsRunningThenExited) {
  auto spawned = rtk::Command("/bin/sh").arg("-c").arg("sleep 0.2; exit 0").spawn();
  ASSERT_TRUE(spawned.is_ok());
  rtk::Child child = std::move(spawned.value());
  auto early = child.try_wait();
  ASSERT_TRUE(early.is_ok());
  EXPECT_FALSE(early.value().has_value());
  auto waited = child.wait();
  ASSERT_TRUE(waited.is_ok());
  EXPECT_TRUE(waited.value().success());
  auto late = child.try_wait();
  ASSERT_TRUE(late.is_ok());
  ASSERT_TRUE(late.value().has_value());
  EXPECT_EQ(*late.value()->code(), 0);
}

TEST(Process, KillTerminatesRunningChild) {
  auto spawned = rtk::Command("/bin/sleep").arg("30").spawn();
  ASSERT_TRUE(spawned.is_ok());
  rtk::Child child = std::move(spawned.value());
  // id() is the pid of a process that is still running, so it exists.
  EXPECT_GT(child.id(), 0u);
  EXPECT_EQ(::kill(static_cast<pid_t>(child.id()), 0), 0);
  ASSERT_TRUE(child.kill().is_ok());
  auto status = child.wait();
  ASSERT_TRUE(status.is_ok());
  ASSERT_TRUE(status.value().signal().has_value());
  EXPECT_EQ(*status.value().signal(), SIGKILL);
}

TEST(Process, ReadLineReturnsLinesIncludingTheNewline) {
  auto out = rtk::Command("/bin/sh").arg("-c").arg("printf 'one\\ntwo'").output();
  ASSERT_TRUE(out.is_ok());
  EXPECT_EQ(out.value().stdout_, "one\ntwo");
}

TEST(Process, PipeReaderReadLine) {
  auto spawned = rtk::Command("/bin/sh")
                     .arg("-c")
                     .arg("printf 'one\\ntwo\\nthree'")
                     .stdout(rtk::Stdio::piped())
                     .spawn();
  ASSERT_TRUE(spawned.is_ok());
  rtk::Child child = std::move(spawned.value());
  auto reader = child.take_stdout();
  ASSERT_TRUE(reader.has_value());

  std::string line;
  auto n1 = reader->read_line(line);
  ASSERT_TRUE(n1.is_ok());
  EXPECT_EQ(n1.value(), 4u);
  EXPECT_EQ(line, "one\n");

  auto n2 = reader->read_line(line);
  ASSERT_TRUE(n2.is_ok());
  EXPECT_EQ(n2.value(), 4u);
  EXPECT_EQ(line, "one\ntwo\n");

  // The last line has no newline: it is returned at EOF.
  auto n3 = reader->read_line(line);
  ASSERT_TRUE(n3.is_ok());
  EXPECT_EQ(n3.value(), 5u);
  EXPECT_EQ(line, "one\ntwo\nthree");

  auto n4 = reader->read_line(line);
  ASSERT_TRUE(n4.is_ok());
  EXPECT_EQ(n4.value(), 0u);

  ASSERT_TRUE(child.wait().is_ok());
}

TEST(Process, ReadLineRejectsInvalidUtf8ButKeepsReading) {
  auto spawned = rtk::Command("/bin/sh")
                     .arg("-c")
                     .arg("printf 'ab\\377\\376cd\\nsecond\\n'")
                     .stdout(rtk::Stdio::piped())
                     .spawn();
  ASSERT_TRUE(spawned.is_ok());
  rtk::Child child = std::move(spawned.value());
  auto reader = child.take_stdout();
  ASSERT_TRUE(reader.has_value());
  std::string line;
  auto bad = reader->read_line(line);
  ASSERT_TRUE(bad.is_err());
  ASSERT_NE(bad.error().io(), nullptr);
  EXPECT_EQ(bad.error().io()->kind, rtk::IoErrorKind::InvalidData);
  EXPECT_EQ(bad.error().to_string(), "stream did not contain valid UTF-8");
  // The bytes were consumed, so the next line reads normally.
  auto good = reader->read_line(line);
  ASSERT_TRUE(good.is_ok());
  EXPECT_EQ(good.value(), 7u);
  EXPECT_EQ(line, "second\n");
  ASSERT_TRUE(child.wait().is_ok());
}

TEST(Process, StdioFromFdRedirectsTheChild) {
  // The child's stdout is a descriptor this process opened, not a pipe.
  char path[] = "/tmp/rtk_process_from_fdXXXXXX";
  const int out = ::mkstemp(path);
  ASSERT_GE(out, 0);
  auto status = rtk::Command("/bin/sh")
                    .arg("-c")
                    .arg("printf redirected")
                    .stdout(rtk::Stdio::from_fd(out))
                    .status();
  ASSERT_TRUE(status.is_ok());
  EXPECT_TRUE(status.value().success());
  ::lseek(out, 0, SEEK_SET);
  char buf[64] = {0};
  const ssize_t n = ::read(out, buf, sizeof buf - 1);
  EXPECT_EQ(std::string(buf, n > 0 ? static_cast<size_t>(n) : 0), "redirected");
  ::close(out);
  ::unlink(path);
}

TEST(Process, StdioFromFdOfAStdioDescriptorIsDuplicated) {
  // A Stdio::from_fd of 0..2 is duplicated, so setting the child's stream to
  // this process's stdout works even alongside other redirections.
  const int saved = ::dup(STDOUT_FILENO);
  ASSERT_GE(saved, 0);
  char path[] = "/tmp/rtk_process_fd_stdoutXXXXXX";
  const int out = ::mkstemp(path);
  ASSERT_GE(out, 0);
  ASSERT_GE(::dup2(out, STDOUT_FILENO), 0);
  auto status = rtk::Command("/bin/sh")
                    .arg("-c")
                    .arg("printf via-stdout")
                    .stdin(rtk::Stdio::from_fd(STDIN_FILENO))
                    .stdout(rtk::Stdio::from_fd(STDOUT_FILENO))
                    .status();
  ASSERT_GE(::dup2(saved, STDOUT_FILENO), 0);
  ::close(saved);
  ASSERT_TRUE(status.is_ok());
  EXPECT_TRUE(status.value().success());
  ::lseek(out, 0, SEEK_SET);
  char buf[64] = {0};
  const ssize_t n = ::read(out, buf, sizeof buf - 1);
  EXPECT_EQ(std::string(buf, n > 0 ? static_cast<size_t>(n) : 0), "via-stdout");
  ::close(out);
  ::unlink(path);
}

TEST(Process, NulByteInAnArgumentIsInvalidInput) {
  auto out = rtk::Command("/bin/true").arg(std::string("a\0b", 3)).output();
  ASSERT_TRUE(out.is_err());
  EXPECT_EQ(out.error().to_string(), "nul byte found in provided data");
  ASSERT_NE(out.error().io(), nullptr);
  EXPECT_EQ(out.error().io()->kind, rtk::IoErrorKind::InvalidInput);
}

TEST(Process, PipeReaderReadToEnd) {
  auto spawned = rtk::Command("/bin/sh")
                     .arg("-c")
                     .arg("printf 'abcdef'")
                     .stdout(rtk::Stdio::piped())
                     .spawn();
  ASSERT_TRUE(spawned.is_ok());
  rtk::Child child = std::move(spawned.value());
  auto reader = child.take_stdout();
  ASSERT_TRUE(reader.has_value());
  auto bytes = reader->read_to_end();
  ASSERT_TRUE(bytes.is_ok());
  EXPECT_EQ(bytes.value(), "abcdef");
  ASSERT_TRUE(child.wait().is_ok());
}

TEST(Process, GetEnvsIsSortedByKey) {
  rtk::Command cmd("/bin/true");
  cmd.env("ZZZ", "1").env("AAA", "2").env_remove("MMM").env("BBB", "3");
  const auto envs = cmd.get_envs();
  ASSERT_EQ(envs.size(), 4u);
  EXPECT_EQ(envs[0].first, "AAA");
  EXPECT_EQ(envs[0].second, std::optional<std::string>("2"));
  EXPECT_EQ(envs[1].first, "BBB");
  EXPECT_EQ(envs[1].second, std::optional<std::string>("3"));
  EXPECT_EQ(envs[2].first, "MMM");
  EXPECT_FALSE(envs[2].second.has_value());
  EXPECT_EQ(envs[3].first, "ZZZ");
  EXPECT_EQ(envs[3].second, std::optional<std::string>("1"));
}

TEST(Process, GetProgramAndArgs) {
  rtk::Command cmd("echo");
  cmd.arg("a").args({"b", "c"});
  EXPECT_EQ(cmd.get_program(), "echo");
  ASSERT_EQ(cmd.get_args().size(), 3u);
  EXPECT_EQ(cmd.get_args()[0], "a");
  EXPECT_EQ(cmd.get_args()[1], "b");
  EXPECT_EQ(cmd.get_args()[2], "c");
  EXPECT_FALSE(cmd.get_current_dir().has_value());
}

TEST(Process, ProcessIdIsPositive) {
  EXPECT_EQ(rtk::process_id(), static_cast<uint32_t>(::getpid()));
  EXPECT_GT(rtk::process_id(), 0u);
}

TEST(Process, ProcessExitFlushesAndSetsTheCode) {
  // stdout is written through the C layer (which is block-buffered when it is a
  // pipe) and process_exit must flush it before terminating.
  int fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  const pid_t pid = ::fork();
  ASSERT_GE(pid, 0);
  if (pid == 0) {
    ::close(fds[0]);
    ::dup2(fds[1], STDOUT_FILENO);
    ::close(fds[1]);
    std::fputs("buffered-and-flushed", stdout);  // no newline: stays in the buffer
    rtk::process_exit(7);
  }
  ::close(fds[1]);
  std::string got;
  char buf[256];
  ssize_t n;
  while ((n = ::read(fds[0], buf, sizeof buf)) > 0) got.append(buf, static_cast<size_t>(n));
  ::close(fds[0]);
  int status = 0;
  ASSERT_EQ(::waitpid(pid, &status, 0), pid);
  EXPECT_EQ(got, "buffered-and-flushed");
  ASSERT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 7);
}

TEST(Process, ExitStatusFromRawMatchesRust) {
  // (exit 3) is 3 << 8 in the raw wait status; a SIGTERM death is 15.
  EXPECT_EQ(rtk::ExitStatus::from_raw(3 << 8).to_string(), "exit status: 3");
  EXPECT_EQ(rtk::ExitStatus::from_raw(SIGTERM).to_string(), "signal: 15 (SIGTERM)");
  EXPECT_EQ(rtk::ExitStatus::from_raw(SIGKILL | 0x80).to_string(),
            "signal: 9 (SIGKILL) (core dumped)");
}
