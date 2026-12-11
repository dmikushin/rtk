// Port of tests/fish_wrap_test.rs: end-to-end coverage for the
// `rtk run --shell fish -c '<script>'` form — `rtk rewrite` never produces it,
// its quoting round-trips under POSIX and fish host layers, and `rtk run`
// executes the wrapped script.
//
// The Rust file has no top-level `#[test]`: all three sit in `#[cfg(unix)] mod
// unix`, which PORTING.md keeps unconditionally, so they become
// TEST(fish_wrap, <rust_test_name>) in the Rust module's order. Every case
// spawns the built `rtk` (or a shell it resolves), so a restricted build skips.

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
#include "core/test_isolation.hpp"
#include "core/utils.hpp"
#include "support/integration.hpp"

namespace {

constexpr const char* kNoBinary = "rtk binary not built";

using rtk::core::test_isolation::TempDir;

/// The Rust module's `fn rtk() -> Command`; named `rtk_cmd` here because `rtk`
/// is the namespace everything in this file lives in.
rtk::Command rtk_cmd() { return rtk::test::rtk_command(); }

/// [`home_with`], with `hooks.wrap_fish_scripts` set to `enabled` — or the
/// config left absent entirely when it is `None`.
TempDir home_with_wrap(const std::vector<std::pair<std::string, std::string>>& files,
                       std::optional<bool> enabled) {
  TempDir home = rtk::test::tempdir();
  if (enabled) {
    // dirs::config_dir() resolves differently per platform; cover both.
    const std::vector<rtk::Path> dirs = {
        home.path().join(rtk::Path("Library/Application Support/rtk")),
        home.path().join(rtk::Path("rtk")),
    };
    for (const rtk::Path& dir : dirs) {
      rtk::fs::create_dir_all(dir).expect("create config dir");
      // `format!("[hooks]\nwrap_fish_scripts = {enabled}\n")`: Rust prints a
      // bool as `true`/`false`.
      rtk::fs::write(dir.join(rtk::Path("config.toml")),
                     fmt::format("[hooks]\nwrap_fish_scripts = {}\n", *enabled ? "true" : "false"))
          .expect("write config");
    }
  }
  for (const auto& [path, contents] : files) {
    const rtk::Path target = home.path().join(rtk::Path(path));
    rtk::fs::create_dir_all(rtk::expect(target.parent(), "rule file has a parent"))
        .expect("create rule dir");
    rtk::fs::write(target, contents).expect("write rule file");
  }
  return home;
}

/// An isolated home carrying the rule files the test names, each written at
/// `(relative path, contents)`.
///
/// The wrap is opt-in, so every home here turns it on: these tests are
/// about what the wrap does once a user asks for it.
/// `the_hook_does_not_wrap_unless_asked_to` covers the default.
TempDir home_with(const std::vector<std::pair<std::string, std::string>>& files) {
  return home_with_wrap(files, true);
}

bool wrapped(const rtk::Output& output) {
  return rtk::str::contains(rtk::str::from_utf8_lossy(output.stdout_), "rtk run --shell fish");
}

constexpr std::string_view FISH_CHAIN = "test -d src; and git status";

/// Mirror of `fish_script::escape_single_quoted` — tests/ cannot reach
/// crate internals, and duplicating one replace keeps this test honest
/// about what the emitted command actually contains.
std::string escape_single_quoted(std::string_view script) {
  return rtk::str::replace(script, "'", "'\\''");
}

}  // namespace

/// `rtk rewrite` never wraps: the delegates that shell out to it apply
/// exit 3 without prompting, and OpenClaw matches its own exec checks
/// against the returned string.
TEST(fish_wrap, rtk_rewrite_never_wraps) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir home = home_with({});
  const rtk::Output output = rtk_cmd()
                                 .args({"rewrite", std::string(FISH_CHAIN)})
                                 .current_dir(home.path().display())
                                 .env("HOME", home.path().display())
                                 .env("XDG_CONFIG_HOME", home.path().display())
                                 .output()
                                 .expect("run rtk rewrite");
  EXPECT_FALSE(wrapped(output)) << "rtk rewrite must never wrap: "
                                << rtk::str::from_utf8_lossy(output.stdout_);
}

