// Tests for core/shell.cpp, translated from src/core/shell.rs's `mod tests`.
//
// The Rust file's `mod label_scan` is a test of its own and lives in
// shell_label_scan_test.cpp.

#include "core/shell.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <fmt/format.h>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"

namespace {

using rtk::core::shell::detail::command_flag;
using rtk::core::shell::command_from_args;
using rtk::core::shell::detail::default_shell;
using rtk::core::shell::direct_command;
using rtk::core::shell::display_args;
using rtk::core::shell::display_command;
using rtk::core::shell::quote_program;
using rtk::core::shell::quote_word;
using rtk::core::shell::shell_command;
using rtk::core::shell::spawn_failure;
using rtk::core::shell::with_args;
using rtk::core::shell::EXIT_COMMAND_NOT_EXECUTABLE;
using rtk::core::shell::EXIT_COMMAND_NOT_FOUND;
using rtk::core::shell::Launch;
using rtk::core::shell::Ready;
using rtk::core::shell::Unrunnable;

/// `launch.expect("..")`: an error is Rust's panic, as `expect` gives it.
Launch expect_launch(rtk::Result<Launch> result, const std::string& msg) {
  if (result.is_err()) rtk::panic(msg + ": " + result.error().to_string_debug());
  return std::move(result.value());
}

rtk::Command ready(Launch launch) {
  if (Ready* command = std::get_if<Ready>(&launch)) return std::move(command->command);
  rtk::panic(fmt::format("expected a spawnable command, got {}",
                         std::get<Unrunnable>(launch).message));
}

Unrunnable unrunnable(Launch launch) {
  if (Unrunnable* outcome = std::get_if<Unrunnable>(&launch)) return *outcome;
  rtk::panic("expected an unrunnable program");
}

/// `std::env::current_exe()`.
std::string current_exe() {
#ifdef __APPLE__
  uint32_t size = 4096;
  std::string out(size, '\0');
  if (_NSGetExecutablePath(out.data(), &size) != 0) rtk::panic("resolve current test executable");
  out.resize(rtk::str::find(out, '\0').value_or(out.size()));
  return out;
#else
  std::string out(4096, '\0');
  const ssize_t n = ::readlink("/proc/self/exe", out.data(), out.size());
  if (n < 0) rtk::panic("resolve current test executable");
  out.resize(static_cast<size_t>(n));
  return out;
#endif
}

/// `tempfile::tempdir()` for the two tests that need a directory: a fresh one
/// under the temporary root, removed with its contents on destruction.
///
/// Rust's tests call `tempfile::tempdir()`. The port's counterpart is
/// `rtk::core::test_isolation::tempdir()`, whose `.cpp` does not exist yet, so
/// this does what these two tests use of it — `dir.path()` — and gives way to
/// the real call once `core/test_isolation.cpp` is translated.
class TempDir {
 public:
  TempDir() {
    char tmpl[] = "/tmp/rtk-shell-test-XXXXXX";
    const char* made = ::mkdtemp(tmpl);
    if (made == nullptr) rtk::panic("create tempdir");
    path_ = rtk::Path(made);
  }
  ~TempDir() { (void)rtk::fs::remove_dir_all(path_); }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  const rtk::Path& path() const { return path_; }

 private:
  rtk::Path path_;
};

}  // namespace

TEST(Shell, direct_command_preserves_argument_boundaries) {
  const std::vector<std::string> args = {"echo", "a b", "*", "$HOME"};
  rtk::Command command = ready(expect_launch(direct_command(args), "build direct command"));
  const std::vector<std::string> actual = command.get_args();

  EXPECT_EQ(actual, (std::vector<std::string>{"a b", "*", "$HOME"}));
}

TEST(Shell, direct_command_requires_program) { EXPECT_TRUE(direct_command({}).is_err()); }

