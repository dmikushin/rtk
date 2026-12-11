// End-to-end proof of the never-worse guard (src/core/guard.rs).
//
// Ported from tests/guard_integration_test.rs. The Rust file reaches for
// `tempfile::tempdir()` directly in a few places; those are `rtk::test::tempdir()`
// here, the same kind of throwaway directory inside this test binary's scratch
// directory, which keeps a run's files out of the shared temp root.

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "support/integration.hpp"

namespace {

/// `let _ = ignored;`: an unused binding of a structured binding is still a
/// declared name, which `-Wunused-but-set-variable` reports, so the tests below
/// read the fields they ignore through this instead of `_`/`__` names.
template <typename T>
void ignore(T&&) {}

// The Rust helper has no `rtk_binary_is_built()` check of its own — the Rust
// build guarantees the binary through `env!("CARGO_BIN_EXE_rtk")`. A C++
// build restricted with RTK_ONLY has no binary at all, so every spawn test
// here skips instead of failing; the suite that runs this file builds it.
constexpr const char* kNoBinary = "rtk binary not built";

std::string rtk_stdin(const std::vector<std::string>& args, std::string_view input) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.env("LC_ALL", "C")
      .args(args)
      .stdin(rtk::Stdio::piped())
      .stdout(rtk::Stdio::piped())
      .stderr(rtk::Stdio::null());
  rtk::Child child = cmd.spawn().expect("spawn rtk");
  rtk::expect(child.take_stdin(), "stdin").write_all(input).expect("write stdin");
  rtk::Output out = std::move(child).wait_with_output().expect("wait rtk");
  return rtk::str::from_utf8_lossy(out.stdout_);
}

std::tuple<std::string, std::string, std::optional<int>> rtk_output_in_dir(
    const rtk::Path& dir, const std::vector<std::string>& args) {
  rtk::Output out = rtk::test::rtk_command()
                        .env("LC_ALL", "C")
                        .args(args)
                        .current_dir(dir.display())
                        .output()
                        .expect("spawn rtk");
  return {rtk::str::from_utf8_lossy(out.stdout_), rtk::str::from_utf8_lossy(out.stderr_),
          out.status.code()};
}

std::pair<std::string, std::optional<int>> rtk_in_dir(const rtk::Path& dir,
                                                      const std::vector<std::string>& args) {
  auto [stdout_, stderr_, code] = rtk_output_in_dir(dir, args);
  ignore(stderr_);
  return {std::move(stdout_), code};
}

bool rg_available() {
  // `Command::new("rg")`, not an isolated one: the question is whether this
  // machine has rg at all.
  rtk::Result<rtk::Output> out = rtk::Command("rg").arg("--version").output();
  return out.is_ok() && out.value().status.success();
}

// git in `dir`, isolated as the rtk children these tests compare it with are.
rtk::Command git(const rtk::Path& dir) {
  rtk::Command cmd("git");
  cmd.current_dir(dir.display());
  rtk::test::isolate_git(cmd);
  return cmd;
}

rtk::core::test_isolation::TempDir init_git_repo() {
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const std::vector<std::vector<std::string>> setup = {
      {"init", "-q", "-b", "main"},
      {"config", "user.email", "t@t.t"},
      {"config", "user.name", "t"},
      {"commit", "-q", "--allow-empty", "-m", "init"},
  };
  for (const std::vector<std::string>& args : setup) {
    rtk::Result<rtk::Output> out = git(dir.path()).args(args).output();
    const bool ok = out.is_ok() && out.value().status.success();
    // `assert!`, but this helper returns the directory, so it cannot ABORT the
    // test the way ASSERT_ would; a failed setup then fails the test it feeds.
    EXPECT_TRUE(ok) << "git setup failed: " << rtk::str::join(
        std::vector<std::string_view>(args.begin(), args.end()), " ");
  }
  return dir;
}

void git_in_dir(const rtk::Path& dir, const std::vector<std::string>& args) {
  rtk::Output out = git(dir).args(args).output().expect("spawn git");
  // `assert!` in Rust panics, so a failed step stops the test as ASSERT_ does.
  ASSERT_TRUE(out.status.success())
      << "git command failed: "
      << rtk::str::join(std::vector<std::string_view>(args.begin(), args.end()), " ")
      << "\nstdout: " << rtk::str::from_utf8_lossy(out.stdout_)
      << "\nstderr: " << rtk::str::from_utf8_lossy(out.stderr_);
}

