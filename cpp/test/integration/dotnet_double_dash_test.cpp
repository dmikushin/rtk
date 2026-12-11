// Port of tests/dotnet_double_dash_test.rs: regression tests for the missing
// `restore_double_dash` call in dotnet_cmd.rs (see run_dotnet_with_binlog/
// run_format). Without it, `inject_report_trx_into_args` cannot tell "the user
// passed no `--`" from "the user passed `--` but clap's trailing_var_arg
// stripped it". Since args then look like `["FullyQualifiedName=MyFilter"]`
// (no `--` at all), it appends a *fresh* `-- --report-trx` at the end instead of
// reusing the user's own `--` — landing the user's MTP-runtime filter expression
// BEFORE the separator (misread as a `dotnet test` CLI arg) instead of after it,
// and stranding `--report-trx` with nothing following it.
//
// Stubs `dotnet` on PATH with a script that records its argv, since the real
// dotnet SDK isn't available in this environment.
//
// Every function and every `#[test]` of the Rust file is `#[cfg(unix)]`, so
// nothing is dropped: one TEST(dotnet_double_dash, <rust_fn_name>) per `#[test]`,
// in the Rust file's order.
#include <gtest/gtest.h>

#include <fmt/format.h>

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
#include "support/fixture.hpp"
#include "support/integration.hpp"

namespace {

using rtk::Path;

// `shell_quote(value)`: wrap in single quotes, with each inner one spelled
// `'\''`.
std::string shell_quote(std::string_view value) {
  return "'" + rtk::str::replace(value, "'", "'\\''") + "'";
}

// `std::env::var("PATH").unwrap_or_default()`: the stub's directory goes in
// front of the developer's PATH, which is the one `isolate_rtk` hands the child
// too (`PATH` is one of the variables `kept` lets through).
//
// The process environment itself, not `core::user_env::var`: under RTK_TEST that
// accessor answers only what `with_vars`/`with_path` installed on this thread,
// which is what a *unit* test wants to be hermetic about, while this is an
// integration test whose premise is the PATH of the shell it runs under — the
// same one `std::env::var` reads in the Rust original.
std::string parent_path() {
  const char* path = std::getenv("PATH");
  return path == nullptr ? std::string() : std::string(path);
}

// `format!("{argv:?}")`: the elements quoted and comma-separated, as Rust's
// Debug of a `Vec<String>` prints them.
std::string debug_argv(const std::vector<std::string>& argv) {
  std::string out = "[";
  for (size_t i = 0; i < argv.size(); i++) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(argv[i]);
  }
  out += "]";
  return out;
}

// `install_dotnet_stub(dir, body)`: the stub script on `dir/dotnet`, and the
// PATH that puts it in front of the rest.
std::string install_dotnet_stub(const Path& dir, std::string_view body) {
  const Path stub_path = dir.join(Path("dotnet"));
  rtk::fs::write(stub_path, fmt::format("#!/bin/sh\n{}\n", body)).expect("write dotnet stub");
  // `let mut perms = metadata(..).expect(..).permissions();
  //  PermissionsExt::set_mode(&mut perms, 0o755);`
  rtk::fs::metadata(stub_path).expect("stat dotnet stub");
  rtk::fs::set_permissions(stub_path, 0755).expect("chmod dotnet stub");

  return fmt::format("{}:{}", dir.display(), parent_path());
}

// `pin_classic_runner(dir)`: keep these fixtures independent of any parent
// global.json or props file.
void pin_classic_runner(const Path& dir) {
  rtk::fs::write(dir.join(Path("global.json")), "{}").expect("write classic global.json");
  rtk::fs::write(dir.join(Path("Directory.Build.props")), "")
      .expect("write classic Directory.Build.props");
}

// `std::fs::read_to_string(&argv_file).lines().map(str::to_string).collect()`
std::vector<std::string> read_argv(const Path& argv_file) {
  const std::string text = rtk::fs::read_to_string(argv_file).expect("read captured argv");
  std::vector<std::string> out;
  for (std::string_view line : rtk::str::lines(text)) out.emplace_back(line);
  return out;
}

// `argv.iter().position(|a| a == ..)`: the first index holding `value`.
std::optional<size_t> position_of(const std::vector<std::string>& argv, std::string_view value) {
  for (size_t i = 0; i < argv.size(); i++) {
    if (argv[i] == value) return i;
  }
  return std::nullopt;
}

