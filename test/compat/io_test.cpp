// print!/println!/eprint! and the stdin readers, checked against the std::io
// behaviour they reproduce: a line-buffered stdout, an unbuffered stderr, and
// BufRead::lines' line splitting.
//
// The tests move fd 0/1/2 onto pipes and files to observe when bytes actually
// reach the descriptor, since that is the whole point of the buffering.
#include "compat/io.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include <cerrno>
#include <string>
#include <vector>

namespace {

/// A pipe whose ends the test owns, closed at scope exit.
struct Pipe {
  int r = -1, w = -1;
  Pipe() {
    int fds[2];
    EXPECT_EQ(::pipe(fds), 0);
    r = fds[0];
    w = fds[1];
  }
  ~Pipe() {
    if (r >= 0) ::close(r);
    if (w >= 0) ::close(w);
  }
  Pipe(const Pipe&) = delete;
  Pipe& operator=(const Pipe&) = delete;
  /// Read whatever is available without blocking.
  std::string available() {
    std::string out;
    struct pollfd p{r, POLLIN, 0};
    char buf[4096];
    while (::poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {
      ssize_t n = ::read(r, buf, sizeof buf);
      if (n <= 0) break;
      out.append(buf, static_cast<size_t>(n));
      p.revents = 0;
    }
    return out;
  }
};

/// Redirect one of the standard descriptors for the lifetime of the object,
/// restoring it (and flushing rtk's stdout buffer on both sides) afterwards.
class Redirect {
 public:
  Redirect(int fd, int to) : fd_(fd) {
    (void)rtk::io::stdout_flush();
    saved_ = ::dup(fd);
    EXPECT_EQ(::dup2(to, fd), fd);
  }
  ~Redirect() {
    (void)rtk::io::stdout_flush();
    ::dup2(saved_, fd_);
    ::close(saved_);
  }
  Redirect(const Redirect&) = delete;
  Redirect& operator=(const Redirect&) = delete;

