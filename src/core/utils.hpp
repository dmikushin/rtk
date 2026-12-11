//! Utility functions for text processing and command execution.
//!
//! Provides common helpers used across rtk commands:
//! - ANSI color code stripping
//! - Text truncation
//! - Command execution with error context
#pragma once

#include "compat/fs.hpp"
#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "text/lib.hpp"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace rtk::core::utils {

using rtk::text::strip_ansi;
using rtk::text::truncate;

std::string sanitize_for_terminal(std::string_view text);

/// Strip one or more leading UTF-8 BOMs (`EF BB BF`, sometimes doubled),
/// which serde_json refuses to parse. Windows editors (Notepad, PowerShell
/// 5.1 `Out-File -Encoding utf8`) prepend one to hand-edited config files,
/// and Cursor on Windows ships hook payloads with them. Strip defensively
/// wherever RTK parses JSON a human or another tool may have written.
std::string_view strip_leading_bom(std::string_view input);

/// BOM-tolerant `serde_json::from_str`. Prefer this over `serde_json::from_str`
/// anywhere the JSON may have been written by a human, an editor, or another tool.
///
/// Rust's `serde::Deserialize<'a>` bound (including the zero-copy borrowed
/// form) has no C++ counterpart: T must provide `static rtk::Result<T>
/// from_json(const rtk::json::Value&)`, and `rtk::json::Value` itself is
/// returned as is.
template <typename T>
rtk::Result<T> from_json_str(std::string_view s) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(strip_leading_bom(s));
  if (parsed.is_err()) return rtk::Err(std::move(parsed).error());
  if constexpr (std::is_same_v<T, rtk::json::Value>) {
    return std::move(parsed).value();
  } else {
    return T::from_json(parsed.value());
  }
}

/// Executes a command and returns cleaned stdout/stderr.
///
/// # Arguments
/// * `cmd` - Command to execute (e.g., "eslint")
/// * `args` - Command arguments
///
/// # Returns
/// `(stdout: String, stderr: String, exit_code: i32)`
/// Formats a token count with K/M suffixes for readability.
///
/// # Arguments
/// * `n` - Number of tokens
///
/// # Returns
/// Formatted string (e.g., "1.2M", "59.2K", "694")
///
/// # Examples
/// ```
/// use rtk::utils::format_tokens;
/// assert_eq!(format_tokens(1_234_567), "1.2M");
/// assert_eq!(format_tokens(59_234), "59.2K");
/// assert_eq!(format_tokens(694), "694");
/// ```
std::string format_tokens(size_t n);

/// Join items into a newline-separated string, appending an overflow hint when total > max.
///
/// # Examples
/// ```
/// use rtk::utils::join_with_overflow;
/// let items = vec!["a".to_string(), "b".to_string()];
/// assert_eq!(join_with_overflow(&items, 5, 3, "items"), "a\nb\n… +2 more items");
/// assert_eq!(join_with_overflow(&items, 2, 3, "items"), "a\nb");
/// ```
std::string join_with_overflow(const std::vector<std::string>& items, size_t total, size_t max,
                               std::string_view label);

/// Truncate an ISO 8601 datetime string to just the date portion (first 10 chars).
///
/// # Examples
/// ```
/// use rtk::utils::truncate_iso_date;
/// assert_eq!(truncate_iso_date("2024-01-15T10:30:00Z"), "2024-01-15");
/// assert_eq!(truncate_iso_date("2024-01-15"), "2024-01-15");
/// assert_eq!(truncate_iso_date("short"), "short");
/// ```
std::string_view truncate_iso_date(std::string_view date);

/// Format a confirmation message: "ok \<action\> \<detail\>"
/// Used for write operations (merge, create, comment, edit, etc.)
///
/// # Examples
/// ```
/// use rtk::utils::ok_confirmation;
/// assert_eq!(ok_confirmation("merged", "#42"), "ok merged #42");
/// assert_eq!(ok_confirmation("created", "PR #5 https://..."), "ok created PR #5 https://...");
/// ```
std::string ok_confirmation(std::string_view action, std::string_view detail);