// `argv.get(i).map(String::as_str)`
std::optional<std::string_view> at(const std::vector<std::string>& argv, size_t i) {
  if (i >= argv.size()) return std::nullopt;
  return std::string_view(argv[i]);
}

}  // namespace

TEST(dotnet_double_dash, dotnet_test_reuses_users_double_dash_for_report_trx_injection) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const Path argv_file = dir.path().join(Path("argv.txt"));
  const Path stub_path = dir.path().join(Path("dotnet"));

  // --report-trx is only injected after `--` in VsTestBridge mode
  // (detect_test_runner_mode), which requires a project file with
  // UseMicrosoftTestingPlatformRunner/UseTestingPlatformRunner.
  ASSERT_TRUE(rtk::fs::write(dir.path().join(Path("MyProject.csproj")),
                             R"(<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <UseMicrosoftTestingPlatformRunner>true</UseMicrosoftTestingPlatformRunner>
  </PropertyGroup>
</Project>)")
                  .is_ok())
      << "write csproj";
  // The mode search walks up for `global.json` and stops at the first; one
  // here keeps a `global.json` above the temporary directory from deciding it.
  ASSERT_TRUE(rtk::fs::write(dir.path().join(Path("global.json")), "{}").is_ok())
      << "write global.json";

  ASSERT_TRUE(rtk::fs::write(stub_path,
                             fmt::format("#!/bin/sh\nprintf '%s\\n' \"$@\" > {}\nexit 0\n",
                                         shell_quote(argv_file.display())))
                  .is_ok())
      << "write stub";
  const rtk::Result<rtk::fs::Metadata> meta = rtk::fs::metadata(stub_path);
  ASSERT_TRUE(meta.is_ok()) << "stat stub";
  rtk::fs::set_permissions(stub_path, 0755).expect("chmod stub");

  const std::string path_with_stub = fmt::format("{}:{}", dir.path().display(), parent_path());

  rtk::Command command = rtk::test::rtk_command();
  command.env("PATH", path_with_stub)
      .current_dir(dir.path().as_str())
      .args({"dotnet", "test", "--", "FullyQualifiedName=MyFilter"});
  const rtk::Output out = command.output().expect("spawn rtk");
  ASSERT_TRUE(out.status.success()) << fmt::format(
      "rtk dotnet test failed: stdout={} stderr={}", rtk::str::from_utf8_lossy(out.stdout_),
      rtk::str::from_utf8_lossy(out.stderr_));

  const std::vector<std::string> argv = read_argv(argv_file);

  size_t dashdash_count = 0;
  for (const std::string& a : argv) {
    if (a == "--") dashdash_count++;
  }
  EXPECT_EQ(dashdash_count, 1u)
      << "the user's -- must be reused, not duplicated: " << debug_argv(argv);

  const std::optional<size_t> sep = position_of(argv, "--");
  ASSERT_TRUE(sep.has_value()) << "has --";
  EXPECT_EQ(at(argv, *sep + 1), std::optional<std::string_view>("--report-trx"))
      << "--report-trx should be injected right after the user's --: "
      << debug_argv(argv);

  const std::optional<size_t> filter_pos = position_of(argv, "FullyQualifiedName=MyFilter");
  ASSERT_TRUE(filter_pos.has_value()) << "filter expression present";
  EXPECT_GT(*filter_pos, *sep)
      << "the user's filter expression must stay AFTER --, not be pulled before it "
         "when clap's stripped -- gets a fresh one appended at the end: "
      << debug_argv(argv);
}

