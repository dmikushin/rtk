// Both of `rtk git log`'s paths bound the walk by RTK's own limit rather than by what the
// user asked for. This pins the one guarantee that makes that acceptable: the cap is never
// applied in silence, and never announced when it took nothing.
//
// An integration test rather than a unit one because every failure it guards lives in the
// gap between what RTK printed and what git actually walked, which only a real repository
// shows. On the raw-shape path that gap is the output's shape: `--oneline` leaves no commit
// header to count, `log.decorate` and `--graph` disfigure the one that exists, `-z` runs the
// walk onto a single line, `--line-prefix` puts something in front of it. On the filtered
// path it is the unit the cap is counted in -- commits where RTK chose the format, lines
// where the user did -- along with what git prints after a commit that is not another one
// and the `--no-merges` RTK adds to the command and must therefore also ask about.
//
// The shapes that narrow a walk by what its commits changed get their own tests, because
// those take a different probe: `--skip` is applied before a diff-based filter, so the cap
// has to be measured by counting rather than by asking for the commit past it, and counting
// is what every mis-read record above breaks.
//
// Ported from tests/git_log_cap_notice_test.rs. One `TEST(git_log_cap_notice,
// <rust_test_name>)` per `#[test]`, in the Rust file's order, with the same repositories,
// the same arguments and the same assertions. The Rust file has no `#[cfg(windows)]` test,
// so nothing is dropped; its `#[cfg(unix)]` tests are kept, as PORTING.md's Platform
// section says. Every test spawns the built `rtk`, so a restricted build (no binary)
// skips: `rtk::test::rtk_binary_is_built()` is false there.

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/test_isolation.hpp"
#include "support/integration.hpp"

namespace {

namespace fs = rtk::fs;
using sv = std::string_view;
using rtk::core::test_isolation::TempDir;

/// The Rust tests build their child with `env!("CARGO_BIN_EXE_rtk")`, which the Rust build
/// guarantees; a restricted C++ build has no binary at all, so every spawn test skips
/// instead of failing. The suite that runs this file builds it.
constexpr const char* kNoBinary = "rtk binary not built";

/// `format!("{:?}", v)` for a `Vec<&str>` / `&[&str]`: `["a", "b"]`.
template <typename Range>
std::string debug_strings(const Range& xs) {
  std::string out = "[";
  bool first = true;
  for (const auto& x : xs) {
    if (!first) out += ", ";
    first = false;
    out += rtk::str::debug(x);
  }
  out += ']';
  return out;
}

/// `format!("{mismatches:#?}")` for a `Vec<String>`: `[\n    "a",\n    "b",\n]`, `[]` empty.
std::string debug_multiline(const std::vector<std::string>& v) {
  if (v.empty()) return "[]";
  std::string out = "[";
  for (const std::string& s : v) {
    out += "\n    ";
    out += rtk::str::debug(s);
    out += ',';
  }
  out += "\n]";
  return out;
}

/// `bytes.iter().all(u8::is_ascii_whitespace)`.
bool all_ascii_whitespace(const std::string& bytes) {
  return std::all_of(bytes.begin(), bytes.end(), [](char c) {
    return rtk::str::is_ascii_whitespace(static_cast<unsigned char>(c));
  });
}

/// `s.chars().all(|c| c.is_ascii_hexdigit())`.
bool all_ascii_hexdigits(sv s) {
  for (char32_t c : rtk::str::chars(s)) {
    if (!rtk::str::is_ascii_hexdigit(c)) return false;
  }
  return true;
}

/// `std::env::var_os("PATH")`: this process's own `PATH`, which a test extends with its
/// stand-ins first. The test binary is not the code under test, so it reads the real one.
std::string path_var() {
  const char* path = std::getenv("PATH");
  return path != nullptr ? std::string(path) : std::string();
}

/// The components of `std::env::split_paths`: ':' separated, an empty component kept.
std::vector<std::string> split_paths(sv paths) {
  std::vector<std::string> out;
  size_t start = 0;
  for (;;) {
    const size_t colon = paths.find(':', start);
    const size_t end = colon == sv::npos ? paths.size() : colon;
    out.emplace_back(paths.substr(start, end - start));
    if (colon == sv::npos) break;
    start = colon + 1;
  }
  return out;
}

constexpr sv NOTICE = "[rtk] capped at 10 commits";

/// Env that isolates git and rtk from the developer's real config, identity and home.
void isolate(rtk::Command& cmd, const rtk::Path& home) {
  rtk::test::isolate_git(cmd);
  cmd.env("HOME", home.as_str())
      .env("GIT_AUTHOR_NAME", "t")
      .env("GIT_AUTHOR_EMAIL", "t@example.com")
      .env("GIT_COMMITTER_NAME", "t")
      .env("GIT_COMMITTER_EMAIL", "t@example.com")
      .env("GIT_TERMINAL_PROMPT", "0");
}

void git_ok(const rtk::Path& repo, const rtk::Path& home,
            const std::vector<std::string_view>& args);

void git_ok(const rtk::Path& repo, const rtk::Path& home,
            std::initializer_list<std::string_view> args) {
  git_ok(repo, home, std::vector<std::string_view>(args));
}

/// [`git_ok`] with `input` on git's stdin.
void git_ok_with_stdin(const rtk::Path& repo, const rtk::Path& home,
                       const std::vector<std::string_view>& args, sv input);

void git_ok(const rtk::Path& repo, const rtk::Path& home,
            const std::vector<std::string_view>& args) {
  git_ok_with_stdin(repo, home, args, "");
}

void git_ok_with_stdin(const rtk::Path& repo, const rtk::Path& home,
                       const std::vector<std::string_view>& args, sv input) {
  rtk::Command cmd("git");
  cmd.arg("-C").arg(repo.as_str());
  cmd.args({"-c", "commit.gpgsign=false", "-c", "core.autocrlf=false"});
  // Every commit otherwise spawns `git maintenance run --auto`, a third process per
  // commit for histories too small to need it.
  cmd.args({"-c", "maintenance.auto=false"});
  cmd.args(args);
  isolate(cmd, home);
  cmd.stdin(rtk::Stdio::piped()).stdout(rtk::Stdio::piped()).stderr(rtk::Stdio::piped());
  rtk::Child child = cmd.spawn().expect("spawn git");
  // A write error means git exited early; its stderr below says why.
  {
    std::optional<rtk::PipeWriter> stdin_ = child.take_stdin();
    (void)rtk::expect(std::move(stdin_), "stdin").write_all(input);
  }
  rtk::Output out = std::move(child).wait_with_output().expect("wait for git");
  if (!out.status.success()) {
    rtk::panic(fmt::format("git {} failed: {}", debug_strings(args),
                           rtk::str::from_utf8_lossy(out.stderr_)));
  }
}

rtk::Output rtk_log(const rtk::Path& repo, const rtk::Path& home,
                    const std::vector<std::string_view>& args) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("git").arg("log").args(args).current_dir(repo.as_str());
  isolate(cmd, home);
  return cmd.output().expect("run rtk git log");
}

rtk::Output rtk_log(const rtk::Path& repo, const rtk::Path& home,
                    std::initializer_list<std::string_view> args) {
  return rtk_log(repo, home, std::vector<std::string_view>(args));
}

struct Repo {
  // `_dir` first: the fixture is removed with it. Rust names the field `_dir` because it
  // is held only for its Drop.
  // NOLINTNEXTLINE(readability-identifier-naming)
  TempDir _dir;
  rtk::PathBuf path;
  rtk::PathBuf home;
};

/// A history whose commit `i` has the subject `subject(i)`.
Repo repo_with_subjects(size_t commits, const std::function<std::string(size_t)>& subject);

/// A history whose commit `i` carries the message paragraphs `message(i)`, the subject first.
Repo repo_with_messages(size_t commits,
                        const std::function<std::vector<std::string>(size_t)>& message);

/// A history whose commit `i` writes `content {i}` to the files `files(i)` and carries the
/// message paragraphs `message(i)`, recorded as `git commit -m` records them, then checked
/// out. One `git fast-import` writes every commit, since each process costs tens of
/// milliseconds on Windows.
Repo repo_committing(size_t commits,
                     const std::function<std::vector<std::string>(size_t)>& files,
                     const std::function<std::vector<std::string>(size_t)>& message);

/// The message `git commit -m p1 -m p2 …` records: the paragraphs a blank line apart, then
/// git's default cleanup for a message it does not edit -- trailing whitespace dropped, runs
/// of blank lines collapsed, none at either end.
std::string commit_message(const std::vector<std::string>& paragraphs) {
  std::string message;
  bool blank_pending = false;
  // `join` returns the string the views point into, so it cannot be a temporary here.
  const std::string joined = rtk::str::join(paragraphs, "\n\n");
  for (sv line : rtk::str::split(joined, '\n')) {
    line = rtk::str::trim_end_matches_if(line, [](char32_t c) {
      return c == ' ' || c == '\t' || c == '\r';
    });
    if (line.empty()) {
      blank_pending = !message.empty();
      continue;
    }
    if (blank_pending) {
      message.push_back('\n');
      blank_pending = false;
    }
    message.append(line);
    message.push_back('\n');
  }
  return message;
}

Repo repo_with_messages(size_t commits,
                        const std::function<std::vector<std::string>(size_t)>& message) {
  return repo_committing(
      commits, [](size_t) { return std::vector<std::string>{"f.txt"}; }, message);
}

Repo repo_with_subjects(size_t commits, const std::function<std::string(size_t)>& subject) {
  return repo_with_messages(commits, [&subject](size_t i) {
    return std::vector<std::string>{subject(i)};
  });
}

Repo repo_committing(size_t commits,
                     const std::function<std::vector<std::string>(size_t)>& files,
                     const std::function<std::vector<std::string>(size_t)>& message) {
  TempDir dir = rtk::test::tempdir();
  rtk::PathBuf path = dir.path().join(rtk::Path("repo"));
  rtk::PathBuf home = dir.path().join(rtk::Path("home"));
  rtk::fs::create_dir_all(path).expect("mkdir repo");
  rtk::fs::create_dir_all(home).expect("mkdir home");
  git_ok(path, home, {"init", "-q", "-b", "main"});

  // Stamped now, as `git commit` would: the default format prints relative dates.
  const uint64_t now = rtk::SystemTime::now()
                           .duration_since(rtk::SystemTime::unix_epoch())
                           .expect("clock after 1970")
                           .as_secs();
  std::string stream;
  for (size_t i = 0; i < commits; ++i) {
    const std::string message_i = commit_message(message(i));
    if (message_i.empty()) {
      rtk::panic(fmt::format("commit {}: git commit refuses an empty message", i));
    }
    stream += fmt::format(
        "commit refs/heads/main\n"
        "author t <t@example.com> {} +0000\n"
        "committer t <t@example.com> {} +0000\n"
        "data {}\n{}\n",
        now, now, message_i.size(), message_i);
    const std::string content = fmt::format("content {}\n", i);
    const std::vector<std::string> files_i = files(i);
    if (files_i.empty()) {
      rtk::panic(fmt::format("commit {}: git commit refuses an empty change", i));
    }
    for (const std::string& file : files_i) {
      stream += fmt::format("M 100644 inline {}\ndata {}\n{}\n", file, content.size(), content);
    }
  }
  if (commits > 0) {
    stream += "done\n";
    git_ok_with_stdin(path, home, {"fast-import", "--quiet", "--done"}, stream);
    git_ok(path, home, {"reset", "-q", "--hard"});
  }
  return Repo{std::move(dir), path, home};
}

Repo repo_with(size_t commits) {
  return repo_with_subjects(commits, [](size_t i) { return fmt::format("commit {}", i); });
}

/// Entries in RTK's own log format: one header line per commit, hash first. Defined below
/// where the Rust file defines it; declared here because an earlier test reads it.
size_t filtered_entries(sv stdout_);

/// Every output shape that once swallowed the notice.
const std::vector<std::vector<std::string_view>> CAPPED_SHAPES = {
    {"-p"},
    {"--name-only"},
    {"--name-status"},
    {"--patch-with-stat"},
    {"--patch-with-raw"},
    {"--binary"},
    {"--cc"},
    {"-c"},
    {"--diff-merges=c"},
    {"--diff-merges", "c"},
    {"--oneline", "-p"},
    {"--graph", "-p"},
    {"--stat", "-p"},
    {"--raw", "-z"},
    {"--name-only", "-z"},
    {"--reverse", "-p"},
    {"--line-prefix=zz", "-p"},
    {"-p", "--", "f.txt"},
    {"-p", "f.txt"},
};

}  // namespace

TEST(git_log_cap_notice, every_capped_shape_announces_the_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const Repo repo = repo_with(25);
  for (const std::vector<std::string_view>& shape : CAPPED_SHAPES) {
    const rtk::Output out = rtk_log(repo.path, repo.home, shape);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
        << fmt::format("no cap notice for `git log {}`; stderr was {}", rtk::str::join(shape, " "),
                       rtk::str::debug(stderr_));
  }
}

TEST(git_log_cap_notice, a_coloured_decorated_walk_announces_the_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Config the user sets rather than flags they pass: both once disfigured the commit
  // header the notice used to be counted out of.
  const Repo repo = repo_with(25);
  for (const std::vector<std::string_view>& globals :
       std::vector<std::vector<std::string_view>>{
           {"-c", "log.decorate=short"},
           {"-c", "color.ui=always"},
       }) {
    rtk::Command cmd = rtk::test::rtk_command();
    cmd.arg("git");
    cmd.args(globals);
    cmd.args({"log", "--graph", "-p"});
    cmd.current_dir(repo.path.as_str());
    isolate(cmd, repo.home);
    const rtk::Output out = cmd.output().expect("run rtk git log");
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
        << fmt::format("no cap notice under {}; stderr was {}", debug_strings(globals),
                       rtk::str::debug(stderr_));
  }
}

TEST(git_log_cap_notice, a_walk_shorter_than_the_cap_says_nothing) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The notice must not claim a truncation that did not happen, whatever shape the user
  // asked for -- the probe has to be as silent here as it is loud above.
  const Repo repo = repo_with(3);
  for (const std::vector<std::string_view>& shape : CAPPED_SHAPES) {
    const rtk::Output out = rtk_log(repo.path, repo.home, shape);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
        << fmt::format(
               "three commits, cap of ten: nothing was cut, but `git log {}` said {}",
               rtk::str::join(shape, " "), rtk::str::debug(stderr_));
  }

  // Exactly the cap is not more than the cap.
  const Repo exact = repo_with(10);
  const rtk::Output out_exact = rtk_log(exact.path, exact.home, {"-p"});
  EXPECT_FALSE(rtk::str::contains(rtk::str::from_utf8_lossy(out_exact.stderr_), "[rtk]"))
      << "ten commits, cap of ten: " << rtk::str::debug(rtk::str::from_utf8_lossy(out_exact.stderr_));

  // One past it is.
  const Repo over = repo_with(11);
  const rtk::Output out_over = rtk_log(over.path, over.home, {"-p"});
  const std::string stderr_over = rtk::str::from_utf8_lossy(out_over.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_over, NOTICE))
      << "eleven commits, cap of ten: " << rtk::str::debug(stderr_over);
}

TEST(git_log_cap_notice, a_user_skip_is_measured_from_where_the_user_started) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // RTK's own `--skip` has to absorb the user's, or the probe asks about a commit the user
  // is already past. 25 commits skipping 20 leaves 5, which the cap does not reach.
  const Repo repo = repo_with(25);
  const rtk::Output out_20 = rtk_log(repo.path, repo.home, {"-p", "--skip=20"});
  const std::string stderr_20 = rtk::str::from_utf8_lossy(out_20.stderr_);
  EXPECT_FALSE(rtk::str::contains(stderr_20, "[rtk]"))
      << "five commits left: " << rtk::str::debug(stderr_20);

  const rtk::Output out_5 = rtk_log(repo.path, repo.home, {"-p", "--skip", "5"});
  const std::string stderr_5 = rtk::str::from_utf8_lossy(out_5.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_5, NOTICE))
      << "twenty commits left: " << rtk::str::debug(stderr_5);
}

