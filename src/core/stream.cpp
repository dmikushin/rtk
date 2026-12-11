#include "core/stream.hpp"

#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

#include "core/runner.hpp"
#include "core/utils.hpp"

namespace rtk::core::stream {

namespace detail {

rtk::Result<size_t> SliceReader::read(char* buf, size_t n) {
  const size_t left = bytes_.size() - pos_;
  const size_t take = left < n ? left : n;
  if (take != 0) {
    std::memcpy(buf, bytes_.data() + pos_, take);
    pos_ += take;
  }
  return take;
}

}  // namespace detail

#ifdef RTK_TEST
RegexBlockFilter::RegexBlockFilter(std::string_view tool_name_, std::string_view start_pattern)
    : start_re([&] {
        rtk::Result<rtk::Regex> compiled = rtk::Regex::new_(start_pattern);
        if (compiled.is_err()) {
          rtk::panic(fmt::format("RegexBlockFilter: bad pattern '{}': {}", start_pattern,
                                 compiled.error().to_string()));
        }
        return std::move(compiled).value();
      }()),
      tool_name(tool_name_) {}

RegexBlockFilter RegexBlockFilter::skip_prefix(std::string_view prefix) {
  skip_prefixes_.push_back(std::string(prefix));
  return std::move(*this);
}

RegexBlockFilter RegexBlockFilter::skip_prefixes(
    const std::vector<std::string_view>& prefixes) {
  for (const std::string_view p : prefixes) {
    skip_prefixes_.push_back(std::string(p));
  }
  return std::move(*this);
}

bool RegexBlockFilter::should_skip(std::string_view line) {
  for (const std::string& p : skip_prefixes_) {
    if (rtk::str::starts_with(line, p)) {
      return true;
    }
  }
  return false;
}

bool RegexBlockFilter::is_block_start(std::string_view line) {
  if (start_re.is_match(line)) {
    block_count += 1;
    return true;
  }
  return false;
}

bool RegexBlockFilter::is_block_continuation(std::string_view line,
                                             const std::vector<std::string>& block) {
  (void)block;
  return rtk::str::starts_with(line, ' ') || rtk::str::starts_with(line, '\t');
}

std::optional<std::string> RegexBlockFilter::format_summary(int32_t exit_code,
                                                            std::string_view raw) const {
  (void)exit_code;
  (void)raw;
  if (block_count == 0) {
    return fmt::format("{}: no errors found\n", tool_name);
  }
  return fmt::format("{}: {} blocks in output\n", tool_name, block_count);
}
#endif

FilterMode FilterMode::Streaming(std::unique_ptr<StreamFilter> filter) {
  FilterMode m;
  m.tag_ = Tag::Streaming;
  m.streaming_ = std::move(filter);
  return m;
}

FilterMode FilterMode::Buffered(std::function<std::string(std::string_view)> filter_fn) {
  FilterMode m;
  m.tag_ = Tag::Buffered;
  m.buffered_ = std::move(filter_fn);
  return m;
}

FilterMode FilterMode::CaptureOnly() {
  FilterMode m;
  m.tag_ = Tag::CaptureOnly;
  return m;
}

FilterMode FilterMode::Passthrough() {
  FilterMode m;
  m.tag_ = Tag::Passthrough;
  return m;
}

StdinMode StdinMode::Inherit() {
  StdinMode m;
  m.tag_ = Tag::Inherit;
  return m;
}

StdinMode StdinMode::Filter(std::unique_ptr<StdinFilter> filter) {
  StdinMode m;
  m.tag_ = Tag::Filter;
  m.filter_ = std::move(filter);
  return m;
}

StdinMode StdinMode::Null() {
  StdinMode m;
  m.tag_ = Tag::Null;
  return m;
}

namespace {

// #2375
// ---- signal_relay ------------------------------------------------------------
//
// `mod signal_relay`, unix half: libc signal()/raise()/kill() called 1:1, with the three
// statics the Rust module keeps between the handler and the poller thread.

const rtk::Duration POLL = rtk::Duration::from_millis(25);
const rtk::Duration KILL_GRACE = rtk::Duration::from_millis(750);
const rtk::Duration EXIT_GRACE = rtk::Duration::from_millis(750);

std::atomic<uint32_t> CHILD_PID{0};
std::atomic<int32_t> RELAYED{0};
std::atomic<bool> FINISHED{false};

/// `thread::sleep`.
void sleep_for(rtk::Duration d) {
  std::this_thread::sleep_for(std::chrono::nanoseconds(d.as_nanos()));
}

extern "C" void relay(int sig) {
  const uint32_t pid = CHILD_PID.load(std::memory_order_seq_cst);
  if (pid == 0 || RELAYED.exchange(sig, std::memory_order_seq_cst) != 0) {
    ::signal(sig, SIG_DFL);
    ::raise(sig);
    return;
  }
  ::kill(static_cast<pid_t>(pid), sig);
}

void escalate(uint32_t pid) {
  sleep_for(KILL_GRACE);
  if (FINISHED.load(std::memory_order_seq_cst)) {
    return;
  }
  ::kill(static_cast<pid_t>(pid), SIGKILL);
  sleep_for(EXIT_GRACE);
  if (FINISHED.load(std::memory_order_seq_cst)) {
    return;
  }
  const int32_t sig = RELAYED.load(std::memory_order_seq_cst);
  ::signal(sig, SIG_DFL);
  ::raise(sig);
}

std::optional<int32_t> relayed() {
  const int32_t sig = RELAYED.load(std::memory_order_seq_cst);
  if (sig == 0) {
    return std::nullopt;
  }
  return sig;
}

struct Relay {
  static Relay install(uint32_t pid) {
    CHILD_PID.store(pid, std::memory_order_seq_cst);
    RELAYED.store(0, std::memory_order_seq_cst);
    FINISHED.store(false, std::memory_order_seq_cst);
    for (const int sig : {SIGINT, SIGTERM}) {
      void (*const previous)(int) = ::signal(sig, relay);
      if (previous == SIG_IGN) {
        ::signal(sig, SIG_IGN);
      }
    }
    // The poller touches only the statics above and its own copy of `pid`, so it outlives the
    // `Relay` handle exactly when the Rust thread does: it is detached, and stops on FINISHED.
    std::thread([pid] {
      while (!FINISHED.load(std::memory_order_seq_cst)) {
        if (RELAYED.load(std::memory_order_seq_cst) != 0) {
          escalate(pid);
          return;
        }
        sleep_for(POLL);
      }
    }).detach();
    return Relay{};
  }

