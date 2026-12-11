// Port of tests/cargo_toolchain_test.rs.
//
// The Rust file has three top-level tests, one `#[cfg(target_os = "linux")]`
// test, one `#[cfg(unix)]` module with eight tests. Nothing here is Windows-only,
// so nothing is dropped: one TEST(cargo_toolchain, <rust_fn_name>) per top-level
// `#[test]`, and one TEST(cargo_toolchain_execution, <rust_fn_name>) per `#[test]`
// of the `execution` module, both in the Rust file's order.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <toml++/toml.hpp>

#include <cstdint>
#include <cstdlib>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/db.hpp"
#include "support/integration.hpp"

namespace {

// `env!("CARGO_BIN_EXE_rtk")` is the built binary; a restricted C++ build has
// none, so every test here skips instead, as `rtk_binary_is_built` decides.
#define RTK_REQUIRE_BINARY()                \
  if (!rtk::test::rtk_binary_is_built()) {  \
    GTEST_SKIP() << "rtk binary not built"; \
  }

// `std::env::var("PATH")` as the Rust file reads it: the environment of the
// shell this test runs under. Read with `std::getenv` rather than
// `core::user_env::var`, because under RTK_TEST that accessor answers only what
// `with_vars`/`with_path` installed on the calling thread, whereas here the
// developer's own PATH is the premise — a stub cargo is put in front of it.
std::string parent_path() {
  const char* path = std::getenv("PATH");
  return path == nullptr ? std::string() : std::string(path);
}

// `std::env::join_paths(once(dir).chain(split_paths(PATH)))`; on Unix that is
// the entries joined with ':'.
std::string prepend_to_path(const rtk::Path& dir) {
  const std::string path = parent_path();
  std::vector<std::string> entries = {dir.as_str()};
  for (std::string_view part : rtk::str::split(path, ':')) entries.emplace_back(part);
  return rtk::str::join(entries, ":");
}

// `format!("{args:?}")` for the failure messages.
std::string debug_args(const std::vector<std::string>& args) {
  std::string out = "[";
  for (size_t i = 0; i < args.size(); i++) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(args[i]);
  }
  out += "]";
  return out;
}

// The Rust `{output:?}` in the failure messages: the status, then the two
// streams decoded, which is what a reader needs to see what went wrong.
std::string describe(const rtk::Output& output) {
  return fmt::format("status={} stdout={} stderr={}", output.status.to_string(),
                     rtk::str::debug(rtk::str::from_utf8_lossy(output.stdout_)),
                     rtk::str::debug(rtk::str::from_utf8_lossy(output.stderr_)));
}

// `assert_rewrite(command, expected)`: run `rtk rewrite <command>`, then check
// either the expected rewrite with an exit code of 0 or 3, or a `None` that
// exits 1 with nothing on stdout.
void assert_rewrite(std::string_view command, std::optional<std::string_view> expected) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.args({"rewrite", std::string(command)});
  const rtk::Output output = std::move(cmd).output().unwrap();
  if (expected) {
    const std::optional<int> code = output.status.code();
    EXPECT_TRUE(code == std::optional<int>(0) || code == std::optional<int>(3))
        << fmt::format("{}: {}", command, describe(output));
    EXPECT_EQ(rtk::str::trim_end_matches(rtk::str::from_utf8_lossy(output.stdout_), '\n'),
              std::string(*expected))
        << command;
  } else {
    EXPECT_EQ(output.status.code(), std::optional<int>(1))
        << fmt::format("{}: {}", command, describe(output));
    EXPECT_TRUE(output.stdout_.empty()) << fmt::format("{}: {}", command, describe(output));
  }
}

}  // namespace

