// Port of tests/exec_equivalence_test.rs: does the rewritten command run the same
// programs, on the same input, as the one it replaced?
//
// One TEST(exec_equivalence, <rust_test_name>) per `#[test]`, in the Rust file's
// order. The Rust file is `#![cfg(unix)]` and holds no `#[cfg(windows)]` test, so
// nothing is dropped. Every case spawns the built `rtk`, so a build without the
// binary skips (rtk::test::rtk_binary_is_built()).
//
// Every other test here compares the rewriter against an expectation somebody
// wrote down, so a mistake in the author's model of shell grammar sits on both
// sides and agrees with itself. Here bash decides. Recording stubs sit ahead of
// everything on `PATH`, the original and the rewritten command are each run, and
// what actually executed has to match.
//
// The `rtk` stub runs the command it wraps and marks its output, which is what the
// real one does in miniature. So a rewrite at a command position changes nothing
// that is compared, while a rewrite reaching inside a substitution changes the text
// the outer command was built from — visibly.
//
// What this does not check:
//
//   - Whether a rewrite happened at all. A command RTK declines runs identically,
//     so coverage belongs to other tests.
//   - Plumbing. Stubs record their arguments, not where their file descriptors
//     point, so a dropped redirect is invisible here.
//   - A rewrite that *translates* rather than wraps. `head -5 f` becomes
//     `rtk read f --head-lines 5` — a different program with reordered operands —
//     and "the same programs ran" cannot be the test for that. Those belong in
//     `registry.rs`'s own assertions.
//
// A case whose programs are all unstubbed would record nothing on either side and
// pass while testing nothing, so every trace is required to be non-empty. That is
// what keeps the third item above from quietly becoming the first two.

#include <gtest/gtest.h>

#include <cstdlib>

#include <fmt/format.h>

#include <atomic>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "support/integration.hpp"

namespace {

using sv = std::string_view;

/// `echo` is a shell builtin, so a stub by that name is never reached — the outer
/// command of a substitution has to be one bash looks up on `PATH`, which is what
/// `sink` is for.
const std::vector<std::string_view> STUBS = {"cargo", "cat",  "diff", "git",  "grep",
                                             "ls",    "rm",   "sink", "tail", "tee"};

std::atomic<size_t> NEXT_ID{0};

/// `format!("{cmd:?}")`
std::string debug_str(sv s) { return rtk::str::debug(s); }

/// `format!("{:?}", code: Option<i32>)`: `Some(1)` / `None`.
std::string debug_code(const std::optional<int>& code) {
  if (!code) return "None";
  return fmt::format("Some({})", *code);
}

/// `std::env::var("PATH").unwrap_or_default()`: the developer's real `PATH`,
/// which the stubs are put ahead of. It cannot go through `user_env`, which a
/// test build keeps to the calling thread's own settings — this read is of the
/// environment itself, as `native_command`'s isolation already keeps for a child.
std::string path_var() {
  const char* path = std::getenv("PATH");
  return path != nullptr ? std::string(path) : std::string();
}

void write_stub(const rtk::Path& path, std::string_view body) {
  rtk::fs::write(path, body).expect("write stub");
  rtk::fs::set_permissions(path, 0755).expect("chmod stub");
}

/// The Rust `Oracle`, one per test (`cargo` runs these tests concurrently and
/// rewriting a stub another test is executing fails with ETXTBSY, so every
/// instance gets a directory of its own).
struct Oracle {
  rtk::PathBuf bin;
  rtk::PathBuf root;
  /// Whether this bash takes a `case` pattern without an opening parenthesis
  /// inside `$( )`. bash 3.2, which is what macOS ships as `/bin/bash`, reports
  /// a syntax error at the first `;;`, so the line runs nothing.
  bool reads_case_in_substitution = false;
  /// Whether a bounded read is available, and so whether what a process
  /// substitution carries can be compared at all. `timeout` is coreutils;
  /// macOS does not ship it.
  bool reads_fd_contents = false;

