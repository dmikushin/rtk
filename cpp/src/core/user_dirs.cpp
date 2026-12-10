// Where the user's own files live, and the single place that asks `dirs`.
//
// Every path outside the project that rtk reads, writes or deletes resolves
// here: its own data and config directories, and the home the agents' own
// directories hang off; so does the project itself, where rtk looks for
// project-scoped settings. In a test build each answer lies in the scratch
// directory instead, so `cargo test` neither touches the developer's files nor takes its
// results from them.
//
// `data` and `config` name rtk's own directory inside the platform's; `home` is
// the exception and names the home itself, because rtk does not own it — the
// agents' directories (`~/.claude`, `~/.cursor`) are what hang off it.
//
// Calling `dirs` anywhere else bypasses the redirect, so
// `test_isolation::only_user_dirs_resolves_user_locations` refuses it, and
// any direct environment read with it: a path through [`env_path`], anything
// else through `user_env`.

#include "core/user_dirs.hpp"

#include "core/constants.hpp"
#include "core/user_env.hpp"

#include <cerrno>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <pwd.h>
#include <unistd.h>

#ifdef RTK_TEST
#include "core/test_isolation.hpp"
#endif

namespace rtk::core::user_dirs {

#ifndef RTK_TEST
// The `dirs` crate (7.0.0), translated: the two functions this module asks of
// it, and the `home_dir` both fall back to. It is the crate that reads the
// process environment here — `XDG_DATA_HOME`, `XDG_CONFIG_HOME`, `HOME` — not
// rtk's own code, which is why the redirect below is the one that keeps a test
// build off the developer's files.
namespace {

/// `dirs_sys::is_absolute_path`: `PathBuf::from(s).is_absolute()`.
std::optional<rtk::PathBuf> is_absolute_path(std::string value) {
  rtk::PathBuf path(std::move(value));
  if (path.is_absolute()) {
    return path;
  }
  return std::nullopt;
}

/// `dirs::home_dir`: `$HOME` when it is set and not empty, else the passwd
/// entry of the current user.
std::optional<rtk::PathBuf> home_dir() {
  const char* home = std::getenv("HOME");
  if (home != nullptr) {
    std::string value(home);
    if (!value.empty()) return rtk::PathBuf(std::move(value));
  }
  const long amt = ::sysconf(_SC_GETPW_R_SIZE_MAX);
  const size_t size = amt < 0 ? 512 : static_cast<size_t>(amt);
  std::vector<char> buf(size);
  passwd passwd_entry{};
  passwd* result = nullptr;
  if (::getpwuid_r(::getuid(), &passwd_entry, buf.data(), buf.capacity(), &result) == 0 &&
      result != nullptr) {
    const char* dir = passwd_entry.pw_dir;
    if (dir != nullptr) {
      std::string bytes(dir);
      if (!bytes.empty()) return rtk::PathBuf(std::move(bytes));
    }
  }
  return std::nullopt;
}

/// `home_dir().map(|h| h.join(..))`
std::optional<rtk::PathBuf> home_join(std::string_view relative) {
  std::optional<rtk::PathBuf> h = home_dir();
  if (!h) return std::nullopt;
  return h->join(rtk::Path(relative));
}

/// `dirs::data_local_dir`: Linux reads `$XDG_DATA_HOME`, macOS the home.
std::optional<rtk::PathBuf> data_local_dir() {
#ifdef __APPLE__
  return home_join("Library/Application Support");
#else
  const char* xdg = std::getenv("XDG_DATA_HOME");
  if (xdg != nullptr) {
    if (auto p = is_absolute_path(std::string(xdg))) return p;
  }
  return home_join(".local/share");
#endif
}

/// `dirs::config_dir`: Linux reads `$XDG_CONFIG_HOME`, macOS the home.
std::optional<rtk::PathBuf> config_dir() {
#ifdef __APPLE__
  return home_join("Library/Application Support");
#else
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg != nullptr) {
    if (auto p = is_absolute_path(std::string(xdg))) return p;
  }
  return home_join(".config");
#endif
}

}  // namespace
#endif  // !RTK_TEST

// The Rust file's private items — `working_dir` (test-only) and
// `within_reach` — stay file-local. C++ needs them before the calls that
// reach them, so they are defined here ahead of the public functions that name
// them; Rust's module order puts `working_dir` above and `within_reach` below.
namespace {

#ifdef RTK_TEST
/// The scratch directory a test has entered through `test_isolation::enter`,
/// on its own thread. The process's working directory is the developer's
/// checkout, and what they keep there untracked is theirs, not the test's; and
/// it is shared, so a test that moved elsewhere would answer for every other
/// one running beside it.
std::optional<rtk::PathBuf> working_dir() {
  const std::optional<rtk::PathBuf> entered = test_isolation::entered();
  if (!entered) return std::nullopt;
  if (!test_isolation::in_scratch(*entered)) return std::nullopt;
  return entered;
}
#endif

/// Whether a test build may look at `dir`: only inside its scratch directory.
bool within_reach(const rtk::Path& dir) {
#ifdef RTK_TEST
  return test_isolation::in_scratch(dir);
#else
  (void)dir;
  return true;
#endif
}

}  // namespace