TEST(Shell, direct_command_reports_a_missing_program_as_127) {
  const std::vector<std::string> args = {"rtk-no-such-binary-4c1f", "arg"};
  const Unrunnable outcome =
      unrunnable(expect_launch(direct_command(args), "missing program is an outcome"));

  EXPECT_EQ(outcome.code, EXIT_COMMAND_NOT_FOUND);
  EXPECT_TRUE(rtk::str::contains(outcome.message, "command not found")) << outcome.message;
}

TEST(Shell, direct_command_reports_an_unexecutable_path_as_126) {
  TempDir dir;
  const rtk::Path file = dir.path().join(rtk::Path("noexec"));
  ASSERT_TRUE(rtk::fs::write(file, "not executable").is_ok()) << "write file";

  {
    const std::vector<std::string> args = {file.to_string_lossy()};
    const Unrunnable outcome =
        unrunnable(expect_launch(direct_command(args), "unusable program is an outcome"));
    EXPECT_EQ(outcome.code, EXIT_COMMAND_NOT_EXECUTABLE);
    EXPECT_TRUE(rtk::str::contains(outcome.message, "Permission denied")) << outcome.message;
  }

  {
    const std::vector<std::string> args = {dir.path().to_string_lossy()};
    const Unrunnable outcome =
        unrunnable(expect_launch(direct_command(args), "a directory is an outcome"));
    EXPECT_EQ(outcome.code, EXIT_COMMAND_NOT_EXECUTABLE);
    EXPECT_TRUE(rtk::str::contains(outcome.message, "Is a directory")) << outcome.message;
  }
}

TEST(Shell, a_single_shell_phrase_falls_back_to_the_platform_shell) {
  for (const std::string& phrase :
       std::vector<std::string>{"echo one two", "true && false", "echo x | grep x", ""}) {
    rtk::Command command = ready(
        expect_launch(direct_command({phrase}), "fallback builds a shell command"));

    const std::string program = command.get_program();
    const std::optional<std::string> name = rtk::Path(program).file_name();
    EXPECT_TRUE(name.has_value() && rtk::str::starts_with(*name, default_shell()))
        << "expected the platform shell, got " << program;
    const std::vector<std::string> actual = command.get_args();
    EXPECT_EQ(actual,
              (std::vector<std::string>{std::string(command_flag(default_shell())), phrase}))
        << rtk::str::debug(phrase);
  }
}

TEST(Shell, the_fallback_requires_a_single_unresolvable_phrase) {
  {
    const std::vector<std::string> args = {"echo one two", "x"};
    const Unrunnable outcome =
        unrunnable(expect_launch(direct_command(args), "extra args stay direct"));
    EXPECT_EQ(outcome.code, EXIT_COMMAND_NOT_FOUND);
  }
  {
    const std::vector<std::string> args = {"rtk-no-such-binary-4c1f"};
    const Unrunnable outcome =
        unrunnable(expect_launch(direct_command(args), "bare word stays direct"));
    EXPECT_EQ(outcome.code, EXIT_COMMAND_NOT_FOUND);
  }
}

TEST(Shell, an_existing_unexecutable_path_keeps_126_over_the_shell) {
  TempDir dir;
  const rtk::Path spaced = dir.path().join(rtk::Path("a b"));
  ASSERT_TRUE(rtk::fs::create_dir(spaced).is_ok()) << "create spaced dir";

  const std::vector<std::string> args = {spaced.to_string_lossy()};
  const Unrunnable outcome =
      unrunnable(expect_launch(direct_command(args), "existing path stays direct"));
  EXPECT_EQ(outcome.code, EXIT_COMMAND_NOT_EXECUTABLE);
}

TEST(Shell, bare_path_names_without_a_separator_stay_127) {
  // `dash` answers 127 for a bare name it cannot resolve even when a
  // non-executable file of that name exists in the working directory.
  const Unrunnable outcome = rtk::core::shell::detail::classify_unrunnable("Cargo.toml");
  EXPECT_EQ(outcome.code, EXIT_COMMAND_NOT_FOUND);
}