std::string read_text_normalized(const rtk::Path& path) {
  return rtk::str::replace(rtk::fs::read_to_string(path).unwrap(), "\r\n", "\n");
}

}  // namespace

TEST(guard_integration, guard_shows_raw_when_filter_would_bloat_tiny_input) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string input = "{\"a\":1,\"b\":2,\"c\":3,\"d\":4}";
  const std::string out = rtk_stdin({"json", "-"}, input);

  EXPECT_EQ(rtk::str::trim(out), input)
      << "guard should emit the raw minified JSON, not a larger pretty-printed form";
  EXPECT_TRUE(rtk::str::trim(out).size() <= input.size())
      << fmt::format("never-worse violated: {} chars emitted for a {}-char raw input",
                     rtk::str::trim(out).size(), input.size());
}

TEST(guard_integration, guard_does_not_block_real_compression) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  std::string input = "{";
  for (int i = 0; i < 60; ++i) {
    input += fmt::format("\"key_{}\":\"value_{}\",", i, i);
  }
  input += "\"last\":1}";

  const std::string out = rtk_stdin({"json", "-"}, input);
  EXPECT_TRUE(out.size() < input.size())
      << fmt::format("filter should compress large input (guard must not over-trigger): {} vs {}",
                     out.size(), input.size());
}

TEST(guard_integration, grep_no_match_emits_empty_not_a_message) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  if (!rg_available()) return;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "hello world\n").expect("write");
  // Faithful grep needs -r to descend a directory; we no longer force recursion
  // by routing through rg (the engine-faithful contract).
  auto [out, code] = rtk_in_dir(dir.path(), {"grep", "-r", "zzz_no_match_xyz", "."});
  EXPECT_TRUE(rtk::str::trim(out).empty())
      << "no-match grep must emit empty, not a '0 matches' line: " << rtk::str::debug(out);
  EXPECT_EQ(code, std::optional<int>(1)) << "grep no-match must preserve exit 1";
}

TEST(guard_integration, find_no_results_emits_empty) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "x").expect("write");
  auto [out, code] = rtk_in_dir(dir.path(), {"find", ".", "-name", "zzz_no_match_xyz"});
  ignore(code);  // `let (out, _)`
  EXPECT_TRUE(rtk::str::trim(out).empty())
      << "no-result find must emit empty, not a '0 for' line: " << rtk::str::debug(out);
}

TEST(guard_integration, git_stash_list_no_stashes_emits_empty) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  auto [out, code] = rtk_in_dir(dir.path(), {"git", "stash", "list"});
  EXPECT_TRUE(rtk::str::trim(out).empty())
      << "no-stashes must emit empty, not 'No stashes': " << rtk::str::debug(out);
  EXPECT_EQ(code, std::optional<int>(0));
}

TEST(guard_integration, git_log_patch_output_matches_raw_git) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  rtk::fs::write(dir.path().join(rtk::Path("history.txt")), "STRIPE_KEY=sk_live_FAKE1234567890\n")
      .expect("write history fixture");
  git_in_dir(dir.path(), {"add", "history.txt"});
  git_in_dir(dir.path(), {"commit", "-q", "-m", "add history fixture"});

  rtk::Output raw =
      git(dir.path()).args({"log", "-p", "--all"}).output().expect("spawn raw git log");
  ASSERT_TRUE(raw.status.success());

  auto [rtk_stdout, rtk_stderr, rtk_code] =
      rtk_output_in_dir(dir.path(), {"git", "log", "-p", "--all"});

  ASSERT_EQ(rtk_code, std::optional<int>(0)) << "rtk stderr: " << rtk_stderr;
  EXPECT_EQ(rtk_stdout, raw.stdout_);
  EXPECT_TRUE(rtk::str::contains(rtk_stdout, "STRIPE_KEY=sk_live_FAKE1234567890"));
}

