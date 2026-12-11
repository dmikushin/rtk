// Port of tests/git_show_blob_differential_test.rs: the differential fuzzer for
// `rtk git show` blob classification, plus its four companion checks.
//
// One TEST(git_show_blob_differential, <rust_test_name>) per `#[test]`, in the
// Rust file's order, with the same fixtures, the same seeded draws and the same
// assertions. The Rust file has no `#[cfg(windows)]` test, so nothing is
// dropped. Everything here spawns the built `rtk`, so a build without the
// binary skips (rtk::test::rtk_binary_is_built()).
//
// The blob-windowing bug ("is this `git show` arg a blob to window, or a commit-diff /
// flag value?") was reopened three times because the classifier tried to mirror git's
// flag grammar. The fix asks git instead: `git cat-file -t <arg>` is the authority, and
// `rtk` only ever windows an arg git calls a `blob`.
//
// This test is the standing guarantee that no misroute class is hiding. It builds a
// hermetic git repo with objects of every relevant type, then — with a FIXED seed so CI
// is deterministic — generates hundreds of `git show <random flags> <arg>` invocations,
// runs each distinct one once (rtk's answer depends only on its argv in this fixed repo),
// and checks rtk's CLASSIFICATION (did it window? pass through? render a commit-diff?)
// against ground truth from `git cat-file -t`.
//
// It shells out to the real `git` and the built `rtk` binary, matching the repo's other
// integration tests (e.g. `diff_byte_accuracy_test.rs`).

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "support/integration.hpp"

namespace {

using sv = std::string_view;

/// Number of invocations drawn; the repeats among them are run once. Seeded, so this is
/// deterministic across runs/CI.
constexpr size_t ITERATIONS = 600;
/// Fixed seed — change only intentionally.
constexpr uint64_t SEED = 0x5DEE'CE66'D3A1'2B4F;

// ---- deterministic PRNG (SplitMix64) -------------------------------------------------

struct Rng {
  explicit Rng(uint64_t seed) : state_(seed) {}

  uint64_t next_u64() {
    state_ = state_ + 0x9E37'79B9'7F4A'7C15ULL;  // wrapping_add
    uint64_t z = state_;
    z = (z ^ (z >> 30)) * 0xBF58'476D'1CE4'E5B9ULL;  // wrapping_mul
    z = (z ^ (z >> 27)) * 0x94D0'49BB'1331'11EBULL;
    return z ^ (z >> 31);
  }
  size_t below(size_t n) { return static_cast<size_t>(next_u64() % static_cast<uint64_t>(n)); }
  template <typename T>
  const T& pick(const std::vector<T>& xs) {
    return xs[below(xs.size())];
  }
  bool chance(size_t n, size_t d) { return below(d) < n; }

 private:
  uint64_t state_;
};

// ---- `{:?}` forms the failure messages carry -----------------------------------------

/// `format!("{:?}", v)` for a `Vec<String>` / `&[&str]`: `["a", "b"]`.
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

/// `format!("{v:#?}")` for a `Vec<String>`, the alternate Debug the fuzzer's
/// report prints: `[\n    "a",\n    "b",\n]`, and `[]` when empty.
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

/// `format!("{:?}", Option<String>)`: `Some("blob")` or `None`.
std::string debug_optional(const std::optional<std::string>& v) {
  if (!v) return "None";
  return "Some(" + rtk::str::debug(*v) + ")";
}

// ---- git / rtk helpers ---------------------------------------------------------------

/// Env that isolates git and rtk from the developer's real config/identity/home.
void isolate(rtk::Command& cmd, const rtk::Path& home) {
  rtk::test::isolate_git(cmd);
  cmd.env("HOME", home.as_str())
      .env("GIT_AUTHOR_NAME", "t")
      .env("GIT_AUTHOR_EMAIL", "t@example.com")
      .env("GIT_COMMITTER_NAME", "t")
      .env("GIT_COMMITTER_EMAIL", "t@example.com")
      .env("GIT_TERMINAL_PROMPT", "0");
}

rtk::Output git(const rtk::Path& repo, const rtk::Path& home,
                const std::vector<std::string_view>& args) {
  rtk::Command cmd("git");
  cmd.arg("-C").arg(repo.as_str());
  // Never sign or convert line endings in the hermetic repo.
  cmd.args({"-c", "commit.gpgsign=false", "-c", "core.autocrlf=false"});
  cmd.args(args);
  isolate(cmd, home);
  return cmd.output().expect("run git");
}

void git_ok(const rtk::Path& repo, const rtk::Path& home,
            const std::vector<std::string_view>& args) {
  const rtk::Output out = git(repo, home, args);
  if (!out.status.success()) {
    rtk::panic(fmt::format("git {} failed: {}", debug_strings(args),
                           rtk::str::from_utf8_lossy(out.stderr_)));
  }
}

/// `git cat-file -t <arg>` → object type, or None on a non-zero exit (not an object).
std::optional<std::string> cat_file_type(const rtk::Path& repo, const rtk::Path& home,
                                         std::string_view arg) {
  const rtk::Output out = git(repo, home, {"cat-file", "-t", arg});
  if (out.status.success()) {
    return std::string(rtk::str::trim(rtk::str::from_utf8_lossy(out.stdout_)));
  }
  return std::nullopt;
}

rtk::Output rtk_show(const rtk::Path& repo, const rtk::Path& home,
                     const std::vector<std::string_view>& args) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("git").arg("show").args(args).current_dir(repo.as_str());
  isolate(cmd, home);
  return cmd.output().expect("run rtk git show");
}

