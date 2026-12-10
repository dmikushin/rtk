//! Legacy file-based recovery ("tee" mode) — may be deprecated. Prefer the
//! sqlite recall store (`[retriever] mode = "sqlite"`); see retriever.rs.
//
// Declared in the Rust file's order with the deviations C++ forces: the
// `#[cfg(windows)] fn msys_home_to_native` is dropped (Linux and macOS only),
// and its arm in `hint_home` with it, leaving the one body that arm always
// took outside Windows. `sha2` is an implementation detail of `short_hash`,
// which stays in the .cpp, as does the first 6 hex chars it prints.
#pragma once

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/result.hpp"
#include "core/config.hpp"
#include "core/retriever.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace rtk::core::tee_file {

/// Sanitize a command slug for use in filenames.
/// Replaces non-alphanumeric chars (except underscore/hyphen) with underscore.
/// Long slugs (usually an embedded file path that duplicates the command the LLM
/// already issued) collapse to a short readable prefix plus a short disambiguating
/// hash, keeping recovery filenames unique but compact — fewer tokens per tee hint.
std::string sanitize_slug(std::string_view slug);

// `fn short_hash(s: &str) -> String` — private, reached only by `sanitize_slug`: .cpp.

// `const LEGACY_ACTIVITY_WINDOW_SECS: u64 = 30 * 86_400;` — private: .cpp.

namespace detail {

/// `fn has_recent_logs(dir: &Path, now: SystemTime) -> bool` — private, reached
/// by `legacy_tee_migration_pending` and by this file's own test module.
// test-visible: private in Rust
bool has_recent_logs(const rtk::Path& dir, rtk::SystemTime now);

}  // namespace detail

bool legacy_tee_migration_pending();

inline constexpr std::string_view LEGACY_TEE_NOTICE =
    "Recovery hints moved to a sqlite store: read them with `rtk recall <hash>`.\n"
    "Recent tee .log files were found; to keep the legacy file mode, run\n"
    "`rtk config recall tee`.";

std::optional<rtk::PathBuf> resolved_tee_dir();

/// In a test build `RTK_TEE_DIR` is only what the test itself set, never an
/// exported one — that names the developer's own spool — and `tee_directory`
/// comes from the test's own configuration. `cleanup_old_files` deletes from
/// whatever this returns, so a test that sets either points it at a directory
/// of its own.
std::optional<rtk::PathBuf> get_tee_dir(const rtk::core::retriever::RetrieverConfig& cfg);

namespace detail {

/// `fn cleanup_old_files(dir: &Path, max_files: usize)` — private, reached by
/// `write_named_tee_file` and by this file's own test module.
// test-visible: private in Rust
void cleanup_old_files(const rtk::Path& dir, size_t max_files);

/// `fn create_tee_dir(tee_dir: &Path) -> Option<()>` — private, reached only by
/// `write_named_tee_file`: .cpp.

/// `fn write_tee_file(raw, slug, dir, max_file_size, max_files) -> Option<PathBuf>`
/// — private, reached by `write` and by this file's own test module.
// test-visible: private in Rust
std::optional<rtk::PathBuf> write_tee_file(std::string_view raw, std::string_view slug,
                                           const rtk::Path& dir, size_t max_file_size,
                                           size_t max_files);

}  // namespace detail

std::optional<rtk::PathBuf> write_named_tee_file(std::string_view raw, std::string_view filename,
                                                 const rtk::Path& dir, size_t max_file_size,
                                                 size_t max_files);

// `#[cfg(windows)] fn msys_home_to_native`, and the `#[cfg(windows)]` arm of
// `hint_home` that calls it, are dropped: the platform section says Windows
// code is dropped and the other arm kept unconditionally.

namespace detail {

/// The home the hint's `~/` and `$HOME/` are expanded against: the invoking
/// shell's `$HOME`, which Git Bash/MSYS set themselves and which can differ
/// from the OS profile folder on redirected/roaming Windows profiles. Falls
/// back to `user_dirs::home` when `HOME` is unset.
///
/// Private, reached by `display_path` and by this file's own test module.
// test-visible: private in Rust
std::optional<rtk::PathBuf> hint_home();

/// `fn display_path(path: &Path) -> String` — private, reached by
/// `display_shell_path` and by this file's own test module.
// test-visible: private in Rust
std::string display_path(const rtk::Path& path);

/// `fn needs_shell_quoting(path: &str) -> bool` and
/// `fn escape_double_quoted_path(path: &str) -> String` — private, reached only
/// by `display_shell_path`: .cpp.

/// `fn display_shell_path(path: &Path) -> String` — private, reached by
/// `format_hint`, `force_tee_hint` and `force_tee_tail_hint`, and by this
/// file's own test module.
// test-visible: private in Rust
std::string display_shell_path(const rtk::Path& path);

/// `fn write(cfg: &RetrieverConfig, content: &str, slug: &str) -> Option<PathBuf>`
/// — private, reached only by `tee_and_hint`, `force_tee_hint` and
/// `force_tee_tail_hint`: .cpp.

}  // namespace detail

std::string format_hint(const rtk::Path& path);

std::optional<std::string> tee_and_hint(const rtk::core::retriever::RetrieverConfig& cfg,
                                        std::string_view raw, std::string_view slug);

std::optional<std::string> force_tee_hint(const rtk::core::retriever::RetrieverConfig& cfg,
                                          std::string_view content, std::string_view slug);

std::optional<std::string> force_tee_tail_hint(const rtk::core::retriever::RetrieverConfig& cfg,
                                               std::string_view content, std::string_view slug,
                                               size_t line_offset);

}  // namespace rtk::core::tee_file