TEST(git_log_cap_notice, an_empty_user_format_does_not_read_as_an_empty_walk) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--pretty=format:` prints a commit as no bytes at all, so forwarding it would make the
  // probe's "did git print anything" read as "nothing left".
  //
  // `--summary` and `--dirstat` are the shapes that prove it: every other raw-shape flag
  // prints something of its own for a plain modification, which masks the empty format.
  const Repo repo = repo_with(25);
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"--summary", "--pretty=format:"},
           {"--dirstat", "--format="},
           {"-p", "--pretty=format:"},
           {"--oneline", "-p"},
       }) {
    const rtk::Output out = rtk_log(repo.path, repo.home, shape);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
        << debug_strings(shape) << ": " << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, a_user_output_file_keeps_what_the_command_wrote) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--output=<file>` is a redirect, not a format: left in what the probe forwards, the
  // probe reruns it and truncates the file the capped command has just written.
  const Repo repo = repo_with(25);
  for (const std::vector<std::string_view>& redirect :
       std::vector<std::vector<std::string_view>>{
           {"--output=OUT"},
           {"--output", "OUT"},
       }) {
    const rtk::Path target =
        repo.path.join(rtk::Path(fmt::format("out{}.txt", redirect.size())));
    std::vector<std::string> shape;
    for (sv a : redirect) shape.push_back(rtk::str::replace(a, "OUT", target.to_string_lossy()));
    std::vector<std::string_view> args;
    for (const std::string& a : shape) args.push_back(a);
    args.push_back("-p");

    const rtk::Output out = rtk_log(repo.path, repo.home, args);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(args) << " failed";

    const std::string written = rtk::fs::read_to_string(target).expect("the output file");
    size_t commits = 0;
    for (sv l : rtk::str::lines(written)) {
      if (rtk::str::starts_with(l, "commit ")) ++commits;
    }
    EXPECT_EQ(commits, 10) << debug_strings(args) << " left " << commits
                           << " commits in the output file, not the 10 the cap shows";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
        << debug_strings(args) << ": " << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, the_probe_does_not_rerun_the_users_diff_program) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The probe reads only whether git printed anything, so a patch is work with no answer in
  // it -- and with `diff.external` configured it is the user's own program, run once more
  // than they asked for.
  const Repo repo = repo_with(25);
  const rtk::PathBuf counter = repo.path.join(rtk::Path("calls.log"));
  const rtk::PathBuf driver = repo.path.join(rtk::Path("driver.sh"));
  rtk::fs::write(driver, fmt::format("#!/bin/sh\necho x >> {}\nexit 0\n", counter.to_string_lossy()))
      .expect("write driver");
  rtk::fs::set_permissions(driver, 0755).expect("chmod");  // 0o755

  // Every spelling that asks for a patch, including the two the shape strip once missed.
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"-p", "--ext-diff"},
           {"--patch-with-stat", "--ext-diff"},
           {"--patch-with-raw", "--ext-diff"},
           {"--binary", "--ext-diff"},
           {"--cc", "--ext-diff"},
           {"-c", "--ext-diff"},
       }) {
    (void)rtk::fs::remove_file(counter);
    rtk::Command cmd = rtk::test::rtk_command();
    cmd.args({"git", "log"}).args(shape).current_dir(repo.path.as_str());
    isolate(cmd, repo.home);
    cmd.env("GIT_EXTERNAL_DIFF", driver.as_str());
    const rtk::Output out = cmd.output().expect("run rtk git log");
    ASSERT_TRUE(out.status.success()) << debug_strings(shape);

    size_t calls = 0;
    rtk::Result<std::string> text = rtk::fs::read_to_string(counter);
    if (text.is_ok()) calls = rtk::str::lines(text.value()).size();
    EXPECT_EQ(calls, 10u) << debug_strings(shape) << ": the diff program ran " << calls
                          << " times for a 10-commit window";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
        << debug_strings(shape) << ": " << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, a_sha256_repo_announces_the_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // A SHA-256 object name is 64 hex characters, not 40.
  TempDir dir = rtk::test::tempdir();
  rtk::PathBuf path = dir.path().join(rtk::Path("repo"));
  rtk::PathBuf home = dir.path().join(rtk::Path("home"));
  rtk::fs::create_dir_all(path).expect("mkdir repo");
  rtk::fs::create_dir_all(home).expect("mkdir home");
  git_ok(path, home, {"init", "-q", "-b", "main", "--object-format=sha256"});
  for (size_t i = 0; i < 15; ++i) {
    rtk::fs::write(path.join(rtk::Path("f.txt")), fmt::format("content {}\n", i)).expect("write");
    git_ok(path, home, {"add", "f.txt"});
    git_ok(path, home, {"commit", "-qm", fmt::format("commit {}", i)});
  }
  const rtk::Output out = rtk_log(path, home, {"-p"});
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << "sha256 repo: " << rtk::str::debug(stderr_);

  // The filtered path reads the object name out of its own format, whatever length it has.
  for (const auto& [range, owed] :
       std::vector<std::pair<sv, bool>>{{"HEAD~10..HEAD", false}, {"HEAD~11..HEAD", true}}) {
    const rtk::Output range_out = rtk_log(path, home, {range});
    ASSERT_TRUE(range_out.status.success()) << "rtk git log " << range << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(range_out.stdout_);
    EXPECT_EQ(filtered_entries(stdout_), 10u) << range << ": " << rtk::str::debug(stdout_);
    EXPECT_FALSE(rtk::str::contains(stdout_, "\x01")) << range << ": " << rtk::str::debug(stdout_);
    const std::string range_stderr = rtk::str::from_utf8_lossy(range_out.stderr_);
    EXPECT_EQ(rtk::str::contains(range_stderr, NOTICE), owed)
        << range << ": " << rtk::str::debug(range_stderr);
  }
}

TEST(git_log_cap_notice, a_user_limit_or_a_revision_range_is_not_capped) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // RTK caps only a walk the user left unbounded, so these must not carry the notice --
  // and must return everything asked for.
  const Repo repo = repo_with(25);
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"-p", "-n", "20"},
           {"-p", "-20"},
           {"-p", "--max-count=20"},
           {"-p", "HEAD~20..HEAD"},
       }) {
    const rtk::Output out = rtk_log(repo.path, repo.home, shape);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, NOTICE))
        << "cap notice on an explicitly bounded walk " << debug_strings(shape) << ": "
        << rtk::str::debug(stderr_);
    // The decoded text outlives the views: `lines` borrows from it, so it cannot be the
    // temporary of the range-for's own expression.
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    size_t commits = 0;
    for (sv l : rtk::str::lines(stdout_)) {
      if (rtk::str::starts_with(l, "commit ")) ++commits;
    }
    EXPECT_EQ(commits, 20u) << debug_strings(shape) << " must return all 20 commits";
  }
}

TEST(git_log_cap_notice, an_exit_code_run_still_announces_the_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--exit-code` makes a perfectly successful `git log` exit 1. Reading that as "git
  // refused the command" and returning early left the cap unannounced.
  const Repo repo = repo_with(25);
  const rtk::Output out = rtk_log(repo.path, repo.home, {"--exit-code", "-p"});
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << rtk::str::debug(stderr_);
}

namespace {

/// A repo where only the first few commits touch a distinctive string, so a diff-based
/// filter selects far fewer commits than the walk holds.
Repo repo_with_a_needle(size_t commits, size_t needles) {
  TempDir dir = rtk::test::tempdir();
  rtk::PathBuf path = dir.path().join(rtk::Path("repo"));
  rtk::PathBuf home = dir.path().join(rtk::Path("home"));
  rtk::fs::create_dir_all(path).expect("mkdir repo");
  rtk::fs::create_dir_all(home).expect("mkdir home");
  git_ok(path, home, {"init", "-q", "-b", "main"});
  for (size_t i = 0; i < commits; ++i) {
    const std::string body = i < needles ? fmt::format("NEEDLE{}\n", i) : fmt::format("plain {}\n", i);
    rtk::fs::write(path.join(rtk::Path("f.txt")), body).expect("write");
    git_ok(path, home, {"add", "f.txt"});
    git_ok(path, home, {"commit", "-qm", fmt::format("c{}", i)});
  }
  return Repo{std::move(dir), path, home};
}

/// How many commits `git log` itself selects for these arguments.
///
/// `--no-patch`, and one line counted per object name rather than per line of output: the
/// merge-diff flags print a combined patch that `--oneline` does not suppress, and counting
/// raw lines read 14 selected commits as 149.
size_t native_commit_count(const Repo& repo, const std::vector<std::string_view>& args) {
  rtk::Command cmd("git");
  cmd.arg("-C").arg(repo.path.as_str()).arg("log");
  cmd.args({"--no-patch", "--pretty=format:%H"});
  cmd.args(args);
  isolate(cmd, repo.home);
  const rtk::Output out = cmd.output().expect("run git");
  if (!out.status.success()) {
    rtk::panic(fmt::format("git log {} failed", debug_strings(args)));
  }
  // The decoded text outlives the views: `lines` borrows from it.
  const std::string text = rtk::str::from_utf8_lossy(out.stdout_);
  size_t count = 0;
  for (sv line : rtk::str::lines(text)) {
    if ((line.size() == 40 || line.size() == 64) && all_ascii_hexdigits(line)) ++count;
  }
  return count;
}

size_t native_commit_count(const Repo& repo, std::initializer_list<std::string_view> args) {
  return native_commit_count(repo, std::vector<std::string_view>(args));
}

}  // namespace

TEST(git_log_cap_notice, a_diff_selected_walk_announces_a_cap_only_when_the_cap_cut) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // git counts `--skip` where the walk starts and applies a diff-based filter after it, so
  // asking for the commit past the cap by skipping reports on commits the filter would have
  // dropped -- a walk matching twice claimed a cap of ten.
  const Repo repo = repo_with_a_needle(25, 3);
  for (const std::vector<std::string_view>& filter :
       std::vector<std::vector<std::string_view>>{
           {"-S", "NEEDLE"},
           {"-S", "plain"},
           {"-G", "NEEDLE"},
           {"-G", "plain"},
           {"--diff-filter=A"},
           {"--diff-filter=M"},
       }) {
    const size_t native = native_commit_count(repo, filter);
    std::vector<std::string_view> args = {"-p"};
    args.insert(args.end(), filter.begin(), filter.end());

    const rtk::Output out = rtk_log(repo.path, repo.home, args);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(args) << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_EQ(rtk::str::contains(stderr_, NOTICE), native > 10)
        << debug_strings(filter) << " selects " << native
        << " commits; stderr was " << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, a_command_git_refuses_reports_gits_error_and_no_cap_notice) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const Repo repo = repo_with(3);
  const rtk::Output out = rtk_log(repo.path, repo.home, {"-p", "nosuchref"});
  EXPECT_FALSE(out.status.success()) << "git must refuse an unknown revision";
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_FALSE(rtk::str::contains(stderr_, NOTICE)) << "stderr was " << rtk::str::debug(stderr_);
  EXPECT_FALSE(rtk::str::trim(stderr_).empty()) << "git's own error must reach the user";
}

namespace {

/// A repo where the first `needles` commits each *add* an occurrence of the string, so a
/// pickaxe selects one commit per occurrence rather than only the two that change its
/// presence -- the shape needed to put a diff-selected walk past the cap.
Repo repo_growing_a_needle(size_t commits, size_t needles) {
  TempDir dir = rtk::test::tempdir();
  rtk::PathBuf path = dir.path().join(rtk::Path("repo"));
  rtk::PathBuf home = dir.path().join(rtk::Path("home"));
  rtk::fs::create_dir_all(path).expect("mkdir repo");
  rtk::fs::create_dir_all(home).expect("mkdir home");
  git_ok(path, home, {"init", "-q", "-b", "main"});
  std::string body;
  for (size_t i = 0; i < commits; ++i) {
    if (i < needles) {
      body += fmt::format("NEEDLE {}\n", i);
    } else {
      body += fmt::format("plain {}\n", i);
    }
    rtk::fs::write(path.join(rtk::Path("f.txt")), body).expect("write");
    git_ok(path, home, {"add", "f.txt"});
    git_ok(path, home, {"commit", "-qm", fmt::format("c{}", i)});
  }
  return Repo{std::move(dir), path, home};
}

}  // namespace

TEST(git_log_cap_notice, a_nul_separated_diff_selected_walk_announces_the_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `-z` terminates each record with a NUL instead of a newline, so a walk read by line is
  // one line holding no commit -- and the diff-selected probe counts commits rather than
  // asking whether one came back.
  const Repo repo = repo_growing_a_needle(25, 17);
  for (const std::vector<std::string_view>& filter :
       std::vector<std::vector<std::string_view>>{{"-S", "NEEDLE"}, {"-G", "NEEDLE"}}) {
    const size_t native = native_commit_count(repo, filter);
    ASSERT_TRUE(native > 10) << debug_strings(filter) << " must select past the cap: " << native;
    for (const std::vector<std::string_view>& shape :
         std::vector<std::vector<std::string_view>>{
             {"-p", "-z"},
             {"--name-only", "-z"},
             {"-z", "-p"},
         }) {
      std::vector<std::string_view> args(shape);
      args.insert(args.end(), filter.begin(), filter.end());
      const rtk::Output out = rtk_log(repo.path, repo.home, args);
      ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(args) << " failed";
      const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
      EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
          << debug_strings(args) << " selects " << native
          << " commits; stderr was " << rtk::str::debug(stderr_);
    }
  }

  // `-z` written inside the cluster that carries the pickaxe: the probe needs `-S` and so
  // cannot drop the argument the two share.
  const rtk::Output clustered = rtk_log(repo.path, repo.home, {"-p", "-zSNEEDLE"});
  ASSERT_TRUE(clustered.status.success()) << "rtk git log -p -zSNEEDLE failed";
  const std::string clustered_stderr = rtk::str::from_utf8_lossy(clustered.stderr_);
  EXPECT_TRUE(rtk::str::contains(clustered_stderr, NOTICE))
      << "clustered -zS: " << rtk::str::debug(clustered_stderr);

  // Still silent when the filter selects less than the cap: the NUL split must not invent
  // commits any more than the newline one did.
  const Repo shallow = repo_growing_a_needle(25, 3);
  const rtk::Output out = rtk_log(shallow.path, shallow.home, {"-p", "-z", "-S", "NEEDLE"});
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]")) << "three matches: " << rtk::str::debug(stderr_);
}

TEST(git_log_cap_notice, a_walk_git_refused_carries_no_cap_notice) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The probe drops `--pretty`/`--format`/`--output`, so it answers for a command git may
  // have rejected outright -- and the notice would then describe a walk nobody saw.
  const Repo repo = repo_with(25);
  // A redirect into a directory that does not exist: git refuses it, and the probe drops
  // `--output` and would not.
  const std::string unwritable =
      fmt::format("--output={}", repo.path.join(rtk::Path("nodir")).join(rtk::Path("o.txt")).display());
  for (const std::string& shape_option :
       std::vector<std::string>{"--pretty=bogus", "--format=bogus", unwritable}) {
    const std::vector<std::string_view> shape = {"-p", shape_option};
    const rtk::Output out = rtk_log(repo.path, repo.home, shape);
    EXPECT_FALSE(out.status.success()) << "git must refuse " << debug_strings(shape);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
        << "cap notice on a refused command " << debug_strings(shape) << ": "
        << rtk::str::debug(stderr_);
    EXPECT_FALSE(rtk::str::trim(stderr_).empty())
        << "git's own error must reach the user for " << debug_strings(shape);
  }
}

namespace {

/// A repo whose every commit adds a line with trailing whitespace, so `--check` has
/// something to report and exits non-zero on a walk git ran in full.
Repo repo_with_whitespace_errors(size_t commits) {
  TempDir dir = rtk::test::tempdir();
  rtk::PathBuf path = dir.path().join(rtk::Path("repo"));
  rtk::PathBuf home = dir.path().join(rtk::Path("home"));
  rtk::fs::create_dir_all(path).expect("mkdir repo");
  rtk::fs::create_dir_all(home).expect("mkdir home");
  git_ok(path, home, {"init", "-q", "-b", "main"});
  std::string body;
  for (size_t i = 0; i < commits; ++i) {
    body += fmt::format("line {} \n", i);
    rtk::fs::write(path.join(rtk::Path("f.txt")), body).expect("write");
    git_ok(path, home, {"add", "f.txt"});
    git_ok(path, home, {"commit", "-qm", fmt::format("c{}", i)});
  }
  return Repo{std::move(dir), path, home};
}

}  // namespace

TEST(git_log_cap_notice, a_check_run_still_announces_the_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--check` reports the whitespace errors it found as a non-zero exit, on a walk git ran
  // and printed in full -- neither the probe nor the notice may read that as a refusal.
  const Repo repo = repo_with_whitespace_errors(25);
  const rtk::Output out = rtk_log(repo.path, repo.home, {"-p", "--check"});
  EXPECT_FALSE(out.status.success()) << "--check must report the whitespace";
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << rtk::str::debug(stderr_);

  // And still says nothing when the cap cut nothing.
  const Repo short_repo = repo_with_whitespace_errors(3);
  const rtk::Output short_out = rtk_log(short_repo.path, short_repo.home, {"-p", "--check"});
  const std::string short_stderr = rtk::str::from_utf8_lossy(short_out.stderr_);
  EXPECT_FALSE(rtk::str::contains(short_stderr, "[rtk]"))
      << "three commits: " << rtk::str::debug(short_stderr);
}

namespace {

/// A repo whose tracked file is a list of full-length object names, the way a checksum file
/// or a lockfile carries them, with a needle in three of its twenty commits.
Repo repo_of_checksums() {
  TempDir dir = rtk::test::tempdir();
  rtk::PathBuf path = dir.path().join(rtk::Path("repo"));
  rtk::PathBuf home = dir.path().join(rtk::Path("home"));
  rtk::fs::create_dir_all(path).expect("mkdir repo");
  rtk::fs::create_dir_all(home).expect("mkdir home");
  git_ok(path, home, {"init", "-q", "-b", "main"});

  const auto checksum = [](size_t n) { return fmt::format("{:040x}", n); };
  std::string body;
  for (size_t i = 0; i < 10; ++i) {
    body += fmt::format("{}\n", checksum(0xdead0000 + i));
  }
  const auto commit = [&](const std::string& body_, const std::string& message) {
    rtk::fs::write(path.join(rtk::Path("f.txt")), body_).expect("write");
    git_ok(path, home, {"add", "f.txt"});
    git_ok(path, home, {"commit", "-qm", message});
  };
  commit(body, "base");
  for (size_t i = 0; i < 3; ++i) {
    body += fmt::format("NEEDLE {}\n", i);
    for (size_t j = 1; j < 4; ++j) {
      body += fmt::format("{}\n", checksum(0xcafe0000 + i * 16 + j));
    }
    commit(body, fmt::format("n{}", i));
  }
  for (size_t i = 0; i < 16; ++i) {
    body += fmt::format("plain {}\n", i);
    commit(body, fmt::format("p{}", i));
  }
  return Repo{std::move(dir), path, home};
}

}  // namespace

TEST(git_log_cap_notice, a_file_of_bare_hex_words_is_not_counted_as_a_walk) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // A diff-based filter keeps the merge-diff flags in what the probe forwards, because the
  // walk is selecting on them, so the probe still prints a patch here -- and its context
  // lines are these checksums with one space in front. Three commits selected out of
  // twenty must not read as more than the cap.
  const Repo repo = repo_of_checksums();
  const rtk::Path& path = repo.path;
  const rtk::Path& home = repo.home;

  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"--binary", "-S", "NEEDLE"},
           {"--cc", "-S", "NEEDLE"},
           {"-c", "-S", "NEEDLE"},
           {"-p", "-S", "NEEDLE"},
       }) {
    const rtk::Output out = rtk_log(path, home, shape);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
        << "three commits selected, cap of ten: " << debug_strings(shape)
        << " said " << rtk::str::debug(stderr_);
  }
}

