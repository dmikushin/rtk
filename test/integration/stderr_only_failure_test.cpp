// Port of tests/stderr_only_failure_test.rs.
//
// Stdout-only filters parse structured stdout, but a tool's diagnostics often go to
// stderr. Dropping that stream leaves a failing command looking silent; inventing a
// stdout message in its place is just as wrong. These pin both halves, along with the
// line endings rtk prints around a stub tool's output.

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"

#include <fmt/format.h>

namespace {

/// `Some(n)` in an `assert_eq!` against `Option<i32>`.
std::optional<int> some(int code) { return std::optional<int>(code); }

/// `std::env::var("PATH").unwrap_or_default()`: the developer's `PATH`, which a
/// test extends with its stand-ins first.
std::string path_var() {
  const char* path = std::getenv("PATH");
  return path != nullptr ? std::string(path) : std::string();
}

/// Writes an executable `name` in `dir` that runs `body`.
void fake_tool(const rtk::Path& dir, std::string_view name, std::string_view body) {
  const rtk::Path path = dir.join(rtk::Path(name));
  rtk::fs::write(path, fmt::format("#!/bin/sh\n{}\n", body)).expect("write fake tool");
  rtk::fs::set_permissions(path, 0755).expect("chmod fake tool");
}

/// Runs rtk with `dir` first on PATH, so the fake tool shadows any real one.
rtk::Output rtk_with(const rtk::Path& dir, const std::vector<std::string>& args) {
  const std::string path = fmt::format("{}:{}", dir.display(), path_var());
  rtk::Command cmd = rtk::test::rtk_command();
  return cmd.args(args).env("PATH", path).output().expect("run rtk");
}

/// What a failed assertion needs to show: both streams and the exit status.
std::string context(const rtk::Output& out) {
  const std::optional<int> code = out.status.code();
  return fmt::format("exit {}, stdout {}, stderr {}",
                     code ? fmt::format("Some({})", *code) : std::string("None"),
                     rtk::str::debug(rtk::str::from_utf8_lossy(out.stdout_)),
                     rtk::str::debug(rtk::str::from_utf8_lossy(out.stderr_)));
}

/// A golangci-lint that answers `--version`, then fails the way a config or build
/// error does: everything on stderr, stdout empty, non-zero exit.
void fake_golangci(const rtk::Path& dir, std::string_view failure) {
  fake_tool(dir, "golangci-lint",
            fmt::format(R"(if [ "$1" = "--version" ]; then
  echo "golangci-lint has version 1.64.8"
  exit 0
fi
{})",
                        failure));
}

TEST(stderr_only_failure_test, golangci_lint_stderr_only_failure_reaches_the_user) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  fake_golangci(dir.path(), R"(echo 'level=error msg="context loading failed: failed to load packages"' >&2
exit 3)");

  const rtk::Output out = rtk_with(dir.path(), {"golangci-lint", "run"});
  const std::string stderr_text = rtk::str::from_utf8_lossy(out.stderr_);

  EXPECT_TRUE(rtk::str::contains(stderr_text, "context loading failed"))
      << "the tool's own error must reach the user; " << context(out);
  EXPECT_EQ(out.status.code(), some(3)) << "exit code must propagate; " << context(out);
}

/// The command said nothing on stdout, so neither does rtk. A filter's "I got nothing"
/// placeholder is not a diagnostic — the real one is on stderr.
TEST(stderr_only_failure_test, no_invented_stdout_diagnostic_when_the_tool_used_stderr) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  fake_tool(dir.path(), "prettier", R"(echo "Checking formatting..." >&2
echo "[warn] src/a.js" >&2
echo "Code style issues found in the above file(s)." >&2
exit 1)");

  const rtk::Output out = rtk_with(dir.path(), {"prettier", "--check", "."});
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  const std::string stderr_text = rtk::str::from_utf8_lossy(out.stderr_);

  EXPECT_TRUE(rtk::str::trim(stdout_text).empty())
      << "prettier ran fine and reported on stderr; stdout must not claim otherwise; "
      << context(out);
  EXPECT_TRUE(rtk::str::contains(stderr_text, "[warn] src/a.js"))
      << "prettier's report must reach the user; " << context(out);
}

