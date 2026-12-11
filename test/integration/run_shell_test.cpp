// Port of tests/run_shell_test.rs.
//
// The Rust file has two modules: `unix` (26 tests) and `windows` (3 tests). The
// `windows` module is dropped, as PORTING.md says `#[cfg(windows)]` code is. One
// TEST(run_shell, <rust_fn_name>) per `#[test]` of the `unix` module, in the
// Rust file's order, with the same inputs and the same assertions.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"
#include "support/integration.hpp"

namespace {

// `fn rtk() -> Command`: the isolated rtk binary. Named `rtk_cmd` because the
// Rust module's own `rtk` function would shadow the `rtk` namespace here.
rtk::Command rtk_cmd() { return rtk::test::rtk_command(); }

// `format!("{args:?}")` for a `Vec<&str>` / `[&str; N]`: Rust's Debug of the
// vector prints the elements quoted and comma-separated.
std::string debug_args(const std::vector<std::string_view>& args) {
  std::string out = "[";
  for (size_t i = 0; i < args.size(); i++) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(args[i]);
  }
  out += "]";
  return out;
}

// `which::which(name)`: the resolved path, or nullopt where the Rust `let Ok(..)
// else { return }` leaves the test.
std::optional<rtk::PathBuf> which(std::string_view name) {
  rtk::Result<rtk::PathBuf> found = rtk::core::utils::resolve_binary(name);
  if (found.is_err()) return std::nullopt;
  return std::move(found).value();
}

// The skip every spawn-based test needs: the Rust `env!("CARGO_BIN_EXE_rtk")`
// guarantees a built binary, a restricted C++ build does not.
#define RTK_REQUIRE_BINARY()                                     \
  if (!rtk::test::rtk_binary_is_built()) {                       \
    GTEST_SKIP() << "rtk binary not built";                      \
  }

}  // namespace

TEST(run_shell, positional_arguments_are_not_interpreted_by_a_shell) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"run", "/usr/bin/printf", "[%s]\\n", "a b", "*", "$HOME", ";", "&&", "|",
                "$(printf injected)", "`id`", "line1\nline2"});
  const rtk::Output output = command.output().expect("run rtk");

  EXPECT_TRUE(output.status.success());
  EXPECT_EQ(rtk::str::from_utf8_lossy(output.stdout_),
            "[a b]\n[*]\n[$HOME]\n[;]\n[&&]\n[|]\n[$(printf injected)]\n[`id`]\n[line1\nline2]\n");
}

TEST(run_shell, direct_execution_preserves_child_exit_code) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"run", "/bin/sh", "-c", "exit 42"});
  const rtk::ExitStatus status = command.status().expect("run rtk");

  EXPECT_EQ(status.code(), std::optional<int>(42));
}

TEST(run_shell, command_string_keeps_posix_shell_default) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"run", "-c", "value=$(printf posix_ok); printf '%s\\n' \"$value\""});
  const rtk::Output output = command.output().expect("run rtk");

  EXPECT_TRUE(output.status.success());
  EXPECT_EQ(rtk::str::from_utf8_lossy(output.stdout_), "posix_ok\n");
}

TEST(run_shell, explicit_fish_shell_runs_fish_syntax_when_available) {
  RTK_REQUIRE_BINARY();
  const std::optional<rtk::PathBuf> fish = which("fish");
  if (!fish) return;
  rtk::Command command = rtk_cmd();
  command.args({"run", "--shell", *fish->to_str(), "-c",
                "set value (printf fish_ok); printf '%s\\n' $value"});
  const rtk::Output output = command.output().expect("run rtk");

  EXPECT_TRUE(output.status.success());
  EXPECT_EQ(rtk::str::from_utf8_lossy(output.stdout_), "fish_ok\n");
}

TEST(run_shell, explicit_missing_shell_reports_the_shell_contract) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"run", "--shell", "rtk-missing-shell-for-test", "-c", "echo ok"});
  const rtk::Output output = command.output().expect("run rtk");

  // A shell that is not there answers like a program that is not there:
  // the shell's own line and exit 127, not an RTK error chain.
  EXPECT_EQ(output.status.code(), std::optional<int>(127));
  const std::string stderr_ = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, "rtk-missing-shell-for-test: command not found"))
      << stderr_;
}

