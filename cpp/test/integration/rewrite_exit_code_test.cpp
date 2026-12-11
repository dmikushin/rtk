// Port of tests/rewrite_exit_code_test.rs.
//
// Exit-code faithfulness across hook rewrites (#3492, #2974, #2735).
//
// Agents gate on exit status (`&&` chains, "did the tests pass?"), and hooks
// silently replace the command with whatever `rtk rewrite` returns. So the
// rewritten command must exit with exactly the code the raw command would
// have — compressing the output may never change the status.
//
// One TEST(rewrite_exit_code, <rust_test_name>) per `#[test]`. The Rust file is
// `#![cfg(unix)]`, which PORTING.md keeps unconditionally; it has no
// `#[cfg(windows)]` test, so nothing is dropped. Both tests spawn the built
// `rtk` (and `git`, `sh`), so a build without the binary skips
// (rtk::test::rtk_binary_is_built()).

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <cstdlib>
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

namespace {

/// `tempfile::TempDir`: the scratch directory the helpers hand out, dropped
/// at the end of a test. Aliased as `cpp/test/integration/diff_byte_accuracy_test.cpp` does.
using rtk::core::test_isolation::TempDir;

/// `std::env::var_os("PATH").unwrap_or_default()`: the developer's `PATH`,
/// which the sandbox puts the freshly built `rtk` first on. Read directly, as
/// the Rust test does: a test build's `user_env` answers only what the thread
/// set, and this is the value the child would have inherited.
std::string path_var() {
  const char* path = std::getenv("PATH");
  return path != nullptr ? std::string(path) : std::string();
}

struct Sandbox {
  // `_dir` in Rust: kept alive for the test, never read.
  TempDir _dir;
  rtk::PathBuf root;

  rtk::PathBuf repo() const { return root; }

  /// Isolate rtk's config, tracking DB and tee output from the developer's machine,
  /// and put the freshly built `rtk` first on PATH so rewritten commands resolve it.
  rtk::Command command(std::string_view program) const {
    rtk::Command rtk = rtk::test::rtk_command();
    const rtk::PathBuf bin_dir =
        rtk::expect(rtk::Path(rtk.get_program()).parent(), "rtk binary has a parent directory");
    const std::string path = fmt::format("{}:{}", bin_dir.display(), path_var());
    rtk::Command cmd{std::string(program)};
    rtk::test::isolate_rtk(cmd);
    cmd.current_dir(repo().display()).env("PATH", path).env("LC_ALL", "C");
    return cmd;
  }

  std::optional<int> sh_exit(std::string_view script) const {
    const rtk::Output out = command("sh").args({"-c", script}).output().expect("sh");
    return out.status.code();
  }

  /// `rtk rewrite` prints the rewrite and exits 0 (allow) or 3 (ask); anything
  /// else means the hook would run the command unchanged.
  std::optional<std::string> rewrite(std::string_view script) const {
    rtk::Command cmd = rtk::test::rtk_command();
    const rtk::Output out = cmd.current_dir(repo().display())
                                .env("LC_ALL", "C")
                                .args({"rewrite", script})
                                .output()
                                .expect("rtk rewrite");
    const std::string trimmed = std::string(rtk::str::trim(rtk::str::from_utf8_lossy(out.stdout_)));
    const std::optional<int> code = out.status.code();
    if (code && *code == 0 && !trimmed.empty()) return trimmed;
    return std::nullopt;
  }
};

Sandbox new_sandbox() {
  TempDir dir = rtk::test::temp_git_repo();
  const rtk::PathBuf root = dir.path();
  rtk::fs::write(root.join(rtk::Path("a.txt")), "alpha\nbeta\n").expect("write");
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{{"add", "a.txt"}, {"commit", "-q", "-m", "add fixture"}}) {
    rtk::Command git{"git"};
    rtk::test::isolate_git(git);
    const rtk::ExitStatus status =
        git.args(args).current_dir(root.display()).status().expect("git");
    const bool ok = status.success();
    EXPECT_TRUE(ok) << fmt::format("git {} failed", rtk::str::debug(rtk::str::join(args, ", ")));
  }
  // A tracked change, left unstaged: `git diff --exit-code` reports it and
  // `git diff --cached --exit-code` has nothing to report.
  rtk::fs::write(root.join(rtk::Path("a.txt")), "alpha\nbeta\ngamma\n").expect("modify");
  return Sandbox{std::move(dir), root};
}

/// Asked in the sandbox's own environment, where the Python cases run: a
/// version manager's shim can answer for the caller's home and not for it.
bool python3_available(const Sandbox& sb) {
  const rtk::Result<rtk::Output> out = sb.command("python3").arg("--version").output();
  if (out.is_err()) return false;
  return out.value().status.success();
}

/// Replaced by `cases` with the code a missing operand gets from whichever `ls`
/// is first on PATH: 2 from GNU, 1 from BSD and busybox.
constexpr int32_t LS_MISSING = -1;

