#include "compat/process.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

extern char** environ;

namespace rtk {

namespace {

// ---- UTF-8 ------------------------------------------------------------------

// `str::from_utf8(bytes).is_ok()`, as PipeReader::read_line needs it. This is
// compat/str.hpp's is_valid_utf8 (declared there, not yet translated in
// str.cpp), kept local because this file links only result.cpp; replace the
// body with `rtk::str::is_valid_utf8` once str.cpp exists.
bool is_valid_utf8(std::string_view s) {
  const auto* p = reinterpret_cast<const unsigned char*>(s.data());
  const size_t n = s.size();
  size_t i = 0;
  while (i < n) {
    const unsigned char c = p[i];
    if (c < 0x80) {
      ++i;
      continue;
    }
    size_t len;
    char32_t cp;
    if (c >= 0xc2 && c <= 0xdf) {
      len = 2;
      cp = c & 0x1f;
    } else if (c >= 0xe0 && c <= 0xef) {
      len = 3;
      cp = c & 0x0f;
    } else if (c >= 0xf0 && c <= 0xf4) {
      len = 4;
      cp = c & 0x07;
    } else {
      return false;
    }
    if (i + len > n) return false;
    for (size_t k = 1; k < len; ++k) {
      if ((p[i + k] & 0xc0) != 0x80) return false;
      cp = static_cast<char32_t>((cp << 6) | (p[i + k] & 0x3f));
    }
    if (len == 3 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) return false;
    if (len == 4 && (cp < 0x10000 || cp > 0x10ffff)) return false;
    i += len;
  }
  return true;
}

// ---- descriptors ------------------------------------------------------------

/// Closes every descriptor handed to it, on success and on every error path,
/// unless ownership has been released (the Child then owns them).
class FdCloser {
 public:
  FdCloser() = default;
  FdCloser(const FdCloser&) = delete;
  FdCloser& operator=(const FdCloser&) = delete;
  ~FdCloser() {
    for (int fd : fds_)
      if (fd >= 0) ::close(fd);
  }
  void add(int fd) {
    if (fd >= 0) fds_.push_back(fd);
  }
  void release_all() { fds_.clear(); }

 private:
  std::vector<int> fds_;
};

/// sys::pipe::pipe: every descriptor the parent creates is CLOEXEC, so a
/// descriptor other than 0, 1 and 2 never reaches a child.
Result<std::pair<int, int>> make_pipe() {
  int fds[2] = {-1, -1};
#if defined(__linux__)
  if (::pipe2(fds, O_CLOEXEC) < 0) return Err(Error::from_errno(errno));
#else
  // macOS has no pipe2.
  if (::pipe(fds) < 0) return Err(Error::from_errno(errno));
  for (int fd : fds) {
    const int flags = ::fcntl(fd, F_GETFD);
    if (flags < 0 || ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0) {
      const int err = errno;
      ::close(fds[0]);
      ::close(fds[1]);
      return Err(Error::from_errno(err));
    }
  }
#endif
  return std::make_pair(fds[0], fds[1]);
}

/// FileDesc::duplicate (F_DUPFD_CLOEXEC), used for a Stdio::from_fd of 0, 1 or
/// 2 so that the order the child's descriptors are dup2'd cannot clobber one.
Result<int> duplicate_fd(int fd) {
  const int nfd = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
  if (nfd < 0) return Err(Error::from_errno(errno));
  return nfd;
}

/// Stdio::Null: an open /dev/null, readable for stdin and writable otherwise.
Result<int> open_dev_null(bool readable) {
  const int fd = ::open("/dev/null", (readable ? O_RDONLY : O_WRONLY) | O_CLOEXEC);
  if (fd < 0) return Err(Error::from_errno(errno));
  return fd;
}

/// execvp's PATH when the environment has none: _CS_PATH ("/bin:/usr/bin" on
/// glibc, "/usr/bin:/bin:/usr/sbin:/sbin" on macOS).
std::string default_search_path() {
  char buf[1024];
  const size_t n = ::confstr(_CS_PATH, buf, sizeof buf);
  if (n > 1 && n <= sizeof buf) return std::string(buf, n - 1);
  return "/bin:/usr/bin";
}

/// io::Error::new(kind, msg) — no errno behind it.
Error io_error_msg(IoErrorKind kind, std::string message) {
  return Error::from_io(IoError::new_(kind, std::move(message)));
}

bool has_nul(std::string_view s) { return s.find('\0') != std::string_view::npos; }

/// posix_spawnattr_t / posix_spawn_file_actions_t with Rust's Drop impls.
class SpawnAttr {
 public:
  SpawnAttr() : rc_(posix_spawnattr_init(&at_)) {}
  SpawnAttr(const SpawnAttr&) = delete;
  SpawnAttr& operator=(const SpawnAttr&) = delete;
  ~SpawnAttr() {
    if (rc_ == 0) posix_spawnattr_destroy(&at_);
  }
  int rc() const { return rc_; }
  posix_spawnattr_t* get() { return &at_; }