 private:
  int fd_;
  int saved_ = -1;
};

/// A temp file that is unlinked as soon as it exists.
struct TempFile {
  int fd = -1;
  TempFile() {
    char path[] = "/tmp/rtk_io_test_XXXXXX";
    fd = ::mkstemp(path);
    if (fd >= 0) ::unlink(path);
  }
  ~TempFile() {
    if (fd >= 0) ::close(fd);
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  std::string contents() {
    std::string out;
    char buf[4096];
    ::lseek(fd, 0, SEEK_SET);
    ssize_t n;
    while ((n = ::read(fd, buf, sizeof buf)) > 0) out.append(buf, static_cast<size_t>(n));
    return out;
  }
};

// A pipe whose write end is fed to the test as fd 0. The bytes must fit the
// pipe buffer, which they do for every input these tests use.
void set_stdin_from(const std::string& bytes) {
  int fds[2];
  if (::pipe(fds) != 0) rtk::panic("pipe failed");
  if (::write(fds[1], bytes.data(), bytes.size()) != static_cast<ssize_t>(bytes.size()))
    rtk::panic("short write to the stdin pipe");
  ::close(fds[1]);
  ::dup2(fds[0], STDIN_FILENO);
  ::close(fds[0]);
}

}  // namespace

TEST(Io, StdoutWritesCompleteLinesAtOnce) {
  Pipe p;
  {
    Redirect redirect(STDOUT_FILENO, p.w);
    // "one\ntwo": the line completed by the newline is written immediately, the
    // partial line after it stays buffered, as Rust's line-buffered stdout does.
    rtk::io::print("one\ntwo");
    EXPECT_EQ(p.available(), "one\n");
    rtk::io::print("three\n");
    EXPECT_EQ(p.available(), "twothree\n");
    (void)rtk::io::stdout_flush();
    EXPECT_EQ(p.available(), "");
  }
  ::close(p.w);
  p.w = -1;
  EXPECT_EQ(p.available(), "");
}

TEST(Io, StdoutKeepsPartialLineUntilFlush) {
  Pipe p;
  {
    Redirect redirect(STDOUT_FILENO, p.w);
    rtk::io::print("no newline yet");
    EXPECT_EQ(p.available(), "");
    EXPECT_TRUE(rtk::io::stdout_flush().is_ok());
    EXPECT_EQ(p.available(), "no newline yet");
  }
  ::close(p.w);
  p.w = -1;
}

TEST(Io, StdoutFlushesWhenTheBufferExceedsEightKilobytes) {
  TempFile f;
  {
    Redirect redirect(STDOUT_FILENO, f.fd);
    std::string chunk(1000, 'x');
    // Nine kilobytes without a newline: the buffer cannot hold it all, so the
    // excess goes out before any flush.
    for (int i = 0; i < 9; ++i) rtk::io::print("{}", chunk);
  }
  EXPECT_EQ(f.contents().size(), 9000u);
}

TEST(Io, StdoutIsFlushedAtExit) {
  // The child calls exit(), so it would flush any inherited GoogleTest output.
  ASSERT_EQ(std::fflush(stdout), 0);
  int fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  pid_t pid = ::fork();
  ASSERT_GE(pid, 0);
  if (pid == 0) {
    ::close(fds[0]);
    ::dup2(fds[1], STDOUT_FILENO);
    ::close(fds[1]);
    rtk::io::print("last line, no newline");
    // exit(), not _exit(): the atexit flush is what the test is about.
    std::exit(0);
  }
  ::close(fds[1]);
  std::string out;
  char buf[256];
  ssize_t n;
  while ((n = ::read(fds[0], buf, sizeof buf)) > 0) out.append(buf, static_cast<size_t>(n));
  ::close(fds[0]);
  int status = 0;
  ASSERT_EQ(::waitpid(pid, &status, 0), pid);
  EXPECT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 0);
  EXPECT_EQ(out, "last line, no newline");
}

TEST(Io, StderrIsUnbuffered) {
  Pipe p;
  {
    Redirect redirect(STDERR_FILENO, p.w);
    rtk::io::eprint("immediately");
    EXPECT_EQ(p.available(), "immediately");
    rtk::io::eprintln(" {}", 1);
    EXPECT_EQ(p.available(), " 1\n");
  }
  ::close(p.w);
  p.w = -1;
}

TEST(Io, PrintlnAndEprintlnAppendOneNewline) {
  Pipe out, err;
  {
    Redirect redirect_out(STDOUT_FILENO, out.w);
    Redirect redirect_err(STDERR_FILENO, err.w);
    rtk::io::println();
    rtk::io::println("{} {}", 1, "a");
    rtk::io::eprintln();
    rtk::io::eprintln("{}", 2);
    (void)rtk::io::stdout_flush();
    EXPECT_EQ(out.available(), "\n1 a\n");
    EXPECT_EQ(err.available(), "\n2\n");
  }
  ::close(out.w);
  out.w = -1;
  ::close(err.w);
  err.w = -1;
}

TEST(Io, StdoutPanicsWithRustsMessageOnWriteError) {
  // SIGPIPE is default in the real binary, where a closed pipe kills the
  // process before write(2) can return EPIPE. Ignoring it here is what lets the
  // error path be observed at all.
  struct sigaction sa{}, old {};
  sa.sa_handler = SIG_IGN;
  sigaction(SIGPIPE, &sa, &old);

  Pipe p;
  ::close(p.r);
  p.r = -1;
  Redirect redirect(STDOUT_FILENO, p.w);
  try {
    rtk::io::print("x\n");
    ADD_FAILURE() << "expected a panic";
  } catch (const rtk::Panic& e) {
    EXPECT_EQ(e.message, "failed printing to stdout: Broken pipe (os error 32)");
  }
  sigaction(SIGPIPE, &old, nullptr);
}

TEST(Io, StderrPanicsWithRustsMessageOnWriteError) {
  struct sigaction sa{}, old {};
  sa.sa_handler = SIG_IGN;
  sigaction(SIGPIPE, &sa, &old);

  Pipe p;
  ::close(p.r);
  p.r = -1;
  Redirect redirect(STDERR_FILENO, p.w);
  try {
    rtk::io::eprint("x");
    ADD_FAILURE() << "expected a panic";
  } catch (const rtk::Panic& e) {
    EXPECT_EQ(e.message, "failed printing to stderr: Broken pipe (os error 32)");
  }
  sigaction(SIGPIPE, &old, nullptr);
}

TEST(Io, WriteAllReturnsTheErrorInsteadOfPanicking) {
  struct sigaction sa{}, old {};
  sa.sa_handler = SIG_IGN;
  sigaction(SIGPIPE, &sa, &old);

  Pipe p;
  ::close(p.r);
  p.r = -1;
  {
    Redirect redirect(STDOUT_FILENO, p.w);
    auto r = rtk::io::stdout_write_all("x\n");
    ASSERT_TRUE(r.is_err());
    ASSERT_NE(r.error().io(), nullptr);
    EXPECT_EQ(r.error().io()->kind, rtk::IoErrorKind::BrokenPipe);
  }
  sigaction(SIGPIPE, &old, nullptr);
}

TEST(Io, WriteAllBuffersPartialLinesLikePrint) {
  Pipe p;
  {
    Redirect redirect(STDOUT_FILENO, p.w);
    EXPECT_TRUE(rtk::io::stdout_write_all("a\nb").is_ok());
    EXPECT_EQ(p.available(), "a\n");
    EXPECT_TRUE(rtk::io::stdout_write_all("c\n").is_ok());
    EXPECT_EQ(p.available(), "bc\n");
  }
  ::close(p.w);
  p.w = -1;
}

TEST(Io, FlushOfACleanBufferSucceeds) {
  TempFile f;
  Redirect redirect(STDOUT_FILENO, f.fd);
  EXPECT_TRUE(rtk::io::stdout_flush().is_ok());
  EXPECT_TRUE(rtk::io::stdout_flush().is_ok());
  EXPECT_TRUE(rtk::io::stderr_flush().is_ok());
}

TEST(Io, StdinLinesStripsTheNewlineAndAPrecedingCarriageReturn) {
  set_stdin_from("a\r\nb\nc");
  std::vector<rtk::Result<std::string>> lines = rtk::io::stdin_lines();
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_TRUE(lines[0].is_ok());
  EXPECT_EQ(lines[0].value(), "a");
  EXPECT_EQ(lines[1].value(), "b");
  // The last line has no newline of its own and is yielded as is.
  EXPECT_EQ(lines[2].value(), "c");
}

TEST(Io, StdinLinesYieldsAnEmptyFieldForABlankLine) {
  set_stdin_from("\n\n\r\n");
  std::vector<rtk::Result<std::string>> lines = rtk::io::stdin_lines();
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_EQ(lines[0].value(), "");
  EXPECT_EQ(lines[1].value(), "");
  EXPECT_EQ(lines[2].value(), "");
}

TEST(Io, StdinLinesReportsInvalidUtf8AndContinues) {
  set_stdin_from(std::string("ok\n\xff\nlast\n"));
  std::vector<rtk::Result<std::string>> lines = rtk::io::stdin_lines();
  ASSERT_EQ(lines.size(), 3u);
  ASSERT_TRUE(lines[0].is_ok());
  EXPECT_EQ(lines[0].value(), "ok");
  // BufRead::lines yields the error and keeps going: the bad bytes are spent.
  ASSERT_TRUE(lines[1].is_err());
  ASSERT_NE(lines[1].error().io(), nullptr);
  EXPECT_EQ(lines[1].error().io()->kind, rtk::IoErrorKind::InvalidData);
  EXPECT_EQ(lines[1].error().to_string(), "stream did not contain valid UTF-8");
  ASSERT_TRUE(lines[2].is_ok());
  EXPECT_EQ(lines[2].value(), "last");
}

TEST(Io, StdinReadToStringReadsEverything) {
  set_stdin_from("line one\nline two\n");
  auto r = rtk::io::stdin_read_to_string();
  ASSERT_TRUE(r.is_ok());
  EXPECT_EQ(r.value(), "line one\nline two\n");
}

TEST(Io, StdinReadToStringAcceptsNoTrailingNewlineAndEmptyInput) {
  { 
    set_stdin_from("trailing");
    auto r = rtk::io::stdin_read_to_string();
    ASSERT_TRUE(r.is_ok());
    EXPECT_EQ(r.value(), "trailing");
  }
  {
    set_stdin_from("");
    auto r = rtk::io::stdin_read_to_string();
    ASSERT_TRUE(r.is_ok());
    EXPECT_EQ(r.value(), "");
  }
}

TEST(Io, StdinReadToStringRejectsInvalidUtf8) {
  set_stdin_from("good\xc3\x28");
  auto r = rtk::io::stdin_read_to_string();
  ASSERT_TRUE(r.is_err());
  ASSERT_NE(r.error().io(), nullptr);
  EXPECT_EQ(r.error().io()->kind, rtk::IoErrorKind::InvalidData);
  EXPECT_EQ(r.error().to_string(), "stream did not contain valid UTF-8");
}

TEST(Io, StdinReadToEndKeepsRawBytes) {
  set_stdin_from(std::string("a\xff", 2));
  auto r = rtk::io::stdin_read_to_end();
  ASSERT_TRUE(r.is_ok());
  EXPECT_EQ(r.value(), std::string("a\xff", 2));
}

TEST(Io, StdinReadLineAppendsThroughTheNewlineAndReturnsBytesRead) {
  set_stdin_from("first\nsecond\n");
  std::string out;
  auto n = rtk::io::stdin_read_line(out);
  ASSERT_TRUE(n.is_ok());
  EXPECT_EQ(n.value(), 6u);
  EXPECT_EQ(out, "first\n");
  // read_line appends rather than replaces, as Rust's does.
  auto n2 = rtk::io::stdin_read_line(out);
  ASSERT_TRUE(n2.is_ok());
  EXPECT_EQ(n2.value(), 7u);
  EXPECT_EQ(out, "first\nsecond\n");
  // End of input: 0 bytes, nothing appended.
  auto n3 = rtk::io::stdin_read_line(out);
  ASSERT_TRUE(n3.is_ok());
  EXPECT_EQ(n3.value(), 0u);
  EXPECT_EQ(out, "first\nsecond\n");
}

TEST(Io, StdinReadLineSkipsTheBytesOfAnInvalidLine) {
  set_stdin_from(std::string("\xff\nok\n"));
  std::string out;
  auto n = rtk::io::stdin_read_line(out);
  ASSERT_TRUE(n.is_err());
  EXPECT_EQ(out, "");
  auto n2 = rtk::io::stdin_read_line(out);
  ASSERT_TRUE(n2.is_ok());
  EXPECT_EQ(out, "ok\n");
}

TEST(Io, IsTerminalFollowsIsatty) {
  TempFile f;
  {
    Redirect redirect_out(STDOUT_FILENO, f.fd);
    Redirect redirect_err(STDERR_FILENO, f.fd);
    EXPECT_FALSE(rtk::io::stdout_is_terminal());
    EXPECT_FALSE(rtk::io::stderr_is_terminal());
  }
  // A pseudo-terminal, on the other hand, is one.
  int master = ::posix_openpt(O_RDWR | O_NOCTTY);
  ASSERT_GE(master, 0);
  ASSERT_EQ(::grantpt(master), 0);
  ASSERT_EQ(::unlockpt(master), 0);
  int slave = ::open(::ptsname(master), O_RDWR | O_NOCTTY);
  ASSERT_GE(slave, 0);
  {
    Redirect redirect_out(STDOUT_FILENO, slave);
    EXPECT_TRUE(rtk::io::stdout_is_terminal());
  }
  ::close(slave);
  ::close(master);
}

TEST(Io, StdinIsNotATerminalWhenItIsAPipe) {
  set_stdin_from("x");
  EXPECT_FALSE(rtk::io::stdin_is_terminal());
}

#ifdef RTK_TEST
TEST(Io, CaptureTakesOverStdoutWithoutTouchingTheDescriptor) {
  TempFile f;
  {
    Redirect redirect(STDOUT_FILENO, f.fd);
    rtk::io::begin_capture_stdout();
    rtk::io::print("{}", 1);
    rtk::io::println(" {}", 2);
    rtk::io::println();
    // A newline that would normally flush does not reach the descriptor while
    // a capture is active.
    EXPECT_EQ(f.contents(), "");
    EXPECT_EQ(rtk::io::end_capture_stdout(), "1 2\n\n");
    rtk::io::println("after");
    (void)rtk::io::stdout_flush();
    EXPECT_EQ(f.contents(), "after\n");
  }
}

TEST(Io, CaptureStartsEmptyEachTime) {
  rtk::io::begin_capture_stdout();
  rtk::io::print("first");
  EXPECT_EQ(rtk::io::end_capture_stdout(), "first");
  rtk::io::begin_capture_stdout();
  rtk::io::print("second");
  EXPECT_EQ(rtk::io::end_capture_stdout(), "second");
}

TEST(Io, CaptureDoesNotSwallowStderr) {
  Pipe err;
  {
    Redirect redirect(STDERR_FILENO, err.w);
    rtk::io::begin_capture_stdout();
    rtk::io::eprintln("err");
    EXPECT_EQ(err.available(), "err\n");
    EXPECT_EQ(rtk::io::end_capture_stdout(), "");
  }
  ::close(err.w);
  err.w = -1;
}
#endif  // RTK_TEST