namespace {

/// A repo whose merges carry content that is in neither parent, so the merge-diff flags
/// change which commits a diff-based filter selects rather than only how they are printed.
Repo repo_with_evil_merges(size_t rounds) {
  TempDir dir = rtk::test::tempdir();
  rtk::PathBuf path = dir.path().join(rtk::Path("repo"));
  rtk::PathBuf home = dir.path().join(rtk::Path("home"));
  rtk::fs::create_dir_all(path).expect("mkdir repo");
  rtk::fs::create_dir_all(home).expect("mkdir home");
  git_ok(path, home, {"init", "-q", "-b", "main"});
  const auto commit = [&](const std::string& message) {
    git_ok(path, home, {"add", "-A"});
    git_ok(path, home, {"commit", "-qm", message});
  };
  rtk::fs::write(path.join(rtk::Path("f.txt")), "base\n").expect("write");
  commit("base");
  for (size_t i = 0; i < rounds; ++i) {
    const std::string branch = fmt::format("side{}", i);
    git_ok(path, home, {"checkout", "-q", "-b", branch, "main"});
    rtk::fs::write(path.join(rtk::Path("f.txt")), fmt::format("base\nside {}\n", i)).expect("write");
    commit(fmt::format("s{}", i));
    git_ok(path, home, {"checkout", "-q", "main"});
    rtk::fs::write(path.join(rtk::Path("g.txt")), fmt::format("main {}\n", i)).expect("write");
    commit(fmt::format("m{}", i));
    git_ok(path, home, {"merge", "-q", "--no-commit", "--no-ff", branch});
    // The evil part: content the merge introduces that neither parent has, which only a
    // walk that diffs merges can see.
    rtk::fs::write(path.join(rtk::Path("h.txt")), fmt::format("evil {}\n", i)).expect("write");
    commit(fmt::format("merge s{}", i));
  }
  return Repo{std::move(dir), path, home};
}

}  // namespace

TEST(git_log_cap_notice, a_merge_diff_walk_is_measured_with_its_merges_still_in_it) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `-c`, `--cc`, `--remerge-diff` and `--diff-merges=<anything but off>` hand merge commits
  // a diff of their own, and a diff-based filter selects on the diffs the walk produces --
  // so these decide which commits come back, not just how they look. The counting probe's
  // answer *is* that number, so it has to run the walk with them still in it.
  const Repo repo = repo_with_evil_merges(14);
  const size_t plain = native_commit_count(repo, {"-S", "evil"});
  EXPECT_EQ(plain, 0u) << "without a merge diff the needle is invisible";

  size_t past_the_cap = 0;
  for (const std::vector<std::string_view>& flag :
       std::vector<std::vector<std::string_view>>{
           {"-c"},
           {"--cc"},
           {"--remerge-diff"},
           {"--diff-merges=c"},
           {"--diff-merges=remerge"},
           {"--diff-merges", "combined"},
       }) {
    for (const std::vector<std::string_view>& filter :
         std::vector<std::vector<std::string_view>>{{"-S", "evil"}, {"--diff-filter=A"}}) {
      std::vector<std::string_view> selecting(flag);
      selecting.insert(selecting.end(), filter.begin(), filter.end());
      const size_t native = native_commit_count(repo, selecting);
      ASSERT_TRUE(native > 0) << debug_strings(selecting) << " must select something";
      if (native > 10) ++past_the_cap;

      std::vector<std::string_view> args = {"-p"};
      args.insert(args.end(), selecting.begin(), selecting.end());
      const rtk::Output out = rtk_log(repo.path, repo.home, args);
      ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(args) << " failed";
      const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
      EXPECT_EQ(rtk::str::contains(stderr_, NOTICE), native > 10)
          << debug_strings(args) << " selects " << native
          << " commits; stderr was " << rtk::str::debug(stderr_);
    }
  }
  EXPECT_TRUE(past_the_cap >= 8)
      << "only " << past_the_cap
      << " of the twelve combinations reached past the cap, so the blocker they pin would go "
         "unnoticed";

  // And still silent when those same flags leave the selection under the cap.
  const Repo small = repo_with_evil_merges(2);
  const size_t native = native_commit_count(small, {"-c", "-S", "evil"});
  ASSERT_TRUE(native <= 10) << "two rounds must stay under the cap: " << native;
  const rtk::Output out = rtk_log(small.path, small.home, {"-p", "-c", "-S", "evil"});
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
      << native << " selected: " << rtk::str::debug(stderr_);
}

TEST(git_log_cap_notice, a_path_that_looks_like_an_object_name_is_not_counted_as_a_commit) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Under `-z` a name-listing shape puts every path in a record of its own at column 0,
  // where no indent marks it out from a commit name. Only its length does: `%H` never
  // abbreviates, so anything shorter than a whole object name came from beside the walk.
  TempDir dir = rtk::test::tempdir();
  rtk::PathBuf path = dir.path().join(rtk::Path("repo"));
  rtk::PathBuf home = dir.path().join(rtk::Path("home"));
  rtk::fs::create_dir_all(path).expect("mkdir repo");
  rtk::fs::create_dir_all(home).expect("mkdir home");
  git_ok(path, home, {"init", "-q", "-b", "main"});

  std::vector<std::string> hex_names;
  for (size_t i = 1; i <= 5; ++i) hex_names.push_back(fmt::format("cafebabe0{}", i));
  hex_names.push_back("deadbeef01");
  const auto commit = [&](const std::string& message) {
    git_ok(path, home, {"add", "-A"});
    git_ok(path, home, {"commit", "-qm", message});
  };
  for (const std::string& name : hex_names) {
    rtk::fs::write(path.join(rtk::Path(name)), "seed\n").expect("write");
  }
  commit("base");
  for (size_t i = 0; i < 3; ++i) {
    // Every hex-named file in the same commit: `--pickaxe-all` then lists all of them,
    // so one selected commit yields a whole run of path records.
    for (const std::string& name : hex_names) {
      const rtk::Path target = path.join(rtk::Path(name));
      const std::string body =
          rtk::fs::read_to_string(target).expect("read") + fmt::format("NEEDLE {}\n", i);
      rtk::fs::write(target, body).expect("write");
    }
    commit(fmt::format("n{}", i));
  }
  for (size_t i = 0; i < 16; ++i) {
    const rtk::Path target = path.join(rtk::Path(hex_names[5]));
    const std::string body =
        rtk::fs::read_to_string(target).expect("read") + fmt::format("plain {}\n", i);
    rtk::fs::write(target, body).expect("write");
    commit(fmt::format("p{}", i));
  }

  const Repo repo{std::move(dir), path, home};
  const std::vector<std::string_view> filter = {"-S", "NEEDLE", "--pickaxe-all"};
  const size_t native = native_commit_count(repo, filter);
  EXPECT_EQ(native, 3u) << "the needle must select three commits";

  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"--name-only", "-z"},
           {"--name-status", "-z"},
           {"--raw", "-z"},
       }) {
    std::vector<std::string_view> args(shape);
    args.insert(args.end(), filter.begin(), filter.end());
    const rtk::Output out = rtk_log(repo.path, repo.home, args);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(args) << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
        << native << " commits selected, cap of ten: " << debug_strings(args)
        << " said " << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, a_line_prefix_does_not_hide_a_diff_selected_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--line-prefix` puts its own text in front of every record the probe reads, so the
  // commit names came back unreadable behind it and the cap went unannounced.
  const Repo repo = repo_growing_a_needle(25, 17);
  const std::vector<std::string_view> filter = {"-S", "NEEDLE"};
  const size_t native = native_commit_count(repo, filter);
  ASSERT_TRUE(native > 10) << debug_strings(filter) << " must select past the cap: " << native;

  for (const std::vector<std::string_view>& prefix :
       std::vector<std::vector<std::string_view>>{
           {"--line-prefix=zz"},
           {"--line-prefix", "zz"},
       }) {
    std::vector<std::string_view> args = {"-p"};
    args.insert(args.end(), prefix.begin(), prefix.end());
    args.insert(args.end(), filter.begin(), filter.end());
    const rtk::Output out = rtk_log(repo.path, repo.home, args);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(args) << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
        << debug_strings(args) << " selects " << native
        << " commits; stderr was " << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, a_graphed_diff_selected_walk_is_measured_like_any_other) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--graph` draws its rail with the characters a patch also starts its lines with, so no
  // trimming rule tells a commit from diff content behind one. The probe drops it instead,
  // which it can because the rail only reorders the walk.
  const Repo repo = repo_growing_a_needle(25, 17);
  const std::vector<std::string_view> filter = {"-S", "NEEDLE"};
  const size_t native = native_commit_count(repo, filter);
  ASSERT_TRUE(native > 10) << debug_strings(filter) << " must select past the cap: " << native;

  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"--graph", "-p"},
           {"--graph", "--cc"},
           {"-c", "--graph"},
       }) {
    std::vector<std::string_view> args(shape);
    args.insert(args.end(), filter.begin(), filter.end());
    const rtk::Output out = rtk_log(repo.path, repo.home, args);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(args) << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
        << debug_strings(args) << " selects " << native
        << " commits; stderr was " << rtk::str::debug(stderr_);
  }

  // And a graphed walk whose filter selects under the cap still says nothing, even when the
  // file it walks is full of things shaped like object names.
  const Repo checksums = repo_of_checksums();
  const std::vector<std::string_view> shallow = {"-S", "NEEDLE"};
  const size_t few = native_commit_count(checksums, shallow);
  EXPECT_EQ(few, 3u) << "the needle must select three commits";
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"--graph", "--cc"},
           {"--graph", "-c"},
       }) {
    std::vector<std::string_view> args(shape);
    args.insert(args.end(), shallow.begin(), shallow.end());
    const rtk::Output out = rtk_log(checksums.path, checksums.home, args);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
        << few << " selected, cap of ten: " << debug_strings(args)
        << " said " << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, a_diff_selected_walk_under_a_user_skip_is_measured_from_where_they_started) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // git counts `--skip` before applying a diff-based filter, so the counting probe has to
  // reproduce the user's own skip: without it the count covers commits they had already
  // skipped past, and a walk the cap never touched announced one.
  const Repo repo = repo_growing_a_needle(25, 17);
  for (const auto& [skip, want_notice] :
       std::vector<std::pair<std::string_view, bool>>{{"20", false}, {"5", true}}) {
    const std::vector<std::string_view> filter = {"--skip", skip, "-S", "NEEDLE"};
    const size_t native = native_commit_count(repo, filter);
    EXPECT_EQ(native > 10, want_notice) << "skip=" << skip << " leaves " << native << " selected";

    std::vector<std::string_view> args = {"-p"};
    args.insert(args.end(), filter.begin(), filter.end());
    const rtk::Output out = rtk_log(repo.path, repo.home, args);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(args) << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_EQ(rtk::str::contains(stderr_, NOTICE), want_notice)
        << debug_strings(args) << " leaves " << native
        << " selected; stderr was " << rtk::str::debug(stderr_);
  }
}

namespace {

/// A repo whose merges leave one path untouched, so those merges are TREESAME to both their
/// parents for it. Under `--full-history` they are kept only when parent rewriting is on.
Repo repo_with_treesame_merges(size_t rounds) {
  TempDir dir = rtk::test::tempdir();
  rtk::PathBuf path = dir.path().join(rtk::Path("repo"));
  rtk::PathBuf home = dir.path().join(rtk::Path("home"));
  rtk::fs::create_dir_all(path).expect("mkdir repo");
  rtk::fs::create_dir_all(home).expect("mkdir home");
  git_ok(path, home, {"init", "-q", "-b", "main"});
  const auto commit = [&](const std::string& message) {
    git_ok(path, home, {"add", "-A"});
    git_ok(path, home, {"commit", "-qm", message});
  };
  rtk::fs::write(path.join(rtk::Path("p.txt")), "p\n").expect("write");
  commit("base");
  for (size_t i = 0; i < rounds; ++i) {
    const std::string branch = fmt::format("side{}", i);
    git_ok(path, home, {"checkout", "-q", "-b", branch, "main"});
    rtk::fs::write(path.join(rtk::Path(fmt::format("side{}.txt", i))), "s\n").expect("write");
    commit(fmt::format("s{}", i));
    git_ok(path, home, {"checkout", "-q", "main"});
    rtk::fs::write(path.join(rtk::Path(fmt::format("main{}.txt", i))), "m\n").expect("write");
    commit(fmt::format("m{}", i));
    git_ok(path, home, {"merge", "-q", "--no-ff", "-m", fmt::format("merge s{}", i), branch});
  }
  return Repo{std::move(dir), path, home};
}

}  // namespace

TEST(git_log_cap_notice, a_graphed_walk_keeps_the_commits_its_parent_rewriting_adds) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--graph` is not only a rail: it turns on parent rewriting, which decides which commits
  // the walk returns. Dropping it for the probe without asking for that back measured a
  // different walk -- one path here holds a single commit without the rewriting and
  // fifteen with it.
  const Repo repo = repo_with_treesame_merges(14);
  const size_t plain = native_commit_count(repo, {"--full-history", "--", "p.txt"});
  const size_t rewritten =
      native_commit_count(repo, {"--full-history", "--parents", "--", "p.txt"});
  EXPECT_EQ(plain, 1u) << "without parent rewriting the path has one commit";
  ASSERT_TRUE(rewritten > 10) << "with it the merges come back too: " << rewritten;

  const rtk::Output out =
      rtk_log(repo.path, repo.home, {"--graph", "--full-history", "--stat", "--", "p.txt"});
  ASSERT_TRUE(out.status.success()) << "rtk git log failed";
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
      << "the graphed walk holds " << rewritten
      << " commits; stderr was " << rtk::str::debug(stderr_);

  // And without the rail the same path is one commit, which the cap never touches.
  const rtk::Output plain_out =
      rtk_log(repo.path, repo.home, {"--full-history", "--stat", "--", "p.txt"});
  const std::string plain_stderr = rtk::str::from_utf8_lossy(plain_out.stderr_);
  EXPECT_FALSE(rtk::str::contains(plain_stderr, "[rtk]"))
      << "one commit: " << rtk::str::debug(plain_stderr);
}

TEST(git_log_cap_notice, a_reversed_diff_selected_walk_is_still_measured_by_what_it_selects) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--reverse` makes git drain the whole walk before it shows anything, so `--max-count`
  // bounds the walk rather than what came through the filter -- the counting probe asked
  // for eleven and was handed a number with no relation to the selection.
  const Repo repo = repo_growing_a_needle(25, 17);
  const std::vector<std::string_view> filter = {"-S", "NEEDLE"};
  const size_t native = native_commit_count(repo, filter);
  ASSERT_TRUE(native > 10) << debug_strings(filter) << " must select past the cap: " << native;

  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"-p", "--reverse"},
           {"--reverse", "--stat"},
       }) {
    std::vector<std::string_view> args(shape);
    args.insert(args.end(), filter.begin(), filter.end());
    const rtk::Output out = rtk_log(repo.path, repo.home, args);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(args) << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
        << debug_strings(args) << " selects " << native
        << " commits; stderr was " << rtk::str::debug(stderr_);
  }
}

namespace {

/// Entries in RTK's own log format: one header line per commit, hash first.
size_t filtered_entries(sv stdout_) {
  size_t count = 0;
  for (sv l : rtk::str::lines(stdout_)) {
    const std::vector<sv> parts = rtk::str::split(l, ' ');
    const sv head = parts.empty() ? sv() : parts.front();
    if (head.size() >= 7 && all_ascii_hexdigits(head)) ++count;
  }
  return count;
}

/// A history whose commits are mostly merges: fewer ordinary commits than RTK's cap, more
/// commits overall than it.
Repo merge_heavy_repo(size_t sides);

/// [`merge_heavy_repo`] whose side commits carry `body` under their subject.
Repo merge_heavy_repo_with_bodies(size_t sides, std::optional<sv> body) {
  TempDir dir = rtk::test::tempdir();
  rtk::PathBuf path = dir.path().join(rtk::Path("repo"));
  rtk::PathBuf home = dir.path().join(rtk::Path("home"));
  rtk::fs::create_dir_all(path).expect("mkdir repo");
  rtk::fs::create_dir_all(home).expect("mkdir home");
  git_ok(path, home, {"init", "-q", "-b", "main"});
  rtk::fs::write(path.join(rtk::Path("base.txt")), "base\n").expect("write");
  git_ok(path, home, {"add", "-A"});
  git_ok(path, home, {"commit", "-qm", "base"});
  for (size_t i = 0; i < sides; ++i) {
    const std::string branch = fmt::format("s{}", i);
    git_ok(path, home, {"checkout", "-q", "-b", branch, "main"});
    rtk::fs::write(path.join(rtk::Path(fmt::format("{}.txt", branch))), "side\n").expect("write");
    git_ok(path, home, {"add", "-A"});
    const std::string subject = fmt::format("side {}", i);
    std::vector<std::string_view> commit = {"commit", "-q", "-m", subject};
    if (body) {
      commit.push_back("-m");
      commit.push_back(*body);
    }
    git_ok(path, home, commit);
    git_ok(path, home, {"checkout", "-q", "main"});
    git_ok(path, home, {"merge", "-q", "--no-ff", "-m", fmt::format("merge {}", i), branch});
  }
  return Repo{std::move(dir), path, home};
}

Repo merge_heavy_repo(size_t sides) { return merge_heavy_repo_with_bodies(sides, std::nullopt); }

}  // namespace

TEST(git_log_cap_notice, the_filtered_walk_announces_the_default_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // No raw-shape flag, so RTK filters the log itself and injects a limit of ten. The
  // entries it prints carry no sign that anything is missing.
  const Repo repo = repo_with(25);
  const rtk::Output out = rtk_log(repo.path, repo.home, {});
  ASSERT_TRUE(out.status.success()) << "rtk git log failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(filtered_entries(stdout_), 10u) << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << rtk::str::debug(stderr_);
}

TEST(git_log_cap_notice, a_compact_filtered_walk_announces_the_fifty_it_was_capped_at) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // A format flag raises RTK's limit to 50, and the notice has to name that number rather
  // than the default the other path applies.
  const Repo repo = repo_with(55);
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"--oneline"},
           {"--pretty=format:%h %s"},
           {"--format=%h %s"},
       }) {
    const rtk::Output out = rtk_log(repo.path, repo.home, shape);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    EXPECT_EQ(rtk::str::lines(stdout_).size(), 50u)
        << debug_strings(shape) << ": " << rtk::str::debug(stdout_);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, "[rtk] capped at 50 commits"))
        << debug_strings(shape) << ": " << rtk::str::debug(stderr_);
  }

  // Exactly the cap is not more than the cap; one past it is. `--skip` sizes the remaining
  // walk without a second repository, and RTK's own skip has to absorb the user's for the
  // probe to land on the right commit.
  const rtk::Output skip5 = rtk_log(repo.path, repo.home, {"--oneline", "--skip=5"});
  const std::string skip5_stderr = rtk::str::from_utf8_lossy(skip5.stderr_);
  EXPECT_FALSE(rtk::str::contains(skip5_stderr, "[rtk]"))
      << "fifty commits left: " << rtk::str::debug(skip5_stderr);

  const rtk::Output skip4 = rtk_log(repo.path, repo.home, {"--oneline", "--skip=4"});
  const std::string skip4_stderr = rtk::str::from_utf8_lossy(skip4.stderr_);
  EXPECT_TRUE(rtk::str::contains(skip4_stderr, "[rtk] capped at 50 commits"))
      << "fifty-one commits left: " << rtk::str::debug(skip4_stderr);
}

