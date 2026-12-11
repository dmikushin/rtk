// Keeps the test suite off the developer's own rtk data.
//
// A spawned rtk resolves its tracking database and tee spool exactly as a
// normal invocation does, with nothing in the child to tell that its parent
// is a test, so the redirection belongs at the call site. The scan at the
// bottom of this file enforces it.
//
// src/core/test_isolation/mod.rs and its scratch submodule exist only in test
// builds (`#[cfg(test)] pub mod test_isolation`), so this whole header sits
// behind RTK_TEST. The scratch submodule's public items are re-exported into
// the module's own namespace with `using`, as mod.rs's
// `pub use scratch::{..}` does.
#pragma once

#ifdef RTK_TEST

#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/regex.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <utility>
#include <vector>

namespace rtk::core::test_isolation {

/// tempfile::TempDir: a throwaway directory removed when it drops.
///
/// The Rust code names this type through `tempfile`; scratch's `tempdir` and
/// `temp_git_repo` hand one out, and `scratch_dir` keeps its own with
/// `TempDir::keep`.
class TempDir {
 public:
  explicit TempDir(rtk::PathBuf path) : path_(std::move(path)) {}
  /// Rust moves the handle; the moved-from handle owns nothing to remove.
  TempDir(TempDir&& o) noexcept;
  TempDir& operator=(TempDir&& o) noexcept;
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  /// Drop: removes the directory.
  ~TempDir();

  /// `path()`
  const rtk::Path& path() const { return *path_; }
  /// TempDir::keep: the directory stops being removed and its path comes back.
  rtk::PathBuf keep();