/// stderr goes out on its own stream, so it must not also be replayed on stdout.
TEST(stderr_only_failure_test, stderr_is_not_duplicated_onto_stdout) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  fake_tool(dir.path(), "ruff", R"(echo "stdout line"
echo "stderr diagnostic" >&2
exit 1)");

  const rtk::Output out = rtk_with(dir.path(), {"ruff", "check", "."});
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  const std::string stderr_text = rtk::str::from_utf8_lossy(out.stderr_);

  EXPECT_FALSE(rtk::str::contains(stdout_text, "stderr diagnostic"))
      << "stderr must not be replayed on stdout; " << context(out);
  EXPECT_TRUE(rtk::str::contains(stderr_text, "stderr diagnostic"))
      << "stderr must still reach the user; " << context(out);
}

/// A command that genuinely says nothing must stay silent.
TEST(stderr_only_failure_test, silent_command_stays_silent) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  fake_tool(dir.path(), "ruff", "exit 0");

  const rtk::Output out = rtk_with(dir.path(), {"ruff", "check", "."});

  EXPECT_TRUE(rtk::str::trim(rtk::str::from_utf8_lossy(out.stdout_)).empty())
      << "a silent command must not gain output; " << context(out);
  EXPECT_TRUE(rtk::str::trim(rtk::str::from_utf8_lossy(out.stderr_)).empty())
      << "a silent command must not gain diagnostics; " << context(out);
  EXPECT_EQ(out.status.code(), some(0)) << context(out);
}

/// Not a golangci-lint quirk: every stdout-only filter forwards stderr.
TEST(stderr_only_failure_test, stderr_forwarding_is_not_golangci_specific) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  fake_tool(dir.path(), "ruff", R"(echo "ruff failed hard" >&2
exit 2)");

  const rtk::Output out = rtk_with(dir.path(), {"ruff", "check", "."});

  EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(out.stderr_), "ruff failed hard"))
      << "stderr must reach the user for any stdout-only filter; " << context(out);
  EXPECT_EQ(out.status.code(), some(2)) << "exit code must propagate; " << context(out);
}

TEST(stderr_only_failure_test, the_k8s_alias_sees_the_boundary_the_caller_typed) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  fake_tool(dir.path(), "kubectl", R"(echo "ARGS: $*")");

  rtk::Output out = rtk_with(dir.path(), {"kubectl", "pods", "--", "--help"});
  std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "ARGS: pods -- --help"))
      << "the boundary was lost; got: " << stdout_text;

  out = rtk_with(dir.path(), {"kubectl", "pods", "--help"});
  stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "get pods") &&
              rtk::str::contains(stdout_text, "--help"))
      << "a plain request should forward to get pods; got: " << stdout_text;
}

TEST(stderr_only_failure_test, dotnet_help_is_forwarded_without_the_injected_binlog) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  fake_tool(dir.path(), "dotnet", R"(case "$*" in
  *-bl:*|*--report*) echo "MSBUILD : error MSB1025: an injected flag reached the tool" >&2; exit 1;;
esac
for a in "$@"; do
  case "$a" in
    --help|-h|-\?|/\?) echo "Usage: dotnet [options]"; echo "  -c, --configuration <CONFIG>"; exit 0;;
  esac
done
echo "Build succeeded."
exit 0)");

  for (const char* sub : {"build", "test", "format"}) {
    for (const char* flag : {"--help", "-h", "-?", "/?"}) {
      const rtk::Output out = rtk_with(dir.path(), {"dotnet", sub, flag});
      const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
      const std::string stderr_text = rtk::str::from_utf8_lossy(out.stderr_);
      EXPECT_TRUE(rtk::str::contains(stdout_text, "Usage: dotnet"))
          << fmt::format("dotnet {} {} did not return the usage; stdout: {} stderr: {}", sub, flag,
                         stdout_text, stderr_text);
      EXPECT_FALSE(rtk::str::contains(stderr_text, "MSB1025"))
          << fmt::format("dotnet {} {} reached the tool with an injected flag", sub, flag);
      EXPECT_EQ(out.status.code(), some(0)) << fmt::format("exit code for {} {}", sub, flag);
    }
  }
}