TEST(git_log_cap_notice, a_short_filtered_walk_says_nothing) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const Repo repo = repo_with(3);
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{{}, {"--oneline"}}) {
    const rtk::Output out = rtk_log(repo.path, repo.home, shape);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
        << fmt::format("three commits, nothing cut, but `git log {}` said {}",
                       rtk::str::join(shape, " "), rtk::str::debug(stderr_));
  }

  const Repo exact = repo_with(10);
  const rtk::Output exact_out = rtk_log(exact.path, exact.home, {});
  const std::string exact_stderr = rtk::str::from_utf8_lossy(exact_out.stderr_);
  EXPECT_FALSE(rtk::str::contains(exact_stderr, "[rtk]"))
      << "ten commits, cap of ten: " << rtk::str::debug(exact_stderr);

  const Repo over = repo_with(11);
  const rtk::Output over_out = rtk_log(over.path, over.home, {});
  const std::string over_stderr = rtk::str::from_utf8_lossy(over_out.stderr_);
  EXPECT_TRUE(rtk::str::contains(over_stderr, NOTICE))
      << "eleven commits, cap of ten: " << rtk::str::debug(over_stderr);
}

TEST(git_log_cap_notice, a_user_count_on_the_filtered_walk_says_nothing) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The user asked for that many and got them, so nothing was taken from them.
  const Repo repo = repo_with(25);
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"-n", "20"},
           {"-20"},
           {"--max-count=20"},
           {"--oneline", "-n", "20"},
       }) {
    const rtk::Output out = rtk_log(repo.path, repo.home, shape);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
        << "cap notice on a walk the user counted " << debug_strings(shape) << ": "
        << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, a_revision_range_is_capped_on_the_filtered_path_and_says_so) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // A range leaves the raw-shape path uncapped, so it carries no notice there. This path
  // caps it all the same, and twenty commits asked for coming back as ten is exactly the
  // truncation the notice exists to report.
  const Repo repo = repo_with(25);

  const rtk::Output out = rtk_log(repo.path, repo.home, {"HEAD~20..HEAD"});
  ASSERT_TRUE(out.status.success()) << "rtk git log HEAD~20..HEAD failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(filtered_entries(stdout_), 10u) << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << rtk::str::debug(stderr_);

  // A range the cap does not reach stays silent.
  const rtk::Output short_out = rtk_log(repo.path, repo.home, {"HEAD~5..HEAD"});
  const std::string short_stderr = rtk::str::from_utf8_lossy(short_out.stderr_);
  EXPECT_FALSE(rtk::str::contains(short_stderr, "[rtk]"))
      << "five commits: " << rtk::str::debug(short_stderr);
}

TEST(git_log_cap_notice, a_skipped_pickaxe_walk_that_returned_everything_says_nothing) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The count of a diff-based filter starts where the user's `--skip` left off, so a walk
  // that printed every commit it selected says nothing.
  // Exactly the cap left after the skip, so the printed run settles nothing.
  const Repo repo = repo_with_a_needle(15, 15);
  EXPECT_EQ(native_commit_count(repo, {"-G", "NEEDLE", "--skip=5"}), 10u);
  EXPECT_EQ(native_commit_count(repo, {"-G", "NEEDLE", "--skip=1"}), 14u);

  // The default format is fetched one commit past the cap, so the run itself answers.
  // `--reverse` is not fetched that way, so the counting probe has to answer, and it has to
  // start its count where the skip left off.
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{{}, {"--reverse"}}) {
    const auto args = [&shape](std::string_view skip) {
      std::vector<std::string_view> out = {"-G", "NEEDLE", skip};
      out.insert(out.end(), shape.begin(), shape.end());
      return out;
    };
    const rtk::Output out = rtk_log(repo.path, repo.home, args("--skip=5"));
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    EXPECT_EQ(filtered_entries(stdout_), 10u)
        << debug_strings(shape) << ": " << rtk::str::debug(stdout_);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
        << debug_strings(shape) << ": all ten selected commits were shown: "
        << rtk::str::debug(stderr_);

    // And still loud when the skip leaves more than the cap.
    const rtk::Output over = rtk_log(repo.path, repo.home, args("--skip=1"));
    const std::string over_stderr = rtk::str::from_utf8_lossy(over.stderr_);
    EXPECT_TRUE(rtk::str::contains(over_stderr, NOTICE))
        << debug_strings(shape) << ": fourteen selected: " << rtk::str::debug(over_stderr);
  }
}

TEST(git_log_cap_notice, merges_rtk_drops_are_not_counted_as_a_cut) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The filtered path adds `--no-merges` of its own, so a cap is measured on the walk it
  // ran: eleven ordinary commits among merges are more than the cap, ten are not.
  // Exactly the cap in ordinary commits, nearly twice that overall.
  const Repo repo = merge_heavy_repo(9);
  EXPECT_EQ(native_commit_count(repo, {}), 19u);
  EXPECT_EQ(native_commit_count(repo, {"--no-merges"}), 10u);
  const Repo wide = merge_heavy_repo(10);
  EXPECT_EQ(native_commit_count(wide, {"--no-merges"}), 11u);

  // The default format is fetched one commit past the cap, so the run itself answers.
  // `--reverse` is not fetched that way, so the probe has to answer about the walk RTK ran,
  // which means carrying RTK's `--no-merges`.
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{{}, {"--reverse"}}) {
    const rtk::Output out = rtk_log(repo.path, repo.home, shape);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    EXPECT_EQ(filtered_entries(stdout_), 10u)
        << debug_strings(shape) << ": " << rtk::str::debug(stdout_);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
        << debug_strings(shape) << ": ten commits shown of ten selected: "
        << rtk::str::debug(stderr_);

    const rtk::Output wide_out = rtk_log(wide.path, wide.home, shape);
    const std::string wide_stderr = rtk::str::from_utf8_lossy(wide_out.stderr_);
    EXPECT_TRUE(rtk::str::contains(wide_stderr, NOTICE))
        << debug_strings(shape) << ": eleven ordinary commits: " << rtk::str::debug(wide_stderr);

    // A user who asks for merges gets RTK's `--no-merges` withheld, and then the wider
    // walk is the right one to ask about.
    std::vector<std::string_view> merges = {"--merges"};
    merges.insert(merges.end(), shape.begin(), shape.end());
    const rtk::Output merges_out = rtk_log(wide.path, wide.home, merges);
    const std::string merges_stderr = rtk::str::from_utf8_lossy(merges_out.stderr_);
    EXPECT_FALSE(rtk::str::contains(merges_stderr, "[rtk]"))
        << debug_strings(shape) << ": ten merges, cap of ten: " << rtk::str::debug(merges_stderr);
  }
}

namespace {

/// What git prints for `args` on this repository, in the environment the rtk child gets.
std::string git_stdout(const Repo& repo, const std::vector<std::string_view>& args) {
  rtk::Command cmd("git");
  cmd.arg("-C").arg(repo.path.as_str()).args(args);
  isolate(cmd, repo.home);
  const rtk::Output out = cmd.output().expect("run git");
  if (!out.status.success()) rtk::panic(fmt::format("git {} failed", debug_strings(args)));
  return out.stdout_;
}

rtk::PathBuf recall_db(const Repo& repo);

/// `rtk git log <args>` with the recall store pinned to this repository's own directory, so
/// the test can tell whether the run wrote one, and `extra` set on the child.
rtk::Output rtk_log_with_recall_in(const Repo& repo, const std::vector<std::string_view>& args,
                                   const std::vector<std::pair<std::string_view, std::string_view>>& extra) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("git").arg("log").args(args).current_dir(repo.path.as_str());
  isolate(cmd, repo.home);
  cmd.env("RTK_RECALL_DB", recall_db(repo).as_str());
  for (const auto& [key, value] : extra) {
    cmd.env(std::string(key), std::string(value));
  }
  return cmd.output().expect("run rtk git log");
}

rtk::PathBuf recall_db(const Repo& repo) { return repo.home.join(rtk::Path("recall.db")); }

/// `rtk recall <args>` against the store [`rtk_log_with_recall_in`] wrote.
rtk::Output rtk_recall(const Repo& repo, const std::vector<std::string_view>& args) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("recall").args(args).current_dir(repo.path.as_str());
  isolate(cmd, repo.home);
  cmd.env("RTK_RECALL_DB", recall_db(repo).as_str());
  return cmd.output().expect("run rtk recall");
}

/// Splits `[+N hidden: rtk recall <id>]` into N and the id.
std::pair<size_t, std::string> parse_recall_hint(sv line) {
  const std::optional<sv> after_prefix = rtk::str::strip_prefix(line, "[+");
  const std::optional<sv> inner =
      after_prefix ? rtk::str::strip_suffix(*after_prefix, ']') : std::nullopt;
  if (!inner) rtk::panic(fmt::format("not a recall hint: {}", rtk::str::debug(line)));
  const std::optional<std::pair<sv, sv>> parts =
      rtk::str::split_once(*inner, " hidden: rtk recall ");
  if (!parts) rtk::panic(fmt::format("not a recall hint: {}", rtk::str::debug(line)));
  const std::optional<size_t> hidden = rtk::str::parse<size_t>(parts->first);
  return {rtk::expect(hidden, "hidden count"), std::string(parts->second)};
}

/// A line as the filtered path shows it under a format the user chose: cut to 80 characters.
std::string shown_form(sv line) {
  if (rtk::str::char_count(line) > 80) {
    const std::string head = rtk::str::take_chars(line, 77);
    return fmt::format("{}...", head);
  }
  return std::string(line);
}

}  // namespace

TEST(git_log_cap_notice, a_multi_line_user_format_hands_back_the_lines_it_cut_through_recall) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // RTK cannot find the commit boundaries in a shape it did not choose, so it caps lines,
  // and a `--pretty` that spends several lines on a commit loses commits well before the
  // fiftieth. RTK holds every line it drops, so the hint points at them instead of at a
  // second run of git. What recall returns is what the log would have shown: the same
  // lines, cut to the same width.
  const Repo repo =
      repo_with_subjects(25, [](size_t i) { return fmt::format("commit {}: {}", i, rtk::str::repeat("long subject ", 8)); });
  for (sv shape : {"--pretty=full", "--pretty=medium", "--format=%H%n%s%n%an"}) {
    const std::vector<std::string_view> git_args = {"log", "-50", "--no-merges", shape};
    const std::string raw = git_stdout(repo, git_args);
    const std::vector<sv> raw_lines = rtk::str::lines(raw);
    if (std::getenv("RTK_DEBUG_FIXTURE") != nullptr) {
      fmt::print(stderr, "shape={} raw_lines={} raw_len={}\n", shape, raw_lines.size(), raw.size());
      for (size_t i = 50; i < raw_lines.size() && i < 58; ++i) {
        fmt::print(stderr, "  [{}] chars={} {}\n", i, rtk::str::char_count(raw_lines[i]),
                   rtk::str::debug(raw_lines[i]));
      }
    }
    ASSERT_TRUE(raw_lines.size() > 50) << shape << ": the walk must pass the cap";
    ASSERT_TRUE(std::any_of(raw_lines.begin() + 50, raw_lines.end(),
                            [](sv l) { return rtk::str::char_count(l) > 80; }))
        << shape << ": the hidden tail must hold a line the display would cut";
    std::vector<std::string> shown;
    for (sv l : raw_lines) shown.push_back(shown_form(l));

    const rtk::Output out = rtk_log_with_recall_in(repo, {shape}, {});
    ASSERT_TRUE(out.status.success()) << "rtk git log " << shape << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    const std::vector<sv> lines = rtk::str::lines(stdout_);
    ASSERT_EQ(lines.size(), 51u) << shape << ": fifty lines and the hint";
    EXPECT_TRUE(std::equal(lines.begin(), lines.begin() + 50, shown.begin(), shown.begin() + 50))
        << shape << ": shown lines";
    const auto [hidden, id] = parse_recall_hint(lines[50]);
    EXPECT_EQ(hidden, raw_lines.size() - 50) << shape << ": hidden count";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::trim(stderr_).empty())
        << shape << ": the hint is the whole announcement, got " << rtk::str::debug(stderr_);

    // Recall returns the lines the log did not print, in the form it prints them, and
    // `--full` the whole walk in that form.
    const rtk::Output hidden_tail = rtk_recall(repo, {id});
    ASSERT_TRUE(hidden_tail.status.success()) << shape << ": rtk recall failed";
    {
      std::vector<sv> tail_lines;
      for (size_t i = 50; i < shown.size(); ++i) tail_lines.push_back(shown[i]);
      EXPECT_EQ(rtk::str::trim_end(rtk::str::from_utf8_lossy(hidden_tail.stdout_)),
                rtk::str::join(tail_lines, "\n"))
          << shape << ": recalled tail";
    }
    const rtk::Output whole = rtk_recall(repo, {id, "--full"});
    {
      std::vector<sv> all_shown;
      for (const std::string& s : shown) all_shown.push_back(s);
      EXPECT_EQ(rtk::str::trim_end(rtk::str::from_utf8_lossy(whole.stdout_)),
                rtk::str::join(all_shown, "\n"))
          << shape << ": recalled walk";
    }
  }
}

TEST(git_log_cap_notice, a_multi_line_cut_also_names_the_commits_past_the_ones_git_was_asked_for) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Recall holds the lines of the fifty commits git returned, and nothing of the ten past
  // them, so those still get the commit notice beside the hint. Within fifty commits the
  // hint is the whole announcement.
  for (const auto& [commits, owed] :
       std::vector<std::pair<size_t, bool>>{{60, true}, {30, false}}) {
    const Repo repo = repo_with(commits);
    const rtk::Output out = rtk_log(repo.path, repo.home, {"--pretty=full"});
    ASSERT_TRUE(out.status.success()) << "rtk git log failed on " << commits;
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    const std::vector<sv> out_lines = rtk::str::lines(stdout_);
    (void)parse_recall_hint(out_lines.empty() ? sv() : out_lines.back());
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_EQ(rtk::str::contains(stderr_, "[rtk] capped at 50 commits"), owed)
        << commits << " commits: " << rtk::str::debug(stderr_);
    if (!owed) {
      EXPECT_TRUE(rtk::str::trim(stderr_).empty())
          << commits << " commits: " << rtk::str::debug(stderr_);
    }
  }
}

namespace {

/// The directory holding the first `git` on `PATH`, so a wrapper placed ahead of it can run
/// the real one.
rtk::PathBuf real_git() {
  for (const std::string& dir : split_paths(path_var())) {
    const rtk::PathBuf candidate = rtk::PathBuf(dir).join(rtk::Path("git"));
    if (candidate.is_file()) return candidate;
  }
  rtk::panic("git on PATH");
}

/// `rtk git log <args>` with `stub` ahead of everything else on `PATH`.
rtk::Output rtk_log_with_stub(const Repo& repo, const rtk::Path& stub,
                              const std::vector<std::string_view>& args,
                              const std::vector<std::pair<std::string_view, std::string_view>>& extra) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("git").arg("log").args(args).current_dir(repo.path.as_str());
  isolate(cmd, repo.home);
  cmd.env("RTK_RECALL_DB", recall_db(repo).as_str());
  const std::vector<std::string> dirs = [&stub] {
    std::vector<std::string> all = {stub.to_string_lossy()};
    for (const std::string& d : split_paths(path_var())) all.push_back(d);
    return all;
  }();
  cmd.env("PATH", rtk::str::join(dirs, ":"));
  for (const auto& [key, value] : extra) {
    cmd.env(std::string(key), std::string(value));
  }
  return cmd.output().expect("run rtk git log");
}

/// Writes an executable `git` into `dir` that runs `body`.
void stub_git(const rtk::Path& dir, sv body) {
  const rtk::Path path = dir.join(rtk::Path("git"));
  rtk::fs::write(path, fmt::format("#!/bin/sh\n{}\n", body)).expect("write stub git");
  rtk::fs::set_permissions(path, 0755).expect("chmod");
}

/// [`rtk_log_counting_walks_with`] through a `git` whose calls run the shell line `git`.
std::pair<rtk::Output, size_t> rtk_log_counting_walks_through(
    const Repo& repo, const std::vector<std::string_view>& args,
    const std::vector<std::pair<std::string_view, std::string_view>>& extra, sv git);

/// [`rtk_log_counting_walks`] with `extra` set in rtk's environment.
std::pair<rtk::Output, size_t> rtk_log_counting_walks_with(
    const Repo& repo, const std::vector<std::string_view>& args,
    const std::vector<std::pair<std::string_view, std::string_view>>& extra) {
  const std::string git = fmt::format("exec {} \"$@\"", real_git().display());
  return rtk_log_counting_walks_through(repo, args, extra, git);
}

/// `rtk git log <args>` through a `git` that records its calls, and how many of them were a
/// `log`.
std::pair<rtk::Output, size_t> rtk_log_counting_walks(const Repo& repo,
                                                      const std::vector<std::string_view>& args) {
  return rtk_log_counting_walks_with(repo, args, {});
}

std::pair<rtk::Output, size_t> rtk_log_counting_walks_through(
    const Repo& repo, const std::vector<std::string_view>& args,
    const std::vector<std::pair<std::string_view, std::string_view>>& extra, sv git) {
  TempDir stub = rtk::test::tempdir();
  const rtk::PathBuf calls = stub.path().join(rtk::Path("calls.log"));
  stub_git(stub.path(), fmt::format("echo \"$@\" >> {}\n{}", calls.display(), git));
  const rtk::Output out = rtk_log_with_stub(repo, stub.path(), args, extra);
  // The log outlives the views `lines` hands out; as a temporary of the range-for it was
  // destroyed before the first line was looked at, which lost one walk every time.
  const std::string log = rtk::fs::read_to_string(calls).expect("calls log");
  size_t walks = 0;
  for (sv call : rtk::str::lines(log)) {
    const std::vector<sv> words = rtk::str::split(call, ' ');
    if (std::any_of(words.begin(), words.end(), [](sv arg) { return arg == "log"; })) ++walks;
  }
  return {out, walks};
}

}  // namespace

