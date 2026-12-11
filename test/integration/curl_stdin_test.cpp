// Port of tests/curl_stdin_test.rs: `rtk curl` forwards a piped stdin body to
// the server byte for byte.
//
// One TEST(curl_stdin, <rust_test_name>) per `#[test]`. The Rust file is
// `#![cfg(unix)]` and holds no `#[cfg(windows)]` item, so nothing is dropped
// (PORTING.md, Platform). The test spawns the built `rtk`, so a restricted
// build skips it (rtk::test::rtk_binary_is_built() is false there).

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "support/integration.hpp"

namespace {

constexpr const char* kNoBinary = "rtk binary not built";

/// One listening TCP socket on 127.0.0.1, bound to an ephemeral port: what
/// `TcpListener::bind("127.0.0.1:0")` gives the Rust test. `accept` is the
/// `listener.accept()` the Rust helper calls.
class TcpListener {
 public:
  /// `TcpListener::bind("127.0.0.1:0")`.
  static rtk::Result<TcpListener> bind_loopback() {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return rtk::Err(rtk::IoError::from_errno(errno));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
      const rtk::IoError e = rtk::IoError::from_errno(errno);
      ::close(fd);
      return rtk::Err(e);
    }
    if (::listen(fd, 1) != 0) {
      const rtk::IoError e = rtk::IoError::from_errno(errno);
      ::close(fd);
      return rtk::Err(e);
    }
    return TcpListener(fd);
  }

  TcpListener(TcpListener&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
  TcpListener& operator=(TcpListener&& o) noexcept {
    if (this != &o) {
      if (fd_ >= 0) ::close(fd_);
      fd_ = o.fd_;
      o.fd_ = -1;
    }
    return *this;
  }
  TcpListener(const TcpListener&) = delete;
  TcpListener& operator=(const TcpListener&) = delete;
  ~TcpListener() {
    if (fd_ >= 0) ::close(fd_);
  }

  /// `listener.local_addr().port()`.
  uint16_t port() const {
    sockaddr_in addr{};
    socklen_t len = sizeof(addr);
    if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
      rtk::panic(fmt::format("local addr: {}", rtk::IoError::from_errno(errno).message));
    }
    return ntohs(addr.sin_port);
  }

  /// `listener.accept()`: the connected stream, and its close on drop (the
  /// `TcpStream` of the Rust helper is dropped when it returns).
  rtk::Result<int> accept() {
    const int stream = ::accept(fd_, nullptr, nullptr);
    if (stream < 0) return rtk::Err(rtk::IoError::from_errno(errno));
    return stream;
  }

 private:
  explicit TcpListener(int fd) : fd_(fd) {}
  int fd_;
};

/// `stream.read(&mut chunk)`: the byte count, 0 at EOF.
rtk::Result<size_t> read_some(int fd, char* buf, size_t n) {
  const ssize_t got = ::read(fd, buf, n);
  if (got < 0) return rtk::Err(rtk::IoError::from_errno(errno));
  return static_cast<size_t>(got);
}

/// `stream.write_all(..)`.
rtk::Result<rtk::Unit> write_all(int fd, std::string_view bytes) {
  size_t written = 0;
  while (written < bytes.size()) {
    const ssize_t n = ::write(fd, bytes.data() + written, bytes.size() - written);
    if (n < 0) {
      if (errno == EINTR) continue;
      return rtk::Err(rtk::IoError::from_errno(errno));
    }
    written += static_cast<size_t>(n);
  }
  return rtk::Ok();
}

/// `assert!(cond, msg)` inside [`read_one_request_body`], which runs on the
/// server thread: Rust's `assert!` panics there, and the test reads the panic
/// back through `server.join().expect("server thread")`. A gtest assertion
/// cannot stand in — `ASSERT_*` needs a void function, and it would report on
/// this thread instead of the one Rust fails on.
void require(bool cond, std::string_view msg) {
  if (!cond) rtk::panic(std::string(msg));
}

