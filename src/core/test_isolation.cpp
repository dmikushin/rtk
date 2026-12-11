// Keeps the test suite off the developer's own rtk data.
//
// A spawned rtk resolves its tracking database and tee spool exactly as a
// normal invocation does, with nothing in the child to tell that its parent
// is a test, so the redirection belongs at the call site. The scan at the
// bottom of this file enforces it.
//
// The Rust sources are two files — `test_isolation/mod.rs` and its
// `test_isolation/scratch.rs` submodule — and C++ has one translation unit for
// both: the scratch half first, then mod.rs, in the Rust module order.
//
// The whole file is inside RTK_TEST, as both Rust files are `#[cfg(test)]`
// (`#[cfg(test)] mod test_isolation` in core/mod.rs), so a binary build
// compiles nothing here.
#ifdef RTK_TEST

#include "core/test_isolation.hpp"

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/constants.hpp"
#include "core/user_dirs.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The umask the header's `with_umask` sets comes from <sys/stat.h> there.
#include <sys/types.h>
#include <unistd.h>

namespace rtk::core::test_isolation {

// ---------------------------------------------------------------------------
// src/core/test_isolation/scratch.rs
// ---------------------------------------------------------------------------

namespace scratch {

// A throwaway directory for whatever a test process would otherwise write
// under `~/.local/share/rtk/`, and the environment a child rtk or git starts
// from: what it keeps of the developer's, and what it gets pinned into that
// directory instead.
//
// `tests/common/mod.rs` compiles this file into its own target by path, so
// everything here must stay free of `crate::` references.

namespace {

// C++ needs a name before the call that uses it, where Rust's module order does
// not: these are the file's own private items, forward-declared in the order
// the public functions below reach them.
rtk::PathBuf child_home();
void isolate_environment_in(rtk::Command& cmd, const rtk::Path& root);
void remove_at_exit(const rtk::Path& dir);
void pin_home(rtk::Command& cmd, const rtk::Path& home);
void pin_git(rtk::Command& cmd);
std::vector<std::pair<std::string, std::string>> inherited();
std::vector<std::pair<std::string, std::string>> kept_from_parent();
std::vector<std::string> inherited_with_prefix(std::string_view prefix);

/// `std::env::temp_dir()` on Unix: `TMPDIR` when it is set and not empty, else
/// `/tmp`. `tempfile` builds its directories here, and `pin_git` puts git's
/// ceiling here.
rtk::PathBuf temp_dir() {
  const char* tmpdir = std::getenv("TMPDIR");
  if (tmpdir != nullptr && *tmpdir != '\0') return rtk::PathBuf(std::string(tmpdir));
  return rtk::PathBuf("/tmp");
}

}  // namespace

/// Isolate a spawned rtk: its data in this process's scratch directory, and
/// nothing from the developer's environment but what `kept` names.
///
/// The child is built without `cfg(test)`, so `user_dirs::data`'s redirect
/// does not reach it and the environment is the only channel. `RTK_DB_PATH`,
/// `RTK_TEE_DIR` and `RTK_RECALL_DB` name the files a run writes directly. The
/// rest — trust store — resolves through `dirs`,
/// which reads `XDG_DATA_HOME` on Linux and `HOME` on macOS. `XDG_CONFIG_HOME`
/// joins them so a child reads the same configuration on every machine.
///
/// Windows resolves its known folders through the shell API rather than the
/// environment, so there only the named files are redirected; the profile
/// variables are pinned for the tools a child runs, which read them instead.
void isolate_rtk(rtk::Command& cmd) { isolate_rtk_in(cmd, child_home()); }

/// The environment [`isolate_rtk`] gives a child, leaving where the command
/// starts alone: for a native tool or git whose output a test compares with
/// the child's, so what only the developer's shell exports, a ripgrep
/// configuration file or `COLUMNS` say, reaches neither side rather than one.
void isolate_environment(rtk::Command& cmd) { isolate_environment_in(cmd, child_home()); }

/// The home a child gets from [`isolate_rtk`], whose configuration the git a
/// test runs reads too.
namespace {
rtk::PathBuf child_home() { return scratch_dir().join(rtk::Path("home")); }
}  // namespace

/// [`isolate_rtk`], with `root` standing in for the scratch directory:
/// a unit test that has its own root hands the child the same one, so what it
/// writes in-process and what the child reads are the same files.
void isolate_rtk_in(rtk::Command& cmd, const rtk::Path& root) {
  // The child starts in the root's project directory, where an in-process
  // test with the same root looks too, rather than in the checkout the tests
  // run from, whose untracked settings (`.claude/settings.local.json`) its
  // project lookups would read. A test that wants a project of its own sets
  // `current_dir` afterwards.
  const rtk::PathBuf project = root.join(rtk::Path("project"));
  const rtk::Result<rtk::Unit> made = rtk::fs::create_dir_all(project);
  if (made.is_err()) {
    rtk::panic(fmt::format("create the child's project directory {}: {}", project.display(),
                           made.error().to_string()));
  }
  cmd.current_dir(project.as_str());
  isolate_environment_in(cmd, root);
}

/// [`isolate_environment`], with `root` standing in for the scratch directory.
namespace {
void isolate_environment_in(rtk::Command& cmd, const rtk::Path& root) {
  // A child is built without `cfg(test)`, so it obeys every variable it
  // inherits, and so does every tool it runs: rtk's own (`RTK_TEE=0`, …), the
  // agents' directories, and the options a shell script takes from its
  // environment would make it behave as the developer's shell has it, or write
  // where their directories are. It starts from an empty environment and keeps
  // only what `kept` names, so the paths pinned next stand, and a test that
  // wants a variable sets it on the command afterwards.
  cmd.env_clear();
  for (auto& [name, value] : kept_from_parent()) cmd.env(std::move(name), std::move(value));
  // The git a child runs sees the same repository and configuration as the
  // raw git a test compares it with. The locale is left to the test: one
  // comparing the child's output with a native tool pins both or neither.
  pin_git(cmd);
  pin_home(cmd, root);

  cmd.env("RTK_DB_PATH", root.join(rtk::Path("rtk")).join(rtk::Path("history.db")).as_str())
      .env("RTK_TEE_DIR", root.join(rtk::Path("rtk")).join(rtk::Path("tee")).as_str())
      .env("RTK_RECALL_DB", root.join(rtk::Path("rtk")).join(rtk::Path("recall.db")).as_str())
      .env("XDG_DATA_HOME", root.as_str());
  // The profile a Windows tool the child runs reads from the environment, as
  // cargo and git do, rather than through the shell API, goes with the rest of
  // `#[cfg(windows)]` (PORTING.md, Platform).
}
}  // namespace

/// This process's scratch directory, named by `tempfile` so nothing can
/// pre-empt the path.
///
/// rtk chmods its database's parent to 0700 via `create_private_dir`, so the
/// database needs a directory of rtk's own rather than the shared temp root.
const rtk::Path& scratch_dir() {
  // `static DIR: LazyLock<PathBuf>`, as PORTING.md maps a LazyLock: a
  // function-local static.
  static const rtk::PathBuf DIR = [] {
    // `tempfile::Builder::new().prefix("rtk-test-").tempdir()..keep()`:
    // mkdtemp names the directory unguessably and creates it 0700, which is
    // what `tempfile` does, and `.keep()` is nothing to do because nothing
    // here would ever have dropped it.
    std::string templ = temp_dir().join(rtk::Path("rtk-test-XXXXXX")).as_str();
    std::vector<char> buf(templ.begin(), templ.end());
    buf.push_back('\0');
    if (::mkdtemp(buf.data()) == nullptr) {
      rtk::panic(fmt::format("create scratch directory for test data: {}",
                             rtk::IoError::from_errno(errno).message));
    }
    const rtk::PathBuf dir(std::string(buf.data()));
    remove_at_exit(dir);
    return dir;
  }();
  return DIR;
}

namespace {

/// Delete `dir` when the test binary exits.
///
/// The directory outlives every test in the process, so it is held in a
/// `static`, which Rust does not drop. `exit(3)` runs the handler registered
/// here whether the run passed or failed.
///
/// Two cases leave the directory in place: a run killed by a signal, and any
/// non-Unix platform, where there is no `atexit` to hand this to.
void remove_at_exit(const rtk::Path& dir) {
  // `static DOOMED: OnceLock<PathBuf>`: the handler reads it, so it outlives
  // the call, and only the first `set` wins.
  static std::optional<rtk::PathBuf> DOOMED;
  static const pid_t owner = ::getpid();
  static const bool registered = [] {
    std::atexit([] {
      // A forked test child inherits this handler, but not the directory's ownership.
      if (::getpid() == owner && DOOMED) {
        // nosemgrep: filesystem-deletion -- test-only cleanup of this process's own scratch directory, not production/user data.
        (void)rtk::fs::remove_dir_all(*DOOMED);
      }
    });
    return true;
  }();
  (void)registered;
  // `if DOOMED.set(dir.to_path_buf()).is_ok()`
  if (!DOOMED) DOOMED = dir;
}

}  // namespace

/// What a child keeps from the developer's environment, beyond what isolation
/// pins: where its tools are (`PATH`), what a tool installed outside the
/// system's directories needs to start (`LD_LIBRARY_PATH`, and nix-ld's loader
/// and libraries for a binary built for another distribution), and where
/// temporary files go (`TMPDIR`), whose path a socket there must fit within;
/// the locale and the time zone with the data and character set converters
/// they load, which a test comparing the child's output with a native tool
/// pins for both or neither; the toolchain rustup sets for the tools it
/// proxies, so a child's `cargo` is the suite's once `HOME` no longer leads to
/// it, though with `CARGO_HOME` under the scratch home (a test binary run
/// outside cargo has the rustup variables only if the shell exports them); and
/// the roots where proto and volta keep the toolchains their shims on `PATH`
/// run, when the shell exports them. `RUSTUP_HOME`, `PROTO_HOME` and
/// `VOLTA_HOME` are the developer's own directories, where those managers write
/// their bookkeeping and logs, and where volta, or proto set to auto-install,
/// installs a version a project asks for: the price of a child running the
/// developer's toolchains at all.
namespace {
constexpr std::string_view KEPT[] = {
    "PATH",
    "LD_LIBRARY_PATH",
    "NIX_LD",
    "NIX_LD_LIBRARY_PATH",
    "TMPDIR",
    "LANG",
    "LANGUAGE",
    "LC_ALL",
    "LC_ADDRESS",
    "LC_COLLATE",
    "LC_CTYPE",
    "LC_IDENTIFICATION",
    "LC_MEASUREMENT",
    "LC_MESSAGES",
    "LC_MONETARY",
    "LC_NAME",
    "LC_NUMERIC",
    "LC_PAPER",
    "LC_TELEPHONE",
    "LC_TIME",
    "LOCALE_ARCHIVE",
    "LOCPATH",
    "GUIX_LOCPATH",
    "NLSPATH",
    "GCONV_PATH",
    "TZ",
    "TZDIR",
    "RUSTUP_HOME",
    "RUSTUP_TOOLCHAIN",
    "PROTO_HOME",
    "VOLTA_HOME",
};
}  // namespace

/// Whether a child keeps `name` from the developer's environment. Windows
/// matches variable names regardless of case, every other platform exactly.
bool kept(std::string_view name) {
  // `KEPT.iter().any(|kept| *kept == name)`; the Windows arm, and
  // `WINDOWS_KEPT` with it, drops with `#[cfg(windows)]`.
  for (std::string_view kept_name : KEPT) {
    if (kept_name == name) return true;
  }
  return false;
}

namespace {

/// The developer's values of the variables a child keeps.
std::vector<std::pair<std::string, std::string>> kept_from_parent() {
  std::vector<std::pair<std::string, std::string>> out;
  for (auto& [name, value] : inherited()) {
    if (kept(name)) out.emplace_back(std::move(name), std::move(value));
  }
  return out;
}

/// The environment this process inherited from the developer's shell. Every
/// read of it in this file goes through here, the one read site the scan of
/// direct environment reads allows the file.
std::vector<std::pair<std::string, std::string>> inherited() {
  // `std::env::vars_os()`, which is `environ` split into name and value. A
  // string without a `=` names no variable and is skipped, as `vars_os` skips
  // it. The walk is a snapshot: `environ` is the C library's own array and is
  // read once here rather than held across the walk.
  std::vector<std::pair<std::string, std::string>> out;
  for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
    const std::string_view entry(*e);
    const std::optional<size_t> eq = rtk::str::find(entry, '=');
    if (!eq) continue;
    out.emplace_back(std::string(rtk::str::slice(entry, 0, *eq)),
                     std::string(rtk::str::slice(entry, *eq + 1)));
  }
  return out;
}

}  // namespace

/// Run git as nothing on the developer's machine configures it, in the
/// environment an rtk child's git gets: no global or system configuration, no
/// `~/.config/git/ignore` or `attributes`, an empty template for `git init`, no
/// repository above the temporary directory, and nothing their shell exports
/// but what `kept` names, so none of the `GIT_` variables that point git at
/// another repository, add configuration, swap the diff tool or trace to
/// stderr; and messages in English. A signing requirement, a hook in an init
/// template, an excluded file pattern or an exported `GIT_DIR` would otherwise
/// fail a test's setup, or change what it compares. It clears whatever the
/// command set before, so call it before setting the test's own variables.
void isolate_git(rtk::Command& cmd) {
  isolate_environment(cmd);
  cmd.env("LC_ALL", "C").env_remove("LANGUAGE");
}

/// The configuration half of [`isolate_git`], for the git rtk's own code spawns
/// in a test, which inherits the test process's environment: it removes the
/// `GIT_` variables and pins git's configuration, and leaves the locale alone,
/// since which language that git speaks is rtk's decision and part of what the
/// test checks.
void isolate_git_config(rtk::Command& cmd) {
  for (std::string& name : inherited_with_prefix("GIT_")) cmd.env_remove(std::move(name));
  pin_home(cmd, child_home());
  pin_git(cmd);
}

/// Make `home` the home, and its `.config` the configuration directory, of
/// the command and of the git it runs, creating it for a command that runs
/// before any rtk child has.
namespace {
void pin_home(rtk::Command& cmd, const rtk::Path& home) {
  const rtk::Result<rtk::Unit> made = rtk::fs::create_dir_all(home);
  if (made.is_err()) {
    rtk::panic(fmt::format("create the child's home {}: {}", home.display(),
                           made.error().to_string()));
  }
  cmd.env("XDG_CONFIG_HOME", home.join(rtk::Path(".config")).as_str())
      .env("HOME", home.as_str());
}
}  // namespace

/// Point git at no global or system configuration, an empty template for
/// `git init`, and no repository above the temporary directory.
namespace {
void pin_git(rtk::Command& cmd) {
  // `static TEMPLATE: LazyLock<PathBuf>`: a function-local static.
  static const rtk::PathBuf TEMPLATE = [] {
    // An empty template copies nothing; one that does not exist makes
    // `git init` warn.
    const rtk::PathBuf template_dir = scratch_dir().join(rtk::Path("git-template"));
    (void)rtk::fs::create_dir_all(template_dir);
    return template_dir;
  }();
  cmd.env("GIT_CONFIG_GLOBAL", scratch_dir().join(rtk::Path("no-gitconfig")).as_str())
      .env("GIT_CONFIG_NOSYSTEM", "1")
      .env("GIT_TEMPLATE_DIR", TEMPLATE.as_str())
      // No search for a repository above the temporary directory, where a
      // test's directories live: one found there — on Windows the temporary
      // directory sits under the profile, which may be a dotfiles repository —
      // would answer for the directory the test gave.
      .env("GIT_CEILING_DIRECTORIES", temp_dir().as_str());
}
}  // namespace

/// A temporary directory inside this process's scratch directory, removed
/// with the rest of it should the test not get to drop it, and inside the
/// reach of `user_dirs::working_dir` for a test that moves into it.
TempDir tempdir() {
  // `tempfile::Builder::new().prefix("t-").tempdir_in(scratch_dir())`:
  // mkdtemp with that prefix, inside the scratch directory.
  std::string templ = scratch_dir().join(rtk::Path("t-XXXXXX")).as_str();
  std::vector<char> buf(templ.begin(), templ.end());
  buf.push_back('\0');
  if (::mkdtemp(buf.data()) == nullptr) {
    rtk::panic(fmt::format("create a temporary directory in the scratch directory: {}",
                           rtk::IoError::from_errno(errno).message));
  }
  return TempDir(rtk::PathBuf(std::string(buf.data())));
}

/// A throwaway git repository with one commit, set up with git isolated as
/// [`isolate_git`] runs it and its identity set locally, so it works with no
/// user git configuration at all. The `TempDir` deletes it on drop, so keep it
/// alive for the test.
TempDir temp_git_repo() {
  TempDir dir = tempdir();
  const std::vector<std::vector<std::string_view>> setups = {
      {"init", "-q", "-b", "main"},
      {"config", "user.email", "rtk-test@example.invalid"},
      {"config", "user.name", "rtk test"},
      {"commit", "-q", "--allow-empty", "-m", "init"},
  };
  for (const auto& args : setups) {
    rtk::Command git("git");
    git.args(args).current_dir(dir.path().as_str());
    isolate_git(git);
    const rtk::Result<rtk::Output> out = git.output();
    if (!(out.is_ok() && out.value().status.success())) {
      // `{args:?}`: Rust's Debug of a `&[&str]` is `["init", "-q", "-b", "main"]`.
      std::string debug = "[";
      for (size_t i = 0; i < args.size(); ++i) {
        if (i != 0) debug += ", ";
        debug += rtk::str::debug(args[i]);
      }
      debug += "]";
      rtk::panic(fmt::format("git setup failed: {}", debug));
    }
  }
  return dir;
}

/// The inherited variables whose names start with `prefix`, in any case:
/// Windows looks names up without regard to it.
namespace {
std::vector<std::string> inherited_with_prefix(std::string_view prefix) {
  std::vector<std::string> out;
  for (auto& [name, value] : inherited()) {
    if (rtk::str::starts_with(rtk::str::to_ascii_uppercase(name), prefix)) {
      out.push_back(std::move(name));
    }
  }
  return out;
}
}  // namespace

}  // namespace scratch

