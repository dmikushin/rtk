// Differential fuzz for #4198: what a wrapped tool prints for its own `-h`/`--help`
// must survive RTK.
//
// Two failure modes are covered, because the bug had two halves. RTK must not answer the
// flag itself (its usage is recognisable by the `Usage: rtk` line), and the filter must
// not compress the page the tool printed -- `cargo build --help` came back as
// `cargo build (0 crates compiled)`, 31 bytes of 3135.
//
// Tools that are not installed are skipped rather than failing, so the suite runs
// anywhere and covers whatever the machine has. Commands are spawned directly, never
// through a shell, so a `grep` shell function cannot stand in for the real binary.
//
// Ported from tests/help_passthrough_fuzz_test.rs. The file's six `#[cfg(unix)]`
// tests are kept unconditionally (PORTING.md, Platform); the `#[cfg(windows)]`
// `UNIX_ONLY` table and the Windows branches of `on_path`, `without_exe` and the
// git-opens-a-browser check are dropped with the rest of `#[cfg(windows)]`.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "support/integration.hpp"

namespace {

// The Rust tests spawn `env!("CARGO_BIN_EXE_rtk")`, which the cargo build always
// produces; a C++ build restricted with RTK_ONLY has no binary, so these skip.
constexpr const char* kNoBinary = "rtk binary not built";

std::optional<rtk::PathBuf> on_path(std::string_view tool) {
  // `std::env::var_os("PATH")` reads the developer's real PATH — that is the
  // point of the lookup — so it cannot go through `user_env`, which a test
  // build keeps to the calling thread's own settings.
  const char* raw = std::getenv("PATH");
  if (raw == nullptr) return std::nullopt;
  const std::string dirs(raw);
  std::vector<rtk::PathBuf> entries;
  std::size_t start = 0;
  for (;;) {
    const std::size_t colon = dirs.find(':', start);
    const std::size_t end = colon == std::string::npos ? dirs.size() : colon;
    entries.emplace_back(dirs.substr(start, end - start));
    if (colon == std::string::npos) break;
    start = colon + 1;
  }
  // The Windows half of the Rust function, which tries `PATHEXT` names, drops
  // with the rest of `#[cfg(windows)]`.
  for (const rtk::PathBuf& dir : entries) {
    const rtk::PathBuf candidate = dir.join(rtk::Path(tool));
    if (candidate.is_file()) return candidate;
  }
  return std::nullopt;
}

/// A tool prints its own name from argv[0], and on Windows this harness reaches `pip.EXE`
/// where rtk reaches `pip`. The page is the same; only that spelling differs.
std::string without_exe(std::string_view text) {
  return rtk::str::replace(rtk::str::replace(text, ".EXE", ""), ".exe", "");
}

/// The first line of a tool's page that identifies it: `GIT-LOG(1)`, `Usage: tsc`. A page
/// from the wrong subcommand fails on this where a length check would pass.
std::string_view first_substantial_line(std::string_view text) {
  for (std::string_view line : rtk::str::lines(text)) {
    const std::string_view trimmed = rtk::str::trim_end(line);
    if (rtk::str::trim(trimmed).size() > 8) return trimmed;
  }
  return "";
}

/// Clap names the program from argv[0], which is `rtk.exe` on Windows, so the marker
/// stops at the stem. Getting this wrong made the "RTK did not answer" check below pass
/// for the wrong reason on Windows.
bool is_rtk_usage(std::string_view text) { return rtk::str::contains(text, "Usage: rtk"); }

/// Windows ships a `find.exe` and a `tree.com` that are unrelated programs, and `ls`,
/// `grep` and `wc` only exist there if a Unix toolchain is on PATH. Comparing RTK against
/// those proves nothing about the filters, which assume the Unix tools.
/// `#[cfg(windows)] const UNIX_ONLY: &[&str] = &["grep", "ls", "tree", "wc", "find"];`
const std::vector<std::string_view> UNIX_ONLY = {};

struct Output {
  std::string text;
  int32_t code = 0;
};

/// `LC_ALL=C` on both sides, since a tool's usage is translated and the two are compared
/// byte for byte. `MANWIDTH`/`COLUMNS` pin the width `man` renders a git page at.
Output finish(rtk::Command& cmd, const std::vector<std::string>& args, std::string_view label) {
  rtk::Result<rtk::Output> out = cmd.args(args)
                                     .env("LC_ALL", "C")
                                     .env("MANWIDTH", "80")
                                     .env("COLUMNS", "80")
                                     .output();
  if (out.is_err()) rtk::panic(fmt::format("spawn {}: {}", label, out.error().to_string()));
  std::string text = rtk::str::from_utf8_lossy(out.value().stdout_);
  text.append(rtk::str::from_utf8_lossy(out.value().stderr_));
  return Output{std::move(text), out.value().status.code().value_or(-1)};
}

Output run(const rtk::Path& program, const std::vector<std::string>& args) {
  const std::string label = program.display();
  rtk::Command cmd = rtk::test::native_command(label);
  const std::optional<std::string> dir = rtk::test::rtk_command().get_current_dir();
  if (dir) cmd.current_dir(*dir);
  return finish(cmd, args, label);
}

/// rtk with its tracking database and tee spool redirected to this test's scratch
/// directory; `core::test_isolation` fails the suite on a spawn that skips this.
Output run_rtk(const std::vector<std::string>& args) {
  rtk::Command cmd = rtk::test::rtk_command();
  return finish(cmd, args, "rtk");
}

/// `rtk <rtk_args>` must answer with what `<tool> <native_args>` answers.
struct Case {
  std::vector<std::string_view> rtk_args;
  std::string_view tool;
  std::vector<std::string_view> native_args;
};

const std::vector<Case> CASES = {
    // `-h` spelled by a tool that means something else by it.
    {{"grep", "--help"}, "grep", {"--help"}},
    {{"ls", "--help"}, "ls", {"--help"}},
    {{"tree", "--help"}, "tree", {"--help"}},
    {{"wc", "--help"}, "wc", {"--help"}},
    {{"find", "--help"}, "find", {"--help"}},
    {{"rg", "--help"}, "rg", {"--help"}},
    // `-h` as a genuine help request, the half that only the filter guard catches.
    {{"cargo", "build", "-h"}, "cargo", {"build", "-h"}},
    {{"cargo", "test", "--help"}, "cargo", {"test", "--help"}},
    {{"cargo", "clippy", "--help"}, "cargo", {"clippy", "--help"}},
    {{"git", "log", "--help"}, "git", {"log", "--help"}},
    {{"git", "status", "--help"}, "git", {"status", "--help"}},
    {{"git", "diff", "--help"}, "git", {"diff", "--help"}},
    {{"git", "ls-tree", "--help"}, "git", {"ls-tree", "--help"}},
    {{"git", "ls-tree", "-h"}, "git", {"ls-tree", "-h"}},
    {{"go", "vet", "-h"}, "go", {"vet", "-h"}},
    {{"gh", "pr", "diff", "--help"}, "gh", {"pr", "diff", "--help"}},
    {{"kubectl", "get", "--help"}, "kubectl", {"get", "--help"}},
    {{"docker", "--help"}, "docker", {"--help"}},
    {{"npm", "--help"}, "npm", {"--help"}},
    {{"tsc", "--help"}, "tsc", {"--help"}},
    {{"prettier", "--help"}, "prettier", {"--help"}},
    {{"mvn", "--help"}, "mvn", {"--help"}},
    {{"pip", "list", "--help"}, "pip", {"list", "--help"}},
    {{"uv", "run", "--help"}, "uv", {"run", "--help"}},
    {{"deno", "test", "--help"}, "deno", {"test", "--help"}},
    {{"dotnet", "build", "--help"}, "dotnet", {"build", "--help"}},
    {{"dotnet", "format", "--help"}, "dotnet", {"format", "--help"}},
    // Spellings a POSIX scan misreads: MSBuild's `-?`, Go's single-dash long name, and a
    // request addressed past the tool's own boundary.
    {{"dotnet", "build", "-?"}, "dotnet", {"build", "-?"}},
    {{"go", "vet", "-help"}, "go", {"vet", "-help"}},
    {{"pnpm", "outdated", "--help"}, "pnpm", {"outdated", "--help"}},
    {{"jest", "--help"}, "jest", {"--help"}},
};

/// `&mine.text[..mine.text.len().min(200)]`: the head a failure message quotes.
std::string_view head(const std::string& text) {
  return rtk::str::slice(text, 0, std::min<size_t>(text.size(), 200));
}

/// `text.chars().take(120).collect::<String>()`.
std::string take_chars(std::string_view text, size_t n) { return rtk::str::take_chars(text, n); }

std::vector<std::string> to_owned(const std::vector<std::string_view>& views) {
  std::vector<std::string> out;
  out.reserve(views.size());
  for (std::string_view v : views) out.emplace_back(v);
  return out;
}

std::string joined(const std::vector<std::string_view>& words) {
  return rtk::str::join(words, " ");
}

std::string joined(const std::vector<std::string>& words) {
  std::vector<std::string_view> views(words.begin(), words.end());
  return rtk::str::join(views, " ");
}

/// `rtk <case.rtk_args>` against `<tool> <case.native_args>`. Returns the first
/// failed assertion's message, or nothing when the case holds; the caller reports
/// it, so a failing case does not stop the rest of a tool's cases.
std::optional<std::string> check(const rtk::Path& tool, const Case& c) {
  const std::string label = fmt::format("rtk {}", joined(c.rtk_args));
  const Output mine = run_rtk(to_owned(c.rtk_args));
  const Output native = run(tool, to_owned(c.native_args));

  if (is_rtk_usage(mine.text)) {
    return fmt::format("{} answered with RTK's own usage:\n{}", label, head(mine.text));
  }
  if (mine.code != native.code) {
    return fmt::format("{} exit code drifted from the tool's", label);
  }
  // Content, not length: a length check passes on a long page from the wrong
  // subcommand, which is exactly what a bad `git_name` arm would return. Exact bytes
  // are still not asserted, because `man` renders to the terminal it thinks it has
  // and a tool may print its own name from argv[0].
  const std::string anchor = without_exe(first_substantial_line(native.text));
  if (!rtk::str::contains(without_exe(mine.text), anchor)) {
    return fmt::format("{} does not contain the tool's own first line {}:\n{}", label,
                       rtk::str::debug(anchor), head(mine.text));
  }
  if (!(mine.text.size() * 2 >= native.text.size())) {
    return fmt::format("{} returned {} bytes of the tool's {}", label, mine.text.size(),
                       native.text.size());
  }
  return std::nullopt;
}

}  // namespace