// ---- hermetic repo -------------------------------------------------------------------

struct Repo {
  // `_dir` first: the fixture is removed with it. Rust names the field `_dir`
  // because it is held only for its Drop.
  // NOLINTNEXTLINE(readability-identifier-naming)
  rtk::core::test_isolation::TempDir _dir;
  rtk::PathBuf path;
  rtk::PathBuf home;
};

/// `format!("row {i} of the utf-16 blob\n").encode_utf16()`, per unit, little
/// endian. The text is ASCII, so every char is one UTF-16 unit.
void push_utf16le(const std::string& text, std::vector<uint8_t>& out) {
  for (const char c : text) {
    const auto unit = static_cast<uint16_t>(static_cast<unsigned char>(c));
    out.push_back(static_cast<uint8_t>(unit & 0xFF));
    out.push_back(static_cast<uint8_t>(unit >> 8));
  }
}

Repo setup_repo() {
  // `tempfile::tempdir()`: a throwaway directory, removed on drop. C++ has one
  // under the harness's scratch directory, which is the same thing here.
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  rtk::PathBuf path = dir.path().to_string_lossy();
  rtk::PathBuf home = path.join(rtk::Path("home"));
  rtk::fs::create_dir_all(home).expect("home dir");

  git_ok(path, home, {"init", "-q"});

  // A large, valid-UTF-8 text blob (~90 KB): the one thing that MUST be windowed.
  std::string large;
  for (size_t i = 0; i < 2000; ++i) {
    large += fmt::format(
        "line {:04} — lorem ipsum dolor sit amet with enough width to pass the budget\n", i);
  }
  rtk::fs::write(path.join(rtk::Path("large.txt")), large).expect("write large.txt");

  // A small UTF-8 blob: below the byte budget, always passed through.
  rtk::fs::write(path.join(rtk::Path("small.txt")), "alpha\nbeta\ngamma\n")
      .expect("write small.txt");

  // A directory → its `git show <rev>:<dir>` renders a tree listing (type tree).
  rtk::fs::create_dir_all(path.join(rtk::Path("dir"))).expect("mkdir dir");
  rtk::fs::write(path.join(rtk::Path("dir")).join(rtk::Path("inner.txt")), "inner\n")
      .expect("write inner");

  // A large Latin-1 (ISO-8859-1) blob: invalid UTF-8, so exact recovery after a
  // transcode is impossible → must pass through byte-identically, never windowed.
  std::string latin1;
  for (size_t i = 0; i < 1200; ++i) {
    latin1 += "M\xC9TODO n";                       // "MÉTODO n" in Latin-1
    latin1 += std::to_string(i);
    latin1 += " ADI\xD3S PARDON\n";                // "ADIÓS ..." in Latin-1
  }
  if (rtk::str::is_valid_utf8(latin1)) rtk::panic("fixture must be non-UTF-8");
  rtk::fs::write(path.join(rtk::Path("latin1.pck")), latin1).expect("write latin1.pck");

  // A large UTF-16LE-with-BOM blob: `tail`-sliced bytes cannot concatenate with a
  // UTF-8 head, so it must pass through byte-identically, never windowed.
  std::vector<uint8_t> utf16 = {0xFF, 0xFE};  // UTF-16LE BOM
  for (size_t i = 0; i < 3000; ++i) {
    push_utf16le(fmt::format("row {} of the utf-16 blob\n", i), utf16);
  }
  if (rtk::str::is_valid_utf8(std::string_view(reinterpret_cast<const char*>(utf16.data()),
                                              utf16.size()))) {
    rtk::panic("utf16 fixture must be non-UTF-8");
  }
  rtk::fs::write(path.join(rtk::Path("utf16.txt")),
                 std::string_view(reinterpret_cast<const char*>(utf16.data()), utf16.size()))
      .expect("write utf16.txt");

  git_ok(path, home, {"add", "-A"});
  git_ok(path, home, {"commit", "-q", "-m", "seed"});
  // A second commit so HEAD~1 exists and commit-diffs have content.
  rtk::fs::write(path.join(rtk::Path("small.txt")), "alpha\nbeta\ngamma\ndelta\n").expect("edit");
  git_ok(path, home, {"commit", "-q", "-am", "second"});

  return Repo{std::move(dir), path, home};
}

// ---- classification ------------------------------------------------------------------

/// rtk windowed the blob iff its recovery hint is present (unique to blob windowing).
bool was_windowed(const rtk::Output& out) {
  return rtk::str::contains(rtk::str::from_utf8_lossy(out.stdout_), "[see remaining: rtk proxy git ");
}