/// Everything rtk keeps on disk: `~/.local/share/rtk` and its platform
/// equivalents. The tracking database, tee spool, trust store
/// and hook markers all hang off this.
///
/// `None` when the platform gives no answer, which `dirs` reports for a
/// container UID with no passwd entry and no `HOME`. Callers that accept a
/// path from the environment or the config file check that first — see
/// `tracking::get_db_path`.
///
/// In a test build it is under `test_isolation::root`, so a `cargo test` run
/// leaves the developer's own untouched.
std::optional<rtk::PathBuf> data() {
#ifdef RTK_TEST
  return test_isolation::root().join(rtk::Path(constants::RTK_DATA_DIR));
#else
  const std::optional<rtk::PathBuf> dir = data_local_dir();
  if (!dir) return std::nullopt;
  return dir->join(rtk::Path(constants::RTK_DATA_DIR));
#endif
}

/// rtk's own directory inside the user's configuration directory, holding
/// `filters.toml` and `config.toml`.
///
/// In a test build it is under `test_isolation::root`, so a `cargo test` run
/// leaves the developer's own untouched. It sits under the directory
/// `test_isolation::scratch::isolate_rtk` pins `XDG_CONFIG_HOME` to, so on
/// Linux an in-process writer and a spawned `rtk` resolve the same file. A child
/// resolves elsewhere on the other two platforms, where `dirs::config_dir()`
/// reads no `XDG_CONFIG_HOME`: `$HOME/Library/Application Support/rtk` on macOS,
/// and on Windows the real RoamingAppData, which the environment cannot redirect.
///
/// Redirecting in Rust rather than through the environment is what makes the
/// in-process half hold on all three.
std::optional<rtk::PathBuf> config() {
#ifdef RTK_TEST
  return test_isolation::root()
      .join(rtk::Path(".config"))
      .join(rtk::Path(constants::RTK_DATA_DIR));
#else
  const std::optional<rtk::PathBuf> dir = config_dir();
  if (!dir) return std::nullopt;
  return dir->join(rtk::Path(constants::RTK_DATA_DIR));
#endif
}

/// The user's home directory, the root every agent's own config directory hangs
/// off (`~/.claude`, `~/.cursor`, `~/.config/opencode`, …).
///
/// In a test build it is `test_isolation::root`, so a test that installs or
/// uninstalls an agent integration cannot read, rewrite or delete the files the
/// developer has there. That includes the destructive paths: the legacy-hook
/// migration removes files under it, and `uninstall` rewrites `hooks.json`.
std::optional<rtk::PathBuf> home() {
#ifdef RTK_TEST
  return test_isolation::root();
#else
  return home_dir();
#endif
}

/// [`data`], falling back to rtk's own directory under `root` where the
/// platform gives no answer. For callers that carry on without one rather
/// than failing.
rtk::PathBuf data_under(std::string_view root) {
  // `data().unwrap_or_else(|| PathBuf::from(root).join(..))`
  const std::optional<rtk::PathBuf> dir = data();
  if (dir) return *dir;
  return rtk::PathBuf(std::string(root)).join(rtk::Path(constants::RTK_DATA_DIR));
}

/// `dir` and the directories above it, for an upward search (`global.json`,
/// `.claude`). In a test build the search stops at the scratch directory:
/// above it lie the developer's own directories — on Windows the temporary
/// directory sits under their profile — whose files would decide the result.
std::vector<rtk::Path> ancestors(const rtk::Path& dir) {
  // `dir.ancestors().take_while(|dir| within_reach(dir))`
  std::vector<rtk::Path> out;
  for (const rtk::Path& ancestor : dir.ancestors()) {
    if (!within_reach(ancestor)) break;
    out.push_back(ancestor);
  }
  return out;
}

/// The working directory, as `std::env::current_dir` gives it.
///
/// In a test build, the scratch directory the test entered, or else
/// `test_isolation::project`: rtk records the current project, and `init`
/// writes into it.
rtk::Result<rtk::PathBuf> current_dir() {
#ifdef RTK_TEST
  // `Ok(working_dir().unwrap_or_else(test_isolation::project))`
  std::optional<rtk::PathBuf> dir = working_dir();
  if (!dir) dir = test_isolation::project();
  return *dir;
#else
  // std::env::current_dir: getcwd, growing the buffer when it is too small.
  std::vector<char> buf(1024);
  while (true) {
    errno = 0;
    if (::getcwd(buf.data(), buf.size()) != nullptr) {
      return rtk::PathBuf(std::string(buf.data()));
    }
    if (errno != ERANGE) return rtk::Err(rtk::IoError::from_errno(errno));
    buf.resize(buf.size() * 2);
  }
#endif
}

/// `name`, relative to the working directory: the relative path itself, left
/// to the operating system.
///
/// In a test build, under [`current_dir`]'s answer. The process's own working
/// directory is the developer's checkout, and above it their home: an
/// untracked `.rtk/filters.toml` or `composer.json` there, or a `global.json`
/// in a parent directory, is theirs.
rtk::PathBuf in_working_dir(std::string_view name) {
#ifdef RTK_TEST
  // `working_dir().unwrap_or_else(test_isolation::project).join(name)`
  std::optional<rtk::PathBuf> dir = working_dir();
  if (!dir) dir = test_isolation::project();
  return dir->join(rtk::Path(name));
#else
  return rtk::PathBuf(std::string(name));
#endif
}

/// A path-bearing environment variable: an agent's own directory
/// (`CLAUDE_CONFIG_DIR`, `CODEX_HOME`, …) or one of rtk's path overrides
/// (`RTK_DB_PATH`, `RTK_TEE_DIR`, …).
///
/// Read through `user_env`, so a test build sees only what the calling test
/// set: one exported in the developer's shell names their real files, and
/// obeying it would let a test write or delete them — or take its result from
/// them, as a `CLAUDE_CONFIG_DIR` carrying Bash deny rules does.
std::optional<std::string> env_path(std::string_view name) { return user_env::var_os(name); }

}  // namespace rtk::core::user_dirs