 private:
  // Disengaged once kept or moved from: nothing left to remove.
  std::optional<rtk::PathBuf> path_;
};

// A throwaway directory for whatever a test process would otherwise write
// under `~/.local/share/rtk/`, and the environment a child rtk or git starts
// from: what it keeps of the developer's, and what it gets pinned into that
// directory instead.
//
// `tests/common/mod.rs` compiles this file into its own target by path, so
// everything here must stay free of `crate::` references.
namespace scratch {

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
void isolate_rtk(rtk::Command& cmd);

/// The environment [`isolate_rtk`] gives a child, leaving where the command
/// starts alone: for a native tool or git whose output a test compares with
/// the child's, so what only the developer's shell exports, a ripgrep
/// configuration file or `COLUMNS` say, reaches neither side rather than one.
void isolate_environment(rtk::Command& cmd);

/// [`isolate_rtk`], with `root` standing in for the scratch directory:
/// a unit test that has its own root hands the child the same one, so what it
/// writes in-process and what the child reads are the same files.
void isolate_rtk_in(rtk::Command& cmd, const rtk::Path& root);

/// This process's scratch directory, named by `tempfile` so nothing can
/// pre-empt the path.
///
/// rtk chmods its database's parent to 0700 via `create_private_dir`, so the
/// database needs a directory of rtk's own rather than the shared temp root.
const rtk::Path& scratch_dir();

/// Whether a child keeps `name` from the developer's environment. Windows
/// matches variable names regardless of case, every other platform exactly.
bool kept(std::string_view name);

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
void isolate_git(rtk::Command& cmd);

/// The configuration half of [`isolate_git`], for the git rtk's own code spawns
/// in a test, which inherits the test process's environment: it removes the
/// `GIT_` variables and pins git's configuration, and leaves the locale alone,
/// since which language that git speaks is rtk's decision and part of what the
/// test checks.
void isolate_git_config(rtk::Command& cmd);

/// A temporary directory inside this process's scratch directory, removed
/// with the rest of it should the test not get to drop it, and inside the
/// reach of `user_dirs::working_dir` for a test that moves into it.
TempDir tempdir();

/// A throwaway git repository with one commit, set up with git isolated as
/// [`isolate_git`] runs it and its identity set locally, so it works with no
/// user git configuration at all. The `TempDir` deletes it on drop, so keep it
/// alive for the test.
TempDir temp_git_repo();

}  // namespace scratch

// pub use scratch::{isolate_git, isolate_git_config, scratch_dir, temp_git_repo, tempdir};
using scratch::isolate_git;
using scratch::isolate_git_config;
using scratch::scratch_dir;
using scratch::temp_git_repo;
using scratch::tempdir;

// mod.rs's two `thread_local! { static ROOT .. }` / `static ENTERED ..` blocks,
// which C++ spells as inline thread_local variables so the templates below can
// reach them.
namespace detail {

/// `thread_local ROOT: RefCell<Option<PathBuf>>` (mod.rs, after `with_root`):
/// this thread's stand-in for the user's directories.
inline thread_local std::optional<rtk::PathBuf> ROOT;

/// `thread_local ENTERED: RefCell<Option<PathBuf>>` (mod.rs, after `entered`):
/// the directory this thread entered.
inline thread_local std::optional<rtk::PathBuf> ENTERED;

/// `with_umask`'s function-local `static UMASK_LOCK: Mutex<()>`, spelled here
/// because a `static` inside a template body would be one mutex per
/// instantiation instead of one for the process.
inline std::mutex UMASK_LOCK;

}  // namespace detail

/// Run `f` with the process umask set to `mask`, and put the old one back
/// after. The umask belongs to the whole process, so every test that changes it
/// goes through here: two of them interleaving would otherwise leave it at
/// whichever was restored last.
//
// `impl FnOnce() -> R` is `const std::function<R()>&` (PORTING.md, Headers),
// which only works when R is known and the callable converts; a forwarding
// template parameter takes a lambda without naming R, and `decltype(f())`
// deduces it from the call, so both templates of this file use that form.
template <typename F>
auto with_umask(uint32_t mask, F&& f) -> decltype(f()) {
  struct Restore {
    mode_t mode;
    ~Restore() {
      // nosemgrep: unsafe-block
      ::umask(mode);
    }
  };
  std::unique_lock<std::mutex> _lock(detail::UMASK_LOCK);
  // nosemgrep: unsafe-block
  Restore _restore{static_cast<mode_t>(::umask(static_cast<mode_t>(mask)))};
  return f();
}

/// This thread's stand-in for the user's directories: the directory a test
/// gave [`with_root`], or else `home` in the process's scratch directory.
///
/// Not the scratch directory itself: that is the top of every upward search a
/// test makes from a directory of its own, and a `.claude` another test
/// installed in a shared home would turn up there as a project's.
rtk::PathBuf root();

/// Run `f` with `dir` standing in for the user's directories on this thread:
/// `user_dirs::home`, `config` and `data` all resolve under it. A test that
/// installs or removes files there then shares them with no test running
/// beside it. The previous root comes back when `f` returns or panics.
template <typename F>
auto with_root(const rtk::Path& dir, F&& f) -> decltype(f()) {
  struct Restore {
    std::optional<rtk::PathBuf> root;
    ~Restore() {
      detail::ROOT = std::move(root);
    }
  };
  Restore _restore{std::exchange(detail::ROOT, rtk::PathBuf(dir))};
  return f();
}

/// A test's stay in a directory of its own, from [`enter`]: while it lives,
/// `user_dirs::working_dir` — and through it `current_dir` and
/// `in_working_dir` — answer that directory on this thread. Dropping it puts
/// the previous answer back, also when the test panics.
///
/// The process's own working directory does not move. rtk resolves the working
/// directory through `user_dirs`, so the record is all a test needs, and tests
/// that enter a directory run in parallel rather than queueing on one shared
/// resource. A relative path handed straight to the filesystem is the
/// exception: it still resolves against the checkout the tests run from, so a
/// test writes its fixtures through the directory it entered.
class Entered {
 public:
  Entered(const Entered&) = delete;
  Entered& operator=(const Entered&) = delete;
  /// Rust moves an `Entered` like any other value; the moved-from guard restores
  /// nothing when it drops.
  Entered(Entered&& o) noexcept;
  Entered& operator=(Entered&& o) noexcept;
  /// Drop: puts the previous answer back.
  ~Entered();