// `pub use scratch::{isolate_git, isolate_git_config, scratch_dir, temp_git_repo, tempdir};`
// is the `using` block in the header.

// ---------------------------------------------------------------------------
// src/core/test_isolation/mod.rs
// ---------------------------------------------------------------------------
// mod.rs's `mod scratch;` and `use` lines vanish: `namespace scratch` above is
// the submodule, and the header carries every declaration.

/// Drop: removes the directory.
TempDir::~TempDir() {
  if (path_) (void)rtk::fs::remove_dir_all(*path_);
}

TempDir::TempDir(TempDir&& o) noexcept : path_(std::move(o.path_)) { o.path_.reset(); }

TempDir& TempDir::operator=(TempDir&& o) noexcept {
  if (this != &o) {
    if (path_) (void)rtk::fs::remove_dir_all(*path_);
    path_ = std::move(o.path_);
    o.path_.reset();
  }
  return *this;
}

/// TempDir::keep: the directory stops being removed and its path comes back.
rtk::PathBuf TempDir::keep() {
  // `self.path.take().expect("cannot keep a TempDir more than once")`:
  // keeping a second time, or keeping one already moved from, panics.
  if (!path_) rtk::panic("cannot keep a TempDir more than once");
  rtk::PathBuf path = std::move(*path_);
  path_.reset();
  return path;
}