TEST(guard_integration, git_log_dash_p_pathspec_after_double_dash_is_not_patch_flag) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Regression: `rtk git log -- -p` must not be misread as the real `-p`
  // patch flag. Clap's `trailing_var_arg` strips the literal "--" before
  // `run_log` sees `args`, so the pathspec-separator check must restore it
  // (via restore_double_dash) before deciding whether to pass through raw
  // patch output; otherwise a file literally named "-p" after "--" is
  // wrongly treated as a request for `git log -p`.
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  rtk::fs::write(dir.path().join(rtk::Path("-p")), "not a diff flag\n").expect("write -p file");
  git_in_dir(dir.path(), {"add", "--", "-p"});
  git_in_dir(dir.path(), {"commit", "-q", "-m", "add dash-p file"});

  auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "log", "--", "-p"});

  ASSERT_EQ(code, std::optional<int>(0)) << "rtk stderr: " << stderr_;
  EXPECT_TRUE(!rtk::str::contains(stdout_, "diff --git") && !rtk::str::contains(stdout_, "@@"))
      << "-- -p should stay on RTK's filtered path, not raw patch output: "
      << rtk::str::debug(stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_, "add dash-p file"))
      << "expected the commit touching the -p pathspec: " << rtk::str::debug(stdout_);
}

TEST(guard_integration, git_show_dash_dash_stat_pathspec_after_double_dash_is_not_stat_flag) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Regression: `rtk git show -- --stat` must not be misread as a request for the real
  // `--stat` summary flag. Before restore_double_dash + arg_tokenizer, run_show's
  // wants_stat_only check was a raw `arg == "--stat"` scan with no `--`-boundary awareness, so
  // a file literally named "--stat" after the boundary was wrongly treated as the flag and
  // sent down the raw-passthrough path instead of RTK's own compacted-diff path.
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  rtk::fs::write(dir.path().join(rtk::Path("--stat")), "not a summary flag\n")
      .expect("write --stat file");
  git_in_dir(dir.path(), {"add", "--", "--stat"});
  git_in_dir(dir.path(), {"commit", "-q", "-m", "add dash-dash-stat file"});

  auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "show", "--", "--stat"});

  ASSERT_EQ(code, std::optional<int>(0)) << "rtk stderr: " << stderr_;
  EXPECT_TRUE(!rtk::str::contains(stdout_, "diff --git"))
      << "-- --stat should stay on RTK's compacted-diff path, not raw passthrough: "
      << rtk::str::debug(stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_, "--stat") && rtk::str::contains(stdout_, "+1"))
      << "expected RTK's compacted diff summary for the --stat file: "
      << rtk::str::debug(stdout_);
}

TEST(guard_integration, git_diff_dash_dash_stat_pathspec_after_double_dash_is_not_stat_flag) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Regression: `rtk git diff -- --stat` must not be misread as a request for the real
  // `--stat` diffstat-only flag. Before this fix, run_diff's wants_stat check was a raw
  // `arg == "--stat"` scan with no `--`-boundary awareness, so a file literally named "--stat"
  // after the boundary was wrongly treated as the flag and sent down the raw-passthrough path
  // (plain diffstat output) instead of RTK's own stat+compacted-diff path.
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  rtk::fs::write(dir.path().join(rtk::Path("--stat")), "line one\n").expect("write --stat file");
  git_in_dir(dir.path(), {"add", "--", "--stat"});
  git_in_dir(dir.path(), {"commit", "-q", "-m", "add dash-dash-stat file"});
  rtk::fs::write(dir.path().join(rtk::Path("--stat")), "line one\nline two\n")
      .expect("modify --stat file");

  auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "diff", "--", "--stat"});

  ASSERT_EQ(code, std::optional<int>(0)) << "rtk stderr: " << stderr_;
  EXPECT_TRUE(!rtk::str::contains(stdout_, "diff --git"))
      << "-- --stat should stay on RTK's stat+compacted-diff path, not raw passthrough: "
      << rtk::str::debug(stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_, "--stat | 1 +") && rtk::str::contains(stdout_, "Changes:"))
      << "expected RTK's stat-summary-plus-compacted-diff output for the modified --stat file: "
      << rtk::str::debug(stdout_);
}