TEST(cargo_toolchain, toolchain_rewrites_preserve_the_original_command) {
  RTK_REQUIRE_BINARY();
  for (const char* toolchain : {"+stable", "+nightly", "+1.75.0", "+nightly-2026-08-01"}) {
    for (const char* command : {"build", "check", "clippy", "test", "install", "fmt"}) {
      const std::string original = fmt::format("cargo {} {} -p demo", toolchain, command);
      assert_rewrite(original, fmt::format("rtk {}", original));
    }
  }
  for (const char* original : {
           "cargo --locked check",
           "cargo --offline test",
           "cargo --frozen build",
           "cargo --color never check",
           "cargo --color=never check",
           "cargo --config check build",
           "cargo --config=check build",
           "cargo -C check build",
           "cargo -C=check build",
           "cargo -Ccheck build",
           "cargo -Z check build",
           "cargo -Z=check build",
           "cargo -Zcheck build",
           "cargo -q check",
           "cargo -vv build",
           "cargo --verbose --quiet check",
           "cargo +nightly -vvZunstable-options -C 'some path' check",
           "cargo +nightly -Zscript check",
           "cargo +nightly -Z script check",
           R"(cargo  +stable  --config 'build.rustflags=["--cfg", "demo"]' check -p "some package")",
           "cargo\t+stable\tcheck",
       }) {
    assert_rewrite(original, fmt::format("rtk {}", original));
  }
  assert_rewrite("RUSTUP_TOOLCHAIN=nightly cargo --locked check",
                 "RUSTUP_TOOLCHAIN=nightly rtk cargo --locked check");
}

TEST(cargo_toolchain, ambiguous_prefixes_and_unsupported_commands_are_not_rewritten) {
  RTK_REQUIRE_BINARY();
  for (const char* original : {
           "cargo",
           "cargo +stable",
           "cargo --config",
           "cargo --config check metadata",
           "cargo --config=check metadata",
           "cargo --color check metadata",
           "cargo --color=check metadata",
           "cargo -C check metadata",
           "cargo -C=check metadata",
           "cargo -Ccheck metadata",
           "cargo -Z check metadata",
           "cargo -Z=check metadata",
           "cargo -Zcheck metadata",
           "cargo --locked +stable check",
           "cargo +stable +nightly check",
           "cargo --unknown check",
           "cargo -vx check",
           "cargo --version check",
           "cargo -V check",
           "cargo --list check",
           "cargo --explain E0425 check",
           "cargo --explain=E0425 check",
           "cargo --help check",
           "cargo -h check",
           "cargo -Zhelp check",
           "cargo -- check",
           "cargo +stable -- check",
           "cargo --config -- check",
           "cargo --config --help check",
           "cargo --color -- check",
           "cargo -C -- check",
           "cargo -Z -- check",
           "cargo +nightly -Zscript file.rs check",
           "cargo +stable metadata",
           "cargo +stable checker",
           "cargo b",
           "cargo c",
           "cargo t",
           "cargo +stable t",
           "cargo --locked c",
           "cargo nextest run",
           "cargo nextest list",
           "cargo nextest show-config test-groups",
           "cargo +stable nextest list",
       }) {
    assert_rewrite(original, std::nullopt);
  }
}

TEST(cargo_toolchain, non_shell_whitespace_does_not_identify_a_cargo_command) {
  RTK_REQUIRE_BINARY();
  for (char32_t gap : {U'\u{a0}', U'\u{2003}', U'\u{202f}', U'\r', U'\u{b}', U'\u{c}'}) {
    assert_rewrite(fmt::format("cargo{}check", rtk::str::from_char(gap)), std::nullopt);
  }
}