  Relay() = default;

  ~Relay() {
    FINISHED.store(true, std::memory_order_seq_cst);
    CHILD_PID.store(0, std::memory_order_seq_cst);
    for (const int sig : {SIGINT, SIGTERM}) {
      if (::signal(sig, SIG_DFL) == SIG_IGN) {
        ::signal(sig, SIG_IGN);
      }
    }
  }

  Relay(const Relay&) = delete;
  Relay& operator=(const Relay&) = delete;
};

/// `io::stdin().lock()` as a `Read`: raw bytes from fd 0, so `read_lines_lossy` does the line
/// splitting and decoding itself.
class StdinReader {
 public:
  rtk::Result<size_t> read(char* buf, size_t n) {
    for (;;) {
      const ssize_t got = ::read(STDIN_FILENO, buf, n);
      if (got < 0) {
        if (errno == EINTR) {
          continue;
        }
        return rtk::Err(rtk::IoError::from_errno(errno));
      }
      return static_cast<size_t>(got);
    }
  }
};

/// One `mpsc` item: `enum StreamLine { Stdout(String), Stderr(String) }`.
enum class StreamLineTag { Stdout, Stderr };

struct StreamLine {
  StreamLineTag tag = StreamLineTag::Stdout;
  std::string line;
};

/// `std::sync::mpsc::channel::<StreamLine>()`: unbounded, FIFO, two senders and one receiver.
/// `send` is `tx.send(..).is_err()`, `recv` is one turn of `for msg in rx`.
class StreamLineChannel {
 public:
  StreamLineChannel() = default;
  StreamLineChannel(const StreamLineChannel&) = delete;
  StreamLineChannel& operator=(const StreamLineChannel&) = delete;

  void clone_sender() {
    std::lock_guard<std::mutex> lock(mu_);
    ++senders_;
  }