/// This thread's stand-in for the user's directories: the directory a test
/// gave [`with_root`], or else `home` in the process's scratch directory.
///
/// Not the scratch directory itself: that is the top of every upward search a
/// test makes from a directory of its own, and a `.claude` another test
/// installed in a shared home would turn up there as a project's.
rtk::PathBuf root() {
  // `ROOT.with(|root| root.borrow().clone()).unwrap_or_else(|| scratch_dir().join("home"))`
  if (detail::ROOT) return *detail::ROOT;
  return scratch_dir().join(rtk::Path("home"));
}

// `with_root` and its `thread_local! { static ROOT }` live in the header: the
// guard has to reach the thread-local, and a template's body is translated
// there (PORTING.md, Headers).

/// Drop: puts the previous answer back.
Entered::~Entered() { detail::ENTERED = std::move(previous_); }

Entered::Entered(Entered&& o) noexcept : previous_(std::move(o.previous_)) { o.previous_.reset(); }

Entered& Entered::operator=(Entered&& o) noexcept {
  if (this != &o) {
    detail::ENTERED = std::move(previous_);
    previous_ = std::move(o.previous_);
    o.previous_.reset();
  }
  return *this;
}

/// Enter `dir` for as long as the returned guard lives. `dir` must lie in the
/// scratch directory, the only place `user_dirs::working_dir` answers from.
Entered enter(const rtk::Path& dir) {
  // `assert!(in_scratch(dir), "…", dir.display())`
  if (!in_scratch(dir)) {
    rtk::panic(fmt::format(
        "enter a test_isolation::tempdir(), not {}: user_dirs::working_dir answers "
        "only inside the scratch directory",
        dir.display()));
  }
  // `Entered(ENTERED.with(|entered| entered.borrow_mut().replace(dir.to_path_buf())))`
  return Entered(std::exchange(detail::ENTERED, rtk::PathBuf(dir)));
}