TEST(dotnet_double_dash, dotnet_test_discovery_keeps_classic_native_names_and_exit_status) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  pin_classic_runner(dir.path());
  const Path argv_file = dir.path().join(Path("argv.txt"));
  const std::string path_with_stub = install_dotnet_stub(
      dir.path(),
      fmt::format("printf '%s\\n' \"$@\" > {}\nprintf '%s\\n' 'The following Tests are "
                  "available:' '    RtkDotnetSmoke.UnitTest1.Test1' '    "
                  "RtkDotnetSmoke.UnitTest2.Test2'\nexit 0",
                  shell_quote(argv_file.display())));

  for (const char* discovery_arg : {"--list-tests", "-t", "--LIST-TESTS", "-T"}) {
    rtk::Command command = rtk::test::rtk_command();
    command.env("PATH", path_with_stub)
        .current_dir(dir.path().as_str())
        .args({"dotnet", "test", discovery_arg});
    const rtk::Output out = command.output().expect("spawn rtk");
    const std::string stdout = rtk::str::from_utf8_lossy(out.stdout_);

    EXPECT_EQ(out.status.code(), std::optional<int>(0))
        << "discovery must preserve native exit status for " << discovery_arg;
    EXPECT_TRUE(rtk::str::contains(stdout, "RtkDotnetSmoke.UnitTest1.Test1") &&
                rtk::str::contains(stdout, "RtkDotnetSmoke.UnitTest2.Test2"))
        << "discovery names must survive RTK output filtering for " << discovery_arg << ": "
        << stdout;

    const std::vector<std::string> argv = read_argv(argv_file);
    for (const char* injected : {"--logger", "--results-directory", "--report-trx"}) {
      EXPECT_TRUE(position_of(argv, injected) == std::nullopt)
          << "discovery must not receive report injection " << injected << ": "
          << debug_argv(argv);
    }
  }
}

TEST(dotnet_double_dash, dotnet_test_does_not_passthrough_non_discovery_switch_mutations) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  for (const char* switch_ : {"--t", "/t", "-list-tests", "--list-tests:true", "-t:true"}) {
    rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
    pin_classic_runner(dir.path());
    const Path argv_file = dir.path().join(Path("argv.txt"));
    const std::string path_with_stub = install_dotnet_stub(
        dir.path(), fmt::format("printf '%s\\n' \"$@\" > {}\nexit 0", shell_quote(argv_file.display())));

    rtk::Command command = rtk::test::rtk_command();
    command.env("PATH", path_with_stub)
        .current_dir(dir.path().as_str())
        .args({"dotnet", "test", switch_});
    const rtk::Output out = command.output().expect("spawn rtk");
    ASSERT_TRUE(out.status.success()) << fmt::format(
        "normal test switch should run through RTK: switch={} stdout={} stderr={}", switch_,
        rtk::str::from_utf8_lossy(out.stdout_), rtk::str::from_utf8_lossy(out.stderr_));

    const std::string argv = rtk::fs::read_to_string(argv_file).expect("read captured argv");
    bool has_logger = false;
    bool has_results_directory = false;
    for (std::string_view arg : rtk::str::lines(argv)) {
      if (arg == "--logger") has_logger = true;
      if (arg == "--results-directory") has_results_directory = true;
    }
    EXPECT_TRUE(has_logger)
        << "normal test switch must receive the classic TRX logger: switch=" << switch_
        << " argv=" << argv;
    EXPECT_TRUE(has_results_directory)
        << "normal test switch must receive the classic results directory: switch=" << switch_
        << " argv=" << argv;
  }
}

TEST(dotnet_double_dash, dotnet_build_target_switch_still_receives_binlog) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const Path argv_file = dir.path().join(Path("argv.txt"));
  const std::string path_with_stub = install_dotnet_stub(
      dir.path(), fmt::format("printf '%s\\n' \"$@\" > {}\nexit 0", shell_quote(argv_file.display())));

  rtk::Command command = rtk::test::rtk_command();
  command.env("PATH", path_with_stub)
      .current_dir(dir.path().as_str())
      .args({"dotnet", "build", "-t"});
  const rtk::Output out = command.output().expect("spawn rtk");
  ASSERT_TRUE(out.status.success());

  const std::string argv = rtk::fs::read_to_string(argv_file).expect("read captured argv");
  bool has_binlog = false;
  for (std::string_view arg : rtk::str::lines(argv)) {
    if (rtk::str::starts_with(arg, "-bl:")) has_binlog = true;
  }
  EXPECT_TRUE(has_binlog) << "dotnet build -t must stay on the build path and receive a binlog: "
                          << argv;
}

