// Builds direct and explicit-shell commands without guessing the caller's shell.

#include "core/shell.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::core::shell {

// The Rust file's private items, in its order but declared here, because C++
// needs them before the calls that reach them. Everything but `default_shell`
// and `command_flag` stays file-local; those two are `detail` members the test
// module names through `use super::*`.
namespace {

std::string always_quoted(std::string_view word);
bool names_a_path(std::string_view program);

/// Everything a POSIX shell gives meaning to, plus the quote characters.
constexpr std::string_view SHELL_METACHARACTERS = " \t\n\r'\"\\*?[]{}()$&;|<>`!#~=^";

/// `program.contains(SHELL_METACHARACTERS)`: the pattern is a `&[char]`, so a
/// hit is any character of `program` being in the set.
bool has_metacharacter(std::string_view program) {
  return rtk::str::contains_if(program, [](char32_t c) {
    return rtk::str::contains_if(SHELL_METACHARACTERS, [c](char32_t m) { return m == c; });
  });
}

/// The bytes `quote_word` leaves bare: `b.is_ascii_alphanumeric() || b"-_./=:,@+%".contains(&b)`.
bool is_plain_byte(char b) {
  constexpr std::string_view PLAIN = "-_./=:,@+%";
  const auto byte = static_cast<uint8_t>(b);
  return rtk::str::is_ascii_alphanumeric(byte) ||
         PLAIN.find(static_cast<char>(byte)) != std::string_view::npos;
}

}  // namespace

Unrunnable Unrunnable::not_found(std::string_view program) {
  return Unrunnable{fmt::format("rtk: {}: command not found\n", program), EXIT_COMMAND_NOT_FOUND};
}

Unrunnable Unrunnable::not_executable(std::string_view program, std::string_view reason) {
  return Unrunnable{fmt::format("rtk: {}: {}\n", program, reason), EXIT_COMMAND_NOT_EXECUTABLE};
}

namespace detail {

Unrunnable classify_unrunnable(std::string_view program) {
  if (!names_a_path(program)) {
    return Unrunnable::not_found(program);
  }

  const rtk::Result<rtk::fs::Metadata> meta = rtk::fs::metadata(rtk::Path(program));
  if (meta.is_ok()) {
    if (meta.value().is_dir()) {
      return Unrunnable::not_executable(program, "Is a directory");
    }
    return Unrunnable::not_executable(program, "Permission denied");
  }
  // A directory on the way is unsearchable, so whether the program exists
  // was never established — 127 would assert what the call could not
  // answer. `dash` reports 126 here.
  const rtk::IoError* error = meta.error().io();
  if (error != nullptr && error->kind == rtk::IoErrorKind::PermissionDenied) {
    return Unrunnable::not_executable(program, "Permission denied");
  }
  return Unrunnable::not_found(program);
}

}  // namespace detail

namespace {

/// True for a spelling that addresses the filesystem rather than `PATH`.
bool names_a_path(std::string_view program) {
  // `cfg!(windows) && program.contains('\\')` has no arm to keep: Windows is
  // not a target (PORTING.md, Platform).
  return rtk::str::contains(program, '/');
}

}  // namespace

std::optional<Unrunnable> spawn_failure(std::string_view program, const rtk::Error& error) {
  const rtk::IoError* io_error = error.io();
  if (io_error == nullptr) return std::nullopt;

  // "Not a recognized executable format" has no stable `ErrorKind`, so it is
  // matched on the raw code — which is per-platform: 8 is ENOEXEC on Unix,
  // while on Windows `raw_os_error` is a Win32 code, 8 there is
  // ERROR_NOT_ENOUGH_MEMORY, and the bad-format code is 193.
  constexpr int32_t BAD_FORMAT = 8;
  if (io_error->raw_os_error == BAD_FORMAT) {
    return Unrunnable::not_executable(program, "cannot execute binary file");
  }

  switch (io_error->kind) {
    case rtk::IoErrorKind::NotFound:
      return Unrunnable::not_found(program);
    case rtk::IoErrorKind::PermissionDenied:
      return Unrunnable::not_executable(program, "Permission denied");
    case rtk::IoErrorKind::IsADirectory:
      return Unrunnable::not_executable(program, "Is a directory");
    default:
      return std::nullopt;
  }
}

rtk::Result<Launch> direct_command(const std::vector<std::string>& args) {
  // `let Some((program, program_args)) = args.split_first() else { bail!(..) }`
  if (args.empty()) {
    RTK_BAIL("command is required");
  }
  const std::string& program = args[0];
  // `args.split_first()` borrows the tail, so this does too rather than copying it.
  const std::vector<std::string_view> program_args(args.begin() + 1, args.end());

  if (rtk::core::utils::resolve_binary(program).is_err()) {
    const Unrunnable outcome = detail::classify_unrunnable(program);
    if (program_args.empty() && outcome.code == EXIT_COMMAND_NOT_FOUND &&
        (program.empty() || has_metacharacter(program))) {
      rtk::io::eprintln(
          "rtk: single-string command; running through {} -c — pass arguments separately, or use "
          "--shell for scripts",
          detail::default_shell());
      return shell_command(program, std::nullopt);
    }
    return Launch{outcome};
  }

  rtk::Command command = rtk::core::utils::resolved_command(program);
  // These arguments came off rtk's own command line, so they take the
  // encoding MSYS/Cygwin children expect on Windows (#3728).
  rtk::core::utils::child_args(command, program_args);
  return Launch{Ready{std::move(command)}};
}