TEST(help_passthrough_fuzz, a_wrapped_tools_own_help_survives_rtk) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  std::vector<std::string> skipped;
  // The cases of one tool, in `CASES` order, with the tool's resolved path.
  std::vector<std::pair<rtk::PathBuf, std::vector<const Case*>>> by_tool;
  for (const Case& c : CASES) {
    // Git for Windows renders `--help` as an HTML page in the default browser
    // (`help.format=html` is compiled in, so the scratch git config cannot change
    // it, and there is no `man` to fall back on). `-h` still prints text there.
    // The `opens_browser` arm is `#[cfg(windows)]` and drops with it.
    if (std::find(UNIX_ONLY.begin(), UNIX_ONLY.end(), c.tool) != UNIX_ONLY.end()) {
      skipped.emplace_back(c.tool);
      continue;
    }
    const std::optional<rtk::PathBuf> tool = on_path(c.tool);
    if (!tool) {
      skipped.emplace_back(c.tool);
      continue;
    }
    auto it = std::find_if(by_tool.begin(), by_tool.end(),
                           [&](const auto& entry) { return entry.first == *tool; });
    if (it != by_tool.end()) {
      it->second.push_back(&c);
    } else {
      by_tool.emplace_back(*tool, std::vector<const Case*>{&c});
    }
  }
  EXPECT_FALSE(by_tool.empty()) << "no wrapped tool was available to compare against";
  if (by_tool.empty()) return;

  // A toolchain's first launch can take seconds (a Windows runner's cold start, a
  // first run in the scratch profile), so the tools run side by side. One tool's
  // cases stay in order on one thread, rtk before the tool, so whatever a tool
  // prints only on its first run lands on the same side it always has.
  //
  // Rust's `std::thread::scope` collects the first panic and resumes it after every
  // thread has joined. A gtest failure cannot cross a thread, so each thread returns
  // its failures here and the test reports them all.
  std::vector<std::vector<std::string>> failures(by_tool.size());
  std::vector<std::thread> threads;
  threads.reserve(by_tool.size());
  for (size_t i = 0; i < by_tool.size(); ++i) {
    // The path is copied, as Rust's `move ||` copies `tool`; `cases` is borrowed
    // from `by_tool`, which outlives every thread.
    const rtk::PathBuf tool = by_tool[i].first;
    const std::vector<const Case*>& cases = by_tool[i].second;
    threads.emplace_back([tool, &cases, &failures, i] {
      for (const Case* c : cases) {
        std::optional<std::string> failure = check(tool, *c);
        if (failure) failures[i].push_back(*std::move(failure));
      }
    });
  }
  for (std::thread& thread : threads) thread.join();

  for (const std::vector<std::string>& per_tool : failures) {
    for (const std::string& failure : per_tool) ADD_FAILURE() << failure;
  }

  if (!skipped.empty()) {
    std::vector<std::string_view> views(skipped.begin(), skipped.end());
    rtk::io::eprintln("skipped (not installed): {}", rtk::str::join(views, ", "));
  }
}