/// The directory this thread [`enter`]ed, while the guard lives.
std::optional<rtk::PathBuf> entered() { return detail::ENTERED; }

/// Whether `path` lies inside the scratch directory, as spelt or with links
/// resolved: the working directory comes back resolved (`/private/var/…` on
/// macOS), while the scratch path is spelt as the temporary directory was.
bool in_scratch(const rtk::Path& path) {
  // `static RESOLVED: LazyLock<PathBuf>`: a function-local static.
  static const rtk::PathBuf RESOLVED = [] {
    // `scratch_dir().canonicalize().unwrap_or_else(|_| scratch_dir().to_path_buf())`
    rtk::Result<rtk::Path> resolved = rtk::fs::canonicalize(scratch_dir());
    if (resolved.is_err()) return scratch_dir();
    return resolved.value();
  }();
  return path.starts_with(scratch_dir()) || path.starts_with(RESOLVED);
}

/// This thread's stand-in for the project a command runs in, when the test has
/// not entered a directory of its own: `project` under [`root`], empty until
/// something writes there. Apart from the home, so a local install that lands
/// in the home instead is caught.
rtk::PathBuf project() {
  const rtk::PathBuf project_dir = root().join(rtk::Path("project"));
  // `std::fs::create_dir_all(&project).expect("create the test's project directory")`
  (void)rtk::expect(rtk::fs::create_dir_all(project_dir).ok(),
                    "create the test's project directory");
  return project_dir;
}

