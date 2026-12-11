// Rust's Result<T, anyhow::Error>, Option<T> and the `?` operator, for code
// translated line by line from the Rust sources of rtk.
//
//   Rust                                   C++
//   anyhow::Result<T>                      rtk::Result<T>
//   Ok(v) / Ok(())                         return v; / return rtk::Ok();
//   Err(e) / anyhow::bail!("x {}", a)      return rtk::Err(...); / RTK_BAIL("x {}", a);
//   anyhow::anyhow!("x {}", a)             rtk::Error::msg(fmt::format("x {}", a))
//   expr?                                  RTK_TRY(expr)          (value of an Ok)
//   expr?; (value unused)                  RTK_TRY_VOID(expr);
//   expr.context("c")?                     RTK_TRY(expr.context("c"))
//   expr.with_context(|| format!(..))?     RTK_TRY(expr.with_context([&]{ return fmt::format(..); }))
//   format!("{e}") / format!("{e:#}")      e.to_string() / e.to_string_alternate()
//   err.chain()                            err.chain()  (outermost first)
//   err.downcast_ref::<io::Error>()        err.io()     (first io cause in the chain)
//   err.downcast_ref::<rusqlite::Error>()  err.sqlite() (first sqlite cause)
//
// RTK_TRY uses a GNU statement expression; GCC and Clang both accept it.
#pragma once

#include <fmt/format.h>

#include <cerrno>
#include <exception>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace rtk {

/// std::io::ErrorKind, the variants rtk tests for.
enum class IoErrorKind {
  NotFound,
  PermissionDenied,
  AlreadyExists,
  WouldBlock,
  InvalidInput,
  InvalidData,
  TimedOut,
  Interrupted,
  UnexpectedEof,
  BrokenPipe,
  IsADirectory,
  NotADirectory,
  DirectoryNotEmpty,
  ReadOnlyFilesystem,
  Other,
};

IoErrorKind io_error_kind_from_errno(int err);

/// One std::io::Error: the errno it came from (0 when synthesised) and its kind.
struct IoError {
  int raw_os_error = 0;
  IoErrorKind kind = IoErrorKind::Other;
  std::string message;  // as Rust's Display of io::Error prints it

  static IoError from_errno(int err);
  static IoError new_(IoErrorKind kind, std::string message);
};

/// One rusqlite::Error: the extended result code and SQLite's own message.
struct SqliteError {
  int extended_code = 0;
  std::optional<std::string> message;  // SqliteFailure(_, Some(msg)) / SqlInputError{msg}
  bool sql_input_error = false;
};

/// A link of an anyhow error chain.
struct ErrorCause {
  std::string message;
  std::optional<IoError> io;
  std::optional<SqliteError> sqlite;
};

/// anyhow::Error: a chain of causes, outermost (the last context added) first.
class Error {
 public:
  Error() = default;
  static Error msg(std::string message);
  static Error from_io(IoError io);
  static Error from_errno(int err) { return from_io(IoError::from_errno(err)); }
  static Error from_sqlite(SqliteError e, std::string display);

  /// `.context(c)`: c becomes the new outermost cause.
  Error context(std::string c) &&;
  Error context(std::string c) const&;

  /// Display: the outermost message only (`format!("{e}")`).
  std::string to_string() const;
  /// Alternate display: every cause joined by ": " (`format!("{e:#}")`).
  std::string to_string_alternate() const;
  /// Debug display, as anyhow prints `{:?}`: the outermost message, then
  /// "\n\nCaused by:" and the rest numbered when there is more than one cause.
  std::string to_string_debug() const;

  const std::vector<ErrorCause>& chain() const { return chain_; }
  /// The first io::Error in the chain, as `chain().find_map(downcast_ref::<io::Error>)`.
  const IoError* io() const;
  const SqliteError* sqlite() const;
  /// The root cause (`err.root_cause()`).
  const ErrorCause& root_cause() const { return chain_.back(); }

 private:
  std::vector<ErrorCause> chain_;
};

struct Unit {};  // Rust's `()`
inline bool operator==(Unit, Unit) { return true; }

template <typename T>
class [[nodiscard]] Result;

namespace detail {
struct ErrTag {
  Error error;
};
template <typename T>
struct OkTag {
  T value;
};
}  // namespace detail

/// `Err(e)` — converts to any Result<T>.
inline detail::ErrTag Err(Error e) { return detail::ErrTag{std::move(e)}; }
inline detail::ErrTag Err(IoError e) { return detail::ErrTag{Error::from_io(std::move(e))}; }
/// `Ok(())`.
inline Unit Ok() { return Unit{}; }

template <typename T>
class [[nodiscard]] Result {
 public:
  using value_type = T;

  Result(T value) : v_(std::in_place_index<0>, std::move(value)) {}  // NOLINT: Ok(v)
  Result(detail::ErrTag e) : v_(std::in_place_index<1>, std::move(e.error)) {}  // NOLINT: Err(e)
  template <typename U, typename = std::enable_if_t<std::is_constructible_v<T, U&&> &&
                                                    !std::is_same_v<std::decay_t<U>, T> &&
                                                    !std::is_same_v<std::decay_t<U>, detail::ErrTag> &&
                                                    !std::is_same_v<std::decay_t<U>, Result<T>>>>
  Result(U&& value) : v_(std::in_place_index<0>, T(std::forward<U>(value))) {}  // NOLINT

  bool is_ok() const { return v_.index() == 0; }
  bool is_err() const { return v_.index() == 1; }
  explicit operator bool() const { return is_ok(); }