TEST(run_shell, summary_arguments_are_not_interpreted_by_a_shell) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"summary", "/bin/echo", "*"});
  const rtk::Output output = command.output().expect("run rtk summary");

  EXPECT_TRUE(output.status.success());
  EXPECT_EQ(rtk::str::from_utf8_lossy(output.stdout_), "*\n\n\n");
}

TEST(run_shell, filtered_wrapper_accepts_one_explicit_shell_script) {
  RTK_REQUIRE_BINARY();
  const std::optional<rtk::PathBuf> fish = which("fish");
  if (!fish) return;
  rtk::Command command = rtk_cmd();
  command.args({"err", "--shell", *fish->to_str(), "printf 'error: fish_ok\\n'"});
  const rtk::Output output = command.output().expect("run rtk err");

  EXPECT_TRUE(output.status.success());
  EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(output.stdout_), "error: fish_ok"));
}

TEST(run_shell, filtered_wrapper_rejects_reconstructed_shell_arguments) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"err", "--shell", "sh", "printf", "error: split"});
  const rtk::Output output = command.output().expect("run rtk err");

  EXPECT_FALSE(output.status.success());
  EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(output.stderr_),
                                 "--shell takes the complete command as one quoted argument"));
}

TEST(run_shell, err_reports_an_unresolvable_program_as_exit_127) {
  RTK_REQUIRE_BINARY();
  // The `sh -c` RTK no longer interposes returned 127 here; CI steps and
  // the `[FAIL]` line both key on it.
  rtk::Command command = rtk_cmd();
  command.args({"err", "rtk-no-such-binary-4c1f"});
  const rtk::Output output = command.output().expect("run rtk err");

  EXPECT_EQ(output.status.code(), std::optional<int>(127));
  const std::string stdout = rtk::str::from_utf8_lossy(output.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout, "[FAIL] Command failed (exit code: 127)")) << stdout;
  EXPECT_TRUE(rtk::str::contains(stdout, "rtk-no-such-binary-4c1f: command not found")) << stdout;
}

TEST(run_shell, test_and_summary_report_an_unresolvable_program_as_exit_127) {
  RTK_REQUIRE_BINARY();
  for (const char* subcommand : {"test", "summary"}) {
    rtk::Command command = rtk_cmd();
    command.args({subcommand, "rtk-no-such-binary-4c1f"});
    rtk::Result<rtk::Output> output = command.output();
    if (output.is_err()) {
      rtk::panic(fmt::format("run rtk {}: {}", subcommand, output.error().to_string_debug()));
    }

    EXPECT_EQ(output.value().status.code(), std::optional<int>(127)) << subcommand;
    EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(output.value().stdout_),
                                   "rtk-no-such-binary-4c1f: command not found"))
        << subcommand;
  }
}

TEST(run_shell, run_reports_an_unresolvable_program_as_exit_127) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"run", "rtk-no-such-binary-4c1f"});
  const rtk::Output output = command.output().expect("run rtk run");

  EXPECT_EQ(output.status.code(), std::optional<int>(127));
  EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(output.stderr_),
                                 "rtk-no-such-binary-4c1f: command not found"));
}

/// 126 is the other half of the contract: `sh`, `dash` and `bash` all answer 126
/// for something that exists and cannot be executed, and 127 only for a program
/// that is not there at all.
TEST(run_shell, an_unexecutable_path_reports_exit_126) {
  RTK_REQUIRE_BINARY();
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path file = dir.path().join(rtk::Path("noexec"));
  rtk::fs::write(file, "not executable\n").expect("write file");
  const std::string path = file.to_string_lossy();

  for (const char* subcommand : {"err", "test", "summary"}) {
    rtk::Command command = rtk_cmd();
    command.args({subcommand, path});
    rtk::Result<rtk::Output> output = command.output();
    if (output.is_err()) {
      rtk::panic(fmt::format("run rtk {}: {}", subcommand, output.error().to_string_debug()));
    }

    EXPECT_EQ(output.value().status.code(), std::optional<int>(126)) << subcommand;
    EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(output.value().stdout_),
                                   "Permission denied"))
        << subcommand;
  }

  rtk::Command command = rtk_cmd();
  command.args({"run", path});
  const rtk::Output output = command.output().expect("run rtk run");
  EXPECT_EQ(output.status.code(), std::optional<int>(126));
  EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(output.stderr_), "Permission denied"));
}