TEST(guard_integration, git_diff_name_only_passes_through_raw) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Regression: run_diff's wants_stat check only recognized --stat/--numstat/--shortstat, a
  // narrower list than requests_raw_diff_shape (which run_log already used, covering
  // --name-only/--name-status/--raw/--dirstat/--summary/-p/-u too). `--name-only` fell through
  // to RTK's default stat+compacted-diff path instead of a raw passthrough of git's own
  // name-only output.
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  rtk::fs::write(dir.path().join(rtk::Path("file.txt")), "one\n").expect("write file");
  git_in_dir(dir.path(), {"add", "file.txt"});
  git_in_dir(dir.path(), {"commit", "-q", "-m", "add file"});
  rtk::fs::write(dir.path().join(rtk::Path("file.txt")), "one\ntwo\n").expect("modify file");

  auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "diff", "--name-only"});

  ASSERT_EQ(code, std::optional<int>(0)) << "rtk stderr: " << stderr_;
  EXPECT_EQ(rtk::str::trim(stdout_), "file.txt")
      << "--name-only should pass through as git's own bare filename list: "
      << rtk::str::debug(stdout_);
}

TEST(guard_integration, git_branch_dash_prefixed_name_after_double_dash_attempts_creation_not_a_silent_list) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Regression: `rtk git branch -- -weird` must be classified as a branch-creation attempt
  // (and let real git's own ref-name validation reject it), not silently fall through to list
  // mode as if no branch name were given. Before restore_double_dash + arg_tokenizer,
  // run_branch's has_positional_arg check was a raw `!a.starts_with('-')` scan with no
  // `--`-boundary awareness, so a branch name starting with '-' after the separator was
  // misclassified as a flag: has_positional_arg came back false, and (with no list flag
  // either) rtk silently ran `git branch -a --no-color -- -weird-branch` -- a harmless, empty,
  // exit-0 *list* filtered on a pattern that matches nothing, giving no indication the
  // requested branch was never created. A real branch named "-weird-branch" is impossible
  // (git's own check-ref-format forbids a leading '-'), so the observable signal here is that
  // rtk actually attempts the creation and surfaces git's real rejection, instead of quietly
  // doing nothing and exiting 0.
  rtk::core::test_isolation::TempDir dir = init_git_repo();

  auto [stdout_, stderr_, code] =
      rtk_output_in_dir(dir.path(), {"git", "branch", "--", "-weird-branch"});

  EXPECT_NE(code, std::optional<int>(0))
      << "a creation attempt for an invalid ref name must fail, not silently succeed as an "
         "empty list: stdout="
      << rtk::str::debug(stdout_) << " stderr=" << rtk::str::debug(stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, "-weird-branch"))
      << "expected git's own rejection to mention the attempted branch name: "
      << rtk::str::debug(stderr_);
}

TEST(guard_integration, git_branch_in_repo_with_no_branches_prints_nothing) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  git_in_dir(dir.path(), {"init", "-q", "-b", "main"});

  auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "branch"});

  ASSERT_EQ(code, std::optional<int>(0)) << "stderr=" << rtk::str::debug(stderr_);
  EXPECT_EQ(stdout_, "") << "git prints nothing for an unborn repo";
}

TEST(guard_integration, git_branch_plain_listing_leaves_out_remote_only_refs) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  git_in_dir(dir.path(), {"update-ref", "refs/remotes/origin/remote-only", "HEAD"});

  auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "branch"});
  ignore(stderr_);
  rtk::Output raw = git(dir.path()).arg("branch").output().expect("spawn git");

  EXPECT_EQ(code, std::optional<int>(0));
  EXPECT_TRUE(!rtk::str::contains(stdout_, "remote-only"))
      << "a plain listing is local only: " << rtk::str::debug(stdout_);
  EXPECT_EQ(stdout_, rtk::str::from_utf8_lossy(raw.stdout_));
}