 private:
  posix_spawnattr_t at_;
  int rc_;
};

class SpawnActions {
 public:
  SpawnActions() : rc_(posix_spawn_file_actions_init(&fa_)) {}
  SpawnActions(const SpawnActions&) = delete;
  SpawnActions& operator=(const SpawnActions&) = delete;
  ~SpawnActions() {
    if (rc_ == 0) posix_spawn_file_actions_destroy(&fa_);
  }
  int rc() const { return rc_; }
  posix_spawn_file_actions_t* get() { return &fa_; }

 private:
  posix_spawn_file_actions_t fa_;
  int rc_;
};

/// One resolved Stdio: the descriptor the child's target gets, and the parent's
/// end of the pipe when the Stdio is Piped (which the Child then owns).
struct PreparedStdio {
  int child_fd = -1;  // -1: inherit
  int parent_fd = -1;  // the parent's end of a pipe, -1 when there is none
  bool close_child_fd = false;
};

/// Stdio::to_child_stdio: Inherit, Fd, MakePipe and Null.
Result<PreparedStdio> prepare_stdio(const Stdio& stdio, bool readable) {
  PreparedStdio p;
  switch (stdio.kind()) {
    case Stdio::Kind::Inherit:
      return p;
    case Stdio::Kind::Null: {
      int fd = RTK_TRY(open_dev_null(readable));
      p.child_fd = fd;
      p.close_child_fd = true;
      return p;
    }
    case Stdio::Kind::Piped: {
      auto ends = RTK_TRY(make_pipe());
      p.child_fd = readable ? ends.first : ends.second;
      p.parent_fd = readable ? ends.second : ends.first;
      p.close_child_fd = true;
      return p;
    }
    case Stdio::Kind::Fd: {
      const int fd = stdio.fd();
      if (fd < 0) return Err(Error::from_errno(EBADF));
      // A stdio descriptor is duplicated first: the order the child's own
      // descriptors are set must not blow away one we still have to copy.
      if (fd <= 2) {
        int dup = RTK_TRY(duplicate_fd(fd));
        p.child_fd = dup;
        p.close_child_fd = true;
      } else {
        p.child_fd = fd;
      }
      return p;
    }
  }
  return Err(Error::from_errno(EINVAL));
}

void set_nonblocking(int fd, bool on) {
  const int flags = ::fcntl(fd, F_GETFL);
  if (flags < 0) return;
  if (on) {
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  } else {
    ::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
  }
}

bool would_block(int err) { return err == EAGAIN || err == EWOULDBLOCK; }

/// The nonblocking read half of read_output: appends everything available and
/// returns true at EOF, false when the pipe is merely drained for now.
Result<bool> drain_pipe(PipeReader& p, std::string& dst) {
  for (;;) {
    char buf[65536];
    ssize_t n;
    do {
      n = ::read(p.fd(), buf, sizeof buf);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
      if (would_block(errno)) return false;
      return Err(Error::from_errno(errno));
    }
    if (n == 0) return true;
    dst.append(buf, static_cast<size_t>(n));
  }
}

/// sys::process::read_output: both pipes are read in one thread, so a child
/// that fills both cannot block on the one nobody is draining yet.
Result<Unit> read_output(PipeReader& out, std::string& stdout_bytes, PipeReader& err,
                         std::string& stderr_bytes) {
  set_nonblocking(out.fd(), true);
  set_nonblocking(err.fd(), true);
  pollfd fds[2] = {{out.fd(), POLLIN, 0}, {err.fd(), POLLIN, 0}};
  for (;;) {
    int r;
    do {
      r = ::poll(fds, 2, -1);
    } while (r < 0 && errno == EINTR);
    if (r < 0) return Err(Error::from_errno(errno));
    if (fds[0].revents != 0 && RTK_TRY(drain_pipe(out, stdout_bytes))) {
      // stdout is at EOF: the rest of stderr is read in blocking mode.
      set_nonblocking(err.fd(), false);
      stderr_bytes += RTK_TRY(err.read_to_end());
      return Ok();
    }
    if (fds[1].revents != 0 && RTK_TRY(drain_pipe(err, stderr_bytes))) {
      set_nonblocking(out.fd(), false);
      stdout_bytes += RTK_TRY(out.read_to_end());
      return Ok();
    }
  }
}

/// Signal names as ExitStatus's Display prints them: " (SIGKILL)" and so on,
/// empty for a signal this platform does not name.
const char* signal_suffix(int signal) {
  switch (signal) {
    case SIGHUP: return " (SIGHUP)";
    case SIGINT: return " (SIGINT)";
    case SIGQUIT: return " (SIGQUIT)";
    case SIGILL: return " (SIGILL)";
    case SIGTRAP: return " (SIGTRAP)";
    case SIGABRT: return " (SIGABRT)";
    case SIGBUS: return " (SIGBUS)";
    case SIGFPE: return " (SIGFPE)";
    case SIGKILL: return " (SIGKILL)";
    case SIGUSR1: return " (SIGUSR1)";
    case SIGSEGV: return " (SIGSEGV)";
    case SIGUSR2: return " (SIGUSR2)";
    case SIGPIPE: return " (SIGPIPE)";
    case SIGALRM: return " (SIGALRM)";
    case SIGTERM: return " (SIGTERM)";
    case SIGCHLD: return " (SIGCHLD)";
    case SIGCONT: return " (SIGCONT)";
    case SIGSTOP: return " (SIGSTOP)";
    case SIGTSTP: return " (SIGTSTP)";
    case SIGTTIN: return " (SIGTTIN)";
    case SIGTTOU: return " (SIGTTOU)";
    case SIGURG: return " (SIGURG)";
    case SIGXCPU: return " (SIGXCPU)";
    case SIGXFSZ: return " (SIGXFSZ)";
    case SIGVTALRM: return " (SIGVTALRM)";
    case SIGPROF: return " (SIGPROF)";
    case SIGWINCH: return " (SIGWINCH)";
    case SIGIO: return " (SIGIO)";
    case SIGSYS: return " (SIGSYS)";
#if defined(SIGSTKFLT)
    case SIGSTKFLT: return " (SIGSTKFLT)";
#endif
#if defined(SIGPWR)
    case SIGPWR: return " (SIGPWR)";
#endif
#if defined(SIGEMT)
    case SIGEMT: return " (SIGEMT)";
#endif
#if defined(SIGINFO)
    case SIGINFO: return " (SIGINFO)";
#endif
    default: return "";
  }
}

}  // namespace

// ---- ExitStatus -------------------------------------------------------------

bool ExitStatus::success() const {
  // exit_ok: any wait status other than zero is a failure.
  return raw_ == 0;
}

std::optional<int> ExitStatus::code() const {
  if (!WIFEXITED(raw_)) return std::nullopt;
  return WEXITSTATUS(raw_);
}

std::optional<int> ExitStatus::signal() const {
  if (!WIFSIGNALED(raw_)) return std::nullopt;
  return WTERMSIG(raw_);
}

bool ExitStatus::core_dumped() const { return WIFSIGNALED(raw_) && WCOREDUMP(raw_); }

std::string ExitStatus::to_string() const {
  if (auto code = this->code()) {
    return fmt::format("exit status: {}", *code);
  }
  if (auto sig = signal()) {
    if (core_dumped()) return fmt::format("signal: {}{} (core dumped)", *sig, signal_suffix(*sig));
    return fmt::format("signal: {}{}", *sig, signal_suffix(*sig));
  }
  if (WIFSTOPPED(raw_)) {
    const int sig = WSTOPSIG(raw_);
    return fmt::format("stopped (not terminated) by signal: {}{}", sig, signal_suffix(sig));
  }
  if (WIFCONTINUED(raw_)) return "continued (WIFCONTINUED)";
  return fmt::format("unrecognised wait status: {} 0x{:x}", raw_,
                     static_cast<uint32_t>(raw_));
}

// ---- PipeReader -------------------------------------------------------------

PipeReader& PipeReader::operator=(PipeReader&& o) noexcept {
  if (this != &o) {
    if (fd_ >= 0) ::close(fd_);
    fd_ = o.fd_;
    o.fd_ = -1;
    buf_ = std::move(o.buf_);
    o.buf_.clear();
  }
  return *this;
}

PipeReader::~PipeReader() {
  if (fd_ >= 0) ::close(fd_);
}

Result<size_t> PipeReader::read(char* buf, size_t n) {
  if (n > 0 && !buf_.empty()) {
    // BufRead: what read_line read ahead comes out first.
    const size_t take = std::min(n, buf_.size());
    std::memcpy(buf, buf_.data(), take);
    buf_.erase(0, take);
    return take;
  }
  for (;;) {
    const ssize_t r = ::read(fd_, buf, n);
    if (r >= 0) return static_cast<size_t>(r);
    if (errno != EINTR) return Err(Error::from_errno(errno));
  }
}

Result<std::string> PipeReader::read_to_end() {
  std::string out = std::move(buf_);
  buf_.clear();
  for (;;) {
    char buf[65536];
    ssize_t r;
    do {
      r = ::read(fd_, buf, sizeof buf);
    } while (r < 0 && errno == EINTR);
    if (r < 0) return Err(Error::from_errno(errno));
    if (r == 0) return out;
    out.append(buf, static_cast<size_t>(r));
  }
}

Result<size_t> PipeReader::read_line(std::string& out) {
  // BufRead::read_line: the bytes through the next '\n', appended to `out`.
  // A line that is not UTF-8 is consumed but appended nowhere.
  std::string line;
  for (;;) {
    const size_t nl = buf_.find('\n');
    if (nl != std::string::npos) {
      line.append(buf_, 0, nl + 1);
      buf_.erase(0, nl + 1);
      break;
    }
    char chunk[8192];
    ssize_t n;
    do {
      n = ::read(fd_, chunk, sizeof chunk);
    } while (n < 0 && errno == EINTR);
    if (n < 0) return Err(Error::from_errno(errno));
    if (n == 0) {
      // EOF: whatever is left is the last, unterminated line.
      line.swap(buf_);
      buf_.clear();
      if (line.empty()) return size_t{0};
      break;
    }
    buf_.append(chunk, static_cast<size_t>(n));
  }
  if (!is_valid_utf8(line)) {
    return Err(io_error_msg(IoErrorKind::InvalidData, "stream did not contain valid UTF-8"));
  }
  out += line;
  return line.size();
}

// ---- PipeWriter -------------------------------------------------------------

PipeWriter::~PipeWriter() {
  if (fd_ >= 0) ::close(fd_);
}

Result<Unit> PipeWriter::write_all(std::string_view data) {
  size_t done = 0;
  while (done < data.size()) {
    const ssize_t n = ::write(fd_, data.data() + done, data.size() - done);
    if (n < 0) {
      if (errno == EINTR) continue;
      return Err(Error::from_errno(errno));
    }
    done += static_cast<size_t>(n);
  }
  return Ok();
}

void PipeWriter::close() {
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

// ---- Child ------------------------------------------------------------------

Child::Child(pid_t pid, int in_fd, int out_fd, int err_fd) : pid_(pid) {
  if (in_fd >= 0) stdin_.emplace(in_fd);
  if (out_fd >= 0) stdout_.emplace(out_fd);
  if (err_fd >= 0) stderr_.emplace(err_fd);
}

std::optional<PipeWriter> Child::take_stdin() {
  std::optional<PipeWriter> p = std::move(stdin_);
  stdin_.reset();
  return p;
}

std::optional<PipeReader> Child::take_stdout() {
  std::optional<PipeReader> p = std::move(stdout_);
  stdout_.reset();
  return p;
}

std::optional<PipeReader> Child::take_stderr() {
  std::optional<PipeReader> p = std::move(stderr_);
  stderr_.reset();
  return p;
}

Result<ExitStatus> Child::wait() {
  stdin_.reset();  // drop(self.stdin.take())
  if (status_) return *status_;
  int status = 0;
  pid_t pid;
  do {
    pid = ::waitpid(pid_, &status, 0);
  } while (pid < 0 && errno == EINTR);
  if (pid < 0) return Err(Error::from_errno(errno));
  status_ = ExitStatus::from_raw(status);
  return *status_;
}

Result<std::optional<ExitStatus>> Child::try_wait() {
  if (status_) return std::optional<ExitStatus>(*status_);
  int status = 0;
  pid_t pid;
  do {
    pid = ::waitpid(pid_, &status, WNOHANG);
  } while (pid < 0 && errno == EINTR);
  if (pid < 0) return Err(Error::from_errno(errno));
  if (pid == 0) return std::optional<ExitStatus>(std::nullopt);
  status_ = ExitStatus::from_raw(status);
  return std::optional<ExitStatus>(*status_);
}

Result<Unit> Child::kill() {
  // Process::send_signal: a reaped pid may be recycled, so it is not signalled
  // again — the death has happened and this is not an error.
  if (status_) return Ok();
  if (::kill(pid_, SIGKILL) < 0) return Err(Error::from_errno(errno));
  return Ok();
}

Result<Output> Child::wait_with_output() && {
  stdin_.reset();  // drop(self.stdin.take())
  std::string out_bytes;
  std::string err_bytes;
  if (stdout_ && stderr_) {
    RTK_TRY_VOID(read_output(*stdout_, out_bytes, *stderr_, err_bytes));
  } else if (stdout_) {
    out_bytes = RTK_TRY(stdout_->read_to_end());
  } else if (stderr_) {
    err_bytes = RTK_TRY(stderr_->read_to_end());
  }
  stdout_.reset();
  stderr_.reset();
  ExitStatus status = RTK_TRY(this->wait());
  Output output;
  output.status = status;
  output.stdout_ = std::move(out_bytes);
  output.stderr_ = std::move(err_bytes);
  return output;
}

// ---- Command ----------------------------------------------------------------

Command::Command(std::string program) : program_(std::move(program)) {}

Command& Command::arg(std::string a) {
  args_.push_back(std::move(a));
  return *this;
}

Command& Command::env(std::string key, std::string value) {
  env_.insert_or_assign(std::move(key), std::optional<std::string>(std::move(value)));
  return *this;
}

Command& Command::env_remove(std::string key) {
  // CommandEnv::remove: after env_clear there is nothing left to shadow.
  if (env_clear_) {
    env_.erase(key);
  } else {
    env_.insert_or_assign(std::move(key), std::nullopt);
  }
  return *this;
}

Command& Command::env_clear() {
  env_clear_ = true;
  env_.clear();
  return *this;
}

Command& Command::current_dir(std::string dir) {
  cwd_ = std::move(dir);
  return *this;
}

Command& Command::stdin(Stdio s) {
  stdin_ = s;
  return *this;
}

Command& Command::stdout(Stdio s) {
  stdout_ = s;
  return *this;
}

Command& Command::stderr(Stdio s) {
  stderr_ = s;
  return *this;
}

std::vector<std::pair<std::string, std::optional<std::string>>> Command::get_envs() const {
  std::vector<std::pair<std::string, std::optional<std::string>>> out;
  out.reserve(env_.size());
  for (const auto& [key, value] : env_) out.emplace_back(key, value);
  return out;
}

Result<Child> Command::spawn_with_defaults(Stdio::Kind in, Stdio::Kind out, Stdio::Kind err) {
  // compat/io's stdout is block-buffered where Rust's is line-buffered, so it
  // is flushed here, before a child that may inherit the same descriptor.
  std::fflush(nullptr);

  auto default_stdio = [](Stdio::Kind kind) {
    switch (kind) {
      case Stdio::Kind::Piped: return Stdio::piped();
      case Stdio::Kind::Null: return Stdio::null();
      case Stdio::Kind::Fd:
      case Stdio::Kind::Inherit: return Stdio::inherit();
    }
    return Stdio::inherit();
  };

  const Stdio child_stdin = stdin_ ? *stdin_ : default_stdio(in);
  const Stdio child_stdout = stdout_ ? *stdout_ : default_stdio(out);
  const Stdio child_stderr = stderr_ ? *stderr_ : default_stdio(err);

  // Command::saw_nul
  bool saw_nul = has_nul(program_) || (cwd_ && has_nul(*cwd_));
  for (const auto& a : args_) saw_nul = saw_nul || has_nul(a);
  for (const auto& [key, value] : env_) {
    saw_nul = saw_nul || has_nul(key) || (value && has_nul(*value));
  }
  if (saw_nul) return Err(io_error_msg(IoErrorKind::InvalidInput, "nul byte found in provided data"));

  // CommandEnv::capture_if_changed: the parent's environment with the changes
  // applied, sorted by key as Rust's BTreeMap is; None when nothing changed.
  std::vector<std::string> env_storage;
  std::vector<char*> env_ptrs;
  const bool env_changed = env_clear_ || !env_.empty();
  if (env_changed) {
    std::map<std::string, std::string> merged;
    if (!env_clear_) {
      for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
        const char* entry = *e;
        const char* eq = std::strchr(entry, '=');
        if (eq == nullptr) continue;
        merged[std::string(entry, static_cast<size_t>(eq - entry))] = std::string(eq + 1);
      }
    }
    for (const auto& [key, value] : env_) {
      if (value) {
        merged[key] = *value;
      } else {
        merged.erase(key);
      }
    }
    env_storage.reserve(merged.size());
    for (const auto& [key, value] : merged) env_storage.push_back(key + "=" + value);
    env_ptrs.reserve(env_storage.size() + 1);
    for (auto& s : env_storage) env_ptrs.push_back(s.data());
    env_ptrs.push_back(nullptr);
  }
  char** const envp = env_changed ? env_ptrs.data() : environ;

  SpawnAttr attr;
  if (attr.rc() != 0) return Err(Error::from_errno(attr.rc()));
  // Inherit the signal mask from this process rather than resetting it, and put
  // SIGPIPE back to its default disposition, as Rust's std does.
  {
    sigset_t defaults;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    if (posix_spawnattr_setsigdefault(attr.get(), &defaults) != 0)
      return Err(Error::from_errno(errno));
    if (posix_spawnattr_setflags(attr.get(), POSIX_SPAWN_SETSIGDEF) != 0)
      return Err(Error::from_errno(errno));
  }

  SpawnActions actions;
  if (actions.rc() != 0) return Err(Error::from_errno(actions.rc()));
  if (cwd_) {
    const int rc = posix_spawn_file_actions_addchdir_np(actions.get(), cwd_->c_str());
    if (rc != 0) return Err(Error::from_errno(rc));
  }

  // The child's ends we created (a pipe's read/write end, an /dev/null, a dup of
  // a stdio from_fd) are closed in the parent on every path; a from_fd borrowed
  // from the caller is left alone, as Rust's dup2 action leaves it alone. The
  // parent's ends of the pipes are closed unless they move into a Child.
  FdCloser child_ends;
  FdCloser parent_ends;
  PreparedStdio p_in = RTK_TRY(prepare_stdio(child_stdin, true));
  child_ends.add(p_in.close_child_fd ? p_in.child_fd : -1);
  parent_ends.add(p_in.parent_fd);
  PreparedStdio p_out = RTK_TRY(prepare_stdio(child_stdout, false));
  child_ends.add(p_out.close_child_fd ? p_out.child_fd : -1);
  parent_ends.add(p_out.parent_fd);
  PreparedStdio p_err = RTK_TRY(prepare_stdio(child_stderr, false));
  child_ends.add(p_err.close_child_fd ? p_err.child_fd : -1);
  parent_ends.add(p_err.parent_fd);
  const int targets[3] = {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO};
  const PreparedStdio* prepared[3] = {&p_in, &p_out, &p_err};
  for (int i = 0; i < 3; ++i) {
    if (prepared[i]->child_fd < 0) continue;
    const int rc = posix_spawn_file_actions_adddup2(actions.get(), prepared[i]->child_fd, targets[i]);
    if (rc != 0) return Err(Error::from_errno(rc));
  }

  // The program: a name without '/' is looked up in the PATH the child will
  // have, which is the command's own PATH when env()/env_clear() changed it and
  // the parent's otherwise; unset, execvp's _CS_PATH applies.
  std::vector<std::string> candidates;
  if (program_.find('/') != std::string::npos) {
    candidates.push_back(program_);
  } else {
    std::string path;
    auto it = env_.find("PATH");
    if (it != env_.end()) {
      path = it->second ? *it->second : default_search_path();
    } else if (env_clear_) {
      path = default_search_path();
    } else {
      const char* parent_path = std::getenv("PATH");
      path = parent_path != nullptr ? parent_path : default_search_path();
    }
    size_t start = 0;
    for (;;) {
      const size_t colon = path.find(':', start);
      const std::string dir =
          colon == std::string::npos ? path.substr(start) : path.substr(start, colon - start);
      // An empty component is the current directory.
      candidates.push_back(dir.empty() ? program_ : dir + "/" + program_);
      if (colon == std::string::npos) break;
      start = colon + 1;
    }
  }

  std::vector<char*> argv;
  argv.reserve(args_.size() + 2);
  argv.push_back(program_.data());
  for (auto& a : args_) argv.push_back(a.data());
  argv.push_back(nullptr);

  // execvp's error preference: a candidate that exists but cannot be executed
  // is what the caller is told about, even when a later one is merely absent.
  int last_errno = ENOENT;
  bool saw_eacces = false;
  // CommandEnv::have_changed_path: an env()/env_remove() of PATH, or env_clear.
  const bool path_changed = env_clear_ || env_.find("PATH") != env_.end();
  for (const auto& candidate : candidates) {
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, candidate.c_str(), actions.get(), attr.get(), argv.data(), envp);
    if (rc == 0) {
      // The parent's pipe ends move into the child handle, which now owns them.
      parent_ends.release_all();
      return Child(pid, p_in.parent_fd, p_out.parent_fd, p_err.parent_fd);
    }
    // execvp runs a script it found through PATH with /bin/sh when the header is
    // not recognized. Rust only takes that path (fork+execvp) when env()/env_
    // clear() changed PATH and the program has no '/': otherwise it calls
    // posix_spawn directly and ENOEXEC is returned as it is.
    if (rc == ENOEXEC && path_changed && program_.find('/') == std::string::npos) {
      std::vector<char*> shell_argv;
      shell_argv.reserve(args_.size() + 3);
      shell_argv.push_back(const_cast<char*>("/bin/sh"));
      shell_argv.push_back(const_cast<char*>(candidate.c_str()));
      for (auto& a : args_) shell_argv.push_back(a.data());
      shell_argv.push_back(nullptr);
      pid_t shell_pid = -1;
      const int shell_rc =
          posix_spawn(&shell_pid, "/bin/sh", actions.get(), attr.get(), shell_argv.data(), envp);
      if (shell_rc == 0) {
        parent_ends.release_all();
        return Child(shell_pid, p_in.parent_fd, p_out.parent_fd, p_err.parent_fd);
      }
      return Err(Error::from_errno(shell_rc));
    }
    last_errno = rc;
    if (rc == EACCES) saw_eacces = true;
    // ENOENT and friends: the next directory of PATH is tried.
    if (rc == EACCES || rc == ENOENT || rc == ENOTDIR || rc == EISDIR || rc == ENOEXEC ||
        rc == ENODEV || rc == ESTALE || rc == ETIMEDOUT) {
      continue;
    }
    break;
  }
  return Err(Error::from_errno(saw_eacces ? EACCES : last_errno));
}

Result<Child> Command::spawn() {
  return spawn_with_defaults(Stdio::Kind::Inherit, Stdio::Kind::Inherit, Stdio::Kind::Inherit);
}

Result<Output> Command::output() {
  Child child = RTK_TRY(spawn_with_defaults(Stdio::Kind::Null, Stdio::Kind::Piped, Stdio::Kind::Piped));
  return std::move(child).wait_with_output();
}

Result<ExitStatus> Command::status() {
  Child child = RTK_TRY(spawn_with_defaults(Stdio::Kind::Inherit, Stdio::Kind::Inherit, Stdio::Kind::Inherit));
  return child.wait();
}

// ---- process ----------------------------------------------------------------

void process_exit(int code) {
  // Rust's process::exit flushes stdout/stderr (rt::cleanup) and then calls the
  // libc exit; the C streams are flushed here for the same effect.
  std::fflush(nullptr);
  std::exit(code);
}

uint32_t process_id() { return static_cast<uint32_t>(::getpid()); }

}  // namespace rtk