TEST(git_log_cap_notice, a_cut_that_hides_less_than_its_hint_prints_what_git_printed) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Git's own output costs fewer tokens than the lines shown with the hint that would name
  // the rest, so it wins: every line is shown and nothing is left to recall. The commits
  // past the fifty git returned are still announced. The guard weighs tokens and a tie
  // keeps the hint, so each case hides a token or more less than the hint: the oldest of nine
  // `--pretty=full` commits has a one-letter subject, and only the newest of the sixty
  // commits carries a body, so the first fifty print fifty-two lines.
  const auto short_last = [](size_t i) {
    return i == 0 ? std::string("c") : fmt::format("commit {}", i);
  };
  const auto with_body = [](size_t i) {
    if (i == 59) return std::vector<std::string>{fmt::format("commit {}", i), "body"};
    return std::vector<std::string>{fmt::format("commit {}", i)};
  };
  struct Case {
    Repo repo;
    std::vector<std::string_view> args;
    std::string notice;
  };
  std::vector<Case> cases;
  cases.push_back({repo_with_subjects(9, short_last), {"--pretty=full"}, ""});
  cases.push_back({repo_with(26), {"--format=%h%n%h"}, ""});
  cases.push_back({repo_with_messages(60, with_body),
                   {"--format=%h%n%-b"},
                   "[rtk] capped at 50 commits; pass -n <count> for more"});
  std::vector<std::string> mismatches;
  for (const Case& c : cases) {
    const rtk::Output out = rtk_log(c.repo.path, c.repo.home, c.args);
    ASSERT_TRUE(out.status.success())
        << debug_strings(c.args) << ": rtk git log failed";
    std::vector<std::string_view> git_args = {"log", "-50", "--no-merges"};
    git_args.insert(git_args.end(), c.args.begin(), c.args.end());
    const std::string native = git_stdout(c.repo, git_args);
    ASSERT_TRUE(rtk::str::lines(native).size() > 50)
        << debug_strings(c.args) << ": the walk must run past the line cap";
    // Every case is checked before the test fails, so a failure names all the shapes it
    // reaches rather than the first.
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    if (stdout_ != native) {
      mismatches.push_back(fmt::format("{}: stdout {}", debug_strings(c.args), rtk::str::debug(stdout_)));
    }
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    if (rtk::str::trim(stderr_) != c.notice) {
      mismatches.push_back(fmt::format("{}: stderr {}", debug_strings(c.args), rtk::str::debug(stderr_)));
    }
  }
  EXPECT_TRUE(mismatches.empty()) << debug_multiline(mismatches);
}

TEST(git_log_cap_notice, a_blank_last_shown_line_stays_above_the_hint) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `%h%n%b` on commits without a body prints a hash and a blank line for each, so the
  // fiftieth line is blank. It is shown, and the hint follows it on a line of its own.
  const Repo repo = repo_with(60);
  const rtk::Output out = rtk_log(repo.path, repo.home, {"--format=%h%n%b"});
  ASSERT_TRUE(out.status.success()) << "rtk git log failed";
  const std::string native = git_stdout(repo, {"log", "-50", "--no-merges", "--format=%h%n%b"});
  std::vector<sv> shown = rtk::str::lines(native);
  if (shown.size() > 50) shown.resize(50);
  ASSERT_EQ(shown.size(), 50u);
  EXPECT_EQ(shown.back(), "") << "the fiftieth line must be blank";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  const std::optional<std::pair<sv, sv>> split =
      rtk::str::rsplit_once(rtk::str::trim_end_matches(stdout_, '\n'), '\n');
  ASSERT_TRUE(split.has_value()) << "lines then a hint";
  EXPECT_EQ(split->first, rtk::str::join(shown, "\n"));
  (void)parse_recall_hint(split->second);
}

TEST(git_log_cap_notice, a_stored_multi_line_cut_asks_git_whether_the_history_goes_on) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The lines cannot say where the commits end, so a cut that is stored, for recall or in
  // tee mode, costs a second walk to learn whether the history went on past the fifty
  // commits git returned. With recall off the lines notice already sends the agent back to
  // git with `-n`, and no second walk is made.
  const Repo repo = repo_with(60);
  const auto check = [&repo](std::string_view mode,
                             const std::vector<std::pair<std::string_view, std::string_view>>& extra,
                             sv hint, sv notice, size_t owed) {
    const auto [out, walks] = rtk_log_counting_walks_with(repo, {"--pretty=full"}, extra);
    ASSERT_TRUE(out.status.success()) << mode << ": rtk git log failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    const std::vector<sv> lines = rtk::str::lines(stdout_);
    const sv last = lines.empty() ? sv() : lines.back();
    const bool hinted =
        hint.empty() ? !rtk::str::starts_with(last, "[") : rtk::str::starts_with(last, hint);
    EXPECT_TRUE(hinted) << mode << ": " << rtk::str::debug(last);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_EQ(rtk::str::trim(stderr_), fmt::format("{}; pass -n <count> for more", notice))
        << mode;
    EXPECT_EQ(walks, owed) << mode << ": the history was walked " << walks << " times";
  };
  check("recall", {}, "[+", "[rtk] capped at 50 commits", 2);
  check("recall off", {{"RTK_RECALL", "0"}}, "", "[rtk] capped at 50 lines", 1);

  // macOS reads the configuration from `Library` whatever `XDG_CONFIG_HOME` says, so tee
  // mode is configured only once the other modes have run.
  const rtk::PathBuf xdg = repo.home.join(rtk::Path(".config"));
  for (const rtk::PathBuf& config_dir :
       std::vector<rtk::PathBuf>{xdg.join(rtk::Path("rtk")),
                                 repo.home.join(rtk::Path("Library/Application Support/rtk"))}) {
    rtk::fs::create_dir_all(config_dir).expect("mkdir config dir");
    rtk::fs::write(config_dir.join(rtk::Path("config.toml")), "[retriever]\nmode = \"tee\"\n")
        .expect("write config");
  }
  const rtk::PathBuf tee_dir = repo.home.join(rtk::Path("tee"));
  const std::string xdg_text = rtk::expect(xdg.to_str(), "utf-8 path");
  const std::string tee_text = rtk::expect(tee_dir.to_str(), "utf-8 path");
  const std::vector<std::pair<std::string_view, std::string_view>> tee_env = {
      {"XDG_CONFIG_HOME", xdg_text}, {"RTK_TEE_DIR", tee_text}};
  check("tee", tee_env, "[see remaining: tail -n +", "[rtk] capped at 50 commits", 2);
}

TEST(git_log_cap_notice, a_oneline_run_a_flag_adds_lines_to_keeps_out_the_commit_past_the_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // A run with lines that are not a commit's cannot be cut at its commits, so nothing of a
  // commit past the fifty may reach what recall stores, and the stored cut asks git whether
  // the history goes on. `--notes` puts a commit's notes under it and is known from the
  // arguments, so git is asked for fifty straight away. A flag RTK does not know of, played
  // here by a `git` that prints a line of its own under each one, shows only in the run,
  // so the fifty-one asked for are set aside and git is asked again for fifty. Newest
  // first, so at `--skip=9` the fifty fetched are 50 down to 1 and commit 0 is the one past
  // them. Every commit has a note, which `--oneline` prints only when asked.
  const Repo repo = repo_with(60);
  for (size_t back = 0; back < 60; ++back) {
    git_ok(repo.path, repo.home, {"notes", "add", "-m", "noted", fmt::format("HEAD~{}", back)});
  }
  const rtk::PathBuf real = real_git();
  const std::string adds_lines = fmt::format(
      "case \" $* \" in\n  *\" --oneline \"*) {} \"$@\" | awk '{{ print; print \"    added\" }}' ;;\n"
      "  *) exec {} \"$@\" ;;\nesac",
      real.display(), real.display());
  const std::string plain = fmt::format("exec {} \"$@\"", real.display());
  for (const auto& [flags, git, owed_walks] :
       std::vector<std::tuple<std::vector<std::string_view>, std::string, size_t>>{
           {{"--notes"}, plain, 2},
           {{}, adds_lines, 3},
       }) {
    for (const auto& [skip, owed] :
         std::vector<std::pair<std::string_view, bool>>{{"--skip=9", true}, {"--skip=10", false}}) {
      std::vector<std::string_view> args = {"--oneline", skip};
      args.insert(args.end(), flags.begin(), flags.end());
      const auto [out, walks] = rtk_log_counting_walks_through(repo, args, {}, git);
      ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(args) << " failed";
      const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
      const std::vector<sv> lines = rtk::str::lines(stdout_);
      const auto [_, id] = parse_recall_hint(lines.empty() ? sv() : lines.back());
      const rtk::Output recalled_out = rtk_recall(repo, {id, "--full"});
      ASSERT_TRUE(recalled_out.status.success()) << debug_strings(args) << ": rtk recall failed";
      const std::string recalled = rtk::str::from_utf8_lossy(recalled_out.stdout_);
      // One `lines` for both ends of the range: `recalled.lines()` is a lazy iterator in Rust,
      // begun again per call, while each call here builds a vector of its own -- and the
      // second one's views outlive nothing, so a begin from one and an end from the other
      // walked off the first vector.
      const std::vector<sv> recalled_lines = rtk::str::lines(recalled);
      const sv last_fetched = owed ? " commit 1" : " commit 0";
      EXPECT_TRUE(std::any_of(recalled_lines.begin(), recalled_lines.end(),
                              [last_fetched](sv line) {
                                return rtk::str::ends_with(line, last_fetched);
                              }))
          << debug_strings(args) << ": " << rtk::str::debug(recalled);
      if (owed) {
        EXPECT_FALSE(std::any_of(recalled_lines.begin(), recalled_lines.end(),
                                 [](sv line) { return rtk::str::ends_with(line, " commit 0"); }))
            << debug_strings(args) << ": " << rtk::str::debug(recalled);
      }
      const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
      EXPECT_EQ(rtk::str::contains(stderr_, "[rtk] capped at 50 commits"), owed)
          << debug_strings(args) << ": " << rtk::str::debug(stderr_);
      EXPECT_EQ(walks, owed_walks)
          << debug_strings(args) << ": the history was walked " << walks << " times";
    }
  }
}

TEST(git_log_cap_notice, a_oneline_walk_answers_the_cap_from_its_own_run) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // One line to a commit, so git is asked for fifty-one and the fifty-first line is the
  // whole answer: no second walk on either side of the cap, and the extra commit is not
  // shown. The full object names of `--pretty=oneline` and the side marks of `--left-right`
  // are read the same way. Newest first, so the commits shown are 59 down to 10 without a
  // skip.
  const Repo repo = repo_with(60);
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"--oneline"},
           {"--pretty=oneline"},
           {"--oneline", "--left-right"},
       }) {
    for (const auto& [skip, owed] :
         std::vector<std::pair<std::string_view, bool>>{
             {"--skip=10", false},
             {"--skip=9", true},
             {"--skip=0", true},
         }) {
      std::vector<std::string_view> args(shape);
      args.push_back(skip);
      const auto [out, walks] = rtk_log_counting_walks(repo, args);
      ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(args) << " failed";
      const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
      EXPECT_EQ(rtk::str::lines(stdout_).size(), 50u)
          << debug_strings(args) << ": " << rtk::str::debug(stdout_);
      const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
      EXPECT_EQ(rtk::str::contains(stderr_, "[rtk] capped at 50 commits"), owed)
          << debug_strings(args) << ": " << rtk::str::debug(stderr_);
      EXPECT_EQ(walks, 1u) << debug_strings(args) << ": the history was walked " << walks
                           << " times";
    }
  }
  const auto [out, _] = rtk_log_counting_walks(repo, {"--oneline"});
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  const std::vector<sv> lines = rtk::str::lines(stdout_);
  EXPECT_TRUE(!lines.empty() && rtk::str::ends_with(lines.back(), " commit 10"))
      << rtk::str::debug(stdout_);
}

TEST(git_log_cap_notice, a_walk_one_short_of_the_cap_is_settled_without_asking_git_again) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Forty-nine commits, each closed by a newline, are forty-nine and not fifty: the run
  // ended before the cap could bite, and the separator count says so.
  const Repo repo = repo_with(60);
  constexpr sv shape = "--pretty=tformat:%h %s";
  const auto [out, walks] = rtk_log_counting_walks(repo, {shape, "--skip=11"});
  ASSERT_TRUE(out.status.success()) << "rtk git log " << shape << " failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(rtk::str::lines(stdout_).size(), 49u) << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::trim(stderr_).empty()) << rtk::str::debug(stderr_);
  EXPECT_EQ(walks, 1u) << "the history was walked " << walks << " times";

  // At the cap the separators cannot say, and git is asked: no notice at fifty, one at fifty-one.
  for (const auto& [skip, owed] :
       std::vector<std::pair<std::string_view, bool>>{{"--skip=10", false}, {"--skip=9", true}}) {
    const auto [cap_out, _] = rtk_log_counting_walks(repo, {shape, skip});
    const std::string cap_stderr = rtk::str::from_utf8_lossy(cap_out.stderr_);
    EXPECT_EQ(rtk::str::contains(cap_stderr, "[rtk] capped at 50 commits"), owed)
        << skip << ": " << rtk::str::debug(cap_stderr);
  }
}