TEST(guard_integration, git_branch_verbose_listing_leaves_out_remote_only_refs) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `-v` reaches the same list path as a plain `git branch`, so the listing stays local.
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  git_in_dir(dir.path(), {"update-ref", "refs/remotes/origin/only-upstream", "HEAD"});

  auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "branch", "-v"});
  ignore(stderr_);
  rtk::Output raw = git(dir.path()).args({"branch", "-v"}).output().expect("spawn git");

  EXPECT_EQ(code, std::optional<int>(0));
  EXPECT_TRUE(!rtk::str::contains(stdout_, "only-upstream"))
      << "a verbose listing is local only: " << rtk::str::debug(stdout_);
  EXPECT_EQ(stdout_, rtk::str::from_utf8_lossy(raw.stdout_));
}

TEST(guard_integration, git_log_malformed_digit_run_propagates_real_git_error) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // "-5x" isn't a valid git log limit; real git rejects it outright ("fatal: '5x': not an
  // integer", verified against git 2.51). run_log's internal limit-parsing for this
  // malformed input differs before/after arg_tokenizer (5 vs the old fallback of 10), but
  // that's never observable here: run_log bails out on the real git failure before ever
  // reaching the formatting code that would use it.
  rtk::core::test_isolation::TempDir dir = init_git_repo();

  rtk::Output raw = git(dir.path()).args({"log", "-5x"}).output().expect("spawn raw git log");
  EXPECT_FALSE(raw.status.success()) << "expected real git to reject -5x";

  auto [rtk_stdout, rtk_stderr, rtk_code] = rtk_output_in_dir(dir.path(), {"git", "log", "-5x"});
  ignore(rtk_stdout);

  EXPECT_EQ(rtk_code, raw.status.code());
  EXPECT_TRUE(rtk::str::contains(rtk_stderr, "not an integer"))
      << "rtk should surface git's own error verbatim: " << rtk::str::debug(rtk_stderr);
}

TEST(guard_integration, git_stash_show_no_stash_emits_empty_and_propagates_failure) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Regression: previously printed "Empty stash" and returned Ok(0), masking
  // the underlying `git stash show` failure.
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  auto [out, code] = rtk_in_dir(dir.path(), {"git", "stash", "show"});
  EXPECT_TRUE(rtk::str::trim(out).empty())
      << "must emit empty, not 'Empty stash': " << rtk::str::debug(out);
  EXPECT_NE(code, std::optional<int>(0))
      << "a real git stash show failure must not be masked as exit 0";
}

TEST(guard_integration, git_checkout_branch_switch_emits_compact_ok) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  git_in_dir(dir.path(), {"checkout", "-q", "-b", "feature/test"});

  auto [out, code] = rtk_in_dir(dir.path(), {"git", "checkout", "main"});

  EXPECT_EQ(code, std::optional<int>(0));
  EXPECT_EQ(rtk::str::trim(out), "ok main");
}

TEST(guard_integration, git_checkout_new_branch_emits_compact_ok) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = init_git_repo();

  auto [out, code] = rtk_in_dir(dir.path(), {"git", "checkout", "-b", "feature/test"});

  EXPECT_EQ(code, std::optional<int>(0));
  EXPECT_EQ(rtk::str::trim(out), "ok feature/test (new)");
}

TEST(guard_integration, git_checkout_dash_b_capital_reports_what_git_actually_did) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = init_git_repo();

  // `-B` creates *or* resets, and only git knows which. Reading the branch name out of the
  // args and returning early claimed neither, so a created branch lost its `(new)` marker.
  //
  // rtk_output_in_dir pins LC_ALL=C, which is what makes the English scan land. Under
  // another locale this degrades to the args fallback ("ok feature/test") rather than
  // claiming a marker it cannot verify -- weaker, never wrong -- so `(new)` is asserted
  // here only because the locale is pinned.
  {
    auto [out, code] = rtk_in_dir(dir.path(), {"git", "checkout", "-B", "feature/test"});
    EXPECT_EQ(code, std::optional<int>(0));
    EXPECT_EQ(rtk::str::trim(out), "ok feature/test (new)")
        << "git: Switched to a new branch";
  }

  // Reset of a branch that already exists: not new, and the args fallback names it.
  git_in_dir(dir.path(), {"checkout", "-q", "main"});
  {
    auto [out, code] = rtk_in_dir(dir.path(), {"git", "checkout", "-B", "feature/test"});
    EXPECT_EQ(code, std::optional<int>(0));
    EXPECT_EQ(rtk::str::trim(out), "ok feature/test")
        << "git: Switched to and reset branch -- matches no scan prefix, so the args name it";
  }

  // Glued spelling routes identically; the string scans it replaced could not read it.
  git_in_dir(dir.path(), {"checkout", "-q", "main"});
  {
    auto [out, code] = rtk_in_dir(dir.path(), {"git", "checkout", "-Bfeature/glued"});
    EXPECT_EQ(code, std::optional<int>(0));
    EXPECT_EQ(rtk::str::trim(out), "ok feature/glued (new)");
  }
}