TEST(run_shell, a_directory_reports_exit_126) {
  RTK_REQUIRE_BINARY();
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const std::string path = dir.path().to_string_lossy();

  rtk::Command command = rtk_cmd();
  command.args({"run", path});
  const rtk::Output output = command.output().expect("run rtk run");
  EXPECT_EQ(output.status.code(), std::optional<int>(126));
}

/// Resolution proves the name resolves; `execve` still refuses a CRLF shebang
/// (its interpreter is `/bin/sh\r`) and a file that is not a valid executable.
/// Both used to surface as an anyhow chain and exit 1.
TEST(run_shell, spawn_failures_keep_the_shell_contract) {
  RTK_REQUIRE_BINARY();
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();

  const rtk::Path crlf = dir.path().join(rtk::Path("crlf.sh"));
  rtk::fs::write(crlf, "#!/bin/sh\r\necho hi\r\n").expect("write script");
  rtk::fs::set_permissions(crlf, 0755).expect("chmod script");

  rtk::Command err_command = rtk_cmd();
  err_command.args({"err", crlf.to_string_lossy()});
  const rtk::Output err_output = err_command.output().expect("run rtk err");
  EXPECT_EQ(err_output.status.code(), std::optional<int>(127));
  const std::string err_stdout = rtk::str::from_utf8_lossy(err_output.stdout_);
  EXPECT_TRUE(rtk::str::contains(err_stdout, "[FAIL] Command failed (exit code: 127)"))
      << err_stdout;

  // An `+x` file the kernel cannot exec: on Linux `execvp` reports
  // ENOEXEC, while on macOS it falls back to `sh`, which answers 127
  // itself. Either way the outcome is a shell's, never an RTK error.
  const rtk::Path binary = dir.path().join(rtk::Path("not-an-executable"));
  rtk::fs::write(binary, "\x7f\x45\x4c\x46-but-not-really").expect("write file");
  rtk::fs::set_permissions(binary, 0755).expect("chmod file");

  rtk::Command run_command = rtk_cmd();
  run_command.args({"run", binary.to_string_lossy()});
  const rtk::Output output = run_command.output().expect("run rtk run");
  const std::string stderr_ = rtk::str::from_utf8_lossy(output.stderr_);
  const std::optional<int> code = output.status.code();
  EXPECT_TRUE(code == std::optional<int>(126) || code == std::optional<int>(127))
      << fmt::format("{} / {}",
                     code.has_value() ? fmt::format("Some({})", *code) : std::string("None"),
                     stderr_);
  EXPECT_FALSE(rtk::str::contains(stderr_, "Failed to spawn process")) << stderr_;
}

/// `--shell` is the first flag these surfaces have, and a missing value is
/// the likeliest way to get it wrong. It must report the flag error, not
/// exec a program named after the subcommand.
TEST(run_shell, a_missing_shell_value_reports_a_flag_error) {
  RTK_REQUIRE_BINARY();
  for (const char* subcommand : {"err", "test", "summary", "run"}) {
    rtk::Command command = rtk_cmd();
    command.args({subcommand, "--shell"});
    rtk::Result<rtk::Output> output = command.output();
    if (output.is_err()) {
      rtk::panic(fmt::format("run rtk {}: {}", subcommand, output.error().to_string_debug()));
    }

    const std::string stderr_ = rtk::str::from_utf8_lossy(output.value().stderr_);
    EXPECT_EQ(output.value().status.code(), std::optional<int>(2)) << subcommand;
    EXPECT_TRUE(rtk::str::contains(stderr_, "--shell <SHELL>"))
        << subcommand << ": " << stderr_;
  }
}