  bool send(StreamLine&& msg) {
    std::lock_guard<std::mutex> lock(mu_);
    if (receiver_gone_) {
      return false;
    }
    queue_.push_back(std::move(msg));
    ready_.notify_one();
    return true;
  }

  bool recv(StreamLine& out) {
    std::unique_lock<std::mutex> lock(mu_);
    for (;;) {
      if (!queue_.empty()) {
        out = std::move(queue_.front());
        queue_.pop_front();
        return true;
      }
      if (senders_ == 0) {
        return false;
      }
      ready_.wait(lock);
    }
  }

  void drop_sender() {
    std::lock_guard<std::mutex> lock(mu_);
    --senders_;
    ready_.notify_all();
  }

 private:
  std::mutex mu_;
  std::condition_variable ready_;
  std::deque<StreamLine> queue_;
  size_t senders_ = 1;
  bool receiver_gone_ = false;
};

}  // namespace

// #2375
void die_by_relayed_signal() {
  const std::optional<int32_t> sig = relayed();
  if (!sig.has_value()) {
    return;
  }
  ::signal(*sig, SIG_DFL);
  ::raise(*sig);
}

int32_t status_to_exit_code(rtk::ExitStatus status) {
  const std::optional<int> code = status.code();
  if (code.has_value()) {
    // An MSYS/Cygwin child killed by a signal reports `signal << 8` (#5073).
    const std::optional<int32_t> sig = rtk::core::utils::msys_signal(*code);
    return sig.has_value() ? 128 + *sig : *code;
  }
  const std::optional<int> sig = status.signal();
  if (sig.has_value()) {
    return 128 + *sig;
  }
  return 1;
}

rtk::Result<StreamResult> run_streaming(rtk::Command& cmd, StdinMode stdin_mode,
                                        FilterMode stdout_mode) {
  if (stdout_mode.tag() == FilterMode::Tag::Passthrough) {
    switch (stdin_mode.tag()) {
      case StdinMode::Tag::Inherit:
        cmd.stdin(rtk::Stdio::inherit());
        break;
      default:
        cmd.stdin(rtk::Stdio::null());
        break;
    }
    cmd.stdout(rtk::Stdio::inherit());
    cmd.stderr(rtk::Stdio::inherit());
    rtk::ExitStatus status = RTK_TRY(cmd.status().context("Failed to spawn process"));
    StreamResult r;
    r.exit_code = status_to_exit_code(status);
    r.raw = std::string();
    r.raw_stdout = std::string();
    r.raw_stderr = std::string();
    r.filtered = std::string();
    return r;
  }

  switch (stdin_mode.tag()) {
    case StdinMode::Tag::Inherit:
      cmd.stdin(rtk::Stdio::inherit());
      break;
    case StdinMode::Tag::Filter:
    case StdinMode::Tag::Null:
      cmd.stdin(rtk::Stdio::piped());
      break;
  }
  cmd.stdout(rtk::Stdio::piped());
  cmd.stderr(rtk::Stdio::piped());

  // ISSUE #897: ChildGuard RAII prevents zombie processes.
  struct ChildGuard {
    rtk::Child child;
    explicit ChildGuard(rtk::Child c) : child(std::move(c)) {}
    ~ChildGuard() { (void)child.wait(); }  // self.0.wait().ok()
    ChildGuard(const ChildGuard&) = delete;
    ChildGuard& operator=(const ChildGuard&) = delete;
  };

  const bool is_streaming = stdout_mode.tag() == FilterMode::Tag::Streaming;

  ChildGuard child(RTK_TRY(cmd.spawn().context("Failed to spawn process")));
  const Relay _signal_relay = Relay::install(child.child.id());

  std::optional<std::thread> stdin_thread;
  switch (stdin_mode.tag()) {
    case StdinMode::Tag::Filter: {
      std::unique_ptr<StdinFilter> filter = stdin_mode.take_filter();
      rtk::PipeWriter child_stdin =
          RTK_TRY(rtk::context(child.child.take_stdin(), "No child stdin handle"));
      stdin_thread.emplace(
          [writer = std::move(child_stdin), filter = std::move(filter)]() mutable {
            try {
            // Rust wraps the handle in a BufWriter; PipeWriter has no buffer, so each line is
            // written straight through. The content and the error check are the same.
            auto stdin_handle = StdinReader();
            for (auto lines = detail::read_lines_lossy(std::move(stdin_handle));;) {
              std::string line;
              if (!lines.next(line)) {
                break;
              }
              const std::optional<std::string> out = filter->feed_line(line);
              if (out.has_value()) {
                const std::string written = fmt::format("{}\n", *out);
                if (writer.write_all(written).is_err()) {
                  break;
                }
              }
            }
            const std::string tail = filter->flush();
            if (!tail.empty()) {
              (void)writer.write_all(tail);  // .ok()
            }
            } catch (const rtk::Panic&) {
              // A panicking thread is joined with `.ok()` in Rust, so the panic stops the
              // thread and nothing else.
            }
          });
      break;
    }
    case StdinMode::Tag::Null:
      (void)child.child.take_stdin();
      break;
    case StdinMode::Tag::Inherit:
      break;
  }

  rtk::PipeReader stdout_reader =
      RTK_TRY(rtk::context(child.child.take_stdout(), "No child stdout handle"));
  rtk::PipeReader stderr_reader =
      RTK_TRY(rtk::context(child.child.take_stderr(), "No child stderr handle"));
  std::string raw_stdout;
  std::string raw_stderr;
  std::string filtered;
  bool capped_out = false;
  bool capped_err = false;
  std::unique_ptr<StreamFilter> saved_filter;
  bool filter_fd_is_stderr = false;

  if (is_streaming) {
    // `mpsc::channel` is `Arc`-backed in Rust, so the receiver may be dropped while the reader
    // threads still hold their senders; a `shared_ptr` gives the senders that same guarantee
    // on the early `return` below.
    auto channel_owner = std::make_shared<StreamLineChannel>();
    StreamLineChannel& channel = *channel_owner;
    channel.clone_sender();  // tx_out = tx.clone()
    std::thread stdout_thread(
        [channel = channel_owner, stdout = std::move(stdout_reader)]() mutable {
          try {
            for (auto lines = detail::read_lines_lossy(std::move(stdout));;) {
              std::string line;
              if (!lines.next(line)) {
                break;
              }
              if (!channel->send(StreamLine{StreamLineTag::Stdout, std::move(line)})) {
                break;
              }
            }
          } catch (const rtk::Panic&) {
            // `stdout_thread.join().ok()`: the panic ends this thread only. The sender is
            // still dropped, as the unwinding Rust thread drops it.
          }
          channel->drop_sender();
        });
    std::thread stderr_thread(
        [channel = channel_owner, stderr = std::move(stderr_reader)]() mutable {
          try {
            for (auto lines = detail::read_lines_lossy(std::move(stderr));;) {
              std::string line;
              if (!lines.next(line)) {
                break;
              }
              if (!channel->send(StreamLine{StreamLineTag::Stderr, std::move(line)})) {
                break;
              }
            }
          } catch (const rtk::Panic&) {
            // `stderr_thread.join().ok()`, as above.
          }
          channel->drop_sender();
        });

    if (stdout_mode.tag() == FilterMode::Tag::Streaming) {
      std::unique_ptr<StreamFilter> filter = stdout_mode.take_streaming();

      for (StreamLine msg{}; channel.recv(msg);) {
        // for msg in rx
        const bool is_stderr = msg.tag == StreamLineTag::Stderr;
        const std::string& line = msg.line;
        if (is_stderr) {
          if (!capped_err) {
            if (raw_stderr.size() + line.size() < RAW_CAP) {
              raw_stderr.append(line);
              raw_stderr.push_back('\n');
            } else {
              capped_err = true;
              rtk::io::eprintln("[rtk] warning: stderr exceeds 10 MiB — capture truncated");
            }
          }
        } else if (!capped_out) {
          if (raw_stdout.size() + line.size() < RAW_CAP) {
            raw_stdout.append(line);
            raw_stdout.push_back('\n');
          } else {
            capped_out = true;
            rtk::io::eprintln("[rtk] warning: stdout exceeds 10 MiB — filter input truncated");
          }
        }
        filter_fd_is_stderr = is_stderr;
        const std::optional<std::string> output = filter->feed_line(line);
        if (output.has_value()) {
          filtered.append(*output);
          rtk::Result<rtk::Unit> written = is_stderr ? rtk::io::stderr_write_all(*output)
                                                     : rtk::io::stdout_write_all(*output);
          if (written.is_err()) {
            const rtk::IoError* err = written.error().io();
            if (err != nullptr && err->kind == rtk::IoErrorKind::BrokenPipe) {
              break;
            }
            return rtk::Err(std::move(written).error());
          }
        }
      }
      const std::string tail = filter->flush();
      filtered.append(tail);
      rtk::Result<rtk::Unit> flushed = filter_fd_is_stderr
                                           ? rtk::io::stderr_write_all(tail)
                                           : rtk::io::stdout_write_all(tail);
      if (flushed.is_err()) {
        const rtk::IoError* err = flushed.error().io();
        if (!(err != nullptr && err->kind == rtk::IoErrorKind::BrokenPipe)) {
          return rtk::Err(std::move(flushed).error());
        }
      }
      saved_filter = std::move(filter);
    }

    stdout_thread.join();  // .ok()
    stderr_thread.join();  // .ok()
  } else {
    // `std::thread::join` discards a thread's return value, so the `String` the Rust closure
    // returns, and the payload a panicking one would carry, arrive through this record.
    struct StderrOutcome {
      std::string raw_err;
      std::optional<std::string> panic;
    };
    auto stderr_outcome = std::make_shared<StderrOutcome>();
    std::thread stderr_thread([stderr = std::move(stderr_reader), stderr_outcome]() mutable {
      try {
        std::string raw_err;
        bool capped = false;
        for (auto lines = detail::read_lines_lossy(std::move(stderr));;) {
          std::string line;
          if (!lines.next(line)) {
            break;
          }
          if (raw_err.size() + line.size() < RAW_CAP) {
            raw_err.append(line);
            raw_err.push_back('\n');
          } else if (!capped) {
            capped = true;
          }
        }
        stderr_outcome->raw_err = std::move(raw_err);
      } catch (const rtk::Panic& p) {
        stderr_outcome->panic = p.message;
      }
    });

    if (stdout_mode.tag() == FilterMode::Tag::Buffered) {
      for (auto lines = detail::read_lines_lossy(std::move(stdout_reader));;) {
        std::string line;
        if (!lines.next(line)) {
          break;
        }
        if (raw_stdout.size() + line.size() < RAW_CAP) {
          raw_stdout.append(line);
          raw_stdout.push_back('\n');
        } else if (!capped_out) {
          capped_out = true;
          rtk::io::eprintln("[rtk] warning: output exceeds 10 MiB — filter input truncated");
        }
      }
      // The boxed function is read here rather than moved out of `stdout_mode`: this is its
      // last use, so the copy of a `std::function` is the move.
      const std::function<std::string(std::string_view)> filter_fn = *stdout_mode.buffered();
      filtered = [&]() -> std::string {
        try {
          return filter_fn(raw_stdout);
        } catch (const rtk::Panic&) {
          rtk::io::eprintln("[rtk] warning: filter panicked — passing through raw output");
          return raw_stdout;
        }
      }();
      rtk::Result<rtk::Unit> written = rtk::io::stdout_write_all(filtered);
      if (written.is_err()) {
        const rtk::IoError* err = written.error().io();
        if (!(err != nullptr && err->kind == rtk::IoErrorKind::BrokenPipe)) {
          return rtk::Err(std::move(written).error());
        }
      }
    } else if (stdout_mode.tag() == FilterMode::Tag::CaptureOnly) {
      for (auto lines = detail::read_lines_lossy(std::move(stdout_reader));;) {
        std::string line;
        if (!lines.next(line)) {
          break;
        }
        if (raw_stdout.size() + line.size() < RAW_CAP) {
          raw_stdout.append(line);
          raw_stdout.push_back('\n');
        } else if (!capped_out) {
          capped_out = true;
          rtk::io::eprintln("[rtk] warning: output exceeds 10 MiB — filter input truncated");
        }
      }
      filtered = raw_stdout;
    } else if (stdout_mode.tag() == FilterMode::Tag::Passthrough) {
      rtk::panic("internal error: entered unreachable code: handled by early-return above");
    } else {
      rtk::panic("internal error: entered unreachable code: handled by is_streaming branch");
    }

    // `stderr_thread.join().unwrap_or_else(..)`: a panicking reader thread yields "" and the
    // warning, as Rust's does.
    stderr_thread.join();
    if (stderr_outcome->panic.has_value()) {
      rtk::io::eprintln("[rtk] warning: stderr reader thread panicked: {}",
                        rtk::str::debug(*stderr_outcome->panic));
      raw_stderr = std::string();
    } else {
      raw_stderr = std::move(stderr_outcome->raw_err);
    }
  }
  if (stdin_thread.has_value()) {
    stdin_thread->join();  // .ok()
  }

  rtk::ExitStatus status = RTK_TRY(child.child.wait().context("Failed to wait for child"));
  const int32_t exit_code = status_to_exit_code(status);
  const std::string raw = fmt::format("{}{}", raw_stdout, raw_stderr);

  if (saved_filter != nullptr) {
    const std::optional<std::string> post = saved_filter->on_exit(exit_code, raw);
    if (post.has_value()) {
      filtered.append(*post);
      rtk::Result<rtk::Unit> written = filter_fd_is_stderr ? rtk::io::stderr_write_all(*post)
                                                           : rtk::io::stdout_write_all(*post);
      if (written.is_err()) {
        const rtk::IoError* err = written.error().io();
        if (!(err != nullptr && err->kind == rtk::IoErrorKind::BrokenPipe)) {
          return rtk::Err(std::move(written).error());
        }
      }
    }
  }

  StreamResult result;
  result.exit_code = exit_code;
  result.raw = raw;
  result.raw_stdout = std::move(raw_stdout);
  result.raw_stderr = std::move(raw_stderr);
  result.filtered = std::move(filtered);
  return result;
}


namespace {

/// A usage page is not the output a filter reads: handed one, a filter built for the tool's
/// normal output reports an empty run, which is how `pnpm outdated --help` became
/// "48 outdated packages" and `jest --help` lost 24 KB of its 26 (#4198). Show it as the
/// tool printed it and end with the tool's own code: there is no captured output to hand
/// back, and an empty capture would get a summary written under it.
rtk::Result<rtk::Unit> show_usage_if_asked(rtk::Command& cmd) {
  if (!rtk::core::runner::requests_help(cmd)) {
    return rtk::Ok();
  }
  const std::string program = cmd.get_program();  // to_string_lossy().into_owned()
  rtk::ExitStatus status = RTK_TRY(cmd.stdout(rtk::Stdio::inherit())
                                       .stderr(rtk::Stdio::inherit())
                                       .status()
                                       .with_context([&] { return fmt::format("Failed to execute {}", program); }));
  rtk::process_exit(rtk::core::utils::exit_code_from_status(status, program));
}

rtk::Result<CaptureBytes> capture_raw(rtk::Command& cmd);

/// Run `cmd` to completion, decode what it wrote, and report the exit code.
///
/// A process killed by a signal has no exit code of its own, and returning
/// only the synthesized `128 + signal` hides why it died. `exit_code_from_output`
/// announces that on stderr, so callers moving here from a hand-rolled
/// `.output()` keep the diagnostic instead of losing it. The program name is
/// used as the label so no call site has to pass one.
rtk::Result<CaptureResult> capture(rtk::Command& cmd) {
  CaptureBytes raw = RTK_TRY(capture_raw(cmd));
  CaptureResult r;
  r.stdout = rtk::core::utils::decode_process_output(raw.stdout);
  r.stderr = rtk::core::utils::decode_process_output(raw.stderr);
  r.exit_code = raw.exit_code;
  return r;
}

/// Run `cmd` to completion and return its raw bytes plus a signal-aware exit code.
/// The single spot that turns an `ExitStatus` into a code via
/// [`exit_code_from_output`](super::utils::exit_code_from_output) — so the
/// `process terminated by signal N` diagnostic is emitted uniformly whether the
/// caller decodes the bytes ([`capture`]) or keeps them raw ([`exec_capture_bytes`]),
/// instead of the raw path silently dropping it.
rtk::Result<CaptureBytes> capture_raw(rtk::Command& cmd) {
  const std::string program = cmd.get_program();  // to_string_lossy().into_owned()
  rtk::Output output = RTK_TRY(cmd.output().context("Failed to execute command"));
  const int32_t exit_code = rtk::core::utils::exit_code_from_output(output, program);
  CaptureBytes r;
  r.stdout = std::move(output.stdout_);
  r.stderr = std::move(output.stderr_);
  r.exit_code = exit_code;
  return r;
}

}  // namespace

rtk::Result<CaptureResult> exec_capture(rtk::Command& cmd) {
  cmd.stdin(rtk::Stdio::null());
  RTK_TRY_VOID(show_usage_if_asked(cmd));
  return capture(cmd);
}

/// Like [`exec_capture`] but inherits stdin so a wrapped engine can read a piped stdin, and
/// without the usage guard: its callers pass the caller's argv through verbatim or decide on
/// it first.
rtk::Result<CaptureResult> exec_capture_stdin(rtk::Command& cmd) {
  cmd.stdin(rtk::Stdio::inherit());
  return capture(cmd);
}

/// Buffered capture with verbatim decoded streams, stdin and cancellation relay.
///
/// Unlike the line-oriented streaming runner, this preserves CRLF and a missing
/// final newline and does not cap either stream. The caller must emit the result,
/// flush its output, then call [`die_by_relayed_signal`], as the shared runner does.
rtk::Result<CaptureResult> exec_capture_stdin_with_relay(rtk::Command& cmd) {
  cmd.stdin(rtk::Stdio::inherit());
  cmd.stdout(rtk::Stdio::piped());
  cmd.stderr(rtk::Stdio::piped());
  rtk::Child child = RTK_TRY(cmd.spawn().context("Failed to spawn process"));
  const Relay _relay = Relay::install(child.id());
  rtk::Output output = RTK_TRY(std::move(child).wait_with_output().context(
      "Failed to capture process output"));
  CaptureResult r;
  r.stdout = rtk::core::utils::decode_process_output(output.stdout_);
  r.stderr = rtk::core::utils::decode_process_output(output.stderr_);
  r.exit_code = status_to_exit_code(output.status);
  return r;
}

/// Like [`exec_capture`] without the usage guard, for an argv whose `--help`, `--version` or
/// `-h` is not the caller asking the tool for its usage: a probe RTK runs for itself, or a
/// command whose flags RTK does not read. A caller that has already answered the usage
/// question on the caller's own argv uses it too.
rtk::Result<CaptureResult> exec_capture_unguarded(rtk::Command& cmd) {
  cmd.stdin(rtk::Stdio::null());
  return capture(cmd);
}

/// Like [`exec_capture`] but returns raw bytes so the caller decides how to decode.
rtk::Result<CaptureBytes> exec_capture_bytes(rtk::Command& cmd) {
  cmd.stdin(rtk::Stdio::null());
  return capture_raw(cmd);
}

#ifdef RTK_TEST
namespace tests {

std::string run_block_filter(StreamFilter& filter, std::string_view input, int32_t exit_code) {
  std::string output;
  for (const std::string_view line : rtk::str::lines(input)) {
    const std::optional<std::string> s = filter.feed_line(line);
    if (s.has_value()) {
      output.append(*s);
    }
  }
  output.append(filter.flush());
  const std::optional<std::string> post = filter.on_exit(exit_code, input);
  if (post.has_value()) {
    output.append(*post);
  }
  return output;
}

std::string run_line_filter(StreamFilter& filter, std::string_view input, int32_t exit_code) {
  std::string out;
  for (const std::string_view line : rtk::str::lines(input)) {
    const std::optional<std::string> s = filter.feed_line(line);
    if (s.has_value()) {
      out.append(*s);
    }
  }
  out.append(filter.flush());
  const std::optional<std::string> post = filter.on_exit(exit_code, input);
  if (post.has_value()) {
    out.append(*post);
  }
  return out;
}

}  // namespace tests
#endif

}  // namespace rtk::core::stream