TEST(guard_integration, git_checkout_file_restore_emits_restored_count) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "original\n").expect("write a");
  rtk::fs::write(dir.path().join(rtk::Path("b.txt")), "original\n").expect("write b");
  git_in_dir(dir.path(), {"add", "a.txt", "b.txt"});
  git_in_dir(dir.path(), {"commit", "-q", "-m", "add files"});

  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "changed\n").expect("write a");
  rtk::fs::write(dir.path().join(rtk::Path("b.txt")), "changed\n").expect("write b");

  auto [out, code] = rtk_in_dir(dir.path(), {"git", "checkout", "HEAD", "--", "a.txt", "b.txt"});

  EXPECT_EQ(code, std::optional<int>(0));
  EXPECT_TRUE(rtk::str::trim(out).empty() || rtk::str::trim(out) == "ok 2 files restored")
      << "guarded output may stay empty when native git emits no success text: "
      << rtk::str::debug(out);
  EXPECT_EQ(read_text_normalized(dir.path().join(rtk::Path("a.txt"))), "original\n");
  EXPECT_EQ(read_text_normalized(dir.path().join(rtk::Path("b.txt"))), "original\n");
}

TEST(guard_integration, git_checkout_dirty_tree_error_keeps_file_list) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "main\n").expect("write a");
  git_in_dir(dir.path(), {"add", "a.txt"});
  git_in_dir(dir.path(), {"commit", "-q", "-m", "add a"});
  git_in_dir(dir.path(), {"checkout", "-q", "-b", "feature/test"});
  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "feature\n").expect("write feature");
  git_in_dir(dir.path(), {"commit", "-am", "feature change"});
  git_in_dir(dir.path(), {"checkout", "-q", "main"});
  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "dirty\n").expect("write dirty");

  auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "checkout", "feature/test"});
  const std::string combined = stdout_ + stderr_;

  EXPECT_NE(code, std::optional<int>(0));
  EXPECT_TRUE(rtk::str::contains(combined, "error:"))
      << "dirty checkout failure should keep error header: " << rtk::str::debug(combined);
  EXPECT_TRUE(rtk::str::contains(combined, "a.txt"))
      << "dirty checkout failure should keep conflicting filename: " << rtk::str::debug(combined);
  EXPECT_TRUE(rtk::str::contains(combined, "Aborting"))
      << "dirty checkout failure should keep abort line: " << rtk::str::debug(combined);
}

namespace {

/// A repo with one commit and one working-tree change, for the diff/show routing tests below.
rtk::core::test_isolation::TempDir repo_with_a_change() {
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "l1\nl2\nl3\n").expect("write");
  git_in_dir(dir.path(), {"add", "-A"});
  git_in_dir(dir.path(), {"commit", "-qm", "c1"});
  rtk::fs::write(dir.path().join(rtk::Path("a.txt")), "l1\nl2 CHANGED\nl3\n").expect("write");
  return dir;
}

}  // namespace