TEST(stderr_only_failure_test, go_tool_golangci_lint_probe_does_not_answer_for_the_lint_run) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const std::string issues =
      R"re({"Issues":[{"FromLinter":"errcheck","Text":"unchecked","Pos":{"Filename":"main.go","Line":1,"Column":1},"SourceLines":["x()"],"Severity":""}]})re";
  fake_tool(dir.path(), "go",
            fmt::format(R"(if [ "$1" = "tool" ] && [ "$3" = "--version" ]; then
  echo "golangci-lint has version 2.13.1"
  exit 0
fi
echo '{}'
exit 1)",
                        issues));

  const rtk::Output out = rtk_with(dir.path(), {"go", "tool", "golangci-lint", "run"});
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_FALSE(rtk::str::contains(stdout_text, "has version"))
      << "the probe answered for the run; got: " << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "errcheck"))
      << "expected the lint result; got: " << stdout_text;
}

/// golangci-lint exits 1 when it merely found lint issues. RTK reports them and
/// returns 0, so the linter running successfully does not fail a build.
TEST(stderr_only_failure_test, lint_issues_are_summarised_and_exit_zero) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const std::string issues =
      R"re({"Issues":[{"FromLinter":"errcheck","Text":"unchecked","Pos":{"Filename":"main.go","Line":1,"Column":1},"SourceLines":["x()"],"Severity":""}]})re";
  fake_golangci(dir.path(), fmt::format("echo '{}'\nexit 1", issues));

  const rtk::Output out = rtk_with(dir.path(), {"golangci-lint", "run"});
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(rtk::str::contains(stdout_text, "1 issues in 1 files") &&
              rtk::str::contains(stdout_text, "errcheck"))
      << "expected an issue summary; " << context(out);
  EXPECT_EQ(out.status.code(), some(0))
      << "exit 1 means issues found, which RTK reports without failing; " << context(out);
}

/// The guard's promise is about what reaches the user, so it has to hold at the printer
/// too: a summary longer than the command's output falls back to that output, and the
/// bytes rtk emits for it must be the tool's own, not one more. `go vet` runs in the
/// tool's own output format, so the fallback is the command's bytes and not a format
/// rtk chose for it.
TEST(stderr_only_failure_test, guard_fallback_emits_exactly_the_command_bytes) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  fake_tool(dir.path(), "go", "printf 'ok\\n'");

  const rtk::Output out = rtk_with(dir.path(), {"go", "vet", "./..."});

  EXPECT_EQ(out.stdout_, std::string("ok\n")) << "guard fallback; " << context(out);
}

/// A filter that leaves its last line unterminated gets exactly one newline from the
/// printer.
TEST(stderr_only_failure_test, filtered_report_ends_with_exactly_one_newline) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const std::string issues =
      R"re({"Issues":[{"FromLinter":"errcheck","Text":"unchecked","Pos":{"Filename":"main.go","Line":1,"Column":1},"SourceLines":["x()"],"Severity":""}]})re";
  fake_golangci(dir.path(), fmt::format("echo '{}'", issues));

  const rtk::Output out = rtk_with(dir.path(), {"golangci-lint", "run"});
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_TRUE(rtk::str::contains(stdout_text, "errcheck"))
      << "expected a summary; " << context(out);
  EXPECT_TRUE(rtk::str::ends_with(stdout_text, '\n'))
      << "summary must be terminated; " << context(out);
  EXPECT_FALSE(rtk::str::ends_with(stdout_text, "\n\n"))
      << "one terminator, not two; " << context(out);
}

/// ruff's `[]` is the empty form of the JSON rtk asked ruff for, so the clean-run summary
/// replaces it even though it is longer, and is printed with its one terminator. ruff runs
/// without a tee label: this is the plain print path, not the recovery-hint one.
TEST(stderr_only_failure_test, injected_clean_output_prints_the_summary_once_terminated) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  fake_tool(dir.path(), "ruff", "echo '[]'");

  const rtk::Output out = rtk_with(dir.path(), {"ruff", "check"});

  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stdout_), std::string("Ruff: No issues found\n"))
      << context(out);
}

/// The same plain print path when the guard falls back: `ruff format`'s own report is
/// shorter than its summary, and it is printed as ruff wrote it, not one newline longer.
TEST(stderr_only_failure_test, plain_path_fallback_emits_exactly_the_command_bytes) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  fake_tool(dir.path(), "ruff", "echo '1 file left unchanged'");

  const rtk::Output out = rtk_with(dir.path(), {"ruff", "format"});

  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stdout_), std::string("1 file left unchanged\n"))
      << context(out);
}

}  // namespace