/// The object categories the fuzzer draws from, with their expected classification.
enum class Kind {
  /// Large valid-UTF-8 blob → MUST window.
  LargeUtf8,
  /// Small blob → passthrough, byte-identical.
  Small,
  /// Latin-1 blob → passthrough, byte-identical.
  Latin1,
  /// UTF-16 blob → passthrough, byte-identical.
  Utf16,
  /// A tree (directory) → never windowed.
  Tree,
  /// A commit ref, usually paired with a colon-carrying flag VALUE (the misroute
  /// stress: git re-parses `-pS`/`-wG`/… clusters, the colon token is a pickaxe/regex
  /// value, and there is NO blob) → never windowed.
  CommitMisroute,
  /// A bogus `rev:path` (nonexistent object) → git errors, never windowed.
  Bogus,
  /// THE BLOCKER: a colon-carrying short-flag CLUSTER (`-wG x:y`, `-pS url:1`, …)
  /// placed BEFORE a large UTF-8 blob. git consumes the colon token as the flag's
  /// value and dumps ONLY the blob, so it MUST still window (0 silent loss). The old
  /// walker knew only single-letter flags, so it read the colon value as the object,
  /// the probe rejected it, and the real blob fell through un-windowed.
  ClusterLargeUtf8,
  /// The same cluster before a Latin-1 blob. The old misroute sent it through the
  /// commit-diff path's lossy UTF-8 decode → `0xF1` became U+FFFD mojibake. Must pass
  /// through BYTE-IDENTICALLY to git.
  ClusterLatin1,
  /// A content-transforming flag (`--textconv`) before a large blob (MINOR 1). The
  /// `git show rev:path | tail` recovery hint omits the flag, so rtk must NOT window;
  /// it passes the bytes through byte-identically to `git show <same args>`.
  TextconvLargeUtf8,
  /// A trailing `-- <pathspec>` beside a large blob (MINOR 2). Also omitted from the
  /// hint, so rtk must NOT window; byte-identical passthrough.
  PathspecLargeUtf8,
};

std::string_view kind_object(Kind kind) {
  switch (kind) {
    case Kind::LargeUtf8:
      return "HEAD:large.txt";
    case Kind::Small:
      return "HEAD:small.txt";
    case Kind::Latin1:
      return "HEAD:latin1.pck";
    case Kind::Utf16:
      return "HEAD:utf16.txt";
    case Kind::Tree:
      return "HEAD:dir";
    case Kind::CommitMisroute:
      return "HEAD";
    case Kind::Bogus:
      return "HEAD:does-not-exist.txt";
    case Kind::ClusterLargeUtf8:
    case Kind::TextconvLargeUtf8:
    case Kind::PathspecLargeUtf8:
      return "HEAD:large.txt";
    case Kind::ClusterLatin1:
      return "HEAD:latin1.pck";
  }
  // Rust's match is exhaustive; a new variant must extend this too.
  rtk::panic("unhandled Kind");
}

// Valueless / colon-free flags that git ignores for a blob (still dumping the file), so
// the blob stays the sole `rev:path` positional and must still window.
const std::vector<std::string_view> BLOB_SAFE_FLAGS = {
    "-p",
    "-w",
    "-b",
    "--stat",
    "--numstat",
    "--shortstat",
    "--ignore-all-space",
    "--pretty=oneline",
    "--format=medium",
};

using FlagValue = std::pair<std::string_view, std::string_view>;

// Colon-carrying flag VALUES: a cluster/flag consumes the NEXT token as its value, so a
// colon there must not be read as a blob. These are the exact shapes KuSh's fuzzer hit.
const std::vector<FlagValue> COLON_VALUE_FLAGS = {
    {"-pS", "url:1"},
    {"-wG", "x:y"},
    {"-pI", "a:b"},
    {"-pwG", "q:r"},
    {"-wpG", "m:n"},
    {"-S", "needle:1"},
    {"-G", "pat:2"},
    {"-I", "re:3"},
    {"--ignore-matching-lines", "a:b"},
};

// The subset of `COLON_VALUE_FLAGS` the cluster-aware walker resolves WITHOUT needing a
// long-flag table entry: short single-letter value flags and their clusters. For these,
// the walker skips the colon value and the following blob is the sole positional, so a
// large UTF-8 blob after one of them MUST window. (`--ignore-matching-lines` is a long
// flag absent from the value table, so its space-form value stays a phantom positional
// and the blob passes through byte-identically instead — correct, just uncompacted; it
// is exercised via `CommitMisroute` and the byte-fidelity cross below, not here.)
const std::vector<FlagValue> WINDOWING_CLUSTER_FLAGS = {
    {"-pS", "url:1"},
    {"-wG", "x:y"},
    {"-pI", "a:b"},
    {"-pwG", "q:r"},
    {"-wpG", "m:n"},
    {"-S", "needle:1"},
    {"-G", "pat:2"},
    {"-I", "re:3"},
};