TEST(guard_integration, git_diff_reports_the_error_git_gives_for_what_was_typed) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // RTK also runs a stat probe with the patch-shape flags stripped, so that probe answers a
  // different command: git rejects `-Uabc` (129) while the stripped probe got as far as the
  // unknown ref and said `ambiguous argument` (128). A probe must never be what reports.
  rtk::core::test_isolation::TempDir dir = repo_with_a_change();

  {
    auto [stdout_, stderr_, code] =
        rtk_output_in_dir(dir.path(), {"git", "diff", "-Uabc", "nonexistent-ref"});
    ignore(stdout_);
    EXPECT_EQ(code, std::optional<int>(129)) << "git's own code for the first bad flag";
    EXPECT_TRUE(rtk::str::contains(stderr_, "--unified"))
        << "expected git's --unified complaint, got: " << rtk::str::debug(stderr_);
  }

  // Each alone still reports its own error.
  {
    auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "diff", "-Uabc"});
    ignore(stdout_);
    ignore(stderr_);
    EXPECT_EQ(code, std::optional<int>(129));
  }
  {
    auto [stdout_, stderr_, code] =
        rtk_output_in_dir(dir.path(), {"git", "diff", "nonexistent-ref"});
    ignore(stdout_);
    ignore(stderr_);
    EXPECT_EQ(code, std::optional<int>(128));
  }
}

TEST(guard_integration, git_diff_keeps_the_body_when_git_colours_it) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Colour puts an escape at column 0, where the compaction looks for `diff --git` and `@@`,
  // so the body silently came back empty. RTK renders its own output, so the colour was
  // never going to survive compaction and is stripped before parsing.
  rtk::core::test_isolation::TempDir dir = repo_with_a_change();

  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{
           {"git", "diff", "--color"},
           {"git", "diff", "--color", "--unified=0"},
           {"git", "diff", "--color=always"},
       }) {
    auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), args);
    ignore(stderr_);
    EXPECT_EQ(code, std::optional<int>(0)) << rtk::str::debug(
        rtk::str::join(std::vector<std::string_view>(args.begin(), args.end()), " "));
    EXPECT_TRUE(rtk::str::contains(stdout_, "CHANGED"))
        << rtk::str::join(std::vector<std::string_view>(args.begin(), args.end()), " ")
        << " lost the body: " << rtk::str::debug(stdout_);
  }

  // The same escape arrives from config, where no argument inspection could have seen it.
  git_in_dir(dir.path(), {"config", "color.ui", "always"});
  auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "diff"});
  ignore(stderr_);
  ignore(code);
  EXPECT_TRUE(rtk::str::contains(stdout_, "CHANGED"))
      << "color.ui=always lost the body: " << rtk::str::debug(stdout_);
}

TEST(guard_integration, git_log_announces_its_limit_only_when_the_limit_took_something) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The notice exists because that path streams and has no footer to notice missing commits
  // from. It must not claim a truncation that did not happen, nor precede a command git
  // rejects outright.
  rtk::core::test_isolation::TempDir dir = repo_with_a_change();
  git_in_dir(dir.path(), {"add", "-A"});
  git_in_dir(dir.path(), {"commit", "-qm", "c2"});

  {
    auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "log", "--stat"});
    ignore(stdout_);
    EXPECT_EQ(code, std::optional<int>(0));
    EXPECT_TRUE(!rtk::str::contains(stderr_, "[rtk]"))
        << "two commits, limit of ten: nothing was truncated, but got: "
        << rtk::str::debug(stderr_);
  }

  {
    auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), {"git", "log", "-pq"});
    ignore(stdout_);
    EXPECT_NE(code, std::optional<int>(0)) << "git rejects -q for log";
    EXPECT_TRUE(!rtk::str::contains(stderr_, "[rtk]"))
        << "no notice ahead of a command git refuses: " << rtk::str::debug(stderr_);
  }
}

TEST(guard_integration, git_show_quiet_loses_to_a_patch_request_from_either_side) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // git 2.53: `-s`/`--no-patch` fold in order against a patch request, `--quiet` never wins
  // over one. Modelling all three the same way dropped a patch that was asked for.
  rtk::core::test_isolation::TempDir dir = repo_with_a_change();
  git_in_dir(dir.path(), {"add", "-A"});
  git_in_dir(dir.path(), {"commit", "-qm", "c2"});

  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{
           {"git", "show", "--quiet", "-p"},
           {"git", "show", "-p", "--quiet"},
           {"git", "show", "-s", "-p"},
       }) {
    auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), args);
    ignore(stderr_);
    ignore(code);
    EXPECT_TRUE(rtk::str::contains(stdout_, "CHANGED"))
        << rtk::str::join(std::vector<std::string_view>(args.begin(), args.end()), " ")
        << " should print the body: " << rtk::str::debug(stdout_);
  }
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{
           {"git", "show", "--quiet"},
           {"git", "show", "-s"},
           {"git", "show", "-p", "-s"},
       }) {
    auto [stdout_, stderr_, code] = rtk_output_in_dir(dir.path(), args);
    ignore(stderr_);
    ignore(code);
    EXPECT_TRUE(!rtk::str::contains(stdout_, "CHANGED"))
        << rtk::str::join(std::vector<std::string_view>(args.begin(), args.end()), " ")
        << " should suppress the body: " << rtk::str::debug(stdout_);
  }
}