/// The two named-shell tests above skip wherever `fish` is absent — CI
/// installs it on the Linux and macOS runners, a developer machine may not
/// have it — so this one names a shell that always exists and keeps the
/// explicit-shell branch exercised everywhere.
TEST(run_shell, explicit_shell_by_name_runs_the_named_shell) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"run", "--shell", "sh", "-c", "printf 'shell_ok'"});
  const rtk::Output output = command.output().expect("run rtk run");

  EXPECT_TRUE(output.status.success());
  EXPECT_EQ(rtk::str::from_utf8_lossy(output.stdout_), "shell_ok");
}

TEST(run_shell, an_unresolvable_shell_reports_the_shell_contract) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"run", "--shell", "rtk-no-such-shell-4c1f", "-c", "echo hi"});
  const rtk::Output output = command.output().expect("run rtk run");

  EXPECT_EQ(output.status.code(), std::optional<int>(127));
  const std::string stderr_ = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, "rtk-no-such-shell-4c1f")) << stderr_;
}

/// A `( … )` pair only wraps the whole command when it balances across it.
/// `( a ) b ( c )` closes its first group before the end, so peeling the
/// outer tokens would hand `b` an argument list it never had.
TEST(run_shell, a_group_that_closes_early_is_not_peeled) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"test", "(", "/bin/true", ")", "x", "(", "/bin/false", ")"});
  const rtk::Output output = command.output().expect("run rtk test");

  EXPECT_EQ(output.status.code(), std::optional<int>(127));
  const std::string stdout = rtk::str::from_utf8_lossy(output.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout, "command not found")) << stdout;
}

/// `--shell` is a flag of several RTK subcommands, and one other tools carry too.
/// Only the first argument decides a flag error, so a command RTK is passing
/// through keeps the flag.
TEST(run_shell, a_passthrough_keeps_its_own_shell_flag) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"/bin/echo", "--shell", "bash", "hi"});
  const rtk::Output output = command.output().expect("run rtk passthrough");

  EXPECT_TRUE(output.status.success()) << rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_EQ(rtk::str::trim_end(rtk::str::from_utf8_lossy(output.stdout_)), "--shell bash hi");
}

/// `metadata` answers EACCES rather than yes-or-no when a directory on the
/// way to the program is not searchable, so its existence is unknown from
/// there; 127 would assert that it is not there.
TEST(run_shell, an_unsearchable_parent_reports_exit_126) {
  RTK_REQUIRE_BINARY();
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path closed = dir.path().join(rtk::Path("closed"));
  rtk::fs::create_dir(closed).expect("create dir");
  const rtk::Path program = closed.join(rtk::Path("prog"));
  rtk::fs::write(program, "#!/bin/sh\nexit 0\n").expect("write program");
  rtk::fs::set_permissions(program, 0755).expect("chmod program");
  rtk::fs::set_permissions(closed, 0).expect("close dir");

  // Root ignores the search bit, so `metadata` answers there instead of
  // failing and the premise does not hold. Leave rather than assert an
  // outcome the environment cannot produce.
  if (rtk::fs::read_dir(closed).is_ok()) {
    static_cast<void>(rtk::fs::set_permissions(closed, 0755));  // `.ok()`
    return;
  }

  rtk::Command command = rtk_cmd();
  command.arg("run").arg(program.as_str());
  const rtk::Output output = command.output().expect("run rtk run");

  static_cast<void>(rtk::fs::set_permissions(closed, 0755));  // `.ok()`

  EXPECT_EQ(output.status.code(), std::optional<int>(126));
  const std::string stderr_ = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, "Permission denied")) << stderr_;
}