/// Extract exit code from a process output. Returns the actual exit code, or
/// `128 + signal` per Unix convention when terminated by a signal (no exit code
/// available). Falls back to 1 on non-Unix platforms.
///
/// SIGPIPE IS reported here, unlike in `exit_code_from_status`, and the reason
/// is causal. `.output()` gives the child a pipe whose only reader is rtk
/// itself, so a downstream `head` closing cannot reach it; a SIGPIPE arriving
/// here came from the child's own plumbing or from someone sending it.
int32_t exit_code_from_output(const rtk::Output& output, std::string_view label);

/// The signal behind an exit `code` that an MSYS/Cygwin program reports to a native
/// Windows parent when a signal killed it: `signal << 8`, e.g. 1536 for SIGABRT from
/// Git for Windows' grep (#5073). A POSIX shell keeps only the low byte of an exit
/// code, so passed through as is it reads as 0, success. `None` off Windows, where
/// a signal never arrives as an exit code.
std::optional<int32_t> msys_signal(int32_t code);

/// Extract exit code from an ExitStatus (for `.status()` calls, not `.output()`).
/// Returns the actual exit code, or `128 + signal` per Unix convention when
/// terminated by a signal. Falls back to 1 on non-Unix platforms.
///
/// This is the inherited-stdout path: the child writes to the descriptor rtk
/// does. When that descriptor is a pipe, a downstream reader closing it is what
/// `rtk git diff | head -20` does every time, and a shell passes over it in
/// silence. Announcing it put `[rtk] …: process terminated by signal 13` above a
/// correct result and sent readers looking for a fault that was not there. The
/// exit code still carries the signal either way.
int32_t exit_code_from_status(const rtk::ExitStatus& status, std::string_view label);

/// Return the last `n` lines of output with a label, for use as a fallback
/// when filter parsing fails. Logs a diagnostic to stderr.
std::string fallback_tail(std::string_view output, std::string_view label, size_t n);

/// Create a directory owner-only (0700 on Unix), tightening one that already exists.
rtk::Result<rtk::Unit> create_private_dir(const rtk::Path& path);

/// Restrict an existing file to owner-only access (0600 on Unix). A path that
/// is not a regular file (RTK_DB_PATH pointed at a directory) is left alone —
/// 0600 on a directory makes it untraversable, bricking it for its owner.
void restrict_file(const rtk::Path& path);

/// Open a file owner-only (0600 on Unix), applied at creation so content is
/// never briefly readable under a permissive umask. `mode` is ignored for a
/// file that already exists, so an older one is still tightened afterwards.
rtk::Result<rtk::fs::File> open_private(rtk::fs::OpenOptions& opts, const rtk::Path& path);

namespace detail {

/// Pure core of `set_owner_only`'s "is a chmod even needed" check, taking the raw
/// `st_mode` reading directly so it's deterministically testable without touching
/// the filesystem (an unprivileged `chmod` setting setuid/setgid isn't reliably
/// honored across every environment — e.g. some sandboxed/containerized
/// filesystems silently drop it — so a test that round-trips through a real file
/// would be flaky rather than actually exercising this logic).
///
/// Masks with `0o7777`, NOT `0o777`: setuid/setgid/sticky live in the `0o7000`
/// range, above the rwx bits but below the file-type bits `st_mode` also carries.
/// A `0o777` mask would strip those dangerous bits out of the comparison too, so
/// a file with e.g. setuid set (`0o4600`) would read as "already correct" against
/// a `target` of `0o600` and permanently skip the chmod that would clear it —
/// defeating the self-heal `set_owner_only` exists to provide, for exactly the
/// files (external tampering, restored backups) it's meant to catch.
// test-visible: private in Rust
bool mode_already_correct(uint32_t actual, uint32_t target);

// test-visible: private in Rust
void set_owner_only(const rtk::Path& path, uint32_t mode);

}  // namespace detail

/// Build a Command for Ruby tools, auto-detecting bundle exec.
/// Uses `bundle exec <tool>` when a Gemfile exists (transitive deps like rake
/// won't appear in the Gemfile but still need bundler for version isolation).
rtk::Command ruby_exec(std::string_view tool);

#ifdef RTK_TEST
/// Count whitespace-delimited tokens in text. Used by filter tests to verify
/// token savings claims.
size_t count_tokens(std::string_view text);
#endif