TEST(dotnet_double_dash, dotnet_test_discovery_keeps_native_mtp_names_and_exit_status) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  ASSERT_TRUE(rtk::fs::write(dir.path().join(Path("global.json")),
                             R"({"sdk":{"version":"10.0.100"},"test":{"runner":"Microsoft.Testing.Platform"}})")
                  .is_ok())
      << "write global.json";
  const std::string path_with_stub = install_dotnet_stub(
      dir.path(),
      fmt::format("printf '%s\\n' \"$@\" > {}\nprintf '%s\\n' 'RtkDotnetSmoke.MtpTest1.Test1' "
                  "'RtkDotnetSmoke.MtpTest2.Test2'\nexit 0",
                  shell_quote(dir.path().join(Path("argv.txt")).display())));

  rtk::Command command = rtk::test::rtk_command();
  command.env("PATH", path_with_stub)
      .current_dir(dir.path().as_str())
      .args({"dotnet", "test", "--list-tests"});
  const rtk::Output out = command.output().expect("spawn rtk");
  const std::string stdout = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_EQ(out.status.code(), std::optional<int>(0))
      << "MTP discovery must preserve native exit status";
  EXPECT_TRUE(rtk::str::contains(stdout, "RtkDotnetSmoke.MtpTest1.Test1") &&
              rtk::str::contains(stdout, "RtkDotnetSmoke.MtpTest2.Test2"))
      << "MTP discovery names must survive RTK output filtering: " << stdout;

  const std::vector<std::string> argv = read_argv(dir.path().join(Path("argv.txt")));
  for (const char* injected : {"--logger", "--results-directory", "--report-trx"}) {
    EXPECT_TRUE(position_of(argv, injected) == std::nullopt)
        << "MTP discovery must not receive report injection " << injected << ": "
        << debug_argv(argv);
  }
}

TEST(dotnet_double_dash, dotnet_test_discovery_preserves_native_error_and_exit_status) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const std::string path_with_stub =
      install_dotnet_stub(dir.path(), "printf '%s\\n' 'native discovery error' >&2\nexit 9");

  rtk::Command command = rtk::test::rtk_command();
  command.env("PATH", path_with_stub)
      .current_dir(dir.path().as_str())
      .args({"dotnet", "test", "--list-tests"});
  const rtk::Output out = command.output().expect("spawn rtk");
  const std::string stdout = rtk::str::from_utf8_lossy(out.stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);

  EXPECT_EQ(out.status.code(), std::optional<int>(9));
  EXPECT_TRUE(rtk::str::contains(stdout, "native discovery error") ||
              rtk::str::contains(stderr_, "native discovery error"))
      << "native discovery error must survive RTK output handling: stdout=" << stdout
      << " stderr=" << stderr_;
}

TEST(dotnet_double_dash, dotnet_test_normal_run_keeps_existing_failure_summary_control) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  pin_classic_runner(dir.path());
  const std::string fixture_text = rtk::test::fixture("tests/fixtures/dotnet/test_failed.txt");
  const std::string path_with_stub = install_dotnet_stub(
      dir.path(), fmt::format("printf '%s' {} >&2\nexit 1", shell_quote(fixture_text)));

  rtk::Command command = rtk::test::rtk_command();
  command.env("PATH", path_with_stub).current_dir(dir.path().as_str()).args({"dotnet", "test"});
  const rtk::Output out = command.output().expect("spawn rtk");
  const std::string stdout = rtk::str::from_utf8_lossy(out.stdout_);

  EXPECT_EQ(out.status.code(), std::optional<int>(1));
  EXPECT_TRUE(rtk::str::contains(stdout, "RtkDotnetSmoke.UnitTest1.Test1")) << stdout;
  EXPECT_TRUE(rtk::str::contains(stdout, "fail dotnet test:")) << stdout;
}

TEST(dotnet_double_dash, dotnet_test_explicit_results_directory_is_retained_control) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  pin_classic_runner(dir.path());
  const Path results_dir = dir.path().join(Path("user-results"));
  const std::string path_with_stub = install_dotnet_stub(
      dir.path(), fmt::format("mkdir -p {}\nprintf '%s\\n' user-report > {}/user-report.trx\nexit 0",
                              shell_quote(results_dir.display()),
                              shell_quote(results_dir.display())));

  rtk::Command command = rtk::test::rtk_command();
  command.env("PATH", path_with_stub)
      .current_dir(dir.path().as_str())
      .args({"dotnet", "test", "--results-directory", *results_dir.to_str()});
  const rtk::Output out = command.output().expect("spawn rtk");

  EXPECT_TRUE(out.status.success());
  EXPECT_TRUE(results_dir.join(Path("user-report.trx")).exists());
}

