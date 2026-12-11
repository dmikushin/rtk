// Utility functions for text processing and command execution.
//
// Provides common helpers used across rtk commands:
// - ANSI color code stripping
// - Text truncation
// - Command execution with error context
#include "core/utils.hpp"

#include <fmt/format.h>

#include <unistd.h>

#include <cstdlib>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"
#include "text/lib.hpp"

#ifdef RTK_TEST
#include "core/test_isolation.hpp"
#endif

namespace rtk::core::utils {

std::string sanitize_for_terminal(std::string_view text) {
  std::string out;
  for (char32_t c : rtk::str::chars(strip_ansi(text))) {
    if (!rtk::str::is_control(c) || c == '\n' || c == '\t') out += rtk::str::from_char(c);
  }
  return out;
}

std::string_view strip_leading_bom(std::string_view input) {
  std::string_view s = input;
  while (auto rest = rtk::str::strip_prefix(s, "\xEF\xBB\xBF")) {
    s = *rest;
  }
  return s;
}

// `from_json_str` is a template, and PORTING.md (Headers) puts a template's body
// in the header: core/utils.hpp carries it, so there is nothing to translate
// here.

// Executes a command and returns cleaned stdout/stderr.
//
// # Arguments
// * `cmd` - Command to execute (e.g., "eslint")
// * `args` - Command arguments
//
// # Returns
// `(stdout: String, stderr: String, exit_code: i32)`
// Formats a token count with K/M suffixes for readability.
//
// # Arguments
// * `n` - Number of tokens
//
// # Returns
// Formatted string (e.g., "1.2M", "59.2K", "694")
//
// # Examples
// ```
// use rtk::utils::format_tokens;
// assert_eq!(format_tokens(1_234_567), "1.2M");
// assert_eq!(format_tokens(59_234), "59.2K");
// assert_eq!(format_tokens(694), "694");
// ```
std::string format_tokens(size_t n) {
  if (n >= 1000000) {
    return fmt::format("{:.1f}M", static_cast<double>(n) / 1000000.0);
  } else if (n >= 1000) {
    return fmt::format("{:.1f}K", static_cast<double>(n) / 1000.0);
  } else {
    return fmt::format("{}", n);
  }
}

std::string join_with_overflow(const std::vector<std::string>& items, size_t total, size_t max,
                               std::string_view label) {
  std::string out = rtk::str::join(items, "\n");
  if (total > max) {
    out += fmt::format("\n… +{} more {}", total - max, label);
  }
  return out;
}

std::string_view truncate_iso_date(std::string_view date) {
  if (date.size() >= 10) {
    return rtk::str::slice(date, 0, 10);
  }
  return date;
}

std::string ok_confirmation(std::string_view action, std::string_view detail) {
  if (detail.empty()) {
    return fmt::format("ok {}", action);
  } else {
    return fmt::format("ok {} {}", action, detail);
  }
}

namespace {

/// The signal a writer gets when its reader closes the pipe. `cmd | head -5`
/// ends this way every time and it is not an error.
constexpr int32_t SIGPIPE = 13;

/// Is a SIGPIPE from the child explained by rtk's own situation?
///
/// Only when rtk's stdout is itself a pipe, because only then is there a reader
/// downstream that could have closed early — which is the whole of `cmd | head`.
/// When rtk's stdout is a file or a terminal there is no pipe of ours to blame,
/// and a child dying of SIGPIPE is telling us something.
///
/// Asked through `/proc/self/fd/1` rather than `fstat`, because this crate
/// forbids `unsafe` and the stdlib has no safe way to stat a borrowed
/// descriptor. `std::fs::metadata` follows the link and reports the pipe
/// itself; without /proc it answers "not a pipe", which errs towards reporting.
bool stdout_is_a_pipe() {
  rtk::Result<rtk::fs::Metadata> meta = rtk::fs::metadata(rtk::Path("/proc/self/fd/1"));
  if (meta.is_err()) return false;
  return meta.value().is_fifo();
}

// The three helpers below are defined further down, after `decode_mixed`, in the
// order the Rust file has them; these declarations let the earlier translation
// of that walk reach them.
std::string decode_line(std::string_view line, std::optional<uint16_t> cp);
void warn_unmapped_codepage(uint16_t cp);
std::optional<uint16_t> output_codepage();

}  // namespace

int32_t exit_code_from_output(const rtk::Output& output, std::string_view label) {
  return exit_code_from_status(output.status, label);
}

std::optional<int32_t> msys_signal(int32_t code) {
  const int32_t sig = code >> 8;
  // PORTING.md drops the Windows target, so `cfg!(windows)` is false here and
  // the `then_some` never fires: a signal never arrives as an exit code.
  constexpr bool kWindows = false;
  if (kWindows && (code & 0xFF) == 0 && (1 <= sig && sig <= 64)) return sig;
  return std::nullopt;
}

int32_t exit_code_from_status(const rtk::ExitStatus& status, std::string_view label) {
  std::optional<int> code = status.code();
  if (code) {
    std::optional<int32_t> sig = msys_signal(*code);
    if (sig) {
      rtk::io::eprintln("[rtk] {}: process terminated by signal {}", label, *sig);
      return 128 + *sig;
    }
    return *code;
  }
  std::optional<int> sig = status.signal();
  if (sig) {
    if (*sig != SIGPIPE || !stdout_is_a_pipe()) {
      rtk::io::eprintln("[rtk] {}: process terminated by signal {}", label, *sig);
    }
    return 128 + *sig;
  }
  rtk::io::eprintln("[rtk] {}: process terminated by signal", label);
  return 1;
}

std::string fallback_tail(std::string_view output, std::string_view label, size_t n) {
  rtk::io::eprintln("[rtk] {}: output format not recognized, showing last {} lines", label, n);
  std::vector<std::string_view> lines = rtk::str::lines(output);
  const size_t start = lines.size() > n ? lines.size() - n : 0;
  // lines[start..].join("\n")
  return rtk::str::join(std::vector<std::string_view>(lines.begin() + static_cast<std::ptrdiff_t>(start),
                                                      lines.end()),
                        "\n");
}

rtk::Result<rtk::Unit> create_private_dir(const rtk::Path& path) {
  RTK_TRY_VOID(rtk::fs::create_dir_all(path));
  detail::set_owner_only(path, 0700);
  return rtk::Ok();
}

void restrict_file(const rtk::Path& path) {
  rtk::Result<rtk::fs::Metadata> meta = rtk::fs::metadata(path);
  if (meta.is_ok() && !meta.value().is_file()) {
    return;
  }
  detail::set_owner_only(path, 0600);
}

rtk::Result<rtk::fs::File> open_private(rtk::fs::OpenOptions& opts, const rtk::Path& path) {
  opts.mode = 0600;
  rtk::fs::File file = RTK_TRY(opts.open(path));
  detail::set_owner_only(path, 0600);
  return file;
}

namespace detail {

bool mode_already_correct(uint32_t actual, uint32_t target) { return (actual & 07777u) == target; }

void set_owner_only(const rtk::Path& path, uint32_t mode) {
  // Skip the chmod syscall once permissions already match. This runs on every
  // `Tracker::new()` call, which is now on the PreToolUse hook's hot path for
  // *every* Bash tool call (not just RTK-covered ones — see rtk-ai/rtk#3206's
  // hook_decisions ground-truth logging), under the project's <10ms latency
  // budget, so a redundant chmod on the already-correct common case adds up.
  // Falls through to chmod on any metadata-read failure, erring toward
  // enforcing the permission rather than silently skipping it.
  //
  rtk::Result<rtk::fs::Metadata> meta = rtk::fs::metadata(path);
  if (meta.is_ok() && mode_already_correct(meta.value().mode, mode)) {
    return;
  }
  (void)rtk::fs::set_permissions(path, mode);
}

}  // namespace detail

rtk::Command ruby_exec(std::string_view tool) {
  if (rtk::Path("Gemfile").exists()) {
    rtk::Command c("bundle");
    c.arg("exec").arg(std::string(tool));
    return c;
  }
  return rtk::Command(std::string(tool));
}

#ifdef RTK_TEST
size_t count_tokens(std::string_view text) { return rtk::str::split_whitespace(text).size(); }
#endif

std::string_view detect_package_manager() {
  return detect_package_manager_in(rtk::core::user_dirs::in_working_dir("."));
}

std::string_view detect_package_manager_in(const rtk::Path& dir) {
  if (dir.join("pnpm-lock.yaml").exists()) {
    return "pnpm";
  } else if (dir.join("yarn.lock").exists()) {
    return "yarn";
  } else if (dir.join("bun.lockb").exists() || dir.join("bun.lock").exists()) {
    return "bun";
  } else {
    return "npm";
  }
}

rtk::Command package_manager_exec(std::string_view tool) {
  return tool_exec(std::nullopt, tool, MissingTool::Fail);
}

std::string_view exec_runner(std::optional<std::string_view> runner, MissingTool missing) {
  if (runner) return *runner;
  // Nothing was named and rtk may fetch: npx is the only runner that can,
  // and lockfile detection would hand `pnpm exec` a tool the project
  // does not have.
  if (missing == MissingTool::Fetch) return "npx";
  std::string_view detected = detect_package_manager();
  // bunx always fetches; npm's runner is npx.
  if (detected == "bun" || detected == "npm") return "npx";
  return detected;
}

rtk::Command tool_exec(std::optional<std::string_view> runner, std::string_view tool,
                       MissingTool missing) {
  // Only when nothing was named: `bunx tsc` must resolve the project's tsc,
  // not a global one that happens to be on PATH. Both bunx and npx prefer
  // node_modules/.bin before fetching, so naming one is a real choice.
  if (!runner && tool_exists(tool)) {
    return resolved_command(tool);
  }
  std::string_view runner_name = exec_runner(runner, missing);
  if (runner_name == "pnpm") {
    rtk::Command c = resolved_command("pnpm");
    c.arg("exec").arg("--").arg(std::string(tool));
    return c;
  }
  if (runner_name == "yarn") {
    rtk::Command c = resolved_command("yarn");
    c.arg("exec").arg("--").arg(std::string(tool));
    return c;
  }
  if (runner_name == "bun" || runner_name == "bunx") {
    rtk::Command c = resolved_command("bunx");
    c.arg(std::string(tool));
    return c;
  }
  rtk::Command c = resolved_command("npx");
  if (missing == MissingTool::Fail) {
    c.arg("--no-install");
  }
  c.arg("--").arg(std::string(tool));
  return c;
}

std::string quote_arg_for_child(std::string_view arg) {
  std::string out;
  out.reserve(arg.size() + 2);
  out.push_back('"');
  size_t backslashes = 0;
  for (char32_t ch : rtk::str::chars(arg)) {
    if (ch == '\\') {
      backslashes += 1;
    } else if (ch == '"') {
      for (size_t i = 0; i < backslashes * 2 + 1; ++i) out.push_back('\\');
      backslashes = 0;
      out.push_back('"');
    } else {
      for (size_t i = 0; i < backslashes; ++i) out.push_back('\\');
      backslashes = 0;
      out += rtk::str::from_char(ch);
    }
  }
  // The closing quote is a quote too, so a trailing run is doubled as well.
  for (size_t i = 0; i < backslashes * 2; ++i) out.push_back('\\');
  out.push_back('"');
  return out;
}

namespace {

/// Unix: the argument vector reaches `execvp` verbatim, so there is nothing to
/// encode.
void push_child_arg(rtk::Command& cmd, std::string_view arg) { cmd.arg(std::string(arg)); }

}  // namespace

rtk::Command& child_arg(rtk::Command& cmd, std::string_view arg) {
  push_child_arg(cmd, arg);
  return cmd;
}

namespace {

// The `which` crate has no compat header, so PATH+PATHEXT resolution is
// transcribed here from which 8.0.6 (`finder.rs`, `checker.rs`, `sys.rs`), for
// its Unix `RealSys`. The crate reads the process's own `PATH`, the process's
// working directory and the passwd entry itself — a test build does not
// redirect it in Rust either, so neither does this.

/// `std::env::current_dir`, through `user_dirs::current_dir` — the redirect
/// PORTING.md requires, so a `PATH` entry relative to the working directory
/// resolves the same way in a test build as the rest of rtk does.
std::optional<rtk::PathBuf> current_dir() {
  rtk::Result<rtk::PathBuf> dir = rtk::core::user_dirs::current_dir();
  if (dir.is_err()) return std::nullopt;
  return std::move(dir).value();
}

/// The user's home directory, which `which`'s `Sys::home_dir` asks
/// `std::env::home_dir()` for. Answered by `user_dirs::home`, the redirect
/// PORTING.md requires of every user-location read: `getpwuid` — std's fallback
/// when `HOME` is unset — is a direct read the `test_isolation` scan refuses
/// outside `user_dirs`. In a test build this is therefore the scratch root
/// rather than the developer's home, which only affects a `~` in a `PATH` entry.
std::optional<rtk::PathBuf> home_dir() { return rtk::core::user_dirs::home(); }

/// `std::env::split_paths`: ':' separated; an empty component is kept, and is
/// the current directory.
std::vector<rtk::PathBuf> split_paths(std::string_view paths) {
  std::vector<rtk::PathBuf> out;
  size_t start = 0;
  for (;;) {
    const size_t colon = paths.find(':', start);
    const size_t end = colon == std::string_view::npos ? paths.size() : colon;
    out.emplace_back(std::string(paths.substr(start, end - start)));
    if (colon == std::string_view::npos) break;
    start = colon + 1;
  }
  return out;
}

/// `finder.rs`'s `tilde_expansion`: a leading `~` component becomes the user's
/// home directory.
rtk::PathBuf tilde_expansion(const rtk::Path& p) {
  std::vector<std::string> components = p.components();
  if (!components.empty() && components[0] == "~") {
    std::optional<rtk::PathBuf> home = home_dir();
    if (home) {
      rtk::PathBuf new_path = *home;
      for (size_t i = 1; i < components.size(); ++i) new_path.push(rtk::Path(components[i]));
      return new_path;
    }
  }
  return p;
}

/// `calc_cwd`'s `PathExt::to_absolute`: a relative path is `cwd` extended by its
/// components, the leading `CurDir` ones skipped.
rtk::PathBuf to_absolute(const rtk::Path& p, const rtk::Path& cwd) {
  if (p.is_absolute()) return p;
  rtk::PathBuf new_path = cwd;
  bool skipping = true;
  for (const std::string& component : p.components()) {
    if (skipping && component == ".") continue;
    skipping = false;
    new_path.push(rtk::Path(component));
  }
  return new_path;
}

/// `finder.rs`'s `is_ordinary_relative_path`: neither rooted nor a `~` path.
bool is_ordinary_relative_path(const rtk::Path& p) {
  if (p.has_root() || p.starts_with(rtk::Path("~"))) return false;
  return true;
}

/// `PathExt::has_separator`: `components().count() > 1`.
bool has_separator(const rtk::Path& p) { return p.components().size() > 1; }

/// `checker::is_valid`: the path names a regular file and `access(X_OK)`
/// succeeds. A path with an interior NUL fails `CString::new` in the crate and
/// reads as not executable.
bool is_valid(const rtk::Path& path) {
  rtk::Result<rtk::fs::Metadata> meta = rtk::fs::metadata(path);
  if (meta.is_err() || !meta.value().is_file()) return false;
  const std::string& raw = path.as_str();
  if (raw.find('\0') != std::string::npos) return false;
  return ::access(raw.c_str(), X_OK) == 0;
}

/// `which::which`.
rtk::Result<rtk::PathBuf> which(std::string_view binary_name) {
  constexpr std::string_view kNoPath =
      "no path to search and provided name is not an absolute path";
  constexpr std::string_view kNotFound = "cannot find binary path";

  const rtk::PathBuf path(binary_name);
  std::optional<rtk::PathBuf> cwd = current_dir();
  std::vector<rtk::PathBuf> candidates;
  if (path.is_absolute()) {
    candidates.push_back(path);
  } else if (cwd && has_separator(path)) {
    candidates.push_back(to_absolute(path, *cwd));
  } else {
    // Search binary in PATHs (defined in environment variable).
    const char* raw_paths = std::getenv("PATH");
    if (raw_paths == nullptr) return rtk::Err(rtk::Error::msg(std::string(kNoPath)));
    std::vector<rtk::PathBuf> paths = split_paths(raw_paths);
    if (paths.empty()) return rtk::Err(rtk::Error::msg(std::string(kNoPath)));
    // PowerShell Get-Command omits empty entries in PATH string, unix `which`
    // command does not. Emulate OS specific behavior here.
    for (const rtk::PathBuf& entry : paths) {
      rtk::PathBuf expanded = tilde_expansion(entry);
      if (cwd && is_ordinary_relative_path(expanded)) {
        expanded = to_absolute(expanded, *cwd);
      }
      candidates.push_back(expanded.join(path));
    }
  }
  for (const rtk::PathBuf& candidate : candidates) {
    if (is_valid(candidate)) return candidate;
  }
  return rtk::Err(rtk::Error::msg(std::string(kNotFound)));
}

}  // namespace

rtk::Result<rtk::PathBuf> resolve_binary(std::string_view name) {
  rtk::Result<rtk::PathBuf> resolved = which(name);
  if (resolved.is_err()) {
    return rtk::Err(std::move(resolved).error().context(
        fmt::format("Binary '{}' not found on PATH", name)));
  }
  return resolved;
}

rtk::Command resolved_command(std::string_view name) {
  // `#[allow(unused_mut)]`
  rtk::Result<rtk::PathBuf> resolved = resolve_binary(name);
  rtk::Command cmd = [&]() -> rtk::Command {
    if (resolved.is_ok()) return rtk::Command(resolved.value().as_str());
    const rtk::Error& e = resolved.error();
    // On Windows, resolution failure likely means a .CMD/.BAT wrapper
    // wasn't found — always warn so users have a signal.
    // On Unix, this is less common; only log in debug builds.
    //
    // `cfg!(any(target_os = "windows", debug_assertions))`: PORTING.md drops
    // Windows, so the condition is `debug_assertions`, which a CMake Release
    // build's NDEBUG stands in for. `cargo test` builds with debug_assertions
    // on, so a test build (RTK_TEST) keeps the warning even though CMake
    // configures it as a Release build.
#if !defined(NDEBUG) || defined(RTK_TEST)
    rtk::io::eprintln("rtk: Failed to resolve '{}' via PATH, falling back to direct exec: {}", name,
                      e.to_string());
#else
    (void)e;
#endif
    return rtk::Command(std::string(name));
  }();
#ifdef RTK_TEST
  if (name == "git") {
    rtk::core::test_isolation::isolate_git_config(cmd);
  }
#endif
  return cmd;
}

namespace {

std::optional<rtk::PathBuf> read_composer_bin_dir(std::string_view composer_json);

}  // namespace

std::vector<rtk::PathBuf> composer_bin_dirs() {
  // Resolution depends only on the process's env + cwd composer.json, both
  // constant for a single rtk invocation. The rewrite hot path queries this
  // several times per command segment, so read the file once and cache.
  //
  // In a test build both belong to the calling test, so nothing is cached.
  auto resolve = []() {
    std::optional<std::string> env_bin_dir = rtk::core::user_env::var("COMPOSER_BIN_DIR");
    std::optional<std::string> composer_json =
        rtk::fs::read_to_string(rtk::core::user_dirs::in_working_dir("composer.json")).ok();
    std::optional<std::string_view> env_view;
    if (env_bin_dir) env_view = *env_bin_dir;
    std::optional<std::string_view> json_view;
    if (composer_json) json_view = *composer_json;
    return detail::composer_bin_dirs_from(env_view, json_view);
  };
#ifndef RTK_TEST
  // `static CACHE: std::sync::OnceLock<Vec<PathBuf>>`; a C++ function-local
  // static is initialised once, thread-safely, on first use.
  static const std::vector<rtk::PathBuf> CACHE = resolve();
  return CACHE;
#else
  return resolve();
#endif
}

std::vector<rtk::PathBuf> composer_tool_paths(std::string_view tool) {
  std::vector<rtk::PathBuf> out;
  for (const rtk::PathBuf& dir : composer_bin_dirs()) {
    out.push_back(dir.join(rtk::Path(tool)));
  }
  return out;
}

namespace detail {

std::vector<rtk::PathBuf> composer_bin_dirs_from(std::optional<std::string_view> env_bin_dir,
                                                 std::optional<std::string_view> composer_json) {
  std::vector<rtk::PathBuf> dirs;

  std::optional<rtk::PathBuf> configured;
  if (env_bin_dir) {
    const std::string_view trimmed = rtk::str::trim(*env_bin_dir);
    if (!trimmed.empty()) configured = rtk::PathBuf(std::string(trimmed));
  }
  if (!configured && composer_json) {
    configured = read_composer_bin_dir(*composer_json);
  }
  if (configured) {
    dirs.push_back(*configured);
  }

  const rtk::PathBuf default_dir("vendor/bin");
  bool has_default = false;
  for (const rtk::PathBuf& dir : dirs) {
    if (dir == default_dir) has_default = true;
  }
  if (!has_default) {
    dirs.push_back(default_dir);
  }

  return dirs;
}

}  // namespace detail

namespace {

std::optional<rtk::PathBuf> read_composer_bin_dir(std::string_view composer_json) {
  rtk::Result<rtk::json::Value> parsed = from_json_str<rtk::json::Value>(composer_json);
  if (parsed.is_err()) return std::nullopt;
  const rtk::json::Value* config = rtk::json::get(parsed.value(), "config");
  if (config == nullptr) return std::nullopt;
  const rtk::json::Value* bin_dir = rtk::json::get(*config, "bin-dir");
  if (bin_dir == nullptr) return std::nullopt;
  std::optional<std::string_view> raw = rtk::json::as_str(*bin_dir);
  if (!raw) return std::nullopt;
  const std::string_view trimmed = rtk::str::trim(*raw);
  if (trimmed.empty()) {
    return std::nullopt;
  } else {
    return rtk::PathBuf(std::string(trimmed));
  }
}

}  // namespace

std::string join_or_ok(const std::vector<std::string_view>& lines) {
  if (lines.empty()) {
    return "ok";
  } else {
    return rtk::str::join(lines, "\n");
  }
}

bool tool_exists(std::string_view name) { return which(name).is_ok(); }

std::string_view shorten_arn(std::string_view arn) {
  // ARNs use "/" or ":" as separators. Try "/" first (service/cluster/name pattern),
  // then fall back to ":" for Lambda/IAM ARNs.
  std::vector<std::string_view> by_slash = rtk::str::rsplit(arn, '/');
  std::string_view slash_result = by_slash.empty() ? arn : by_slash[0];
  // If rsplit('/') returned the whole string (no '/' found), try ':'
  if (slash_result == arn) {
    std::vector<std::string_view> by_colon = rtk::str::rsplit(arn, ':');
    return by_colon.empty() ? arn : by_colon[0];
  } else {
    return slash_result;
  }
}

std::string human_bytes(uint64_t bytes) {
  constexpr uint64_t KB = 1024;
  constexpr uint64_t MB = KB * 1024;
  constexpr uint64_t GB = MB * 1024;
  constexpr uint64_t TB = GB * 1024;

  if (bytes >= TB) {
    return fmt::format("{:.1f} TB", static_cast<double>(bytes) / static_cast<double>(TB));
  } else if (bytes >= GB) {
    return fmt::format("{:.1f} GB", static_cast<double>(bytes) / static_cast<double>(GB));
  } else if (bytes >= MB) {
    return fmt::format("{:.1f} MB", static_cast<double>(bytes) / static_cast<double>(MB));
  } else if (bytes >= KB) {
    return fmt::format("{:.1f} KB", static_cast<double>(bytes) / static_cast<double>(KB));
  } else {
    return fmt::format("{} B", bytes);
  }
}

std::string decode_process_output(std::string_view bytes) {
  // Fast path: fully valid UTF-8 needs no scanning and no allocation beyond
  // the copy. This is every Unix run and every UTF-8 console on Windows.
  if (rtk::str::is_valid_utf8(bytes)) return std::string(bytes);
  return detail::decode_mixed(bytes, output_codepage());
}

namespace detail {

std::string decode_mixed(std::string_view bytes, std::optional<uint16_t> cp) {
  std::string out;
  out.reserve(bytes.size());
  // `split_inclusive` keeps the terminator, so line endings survive intact
  // and an empty input yields no chunks at all.
  for (std::string_view line : rtk::str::split_inclusive(bytes, '\n')) {
    if (rtk::str::is_valid_utf8(line)) {
      out.append(line);
    } else {
      out.append(decode_line(line, cp));
    }
  }
  return out;
}

}  // namespace detail

namespace {

/// Decode one line that failed UTF-8 validation using code page `cp`.
///
/// A code page result is only accepted when it decodes cleanly. A line that is
/// really UTF-8 with a corrupt byte usually fails the code page decoder too,
/// and lossy UTF-8 preserves its valid characters where the code page would
/// turn all of them into mojibake.
///
/// PORTING.md drops the Windows console code pages, and with them the
/// `encoding_rs`, `codepage` and `oem_cp` tables that map a page onto a
/// decoder, so no page has a table here: every `Some(cp)` takes the
/// unmapped-page branch Rust takes for a page neither crate knows. That branch
/// is unreachable in production on Unix, where `output_codepage()` is `None`.
std::string decode_line(std::string_view line, std::optional<uint16_t> cp) {
  if (cp) {
    warn_unmapped_codepage(*cp);
  }
  return rtk::str::from_utf8_lossy(line);
}

/// Warn once that output is being decoded lossily because the console code
/// page has no known table — previously this fell back silently.
void warn_unmapped_codepage(uint16_t cp) {
  static std::once_flag WARNED;
  std::call_once(WARNED, [cp]() {
    rtk::io::eprintln(
        "[rtk] warning: no decoder for console code page {}; non-UTF-8 output will be shown with "
        "replacement characters",
        cp);
  });
}

/// The code page child output should be decoded with, or `None` when the
/// platform has no such concept (every Unix) and lossy UTF-8 should be used.
std::optional<uint16_t> output_codepage() { return std::nullopt; }

}  // namespace

}  // namespace rtk::core::utils