/// The reported bug, end to end: `-h` is grep's `--no-filename`, so the output must be
/// grep's matches, byte for byte, and not a help page.
// Unix only: these assert GNU/BSD flag semantics that the Windows namesakes do not share.
TEST(help_passthrough_fuzz, grep_dash_h_searches_and_drops_the_filename) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::optional<rtk::PathBuf> grep = on_path("grep");
  if (!grep) {
    rtk::io::eprintln("skipped: grep not installed");
    return;
  }
  rtk::core::test_isolation::TempDir tmp = rtk::test::tempdir();
  const rtk::Path& dir = tmp.path();
  const rtk::PathBuf a = dir.join(rtk::Path("a.txt"));
  const rtk::PathBuf b = dir.join(rtk::Path("b.txt"));
  rtk::fs::write(a, "alpha\nbeta\n").expect("write a");
  rtk::fs::write(b, "alpha\ngamma\n").expect("write b");
  const std::string a_s = a.to_string_lossy();
  const std::string b_s = b.to_string_lossy();

  for (const std::vector<std::string>& flags :
       std::vector<std::vector<std::string>>{
           {"-h", "alpha", a_s, b_s},
           {"-rh", "alpha", a_s, b_s},
           {"alpha", "-h", a_s, b_s},
           {"-h", "-n", "alpha", a_s, b_s},
       }) {
    std::vector<std::string> rtk_args = {"grep"};
    rtk_args.insert(rtk_args.end(), flags.begin(), flags.end());
    const Output mine = run_rtk(rtk_args);
    const Output native = run(*grep, flags);
    EXPECT_EQ(mine.text, native.text)
        << fmt::format("rtk grep {} diverged from grep", joined(flags));
    EXPECT_EQ(mine.code, native.code) << "exit code for " << joined(flags);
  }
}