// `#[cfg(target_os = "linux")]` in Rust: `#ifdef __linux__`, the other half of
// PORTING.md's "`#[cfg(target_os = "macos")]` becomes `#ifdef __APPLE__`", so
// the test is absent on macOS exactly as it is in the Rust tree.
#ifdef __linux__
TEST(cargo_toolchain, configured_cargo_exclusions_cover_prefixes_and_keep_argument_patterns) {
  RTK_REQUIRE_BINARY();
  rtk::core::test_isolation::TempDir config = rtk::test::tempdir();
  const rtk::Path rtk_config = config.path().join(rtk::Path("rtk"));
  rtk::fs::create_dir_all(rtk_config).unwrap();
  struct Case {
    const char* pattern;
    const char* command;
    bool excluded;
  };
  for (const Case& c : {
           Case{"cargo test", "cargo +stable test", true},
           Case{"cargo test", "cargo --locked test", true},
           Case{"cargo test", "cargo --config test check", false},
           Case{"^cargo test$", "cargo +stable test", true},
           Case{"^cargo test$", "cargo +stable test --lib", false},
           Case{"^cargo test --package 'some package'$", "cargo --locked test --package 'some package'",
                true},
           Case{"^cargo test --package 'some package'$",
                R"(cargo --locked test --package "some package")", false},
       }) {
    // `format!("[hooks]\nexclude_commands = [{}]\n", toml::Value::String(pattern))`
    std::ostringstream rendered;
    rendered << toml::value<std::string>(c.pattern);
    rtk::fs::write(rtk_config.join(rtk::Path("config.toml")),
                   fmt::format("[hooks]\nexclude_commands = [{}]\n", rendered.str()))
        .unwrap();
    rtk::Command cmd = rtk::test::rtk_command();
    cmd.args({"rewrite", c.command}).env("XDG_CONFIG_HOME", config.path().as_str());
    const rtk::Output output = std::move(cmd).output().unwrap();
    if (c.excluded) {
      EXPECT_EQ(output.status.code(), std::optional<int>(1))
          << fmt::format("{}: {}: {}", c.pattern, c.command, describe(output));
      EXPECT_TRUE(output.stdout_.empty())
          << fmt::format("{}: {}: {}", c.pattern, c.command, describe(output));
    } else {
      const std::optional<int> code = output.status.code();
      EXPECT_TRUE(code == std::optional<int>(0) || code == std::optional<int>(3))
          << describe(output);
      EXPECT_EQ(rtk::str::from_utf8_lossy(output.stdout_), fmt::format("rtk {}", c.command))
          << fmt::format("{}: {}", c.pattern, c.command);
    }
  }
}
#endif  // __linux__

// ---------------------------------------------------------------------------
// mod execution (`#[cfg(unix)]`)
// ---------------------------------------------------------------------------

namespace {

const char* const HUMAN =
    "   Compiling dependency v0.1.0\n"
    "   Compiling demo v0.1.0\n"
    "error[E0308]: mismatched types\n"
    " --> src/lib.rs:1:1\n"
    "  |\n"
    "1 | let value: i32 = \"wrong\";\n"
    "  |                  ^^^^^^^ expected i32\n\n"
    "error: could not compile demo due to 1 previous error\n";
const char* const NATIVE_STDOUT =
    "Native Cargo output: preserve every line of this information request or unsupported "
    "command.\nThis output is neither a compiler diagnostic nor a test result.\n";
const char* const NATIVE_STDERR =
    "Native Cargo diagnostic: preserve this separate stream and the original exit status.\n";
const char* const JSON =
    "{\"reason\":\"compiler-artifact\",\"package_id\":\"dependency 0.1.0\",\"filenames\":[\"target/"
    "dependency.rlib\"]}\n"
    "{\"reason\":\"compiler-message\",\"message\":{\"level\":\"error\",\"code\":{\"code\":\"E0308\"},"
    "\"rendered\":\"error[E0308]: JSON diagnostic marker\\n --> src/lib.rs:1:1\\n\"}}\n"
    "{\"reason\":\"build-finished\",\"success\":false}\n";

// The stub cargo script the Rust test installs, verbatim.
const char* const CARGO_STUB_SCRIPT = R"(#!/bin/sh
: > "$CARGO_ARGV_FILE"
if [ "$#" -gt 0 ]; then
    printf '%s\0' "$@" > "$CARGO_ARGV_FILE"
fi
cat "$CARGO_STDOUT_FILE"
cat "$CARGO_STDERR_FILE" >&2
exit "$CARGO_EXIT_CODE"
)";

// `struct CargoStub`: a tempdir holding a `cargo` on PATH that records its
// argv, replays files the test writes, and exits with the number it is given.
class CargoStub {
 public:
  CargoStub() : dir_(rtk::test::tempdir()) {
    const rtk::Path executable = dir_.path().join(rtk::Path("cargo"));
    rtk::fs::write(executable, CARGO_STUB_SCRIPT).unwrap();
    rtk::fs::set_permissions(executable, 0755).unwrap();
  }

  const rtk::core::test_isolation::TempDir& dir() const { return dir_; }