TEST(git_log_cap_notice, a_built_in_format_that_closes_each_commit_is_settled_like_tformat) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--pretty=reference` is one line per commit, each ended by a newline: forty-nine commits
  // are forty-nine and the run says so, where treating the newline as a separator would
  // read them as fifty and ask git.
  const Repo repo = repo_with(60);
  for (sv shape : {"--pretty=reference", "--oneline"}) {
    const auto [out, walks] = rtk_log_counting_walks(repo, {shape, "--skip=11"});
    ASSERT_TRUE(out.status.success()) << "rtk git log " << shape << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    EXPECT_EQ(rtk::str::lines(stdout_).size(), 49u) << shape << ": " << rtk::str::debug(stdout_);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::trim(stderr_).empty()) << shape << ": " << rtk::str::debug(stderr_);
    EXPECT_EQ(walks, 1u) << shape << ": the history was walked " << walks << " times";
  }
  // At the cap git is asked, and answers.
  for (const auto& [skip, owed] :
       std::vector<std::pair<std::string_view, bool>>{{"--skip=10", false}, {"--skip=9", true}}) {
    const auto [out, _] = rtk_log_counting_walks(repo, {"--pretty=reference", skip});
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_EQ(rtk::str::contains(stderr_, "[rtk] capped at 50 commits"), owed)
        << skip << ": " << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, every_format_git_builds_in_ends_each_commit_with_a_newline) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The classification RTK reads the length of a run by is git's behaviour, so it is checked
  // against git: one commit and three commits of each built-in format end on a newline,
  // while `format:` leaves the last commit open.
  const Repo repo = repo_with(3);
  for (sv name : {"oneline", "short", "medium", "full", "fuller", "reference", "email", "mboxrd",
                  "raw"}) {
    for (sv count : {"-1", "-3"}) {
      const std::string walk =
          git_stdout(repo, {"log", count, fmt::format("--pretty={}", name)});
      EXPECT_TRUE(rtk::str::ends_with(walk, '\n'))
          << name << " " << count << ": " << rtk::str::debug(walk);
    }
  }
  const std::string open = git_stdout(repo, {"log", "-3", "--pretty=format:%h"});
  EXPECT_FALSE(rtk::str::ends_with(open, '\n')) << rtk::str::debug(open);
  const std::string closed = git_stdout(repo, {"log", "-3", "--pretty=tformat:%h"});
  EXPECT_TRUE(rtk::str::ends_with(closed, '\n')) << rtk::str::debug(closed);
}

TEST(git_log_cap_notice, in_tee_mode_the_hint_names_the_file_and_the_line_after_the_fiftieth) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The hint is `tail -n +<first hidden line>`: the file holds the whole walk in the form
  // the log shows it, so the fifty printed lines come first and the hidden ones from line 51.
  const Repo repo =
      repo_with_subjects(25, [](size_t i) { return fmt::format("commit {}: {}", i, rtk::str::repeat("long subject ", 8)); });
  const rtk::PathBuf tee_dir = repo.home.join(rtk::Path("tee"));
  for (const rtk::PathBuf& config_dir :
       std::vector<rtk::PathBuf>{repo.home.join(rtk::Path(".config")).join(rtk::Path("rtk")),
                                 repo.home.join(rtk::Path("Library/Application Support/rtk"))}) {
    rtk::fs::create_dir_all(config_dir).expect("mkdir config dir");
    rtk::fs::write(config_dir.join(rtk::Path("config.toml")), "[retriever]\nmode = \"tee\"\n")
        .expect("write config");
  }
  const rtk::PathBuf xdg = repo.home.join(rtk::Path(".config"));
  const std::string xdg_text = rtk::expect(xdg.to_str(), "utf-8 path");
  const std::string tee_text = rtk::expect(tee_dir.to_str(), "utf-8 path");
  for (sv shape : {"--pretty=full", "--format=%H%n%s%n%an"}) {
    (void)rtk::fs::remove_dir_all(tee_dir);
    const std::string raw = git_stdout(repo, {"log", "-50", "--no-merges", shape});
    std::vector<std::string> shown;
    for (sv l : rtk::str::lines(raw)) shown.push_back(shown_form(l));
    ASSERT_TRUE(shown.size() > 50) << shape << ": the walk must pass the cap";

    const std::vector<std::pair<std::string_view, std::string_view>> env = {
        {"XDG_CONFIG_HOME", xdg_text}, {"RTK_TEE_DIR", tee_text}};
    const rtk::Output out = rtk_log_with_recall_in(repo, {shape}, env);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << shape << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    const std::vector<sv> lines = rtk::str::lines(stdout_);
    ASSERT_EQ(lines.size(), 51u) << shape << ": fifty lines and the hint";
    EXPECT_TRUE(std::equal(lines.begin(), lines.begin() + 50, shown.begin(), shown.begin() + 50))
        << shape << ": shown lines";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::trim(stderr_).empty())
        << shape << ": the hint is the whole announcement, got " << rtk::str::debug(stderr_);

    const std::optional<sv> after_prefix =
        rtk::str::strip_prefix(lines[50], "[see remaining: tail -n +");
    const std::optional<sv> inner = after_prefix ? rtk::str::strip_suffix(*after_prefix, ']')
                                                : std::nullopt;
    const std::optional<std::pair<sv, sv>> parts =
        inner ? rtk::str::split_once(*inner, ' ') : std::nullopt;
    if (!parts) rtk::panic(fmt::format("{}: not a tee hint: {}", shape, rtk::str::debug(lines[50])));
    const size_t first = rtk::expect(rtk::str::parse<size_t>(parts->first), "the line `tail` starts from");
    const std::string path(parts->second);
    const std::vector<rtk::fs::DirEntry> entries = rtk::fs::read_dir(tee_dir).expect("the tee directory");
    std::vector<rtk::PathBuf> files;
    for (const rtk::fs::DirEntry& entry : entries) files.push_back(entry.path);
    ASSERT_EQ(files.size(), 1u) << shape;
    const std::string name = rtk::expect(files[0].file_name(), "name");
    EXPECT_TRUE(rtk::str::ends_with(path, name)) << shape << ": " << path << " is not " << name;

    const std::string stored_text = rtk::fs::read_to_string(files[0]).expect("read the tee file");
    const std::vector<sv> stored = rtk::str::lines(stored_text);
    EXPECT_TRUE(std::equal(stored.begin(), stored.begin() + 50, shown.begin(), shown.begin() + 50))
        << shape << ": the printed lines";
    EXPECT_TRUE(std::equal(stored.begin() + static_cast<std::ptrdiff_t>(first - 1), stored.end(),
                           shown.begin() + 50, shown.end()))
        << shape << ": from line " << first << ", which is where `tail` starts";
  }
}

TEST(git_log_cap_notice, a_multi_line_user_format_with_recall_off_says_so_in_lines) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Recall is off, so nothing stores the lines and the only way back to them is git, with
  // the count set aside.
  const Repo repo = repo_with(25);
  for (sv shape : {"--pretty=full", "--pretty=medium", "--format=%H%n%s%n%an"}) {
    const rtk::Output out = rtk_log_with_recall_in(repo, {shape}, {{"RTK_RECALL", "0"}});
    ASSERT_TRUE(out.status.success()) << "rtk git log " << shape << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    EXPECT_EQ(rtk::str::lines(stdout_).size(), 50u) << shape << ": " << rtk::str::debug(stdout_);
    EXPECT_FALSE(rtk::str::contains(stdout_, "rtk recall")) << shape << ": " << rtk::str::debug(stdout_);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, "[rtk] capped at 50 lines; pass -n <count> for more"))
        << shape << ": " << rtk::str::debug(stderr_);
    EXPECT_FALSE(recall_db(repo).exists()) << shape << ": recall is off, nothing may be stored";
  }
}

TEST(git_log_cap_notice, a_multi_line_user_format_the_store_cannot_hold_says_so_in_lines) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Recall is on but the store cannot be written, so there is no hint to give and the
  // lines are as unreachable as with recall off.
  const Repo repo = repo_with(25);
  const rtk::PathBuf blocker = repo.home.join(rtk::Path("blocker"));
  rtk::fs::write(blocker, "a file where the store's directory should be").expect("write");
  const rtk::PathBuf unusable = blocker.join(rtk::Path("recall.db"));
  const rtk::Output out = rtk_log_with_recall_in(
      repo, {"--pretty=full"}, {{"RTK_RECALL_DB", unusable.to_string_lossy()}});
  ASSERT_TRUE(out.status.success()) << "rtk git log failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(rtk::str::lines(stdout_).size(), 50u) << rtk::str::debug(stdout_);
  EXPECT_FALSE(rtk::str::contains(stdout_, "rtk recall")) << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, "[rtk] capped at 50 lines; pass -n <count> for more"))
      << rtk::str::debug(stderr_);
}

namespace {

/// A `git` that answers the cap probe as a walk with a commit past the limit and dies, with
/// `death`, in any other call after printing part of a walk.
void stub_git_dying_mid_walk(const rtk::Path& dir, sv death) {
  stub_git(dir, fmt::format(
                    "case \"$*\" in *--skip=*) echo "
                    "0000000000000000000000000000000000000000; exit 0;; esac\n"
                    "echo 'part of a walk'\n"
                    "echo 'fatal: simulated' >&2\n"
                    "{}",
                    death));
}

}  // namespace

TEST(git_log_cap_notice, a_raw_shape_walk_git_dies_in_owes_no_cap_notice) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // git can print part of a walk and then die. What it printed is the walk of a command git
  // did not carry out, so the cap notice may not sit beside its `fatal:` line, even though a
  // probe asked about the history would say a commit lay past the limit.
  const Repo repo = repo_with(1);
  for (sv death : {"exit 128", "exit 129", "kill -9 $$"}) {
    const TempDir stub = rtk::test::tempdir();
    stub_git_dying_mid_walk(stub.path(), death);
    const rtk::Output out = rtk_log_with_stub(repo, stub.path(), {"-p"}, {});
    EXPECT_FALSE(out.status.success()) << death << ": git's failure is rtk's";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    EXPECT_TRUE(rtk::str::contains(stdout_, "part of a walk")) << death << ": " << rtk::str::debug(stdout_);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "capped at")) << death << ": " << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, a_filtered_walk_git_dies_in_ends_with_gits_error_and_its_code) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The filtered path has always ended a run on a nonzero exit with git's error, before it
  // renders anything: no notice, no recall entry.
  const Repo repo = repo_with(1);
  constexpr sv lines_loop = "i=0; while [ $i -lt 120 ]; do echo \"line $i\"; i=$((i+1)); done";
  for (int32_t code : {128, 129}) {
    for (const std::vector<std::string_view>& shape :
         std::vector<std::vector<std::string_view>>{{}, {"--pretty=full"}}) {
      const TempDir stub = rtk::test::tempdir();
      stub_git(stub.path(),
               fmt::format("{}\necho 'fatal: simulated' >&2\nexit {}", lines_loop, code));
      (void)rtk::fs::remove_file(recall_db(repo));
      const rtk::Output out = rtk_log_with_stub(repo, stub.path(), shape, {});
      EXPECT_EQ(out.status.code(), std::optional<int32_t>(code))
          << debug_strings(shape) << ": git's code";
      const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
      EXPECT_TRUE(rtk::str::contains(stderr_, "fatal: simulated"))
          << debug_strings(shape) << ": " << rtk::str::debug(stderr_);
      EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
          << debug_strings(shape) << ": " << rtk::str::debug(stderr_);
      EXPECT_FALSE(recall_db(repo).exists()) << debug_strings(shape) << ": the recall store";
    }
  }
}

TEST(git_log_cap_notice, a_line_cap_that_took_nothing_stays_silent_and_stores_nothing) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Exactly the cap is not more than the cap: 25 commits of two lines each fill it and
  // lose nothing.
  const Repo repo = repo_with(25);
  const rtk::Output out = rtk_log_with_recall_in(repo, {"--format=%H%n%s"}, {});
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(rtk::str::lines(stdout_).size(), 50u) << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
      << "fifty lines exactly: " << rtk::str::debug(stderr_);
  EXPECT_FALSE(recall_db(repo).exists()) << "nothing was cut, nothing stored";

  // A history the line cap does not reach stays silent.
  const Repo small = repo_with(3);
  const rtk::Output small_out = rtk_log_with_recall_in(small, {"--pretty=full"}, {});
  const std::string small_stdout = rtk::str::from_utf8_lossy(small_out.stdout_);
  EXPECT_FALSE(rtk::str::contains(small_stdout, "rtk recall"))
      << "three commits: " << rtk::str::debug(small_stdout);
  const std::string small_stderr = rtk::str::from_utf8_lossy(small_out.stderr_);
  EXPECT_FALSE(rtk::str::contains(small_stderr, "[rtk]"))
      << "three commits: " << rtk::str::debug(small_stderr);
  EXPECT_FALSE(recall_db(small).exists()) << "nothing was cut, nothing stored";
}

TEST(git_log_cap_notice, an_empty_user_format_is_not_read_as_a_short_walk) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--pretty=format:` prints a commit as no bytes at all, so the printed output is no
  // evidence of how many commits came back: fifty of them are forty-nine newlines, and
  // `--format=` is one. `--format=format:<template>` is the same format as
  // `--pretty=format:<template>`, so a template that renders empty is the same
  // forty-nine. None of them may short-circuit the probe.
  const Repo repo = repo_with(55);
  for (sv shape : {"--pretty=format:", "--format=", "--format=format:", "--format=format:%b"}) {
    const rtk::Output out = rtk_log(repo.path, repo.home, {shape});
    ASSERT_TRUE(out.status.success()) << "rtk git log " << shape << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, "[rtk] capped at 50 commits"))
        << shape << ": " << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, a_filtered_output_file_still_carries_the_notice) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--output=<file>` sends the walk to a file, so RTK's stdout is empty and proves
  // nothing about how many commits came back.
  const Repo repo = repo_with(25);
  const rtk::PathBuf target = repo.path.join(rtk::Path("out.txt"));
  const std::string redirect = fmt::format("--output={}", target.to_string_lossy());

  const rtk::Output out = rtk_log(repo.path, repo.home, {redirect});
  ASSERT_TRUE(out.status.success()) << "rtk git log " << redirect << " failed";
  const std::string written = rtk::fs::read_to_string(target).expect("the output file");
  EXPECT_EQ(rtk::str::matches_count(written, "---END---"), 10u)
      << "the output file holds the capped walk: " << rtk::str::debug(written);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << rtk::str::debug(stderr_);
}

TEST(git_log_cap_notice, a_bare_pathspec_on_the_filtered_walk_is_capped_and_says_so) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // A pathspec is where the order of RTK's own flags stops being cosmetic: git refuses an
  // option that follows a non-option argument, so anything RTK adds behind one takes the
  // whole command down with it.
  const Repo repo = repo_with(25);
  const rtk::Output out = rtk_log(repo.path, repo.home, {"f.txt"});
  ASSERT_TRUE(out.status.success()) << "rtk git log f.txt failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(filtered_entries(stdout_), 10u) << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << rtk::str::debug(stderr_);

  const rtk::Output dashed = rtk_log(repo.path, repo.home, {"--", "f.txt"});
  const std::string dashed_stderr = rtk::str::from_utf8_lossy(dashed.stderr_);
  EXPECT_TRUE(rtk::str::contains(dashed_stderr, NOTICE))
      << "behind a --: " << rtk::str::debug(dashed_stderr);

  // And silent where the pathspec selects fewer commits than the cap.
  const Repo small = repo_with(3);
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{{"f.txt"}, {"--", "f.txt"}}) {
    const rtk::Output small_out = rtk_log(small.path, small.home, shape);
    ASSERT_TRUE(small_out.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    const std::string small_stderr = rtk::str::from_utf8_lossy(small_out.stderr_);
    EXPECT_FALSE(rtk::str::contains(small_stderr, "[rtk]"))
        << debug_strings(shape) << ": " << rtk::str::debug(small_stderr);
  }
}

TEST(git_log_cap_notice, a_probed_walk_carries_rtks_no_merges_and_the_users_pathspec) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // A user-chosen format leaves RTK unable to count commits in what it printed, so the
  // question goes to git -- and that question has to be asked of the same walk that ran,
  // with RTK's `--no-merges` on it and in front of the user's pathspec.
  const Repo repo = repo_with(55);
  const rtk::Output out = rtk_log(repo.path, repo.home, {"--oneline", "f.txt"});
  ASSERT_TRUE(out.status.success()) << "rtk git log --oneline f.txt failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(rtk::str::lines(stdout_).size(), 50u) << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, "[rtk] capped at 50 commits")) << rtk::str::debug(stderr_);

  // Merges RTK dropped from the command must be dropped from the question too.
  const Repo merges = merge_heavy_repo(9);
  const std::string merges_redirect =
      fmt::format("--output={}", merges.path.join(rtk::Path("out.txt")).to_string_lossy());
  const rtk::Output merges_out = rtk_log(merges.path, merges.home, {merges_redirect});
  ASSERT_TRUE(merges_out.status.success()) << "rtk git log " << merges_redirect << " failed";
  const std::string merges_stderr = rtk::str::from_utf8_lossy(merges_out.stderr_);
  EXPECT_FALSE(rtk::str::contains(merges_stderr, "[rtk]"))
      << "ten ordinary commits of nineteen, cap of ten: " << rtk::str::debug(merges_stderr);

  const Repo wide = merge_heavy_repo(10);
  const std::string wide_redirect =
      fmt::format("--output={}", wide.path.join(rtk::Path("out.txt")).to_string_lossy());
  const rtk::Output wide_out = rtk_log(wide.path, wide.home, {wide_redirect});
  const std::string wide_stderr = rtk::str::from_utf8_lossy(wide_out.stderr_);
  EXPECT_TRUE(rtk::str::contains(wide_stderr, NOTICE))
      << "eleven ordinary commits: " << rtk::str::debug(wide_stderr);
}

TEST(git_log_cap_notice, a_compact_output_file_still_carries_the_notice) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--output=<file>` with a format flag leaves RTK's own stdout empty, which is no
  // evidence at all about how many commits came back.
  const Repo repo = repo_with(55);
  const rtk::PathBuf target = repo.path.join(rtk::Path("out.txt"));
  const std::string redirect = fmt::format("--output={}", target.to_string_lossy());

  const rtk::Output out = rtk_log(repo.path, repo.home, {"--oneline", redirect});
  ASSERT_TRUE(out.status.success()) << "rtk git log --oneline " << redirect << " failed";
  const std::string written = rtk::fs::read_to_string(target).expect("the output file");
  EXPECT_EQ(rtk::str::lines(written).size(), 50u) << "the file holds the capped walk";
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, "[rtk] capped at 50 commits")) << rtk::str::debug(stderr_);
}