 private:
  friend Entered enter(const rtk::Path& dir);
  // Rust's tuple field `.0`: the answer to restore, `None` for none.
  explicit Entered(std::optional<rtk::PathBuf> previous) : previous_(std::move(previous)) {}
  std::optional<rtk::PathBuf> previous_;
};

/// Enter `dir` for as long as the returned guard lives. `dir` must lie in the
/// scratch directory, the only place `user_dirs::working_dir` answers from.
Entered enter(const rtk::Path& dir);

/// The directory this thread [`enter`]ed, while the guard lives.
std::optional<rtk::PathBuf> entered();

/// Whether `path` lies inside the scratch directory, as spelt or with links
/// resolved: the working directory comes back resolved (`/private/var/…` on
/// macOS), while the scratch path is spelt as the temporary directory was.
bool in_scratch(const rtk::Path& path);

/// This thread's stand-in for the project a command runs in, when the test has
/// not entered a directory of its own: `project` under [`root`], empty until
/// something writes there. Apart from the home, so a local install that lands
/// in the home instead is caught.
rtk::PathBuf project();

/// The tracking database for this test thread's root.
rtk::PathBuf db_path();

/// Whether the binary has been built, and built since the last edit to what
/// goes into it.
///
/// For a test that is not `#[ignore]`d and so has to skip quietly rather than
/// fail. `cargo test --all` rebuilds and uplifts the bin because the
/// integration targets need it, but `cargo test --bin rtk` builds only the
/// harness — the binary left over from an earlier build would otherwise be
/// spawned as though it were current.
bool rtk_binary_is_built();

/// Build a `Command` for the rtk binary, isolated by [`isolate_rtk_in`] into
/// this thread's [`root`]: the scratch directory, or the test's own.
///
/// `tests/common/mod.rs` holds the twin of this for the integration tests.
rtk::Command rtk_command();

/// `code` without its `#[cfg(test)]` items: the test modules, and the
/// test-only helpers beside them, which may look at the real working directory
/// — `Entered` has to, to put it back. An item runs to its first `;` or to the
/// brace closing its first `{`, whichever comes first; braces inside string and
/// character literals are skipped. The attribute on anything smaller than an
/// item — a statement, a field, a match arm — strips too much, which only ever
/// hides code from the scan.
///
/// `pub(crate)` in Rust, and reached from `core::shell::label_scan`.
std::string without_test_items(std::string_view code);

// ---------------------------------------------------------------------------
// test-visible: private in Rust. mod.rs's own `mod tests` reaches these through
// `use super::*`, so they are declared here; nothing outside may call them.
namespace detail {

/// The ways a test names the rtk binary: the path CMake hands the harness for
/// the build's own `rtk` (`RTK_BINARY_PATH`, the C++ stand-in for
/// `CARGO_BIN_EXE_rtk`), the installed one on `PATH`, and the private helper
/// that resolves it. The scan rejects them anywhere but [`CONSTRUCTORS`]. It
/// catches the accident, not every spelling: a path assembled with `format!` or
/// `concat!` gets through.
inline constexpr std::array<std::string_view, 3> NAMES_RTK = {
    "RTK_BINARY_PATH",
    R"(Command("rtk"))",
    "rtk_bin(",
};

/// The files allowed to name the binary. Rust's pair is `src/core/test_isolation/mod.rs`
/// (the scan and [`rtk_command`]) with `tests/common/mod.rs` (its integration-test
/// twin, which forwards to the same place); C++ splits the first into a source and
/// a header, and the header both declares [`rtk_command`] and carries [`NAMES_RTK`]
/// as literals, so both halves take its place. The second half is
/// `cpp/test/support/integration.hpp`, whose header names it as the
/// `tests/common/mod.rs` twin and which defines `rtk::test::rtk_command`.
inline constexpr std::array<std::string_view, 3> CONSTRUCTORS = {
    "cpp/src/core/test_isolation.cpp",
    "cpp/src/core/test_isolation.hpp",
    "cpp/test/support/integration.hpp",
};

/// The files allowed to resolve a user location or read the environment
/// themselves: `user_dirs` and `user_env`, which are the redirects, and this
/// scanner, which carries the patterns as literals.
///
/// Rust's list names three files; each C++ counterpart is a header and a
/// source — the header declares (`env_path(std::string_view name)`, which
/// names no variable), the source defines — so the pair stands for one Rust
/// file and both halves are listed.
inline constexpr std::array<std::string_view, 6> RESOLVERS = {
    "cpp/src/core/user_dirs.cpp",
    "cpp/src/core/user_dirs.hpp",
    "cpp/src/core/user_env.cpp",
    "cpp/src/core/user_env.hpp",
    "cpp/src/core/test_isolation.cpp",
    "cpp/src/core/test_isolation.hpp",
};

/// A use of the C library's home lookup, or a system path lookup: `getpwuid`,
/// `getpwuid_r`, `getpwnam`, `getpwnam_r`, and `confstr`, whose `_CS_PATH` is
/// where a program that has no `PATH` looks — the C++ counterpart of the
/// `dirs`/`home` crates this scan was written against. Environment reads are
/// [`ENV_READ`]'s and [`ENV_READ_BY_NAME`]'s, so [`DIRECT_READS`] can exempt
/// one of those without exempting the file. Word boundaries keep `getpwnam`
/// out of `getpwname` and the like.
///
/// `static DIRS_USE: LazyLock<Regex>`.
const rtk::Regex& DIRS_USE();

/// An environment read — `getenv` or `secure_getenv` — up to its opening
/// parenthesis. [`call_text`] takes it on to the closing one.
///
/// The Rust pattern captured a `user_env::` in front of the call, because the
/// accessor there was spelled `user_env::var`; C++ has none, and a read
/// through the accessor is `user_env::var`/`var_os`, which this does not
/// match, so there is no group to skip on. `environ` is
/// [`ENV_READ_BY_NAME`]'s: it is an array, not a call, so there is no argument
/// for `call_text` to take on.
///
/// `static ENV_READ: LazyLock<Regex>`.
const rtk::Regex& ENV_READ();

/// An environment read named without being called — `environ` indexed or
/// walked directly, or `getenv` handed on as a value (followed by neither
/// whitespace, `(`, nor a word character) — which [`ENV_READ`] cannot see the
/// argument of.
///
/// `static ENV_READ_BY_NAME: LazyLock<Regex>`.
const rtk::Regex& ENV_READ_BY_NAME();

/// A read of the process's working directory, which `user_dirs::current_dir`
/// answers for code that runs under a test: `getcwd`, or the
/// `std::filesystem::current_path` that answers the same question. Relative
/// paths resolve against it too, and no scan sees those;
/// `user_dirs::in_working_dir` is their counterpart.
///
/// `static CURRENT_DIR_READ: LazyLock<Regex>`.
const rtk::Regex& CURRENT_DIR_READ();

/// A read through the accessors — `user_dirs::env_path`, `user_env::var` or
/// `var_os` — up to its opening parenthesis.
///
/// `static ACCESSOR_READ: LazyLock<Regex>`.
const rtk::Regex& ACCESSOR_READ();

/// A call from `start` through the parenthesis matching the one that ends
/// `head`, with its argument, however deeply that nests. The whole rest of the
/// file when the parentheses never balance, so a malformed read still shows.
///
/// Returns `(text, arg)`: the whole call, and the trimmed argument.
std::pair<std::string_view, std::string_view> call_text(std::string_view code,
                                                        const rtk::Match& head);

/// Where the item starting in `code` ends, as [`without_test_items`] reads it.
std::size_t item_end(std::string_view code);

/// The environment reads that stay direct, as written, each with its reason.
/// Each covers one read: a second identical call in the same file is refused.
///
/// One of the Rust list's three entries maps directly: `utils.rs`'s
/// `var_os("PATH")` is `std::getenv("PATH")` in `core/utils.cpp`. The other
/// two do not:
///
///   * `env_cmd.rs`'s `vars()` has no C++ counterpart yet
///     (`cpp/src/cmds/system/env_cmd.cpp` does not exist). An exemption naming
///     a file the scan never reaches fails the test as stale, so it is left out
///     until that file lands and added then.
///   * scratch's `vars_os()` is the `environ` walk in this module, which is
///     itself in [`RESOLVERS`] — the whole module is one C++ file where Rust
///     split it across `mod.rs` (a resolver) and `scratch.rs` (scanned). Its
///     reads, the `environ` walk and `temp_dir`'s `TMPDIR`, are therefore
///     outside the scan, as `mod.rs`'s were: it *is* the isolation layer.
inline constexpr std::array<std::pair<std::string_view, std::string_view>, 1> DIRECT_READS = {{
    // Builds the `PATH` a Windows test hands a child, extending the one it runs
    // under so the child still finds its tools.
    {"cpp/src/core/utils.cpp", R"re(getenv("PATH"))re"},
}};

/// The environment variable an accessor call names: a literal names itself.
/// `None` for anything else, such as a name built at run time.
std::optional<std::string> env_var_name(std::string_view arg);

/// Source files under `src/`, as repository-relative paths with their code:
/// every line but `//` comments, so prose naming a pattern is not a use of it.
std::vector<std::pair<std::string, std::string>> source_code();

/// Every `*.cpp` and `*.hpp` file under `dir`, sorted, so that the scan's
/// "did it reach the resolvers" check compares lists that do not depend on the
/// order the filesystem returns entries in. The Rust scan walked `*.rs` files
/// and only ever compared the ones it had filtered down to; the ordering is
/// what makes the same comparison hold here.
std::vector<rtk::PathBuf> source_files(const rtk::Path& dir);

#ifdef __linux__
/// The half of `user_dirs_agree_with_the_child` that both halves of that test
/// run: once with the scratch root, once with a `with_root` of the test's own.
void assert_user_dirs_agree_with_the_child();
#endif

}  // namespace detail

/// Every file under `dir`.
///
/// `pub(crate)` in Rust, and reached from `core::shell::label_scan`.
std::vector<rtk::PathBuf> rust_files(const rtk::Path& dir);

}  // namespace rtk::core::test_isolation

#endif  // RTK_TEST