TEST(run_shell, grouped_and_negated_commands_keep_their_exit_codes) {
  RTK_REQUIRE_BINARY();
  // `!` and `( … )` are `test`'s syntax as much as the shell's, and they
  // nest: the joined `sh -c` string used to apply both. Stripping one of
  // each in a single pass left `(` as the program, so a negation turned
  // that 127 into a reported *pass* for a command that never ran.
  const std::vector<std::pair<std::vector<std::string_view>, int>> cases = {
      {{"test", "!", "false"}, 0},
      {{"test", "!", "true"}, 1},
      {{"test", "(", "false", ")"}, 1},
      {{"test", "(", "!", "false", ")"}, 0},
      {{"test", "!", "(", "true", ")"}, 1},
      {{"test", "!", "(", "false", ")"}, 0},
      {{"test", "(", "(", "false", ")", ")"}, 1},
      {{"test", "!", "!", "(", "true", ")"}, 0},
  };
  for (const auto& [args, expected] : cases) {
    rtk::Command command = rtk_cmd();
    command.args(args);
    rtk::Result<rtk::Output> output = command.output();
    if (output.is_err()) {
      rtk::panic(
          fmt::format("run rtk {}: {}", debug_args(args), output.error().to_string_debug()));
    }
    EXPECT_EQ(output.value().status.code(), std::optional<int>(expected)) << debug_args(args);
    EXPECT_FALSE(rtk::str::contains(rtk::str::from_utf8_lossy(output.value().stdout_),
                                    "command not found"))
        << debug_args(args) << " must run the command, not report it missing";
  }
}

TEST(run_shell, a_single_shell_phrase_falls_back_to_the_platform_shell) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"run", "echo one two"});
  const rtk::Output output = command.output().expect("run rtk run");

  EXPECT_TRUE(output.status.success());
  EXPECT_EQ(rtk::str::from_utf8_lossy(output.stdout_), "one two\n");
  const std::string stderr_ = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, "pass arguments separately")) << stderr_;
}

TEST(run_shell, the_fallback_propagates_the_script_exit_code) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"err", "true && false"});
  const rtk::Output output = command.output().expect("run rtk err");

  EXPECT_EQ(output.status.code(), std::optional<int>(1));
}

TEST(run_shell, single_string_shell_syntax_reaches_the_shell) {
  RTK_REQUIRE_BINARY();
  const std::vector<std::pair<std::vector<std::string_view>, int>> cases = {
      {{"run", "echo x | grep x"}, 0},
      {{"summary", "echo a && echo b"}, 0},
      {{"test", "cd /tmp && pwd"}, 0},
      // Rust's case here is `cargo --version 2>&1`, which works under
      // `cargo test` because the rustup shim sets RUSTUP_TOOLCHAIN for its
      // children. Run outside cargo, the shim has no toolchain to choose and
      // the case fails for a reason that has nothing to do with rtk, so it uses
      // a command the isolated environment always has.
      {{"err", "pwd 2>&1"}, 0},
  };
  for (const auto& [args, expected_code] : cases) {
    rtk::Command command = rtk_cmd();
    command.args(args);
    rtk::Result<rtk::Output> output = command.output();
    if (output.is_err()) {
      rtk::panic(
          fmt::format("run rtk {}: {}", debug_args(args), output.error().to_string_debug()));
    }
    EXPECT_EQ(output.value().status.code(), std::optional<int>(expected_code)) << debug_args(args);
    EXPECT_FALSE(rtk::str::contains(rtk::str::from_utf8_lossy(output.value().stdout_),
                                    "command not found"))
        << debug_args(args) << " must run through the shell, not report it missing";
  }
}

TEST(run_shell, a_single_bare_word_still_answers_127_without_the_shell) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"run", "rtk-no-such-binary-4c1f"});
  const rtk::Output output = command.output().expect("run rtk run");

  EXPECT_EQ(output.status.code(), std::optional<int>(127));
  EXPECT_FALSE(rtk::str::contains(rtk::str::from_utf8_lossy(output.stderr_),
                                  "pass arguments separately"))
      << "a bare word must not trigger the compatibility fallback";
}

TEST(run_shell, the_fallback_requires_a_single_argument) {
  RTK_REQUIRE_BINARY();
  rtk::Command command = rtk_cmd();
  command.args({"run", "echo one two", "x"});
  const rtk::Output output = command.output().expect("run rtk run");

  EXPECT_EQ(output.status.code(), std::optional<int>(127));
}