TEST(git_log_cap_notice, a_reversed_walk_keeps_its_newest_commit_and_announces_the_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--reverse` flips the order after the limit has chosen the commits, so an eleventh
  // commit fetched to measure the cap arrives first and the overflow that gets dropped is
  // the tip of the branch.
  const Repo repo = repo_with(15);
  const rtk::Output out = rtk_log(repo.path, repo.home, {"--reverse"});
  ASSERT_TRUE(out.status.success()) << "rtk git log --reverse failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(filtered_entries(stdout_), 10u) << rtk::str::debug(stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_, "commit 14") && !rtk::str::contains(stdout_, "commit 4"))
      << "the ten newest, oldest first: " << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << rtk::str::debug(stderr_);

  const Repo small = repo_with(3);
  const rtk::Output small_out = rtk_log(small.path, small.home, {"--reverse"});
  const std::string small_stdout = rtk::str::from_utf8_lossy(small_out.stdout_);
  EXPECT_EQ(filtered_entries(small_stdout), 3u) << rtk::str::debug(small_stdout);
  const std::string small_stderr = rtk::str::from_utf8_lossy(small_out.stderr_);
  EXPECT_FALSE(rtk::str::contains(small_stderr, "[rtk]"))
      << "three commits: " << rtk::str::debug(small_stderr);
}

namespace {

/// A history whose oldest commit quotes RTK's own entry marker in its message body.
Repo repo_quoting_the_marker(size_t commits) {
  return repo_with_messages(commits, [](size_t i) {
    std::vector<std::string> message = {fmt::format("commit {}", i)};
    if (i == 0) message.push_back("---END---");
    return message;
  });
}

}  // namespace

TEST(git_log_cap_notice, a_body_quoting_the_entry_marker_does_not_invent_a_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // RTK closes every commit with a marker, so a body that quotes one splits that commit in
  // two. The stray marker leaves nothing but whitespace behind it, which is no cut.
  const Repo exact = repo_quoting_the_marker(10);
  const rtk::Output out = rtk_log(exact.path, exact.home, {});
  ASSERT_TRUE(out.status.success()) << "rtk git log failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_, "commit 0") && rtk::str::contains(stdout_, "commit 9"))
      << "all ten commits are shown: " << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
      << "nothing was cut: " << rtk::str::debug(stderr_);

  // And still loud when the history really does run past the cap.
  const Repo over = repo_quoting_the_marker(15);
  const rtk::Output over_out = rtk_log(over.path, over.home, {});
  const std::string over_stderr = rtk::str::from_utf8_lossy(over_out.stderr_);
  EXPECT_TRUE(rtk::str::contains(over_stderr, NOTICE))
      << "fifteen commits: " << rtk::str::debug(over_stderr);
}

TEST(git_log_cap_notice, a_user_format_that_prints_nothing_still_reaches_the_probe) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Empty output is evidence of an empty walk for every format but one: `--format=` renders
  // fifty commits as zero bytes, so it says nothing about the walk.
  const Repo repo = repo_with(55);
  for (sv shape : {"--format=", "--pretty=format:", "--pretty=tformat:"}) {
    const rtk::Output out = rtk_log(repo.path, repo.home, {shape});
    ASSERT_TRUE(out.status.success()) << "rtk git log " << shape << " failed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, "[rtk] capped at 50 commits"))
        << shape << ": " << rtk::str::debug(stderr_);
  }

  // A format that does print something, over a filter that selects nothing, is an empty
  // walk and says so without asking git a second time.
  const rtk::Output out = rtk_log(repo.path, repo.home, {"--oneline", "-S", "nosuchneedle"});
  ASSERT_TRUE(out.status.success()) << "rtk git log failed";
  EXPECT_TRUE(all_ascii_whitespace(out.stdout_)) << "no matches";
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
      << "nothing selected: " << rtk::str::debug(stderr_);
}

namespace {

size_t ledger_runs() {
  static std::atomic<size_t> RUNS{0};
  return RUNS.fetch_add(1);
}

/// What `rtk git <global> log <args>` printed on `repo`, with the raw side of the savings ledger
/// it left, in the tokens `rtk gain` reports.
std::pair<rtk::Output, size_t> ledger_input(
    const Repo& repo, const std::vector<std::string_view>& global,
    const std::vector<std::string_view>& args,
    const std::vector<std::pair<std::string_view, std::string_view>>& env) {
  // A ledger of this run alone: earlier runs would add to what it reads back.
  const rtk::PathBuf db = repo.home.join(rtk::Path(fmt::format("gain-{}.sqlite", ledger_runs())));

  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("git").args(global).arg("log").args(args).current_dir(repo.path.as_str());
  isolate(cmd, repo.home);
  cmd.env("RTK_DB_PATH", db.as_str());
  for (const auto& [key, value] : env) {
    cmd.env(std::string(key), std::string(value));
  }
  const rtk::Output out = cmd.output().expect("run rtk git log");
  if (!out.status.success()) {
    rtk::panic(fmt::format("rtk git {} log {} failed", debug_strings(global), debug_strings(args)));
  }

  rtk::Command gain = rtk::test::rtk_command();
  gain.args({"gain", "--format", "json"}).current_dir(repo.path.as_str());
  isolate(gain, repo.home);
  gain.env("RTK_DB_PATH", db.as_str());
  const std::string report = rtk::str::from_utf8_lossy(gain.output().expect("run rtk gain").stdout_);
  const std::vector<sv> after_total = rtk::str::split(report, "\"total_input\":");
  std::optional<size_t> tracked;
  if (after_total.size() > 1) {
    const std::vector<sv> before_comma = rtk::str::split(after_total[1], ',');
    tracked = rtk::str::parse<size_t>(rtk::str::trim(before_comma.front()));
  }
  if (!tracked) rtk::panic(fmt::format("no total_input in {}", report));
  return {out, *tracked};
}

}  // namespace

TEST(git_log_cap_notice, the_entry_fetched_to_measure_the_cap_is_not_counted_as_savings) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // RTK asks git for one entry past its limit to learn whether the limit cut. That entry is
  // never rendered, so counting it on the raw side of the ledger would credit RTK with
  // compressing bytes it asked for itself, and `rtk gain` would read high.
  const Repo repo = repo_with(25);
  const auto [_, tracked] = ledger_input(repo, {}, {}, {});

  // What the same walk weighs at ten entries and at eleven. One entry is worth far more
  // than the couple of bytes a relative date can drift by between the two runs.
  const auto weigh = [&repo](sv n) {
    rtk::Command cmd("git");
    cmd.arg("-C").arg(repo.path.as_str());
    cmd.args({"log", n, "--no-merges", "--pretty=format:%h %s (%ar) <%an>%n%b%n---END---"});
    isolate(cmd, repo.home);
    const rtk::Output out = cmd.output().expect("run git log");
    return (out.stdout_.size() + 3) / 4;  // div_ceil(4)
  };
  const size_t ten = weigh("-10");
  const size_t eleven = weigh("-11");
  EXPECT_TRUE(ten < eleven) << "the eleventh entry must weigh something";
  EXPECT_TRUE(tracked < eleven)
      << "the ledger counted the entry RTK only fetched to measure itself: " << tracked
      << " tokens against " << ten << " for the ten shown and " << eleven << " for eleven";
  EXPECT_TRUE(tracked + 4 >= ten)
      << "the ledger lost part of what was shown: " << tracked << " against " << ten;
}

namespace {

/// A history whose commits carry a multi-line body, which is what makes RTK's own rendering
/// larger than the raw walk and sends it down the raw fallback.
Repo repo_with_bodies(size_t commits) {
  return repo_with_messages(commits, [](size_t i) {
    return std::vector<std::string>{fmt::format("commit {}", i), "one\ntwo\nthree\nfour"};
  });
}

}  // namespace

TEST(git_log_cap_notice, the_raw_fallback_shows_the_walk_the_notice_describes) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // When filtering would cost more than it saves, RTK prints the raw run instead -- and the
  // raw run holds the entry fetched only to measure the cap. Printing eleven commits under
  // a notice that says ten contradicts the notice.
  const Repo repo = repo_with_bodies(60);
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{{}, {"--graph"}}) {
    const rtk::Output out = rtk_log(repo.path, repo.home, shape);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    // The entry start opens each commit in the run and is stripped from all of it.
    EXPECT_FALSE(rtk::str::contains(stdout_, "\x01"))
        << debug_strings(shape) << ": " << rtk::str::debug(stdout_);
    // The raw fallback keeps RTK's own markers; the filtered render strips them.
    const size_t markers = rtk::str::matches_count(stdout_, "---END---");
    const size_t shown = markers == 0 ? filtered_entries(stdout_) : markers;
    EXPECT_EQ(shown, 10u) << debug_strings(shape) << " printed " << shown
                          << " entries under a cap of ten: " << rtk::str::debug(stdout_);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
        << debug_strings(shape) << ": " << rtk::str::debug(stderr_);
  }
}

TEST(git_log_cap_notice, a_dirstat_walk_is_gits_own_capped_at_ten) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `-X` is `--dirstat`, a summary RTK's compact format cannot carry: the walk is git's own,
  // ten commits of it, with the notice for the rest.
  const Repo repo = repo_committing(
      15, [](size_t i) { return std::vector<std::string>{fmt::format("d{}/f.txt", i % 3)}; },
      [](size_t i) {
        return std::vector<std::string>{fmt::format("commit {}", i), "one\ntwo\nthree\nfour"};
      });
  constexpr sv flag = "-X";
  const std::string direct = git_stdout(repo, {"log", "-10", flag});
  const rtk::Output out = rtk_log(repo.path, repo.home, {flag});
  ASSERT_TRUE(out.status.success()) << "rtk git log " << flag << " failed";
  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stdout_), direct);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << rtk::str::debug(stderr_);
}

TEST(git_log_cap_notice, a_body_ending_on_the_entry_marker_still_announces_what_it_cost) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Two markers in a row give the render an empty block, which fills a slot in its window
  // and pushes a real commit out of it: that commit is dropped, and the notice owes a word.
  const Repo repo = repo_with_messages(10, [](size_t i) {
    std::vector<std::string> message = {fmt::format("commit {}", i)};
    if (i == 5) message.push_back("---END---");
    return message;
  });

  const rtk::Output out = rtk_log(repo.path, repo.home, {});
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_EQ(rtk::str::contains(stdout_, "commit 0"), !rtk::str::contains(stderr_, "[rtk]"))
      << "a commit dropped by the render and no word about it: " << rtk::str::debug(stdout_)
      << " / " << rtk::str::debug(stderr_);
}

TEST(git_log_cap_notice, a_pretty_alias_is_not_read_as_an_empty_walk) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--pretty=<name>` resolves through the user's config, where it can name a template that
  // prints nothing at all. RTK cannot see that from the arguments, so an empty run under a
  // bare name is not evidence of an empty history.
  const Repo repo = repo_with(55);
  const rtk::PathBuf config = repo.home.join(rtk::Path("gitconfig"));
  rtk::fs::write(config, "[pretty]\n\ttblank = tformat:\n").expect("write config");

  rtk::Command cmd = rtk::test::rtk_command();
  cmd.args({"git", "log", "--pretty=tblank"}).current_dir(repo.path.as_str());
  isolate(cmd, repo.home);
  cmd.env("GIT_CONFIG_GLOBAL", config.as_str());
  const rtk::Output out = cmd.output().expect("run rtk git log");
  ASSERT_TRUE(out.status.success()) << "rtk git log --pretty=tblank failed";
  EXPECT_TRUE(all_ascii_whitespace(out.stdout_)) << "prints nothing";
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, "[rtk] capped at 50 commits"))
      << "an alias to an empty template: " << rtk::str::debug(stderr_);
}

TEST(git_log_cap_notice, a_user_limit_over_a_marker_quoting_body_keeps_every_commit) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // RTK trims the entry it fetched past its own limit back off the run. A user-set count is
  // not over-fetched, so nothing is trimmed: a marker that came from a commit message is no
  // boundary, and every commit the user asked for by number is kept.
  const Repo repo = repo_with_messages(5, [](size_t i) {
    std::vector<std::string> message = {fmt::format("commit {}", i)};
    if (i == 2) message.push_back("---END---\ntail");
    return message;
  });

  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{
           {"-n", "5"},
           {"-5"},
           {"--max-count=5"},
       }) {
    const rtk::Output out = rtk_log(repo.path, repo.home, shape);
    ASSERT_TRUE(out.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    for (size_t i = 0; i < 5; ++i) {
      EXPECT_TRUE(rtk::str::contains(stdout_, fmt::format("commit {}", i)))
          << debug_strings(shape) << " lost commit " << i << ": " << rtk::str::debug(stdout_);
    }
  }
}

TEST(git_log_cap_notice, trailing_blank_lines_are_not_a_cut) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Seventeen commits of three lines each come back as 51 lines, the last one blank. What
  // lies past the 50th is nothing, so nothing is announced and nothing is stored.
  const Repo repo = repo_with(17);
  for (sv shape : {"--format=%s%n%n", "--format=%h%n%s%n"}) {
    const std::string raw = git_stdout(repo, {"log", "-50", "--no-merges", shape});
    const std::vector<sv> raw_lines = rtk::str::lines(raw);
    ASSERT_TRUE(raw_lines.size() > 50) << shape << ": the walk must pass the cap";
    EXPECT_TRUE(std::all_of(raw_lines.begin() + 50, raw_lines.end(),
                            [](sv l) { return rtk::str::trim(l).empty(); }))
        << shape << ": only blank lines may lie past the cap";

    const rtk::Output out = rtk_log_with_recall_in(repo, {shape}, {});
    ASSERT_TRUE(out.status.success()) << "rtk git log " << shape << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    EXPECT_FALSE(rtk::str::contains(stdout_, "rtk recall")) << shape << ": " << rtk::str::debug(stdout_);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::trim(stderr_).empty()) << shape << ": " << rtk::str::debug(stderr_);
    EXPECT_FALSE(recall_db(repo).exists()) << shape << ": nothing was cut, nothing stored";
  }
}

TEST(git_log_cap_notice, a_blank_last_line_is_counted_among_the_hidden_ones) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Each commit ends on a blank line, so the walk's last line is blank too. It is still a
  // line of the walk, and the hint counts it.
  const Repo repo = repo_with(60);
  constexpr sv shape = "--format=%h%n%s%n";
  const std::string raw = git_stdout(repo, {"log", "-50", "--no-merges", shape});
  const size_t raw_lines = rtk::str::lines(raw).size();
  ASSERT_TRUE(rtk::str::ends_with(raw, "\n\n")) << "the walk must end on a blank line";

  const rtk::Output out = rtk_log_with_recall_in(repo, {shape}, {});
  ASSERT_TRUE(out.status.success()) << "rtk git log " << shape << " failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  const std::vector<sv> lines = rtk::str::lines(stdout_);
  const auto [hidden, _] = parse_recall_hint(lines.empty() ? sv() : lines.back());
  EXPECT_EQ(hidden, raw_lines - 50) << rtk::str::debug(stdout_);
}

namespace {

/// Flags that make git print something after a commit: a directory summary, a stat line, a
/// patch for a line range. What follows a commit is not another commit.
const std::vector<std::string_view> PRINTS_AFTER_A_COMMIT = {
    "--dd",
    "-X",
    "--dirstat-by-file",
    "--cumulative",
    "--stat-count=1",
    "--stat-width=40",
    "--stat-name-width=20",
    "--stat-graph-width=10",
    "-L1,1:f.txt",
};

}  // namespace

TEST(git_log_cap_notice, text_printed_after_a_commit_is_not_a_commit_past_the_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Every commit touches a file in a directory of its own, so each of these flags has
  // something to print after it. Ten commits are the cap exactly and eleven are more,
  // whatever follows each of them.
  const auto history = [](size_t commits) {
    return repo_committing(
        commits,
        [](size_t i) {
          return std::vector<std::string>{fmt::format("d{}/sub/f{}.txt", i % 3, i), "f.txt"};
        },
        [](size_t i) { return std::vector<std::string>{fmt::format("commit {}", i)}; });
  };
  const Repo exact = history(10);
  const Repo over = history(11);
  for (sv flag : PRINTS_AFTER_A_COMMIT) {
    const rtk::Output out = rtk_log(exact.path, exact.home, {flag});
    ASSERT_TRUE(out.status.success()) << "rtk git log " << flag << " failed";
    EXPECT_FALSE(out.stdout_.empty()) << flag << ": nothing printed";
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
        << flag << ": ten commits, cap of ten: " << rtk::str::debug(stderr_);

    const rtk::Output over_out = rtk_log(over.path, over.home, {flag});
    ASSERT_TRUE(over_out.status.success()) << "rtk git log " << flag << " failed";
    const std::string over_stderr = rtk::str::from_utf8_lossy(over_out.stderr_);
    EXPECT_TRUE(rtk::str::contains(over_stderr, NOTICE))
        << flag << ": eleven commits: " << rtk::str::debug(over_stderr);
  }
}

namespace {

/// A history whose commit `i` rewrites f.txt to `content(i)`.
Repo repo_rewriting_f_txt(size_t commits, const std::function<std::string(size_t)>& content) {
  Repo repo = repo_committing(0, [](size_t) { return std::vector<std::string>{}; },
                              [](size_t) { return std::vector<std::string>{}; });
  for (size_t i = 0; i < commits; ++i) {
    rtk::fs::write(repo.path.join(rtk::Path("f.txt")), content(i)).expect("write");
    git_ok(repo.path, repo.home, {"add", "-A"});
    git_ok(repo.path, repo.home, {"commit", "-q", "-m", fmt::format("commit {}", i)});
  }
  return repo;
}

}  // namespace

TEST(git_log_cap_notice, a_line_log_is_gits_own_whatever_its_lines_hold) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `-L` prints the lines of the file after every commit with the patch of the range, which
  // RTK's compact format cannot carry, so the walk is git's own byte for byte, whatever those
  // lines contain and wherever in a line the character RTK opens a commit with stands. `-L`
  // puts a space ahead of a context line and a minus ahead of a removed one, which are also
  // what `--graph` draws. A range is printed whole, as git prints it; a walk without one is
  // ten commits, with the notice.
  struct Shape {
    sv name;
    std::function<std::string(size_t)> content;
  };
  const std::vector<Shape> shapes = {
      // Mid-line, in the lines that change.
      {"mid-line", [](size_t i) { return fmt::format("v{}\x01x\nstable\n", i); }},
      // At the start of a line that stays put, printed as context.
      // `\x01` then `a`: split, or the C++ hex escape swallows the `a` (`\x01a` is 0x1A).
      {"context", [](size_t i) { return fmt::format("\x01" "a\nv{}\n", i); }},
      // At the start of lines that change, printed as removed and added.
      {"removed", [](size_t i) { return fmt::format("\x01v{}\n\x01w{}\n", i, i); }},
  };
  for (const Shape& shape : shapes) {
    const Repo repo = repo_rewriting_f_txt(13, shape.content);
    for (const auto& [range, owed] :
         std::vector<std::pair<sv, bool>>{
             {"HEAD~10..HEAD", false},
             {"HEAD~11..HEAD", false},
             {"", true},
         }) {
      std::vector<std::string_view> args = {"-L1,2:f.txt"};
      std::vector<std::string_view> git_args = {"log", "-L1,2:f.txt"};
      if (range.empty()) {
        git_args.push_back("-10");
      } else {
        args.push_back(range);
        git_args.push_back(range);
      }
      const rtk::Output out = rtk_log(repo.path, repo.home, args);
      ASSERT_TRUE(out.status.success()) << shape.name << ": rtk git log -L failed";
      EXPECT_EQ(rtk::str::from_utf8_lossy(out.stdout_), git_stdout(repo, git_args))
          << shape.name << ", " << range;
      const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
      EXPECT_EQ(rtk::str::contains(stderr_, NOTICE), owed)
          << shape.name << ", " << range << ": " << rtk::str::debug(stderr_);
    }
  }
}

TEST(git_log_cap_notice, a_boundary_commit_is_not_a_commit_past_the_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--boundary` appends the commit just outside the range to the walk, after the limit has
  // chosen the commits it counts. Ten selected commits fit the cap, whatever git adds.
  const Repo repo = repo_with(15);
  for (const auto& [range, owed] :
       std::vector<std::pair<sv, bool>>{{"HEAD~10..HEAD", false}, {"HEAD~11..HEAD", true}}) {
    const rtk::Output out = rtk_log(repo.path, repo.home, {"--boundary", range});
    ASSERT_TRUE(out.status.success()) << "rtk git log --boundary " << range << " failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    EXPECT_EQ(filtered_entries(stdout_), 10u) << range << ": " << rtk::str::debug(stdout_);
    EXPECT_FALSE(rtk::str::contains(stdout_, "\x01")) << range << ": " << rtk::str::debug(stdout_);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_EQ(rtk::str::contains(stderr_, NOTICE), owed) << range << ": " << rtk::str::debug(stderr_);
  }

  // Short of the cap the boundary commit is one of the commits shown, as it always was.
  const rtk::Output out = rtk_log(repo.path, repo.home, {"--boundary", "HEAD~5..HEAD"});
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(filtered_entries(stdout_), 6u) << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]")) << rtk::str::debug(stderr_);
}

TEST(git_log_cap_notice, a_boundary_walk_prints_the_render_not_the_raw_run) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--boundary` makes git append the commits just outside the walk to the run RTK compares
  // its render against, and with them the render is the cheaper of the two. A run fetched
  // with one commit more names other boundary commits and leaves these out of the
  // comparison, so `--boundary` is fetched with the exact limit.
  const Repo repo = merge_heavy_repo_with_bodies(12, "one\ntwo\nthree\nfour");
  EXPECT_EQ(native_commit_count(repo, {"--no-merges"}), 13u);
  const rtk::Output out = rtk_log(repo.path, repo.home, {"--boundary"});
  ASSERT_TRUE(out.status.success()) << "rtk git log --boundary failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_FALSE(rtk::str::contains(stdout_, "---END---")) << "the raw run: " << rtk::str::debug(stdout_);
  EXPECT_FALSE(rtk::str::contains(stdout_, "\x01")) << rtk::str::debug(stdout_);
  EXPECT_EQ(filtered_entries(stdout_), 10u) << rtk::str::debug(stdout_);
  EXPECT_EQ(rtk::str::matches_count(stdout_, "[+1 lines omitted]"), 10u) << rtk::str::debug(stdout_);
  EXPECT_EQ(rtk::str::lines(stdout_).size(), 50u) << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << rtk::str::debug(stderr_);

  // A cap that took nothing is silent under `--boundary` as well.
  const Repo short_repo = merge_heavy_repo_with_bodies(9, "one\ntwo\nthree\nfour");
  EXPECT_EQ(native_commit_count(short_repo, {"--no-merges"}), 10u);
  const rtk::Output short_out = rtk_log(short_repo.path, short_repo.home, {"--boundary"});
  const std::string short_stderr = rtk::str::from_utf8_lossy(short_out.stderr_);
  EXPECT_FALSE(rtk::str::contains(short_stderr, "[rtk]")) << rtk::str::debug(short_stderr);
}

