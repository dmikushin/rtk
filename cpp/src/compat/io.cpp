#include "compat/io.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <utility>

namespace rtk::io {
namespace {

// The size at which a pending stdout buffer is written out even without a
// newline, so a long stream of `print!` does not grow without bound.
constexpr size_t kBufferCap = 8192;

// std::io::Write::write_all on one descriptor: retry on EINTR, loop on short
// writes, and treat a zero-length write as Rust's WriteZero.
bool write_fd_all(int fd, std::string_view s, IoError* err) {
  while (!s.empty()) {
    ssize_t n = ::write(fd, s.data(), s.size());
    if (n < 0) {
      if (errno == EINTR) continue;
      *err = IoError::from_errno(errno);
      return false;
    }
    if (n == 0) {
      *err = IoError::new_(IoErrorKind::Other, "failed to write whole buffer");
      return false;
    }
    s.remove_prefix(static_cast<size_t>(n));
  }
  return true;
}

// stdout's line buffer, and the atexit flush that stands in for the flush the
// Rust runtime performs when the process exits.
std::string& stdout_buf() {
  static std::string buf;
  static const bool registered = [] {
    std::atexit([] { (void)stdout_flush(); });
    return true;
  }();
  (void)registered;
  return buf;
}

// Write the pending stdout buffer out. Errors are returned, not raised: the
// callers decide whether they are a panic (print!) or a Result (write_all).
Result<Unit> flush_buf() {
  std::string& b = stdout_buf();
  IoError err;
  if (!write_fd_all(STDOUT_FILENO, b, &err)) {
    b.clear();
    return rtk::Err(err);
  }
  b.clear();
  return rtk::Ok();
}

// println!'s message for a failed write; Rust's std prints
// "failed printing to {label}: {e}" and panics.
[[noreturn]] void panic_print(const char* label, const IoError& e) {
  rtk::panic(fmt::format("failed printing to {}: {}", label, e.message));
}

// stdin, read on demand. Rust's BufRead keeps the bytes it has read but not
// yet handed to the caller, so `lines()` and `read_line` on one lock share a
// buffer instead of losing what a read(2) brought in past the last line. The
// buffer is a function-local static and must be drained before fd 0 is
// redirected by anyone else (a test, a redirect); once it is empty, later
// reads start at wherever fd 0 points now.
struct StdinBuf {
  std::string data;
  bool eof = false;
  bool have_ident = false;
  dev_t dev = 0;
  ino_t ino = 0;
};

StdinBuf& stdin_buf() {
  static StdinBuf b;
  return b;
}

// The buffer belongs to whatever fd 0 pointed at when it was filled. When the
// descriptor has since been redirected to another file or pipe, the buffered
// bytes and the end-of-input flag describe the old stream and are dropped.
void stdin_sync() {
  struct stat st{};
  if (::fstat(STDIN_FILENO, &st) != 0) return;
  StdinBuf& b = stdin_buf();
  if (b.have_ident && (b.dev != st.st_dev || b.ino != st.st_ino)) {
    b.data.clear();
    b.eof = false;
  }
  b.have_ident = true;
  b.dev = st.st_dev;
  b.ino = st.st_ino;
}

// One read(2) from stdin; appends what it read and reports end of input.
Result<bool> stdin_fill(std::string& into) {
  char buf[8192];
  while (true) {
    ssize_t n = ::read(STDIN_FILENO, buf, sizeof buf);
    if (n < 0) {
      if (errno == EINTR) continue;
      return rtk::Err(IoError::from_errno(errno));
    }
    if (n == 0) return true;
    into.append(buf, static_cast<size_t>(n));
    return false;
  }
}

// Rust's UTF-8 validation: no overlong forms, no surrogates, nothing above
// U+10FFFF. A local copy, so this file depends on nothing but result.hpp.
bool valid_utf8(std::string_view s) {
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
      ++i;
      continue;
    }
    size_t len;
    uint32_t cp;
    if ((c & 0xe0) == 0xc0) {
      len = 2;
      cp = c & 0x1f;
    } else if ((c & 0xf0) == 0xe0) {
      len = 3;
      cp = c & 0x0f;
    } else if ((c & 0xf8) == 0xf0) {
      len = 4;
      cp = c & 0x07;
    } else {
      return false;
    }
    if (i + len > s.size()) return false;
    for (size_t k = 1; k < len; ++k) {
      unsigned char cc = static_cast<unsigned char>(s[i + k]);
      if ((cc & 0xc0) != 0x80) return false;
      cp = (cp << 6) | (cc & 0x3f);
    }
    if (len == 2 && cp < 0x80) return false;
    if (len == 3 && cp < 0x800) return false;
    if (len == 4 && cp < 0x10000) return false;
    if (cp >= 0xd800 && cp <= 0xdfff) return false;
    if (cp > 0x10ffff) return false;
    i += len;
  }
  return true;
}

// append_to_string's error for bytes that are not UTF-8.
IoError not_utf8() {
  return IoError::new_(IoErrorKind::InvalidData, "stream did not contain valid UTF-8");
}

#ifdef RTK_TEST
thread_local bool t_capturing = false;
thread_local std::string t_capture;
#endif

}  // namespace

