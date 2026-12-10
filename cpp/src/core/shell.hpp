// Builds direct and explicit-shell commands without guessing the caller's shell.
#pragma once

#include "compat/process.hpp"
#include "compat/result.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace rtk::core::shell {

/// POSIX "command not found".
///
/// Direct execution resolves the program itself, so nothing is left to report
/// the code the interposed `sh -c` used to return. Callers keep returning it:
/// CI steps branch on 127, and RTK's own `[FAIL]` line carries it.
inline constexpr int32_t EXIT_COMMAND_NOT_FOUND = 127;

/// POSIX "found, but could not be executed" — a directory, a file without `+x`,
/// or something the kernel refuses to exec. `sh`, `dash` and `bash` all answer
/// 126 here and 127 only for a genuinely missing program; the same distinction
/// is what a CI step reads.
inline constexpr int32_t EXIT_COMMAND_NOT_EXECUTABLE = 126;

/// `--shell` runs one complete script, so it takes exactly one argument.
///
/// One rule, one wording: the CLI reports it as a clap usage error before
/// execution, and [`command_from_args`] refuses the same shape.
inline constexpr std::string_view SHELL_ARITY_MESSAGE =
    "--shell takes the complete command as one quoted argument";

// Rust: `enum Launch { Ready(Command), Unrunnable(Unrunnable) }` — an enum with
// data, so a `std::variant` of structs named after its variants. The two arms
// are not shaped alike, because only one of them would need a name invented:
//
//   Ready  wraps `rtk::Command`, a type from another module. Using `rtk::Command`
//          as the alternative itself would drop the name `Ready` from the API,
//          so the variant name is kept as the wrapper struct.
//   Unrunnable's payload type is called `Unrunnable`, the same as its variant, so
//          the alternative IS the payload: nothing is wrapped and nothing is
//          renamed.
//
//   `Launch::Ready(cmd)`          -> `Ready{cmd}` / `std::get_if<Ready>(&launch)->command`
//   `Launch::Unrunnable(outcome)` -> `std::get<Unrunnable>(launch)`

/// The `Ready` variant of [`Launch`]: the command to spawn.
struct Ready {
  /// Rust's tuple field `.0`.
  rtk::Command command;
};

/// The `Unrunnable` variant of [`Launch`], and its payload. Defined below, in
/// the Rust file's order: `Launch` names it before `struct Unrunnable` spells
/// it out, and a `std::variant` alternative may be incomplete where the variant
/// is only named, as it is here.
struct Unrunnable;

/// A command ready to spawn, or the reason it can never run.
///
/// A program that cannot be run is an execution outcome, not an RTK error: the
/// runners render it through their own failure path and exit with the code the
/// shell they replaced would have returned.
using Launch = std::variant<Ready, Unrunnable>;

/// What a shell prints, and exits with, for a program it cannot run.
struct Unrunnable {
  /// The line a shell writes to stderr, in RTK's voice.
  std::string message;
  /// [`EXIT_COMMAND_NOT_FOUND`] or [`EXIT_COMMAND_NOT_EXECUTABLE`].
  int32_t code;

  // `impl Unrunnable`'s two constructors: private in Rust. Rust's privacy is
  // module-wide and reaches them from this module's free functions, which in
  // C++ would take friend declarations — and `spawn_failure`'s declaration
  // names `std::optional<Unrunnable>`, which cannot be formed until this class
  // is complete. They are therefore public, as the only way to keep both the
  // Rust file's declaration order and its signatures.
  static Unrunnable not_found(std::string_view program);
  static Unrunnable not_executable(std::string_view program, std::string_view reason);
};

/// Map a spawn failure to the answer a shell would have given, or `None` when it
/// is not about the program itself.
///
/// Resolution proves a name resolves; it cannot prove `execve` will accept the
/// file. A shebang with CRLF line endings, an interpreter that is missing, and a
/// file that is not a valid executable all fail here instead, and a shell
/// reports them as 127 or 126 rather than as an error of its own.
std::optional<Unrunnable> spawn_failure(std::string_view program, const rtk::Error& error);

/// Build a command that preserves the argument boundaries supplied by Clap.
rtk::Result<Launch> direct_command(const std::vector<std::string>& args);

/// Build a command string invocation using an explicit shell or the platform default.
rtk::Result<Launch> shell_command(std::string_view script, std::optional<std::string_view> shell);

/// Build a direct command by default, or an explicit shell command when requested.
///
/// Shell mode requires one argument containing the complete script. This avoids
/// reconstructing quoting and argument boundaries by joining already-parsed argv.
rtk::Result<Launch> command_from_args(const std::vector<std::string>& args,
                                      std::optional<std::string_view> shell);

/// The program a launch would have executed, for the message a failure carries.
///
/// Without `--shell`, a command string runs through the platform default, so
/// that is the program a failure is about — naming it beats the placeholder a
/// caller has no way to see otherwise.
std::string_view program_name(const std::vector<std::string>& args,
                              std::optional<std::string_view> shell);