std::vector<std::string> build_invocation(Rng& rng, Kind kind) {
  std::vector<std::string> args;
  switch (kind) {
    case Kind::CommitMisroute: {
      // A colon-carrying flag value with NO real blob — the misroute trap.
      const FlagValue picked = rng.pick(COLON_VALUE_FLAGS);
      args.push_back(std::string(picked.first));
      args.push_back(std::string(picked.second));
      break;
    }
    case Kind::LargeUtf8:
    case Kind::Small:
    case Kind::Latin1:
    case Kind::Utf16: {
      // Optionally sprinkle blob-safe flags before the object; they must not
      // change the blob classification.
      const size_t n = rng.below(4);
      for (size_t i = 0; i < n; ++i) {
        args.push_back(std::string(rng.pick(BLOB_SAFE_FLAGS)));
      }
      break;
    }
    case Kind::Tree:
    case Kind::Bogus: {
      if (rng.chance(1, 2)) {
        args.push_back(std::string(rng.pick(BLOB_SAFE_FLAGS)));
      }
      break;
    }
    case Kind::ClusterLargeUtf8:
    case Kind::ClusterLatin1: {
      // A colon-carrying short-flag cluster the walker skips, then the blob.
      // Optionally sprinkle blob-safe flags around it — they must not change the
      // outcome. This is the exact cross that was NEVER generated before (the old
      // fuzzer only paired these clusters with a blob-less HEAD), so the blocker hid.
      if (rng.chance(1, 2)) {
        args.push_back(std::string(rng.pick(BLOB_SAFE_FLAGS)));
      }
      const FlagValue picked = rng.pick(WINDOWING_CLUSTER_FLAGS);
      args.push_back(std::string(picked.first));
      args.push_back(std::string(picked.second));
      break;
    }
    case Kind::TextconvLargeUtf8: {
      args.push_back("--textconv");
      break;
    }
    case Kind::PathspecLargeUtf8:
      break;  // trailing `-- <path>` appended after the object
  }
  args.push_back(std::string(kind_object(kind)));
  if (kind == Kind::PathspecLargeUtf8) {
    args.push_back("--");
    args.push_back("large.txt");
  }
  return args;
}

}  // namespace

// --- the fuzzer: one `#[test]`, several hundred spawned invocations ---

