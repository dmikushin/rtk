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
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::core::user_dirs {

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
std::optional<rtk::PathBuf> data();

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
std::optional<rtk::PathBuf> config();

/// The user's home directory, the root every agent's own config directory hangs
/// off (`~/.claude`, `~/.cursor`, `~/.config/opencode`, …).
///
/// In a test build it is `test_isolation::root`, so a test that installs or
/// uninstalls an agent integration cannot read, rewrite or delete the files the
/// developer has there. That includes the destructive paths: the legacy-hook
/// migration removes files under it, and `uninstall` rewrites `hooks.json`.
std::optional<rtk::PathBuf> home();

/// [`data`], falling back to rtk's own directory under `root` where the
/// platform gives no answer. For callers that carry on without one rather
/// than failing.
rtk::PathBuf data_under(std::string_view root);

/// `dir` and the directories above it, for an upward search (`global.json`,
/// `.claude`). In a test build the search stops at the scratch directory:
/// above it lie the developer's own directories — on Windows the temporary
/// directory sits under their profile — whose files would decide the result.
///
/// `impl Iterator<Item = &Path>`: Rust yields `&Path` borrowed from `dir`; the
/// translation returns owned paths, as `rtk::Path::ancestors` does, since every
/// caller consumes the items by value.
std::vector<rtk::Path> ancestors(const rtk::Path& dir);

/// The working directory, as `std::env::current_dir` gives it.
///
/// In a test build, the scratch directory the test entered, or else
/// `test_isolation::project`: rtk records the current project, and `init`
/// writes into it.
rtk::Result<rtk::PathBuf> current_dir();

/// `name`, relative to the working directory: the relative path itself, left
/// to the operating system.
///
/// In a test build, under [`current_dir`]'s answer. The process's own working
/// directory is the developer's checkout, and above it their home: an
/// untracked `.rtk/filters.toml` or `composer.json` there, or a `global.json`
/// in a parent directory, is theirs.
rtk::PathBuf in_working_dir(std::string_view name);

/// A path-bearing environment variable: an agent's own directory
/// (`CLAUDE_CONFIG_DIR`, `CODEX_HOME`, …) or one of rtk's path overrides
/// (`RTK_DB_PATH`, `RTK_TEE_DIR`, …).
///
/// Read through `user_env`, so a test build sees only what the calling test
/// set: one exported in the developer's shell names their real files, and
/// obeying it would let a test write or delete them — or take its result from
/// them, as a `CLAUDE_CONFIG_DIR` carrying Bash deny rules does.
std::optional<std::string> env_path(std::string_view name);

}  // namespace rtk::core::user_dirs