TEST(Shell, spawn_failure_maps_the_program_errors_and_nothing_else) {
  const rtk::Error not_found = rtk::Error::from_io(
                                   rtk::IoError::new_(rtk::IoErrorKind::NotFound, "entity not found"))
                                   .context("Failed to spawn process");
  const std::optional<Unrunnable> mapped = spawn_failure("prog", not_found);
  ASSERT_TRUE(mapped.has_value()) << "mapped";
  EXPECT_EQ(mapped->code, EXIT_COMMAND_NOT_FOUND);

  const rtk::Error denied =
      rtk::Error::from_io(rtk::IoError::new_(rtk::IoErrorKind::PermissionDenied, "permission denied"));
  const std::optional<Unrunnable> denied_mapped = spawn_failure("prog", denied);
  ASSERT_TRUE(denied_mapped.has_value()) << "mapped";
  EXPECT_EQ(denied_mapped->code, EXIT_COMMAND_NOT_EXECUTABLE);

  const rtk::Error unrelated =
      rtk::Error::from_io(rtk::IoError::new_(rtk::IoErrorKind::BrokenPipe, "broken pipe"));
  EXPECT_FALSE(spawn_failure("prog", unrelated).has_value());
}

TEST(Shell, shell_command_uses_shell_specific_flag) {
  EXPECT_EQ(command_flag("fish"), "-c");
  EXPECT_EQ(command_flag("/bin/zsh"), "-c");
  EXPECT_EQ(command_flag("cmd.exe"), "/C");
  EXPECT_EQ(command_flag("pwsh"), "-Command");
}

TEST(Shell, shell_command_rejects_empty_shell) {
  EXPECT_TRUE(shell_command("echo ok", std::string_view(" ")).is_err());
}

TEST(Shell, shell_command_reports_a_missing_shell_as_an_outcome) {
  const Unrunnable outcome = unrunnable(expect_launch(
      shell_command("echo ok", std::string_view("rtk-no-such-shell-4c1f")), "outcome, not error"));
  EXPECT_EQ(outcome.code, EXIT_COMMAND_NOT_FOUND);
}

TEST(Shell, shell_mode_requires_one_script_argument) {
  const std::vector<std::string> split = {"echo", "ok"};
  EXPECT_TRUE(command_from_args(split, std::string_view("unused-shell")).is_err());

  const std::vector<std::string> quoted = {"echo ok"};
  const std::string exe = current_exe();
  EXPECT_TRUE(command_from_args(quoted, std::string_view(exe)).is_ok());
}

TEST(Shell, display_args_quotes_every_shell_metacharacter) {
  const std::vector<std::string> args = {"/bin/echo", "a b",      "*",   "$HOME",
                                         "a;b",       "x&&y", "p|q"};

  EXPECT_EQ(display_args(args), "/bin/echo 'a b' '*' '$HOME' 'a;b' 'x&&y' 'p|q'");
}

TEST(Shell, quote_word_keeps_plain_words_as_written) {
  for (const std::string& word : std::vector<std::string>{"git",     "--oneline", "-n", "src/main.rs",
                                                          "--format=%H", "user@host:path", "a,b+c",
                                                          "_x.y"}) {
    EXPECT_EQ(quote_word(word), word);
  }
}

TEST(Shell, quote_word_quotes_a_blank) {
  EXPECT_EQ(quote_word("a b"), "'a b'");
  EXPECT_EQ(quote_word("a\tb"), "'a\tb'");
  EXPECT_EQ(quote_word("a\nb"), "'a\nb'");
}

TEST(Shell, quote_word_quotes_every_special_byte_class) {
  for (const std::string& word : std::vector<std::string>{
           "foo()", "$HOME", "a;b", "x&&y", "p|q", "<in", "out>", "`id`", "\"q\"", "a\\b", "*.rs",
           "a?", "[ab]", "{a,b}", "!x", "#c", "~", "^x", "\x07"}) {
    EXPECT_EQ(quote_word(word), fmt::format("'{}'", word)) << rtk::str::debug(word);
  }
}