TEST(git_show_blob_differential, git_show_blob_classification_differential) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  Repo repo = setup_repo();
  const rtk::Path& path = repo.path;
  const rtk::Path& home = repo.home;

  const std::vector<Kind> kinds = {
      Kind::LargeUtf8,  Kind::Small,        Kind::Latin1,          Kind::Utf16,
      Kind::Tree,       Kind::CommitMisroute, Kind::Bogus,        Kind::ClusterLargeUtf8,
      Kind::ClusterLatin1, Kind::TextconvLargeUtf8, Kind::PathspecLargeUtf8,
  };

  // The draws repeat (the flag pools are small) and every process costs tens of
  // milliseconds on Windows, so each distinct invocation runs once.
  Rng rng(SEED);
  std::vector<std::pair<Kind, std::vector<std::string>>> invocations;
  for (size_t i = 0; i < ITERATIONS; ++i) {
    const Kind kind = rng.pick(kinds);
    std::pair<Kind, std::vector<std::string>> invocation(kind, build_invocation(rng, kind));
    if (std::find(invocations.begin(), invocations.end(), invocation) == invocations.end()) {
      invocations.push_back(std::move(invocation));
    }
  }

  // Ground truth per object, from `git cat-file -t`.
  std::unordered_map<std::string, std::optional<std::string>> truths;
  for (const Kind& kind : kinds) {
    const std::string object(kind_object(kind));
    truths.emplace(object, cat_file_type(path, home, object));
  }

  // Sanity-check the fixtures against ground truth before fuzzing.
  ASSERT_EQ(truths["HEAD:large.txt"], std::optional<std::string>("blob"));
  ASSERT_EQ(truths["HEAD:dir"], std::optional<std::string>("tree"));
  ASSERT_EQ(truths["HEAD"], std::optional<std::string>("commit"));
  ASSERT_EQ(truths["HEAD:does-not-exist.txt"], std::nullopt);
  std::unordered_map<std::string, std::string> plain_shows;

  // Collect failures instead of panicking mid-loop, so the incidence is measured
  // across ALL invocations (KuSh: a measured incidence is what proves no class hides).
  std::vector<std::string> misroutes;
  std::vector<std::string> silent_losses;
  std::vector<std::string> fidelity_breaks;

  for (const auto& [invocation_kind, args] : invocations) {
    const Kind kind = invocation_kind;
    std::vector<std::string_view> arg_refs;
    arg_refs.reserve(args.size());
    for (const std::string& a : args) arg_refs.push_back(a);

    const std::string object(kind_object(kind));
    const std::optional<std::string>& truth = truths[object];
    const rtk::Output out = rtk_show(path, home, arg_refs);
    const bool windowed = was_windowed(out);

    // 0 misroutes: rtk must never window anything git does not call a `blob`. The
    // only blob among our objects is the one the invocation targets, so a window
    // implies the targeted object is that blob (and truly a blob per cat-file).
    if (windowed && truth != std::optional<std::string>("blob")) {
      misroutes.push_back(fmt::format("windowed a non-blob (type {}) for `git show {}`",
                                      debug_optional(truth), rtk::str::join(args, " ")));
    }

    switch (kind) {
      // 0 silent losses: a large, recoverable UTF-8 blob must ALWAYS window.
      case Kind::LargeUtf8: {
        if (!windowed) {
          silent_losses.push_back(fmt::format("large UTF-8 blob not windowed for `git show {}`",
                                              rtk::str::join(args, " ")));
        } else {
          ASSERT_TRUE(out.status.success()) << "windowed blob show should exit 0";
        }
        break;
      }
      // Blobs rtk declines to window must be byte-identical to plain `git show`.
      case Kind::Small:
      case Kind::Latin1:
      case Kind::Utf16: {
        ASSERT_FALSE(windowed) << "small/latin1/utf16 blobs must not window: "
                               << debug_strings(args);
        auto it = plain_shows.find(object);
        if (it == plain_shows.end()) {
          it = plain_shows.emplace(object, git(path, home, {"show", object}).stdout_).first;
        }
        const std::string& plain = it->second;
        if (out.stdout_ != plain) {
          fidelity_breaks.push_back(
              fmt::format("`git show {}` differs from git (rtk {} vs git {} bytes)",
                          rtk::str::join(args, " "), out.stdout_.size(), plain.size()));
        }
        break;
      }
      // Trees, commit-misroutes and bogus objects must never window.
      case Kind::Tree:
      case Kind::CommitMisroute:
      case Kind::Bogus: {
        ASSERT_FALSE(windowed) << "non-blob must not window: " << debug_strings(args);
        break;
      }
      // BLOCKER: a colon-cluster before a large UTF-8 blob must STILL window — git
      // dumps only the blob, so failing to window is a silent savings loss. (Old
      // code misrouted this to the commit-diff path: not windowed → this fails.)
      case Kind::ClusterLargeUtf8: {
        if (!windowed) {
          silent_losses.push_back(
              fmt::format("cluster + large UTF-8 blob not windowed for `git show {}`",
                          rtk::str::join(args, " ")));
        } else {
          ASSERT_TRUE(out.status.success()) << "windowed blob show should exit 0";
        }
        break;
      }
      // BLOCKER: a colon-cluster before a Latin-1 blob must pass through
      // byte-identically to git — the old misroute lossily decoded it to U+FFFD
      // mojibake (not byte-identical → this fails on old code).
      case Kind::ClusterLatin1: {
        ASSERT_FALSE(windowed) << "latin-1 blob must never window: " << debug_strings(args);
        // Compare against git run with the SAME args, not just `git show object`:
        // the strongest invariant is "rtk == git for this exact command".
        std::vector<std::string_view> full = {"show"};
        full.insert(full.end(), arg_refs.begin(), arg_refs.end());
        const rtk::Output plain = git(path, home, full);
        if (out.stdout_ != plain.stdout_) {
          fidelity_breaks.push_back(fmt::format(
              "cluster + latin1 `git show {}` differs from git (rtk {} vs git {} bytes)",
              rtk::str::join(args, " "), out.stdout_.size(), plain.stdout_.size()));
        }
        break;
      }
      // MINOR 1/2: a content-transforming flag or a trailing pathspec makes the
      // recovery hint diverge from git's bytes, so rtk must NOT window; it passes
      // through byte-identically to git run with the SAME args.
      case Kind::TextconvLargeUtf8:
      case Kind::PathspecLargeUtf8: {
        ASSERT_FALSE(windowed) << "transform-flag / trailing-pathspec must not window: "
                               << debug_strings(args);
        std::vector<std::string_view> full = {"show"};
        full.insert(full.end(), arg_refs.begin(), arg_refs.end());
        const rtk::Output plain = git(path, home, full);
        if (out.stdout_ != plain.stdout_) {
          fidelity_breaks.push_back(
              fmt::format("`git show {}` differs from git (rtk {} vs git {} bytes)",
                          rtk::str::join(args, " "), out.stdout_.size(), plain.stdout_.size()));
        }
        break;
      }
    }
  }

  // Report incidence (KuSh: the fuzzer establishes there are no other classes hiding).
  rtk::io::eprintln(
      "differential fuzzer: {} distinct of {} drawn invocations — misroutes={}, "
      "silent_losses={}, fidelity_breaks={}",
      invocations.size(), ITERATIONS, misroutes.size(), silent_losses.size(),
      fidelity_breaks.size());
  EXPECT_TRUE(misroutes.empty()) << "misroutes: " << debug_multiline(misroutes);
  EXPECT_TRUE(silent_losses.empty()) << "silent losses: " << debug_multiline(silent_losses);
  EXPECT_TRUE(fidelity_breaks.empty()) << "fidelity breaks: " << debug_multiline(fidelity_breaks);
}

// ---- the hint's own runnability and the byte-exactness of recovery ---------------

namespace {

/// Split a hint's shell words, undoing the POSIX single-quoting `compact_blob_show` applies.
/// Only the quoting rtk itself emits is handled -- enough to run the hint as it is printed.
std::vector<std::string> split_hint_words(std::string_view cmd) {
  std::vector<std::string> words;
  std::string current;
  bool started = false;
  bool quoted = false;
  for (const auto [i, c] : rtk::str::char_indices(cmd)) {
    (void)i;
    if (c == U'\'') {
      quoted = !quoted;
      started = true;
    } else if (rtk::str::is_whitespace(c) && !quoted) {
      if (started) {
        words.push_back(std::move(current));
        current.clear();
        started = false;
      }
    } else {
      current += rtk::str::from_char(c);
      started = true;
    }
  }
  if (started) words.push_back(std::move(current));
  return words;
}

/// The bytes before `"..."` (the truncation marker), which is the windowed head.
std::string head_before_marker(std::string_view shown) {
  const std::optional<size_t> at = rtk::str::find(shown, "... (+");
  if (!at) rtk::panic("truncation marker");
  return std::string(shown.substr(0, *at));
}

/// The `N` of a `| tail -n +N]` hint, as the Rust tests parse it.
size_t tail_n_after(std::string_view rest) {
  size_t end = 0;
  while (end < rest.size() && rest[end] >= '0' && rest[end] <= '9') ++end;
  return rtk::expect(rtk::str::parse<size_t>(rest.substr(0, end)), "N parses");
}

/// `full.lines().skip(n - 1).map(|l| format!("{l}\n")).collect()`
std::string tail_lines_from(const std::string& full, size_t n) {
  const std::vector<sv> lines = rtk::str::lines(full);
  std::string tail;
  const size_t skip = n - 1;
  for (size_t i = skip; i < lines.size(); ++i) {
    tail += lines[i];
    tail += '\n';
  }
  return tail;
}

}  // namespace