// Unix only: these assert GNU/BSD flag semantics that the Windows namesakes do not share.
TEST(help_passthrough_fuzz, a_caller_value_that_spells_a_help_token_is_not_a_request) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir tmp = rtk::test::tempdir();
  const rtk::Path& dir = tmp.path();
  const rtk::PathBuf file = dir.join(rtk::Path("flags.txt"));
  rtk::fs::write(file, "use --help for usage\nplain\nuse --version here\n").expect("write");
  const std::string f = file.to_string_lossy();

  for (const auto& [tool, args] :
       std::vector<std::pair<std::string, std::vector<std::string>>>{
           {"grep", {"-e", "--help", f}},
           {"grep", {"--", "--version", f}},
           {"grep", {"-F", "--", "--help", f}},
           {"rg", {"-e", "--help", f}},
           {"rg", {"--", "-h", f}},
       }) {
    const std::optional<rtk::PathBuf> native = on_path(tool);
    if (!native) continue;
    std::vector<std::string> rtk_args = {tool};
    rtk_args.insert(rtk_args.end(), args.begin(), args.end());
    const Output mine = run_rtk(rtk_args);
    const Output theirs = run(*native, args);
    EXPECT_EQ(mine.text, theirs.text)
        << fmt::format("rtk {} {} searched for the token instead of matching it", tool,
                       joined(args));
    EXPECT_EQ(mine.code, theirs.code) << fmt::format("{} {}", tool, joined(args));
  }
}

// Unix only: these assert GNU/BSD flag semantics that the Windows namesakes do not share.
TEST(help_passthrough_fuzz, go_test_help_is_not_replayed_through_the_injected_json) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::optional<rtk::PathBuf> go = on_path("go");
  if (!go) return;
  rtk::core::test_isolation::TempDir tmp = rtk::test::tempdir();
  const rtk::Path& dir = tmp.path();
  rtk::fs::write(dir.join(rtk::Path("go.mod")), "module t\n\ngo 1.21\n").expect("write go.mod");
  rtk::fs::write(dir.join(rtk::Path("t_test.go")),
                 "package t\n\nimport \"testing\"\n\nfunc TestA(t *testing.T) {}\n")
      .expect("write test");

  const std::vector<std::string> args = {"test", "./...", "-args", "-help"};
  rtk::Command rtk_cmd = rtk::test::rtk_command();
  rtk_cmd.current_dir(dir.display()).arg("go");
  const Output mine = finish(rtk_cmd, args, "rtk");

  rtk::Command go_cmd = rtk::test::native_command(go->display());
  go_cmd.current_dir(dir.display());
  const Output theirs = finish(go_cmd, args, "go");

  EXPECT_TRUE(!rtk::str::contains(mine.text, "\"Action\":"))
      << "the usage came back as -json events:\n" << head(mine.text);
  EXPECT_TRUE(rtk::str::contains(mine.text, "Usage of") && rtk::str::contains(theirs.text, "Usage of"))
      << "expected the test binary's usage from both sides";
}