  static std::optional<Oracle> new_(std::string& why_skip) {
    {
      rtk::Command probe = rtk::test::native_command("bash");
      probe.arg("-c").arg("true");
      if (probe.output().is_err()) {
        why_skip = "skipped: no bash on this host";
        return std::nullopt;
      }
    }
    const bool reads_case_in_substitution = [&] {
      rtk::Result<rtk::Output> o =
          rtk::test::native_command("bash").args({"-c", "x=$(case x in a) true;; esac)"}).output();
      return o.is_ok() && o.value().status.success();
    }();
    const bool reads_fd_contents = [&] {
      rtk::Result<rtk::Output> o =
          rtk::test::native_command("bash").args({"-c", "command -v timeout"}).output();
      return o.is_ok() && o.value().status.success();
    }();

    // One directory per instance: the Rust harness runs these tests
    // concurrently, and rewriting a stub another test is executing fails with
    // ETXTBSY. `CARGO_TARGET_TMPDIR` is the harness's scratch directory here.
    const rtk::PathBuf root = rtk::test::scratch_dir().join(rtk::Path(
        fmt::format("exec-oracle-{}", NEXT_ID.fetch_add(1))));
    const rtk::PathBuf bin = root.join(rtk::Path("bin"));
    rtk::fs::create_dir_all(bin).expect("create stub dir");

    for (const std::string_view name : STUBS) {
      // An argument naming something readable is recorded by its contents rather
      // than its name: a process substitution arrives as `/dev/fd/63`, where the
      // number bash picked says nothing and what it points at says everything.
      //
      // Bounded, because `>( )` hands over the writing end of a pipe: it opens
      // but never delivers, so an unbounded read waits for a writer that is
      // itself waiting for this process to finish.
      const std::string read_arg = reads_fd_contents
                                       ? R"(rec="$rec <$(timeout 1 tr '\n' ' ' < "$a")>")"
                                       : R"(rec="$rec $a")";
      write_stub(bin.join(rtk::Path(std::string(name))),
                 fmt::format(
                     "#!/usr/bin/env bash\n"
                     "rec=\"\"\n"
                     "for a in \"$@\"; do\n"
                     "  if [ -r \"$a\" ] && [ ! -d \"$a\" ]; then\n"
                     "    {}\n"
                     "  else\n"
                     "    rec=\"$rec $a\"\n"
                     "  fi\n"
                     "done\n"
                     "printf '%s\\t%s\\t%s\\n' \"{}\" \"$PWD\" \"$rec\" >> \"$RTK_ORACLE_LOG\"\n"
                     "echo \"{}-out\"\n",
                     read_arg, name, name));
    }

    // The real `rtk` runs the command and reshapes its output. This does the same
    // in miniature and records nothing of itself, so a rewrite at a command
    // position is invisible to the comparison while one that reaches into a
    // substitution is not.
    write_stub(bin.join(rtk::Path("rtk")),
               "#!/usr/bin/env bash\nout=$(\"$@\")\necho \"filtered:$out\"\n");

    return Oracle{bin, root, reads_case_in_substitution, reads_fd_contents};
  }

  /// Which programs `cmd` ran, with what arguments and working directory.
  ///
  /// A set, because the stages of a pipeline run concurrently and reach the log in
  /// whatever order they are scheduled; the question is what ran, not what
  /// finished first.
  std::set<std::string> trace(sv cmd) const {
    const rtk::PathBuf log =
        root.join(rtk::Path(fmt::format("trace-{}", NEXT_ID.fetch_add(1))));
    rtk::fs::write(log, "").expect("create log");
    // In the environment an rtk child gets and in the oracle's own directory, so
    // an exported function, a `BASH_ENV` file or the contributor's working
    // directory cannot put a real `git` ahead of the stub.
    rtk::test::native_command("bash")
        .arg("-c")
        .arg(std::string(cmd))
        .current_dir(root.as_str())
        .env("PATH", fmt::format("{}:{}", bin.display(), path_var()))
        .env("RTK_ORACLE_LOG", log.as_str())
        .output()
        .expect("run bash");
    std::set<std::string> out;
    // The text is bound to a name: `lines` hands back views into it, and a view
    // into a temporary would dangle before the copy into the set.
    const std::string text = rtk::fs::read_to_string(log).expect("read log");
    for (const std::string_view line : rtk::str::lines(text)) {
      out.emplace(line);
    }
    return out;
  }

  std::string rewrite(sv cmd) const {
    const rtk::Output out =
        rtk::test::rtk_command().args({"rewrite", cmd}).output().expect("run rtk rewrite");
    // 1 is "nothing to rewrite"; 0 and 3 print the rewrite. Anything else is a
    // crash or a deny, and comparing the command with itself would hide it.
    const std::optional<int> code = out.status.code();
    if (code == std::optional<int>(1)) return std::string(cmd);
    if (code == std::optional<int>(0) || code == std::optional<int>(3)) {
      return std::string(rtk::str::trim(rtk::str::from_utf8_lossy(out.stdout_)));
    }
    rtk::panic(fmt::format("rtk rewrite {} exited {}", debug_str(cmd), debug_code(code)));
  }
};

}  // namespace