/// The hint must be *runnable*, not merely well-formed: run the command it names and check it
/// returns exactly the lines the window held back.
///
/// Parsing `N` out of the hint and slicing git's own output (as the byte-exactness check below
/// does) cannot see the failure this guards -- a hint naming a command that re-windows the blob
/// and hands `tail` nothing but the hint itself.
///
/// One half of that guarantee. This runs the hint's argv directly and applies the `tail` in
/// process, so it establishes that the named command returns the rest of the blob -- not that
/// the hook leaves the hint alone, since no hook runs here. The other half is the unit test
/// `test_compact_blob_show_hint_survives_rtks_own_hook`, which puts the emitted hint through
/// the real `rewrite_command`. Neither test is sufficient on its own: a hint the hook rewrites
/// would still pass this one, and a hint the hook ignores but that returns nothing would still
/// pass that one.
TEST(git_show_blob_differential, windowed_blob_hint_command_returns_the_rest) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  Repo repo = setup_repo();
  const rtk::Path& path = repo.path;
  const rtk::Path& home = repo.home;

  const rtk::Output out = rtk_show(path, home, {"HEAD:large.txt"});
  ASSERT_TRUE(out.status.success());
  const std::string shown = out.stdout_;  // the head of a windowed blob is UTF-8
  ASSERT_TRUE(rtk::str::is_valid_utf8(shown)) << "windowed head is UTF-8";

  // `shown.rsplit_once("[see remaining: ")` → the tail after it, trimmed and with
  // the trailing `]` removed.
  const std::optional<std::pair<sv, sv>> split = rtk::str::rsplit_once(shown, "[see remaining: ");
  ASSERT_TRUE(split.has_value()) << "a windowed head carries a hint";
  const std::string hint = std::string(rtk::str::trim_end_matches(rtk::str::trim_end(split->second), ']'));

  const std::optional<std::pair<sv, sv>> tail_hint =
      rtk::str::split_once(hint, " | tail -n +");
  ASSERT_TRUE(tail_hint.has_value()) << "tail hint";
  const size_t n = rtk::expect(rtk::str::parse<size_t>(rtk::str::trim(tail_hint->second)), "N parses");

  const std::vector<std::string> words = split_hint_words(tail_hint->first);
  ASSERT_FALSE(words.empty()) << hint;
  EXPECT_EQ(words[0], "rtk") << hint;
  rtk::Command cmd = rtk::test::rtk_command();
  std::vector<std::string> rest(words.begin() + 1, words.end());
  cmd.args(rest).current_dir(path.as_str());
  isolate(cmd, home);
  const rtk::Output recalled = cmd.output().expect("run the hint's own command");
  ASSERT_TRUE(recalled.status.success())
      << "the hint's command failed: " << rtk::str::from_utf8_lossy(recalled.stderr_);
  const std::string recalled_text = recalled.stdout_;
  ASSERT_TRUE(rtk::str::is_valid_utf8(recalled_text)) << "recalled blob is UTF-8";

  const std::string head = head_before_marker(shown);
  const std::string tail = tail_lines_from(recalled_text, n);
  const rtk::Output plain = git(path, home, {"show", "HEAD:large.txt"});
  ASSERT_TRUE(rtk::str::is_valid_utf8(plain.stdout_)) << "blob is UTF-8";
  const std::string full = plain.stdout_;

  EXPECT_GT(rtk::str::lines(tail).size(), 1u)
      << "the hint returned " << rtk::str::lines(tail).size()
      << " line(s) -- it must return the rest of the blob, not just itself";
  EXPECT_EQ(head + tail, full) << "running the hint must reconstruct the blob byte-for-byte";
}