/// Render argv for logging, tracking labels and ecosystem detection.
///
/// Each word goes through [`quote_word`], so a label reads back as the words
/// that ran: `rtk err /bin/echo '*' 'a;b'` is recorded with its `*` and `;`
/// intact, and `grep 'a b' f` stays apart from `grep a b f`.
///
/// Every tracked label builds its user-supplied words through this function,
/// [`display_command`] when the words start with the program, or [`quote_word`]
/// for a single word. Never join argv with `" "` for
/// a label passed to `TimedExecution::track` or a runner: the `label_scan` test
/// fails on one.
///
/// `S: AsRef<str>` has no C++ counterpart, so `S` is the element type: a
/// `std::vector<std::string>` or a `std::vector<std::string_view>` at the call
/// sites rtk has.
template <typename S>
std::string display_args(const std::vector<S>& args);

/// Rust's `&["a", "b"]` slice literal at a call site: `display_args({"-n", "f"})`.
/// C++ only — a template parameter cannot be deduced through a braced list.
inline std::string display_args(std::initializer_list<std::string_view> args);

/// `prefix` followed by already rendered words, with no trailing space when
/// there are none: `with_args("git diff", "")` is `git diff`.
std::string with_args(std::string_view prefix, std::string_view rendered);

/// Render a whole command line, program word first: [`display_args`], with the
/// program word through [`quote_program`].
template <typename S>
std::string display_command(const std::vector<S>& argv);

/// Rust's `&["a", "b"]` slice literal at a call site; see the [`display_args`] overload.
inline std::string display_command(std::initializer_list<std::string_view> argv);

/// Quote one word the way Python's `shlex.quote` does.
///
/// A word made only of ASCII letters, digits and `-_./=:,@+%` is returned as
/// written, unless it starts with `=`, which zsh expands to a command's path.
/// Anything else, the empty word included, is wrapped in single quotes, with an
/// inner `'` written as `'\''`.
///
/// Rust returns `Cow<'_, str>`; C++ returns `std::string` in every case, since
/// borrowed-or-owned is an allocation detail and the bytes are the ones Rust
/// produces either way.
std::string quote_word(std::string_view word);

/// Quote the program word of a command line: as [`quote_word`], and also when a
/// shell would not run it as a program. That is a bash reserved word (`time`
/// runs bash's keyword, not `/usr/bin/time`) or the shape of an assignment
/// (`NAME=...` or `NAME+=...`), which sets a variable. An argument such as `time`, `KEY=value`
/// or `--format=x` stays bare.
std::string quote_program(std::string_view word);

namespace detail {

/// `args.iter().map(..).collect::<Vec<_>>().join(" ")` — the body shared by
/// [`display_args`] and [`display_command`]'s tail. C++ only, with no Rust
/// item behind it: [`display_command`] passes the tail as a pair of iterators
/// rather than as a slice, so it does not have to copy it into a vector first.
template <typename It>
std::string join_quoted(It first, It last) {
  std::vector<std::string> quoted;
  for (It it = first; it != last; ++it) quoted.push_back(quote_word(std::string_view(*it)));
  std::string joined;
  for (size_t i = 0; i < quoted.size(); ++i) {
    if (i != 0) joined.push_back(' ');
    joined += quoted[i];
  }
  return joined;
}

/// Classify a program that `resolve_binary` could not resolve.
///
/// `which` answers one thing — "is this runnable from here" — for two different
/// situations, so a spelling that addresses the filesystem is stat'd to tell
/// them apart. A bare `PATH` name stays 127 even when a non-executable file of
/// that name exists somewhere, which is what `dash` and `bash` do.
// test-visible: private in Rust
Unrunnable classify_unrunnable(std::string_view program);

// test-visible: private in Rust
std::string_view default_shell();

// test-visible: private in Rust
std::string_view command_flag(std::string_view shell);

}  // namespace detail

// ---- template bodies -------------------------------------------------------
//
// Rust (src/core/shell.rs):
//
//   pub fn display_args<S: AsRef<str>>(args: &[S]) -> String {
//       args.iter()
//           .map(|arg| quote_word(arg.as_ref()))
//           .collect::<Vec<_>>()
//           .join(" ")
//   }
//
//   pub fn display_command<S: AsRef<str>>(argv: &[S]) -> String {
//       let Some((program, args)) = argv.split_first() else {
//           return String::new();
//       };
//       let program = quote_program(program.as_ref());
//       if args.is_empty() {
//           program.into_owned()
//       } else {
//           format!("{program} {}", display_args(args))
//       }
//   }

template <typename S>
std::string display_args(const std::vector<S>& args) {
  return detail::join_quoted(args.begin(), args.end());
}

inline std::string display_args(std::initializer_list<std::string_view> args) {
  return detail::join_quoted(args.begin(), args.end());
}

template <typename S>
std::string display_command(const std::vector<S>& argv) {
  // `let Some((program, args)) = argv.split_first() else { return String::new(); }`
  if (argv.empty()) return std::string();
  const std::string program = quote_program(std::string_view(argv[0]));
  if (argv.size() == 1) return program;  // `args.is_empty()`: the program alone
  return fmt::format("{} {}", program, detail::join_quoted(argv.begin() + 1, argv.end()));
}

inline std::string display_command(std::initializer_list<std::string_view> argv) {
  // A braced list has no `split_first`, so the first word is taken and the rest
  // handed over the same way the vector overload hands over its tail.
  if (argv.size() == 0) return std::string();
  const std::string program = quote_program(*argv.begin());
  if (argv.size() == 1) return program;
  return fmt::format("{} {}", program, detail::join_quoted(argv.begin() + 1, argv.end()));
}

}  // namespace rtk::core::shell