/// Accept one HTTP request on `listener` and return the exact request body.
std::string read_one_request_body(TcpListener listener) {
  rtk::Result<int> accepted = listener.accept();
  require(accepted.is_ok(), "accept connection");
  const int stream = accepted.value();
  struct Close {
    int fd;
    ~Close() { ::close(fd); }
  } close{stream};

  std::string buf;
  std::array<char, 4096> chunk{};
  // Read until end of headers.
  size_t header_end = 0;
  for (;;) {
    rtk::Result<size_t> n = read_some(stream, chunk.data(), chunk.size());
    require(n.is_ok(), "read request");
    require(n.value() > 0, "connection closed before headers were complete");
    buf.append(chunk.data(), n.value());
    const size_t pos = buf.find("\r\n\r\n");
    if (pos != std::string::npos) {
      header_end = pos + 4;
      break;
    }
  }

  const std::string headers = rtk::str::from_utf8_lossy(std::string_view(buf).substr(0, header_end));
  std::optional<size_t> content_length;
  for (std::string_view line : rtk::str::lines(headers)) {
    const std::optional<std::pair<std::string_view, std::string_view>> split =
        rtk::str::split_once(line, ':');
    if (!split) continue;
    if (!rtk::str::eq_ignore_ascii_case(split->first, "content-length")) continue;
    content_length = rtk::str::parse<size_t>(rtk::str::trim(split->second));
    break;
  }
  require(content_length.has_value(), "Content-Length header");

  std::string body = buf.substr(header_end);
  while (body.size() < *content_length) {
    rtk::Result<size_t> n = read_some(stream, chunk.data(), chunk.size());
    require(n.is_ok(), "read body");
    require(n.value() > 0, "connection closed before body was complete");
    body.append(chunk.data(), n.value());
  }
  body.resize(*content_length);

  // Reply so curl exits 0 instead of erroring with "empty reply".
  require(write_all(stream,
                    "HTTP/1.1 204 No Content\r\nConnection: close\r\nContent-Length: 0\r\n\r\n")
              .is_ok(),
          "write response");
  return body;
}

}  // namespace

TEST(curl_stdin, curl_forwards_piped_stdin_body) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;

  rtk::Result<TcpListener> bound = TcpListener::bind_loopback();
  ASSERT_TRUE(bound.is_ok()) << "bind: " << bound.error().to_string();
  TcpListener listener = std::move(bound).value();
  const uint16_t port = listener.port();
  std::string received;
  std::string server_error;
  // The Rust test moves the listener into `std::thread::spawn(move || ..)`; a
  // panic on that thread is read back by `server.join().expect(..)`, which a
  // std::thread would turn into `terminate` instead, so it is caught here and
  // reported by the assertions below.
  std::thread server([&listener, &received, &server_error] {
    try {
      received = read_one_request_body(std::move(listener));
    } catch (const rtk::Panic& p) {
      server_error = p.message;
    }
  });

  const std::string body = R"({"via":"heredoc"})";
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.args({"curl", "-sS", "--noproxy", "*", "-X", "PUT", "-H", "Content-Type: application/json",
            "-d", "@-", fmt::format("http://127.0.0.1:{}/t", port)})
      .stdin(rtk::Stdio::piped())
      .stdout(rtk::Stdio::piped())
      .stderr(rtk::Stdio::piped());
  rtk::Result<rtk::Child> spawned = cmd.spawn();
  ASSERT_TRUE(spawned.is_ok()) << "spawn rtk curl: " << spawned.error().to_string();
  rtk::Child child = std::move(spawned).value();
  {
    // The write end is scoped, because Rust's
    // `child.stdin.take().expect("piped stdin").write_all(body)` drops the
    // `ChildStdin` at the end of that statement and so closes the pipe. A local
    // that outlives the wait below keeps it open: curl reading a `-d @-` body
    // then waits for an EOF that never comes while this thread waits for curl,
    // and `wait_with_output`'s `stdin_.reset()` cannot help because the Child's
    // handle was already taken.
    std::optional<rtk::PipeWriter> stdin_ = child.take_stdin();
    ASSERT_TRUE(stdin_.has_value()) << "piped stdin";
    const rtk::Result<rtk::Unit> wrote = stdin_->write_all(body);
    ASSERT_TRUE(wrote.is_ok()) << "write stdin: " << wrote.error().to_string();
  }

  rtk::Result<rtk::Output> finished = std::move(child).wait_with_output();
  ASSERT_TRUE(finished.is_ok()) << "wait for rtk curl: " << finished.error().to_string();
  const rtk::Output output = std::move(finished).value();
  EXPECT_TRUE(output.status.success())
      << "rtk curl failed: " << rtk::str::from_utf8_lossy(output.stderr_);

  server.join();
  ASSERT_TRUE(server_error.empty()) << "server thread: " << server_error;
  EXPECT_EQ(received, body) << "server must receive the exact stdin body";
}