void stdout_write_str(std::string_view s) {
#ifdef RTK_TEST
  if (t_capturing) {
    t_capture.append(s);
    return;
  }
#endif
  std::string& b = stdout_buf();
  size_t nl = s.rfind('\n');
  if (nl == std::string_view::npos) {
    b.append(s);
  } else {
    b.append(s.substr(0, nl + 1));
    IoError err;
    if (!write_fd_all(STDOUT_FILENO, b, &err)) {
      b.clear();
      panic_print("stdout", err);
    }
    b.assign(s.substr(nl + 1));
  }
  if (b.size() > kBufferCap) {
    IoError err;
    if (!write_fd_all(STDOUT_FILENO, b, &err)) {
      b.clear();
      panic_print("stdout", err);
    }
    b.clear();
  }
}

void stderr_write_str(std::string_view s) {
  IoError err;
  if (!write_fd_all(STDERR_FILENO, s, &err)) panic_print("stderr", err);
}

Result<Unit> stdout_write_all(std::string_view bytes) {
#ifdef RTK_TEST
  if (t_capturing) {
    t_capture.append(bytes);
    return rtk::Ok();
  }
#endif
  std::string& b = stdout_buf();
  size_t nl = bytes.rfind('\n');
  if (nl == std::string_view::npos) {
    b.append(bytes);
  } else {
    b.append(bytes.substr(0, nl + 1));
    RTK_TRY_VOID(flush_buf());
    b.assign(bytes.substr(nl + 1));
  }
  if (b.size() > kBufferCap) RTK_TRY_VOID(flush_buf());
  return rtk::Ok();
}

Result<Unit> stderr_write_all(std::string_view bytes) {
  IoError err;
  if (!write_fd_all(STDERR_FILENO, bytes, &err)) return rtk::Err(err);
  return rtk::Ok();
}

Result<Unit> stdout_flush() { return flush_buf(); }

Result<Unit> stderr_flush() {
  // stderr is unbuffered: its flush is always a no-op that succeeds.
  return rtk::Ok();
}

Result<std::string> stdin_read_to_end() {
  stdin_sync();
  StdinBuf& b = stdin_buf();
  std::string out;
  out.swap(b.data);
  while (!b.eof) {
    bool eof = RTK_TRY(stdin_fill(out));
    if (eof) b.eof = true;
  }
  return out;
}

Result<std::string> stdin_read_to_string() {
  std::string all = RTK_TRY(stdin_read_to_end());
  if (!valid_utf8(all)) return rtk::Err(not_utf8());
  return all;
}

// `Take`: a byte budget over the same buffered reader. The buffer already holds bytes past the
// budget, which stay for the next read — Rust's `take` wraps the reader and leaves the rest
// unread the same way.
Result<std::string> stdin_read_to_string_capped(size_t limit) {
  stdin_sync();
  StdinBuf& b = stdin_buf();
  std::string out;
  while (out.size() < limit) {
    if (b.data.empty() && !b.eof) {
      if (RTK_TRY(stdin_fill(b.data))) b.eof = true;
    }
    const size_t take = std::min(limit - out.size(), b.data.size());
    out.append(b.data, 0, take);
    b.data.erase(0, take);
    if (take == 0 && b.eof) break;
  }
  if (!valid_utf8(out)) return rtk::Err(not_utf8());
  return out;
}

// read_line hands the bytes it read to `out` only when they are UTF-8; the
// bytes themselves are consumed from the descriptor either way, as Rust's
// read_until has already taken them out of the reader when the check fails.
Result<size_t> stdin_read_line(std::string& out) {
  stdin_sync();
  StdinBuf& b = stdin_buf();
  while (true) {
    size_t nl = b.data.find('\n');
    if (nl != std::string::npos) {
      std::string line = b.data.substr(0, nl + 1);
      b.data.erase(0, nl + 1);
      if (!valid_utf8(line)) return rtk::Err(not_utf8());
      out.append(line);
      return line.size();
    }
    if (b.eof) {
      if (b.data.empty()) return static_cast<size_t>(0);
      std::string line = std::move(b.data);
      b.data.clear();
      if (!valid_utf8(line)) return rtk::Err(not_utf8());
      out.append(line);
      return line.size();
    }
    bool eof = RTK_TRY(stdin_fill(b.data));
    if (eof) b.eof = true;
  }
}

std::vector<Result<std::string>> stdin_lines() {
  std::vector<Result<std::string>> out;
  while (true) {
    std::string line;
    Result<size_t> n = stdin_read_line(line);
    if (n.is_err()) {
      out.push_back(rtk::Err(std::move(n).error()));
      continue;
    }
    if (n.value() == 0) break;
    // BufRead::lines strips "\n", then a "\r" before it.
    if (!line.empty() && line.back() == '\n') {
      line.pop_back();
      if (!line.empty() && line.back() == '\r') line.pop_back();
    }
    out.push_back(std::move(line));
  }
  return out;
}

bool stdout_is_terminal() { return ::isatty(STDOUT_FILENO) != 0; }
bool stderr_is_terminal() { return ::isatty(STDERR_FILENO) != 0; }
bool stdin_is_terminal() { return ::isatty(STDIN_FILENO) != 0; }

#ifdef RTK_TEST
void begin_capture_stdout() {
  t_capture.clear();
  t_capturing = true;
}

std::string end_capture_stdout() {
  t_capturing = false;
  std::string out = std::move(t_capture);
  t_capture.clear();
  return out;
}
#endif

}  // namespace rtk::io