  // `run(args, stdout, stderr, exit, verbose)`: set the stub's inputs, run
  // `rtk [-v] cargo <args>`, and check the exit status and the exact byte
  // stream the stub captured.
  rtk::Output run(const std::vector<std::string>& args, std::string_view stdout_text,
                  std::string_view stderr_text, int32_t exit, bool verbose) const {
    const rtk::Path stdout_file = dir_.path().join(rtk::Path("stdout"));
    const rtk::Path stderr_file = dir_.path().join(rtk::Path("stderr"));
    const rtk::Path argv_file = dir_.path().join(rtk::Path("argv"));
    rtk::fs::write(stdout_file, stdout_text).unwrap();
    rtk::fs::write(stderr_file, stderr_text).unwrap();
    const std::string path = prepend_to_path(dir_.path());

    rtk::Command cmd = rtk::test::rtk_command();
    if (verbose) cmd.arg("-v");
    cmd.arg("cargo");
    for (const std::string& a : args) cmd.arg(a);
    cmd.env("PATH", path)
        .env("CARGO_ARGV_FILE", argv_file.as_str())
        .env("CARGO_STDOUT_FILE", stdout_file.as_str())
        .env("CARGO_STDERR_FILE", stderr_file.as_str())
        .env("CARGO_EXIT_CODE", std::to_string(exit))
        .env("RTK_DB_PATH", dir_.path().join(rtk::Path("tracking.db")).as_str());
    const rtk::Output output = std::move(cmd).output().unwrap();
    EXPECT_EQ(output.status.code(), std::optional<int>(exit)) << describe(output);

    // Each argument, NUL-terminated, in order.
    std::string expected;
    for (const std::string& a : args) {
      expected += a;
      expected.push_back('\0');
    }
    EXPECT_EQ(rtk::fs::read(argv_file).unwrap(), expected) << describe(output);
    return output;
  }

  // `assert_native(args)`: the run RTK must not touch — the stub's own bytes
  // and status reach the caller unchanged.
  void assert_native(const std::vector<std::string>& args) const {
    const rtk::Output output = run(args, NATIVE_STDOUT, NATIVE_STDERR, 37, false);
    EXPECT_EQ(output.stdout_, std::string(NATIVE_STDOUT)) << debug_args(args);
    EXPECT_EQ(output.stderr_, std::string(NATIVE_STDERR)) << debug_args(args);
  }

 private:
  rtk::core::test_isolation::TempDir dir_;
};

// `combined(output)`: stdout followed by stderr.
std::string combined(const rtk::Output& output) {
  return fmt::format("{}{}", rtk::str::from_utf8_lossy(output.stdout_),
                     rtk::str::from_utf8_lossy(output.stderr_));
}

// `prefix.iter().copied().chain(suffix).collect()`: one argument vector.
std::vector<std::string> argv_with(const std::vector<std::string>& prefix,
                                   const std::vector<std::string>& suffix) {
  std::vector<std::string> out = prefix;
  out.insert(out.end(), suffix.begin(), suffix.end());
  return out;
}

}  // namespace

TEST(cargo_toolchain_execution, prefixes_select_the_existing_filters_and_preserve_child_argv) {
  RTK_REQUIRE_BINARY();
  const CargoStub cargo;
  for (const std::vector<std::string>& prefix : {
           std::vector<std::string>{},
           {"+stable"},
           {"+nightly-2026-08-01"},
           {"--locked"},
           {"--offline"},
           {"--frozen"},
           {"--quiet"},
           {"--verbose"},
           {"-q"},
           {"-vv"},
           {"--color", "never"},
           {"--color=never"},
           {"--config", "check"},
           {"--config=check"},
           {"-C", "check"},
           {"-Ccheck"},
           {"-C=check"},
           {"-Z", "check"},
           {"-Zcheck"},
           {"-Z=check"},
           {"+nightly", "-vvZunstable-options", "-C", "some path"},
           {"+nightly", "-Zscript"},
       }) {
    for (const char* command : {"build", "check", "clippy", "test", "install"}) {
      const std::vector<std::string> args =
          argv_with(prefix, {command, "-p", "demo", "--", "", "--nocapture"});
      const rtk::Output output = cargo.run(args, "", HUMAN, 101, false);
      const std::string text = combined(output);
      EXPECT_TRUE(rtk::str::contains(text, fmt::format("cargo {}:", command)))
          << debug_args(args) << ": " << text;
      EXPECT_TRUE(rtk::str::contains(text, "error[E0308]")) << debug_args(args) << ": " << text;
      EXPECT_FALSE(rtk::str::contains(text, "Compiling")) << debug_args(args) << ": " << text;
    }
  }
}