TEST(dotnet_double_dash, dotnet_test_relative_logger_report_keeps_native_default_artifact) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  pin_classic_runner(dir.path());
  const Path argv_file = dir.path().join(Path("argv.txt"));
  const std::string path_with_stub = install_dotnet_stub(
      dir.path(),
      fmt::format("printf '%s\\n' \"$@\" > {}\nresults_dir=\"$PWD/TestResults\"\nlogger=''\nprevious=''\n"
                  "for arg in \"$@\"; do\n  if [ \"$previous\" = '--results-directory' ]; then "
                  "results_dir=\"$arg\"; fi\n  if [ \"$previous\" = '--logger' ]; then logger=\"$arg\"; "
                  "fi\n  previous=\"$arg\"\ndone\ncase \"$logger\" in\n  'trx;LogFileName='*)\n    "
                  "report_name=\"${{logger#*LogFileName=}}\"\n    mkdir -p \"$results_dir\"\n    "
                  "printf '%s\\n' user-requested-report > \"$results_dir/$report_name\"\n    "
                  ";;\nesac\nexit 0",
                  shell_quote(argv_file.display())));

  rtk::Command command = rtk::test::rtk_command();
  command.env("PATH", path_with_stub)
      .current_dir(dir.path().as_str())
      .args({"dotnet", "test", "--logger", "trx;LogFileName=rtk-user-report.trx"});
  const rtk::Output out = command.output().expect("spawn rtk");
  ASSERT_TRUE(out.status.success());

  const std::vector<std::string> argv = read_argv(argv_file);
  const std::optional<size_t> logger_index = position_of(argv, "--logger");
  ASSERT_TRUE(logger_index.has_value()) << "user logger should be forwarded";
  EXPECT_EQ(at(argv, *logger_index + 1),
            std::optional<std::string_view>("trx;LogFileName=rtk-user-report.trx"));
  EXPECT_TRUE(position_of(argv, "--results-directory") == std::nullopt)
      << "a user logger without an explicit results directory must keep the native default: "
      << debug_argv(argv);
  const Path results_dir = dir.path().join(Path("TestResults"));
  EXPECT_TRUE(results_dir.join(Path("rtk-user-report.trx")).exists())
      << "user-requested logger output was deleted or redirected from the native default: "
      << results_dir.display();
}

TEST(dotnet_double_dash, dotnet_test_solution_root_reads_reported_trx_paths_and_retains_files) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  pin_classic_runner(dir.path());
  const Path first_trx = dir.path().join(Path("Tests/TestResults/Tests.trx"));
  const Path second_trx = dir.path().join(Path("Tests2/TestResults/Tests2.trx"));
  const Path fallback_trx = dir.path().join(Path("TestResults/fallback.trx"));
  const std::string first_contents = R"(<?xml version="1.0" encoding="utf-8"?>
<TestRun>
  <Times start="2026-10-20T12:00:00.0000000+00:00" finish="2026-10-20T12:00:00.1000000+00:00" />
  <ResultSummary><Counters total="1" executed="1" passed="0" failed="1" /></ResultSummary>
  <Results><UnitTestResult testName="Tests.UnitTest1.FailsOnDemand" outcome="Failed"><Output><ErrorInfo><Message>asked to fail one</Message><StackTrace>at Tests.UnitTest1.FailsOnDemand()</StackTrace></ErrorInfo></Output></UnitTestResult></Results>
</TestRun>)";
  const std::string second_contents = R"(<?xml version="1.0" encoding="utf-8"?>
<TestRun>
  <Times start="2026-10-20T12:00:00.0000000+00:00" finish="2026-10-20T12:00:00.1000000+00:00" />
  <ResultSummary><Counters total="1" executed="1" passed="0" failed="1" /></ResultSummary>
  <Results><UnitTestResult testName="Tests2.UnitTest1.FailsOnDemand" outcome="Failed"><Output><ErrorInfo><Message>asked to fail two</Message><StackTrace>at Tests2.UnitTest1.FailsOnDemand()</StackTrace></ErrorInfo></Output></UnitTestResult></Results>