/// A companion check that the recovery hint reconstructs a windowed blob BYTE-for-byte:
/// `head_shown` ++ `git show <rev:path> | tail -n +N` == full `git show <rev:path>`.
TEST(git_show_blob_differential, windowed_blob_recovery_is_byte_exact) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  Repo repo = setup_repo();
  const rtk::Path& path = repo.path;
  const rtk::Path& home = repo.home;

  const rtk::Output out = rtk_show(path, home, {"HEAD:large.txt"});
  ASSERT_TRUE(out.status.success());
  const std::string shown = out.stdout_;
  ASSERT_TRUE(rtk::str::is_valid_utf8(shown)) << "windowed head is UTF-8";
  ASSERT_TRUE(rtk::str::contains(shown, "[see remaining: rtk proxy git "))
      << "expected a windowed head";

  // The head is everything before the hint marker.
  const std::string head = head_before_marker(shown);

  // Extract N from `| tail -n +N]`.
  size_t n = 0;
  {
    // `shown.split("| tail -n +").nth(1)`: the text after the first separator.
    std::vector<sv> pieces = rtk::str::split(shown, "| tail -n +");
    ASSERT_GE(pieces.size(), 2u) << "tail hint";
    sv after = pieces[1];
    // `.trim_end_matches(|c: char| !c.is_ascii_digit())`, then take_while is_ascii_digit.
    after = rtk::str::trim_end_matches_if(after, [](char32_t c) { return !rtk::str::is_ascii_digit(c); });
    n = tail_n_after(after);
  }

  const rtk::Output plain = git(path, home, {"show", "HEAD:large.txt"});
  ASSERT_TRUE(rtk::str::is_valid_utf8(plain.stdout_)) << "blob is UTF-8";
  const std::string full = plain.stdout_;
  // Recovery: the shown head must be a byte-exact prefix, and lines from N onward are
  // exactly the remainder.
  ASSERT_TRUE(rtk::str::starts_with(full, head))
      << "shown head is not a byte-exact prefix of git's bytes";
  const std::string tail = tail_lines_from(full, n);
  EXPECT_EQ(head + tail, full)
      << fmt::format("head + `tail -n +{}` must reconstruct the blob byte-for-byte", n);
}

/// The BLOCKER, end-to-end: `-wG x:y HEAD:large.txt` (a colon-cluster whose value the
/// walker skips) must window the real blob, and its hint — which names only the blob
/// arg, not the cluster flags — must still reconstruct the blob byte-for-byte.
TEST(git_show_blob_differential, cluster_flag_before_blob_windows_and_recovers_byte_exact) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  Repo repo = setup_repo();
  const rtk::Path& path = repo.path;
  const rtk::Path& home = repo.home;

  const rtk::Output out = rtk_show(path, home, {"-wG", "x:y", "HEAD:large.txt"});
  ASSERT_TRUE(out.status.success());
  const std::string shown = out.stdout_;
  ASSERT_TRUE(rtk::str::is_valid_utf8(shown)) << "windowed head is UTF-8";
  ASSERT_TRUE(rtk::str::contains(shown, "[see remaining: rtk proxy git "))
      << "cluster + blob must still window (blocker regression)";
  // The hint points at the blob arg alone — verify it names `HEAD:large.txt`, not the
  // `x:y` pickaxe value that the old walker mistook for the object.
  ASSERT_TRUE(rtk::str::contains(shown, "show HEAD:large.txt | tail"))
      << "hint must target the real blob arg, not the flag value";

  const std::string head = head_before_marker(shown);
  size_t n = 0;
  {
    std::vector<sv> pieces = rtk::str::split(shown, "| tail -n +");
    ASSERT_GE(pieces.size(), 2u) << "tail hint";
    n = tail_n_after(pieces[1]);
  }
  // git dumps ONLY the blob for this invocation (the colon token is `-G`'s value), so
  // the recovery target is a plain `git show HEAD:large.txt`.
  const rtk::Output plain = git(path, home, {"show", "HEAD:large.txt"});
  ASSERT_TRUE(rtk::str::is_valid_utf8(plain.stdout_)) << "blob is UTF-8";
  const std::string full = plain.stdout_;
  ASSERT_TRUE(rtk::str::starts_with(full, head))
      << "shown head is not a byte-exact prefix of git's bytes";
  const std::string tail = tail_lines_from(full, n);
  EXPECT_EQ(head + tail, full)
      << fmt::format("head + `tail -n +{}` must reconstruct the blob byte-for-byte", n);
}