namespace {

/// A repo whose `big.txt` is comfortably over the 8 KiB blob-window budget, so
/// `rtk git show HEAD:big.txt` windows it and any misrouting is visible in the output.
rtk::core::test_isolation::TempDir repo_with_a_large_blob() {
  rtk::core::test_isolation::TempDir dir = init_git_repo();
  std::string body;
  for (int i = 0; i < 600; ++i) body += fmt::format("line {} a:b url:1\n", i);
  rtk::fs::write(dir.path().join(rtk::Path("big.txt")), body).expect("write big.txt");
  git_in_dir(dir.path(), {"add", "-A"});
  git_in_dir(dir.path(), {"commit", "-qm", "big blob"});
  return dir;
}

constexpr std::string_view BLOB_HINT = "[see remaining: rtk proxy git show HEAD:big.txt | tail -n +";

}  // namespace

TEST(guard_integration, git_show_cluster_flag_value_is_not_mistaken_for_the_blob_object) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `-wG a:b HEAD:big.txt`: `a:b` is `-G`'s value, not a second object. Counting it as a
  // positional makes `can_window` false and dumps the whole file instead of windowing it.
  rtk::core::test_isolation::TempDir dir = repo_with_a_large_blob();

  auto [stdout_, stderr_, code] =
      rtk_output_in_dir(dir.path(), {"git", "show", "-wG", "a:b", "HEAD:big.txt"});

  ASSERT_EQ(code, std::optional<int>(0)) << "rtk stderr: " << stderr_;
  EXPECT_TRUE(rtk::str::contains(stdout_, BLOB_HINT))
      << "-wG a:b should still window the blob: " << rtk::str::debug(stdout_);
}

TEST(guard_integration, git_show_rename_limit_clusters_under_diffs_grammar_not_logs) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `git show -wl 100` is diff-family: `-l` is the rename limit and consumes the `100` even
  // when clustered. Under `git log`'s grammar `-l` is solo-only, which would leave `100` as a
  // second positional and drop the blob window.
  rtk::core::test_isolation::TempDir dir = repo_with_a_large_blob();

  auto [stdout_, stderr_, code] =
      rtk_output_in_dir(dir.path(), {"git", "show", "-wl", "100", "HEAD:big.txt"});

  ASSERT_EQ(code, std::optional<int>(0)) << "rtk stderr: " << stderr_;
  EXPECT_TRUE(rtk::str::contains(stdout_, BLOB_HINT))
      << "-wl 100 should still window the blob: " << rtk::str::debug(stdout_);
}

TEST(guard_integration, git_show_blob_spec_after_double_dash_is_a_pathspec_not_an_object) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Past `--` even a string `cat-file` resolves to a blob is a pathspec: git matches it
  // against no file and prints the bare commit, so RTK must not dump the blob instead.
  rtk::core::test_isolation::TempDir dir = repo_with_a_large_blob();

  auto [stdout_, stderr_, code] =
      rtk_output_in_dir(dir.path(), {"git", "show", "HEAD", "--", "HEAD:big.txt"});

  ASSERT_EQ(code, std::optional<int>(0)) << "rtk stderr: " << stderr_;
  EXPECT_TRUE(!rtk::str::contains(stdout_, BLOB_HINT) &&
              !rtk::str::contains(stdout_, "line 0 a:b"))
      << "pathspec past -- must not be windowed as a blob: " << rtk::str::debug(stdout_);
}