TEST(cargo_toolchain_execution, unknown_or_action_prefixes_and_aliases_pass_through_unchanged) {
  RTK_REQUIRE_BINARY();
  const CargoStub cargo;
  for (const std::vector<std::string>& args : {
           std::vector<std::string>{},
           {"+stable"},
           {"--locked", "+stable", "check"},
           {"+stable", "+nightly", "check"},
           {"--config", "check", "metadata"},
           {"--config=check", "metadata"},
           {"--color", "check", "metadata"},
           {"--color=check", "metadata"},
           {"-C", "check", "metadata"},
           {"-Ccheck", "metadata"},
           {"-C=check", "metadata"},
           {"-Z", "check", "metadata"},
           {"-Zcheck", "metadata"},
           {"-Z=check", "metadata"},
           {"--config"},
           {"--unknown", "check"},
           {"--unknown=value", "check"},
           {"-vx", "check"},
           {"--version", "check"},
           {"-V", "check"},
           {"--list", "check"},
           {"--explain", "E0425", "check"},
           {"--explain=E0425", "check"},
           {"--help", "check"},
           {"-h", "check"},
           {"-Zhelp", "check"},
           {"-Z=help", "check"},
           {"--", "check"},
           {"--", "--", "check"},
           {"+stable", "--", "check"},
           {"--locked", "--", "check"},
           {"--config", "--", "check"},
           {"--config", "--help", "check"},
           {"--color", "--", "check"},
           {"-C", "--", "check"},
           {"-Z", "--", "check"},
           {"+nightly", "-Zscript", "file.rs", "check"},
           {"metadata"},
           {"fmt", "--check"},
           {"b"},
           {"c"},
           {"t"},
           {"+stable", "t"},
       }) {
    cargo.assert_native(args);
  }
}

TEST(cargo_toolchain_execution, attached_short_values_do_not_disable_filtering_but_help_still_does) {
  RTK_REQUIRE_BINARY();
  const CargoStub cargo;
  for (const char* command : {"build", "test"}) {
    for (const std::vector<std::string>& prefix :
         {std::vector<std::string>{}, {"+stable", "--locked"}}) {
      for (const char* option : {"-pshell", "-Fwith_help"}) {
        const std::vector<std::string> args = argv_with(prefix, {command, option});
        const rtk::Output output = cargo.run(args, "", HUMAN, 101, false);
        const std::string text = combined(output);
        EXPECT_TRUE(rtk::str::contains(text, fmt::format("cargo {}:", command)))
            << debug_args(args) << ": " << text;
        EXPECT_FALSE(rtk::str::contains(text, "Compiling")) << debug_args(args) << ": " << text;
      }
      for (const char* option : {"-h", "--help"}) {
        const std::vector<std::string> args = argv_with(prefix, {command, option});
        cargo.assert_native(args);
      }
    }
  }
  cargo.assert_native({"+stable", "test", "--", "--help"});
}

TEST(cargo_toolchain_execution, json_arguments_select_json_filters_for_build_check_and_clippy) {
  RTK_REQUIRE_BINARY();
  const CargoStub cargo;
  for (const char* command : {"build", "check", "clippy"}) {
    for (const std::vector<std::string>& prefix :
         {std::vector<std::string>{}, {"+stable", "--config", "check"}}) {
      for (const std::vector<std::string>& format :
           {std::vector<std::string>{"--message-format=json"},
            std::vector<std::string>{"--message-format", "json"}}) {
        const std::vector<std::string> args = argv_with(prefix, argv_with({command}, format));
        const rtk::Output output = cargo.run(args, JSON, "   Compiling demo v0.1.0\n", 101, false);
        const std::string text = combined(output);
        EXPECT_TRUE(rtk::str::contains(text, fmt::format("cargo {}:", command)))
            << debug_args(args) << ": " << text;
        EXPECT_TRUE(rtk::str::contains(text, "JSON diagnostic marker"))
            << debug_args(args) << ": " << text;
        EXPECT_FALSE(rtk::str::contains(text, "compiler-artifact"))
            << debug_args(args) << ": " << text;
        EXPECT_FALSE(rtk::str::contains(text, "\"reason\"")) << debug_args(args) << ": " << text;
      }
    }
  }
}