/// Detect the package manager used in the current directory.
/// Returns "pnpm", "yarn", "bun", or "npm" based on lockfile presence.
///
/// # Examples
/// ```no_run
/// use rtk::utils::detect_package_manager;
/// let pm = detect_package_manager();
/// // "pnpm" for pnpm-lock.yaml, "yarn" for yarn.lock, "bun" for bun.lock(b), else "npm"
/// ```
// `#[allow(dead_code)]` in Rust suppresses a lint for callers outside this
// module; no C++ equivalent is needed.
std::string_view detect_package_manager();

/// Lockfile detection against an explicit directory, so callers (and tests) do
/// not have to move the process's current directory to ask the question.
std::string_view detect_package_manager_in(const rtk::Path& dir);

/// Build a Command using the detected package manager's exec mechanism.
/// Returns a Command ready to have tool-specific args appended.
rtk::Command package_manager_exec(std::string_view tool);

/// What the npm arm does when `tool` is not installed. `npx` fetches on demand
/// by default, which is right for a tool the user named themselves and
/// surprising for one rtk picked on their behalf.
///
/// `#[derive(Clone, Copy, PartialEq, Eq)]`: a scoped enum is copyable and
/// comparable by default in C++.
enum class MissingTool {
  Fetch,
  Fail,
};

/// The runner used to resolve a tool that is not on PATH. A runner the user
/// named wins outright. Otherwise lockfile detection picks one, except that a
/// detected bun resolves through npx: bunx always fetches a missing tool into
/// its cache and cannot be told not to, so `MissingTool` could not be honoured
/// and the presence of a lockfile alone would decide what gets downloaded.
std::string_view exec_runner(std::optional<std::string_view> runner, MissingTool missing);

/// Build a Command that runs `tool`, preferring the package runner the user
/// actually named over lockfile detection.
///
/// RTK forwards what was typed rather than substituting an engine for it: a
/// user who types `bunx tsc` must not get `pnpm` because a lockfile is present.
/// Detection applies only when nothing was named, as with a bare `rtk tsc`.
///
/// A tool already on PATH is run directly only when no runner was named.
rtk::Command tool_exec(std::optional<std::string_view> runner, std::string_view tool,
                       MissingTool missing);

/// Encode one argument for a child's raw command line the way libuv's
/// `quote_cmd_arg` does: wrap it in `"`, escape an inner `"` as `\"`, and double
/// every backslash run that ends up in front of a quote so it stays literal.
///
/// std's encoder emits the same bytes but wraps only for a space or a tab, which
/// is what leaves MSYS children with a mangled command line (#3727).
// Windows-only in production (`#[cfg_attr(not(windows), allow(dead_code))]`); the
// rules stay unit-tested on every platform.
std::string quote_arg_for_child(std::string_view arg);

// `ChildArgExt` in Rust is an extension trait adding `child_arg`/`child_args` to
// `std::process::Command`, with `S: AsRef<OsStr>` and `I: IntoIterator<Item = S>`.
// C++ has no extension traits, so both become free functions taking the command
// as their first parameter: `cmd.child_arg(a)` is `child_arg(cmd, a)`.

/// Pass caller-supplied arguments to a child so that MSYS/Cygwin children on
/// Windows receive them intact.
///
/// Use instead of `Command::arg`/`args` for anything that arrived on rtk's own
/// command line — a pattern, a path, a flag value.
rtk::Command& child_arg(rtk::Command& cmd, std::string_view arg);

/// `child_args`: every element of `args`, in order.
template <typename Range>
rtk::Command& child_args(rtk::Command& cmd, const Range& args) {
  for (const auto& arg : args) child_arg(cmd, std::string_view(arg));
  return cmd;
}
inline rtk::Command& child_args(rtk::Command& cmd, std::initializer_list<std::string_view> args) {
  for (auto arg : args) child_arg(cmd, arg);
  return cmd;
}

/// Resolve a binary name to its full path, honoring PATHEXT on Windows.
///
/// On Windows, Node.js tools are installed as `.CMD`/`.BAT`/`.PS1` shims.
/// Rust's `std::process::Command::new()` does NOT honor PATHEXT, so
/// `Command::new("vitest")` fails even when `vitest.CMD` is on PATH.
///
/// This function uses the `which` crate to perform proper PATH+PATHEXT resolution.
///
/// # Arguments
/// * `name` - Binary name (e.g., "vitest", "eslint", "tsc")
///
/// # Returns
/// Full path to the resolved binary, or error if not found.
///
/// The `which` crate has no compat header: PATH resolution is implemented inside
/// utils.cpp rather than delegated to a translated module.
rtk::Result<rtk::PathBuf> resolve_binary(std::string_view name);