</TestRun>)";
  const std::string fallback_contents = R"(<?xml version="1.0" encoding="utf-8"?><TestRun><ResultSummary><Counters total="1" executed="1" passed="0" failed="1" /></ResultSummary><Results><UnitTestResult testName="Fallback.Tests.ShouldNotWin" outcome="Failed"><Output><ErrorInfo><Message>fallback must not win</Message></ErrorInfo></Output></UnitTestResult></Results></TestRun>)";
  const std::string path_with_stub = install_dotnet_stub(
      dir.path(),
      fmt::format(
          // RTK skips a report whose mtime is older than the time it took before spawning
          // dotnet, and a file's mtime can trail that clock by a scheduler tick on Linux. A
          // real test run writes its reports long after; the stub waits to do the same.
          "sleep 0.1\nmkdir -p {} {} {}\nprintf '%s' {} > {}\nprintf '%s' {} > {}\nprintf '%s' {} > "
          "{}\nprintf '%s\\n' 'Failed!' 'Total tests: 2' 'Results File: {}' 'Results File: {}' "
          "'Results File: {}' 'Results File: {}'\nprintf '%s\\n' '[xUnit.net 00:00:00.01] "
          "Tests.UnitTest1.FailsOnDemand [FAIL]' 'asked to fail one' '[xUnit.net 00:00:00.01] "
          "Tests2.UnitTest1.FailsOnDemand [FAIL]' 'asked to fail two' >&2\nexit 1",
          shell_quote(*first_trx.parent()->to_str()), shell_quote(*second_trx.parent()->to_str()),
          shell_quote(*fallback_trx.parent()->to_str()), shell_quote(first_contents),
          shell_quote(first_trx.display()), shell_quote(second_contents),
          shell_quote(second_trx.display()), shell_quote(fallback_contents),
          shell_quote(fallback_trx.display()), shell_quote(first_trx.display()),
          shell_quote(first_trx.display()), shell_quote(second_trx.display()),
          shell_quote(second_trx.display())));

  rtk::Command command = rtk::test::rtk_command();
  command.env("PATH", path_with_stub)
      .current_dir(dir.path().as_str())
      .args({"dotnet", "test", "--logger", "trx", "-v", "q"});
  const rtk::Output out = command.output().expect("spawn rtk");
  const std::string stdout = rtk::str::from_utf8_lossy(out.stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  const std::string shown = fmt::format("{}\n{}", stdout, stderr_);

  EXPECT_EQ(out.status.code(), std::optional<int>(1)) << shown;
  EXPECT_TRUE(rtk::str::contains(shown, "Tests.UnitTest1.FailsOnDemand")) << shown;
  EXPECT_TRUE(rtk::str::contains(shown, "Tests2.UnitTest1.FailsOnDemand")) << shown;
  EXPECT_TRUE(rtk::str::contains(shown, "asked to fail one")) << shown;
  EXPECT_TRUE(rtk::str::contains(shown, "asked to fail two")) << shown;
  EXPECT_TRUE(rtk::str::contains(shown, "0 passed, 2 failed")) << shown;
  EXPECT_TRUE(rtk::str::contains(shown, "in 2 projects")) << shown;
  EXPECT_FALSE(rtk::str::contains(shown, "Fallback.Tests.ShouldNotWin")) << shown;
  EXPECT_TRUE(first_trx.exists()) << "native first TRX was removed";
  EXPECT_TRUE(second_trx.exists()) << "native second TRX was removed";
  EXPECT_TRUE(fallback_trx.exists()) << "fallback TRX was removed";
}

TEST(dotnet_double_dash, dotnet_test_owned_results_directory_is_cleaned_up_control) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  pin_classic_runner(dir.path());
  const Path argv_file = dir.path().join(Path("argv.txt"));
  const std::string path_with_stub = install_dotnet_stub(
      dir.path(),
      fmt::format("printf '%s\\n' \"$@\" > {}\nresults_dir=''\nprevious=''\nfor arg in \"$@\"; do\n  "
                  "if [ \"$previous\" = '--results-directory' ]; then results_dir=\"$arg\"; fi\n  "
                  "previous=\"$arg\"\ndone\nmkdir -p \"$results_dir\"\nprintf '%s\\n' owned-report > "
                  "\"$results_dir/owned.trx\"\nexit 0",
                  shell_quote(argv_file.display())));

  rtk::Command command = rtk::test::rtk_command();
  command.env("PATH", path_with_stub).current_dir(dir.path().as_str()).args({"dotnet", "test"});
  const rtk::Output out = command.output().expect("spawn rtk");
  ASSERT_TRUE(out.status.success());

  const std::vector<std::string> argv = read_argv(argv_file);
  const std::optional<size_t> results_index = position_of(argv, "--results-directory");
  ASSERT_TRUE(results_index.has_value())
      << "ordinary run should use RTK-owned results directory";
  ASSERT_LT(*results_index + 1, argv.size());
  const Path results_dir(argv[*results_index + 1]);
  EXPECT_FALSE(results_dir.exists()) << "RTK-owned report directory must be cleaned up: "
                                     << results_dir.display();
}