TEST(Shell, quote_word_escapes_an_inner_single_quote) {
  EXPECT_EQ(quote_word("it's"), R"('it'\''s')");
  EXPECT_EQ(quote_word("'"), R"(''\''')");
}

/// zsh expands a word starting with `=` to a command's path, so that word is quoted;
/// an `=` later in a word stays bare.
TEST(Shell, quote_word_quotes_a_leading_equals_sign) {
  EXPECT_EQ(quote_word("=foo"), "'=foo'");
  EXPECT_EQ(quote_word("="), "'='");
  EXPECT_EQ(quote_word("--format=x"), "--format=x");
  EXPECT_EQ(quote_word("KEY=value"), "KEY=value");
}

/// A bash reserved word in command position is part of bash's grammar, so it is quoted
/// there and nowhere else.
TEST(Shell, a_reserved_word_as_program_is_quoted) {
  for (const std::string& word : std::vector<std::string>{"time", "if", "while", "function"}) {
    EXPECT_EQ(quote_program(word), fmt::format("'{}'", word)) << rtk::str::debug(word);
  }
  for (const std::string& word : std::vector<std::string>{"!", "[[", "]]", "{", "}"}) {
    EXPECT_EQ(quote_word(word), fmt::format("'{}'", word)) << rtk::str::debug(word);
  }
  EXPECT_EQ(quote_word("time"), "time");
  EXPECT_EQ(quote_program("timeout"), "timeout");
}

/// A program word shaped like `NAME=...` reads as an assignment in a shell, so it is
/// quoted; the same word as an argument is not.
TEST(Shell, an_assignment_shaped_program_word_is_quoted) {
  EXPECT_EQ(quote_program("FOO=1"), "'FOO=1'");
  EXPECT_EQ(quote_program("FOO+=1"), "'FOO+=1'");
  EXPECT_EQ(quote_program("+=1"), "+=1");
  EXPECT_EQ(quote_word("FOO+=1"), "FOO+=1");
  EXPECT_EQ(quote_program("_x2=a b"), "'_x2=a b'");
  EXPECT_EQ(quote_program("./a=b"), "./a=b");
  EXPECT_EQ(quote_program("2x=y"), "2x=y");
  EXPECT_EQ(quote_program("make"), "make");
  EXPECT_EQ(quote_program("/p/My Tools/run"), "'/p/My Tools/run'");
  EXPECT_EQ(display_command({std::string_view("FOO=1"), std::string_view("KEY=value"),
                             std::string_view("--format=x")}),
            "'FOO=1' KEY=value --format=x");
  EXPECT_EQ(display_command({std::string_view("make")}), "make");
  EXPECT_EQ(display_command({std::string_view("time"), std::string_view("ls")}), "'time' ls");
  EXPECT_EQ(display_command({std::string_view("env"), std::string_view("time")}), "env time");
  EXPECT_EQ(display_command(std::vector<std::string>{}), "");
}

TEST(Shell, with_args_leaves_no_trailing_space) {
  EXPECT_EQ(with_args("git diff", ""), "git diff");
  EXPECT_EQ(with_args("git diff", "--stat 'a b'"), "git diff --stat 'a b'");
}

TEST(Shell, quote_word_writes_the_empty_word_as_two_quotes) {
  EXPECT_EQ(quote_word(""), "''");
  EXPECT_EQ(display_args({std::string_view("grep"), std::string_view(""), std::string_view("f")}),
            "grep '' f");
}

TEST(Shell, quote_word_quotes_non_ascii_text) {
  EXPECT_EQ(quote_word("héllo"), "'héllo'");
  EXPECT_EQ(quote_word("日本語"), "'日本語'");
}

TEST(Shell, display_args_keeps_word_boundaries) {
  EXPECT_EQ(display_args({std::string_view("-n"), std::string_view("a b"), std::string_view("f")}),
            "-n 'a b' f");
  EXPECT_EQ(
      display_args({std::string_view("-n"), std::string_view("a"), std::string_view("b"),
                    std::string_view("f")}),
      "-n a b f");
}
