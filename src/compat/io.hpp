// std::io for rtk: print!/println!/eprint!/eprintln!, stdout/stderr/stdin handles.
//
//   Rust                                   C++
//   print!("{} {}", a, b)                  rtk::io::print("{} {}", a, b)
//   println!("..", ..) / println!()        rtk::io::println("..", ..) / rtk::io::println()
//   eprint! / eprintln!                    rtk::io::eprint / rtk::io::eprintln
//   io::stdout().write_all(b)?             RTK_TRY(rtk::io::stdout_write_all(b))
//   io::stdout().flush()                   rtk::io::stdout_flush()
//   io::stdout().lock() + writeln!(..)     rtk::io::println(..) (one process, one writer)
//   io::stdin().read_to_string(&mut s)?    RTK_TRY(rtk::io::stdin_read_to_string())
//   io::stdin().lock().lines()             rtk::io::stdin_lines()  (Result per line, as Rust)
//   io::stdout().is_terminal()             rtk::io::stdout_is_terminal()
//
// Rust's stdout is line-buffered; rtk::io::print keeps a buffer that is flushed
// at every "\n" written, before a child process is spawned, and at exit, so
// output interleaves with children's output the way it does in Rust. stderr is
// unbuffered, as in Rust. println! on a closed pipe: rtk resets SIGPIPE to its
// default at startup (lib.rs `entry`), so the process dies of SIGPIPE as the
// Rust binary does; a write error other than EPIPE panics as println! does.
#pragma once

#include "compat/result.hpp"

#include <fmt/format.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::io {

void stdout_write_str(std::string_view s);  // print!, panics on error like Rust
void stderr_write_str(std::string_view s);  // eprint!, panics on error like Rust
Result<Unit> stdout_write_all(std::string_view bytes);
Result<Unit> stderr_write_all(std::string_view bytes);
Result<Unit> stdout_flush();
Result<Unit> stderr_flush();

template <typename... Args>
void print(fmt::format_string<Args...> f, Args&&... args) {
  stdout_write_str(fmt::format(f, std::forward<Args>(args)...));
}
template <typename... Args>
void println(fmt::format_string<Args...> f, Args&&... args) {
  std::string s = fmt::format(f, std::forward<Args>(args)...);
  s.push_back('\n');
  stdout_write_str(s);
}
inline void println() { stdout_write_str("\n"); }
template <typename... Args>
void eprint(fmt::format_string<Args...> f, Args&&... args) {
  stderr_write_str(fmt::format(f, std::forward<Args>(args)...));
}
template <typename... Args>
void eprintln(fmt::format_string<Args...> f, Args&&... args) {
  std::string s = fmt::format(f, std::forward<Args>(args)...);
  s.push_back('\n');
  stderr_write_str(s);
}
inline void eprintln() { stderr_write_str("\n"); }

/// Read all of stdin (`read_to_string`: InvalidData error when not UTF-8).
Result<std::string> stdin_read_to_string();
/// Read all of stdin as bytes (`read_to_end`).
Result<std::string> stdin_read_to_end();
/// `stdin().take(limit).read_to_string(&mut s)`: at most `limit` bytes, an
/// InvalidData error when they are not UTF-8. Rust's `Take` hands the reader a
/// byte budget, so a longer stream is read no further than `limit`.
Result<std::string> stdin_read_to_string_capped(size_t limit);
/// `stdin().lock().lines()`: each line without its "\n" (and without a
/// trailing "\r", as BufRead::lines strips "\r\n").
std::vector<Result<std::string>> stdin_lines();
/// `stdin().read_line(&mut s)`: appends through "\n" inclusive, returns bytes read.
Result<size_t> stdin_read_line(std::string& out);

bool stdout_is_terminal();
bool stderr_is_terminal();
bool stdin_is_terminal();

#ifdef RTK_TEST
/// Test builds capture stdout written through this module when a capture is
/// active on the calling thread, so a test can assert on what a function printed.
void begin_capture_stdout();
std::string end_capture_stdout();
#endif

}  // namespace rtk::io