TEST(fish_wrap, wrapped_quoting_round_trips_under_posix_and_fish_hosts) {
  // The `%s\n` carries a lone backslash inside single quotes: literal
  // under both POSIX and fish, so it must arrive byte-identical (unlike
  // `\\`/`\'`, which the wrapper vetoes upstream).
  const std::string script = "if test -d src\n  printf '%s\\n' 'a b'\nelse\n  echo missing\nend";
  const std::string probe = fmt::format("printf '%s' '{}'", escape_single_quoted(script));

  for (const char* shell : {"sh", "zsh", "fish"}) {
    // `let Ok(shell_path) = which::which(shell) else { continue }`:
    // `resolve_binary` is the tree's `which`, and its error is the not-found
    // case this skips.
    rtk::Result<rtk::PathBuf> shell_path = rtk::core::utils::resolve_binary(shell);
    if (shell_path.is_err()) continue;
    const std::string shell_str =
        rtk::expect(shell_path.value().to_str(), "shell path is UTF-8");
    // Through `native_command`: `fish -c` sources the user's
    // `config.fish`, and anything it prints would land on the stdout
    // compared here byte for byte.
    rtk::Command cmd = rtk::test::native_command(shell_str);
    rtk::Result<rtk::Output> ran = cmd.args({"-c", probe}).output();
    if (ran.is_err()) rtk::panic(fmt::format("run {}: {}", shell, ran.error().to_string()));
    const rtk::Output output = std::move(ran).value();
    EXPECT_TRUE(output.status.success()) << shell << " must parse the wrapping";
    EXPECT_EQ(rtk::str::from_utf8_lossy(output.stdout_), script)
        << "script must arrive byte-identical through a " << shell << " host layer";
  }
}

/// Both branches assert: with `fish` the wrapped script executes and
/// propagates its exit code, without it `rtk run --shell fish` reports
/// exit 127 rather than appear to have run. This is the one case that runs
/// a wrapped script instead of only emitting one, and CI installs `fish` on
/// Linux and macOS.
TEST(fish_wrap, wrapped_multiline_fish_script_executes_and_propagates_exit_code) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string script = "if test -d /\n  echo yes\nelse\n  echo no\nend";
  rtk::Result<rtk::PathBuf> fish = rtk::core::utils::resolve_binary("fish");
  if (fish.is_err()) {
    const rtk::Output output =
        rtk_cmd().args({"run", "--shell", "fish", "-c", script}).output().expect("run rtk run");
    EXPECT_EQ(output.status.code(), std::optional<int>(127))
        << "an unresolvable shell must report, not run";
    EXPECT_TRUE(output.stdout_.empty());
    return;
  }

  const std::string fish_str = rtk::expect(fish.value().to_str(), "fish path is UTF-8");
  const rtk::Output direct =
      rtk::test::native_command(fish_str).args({"-c", script}).output().expect("run fish directly");
  const rtk::Output wrapped_output =
      rtk_cmd().args({"run", "--shell", "fish", "-c", script}).output().expect("run rtk run");

  EXPECT_TRUE(wrapped_output.status.success());
  EXPECT_FALSE(direct.stdout_.empty()) << "the compared output must be real";
  EXPECT_EQ(wrapped_output.stdout_, direct.stdout_) << "output must match direct fish";

  const rtk::ExitStatus status =
      rtk_cmd().args({"run", "--shell", "fish", "-c", "exit 2"}).status().expect("run rtk run");
  EXPECT_EQ(status.code(), std::optional<int>(2)) << "child exit code must propagate";
}