// Unix only: these assert GNU/BSD flag semantics that the Windows namesakes do not share.
TEST(help_passthrough_fuzz, an_arbitrary_commands_flags_are_not_rtks_to_read) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::optional<rtk::PathBuf> du = on_path("du");
  if (!du) return;

  // Generated rather than `df -h`, whose 436 bytes on a CI runner are small enough that
  // RTK rightly returns them raw and the marker below cannot tell guard from size.
  rtk::core::test_isolation::TempDir tmp = rtk::test::tempdir();
  const rtk::Path& dir = tmp.path();
  for (int i = 0; i < 60; ++i) {
    const rtk::PathBuf leaf = dir.join(rtk::Path(fmt::format("d{}", i)));
    rtk::fs::create_dir_all(leaf).expect("create temp tree");
    rtk::fs::write(leaf.join(rtk::Path("f")), std::string(2000, 'x')).expect("write leaf");
  }
  const std::string tree = dir.display();

  const Output raw = run(*du, {"-h", tree});
  for (const char* sub : {"err", "summary"}) {
    const Output mine = run_rtk({sub, "du", "-h", tree});
    EXPECT_NE(mine.text, raw.text)
        << fmt::format("rtk {} du -h <tree> passed du's output through instead of filtering it",
                       sub);
    EXPECT_TRUE(rtk::str::starts_with(mine.text, "[ok]"))
        << fmt::format("rtk {} du -h <tree> did not produce RTK's own summary; got: {}", sub,
                       take_chars(mine.text, 120));
  }

  // `rtk test` reports the tail of what it ran rather than a copy of it.
  const Output mine = run_rtk({"test", "du", "-h", tree});
  EXPECT_NE(mine.text, raw.text)
      << "rtk test du -h <tree> passed du's output through instead of filtering it";
  EXPECT_TRUE(rtk::str::starts_with(mine.text, "OUTPUT (last 5 lines):"))
      << "rtk test du -h <tree> did not produce RTK's own report; got: "
      << take_chars(mine.text, 120);
}

/// `rtk git log` probes git again with the patch letters stripped from the caller's flags,
/// which turns `-hp` into a bare `-h`. The command has already gone to git, so git's answer,
/// usage or rejection, is the only one, with git's own code.
TEST(help_passthrough_fuzz, a_clustered_h_is_answered_by_git_once) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::optional<rtk::PathBuf> git = on_path("git");
  if (!git) {
    rtk::io::eprintln("skipped: git not installed");
    return;
  }
  rtk::core::test_isolation::TempDir repo = rtk::test::temp_git_repo();
  const std::vector<std::string> flags = {"log", "-hp"};
  rtk::Command rtk_cmd = rtk::test::rtk_command();
  rtk_cmd.current_dir(repo.path().display()).arg("git");
  const Output mine = finish(rtk_cmd, flags, "rtk");
  // `Command::new(&git)` then `common::isolate_git`, not `native_command`: the
  // Rust test isolates git here by hand.
  rtk::Command git_cmd(git->display());
  rtk::test::isolate_git(git_cmd);
  git_cmd.current_dir(repo.path().display());
  const Output theirs = finish(git_cmd, flags, "git");
  EXPECT_EQ(mine.code, theirs.code) << "rtk git log -hp exit code";
  EXPECT_EQ(mine.text, theirs.text) << "rtk git log -hp output";
}