TEST(git_log_cap_notice, the_character_that_opens_a_commit_in_a_message_is_left_as_it_is) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // A message line may start with it, or hold it further in. Neither is a commit, and
  // neither is stripped.
  const auto history = [](size_t commits) {
    return repo_with_messages(commits, [](size_t i) {
      return std::vector<std::string>{fmt::format("commit {}", i), "first\x01x\n\x01second"};
    });
  };
  const Repo exact = history(10);
  const rtk::Output out = rtk_log(exact.path, exact.home, {});
  ASSERT_TRUE(out.status.success()) << "rtk git log failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(filtered_entries(stdout_), 10u) << rtk::str::debug(stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_, "first\x01x")) << rtk::str::debug(stdout_);
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_FALSE(rtk::str::contains(stderr_, "[rtk]"))
      << "ten commits, cap of ten: " << rtk::str::debug(stderr_);

  const Repo over = history(11);
  const rtk::Output over_out = rtk_log(over.path, over.home, {});
  const std::string over_stderr = rtk::str::from_utf8_lossy(over_out.stderr_);
  EXPECT_TRUE(rtk::str::contains(over_stderr, NOTICE))
      << "eleven commits: " << rtk::str::debug(over_stderr);
}

TEST(git_log_cap_notice, a_nul_separated_walk_in_rtks_format_is_cut_at_its_commits) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `-z` ends a record with a NUL where the format would put a newline, and the commit that
  // opens past the limit is still the cut. The character that opened it is not printed.
  for (const auto& [commits, owed] :
       std::vector<std::pair<size_t, bool>>{{10, false}, {11, true}}) {
    const Repo repo = repo_with(commits);
    const rtk::Output out = rtk_log(repo.path, repo.home, {"-z"});
    ASSERT_TRUE(out.status.success()) << "rtk git log -z failed";
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    EXPECT_FALSE(rtk::str::contains(stdout_, "\x01")) << commits << ": " << rtk::str::debug(stdout_);
    EXPECT_EQ(rtk::str::matches_count(stdout_, "commit "), 10u) << commits;
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_EQ(rtk::str::contains(stderr_, NOTICE), owed) << commits << ": " << rtk::str::debug(stderr_);
  }
}

namespace {

/// The sizes on the `log size <n>` lines of `output`, in order.
std::vector<size_t> log_sizes(sv output) {
  std::vector<size_t> sizes;
  for (sv line : rtk::str::lines(output)) {
    const std::optional<sv> after = rtk::str::strip_prefix(line, "log size ");
    if (!after) continue;
    sizes.push_back(rtk::expect(rtk::str::parse<size_t>(rtk::str::trim(*after)), "a size"));
  }
  return sizes;
}

}  // namespace

TEST(git_log_cap_notice, a_log_size_run_reports_the_size_of_the_message_git_renders) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // git counts the bytes of each message it renders and prints the count ahead of it. The
  // sizes must be those of the format the user sees, whatever RTK asked git for to learn
  // whether the cap cut.
  const Repo repo = repo_with(11);
  const rtk::Output out = rtk_log(repo.path, repo.home, {"--log-size"});
  ASSERT_TRUE(out.status.success()) << "rtk git log --log-size failed";
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_FALSE(rtk::str::contains(stdout_, "\x01")) << rtk::str::debug(stdout_);
  const std::string native =
      git_stdout(repo, {"log", "-10", "--no-merges", "--log-size",
                        "--pretty=format:%h %s (%ar) <%an>%n%b%n---END---"});
  const std::vector<size_t> shown = log_sizes(stdout_);
  const std::vector<size_t> expected = log_sizes(native);
  EXPECT_EQ(shown.size(), 10u) << rtk::str::debug(stdout_);
  EXPECT_EQ(shown.size(), expected.size()) << rtk::str::debug(native);
  for (size_t i = 0; i < shown.size() && i < expected.size(); ++i) {
    // An age may tick over to another width between the two runs. An opening is 43 bytes.
    EXPECT_TRUE((shown[i] > expected[i] ? shown[i] - expected[i] : expected[i] - shown[i]) < 10)
        << shown[i] << " against " << expected[i];
  }
  const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << "eleven commits: " << rtk::str::debug(stderr_);

  const Repo exact = repo_with(10);
  const rtk::Output exact_out = rtk_log(exact.path, exact.home, {"--log-size"});
  const std::string exact_stderr = rtk::str::from_utf8_lossy(exact_out.stderr_);
  EXPECT_FALSE(rtk::str::contains(exact_stderr, "[rtk]"))
      << "ten commits, cap of ten: " << rtk::str::debug(exact_stderr);
}

namespace {

/// `walk` with each relative date read as `(age)`, so two runs over the same commits compare
/// equal when a date ticked over between them.
std::string with_ages_masked(sv walk) {
  std::vector<std::string> out;
  for (sv line : rtk::str::lines(walk)) {
    const std::optional<size_t> end = rtk::str::find(line, " ago) <");
    if (!end) {
      out.emplace_back(line);
      continue;
    }
    const std::optional<size_t> start = rtk::str::rfind(line.substr(0, *end), " (");
    if (start) {
      out.push_back(fmt::format("{} (age){}", line.substr(0, *start), line.substr(*end + 5)));
    } else {
      out.emplace_back(line);
    }
  }
  return rtk::str::join(out, "\n");
}

/// `rtk git log <args>` with `input` piped to its standard input.
rtk::Output rtk_log_fed(const Repo& repo, const std::vector<std::string_view>& args, sv input) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("git").arg("log").args(args).current_dir(repo.path.as_str());
  isolate(cmd, repo.home);
  cmd.stdin(rtk::Stdio::piped()).stdout(rtk::Stdio::piped()).stderr(rtk::Stdio::piped());
  rtk::Child child = cmd.spawn().expect("spawn rtk git log");
  rtk::expect(child.take_stdin(), "stdin").write_all(input).expect("write stdin");
  return std::move(child).wait_with_output().expect("run rtk git log");
}

}  // namespace

TEST(git_log_cap_notice, a_piped_stdin_does_not_change_which_walk_the_cap_is_measured_on) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Both of RTK's git runs have no standard input, so `--stdin` reads nothing and the walk
  // is the history's own. The probe asking about it must not be given the revisions the user
  // piped: a range of one commit would answer that nothing lay past the cap.
  const Repo repo = repo_with(12);
  for (const std::vector<std::string_view>& shape :
       std::vector<std::vector<std::string_view>>{{"--stdin"}, {"-p", "--stdin"}}) {
    const rtk::Output plain = rtk_log(repo.path, repo.home, shape);
    ASSERT_TRUE(plain.status.success()) << "rtk git log " << debug_strings(shape) << " failed";
    for (sv input : {"HEAD~2..HEAD~1\n", ""}) {
      const rtk::Output out = rtk_log_fed(repo, shape, input);
      ASSERT_TRUE(out.status.success()) << debug_strings(shape) << " failed on " << rtk::str::debug(input);
      EXPECT_EQ(with_ages_masked(out.stdout_), with_ages_masked(plain.stdout_))
          << debug_strings(shape) << ", " << rtk::str::debug(input);
      const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
      EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
          << debug_strings(shape) << ", " << rtk::str::debug(input) << ": "
          << rtk::str::debug(stderr_);
    }
  }
}

namespace {

constexpr sv LEDGER_FORMAT = "%h %s (%ar) <%an>%n%b%n---END---";

/// What `git <global> log -<limit> --no-merges <args>` prints in the format RTK asks for: the
/// walk the limit alone gives.
std::string limit_alone(const Repo& repo, const std::vector<std::string_view>& global,
                        const std::vector<std::string_view>& args, size_t limit) {
  const std::string limit_arg = fmt::format("-{}", limit);
  const std::string pretty = fmt::format("--pretty=format:{}", LEDGER_FORMAT);
  std::vector<std::string_view> all(global);
  all.push_back("log");
  all.push_back(limit_arg);
  all.push_back("--no-merges");
  all.push_back(pretty);
  all.insert(all.end(), args.begin(), args.end());
  return git_stdout(repo, all);
}

/// [`limit_alone`] in tokens.
size_t limit_alone_weight(const Repo& repo, const std::vector<std::string_view>& global,
                          const std::vector<std::string_view>& args, size_t limit) {
  return (limit_alone(repo, global, args, limit).size() + 3) / 4;  // div_ceil(4)
}

/// `walk` without the lines that carry a relative date, which tick over between two runs.
std::string without_ages(sv walk) {
  std::vector<sv> kept;
  for (sv line : rtk::str::lines(walk)) {
    if (!rtk::str::contains(line, " ago) <")) kept.push_back(line);
  }
  return rtk::str::join(kept, "\n");
}

/// A history of `commits` commits signed with an SSH key made for it in the repository's own
/// directory, so every commit has a verdict on record and nothing of the developer's gpg or
/// ssh setup is read. `None`, with the reason printed, when `ssh-keygen` is not installed.
std::optional<Repo> signed_repo(size_t commits) {
  if (!rtk::Command("ssh-keygen").arg("-?").output().is_ok()) {
    rtk::io::eprintln(
        "skipped: ssh-keygen is not installed, so there is no signature to print");
    return std::nullopt;
  }
  Repo repo = repo_committing(0, [](size_t) { return std::vector<std::string>{}; },
                              [](size_t) { return std::vector<std::string>{}; });
  const rtk::PathBuf key = repo.home.join(rtk::Path("signing-key"));
  const rtk::Output keygen = rtk::Command("ssh-keygen")
                                 .args({"-q", "-t", "ed25519", "-N", "", "-C", "t@example.com", "-f"})
                                 .arg(key.as_str())
                                 .output()
                                 .expect("run ssh-keygen");
  if (!keygen.status.success()) rtk::panic("ssh-keygen failed");
  const std::string public_key =
      rtk::fs::read_to_string(repo.home.join(rtk::Path("signing-key.pub"))).expect("public key");
  const rtk::PathBuf allowed = repo.home.join(rtk::Path("allowed-signers"));
  rtk::fs::write(allowed, fmt::format("t@example.com {}", public_key)).expect("write signers");
  for (const auto& [name, value] :
       std::vector<std::pair<sv, std::string>>{
           {"gpg.format", "ssh"},
           {"user.signingKey", rtk::expect(key.to_str(), "utf-8 path")},
           {"gpg.ssh.allowedSignersFile", rtk::expect(allowed.to_str(), "utf-8 path")},
       }) {
    git_ok(repo.path, repo.home, {"config", name, value});
  }
  for (size_t i = 0; i < commits; ++i) {
    rtk::fs::write(repo.path.join(rtk::Path("f.txt")), fmt::format("content {}\n", i)).expect("write");
    git_ok(repo.path, repo.home, {"add", "-A"});
    // Old and fixed dates, so a relative date reads the same in every run.
    const std::string date = fmt::format("--date=2020-01-01T00:{:02}:00Z", i);
    const std::string subject = fmt::format("commit {}", i);
    git_ok(repo.path, repo.home,
           {"commit", "-q", "-S", date, "-m", subject, "-m", "one\ntwo\nthree\nfour"});
  }
  return repo;
}

}  // namespace

TEST(git_log_cap_notice, the_signature_of_the_commit_past_the_cap_is_not_part_of_the_walk) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // Git prints a commit's verdict ahead of the commit, so the one past the cap has its
  // verdict between the last commit shown and its own opening. It is not part of the ten
  // that were asked for, and the ledger must not count it as part of the raw walk.
  const std::optional<Repo> repo = signed_repo(15);
  if (!repo) return;
  const std::vector<std::string_view> verdict = {"-c", "log.showSignature=true"};
  const size_t ten = limit_alone_weight(*repo, verdict, {}, 10);
  const size_t eleven = limit_alone_weight(*repo, verdict, {}, 11);
  EXPECT_TRUE(ten + 4 < eleven) << "the eleventh entry must weigh something";

  const std::vector<std::pair<std::string_view, std::string_view>> environment = {
      {"GIT_CONFIG_COUNT", "1"},
      {"GIT_CONFIG_KEY_0", "log.showSignature"},
      {"GIT_CONFIG_VALUE_0", "true"},
  };
  struct Shape {
    std::vector<std::string_view> global;
    std::vector<std::string_view> args;
    std::vector<std::pair<std::string_view, std::string_view>> env;
  };
  const std::vector<Shape> shapes = {
      {{}, {"--show-signature"}, {}},
      {verdict, {}, {}},
      {{}, {}, environment},
  };
  for (const Shape& shape : shapes) {
    const auto [out, tracked] = ledger_input(*repo, shape.global, shape.args, shape.env);
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE))
        << debug_strings(shape.global) << " " << debug_strings(shape.args) << ": "
        << rtk::str::debug(stderr_);
    EXPECT_TRUE((tracked > ten ? tracked - ten : ten - tracked) <= 4)
        << debug_strings(shape.global) << " " << debug_strings(shape.args) << ": the ledger "
        << "counted " << tracked << " tokens for a walk of " << ten << " (" << eleven
        << " with the commit past the cap)";
  }
}

TEST(git_log_cap_notice, the_bar_ahead_of_the_commit_past_the_cap_is_not_part_of_the_walk) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `--show-linear-break` prints a bar ahead of a commit that is not the parent of the one
  // printed before it, which is every other commit here once `--no-merges` has taken the
  // merges out. The bar of the commit past the cap is not part of the ten asked for.
  const Repo repo = merge_heavy_repo_with_bodies(12, "one\ntwo\nthree\nfour");
  const std::string long_bar = fmt::format("--show-linear-break={}", rtk::str::repeat("-", 60));
  for (const std::string& flag : {std::string("--show-linear-break"), long_bar}) {
    const size_t ten = limit_alone_weight(repo, {}, {flag}, 10);
    const size_t eleven = limit_alone_weight(repo, {}, {flag}, 11);
    EXPECT_TRUE(ten + 4 < eleven) << "the eleventh entry must weigh something";

    const auto [out, tracked] = ledger_input(repo, {}, {flag}, {});
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << flag << ": " << rtk::str::debug(stderr_);
    EXPECT_TRUE((tracked > ten ? tracked - ten : ten - tracked) <= 4)
        << flag << ": the ledger counted " << tracked << " tokens for a walk of " << ten << " ("
        << eleven << " with the commit past the cap)";
    // A bar this long makes the raw walk the cheaper of the two, so it is what is printed.
    if (flag == long_bar) {
      const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
      EXPECT_TRUE(rtk::str::contains(stdout_, "---END---")) << flag << ": " << rtk::str::debug(stdout_);
      EXPECT_EQ(without_ages(stdout_), without_ages(limit_alone(repo, {}, {flag}, 10))) << flag;
    }
  }
}

namespace {

/// A history of ordinary commits with a criss-cross merge in the middle of it and `tail`
/// commits on top, so that the cap falls on every row of the graph drawn around the merge.
Repo criss_cross_repo(size_t tail) {
  Repo repo = repo_committing(0, [](size_t) { return std::vector<std::string>{}; },
                              [](size_t) { return std::vector<std::string>{}; });
  const rtk::Path& path = repo.path;
  const rtk::Path& home = repo.home;
  const auto commit = [&path, &home](sv name) {
    rtk::fs::write(path.join(rtk::Path(name)), "content\n").expect("write");
    git_ok(path, home, {"add", "-A"});
    git_ok(path, home, {"commit", "-q", "-m", name, "-m", "one\ntwo\nthree\nfour"});
  };
  for (size_t i = 0; i < 10; ++i) commit(fmt::format("pad{}", i));
  git_ok(path, home, {"checkout", "-q", "-b", "side"});
  commit("side");
  git_ok(path, home, {"checkout", "-q", "main"});
  commit("main");
  git_ok(path, home, {"checkout", "-q", "-b", "first"});
  git_ok(path, home, {"merge", "-q", "--no-ff", "-m", "first", "side"});
  git_ok(path, home, {"checkout", "-q", "side"});
  git_ok(path, home, {"merge", "-q", "--no-ff", "-m", "second", "main"});
  git_ok(path, home, {"checkout", "-q", "-b", "both", "first"});
  git_ok(path, home, {"merge", "-q", "--no-ff", "-m", "both", "side"});
  for (size_t i = 0; i < tail; ++i) commit(fmt::format("tail{}", i));
  return repo;
}

}  // namespace

TEST(git_log_cap_notice, a_graph_over_a_criss_cross_walk_holds_the_limits_own_rows_only) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The rails git draws belong to the commit they sit beside, so a run cut where the next
  // commit opens holds the rails a run asked for the limit holds, wherever the cap falls on
  // the merge. What is printed is the ten commits and the rails beside them, and the raw walk
  // the ledger records is the same.
  const Repo repo = criss_cross_repo(7);
  for (size_t back = 0; back <= 7; ++back) {
    const std::string revision = fmt::format("HEAD~{}", back);
    const std::vector<std::string_view> args = {"--graph", revision};
    const std::string ten = limit_alone(repo, {}, args, 10);
    const auto [out, tracked] = ledger_input(repo, {}, args, {});
    const std::string stderr_ = rtk::str::from_utf8_lossy(out.stderr_);
    EXPECT_TRUE(rtk::str::contains(stderr_, NOTICE)) << revision << ": " << rtk::str::debug(stderr_);
    const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
    EXPECT_EQ(without_ages(stdout_), without_ages(ten)) << revision << ": the walk shown";
    // The relative dates of ten commits tick over together, ten bytes at most.
    const size_t weight = (ten.size() + 3) / 4;
    EXPECT_TRUE((tracked > weight ? tracked - weight : weight - tracked) <= 3)
        << revision << ": the ledger counted " << tracked << " tokens for a walk of " << weight;
  }
}
