// std::process (Command, Child, ExitStatus, Output, Stdio) with Rust's semantics.
//
//   Rust                                   C++
//   Command::new("git")                    rtk::Command cmd("git");
//   cmd.arg(a).args(v)                     cmd.arg(a).args(v)            (chainable, returns Command&)
//   cmd.env(k, v) / env_remove / env_clear cmd.env(k, v) / env_remove(k) / env_clear()
//   cmd.current_dir(p)                     cmd.current_dir(p)
//   cmd.stdin(Stdio::null())               cmd.stdin(rtk::Stdio::null())  (also piped(), inherit())
//   cmd.output()?                          RTK_TRY(cmd.output())           -> rtk::Output
//   cmd.status()?                          RTK_TRY(cmd.status())           -> rtk::ExitStatus
//   cmd.spawn()?                           RTK_TRY(cmd.spawn())            -> rtk::Child
//   child.stdout.take()                    child.take_stdout()             -> std::optional<rtk::PipeReader>
//   child.wait() / try_wait / kill / id    child.wait() / try_wait() / kill() / id()
//   status.success() / code() / signal()   same names; code() and signal() return std::optional<int>
//   output.stdout (Vec<u8>)                output.stdout (std::string of bytes)
//   cmd.get_program() / get_args()         cmd.get_program() / get_args()
//
// Defaults match Rust: output() gives stdin Stdio::null() and pipes stdout and
// stderr unless set; status() and spawn() inherit all three unless set.
// The program is looked up in PATH (the child's PATH when env() set one, as
// Rust does) when it contains no '/'. A program that cannot be started is an
// Err whose io() is the errno (NotFound for ENOENT), as Rust's spawn error.
// Spawned children get default signal dispositions (SIGPIPE back to SIG_DFL),
// as Rust's std does.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace rtk {

class Stdio {
 public:
  enum class Kind { Inherit, Piped, Null, Fd };
  static Stdio inherit() { return Stdio(Kind::Inherit); }
  static Stdio piped() { return Stdio(Kind::Piped); }
  static Stdio null() { return Stdio(Kind::Null); }
  /// Stdio::from(File): the child gets a dup of this descriptor.
  static Stdio from_fd(int fd) { Stdio s(Kind::Fd); s.fd_ = fd; return s; }
  Kind kind() const { return kind_; }
  int fd() const { return fd_; }

 private:
  explicit Stdio(Kind k) : kind_(k) {}
  Kind kind_;
  int fd_ = -1;
};

/// std::process::ExitStatus
class ExitStatus {
 public:
  ExitStatus() = default;
  static ExitStatus from_raw(int wait_status) { ExitStatus s; s.raw_ = wait_status; return s; }
  bool success() const;
  /// Exit code, nullopt when killed by a signal.
  std::optional<int> code() const;
  /// ExitStatusExt::signal
  std::optional<int> signal() const;
  bool core_dumped() const;
  int into_raw() const { return raw_; }
  /// Display, as Rust prints an ExitStatus ("exit status: 1", "signal: 9 (SIGKILL)").
  std::string to_string() const;

 private:
  int raw_ = 0;
};

/// std::process::Output
struct Output {
  ExitStatus status;
  std::string stdout_;  // bytes
  std::string stderr_;  // bytes
};

/// The read end of a child's pipe (ChildStdout / ChildStderr).
class PipeReader {
 public:
  explicit PipeReader(int fd) : fd_(fd) {}
  PipeReader(PipeReader&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
  PipeReader& operator=(PipeReader&& o) noexcept;
  PipeReader(const PipeReader&) = delete;
  ~PipeReader();
  int fd() const { return fd_; }
  /// Read up to n bytes; 0 at EOF.
  Result<size_t> read(char* buf, size_t n);
  /// read_to_end
  Result<std::string> read_to_end();
  /// BufRead::read_line semantics: appends one line including its "\n"; 0 at EOF.
  Result<size_t> read_line(std::string& out);

 private:
  int fd_;
  std::string buf_;  // read-ahead for read_line
};

/// The write end of a child's stdin (ChildStdin).
class PipeWriter {
 public:
  explicit PipeWriter(int fd) : fd_(fd) {}
  PipeWriter(PipeWriter&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
  PipeWriter(const PipeWriter&) = delete;
  ~PipeWriter();
  Result<Unit> write_all(std::string_view data);
  void close();
  int fd() const { return fd_; }

 private:
  int fd_;
};

/// std::process::Child
class Child {
 public:
  Child(pid_t pid, int in_fd, int out_fd, int err_fd);
  Child(Child&&) noexcept = default;
  Child& operator=(Child&&) noexcept = default;
  uint32_t id() const { return static_cast<uint32_t>(pid_); }
  std::optional<PipeWriter> take_stdin();
  std::optional<PipeReader> take_stdout();
  std::optional<PipeReader> take_stderr();
  Result<ExitStatus> wait();
  Result<std::optional<ExitStatus>> try_wait();
  Result<Unit> kill();  // SIGKILL, as Rust's Child::kill
  /// wait_with_output: reads remaining stdout/stderr concurrently, then waits.
  Result<Output> wait_with_output() &&;

 private:
  pid_t pid_;
  std::optional<PipeWriter> stdin_;
  std::optional<PipeReader> stdout_;
  std::optional<PipeReader> stderr_;
  std::optional<ExitStatus> status_;
};

/// std::process::Command
class Command {
 public:
  explicit Command(std::string program);
  Command& arg(std::string a);
  template <typename Range>
  Command& args(const Range& r) {
    for (const auto& a : r) arg(std::string(a));
    return *this;
  }
  Command& args(std::initializer_list<std::string_view> r) {
    for (auto a : r) arg(std::string(a));
    return *this;
  }
  Command& env(std::string key, std::string value);
  Command& env_remove(std::string key);
  Command& env_clear();
  Command& current_dir(std::string dir);
  Command& stdin(Stdio s);
  Command& stdout(Stdio s);
  Command& stderr(Stdio s);

  Result<Child> spawn();
  Result<Output> output();
  Result<ExitStatus> status();

  const std::string& get_program() const { return program_; }
  const std::vector<std::string>& get_args() const { return args_; }
  /// get_envs: explicitly set (value) or removed (nullopt) variables, sorted by key.
  std::vector<std::pair<std::string, std::optional<std::string>>> get_envs() const;
  const std::optional<std::string>& get_current_dir() const { return cwd_; }

 private:
  Result<Child> spawn_with_defaults(Stdio::Kind in, Stdio::Kind out, Stdio::Kind err);
  std::string program_;
  std::vector<std::string> args_;
  std::map<std::string, std::optional<std::string>> env_;
  bool env_clear_ = false;
  std::optional<std::string> cwd_;
  std::optional<Stdio> stdin_, stdout_, stderr_;
};

/// std::process::exit — flushes stdout/stderr first, as Rust's does not need to
/// (its stdout is line-buffered behind a lock, flushed at exit).
[[noreturn]] void process_exit(int code);
/// std::process::id
uint32_t process_id();

}  // namespace rtk