/// Create a `Command` with PATHEXT-aware binary resolution.
///
/// Drop-in replacement for `Command::new(name)` that works on Windows
/// with `.CMD`/`.BAT`/`.PS1` wrappers.
///
/// Falls back to `Command::new(name)` if resolution fails, so native
/// commands (git, cargo) still work even if `which` can't find them.
///
/// # Arguments
/// * `name` - Binary name (e.g., "vitest", "eslint")
///
/// # Returns
/// A `Command` configured with the resolved binary path.
///
/// In a test build a `git` command comes isolated as
/// `test_isolation::isolate_git_config` does it, so a test that runs rtk's own
/// git in-process neither obeys the developer's configuration nor an exported
/// `GIT_DIR` or `GIT_INDEX_FILE` — which git sets inside a pre-commit hook.
rtk::Command resolved_command(std::string_view name);

/// Return Composer bin directories in precedence order.
///
/// Composer allows overriding the default `vendor/bin` via `COMPOSER_BIN_DIR`
/// or `composer.json` `config.bin-dir`. Keep the default as a fallback so we
/// continue recognizing the common layout even when the repo is not configured.
std::vector<rtk::PathBuf> composer_bin_dirs();

std::vector<rtk::PathBuf> composer_tool_paths(std::string_view tool);

namespace detail {

// test-visible: private in Rust
std::vector<rtk::PathBuf> composer_bin_dirs_from(std::optional<std::string_view> env_bin_dir,
                                                 std::optional<std::string_view> composer_json);

}  // namespace detail

/// Join lines with newlines, or return "ok" when there is nothing left to show.
///
/// Shared by output filters that collapse fully to a success marker.
std::string join_or_ok(const std::vector<std::string_view>& lines);

/// Check if a tool exists on PATH (PATHEXT-aware on Windows).
///
/// Replaces manual `Command::new("which").arg(tool)` checks that fail on Windows.
bool tool_exists(std::string_view name);

/// Extract short name from AWS ARN.
/// Example: `arn:aws:ecs:region:acct:service/cluster/name` -> `name`
/// For simple ARNs like `arn:aws:iam::123:user/alice`, returns `alice`.
std::string_view shorten_arn(std::string_view arn);

/// Convert bytes to human-readable format (KB, MB, GB, TB).
/// Used for S3 object sizes.
std::string human_bytes(uint64_t bytes);

/// Decode child process output bytes, respecting the Windows console code page.
///
/// Valid UTF-8 is returned untouched — the overwhelmingly common case, and the
/// only one on Unix. Otherwise the buffer is decoded a line at a time: lines
/// that are valid UTF-8 keep their bytes, and only the lines that are not get
/// re-decoded through the console code page (GBK, Big5, CP850, …). Decoding
/// the whole buffer as a legacy code page at the first bad byte would mangle
/// output that was almost entirely valid UTF-8.
///
/// Falls back to lossy UTF-8 (`U+FFFD`) when no code page applies, matching the
/// previous behavior.
std::string decode_process_output(std::string_view bytes);

namespace detail {

/// Decode `bytes` line by line, keeping valid UTF-8 lines verbatim and passing
/// the rest through code page `cp` (lossy UTF-8 when `cp` is `None`).
///
/// The line is the decoding unit because a byte run is not one: GB18030's
/// four-byte sequences embed bytes in the ASCII digit range, so any rule that
/// stops a run at the first byte under `0x80` splits them. `\n` is unambiguous
/// in every encoding handled here — none of UTF-8, GBK, gb18030, Big5,
/// Shift_JIS, EUC-KR or the single-byte pages can produce it as a trail byte —
/// and a process does not switch encoding mid-line, so the whole line can be
/// handed to one decoder.
///
/// Takes the code page as a parameter so the walk and the mapping are
/// unit-testable on every platform, not only Windows.
// test-visible: private in Rust
std::string decode_mixed(std::string_view bytes, std::optional<uint16_t> cp);

}  // namespace detail

}  // namespace rtk::core::utils