rtk::Result<Launch> shell_command(std::string_view script, std::optional<std::string_view> shell) {
  const std::string_view program = shell.has_value() ? *shell : detail::default_shell();
  if (rtk::str::trim(program).empty()) {
    RTK_BAIL("shell must not be empty");
  }

  // A named shell is resolved up front so an unusable one reports the shell's
  // own answer, the same way an unusable program does. The platform default
  // keeps `resolved_command`'s fallback: it is RTK's choice, not the caller's.
  if (shell.has_value() && rtk::core::utils::resolve_binary(program).is_err()) {
    return Launch{detail::classify_unrunnable(program)};
  }

  rtk::Command command = rtk::core::utils::resolved_command(program);
  command.arg(std::string(detail::command_flag(program)));
  rtk::core::utils::child_arg(command, script);
  return Launch{Ready{std::move(command)}};
}

rtk::Result<Launch> command_from_args(const std::vector<std::string>& args,
                                      std::optional<std::string_view> shell) {
  if (shell.has_value()) {
    if (args.size() == 1) return shell_command(args[0], *shell);
    if (args.empty()) RTK_BAIL("command is required when --shell is used");
    RTK_BAIL("{}", SHELL_ARITY_MESSAGE);
  }
  return direct_command(args);
}

std::string_view program_name(const std::vector<std::string>& args,
                              std::optional<std::string_view> shell) {
  if (shell.has_value()) return *shell;
  if (!args.empty()) return args[0];
  return detail::default_shell();
}

std::string with_args(std::string_view prefix, std::string_view rendered) {
  if (rendered.empty()) {
    return std::string(prefix);
  }
  return fmt::format("{} {}", prefix, rendered);
}

std::string quote_word(std::string_view word) {
  if (!word.empty() && !rtk::str::starts_with(word, '=') &&
      std::all_of(word.begin(), word.end(), is_plain_byte)) {
    return std::string(word);
  }
  return always_quoted(word);
}

/// The words bash reads as part of its own grammar in command position. The
/// symbol ones (`!`, `[[`, `]]`, `{`, `}`) are left out: [`quote_word`] quotes
/// them already.
constexpr auto BASH_RESERVED_WORDS = std::to_array<std::string_view>({
    "case", "coproc", "do", "done", "elif", "else", "esac", "fi", "for", "function", "if", "in",
    "select", "then", "time", "until", "while",
});

std::string quote_program(std::string_view word) {
  const auto is_name = [](std::string_view name) {
    // `name.bytes().next().is_some_and(...) && name.bytes().all(...)`
    if (name.empty()) return false;
    const auto first = static_cast<uint8_t>(name[0]);
    if (!(rtk::str::is_ascii_alphabetic(first) || first == '_')) return false;
    return std::all_of(name.begin(), name.end(), [](char b) {
      const auto byte = static_cast<uint8_t>(b);
      return rtk::str::is_ascii_alphanumeric(byte) || byte == '_';
    });
  };
  // `NAME+=value` appends, and is an assignment too.
  const std::optional<std::pair<std::string_view, std::string_view>> split =
      rtk::str::split_once(word, '=');
  bool assignment = false;
  if (split.has_value()) {
    const std::optional<std::string_view> without_plus = rtk::str::strip_suffix(split->first, '+');
    assignment = is_name(without_plus.has_value() ? *without_plus : split->first);
  }
  if (assignment ||
      std::find(BASH_RESERVED_WORDS.begin(), BASH_RESERVED_WORDS.end(), word) !=
          BASH_RESERVED_WORDS.end()) {
    return always_quoted(word);
  }
  return quote_word(word);
}

namespace {

std::string always_quoted(std::string_view word) {
  // `word.replace('\'', r"'\''")`: every `'` becomes `'\''`.
  return fmt::format("'{}'", rtk::str::replace(word, '\'', R"('\'')"));
}

}  // namespace

namespace detail {

// `#[cfg(windows)] fn default_shell() -> &'static str { "cmd" }` is dropped
// with the rest of the Windows target; this is its `not(windows)` twin.
std::string_view default_shell() { return "sh"; }

std::string_view command_flag(std::string_view shell) {
  const std::optional<std::string> name = rtk::Path(shell).file_name();
  // `.and_then(|name| name.to_str())`: a file name that is not UTF-8 has no
  // `&str` to take, and the shell spelling is used as written instead.
  const std::optional<std::string> name_str =
      name.has_value() ? rtk::Path(*name).to_str() : std::nullopt;
  const std::string basename = rtk::str::to_ascii_lowercase(
      name_str.has_value() ? std::string_view(*name_str) : shell);

  if (basename == "cmd" || basename == "cmd.exe") return "/C";
  if (basename == "powershell" || basename == "powershell.exe" || basename == "pwsh" ||
      basename == "pwsh.exe") {
    return "-Command";
  }
  return "-c";
}

}  // namespace detail

}  // namespace rtk::core::shell