TEST(exec_equivalence, a_rewrite_runs_the_same_programs) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  std::string why_skip;
  std::optional<Oracle> oracle = Oracle::new_(why_skip);
  if (!oracle) GTEST_SKIP() << why_skip;

  ASSERT_NE(oracle->rewrite("foo=bar git status"), "foo=bar git status")
      << "the rewriter changed nothing, so every case below would compare a command with"
         " itself";

  std::vector<std::string> cases = {
      "(git status)",
      "(git status; cargo build)",
      "cargo build 2>&1 | tail -1",
      "cargo build | grep x",
      "cd / && git status",
      "D='# shellcheck disable=SC2034'; git status",
      "D='# shellcheck disable=SC2034'; sink \"$D\"",
      "git status",
      "git status & wait",
      "git status && cargo build",
      "git status; cargo build",
      "ls {a,b}.txt",
      "sink $( (ls) && git status )",
      "sink $(git status && cargo build)",
      "time (cargo build)",
      // Bash assigns a lowercase name just the same.
      "d='# shellcheck disable=SC2034'; git status",
      "d='# shellcheck disable=SC2034'; sink \"$d\"",
      "foo+=x git status && cargo build",
      "foo=bar git status",
      // An escaped blank belongs to the value: this runs `status`, not `git`.
      "cargo build; FOO=a\\ git status",
      // A blank inside an array, an expansion or a substitution is part of the value.
      "a=(git diff --stat); \"${a[@]}\"",
      "x=$(git status) cargo build",
      "x=${y:-git diff x}; sink \"$x\"",
      "x=${y:-z} git status",
  };
  // A `)` that closes a `case` pattern is not the one that closes the substitution.
  if (oracle->reads_case_in_substitution) {
    cases.push_back("a=$(case x in a) git status;; esac) git diff");
  }
  // Only meaningful where a bounded read is available; without it the stub records the
  // `/dev/fd/N` path, which is the same either way.
  if (oracle->reads_fd_contents) {
    cases.push_back("diff <(git status) <(cargo build)");
    cases.push_back("tee >(cargo build) < /dev/null");
  }

  for (const std::string& cmd : cases) {
    const std::string rewritten = oracle->rewrite(cmd);
    const std::set<std::string> before = oracle->trace(cmd);
    ASSERT_FALSE(before.empty()) << debug_str(cmd)
                                 << " ran nothing a stub recorded, so comparing it proves nothing";
    // A command the rewrite leaves alone is compared with itself: nothing to run twice.
    if (rewritten == cmd) continue;
    EXPECT_EQ(before, oracle->trace(rewritten))
        << "rewriting " << debug_str(cmd) << " to " << debug_str(rewritten) << " changed what ran";
  }
}

/// A test that can only pass proves nothing. Each of these rewrites is wrong in a way
/// this repository has actually shipped, and the oracle has to object.
TEST(exec_equivalence, the_oracle_objects_to_a_rewrite_that_changes_what_runs) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  std::string why_skip;
  std::optional<Oracle> oracle = Oracle::new_(why_skip);
  if (!oracle) GTEST_SKIP() << why_skip;

  struct Case {
    std::string_view original;
    std::string_view corrupted;
    std::string_view what;
  };
  std::vector<Case> cases = {
      {"sink $(git status && cargo build)", "sink $(git status && rtk cargo build)",
       "filtering inside a substitution changes the text it captures"},
      {"D='# shellcheck disable=SC2034'; sink \"$D\"",
       "D='# rtk shellcheck disable=SC2034'; sink \"$D\"",
       "editing inside a quoted assignment changes what a later command reads"},
      {"git status && cargo build", "git status && rtk cargo test",
       "rewriting one command into a different one"},
  };
  if (oracle->reads_fd_contents) {
    cases.push_back({"diff <(git status) <(cargo build)", "diff <(rtk git status) <(cargo build)",
                     "filtering a process substitution changes what the outer command compares"});
  }

  for (const Case& c : cases) {
    const std::set<std::string> before = oracle->trace(c.original);
    ASSERT_FALSE(before.empty()) << debug_str(c.original)
                                 << " ran nothing a stub recorded, so comparing it proves nothing";
    EXPECT_NE(before, oracle->trace(c.corrupted))
        << "the oracle did not notice that " << c.what;
  }
}

/// A command RTK leaves alone runs identically, and so does one it wraps at a command
/// position. Without this the test above could be satisfied by an oracle that simply
/// calls everything different.
TEST(exec_equivalence, the_oracle_is_quiet_when_nothing_really_changed) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  std::string why_skip;
  std::optional<Oracle> oracle = Oracle::new_(why_skip);
  if (!oracle) GTEST_SKIP() << why_skip;

  EXPECT_EQ(oracle->trace("(git status; cargo build)"),
            oracle->trace("(git status; rtk cargo build)"))
      << "a missed rewrite runs the same programs and is not this test's business";
  EXPECT_EQ(oracle->trace("git status && cargo build"),
            oracle->trace("rtk git status && rtk cargo build"))
      << "wrapping a command is what a rewrite is for";
}