TEST(cargo_toolchain_execution, install_version_remains_a_value_with_a_prefix) {
  RTK_REQUIRE_BINARY();
  const CargoStub cargo;
  for (const std::vector<std::string>& prefix :
       {std::vector<std::string>{}, {"+stable", "--locked"}}) {
    for (const std::vector<std::string>& version :
         {std::vector<std::string>{"--version", "1.2.3"},
          std::vector<std::string>{"--version=1.2.3"}}) {
      const std::vector<std::string> args =
          argv_with(prefix, argv_with({"install", "demo"}, version));
      const rtk::Output output = cargo.run(args, "", HUMAN, 101, false);
      const std::string text = combined(output);
      EXPECT_TRUE(rtk::str::contains(text, "cargo install:")) << debug_args(args) << ": " << text;
      EXPECT_FALSE(rtk::str::contains(text, "Compiling")) << debug_args(args) << ": " << text;
    }
  }
}

TEST(cargo_toolchain_execution, direct_nextest_run_keeps_its_existing_filter_and_prefix) {
  RTK_REQUIRE_BINARY();
  const CargoStub cargo;
  const rtk::Output output =
      cargo.run({"+stable", "--locked", "nextest", "run"}, "",
                "    Starting 50 tests across 2 binaries\n"
                "        PASS [   0.010s] (1/50) demo::test_one\n"
                "        PASS [   0.010s] (50/50) demo::test_last\n"
                "     Summary [   0.500s] 50 tests run: 50 passed\n",
                0, false);
  EXPECT_TRUE(rtk::str::contains(combined(output), "cargo nextest: 50 passed"));
}

TEST(cargo_toolchain_execution, execution_keeps_non_utf8_arguments) {
  RTK_REQUIRE_BINARY();
  const CargoStub cargo;
  // `OsString::from_vec(vec![0xff])` and `[0xfe]`: raw non-UTF-8 bytes, which
  // std::string carries unchanged.
  const std::vector<std::string> args = {"+stable", "--config", "\xff", "check", "--manifest-path",
                                         "\xfe"};
  const rtk::Output output = cargo.run(args, "", HUMAN, 101, false);
  EXPECT_TRUE(rtk::str::contains(combined(output), "cargo check:"));
}

TEST(cargo_toolchain_execution, tracking_and_verbose_output_include_the_complete_original_arguments) {
  RTK_REQUIRE_BINARY();
  const CargoStub cargo;
  const std::vector<std::string> args = {"+nightly",
                                         "-Zunstable-options",
                                         "-C",
                                         "some path",
                                         "--config",
                                         "build.jobs=2",
                                         "check",
                                         "--manifest-path",
                                         "some workspace/Cargo.toml",
                                         "--",
                                         "",
                                         "--nocapture"};
  const rtk::Output output = cargo.run(args, "", HUMAN, 101, true);
  const std::string expected =
      "cargo +nightly -Zunstable-options -C 'some path' --config build.jobs=2 check "
      "--manifest-path 'some workspace/Cargo.toml' -- '' --nocapture";
  EXPECT_TRUE(rtk::str::contains(rtk::str::from_utf8_lossy(output.stderr_),
                                 fmt::format("Running: {}", expected)));
  rtk::core::db::Connection conn =
      rtk::core::db::Connection::open(cargo.dir().path().join(rtk::Path("tracking.db"))).unwrap();
  using Pair = std::tuple<std::string, std::string>;
  const Pair row = conn
                       .query_row("SELECT original_cmd, rtk_cmd FROM commands", rtk::core::db::Params{},
                                  [](const rtk::core::db::Row& r) -> rtk::Result<Pair> {
                                    return Pair(RTK_TRY(r.get<std::string>(0)),
                                                RTK_TRY(r.get<std::string>(1)));
                                  })
                       .unwrap();
  EXPECT_EQ(std::get<0>(row), expected);
  EXPECT_EQ(std::get<1>(row), fmt::format("rtk {}", expected));
}