/// This thread's stand-in for `~/.local/share/rtk`.
namespace {
rtk::PathBuf data_dir() {
  // `user_dirs::data().expect("a test build always resolves a data dir")`
  return rtk::expect(rtk::core::user_dirs::data(), "a test build always resolves a data dir");
}
}  // namespace

/// The tracking database for this test thread's root.
rtk::PathBuf db_path() { return data_dir().join(rtk::Path(rtk::core::constants::HISTORY_DB)); }

/// The binary the spawn tests exercise, in the same profile and target
/// directory as the harness asking for it. Private, so no test outside this
/// module can hand the binary to `Command::new` itself.
///
/// `tests/` gets this from `CARGO_BIN_EXE_rtk`, which cargo sets only for
/// integration targets; CMake hands the C++ build's own binary over the same
/// way, as the `RTK_BINARY_PATH` compile definition. It is always defined —
/// the full build names the `rtk` target's file, a restricted build the path
/// the target would land at — so the fallback exists only for a translation
/// unit compiled outside CMake.
namespace {
rtk::PathBuf rtk_bin() {
#ifdef RTK_BINARY_PATH
  return rtk::PathBuf(RTK_BINARY_PATH);
#else
  // The Rust code's last resort is `CARGO_MANIFEST_DIR/target/debug/rtk`; C++
  // has no such layout to guess at, so the bare name goes to `Command`, which
  // searches `PATH`, and `rtk_command`'s assert reports where it looked.
  return rtk::PathBuf("rtk");
#endif
}

/// When the binary's inputs were last touched, or `None` if the sources are
/// not there to look at: the sources the build compiles and the files it
/// reads, so a binary left over from an earlier build is not spawned as though
/// it were current.
///
/// The Rust original lists `.rs`/`.toml` sources under `src/`, the files
/// `include_str!` names outside the test fixtures, and `build.rs` with
/// `Cargo.toml`/`Cargo.lock`. C++ has no `include_str!` and no build script:
/// every `.cpp`/`.hpp` under `src` is compiled, and `CMakeLists.txt`
/// is the build's own file, so those are what it looks at.
std::optional<rtk::SystemTime> newest_source_change() {
  const rtk::PathBuf root(RTK_SOURCE_ROOT);
  std::vector<rtk::PathBuf> sources;
  for (rtk::PathBuf& f : source_files(root.join(rtk::Path("src")))) {
    const std::optional<std::string> ext = f.extension();
    if (ext && (*ext == "cpp" || *ext == "hpp")) sources.push_back(std::move(f));
  }
  std::vector<rtk::PathBuf> candidates = std::move(sources);
  candidates.push_back(root.join(rtk::Path("CMakeLists.txt")));
  std::optional<rtk::SystemTime> newest;
  for (const rtk::PathBuf& f : candidates) {
    const rtk::Result<rtk::fs::Metadata> metadata = rtk::fs::metadata(f);
    if (metadata.is_err()) continue;
    const rtk::SystemTime modified = metadata.value().modified;
    if (!newest || modified > *newest) newest = modified;
  }
  return newest;
}
}  // namespace