  T& value() & { return std::get<0>(v_); }
  const T& value() const& { return std::get<0>(v_); }
  T&& value() && { return std::get<0>(std::move(v_)); }
  Error& error() & { return std::get<1>(v_); }
  const Error& error() const& { return std::get<1>(v_); }
  Error&& error() && { return std::get<1>(std::move(v_)); }

  /// `.ok()`
  std::optional<T> ok() && {
    if (is_ok()) return std::move(value());
    return std::nullopt;
  }
  std::optional<T> ok() const& {
    if (is_ok()) return value();
    return std::nullopt;
  }
  /// `.err()`
  std::optional<Error> err() const& {
    if (is_err()) return error();
    return std::nullopt;
  }

  /// `.unwrap_or(d)`
  T unwrap_or(T d) && { return is_ok() ? std::move(value()) : std::move(d); }
  T unwrap_or(T d) const& { return is_ok() ? value() : std::move(d); }
  /// `.unwrap_or_default()`
  T unwrap_or_default() && { return is_ok() ? std::move(value()) : T{}; }
  /// `.unwrap_or_else(|e| ...)`
  template <typename F>
  T unwrap_or_else(F&& f) && {
    if (is_ok()) return std::move(value());
    return std::forward<F>(f)(std::move(error()));
  }
  /// `.unwrap()` / `.expect(msg)`: a panic, as in Rust.
  T unwrap() && {
    if (is_err()) panic("called `Result::unwrap()` on an `Err` value: " + error().to_string_debug());
    return std::move(value());
  }
  T expect(const std::string& msg) && {
    if (is_err()) panic(msg + ": " + error().to_string_debug());
    return std::move(value());
  }
  const T& expect(const std::string& msg) const& {
    if (is_err()) panic(msg + ": " + error().to_string_debug());
    return value();
  }
  /// `.expect_err(msg)`
  Error expect_err(const std::string& msg) && {
    if (is_ok()) panic(msg);
    return std::move(error());
  }

  /// `.context(c)` on a Result.
  Result<T> context(std::string c) && {
    if (is_err()) return Err(std::move(error()).context(std::move(c)));
    return std::move(*this);
  }
  /// `.with_context(|| c)`
  template <typename F>
  Result<T> with_context(F&& f) && {
    if (is_err()) return Err(std::move(error()).context(std::string(std::forward<F>(f)())));
    return std::move(*this);
  }
  /// `.map(f)`
  template <typename F>
  auto map(F&& f) && -> Result<std::invoke_result_t<F, T&&>> {
    if (is_err()) return Err(std::move(error()));
    return std::forward<F>(f)(std::move(value()));
  }
  /// `.map_err(f)` where f returns an Error.
  template <typename F>
  Result<T> map_err(F&& f) && {
    if (is_err()) return Err(std::forward<F>(f)(std::move(error())));
    return std::move(*this);
  }
  /// `.and_then(f)` where f returns a Result.
  template <typename F>
  auto and_then(F&& f) && -> std::invoke_result_t<F, T&&> {
    if (is_err()) return Err(std::move(error()));
    return std::forward<F>(f)(std::move(value()));
  }

  [[noreturn]] static void panic(const std::string& msg);

 private:
  std::variant<T, Error> v_;
};

/// A Rust panic. Thrown by `panic()`; `std::panic::catch_unwind` becomes a
/// `catch (const rtk::Panic&)`, and main turns an uncaught one into Rust's
/// panic message and exit status 101.
struct Panic {
  std::string message;
};

/// `panic!(...)`, `unreachable!()`, a failed `unwrap()`/`expect()`.
[[noreturn]] void panic(const std::string& msg);

template <typename T>
void Result<T>::panic(const std::string& msg) {
  rtk::panic(msg);
}

/// Option<T>::context(c) (anyhow's extension on Option): None becomes Err(c).
template <typename T>
Result<T> context(std::optional<T> opt, std::string c) {
  if (opt) return std::move(*opt);
  return Err(Error::msg(std::move(c)));
}

/// `opt.expect(msg)` on an Option.
template <typename T>
T expect(std::optional<T> opt, const std::string& msg) {
  if (!opt) panic(msg);
  return std::move(*opt);
}
template <typename T>
T unwrap(std::optional<T> opt) {
  if (!opt) panic("called `Option::unwrap()` on a `None` value");
  return std::move(*opt);
}

}  // namespace rtk

/// `expr?` inside a function returning rtk::Result<U>.
#define RTK_TRY(expr)                                         \
  ({                                                          \
    auto rtk_try_r_ = (expr);                                 \
    if (rtk_try_r_.is_err()) {                                \
      return ::rtk::Err(std::move(rtk_try_r_).error());       \
    }                                                         \
    std::move(rtk_try_r_).value();                            \
  })

/// `expr?;` when the Ok value is not used.
#define RTK_TRY_VOID(expr)                                    \
  do {                                                        \
    auto rtk_try_r_ = (expr);                                 \
    if (rtk_try_r_.is_err()) {                                \
      return ::rtk::Err(std::move(rtk_try_r_).error());       \
    }                                                         \
  } while (0)

/// `anyhow::bail!(fmt, args...)`
#define RTK_BAIL(...) return ::rtk::Err(::rtk::Error::msg(::fmt::format(__VA_ARGS__)))

/// `anyhow::ensure!(cond, fmt, args...)`
#define RTK_ENSURE(cond, ...)       \
  do {                              \
    if (!(cond)) RTK_BAIL(__VA_ARGS__); \
  } while (0)