/// Each case puts a recognized tool (the part rtk rewrites) alone, succeeding
/// or failing, or ahead of an `&&`, `||` or `;`, so both its own status and the
/// list's are checked. The number is the raw command's exit code; `LS_MISSING`
/// stands for the one a missing operand gets from the `ls` first on PATH.
const std::vector<std::pair<std::string_view, int32_t>> CASES = {
    {"git status", 0},
    {"git log -1 && sh -c 'exit 9'", 9},
    {"git log --no-such-flag", 128},
    {"git diff --exit-code", 1},
    {"git diff --exit-code HEAD && sh -c 'exit 7'", 1},
    {"git diff --cached --exit-code && sh -c 'exit 7'", 7},
    {"git show no-such-rev && sh -c 'exit 9'", 128},
    {"ls /nonexistent-rtk-path", LS_MISSING},
    {"ls /nonexistent-rtk-path && sh -c 'exit 13'", LS_MISSING},
    {"ls /nonexistent-rtk-path || sh -c 'exit 13'", 13},
    {"ls a.txt || sh -c 'exit 13'", 0},
    {"ls a.txt && sh -c 'exit 13'", 13},
    {"grep -r not-present-anywhere a.txt", 1},
    {"grep -r alpha a.txt && sh -c 'exit 14'", 14},
    {"wc -l /nonexistent-rtk-path", 1},
    {"cat /nonexistent-rtk-path", 1},
    {"cat a.txt && sh -c 'exit 11'", 11},
    {"head -n 1 a.txt && sh -c 'exit 15'", 15},
    {"find . -name a.txt -exec false {} +", 1},
    {"git status; sh -c 'exit 12'", 12},
};

const std::vector<std::pair<std::string_view, int32_t>> PYTHON_CASES = {
    // Bare `python3 -c` one-liners are intentional passthrough commands.
    // These compound cases exercise a rewritten git/ls segment while keeping
    // the Python step's exit status intact.
    {"git status && python3 -c 'import sys; sys.exit(8)'", 8},
    {"ls a.txt && python3 -c 'import sys; sys.exit(6)'", 6},
};

std::vector<std::pair<std::string_view, int32_t>> cases(const Sandbox& sb) {
  const std::optional<int> probe = sb.sh_exit("ls /nonexistent-rtk-path");
  if (!probe || (*probe != 1 && *probe != 2)) {
    rtk::panic(fmt::format("ls on a missing path exited {}, expected 1 or 2",
                           probe ? fmt::format("Some({})", *probe) : std::string("None")));
  }
  const int32_t ls_missing = static_cast<int32_t>(*probe);
  std::vector<std::pair<std::string_view, int32_t>> out;
  for (const auto& entry : CASES) out.push_back(entry);
  if (python3_available(sb)) {
    for (const auto& entry : PYTHON_CASES) out.push_back(entry);
  }
  for (auto& [case_, code] : out) {
    if (code == LS_MISSING) code = ls_missing;
  }
  return out;
}

/// `{:?}` of an `Option<i32>`.
std::string debug_opt(const std::optional<int>& code) {
  return code ? fmt::format("Some({})", *code) : std::string("None");
}

}  // namespace

TEST(rewrite_exit_code, rewritten_commands_keep_the_raw_exit_code) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const Sandbox sb = new_sandbox();
  std::vector<std::string> mismatches;
  for (const auto& [case_, expected] : cases(sb)) {
    const std::string case_text(case_);
    const std::optional<std::string> rewritten = sb.rewrite(case_);
    if (!rewritten) {
      rtk::panic(fmt::format("case must exercise the rewrite path: {}", case_text));
    }
    const std::optional<int> raw = sb.sh_exit(case_);
    ASSERT_EQ(raw, std::optional<int>(expected))
        << "raw fixture exit changed: " << case_text;
    const std::optional<int> via_rtk = sb.sh_exit(*rewritten);
    if (raw != via_rtk) {
      mismatches.push_back(fmt::format("  {} exited {}, but its rewrite {} exited {}",
                                       rtk::str::debug(case_text), debug_opt(raw),
                                       rtk::str::debug(*rewritten), debug_opt(via_rtk)));
    }
  }
  EXPECT_TRUE(mismatches.empty())
      << "rewrite changed the exit code:\n" << rtk::str::join(mismatches, "\n");
}

TEST(rewrite_exit_code, every_case_actually_goes_through_a_rewrite) {
  // The test above stops at the first case that is not rewritten; this one
  // reports rule drift under its own name. It only asks `rtk rewrite`, which
  // never runs a case, so it checks the Python rows without python3 too.
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const Sandbox sb = new_sandbox();
  std::vector<std::string_view> all;
  for (const auto& entry : CASES) all.push_back(entry.first);
  for (const auto& entry : PYTHON_CASES) all.push_back(entry.first);
  for (std::string_view case_ : all) {
    EXPECT_TRUE(sb.rewrite(case_).has_value())
        << "case must exercise the rewrite path: " << case_;
  }
}