/// Whether the binary has been built, and built since the last edit to what
/// goes into it.
///
/// For a test that is not `#[ignore]`d and so has to skip quietly rather than
/// fail. `cargo test --all` rebuilds and uplifts the bin because the
/// integration targets need it, but `cargo test --bin rtk` builds only the
/// harness — the binary left over from an earlier build would otherwise be
/// spawned as though it were current.
bool rtk_binary_is_built() {
  // `let Ok(built) = std::fs::metadata(rtk_bin()).and_then(|m| m.modified()) else { return false }`
  const rtk::Result<rtk::fs::Metadata> metadata = rtk::fs::metadata(rtk_bin());
  if (metadata.is_err()) return false;
  const rtk::SystemTime built = metadata.value().modified;
  if (const std::optional<rtk::SystemTime> newest = newest_source_change()) {
    return built >= *newest;
  }
  return true;
}

/// Every file under `dir`.
namespace {
std::vector<rtk::PathBuf> files_under(const rtk::Path& dir) {
  // `let Ok(entries) = std::fs::read_dir(dir) else { return Vec::new() }`
  std::vector<rtk::PathBuf> out;
  rtk::Result<std::vector<rtk::fs::DirEntry>> entries = rtk::fs::read_dir(dir);
  if (entries.is_err()) return out;
  for (rtk::fs::DirEntry& entry : entries.value()) {
    if (entry.path.is_dir()) {
      for (rtk::PathBuf& nested : files_under(entry.path)) out.push_back(std::move(nested));
    } else {
      out.push_back(entry.path);
    }
  }
  return out;
}
}  // namespace

/// Build a `Command` for the rtk binary, isolated by [`isolate_rtk_in`] into
/// this thread's [`root`]: the scratch directory, or the test's own.
///
/// `tests/common/mod.rs` holds the twin of this for the integration tests.
rtk::Command rtk_command() {
  const rtk::PathBuf bin = rtk_bin();
  // `assert!(bin.exists(), "rtk binary not found at {} — run `cargo build` first", ..)`
  if (!bin.exists()) {
    rtk::panic(fmt::format(
        "rtk binary not found at {} — run `cargo build` first", bin.display()));
  }
  // nosemgrep: dynamic-command-execution — rtk_bin's own build artefact, not a caller's program name
  rtk::Command cmd(bin.as_str());
  scratch::isolate_rtk_in(cmd, root());
  return cmd;
}

// ---------------------------------------------------------------------------
// The scan's patterns and helpers (mod.rs, after `rtk_command`).
// ---------------------------------------------------------------------------