TEST(help_passthrough_fuzz, a_usage_request_keeps_a_non_zero_exit) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  size_t checked = 0;
  for (const auto& [tool, args] :
       std::vector<std::pair<std::string, std::vector<std::string>>>{
           {"wget", {"--zzz", "--help"}},
           {"pnpm", {"outdated", "--zzz", "--help"}},
       }) {
    const std::optional<rtk::PathBuf> native = on_path(tool);
    if (!native) continue;
    const Output theirs = run(*native, args);
    if (theirs.code == 0) continue;
    std::vector<std::string> rtk_args = {tool};
    rtk_args.insert(rtk_args.end(), args.begin(), args.end());
    const Output mine = run_rtk(rtk_args);
    EXPECT_EQ(mine.code, theirs.code)
        << fmt::format("rtk {} {} must end with the tool's code", tool, joined(args));
    EXPECT_FALSE(is_rtk_usage(mine.text));
    ++checked;
  }
  if (checked == 0) {
    rtk::io::eprintln("skipped: no tool available that rejects a flag before printing usage");
  }
}

/// The inverse of the passthrough: a tool whose `-h` is its own flag must still be
/// filtered. Dropping `tree` from `DASH_H_IS_NOT_HELP` fails here, which is what stops a
/// future edit from silently turning compression off with every other check still green.
/// `ls` is along for the ride rather than proving the table: it renders human sizes itself
/// and strips `-h` before building the child, so the guard never sees that flag.
// Unix only: these assert GNU/BSD flag semantics that the Windows namesakes do not share.
TEST(help_passthrough_fuzz, a_tools_own_dash_h_is_still_filtered) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  rtk::core::test_isolation::TempDir tmp = rtk::test::tempdir();
  const rtk::Path& dir = tmp.path();
  rtk::fs::write(dir.join(rtk::Path("one.txt")), "x\n").expect("write");
  rtk::fs::write(dir.join(rtk::Path("two.txt")), "y\n").expect("write");
  const std::string path = dir.to_string_lossy();
  rtk::core::test_isolation::TempDir wide = rtk::test::tempdir();
  for (int n = 0; n < 60; ++n) {
    rtk::fs::write(wide.path().join(rtk::Path(fmt::format("module_with_a_long_name_{:02}.rs", n))),
                   "z\n")
        .expect("write");
  }
  const std::string wide_path = wide.path().to_string_lossy();

  for (const auto& [tool, args] :
       std::vector<std::pair<std::string, std::vector<std::string>>>{
           {"ls", {"-h", wide_path}},
           {"tree", {"-h", path}},
       }) {
    const std::optional<rtk::PathBuf> native = on_path(tool);
    if (!native) continue;
    std::vector<std::string> rtk_args = {tool};
    rtk_args.insert(rtk_args.end(), args.begin(), args.end());
    const Output mine = run_rtk(rtk_args);
    const Output theirs = run(*native, args);
    EXPECT_FALSE(mine.text.empty()) << fmt::format("rtk {} {} produced nothing", tool,
                                                   joined(args));
    EXPECT_NE(mine.text, theirs.text)
        << fmt::format(
               "rtk {} {} was passed through unfiltered; is `{}` still in DASH_H_IS_NOT_HELP?",
               tool, joined(args), tool);
  }
}

// Unix only: these assert GNU/BSD flag semantics that the Windows namesakes do not share.
TEST(help_passthrough_fuzz, ls_dash_h_prints_what_ls_prints_where_compacting_costs_more) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::optional<rtk::PathBuf> native = on_path("ls");
  if (!native) return;
  rtk::core::test_isolation::TempDir tmp = rtk::test::tempdir();
  rtk::fs::write(tmp.path().join(rtk::Path("one.txt")), "x\n").expect("write");
  rtk::fs::write(tmp.path().join(rtk::Path("two.txt")), "y\n").expect("write");
  const std::string path = tmp.path().to_string_lossy();
  const std::vector<std::string> args = {"-h", path};
  std::vector<std::string> rtk_args = {"ls"};
  rtk_args.insert(rtk_args.end(), args.begin(), args.end());
  const Output mine = run_rtk(rtk_args);
  const Output theirs = run(*native, args);
  EXPECT_EQ(mine.code, theirs.code);
  EXPECT_EQ(mine.text, theirs.text);
}

/// RTK's own commands keep their help: releasing everything would satisfy the checks
/// above and leave no way to read RTK's usage.
TEST(help_passthrough_fuzz, rtks_own_help_is_still_rtks) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{
           {"--help"},
           {"-h"},
           {"gain", "--help"},
           {"proxy", "-h"},
           {"rewrite", "--help"},
           {"help", "grep"},
       }) {
    const Output out = run_rtk(args);
    EXPECT_TRUE(is_rtk_usage(out.text))
        << fmt::format("rtk {} should print RTK's own usage, got:\n{}", joined(args),
                       head(out.text));
  }
}