/// Bare blob SHA (issue #4823): `rtk git show <blob-sha>` must be byte-for-byte identical
/// to `git show <blob-sha>`.
/// - Non-UTF-8 Latin-1 bytes must not be corrupted by lossy console decoding or U+FFFD;
/// - Small blobs must not have an extra trailing newline appended;
/// - Abbreviated hex SHAs (e.g. 7 chars) must also route to the byte-exact blob handler;
/// - Peeling syntax (e.g. `<rev>^{blob}`) must be recognized and byte-exact;
/// - Flags like `--stat` on a bare blob SHA must not divert to lossy decoding.
TEST(git_show_blob_differential, bare_blob_sha_and_peeling_byte_exact) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  Repo repo = setup_repo();
  const rtk::Path& path = repo.path;
  const rtk::Path& home = repo.home;

  // 1. Non-UTF-8 Latin-1 blob
  const std::string latin1_sha =
      std::string(rtk::str::trim(git(path, home, {"rev-parse", "HEAD:latin1.pck"}).stdout_));

  const rtk::Output git_latin1 = git(path, home, {"show", latin1_sha});
  const rtk::Output rtk_latin1 = rtk_show(path, home, {latin1_sha});
  ASSERT_TRUE(git_latin1.status.success());
  ASSERT_TRUE(rtk_latin1.status.success());
  EXPECT_EQ(rtk_latin1.stdout_, git_latin1.stdout_)
      << "rtk git show <latin1-blob-sha> must match git show byte-for-byte";

  // Sibling route: --stat with bare blob SHA
  const rtk::Output git_stat = git(path, home, {"show", "--stat", latin1_sha});
  const rtk::Output rtk_stat = rtk_show(path, home, {"--stat", latin1_sha});
  EXPECT_EQ(rtk_stat.stdout_, git_stat.stdout_)
      << "rtk git show --stat <blob-sha> must match git show byte-for-byte";

  // 2. Small blob without trailing newline (verify no extra newline is appended)
  rtk::fs::write(path.join(rtk::Path("no_newline.txt")), "caf\xe9 end").expect("write no_newline");
  git_ok(path, home, {"add", "no_newline.txt"});
  git_ok(path, home, {"commit", "-q", "-m", "no-newline"});
  const std::string no_newline_sha = std::string(
      rtk::str::trim(git(path, home, {"rev-parse", "HEAD:no_newline.txt"}).stdout_));

  const rtk::Output git_no_nl = git(path, home, {"show", no_newline_sha});
  const rtk::Output rtk_no_nl = rtk_show(path, home, {no_newline_sha});
  EXPECT_EQ(rtk_no_nl.stdout_, git_no_nl.stdout_)
      << "rtk git show <sha> without trailing newline must not gain a newline";
  EXPECT_FALSE(rtk::str::ends_with(rtk_no_nl.stdout_, "\n")) << "must not end with newline";

  // 3. Abbreviated blob SHA (e.g. 7 hex digits)
  const std::string short_sha = latin1_sha.substr(0, 7);
  const rtk::Output git_short = git(path, home, {"show", short_sha});
  const rtk::Output rtk_short = rtk_show(path, home, {short_sha});
  EXPECT_EQ(rtk_short.stdout_, git_short.stdout_)
      << "rtk git show <abbrev-sha> must match git show byte-for-byte";

  // 4. Peeling syntax: <rev>^{blob} (annotated tag peeled to blob)
  git_ok(path, home, {"tag", "-a", "-m", "tag-blob", "tag_blob", no_newline_sha});
  const rtk::Output git_peeled = git(path, home, {"show", "tag_blob^{blob}"});
  const rtk::Output rtk_peeled = rtk_show(path, home, {"tag_blob^{blob}"});
  ASSERT_TRUE(git_peeled.status.success());
  ASSERT_TRUE(rtk_peeled.status.success());
  EXPECT_EQ(rtk_peeled.stdout_, git_peeled.stdout_)
      << "rtk git show <rev>^{blob} must match git show byte-for-byte";
  EXPECT_EQ(rtk_peeled.stdout_, "caf\xe9 end");

  // 5. The other peels that land on a blob: `<tag>^{}` and `<blob>^{object}`.
  const std::string peel_object = fmt::format("{}^{{object}}", no_newline_sha);
  for (const std::string& arg : std::vector<std::string>{"tag_blob^{}", peel_object}) {
    const rtk::Output native = git(path, home, {"show", arg});
    const rtk::Output rtk = rtk_show(path, home, {arg});
    ASSERT_TRUE(native.status.success()) << "git show " << arg << " must succeed";
    EXPECT_EQ(rtk.stdout_, native.stdout_)
        << "rtk git show " << arg << " must match git show byte-for-byte";
  }

  // 6. git resolves abbreviations shorter than 7 digits (down to 4): `--short=4` yields the
  //    shortest unambiguous one in this repo.
  const std::string shortest = std::string(
      rtk::str::trim(git(path, home, {"rev-parse", "--short=4", no_newline_sha}).stdout_));
  const rtk::Output git_shortest = git(path, home, {"show", shortest});
  const rtk::Output rtk_shortest = rtk_show(path, home, {shortest});
  ASSERT_TRUE(git_shortest.status.success());
  EXPECT_EQ(rtk_shortest.stdout_, git_shortest.stdout_)
      << fmt::format("rtk git show <{}> must match git show byte-for-byte", shortest);
}

/// A bare hex id that names a COMMIT must keep rtk's compacted commit-diff: the blob probe
/// rejects it, so recognising bare ids as blob candidates does not turn every
/// `git show <sha>` into a raw passthrough.
TEST(git_show_blob_differential, bare_commit_sha_keeps_compact_commit_view) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  Repo repo = setup_repo();
  const rtk::Path& path = repo.path;
  const rtk::Path& home = repo.home;
  const std::string sha = std::string(rtk::str::trim(git(path, home, {"rev-parse", "HEAD"}).stdout_));

  for (const std::string& arg : std::vector<std::string>{sha, sha.substr(0, 7)}) {
    const rtk::Output native = git(path, home, {"show", arg});
    const rtk::Output rtk = rtk_show(path, home, {arg});
    ASSERT_TRUE(rtk.status.success()) << "rtk git show " << arg << " must succeed";
    EXPECT_NE(rtk.stdout_, native.stdout_)
        << "rtk git show <commit " << arg << "> must be compacted, not passed through";
    // The compact view opens with rtk's one-line `%h %s` summary, not git's header.
    const std::string out = rtk::str::from_utf8_lossy(rtk.stdout_);
    EXPECT_TRUE(rtk::str::starts_with(out, fmt::format("{} second", sha.substr(0, 7))))
        << "expected rtk's one-line summary, got: " << out;
  }
}