namespace detail {

/// A use of the C library's home lookup, or a system path lookup: `getpwuid`,
/// `getpwuid_r`, `getpwnam`, `getpwnam_r`, and `confstr`, whose `_CS_PATH` is
/// where a program that has no `PATH` looks.
///
/// The C++ counterpart of the `dirs`/`home` crates this scan was written
/// against, which the Rust pattern matched by naming them. Environment reads
/// are not here: they are [`ENV_READ`]'s and [`ENV_READ_BY_NAME`]'s, which is
/// what lets [`DIRECT_READS`] exempt one read without exempting the file —
/// `DIRS_USE` matches have no exemption path. Word boundaries keep `getpwnam`
/// out of `getpwname` and the like.
const rtk::Regex& DIRS_USE() {
  static const rtk::Regex re(R"(\b(?:getpwuid|getpwuid_r|getpwnam|getpwnam_r|confstr)\b)");
  return re;
}

/// An environment read — `getenv` or `secure_getenv` — up to its opening
/// parenthesis. [`call_text`] takes it on to the closing one.
///
/// The Rust pattern captured a `user_env::` in front of the call, because the
/// accessor there was spelled `user_env::var`; C++ has no `user_env::getenv`,
/// and a read through the accessor is `user_env::var`/`var_os`, which this
/// pattern does not match at all — so there is nothing to capture, and the
/// test has no "the read went through the accessor" branch to skip on.
///
/// `environ` is [`ENV_READ_BY_NAME`]'s: it is an array, not a call, so there
/// is no argument for `call_text` to take on.
const rtk::Regex& ENV_READ() {
  static const rtk::Regex re(R"(\b(?:secure_)?getenv\s*\()");
  return re;
}

/// An environment read named without being called — `environ` indexed or
/// walked directly, or `getenv` handed on as a value: followed by something
/// that is neither whitespace, nor an opening parenthesis, nor a word
/// character, the third alternative the Rust pattern used (the regex crate has
/// no look-around, and neither does this one). `getenv;`, `getenv,` and
/// `getenv)` match; `getenv("X")` is [`ENV_READ`]'s.
const rtk::Regex& ENV_READ_BY_NAME() {
  static const rtk::Regex re(R"(\b(?:environ\b|(?:secure_)?getenv\s*[^\s(\w]))");
  return re;
}

/// A read of the process's working directory, which `user_dirs::current_dir`
/// answers for code that runs under a test: `getcwd`, or
/// `std::filesystem::current_path`, which answers the same question. Relative
/// paths resolve against it too, and no scan sees those;
/// `user_dirs::in_working_dir` is their counterpart.
const rtk::Regex& CURRENT_DIR_READ() {
  static const rtk::Regex re(R"(\b(?:getcwd|current_path)\s*\()");
  return re;
}

/// A read through the accessors — `user_dirs::env_path`, `user_env::var` or
/// `user_env::var_os` — up to its opening parenthesis.
const rtk::Regex& ACCESSOR_READ() {
  static const rtk::Regex re(R"(\b(?:env_path|user_env::var(?:_os)?)\s*\()");
  return re;
}

/// A call from `start` through the parenthesis matching the one that ends
/// `head`, with its argument, however deeply that nests. The whole rest of the
/// file when the parentheses never balance, so a malformed read still shows.
///
/// Returns `(text, arg)`: the whole call, and the trimmed argument.
std::pair<std::string_view, std::string_view> call_text(std::string_view code, const rtk::Match& head) {
  const size_t open = head.end() - 1;
  size_t depth = 0;
  for (const auto& [offset, c] : rtk::str::char_indices(rtk::str::slice(code, open))) {
    if (c == '(') {
      ++depth;
    } else if (c == ')') {
      --depth;
      if (depth == 0) {
        const size_t close = open + offset;
        return {rtk::str::slice(code, head.start(), close + 1),
                rtk::str::trim(rtk::str::slice(code, open + 1, close))};
      }
    }
  }
  return {rtk::str::slice(code, head.start()), rtk::str::slice(code, open + 1)};
}

/// Where the item starting in `code` ends, as [`without_test_items`] reads it.
std::size_t item_end(std::string_view code) {
  size_t depth = 0;
  const std::vector<std::pair<size_t, char32_t>> chars = rtk::str::char_indices(code);
  size_t i = 0;
  while (i < chars.size()) {
    const auto [at, c] = chars[i];
    ++i;
    switch (c) {
      case '"':
        while (i < chars.size()) {
          const char32_t inner = chars[i].second;
          ++i;
          if (inner == '\\') {
            ++i;
          } else if (inner == '"') {
            break;
          }
        }
        break;
      case '\'':
        if (rtk::str::starts_with(rtk::str::slice(code, at), "'{'") ||
            rtk::str::starts_with(rtk::str::slice(code, at), "'}'")) {
          i += 2;
        }
        break;
      case ';':
        if (depth == 0) return at + 1;
        break;
      case '{':
        ++depth;
        break;
      case '}':
        depth = depth == 0 ? 0 : depth - 1;
        if (depth == 0) return at + 1;
        break;
      default:
        break;
    }
  }
  return code.size();
}

/// The environment variable an accessor call names: a literal names itself.
/// `None` for anything else, such as a name built at run time.
std::optional<std::string> env_var_name(std::string_view arg) {
  // `arg.strip_prefix('"').and_then(|a| a.strip_suffix('"')).map(str::to_string)`
  const std::optional<std::string_view> body = rtk::str::strip_prefix(arg, '"');
  if (!body) return std::nullopt;
  const std::optional<std::string_view> inner = rtk::str::strip_suffix(*body, '"');
  if (!inner) return std::nullopt;
  return std::string(*inner);
}

/// Source files under `src/`, as repository-relative paths with their code:
/// every line but `//` comments, so prose naming a pattern is not a use of it.
///
/// The Rust scan walked `*.rs`; the C++ tree's text is in `*.cpp` and `*.hpp`,
/// so [`source_files`] is what it walks. A line inside a block comment is not
/// a `//` line and stays, exactly as the Rust scan let it.
std::vector<std::pair<std::string, std::string>> source_code() {
  const rtk::PathBuf root(RTK_SOURCE_ROOT);
  std::vector<std::pair<std::string, std::string>> out;
  for (const rtk::PathBuf& path : source_files(root.join(rtk::Path("src")))) {
    const std::optional<rtk::Path> relative = path.strip_prefix(root);
    std::string name = (relative ? *relative : path).display();
    std::replace(name.begin(), name.end(), '\\', '/');
    // `compat/` is Rust's std and its `dirs`/`env` crates in C++: it *is* the
    // layer that reads the environment and the working directory, exactly as
    // the crate code the Rust scan never looked at. Scanning it would refuse
    // the very calls `user_env` and `user_dirs` forward to.
    if (rtk::str::starts_with(name, "src/compat/")) continue;
    const std::string text = rtk::fs::read_to_string(path).expect("read source");
    std::string code;
    bool first = true;
    for (std::string_view line : rtk::str::lines(text)) {
      if (rtk::str::starts_with(rtk::str::trim_start(line), "//")) continue;
      if (!first) code.push_back('\n');
      code.append(line);
      first = false;
    }
    out.emplace_back(std::move(name), std::move(code));
  }
  return out;
}

#ifdef __linux__
/// The half of `user_dirs_agree_with_the_child` that both halves of that test
/// run: once with the scratch root, once with a `with_root` of the test's own.
///
/// `assert_eq!` here fails a test by panicking, which is what C++ has too:
/// gtest reports the `rtk::Panic` that escapes, with the message Rust prints.
void assert_user_dirs_agree_with_the_child() {
  // Never spawned: built as `rtk_command` builds it, to read back what
  // `isolate_rtk_in` sets.
  rtk::Command cmd("rtk");
  scratch::isolate_rtk_in(cmd, root());
  auto child = [&cmd](std::string_view name) -> rtk::PathBuf {
    for (const auto& [key, value] : cmd.get_envs()) {
      if (key != name) continue;
      if (!value) rtk::panic(fmt::format("isolate_rtk pins {}", name));
      return rtk::PathBuf(*value);
    }
    rtk::panic(fmt::format("isolate_rtk pins {}", name));
  };
  auto assert_eq_path = [](const rtk::Path& left, const rtk::Path& right) {
    if (left == right) return;
    // `assert_eq!`'s own message, as the Rust helper's failures print it.
    rtk::panic(fmt::format("assertion `left == right` failed\n  left: {}\n right: {}",
                           left.display(), right.display()));
  };
  const std::string_view rtk = rtk::core::constants::RTK_DATA_DIR;
  // `user_dirs::config().expect(..) == child("XDG_CONFIG_HOME").join(rtk)`
  assert_eq_path(rtk::expect(rtk::core::user_dirs::config(),
                             "a test build always resolves a config dir"),
                 child("XDG_CONFIG_HOME").join(rtk::Path(rtk)));
  // `user_dirs::data().expect(..) == child("XDG_DATA_HOME").join(rtk)`
  assert_eq_path(rtk::expect(rtk::core::user_dirs::data(),
                             "a test build always resolves a data dir"),
                 child("XDG_DATA_HOME").join(rtk::Path(rtk)));
}
#endif

/// Every `*.cpp` and `*.hpp` file under `dir`, sorted, so that the scan's
/// "did it reach the resolvers" check compares lists that do not depend on the
/// order the filesystem returns entries in.
std::vector<rtk::PathBuf> source_files(const rtk::Path& dir) {
  const rtk::Result<std::vector<rtk::fs::DirEntry>> entries = rtk::fs::read_dir(dir);
  if (entries.is_err()) return {};
  std::vector<rtk::PathBuf> out;
  for (const rtk::fs::DirEntry& entry : entries.value()) {
    if (entry.path.is_dir()) {
      for (rtk::PathBuf& nested : source_files(entry.path)) out.push_back(std::move(nested));
      continue;
    }
    const std::optional<std::string> ext = entry.path.extension();
    if (ext && (*ext == "cpp" || *ext == "hpp")) out.push_back(entry.path);
  }
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace detail

/// `code` without its `#[cfg(test)]` items: the test modules, and the
/// test-only helpers beside them, which may look at the real working directory
/// — `Entered` has to, to put it back. An item runs to its first `;` or to the
/// brace closing its first `{`, whichever comes first; braces inside string and
/// character literals are skipped. The attribute on anything smaller than an
/// item — a statement, a field, a match arm — strips too much, which only ever
/// hides code from the scan.
///
/// C++ spells the attribute `#ifdef RTK_TEST`, so a block guarded by it is
/// stripped too, through its matching `#endif`. Both spellings are handled, in
/// that order, because the label scan still reads the Rust tree with this
/// function until the Rust tree is deleted.
std::string without_test_items(std::string_view code) {
  std::string kept;
  kept.reserve(code.size());
  std::string_view rest = code;
  // Rust items: `while let Some(at) = rest.find("#[cfg(test)]")`.
  while (true) {
    const size_t at = rest.find("#[cfg(test)]");
    if (at == std::string_view::npos) break;
    kept.append(rest.substr(0, at));
    const std::string_view after = rest.substr(at + std::string_view("#[cfg(test)]").size());
    rest = after.substr(detail::item_end(after));
  }
  // C++ items: a line starting with `#ifdef RTK_TEST`, through the `#endif`
  // that closes it, counting the `#if*` blocks opened inside.
  std::string out;
  out.reserve(rest.size());
  size_t depth = 0;
  bool any_kept = false;
  for (std::string_view line : rtk::str::split(rest, '\n')) {
    const std::string_view trimmed = rtk::str::trim_start(line);
    if (depth == 0 && rtk::str::starts_with(trimmed, "#ifdef RTK_TEST")) {
      depth = 1;
      continue;
    }
    if (depth > 0) {
      if (rtk::str::starts_with(trimmed, "#if")) {
        ++depth;
      } else if (rtk::str::starts_with(trimmed, "#endif")) {
        --depth;
      }
      continue;
    }
    // `split('\n')` keeps the separators' absence: putting them back between
    // the pieces reproduces `rest` exactly when nothing was stripped.
    if (any_kept) out.push_back('\n');
    out.append(line);
    any_kept = true;
  }
  kept.append(out);
  return kept;
}

/// Every file under `dir` whose name ends in `.rs`, as `source_files` gives them.
///
/// `pub(crate)` in Rust, and reached from `core::shell::label_scan`; the C++
/// label scan walks Rust sources with it too, and skips when the Rust tree is
/// gone.
std::vector<rtk::PathBuf> source_files(const rtk::Path& dir) {
  std::vector<rtk::PathBuf> out;
  const rtk::Result<std::vector<rtk::fs::DirEntry>> entries = rtk::fs::read_dir(dir);
  if (entries.is_err()) return out;
  for (const rtk::fs::DirEntry& entry : entries.value()) {
    if (entry.path.is_dir()) {
      for (rtk::PathBuf& nested : source_files(entry.path)) out.push_back(std::move(nested));
    } else {
      const std::optional<std::string> ext = entry.path.extension();
      if (ext && (*ext == "cpp" || *ext == "hpp")) out.push_back(entry.path);
    }
  }
  return out;
}

}  // namespace rtk::core::test_isolation

#endif  // RTK_TEST
