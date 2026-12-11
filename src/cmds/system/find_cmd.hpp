//! Filters find results by grouping files by directory.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"
#include "core/tracking.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace rtk::cmds::system::find_cmd {

/// Entry point from main.rs — dispatches on find's grammar then delegates.
rtk::Result<int32_t> run_from_args(const std::vector<std::string>& args, uint8_t verbose);

// `#[allow(clippy::too_many_arguments)]`
rtk::Result<int32_t> run(std::string_view label, std::string_view pattern, std::string_view path,
                         size_t max_results, bool max_explicit, std::optional<size_t> max_depth,
                         std::string_view file_type, bool case_insensitive, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// Match a filename against a glob pattern (supports `*` and `?`).
bool glob_match(std::string_view pattern, std::string_view name);

// test-visible: private in Rust
bool glob_match_inner(std::string_view pat, std::string_view name);

// test-visible: private in Rust
/// Parsed arguments from either native find or RTK find syntax.
//
// `#[derive(Debug)]`
struct FindArgs {
  std::string pattern;
  std::string path;
  size_t max_results = 0;
  bool max_explicit = false;
  std::optional<size_t> max_depth;
  std::string file_type;
  bool case_insensitive = false;

  /// `impl Default for FindArgs`
  static FindArgs default_();

  bool operator==(const FindArgs&) const = default;
};

// test-visible: private in Rust
inline constexpr std::string_view VERBATIM_ACTIONS[] = {
    "-exec",  "-execdir", "-ok",   "-okdir", "-delete", "-print",  "-print0",
    "-printf", "-fprint", "-fprint0", "-fprintf", "-ls",  "-fls",
};

// test-visible: private in Rust
/// Rust's `enum Dispatch` — the two data-carrying variants become structs named after them, so
/// `Dispatch::Native { .. }` reads here as `Dispatch::Native{..}` and the tuple variant
/// `Verbatim(Vec<String>)` as `Verbatim{args}`.
struct Dispatch {
  struct Native {
    FindArgs parsed;
    std::string label;
  };

  struct Compress {
    std::vector<std::string> options;
    std::vector<std::string> paths;
    std::vector<std::string> expr;
    std::optional<size_t> max;
    std::optional<std::string> file_type;
    std::string label;
  };

  struct Verbatim {
    std::vector<std::string> args;
  };

  std::variant<Native, Compress, Verbatim> value;
};

// test-visible: private in Rust
bool is_expression_token(std::string_view token);

// test-visible: private in Rust
bool has_glob_meta(std::string_view token);

// test-visible: private in Rust
bool looks_like_path(std::string_view token);

// test-visible: private in Rust
/// Leading find options: `-H`, `-L`, `-P`, `-D debugopts`, `-Olevel`.
size_t leading_options_len(const std::vector<std::string>& args);

// test-visible: private in Rust
/// The subset rtk walks itself: one path, each of -name/-iname (globs with * and ?
/// only), -type f|d, -maxdepth N, -m/--max N, -t/--file-type f|d at most once.
std::optional<FindArgs> parse_subset(const std::vector<std::string>& paths,
                                     const std::vector<std::string>& expr);

// test-visible: private in Rust
/// find syntax: `find [options] [paths...] [expression]` — paths end at the first
/// token starting with `-`, `!` or a parenthesis, exactly like find.
/// RTK syntax: `find <pattern> [path] [-m max] [-t type]` — used when the first
/// token contains `*` or `?`, or is not an existing directory.
rtk::Result<Dispatch> dispatch(const std::vector<std::string>& original);

// test-visible: private in Rust
/// RTK syntax `find <pattern> [path] ...` rewritten as find syntax
/// `[path] -name <pattern> ...` so every token after the pattern is dispatched
/// like any find expression.
std::vector<std::string> legacy_to_find_syntax(const std::vector<std::string>& args);

// test-visible: private in Rust
/// rtk's own flags are only recognized at the very end of the command line,
/// where they cannot be an -exec argument or a predicate value.
struct TrailingRtkFlags {
  std::vector<std::string> rest;
  std::optional<size_t> max;
  std::optional<std::string> file_type;
};

// test-visible: private in Rust
TrailingRtkFlags peel_trailing_rtk_flags(const std::vector<std::string>& args);

// test-visible: private in Rust
rtk::Result<int32_t> run_verbatim(const std::vector<std::string>& args, uint8_t verbose);

// test-visible: private in Rust
/// The tracked command for a find run: the arguments exactly as they were passed to
/// `rtk find`, quoted, with one blank between words.
std::string find_label(const std::vector<std::string>& args);

// test-visible: private in Rust
rtk::Result<int32_t> run_compress(const std::vector<std::string>& options,
                                  const std::vector<std::string>& paths,
                                  const std::vector<std::string>& expr,
                                  std::optional<size_t> max, const std::string* file_type,
                                  std::string_view track_cmd, uint8_t verbose);

// test-visible: private in Rust
inline constexpr size_t DISCLOSURE_ENTRY_CAP = 20'000;

// test-visible: private in Rust
std::pair<std::vector<std::string>, std::vector<std::string>> native_walk(
    std::string_view path, std::string_view pattern, std::optional<size_t> max_depth,
    bool want_dirs, bool case_insensitive, bool ambient_ignores);

// test-visible: private in Rust
bool name_matches(std::string_view pattern, std::string_view name, bool case_insensitive);

// test-visible: private in Rust
std::string relative_display(const rtk::Path& entry_path, std::string_view root);

// test-visible: private in Rust
inline constexpr size_t FILTERED_CAP = 1000;

// test-visible: private in Rust
inline constexpr std::string_view UNREPORTED_DIR = ".git";

// test-visible: private in Rust
std::vector<std::string> disclose_filtered(
    std::string_view root, std::string_view pattern, std::optional<size_t> max_depth,
    bool want_dirs, bool case_insensitive,
    const std::vector<std::pair<rtk::PathBuf, size_t>>& visited_dirs,
    const std::vector<rtk::PathBuf>& visited);

// test-visible: private in Rust
std::optional<std::string> filtered_hint(const std::vector<std::string>& filtered);

// test-visible: private in Rust
std::string render(std::vector<std::string> files, size_t max_results, bool max_explicit,
                   const std::vector<std::string>& filtered, std::string_view track_cmd,
                   std::string_view raw_output,
                   const rtk::core::tracking::TimedExecution& timer);

// test-visible: private in Rust
std::vector<std::string> group_by_dir_keys(const std::vector<std::string>& files);

// test-visible: private in Rust
/// `group_by_dir`: directory → the file names in it, in first-seen order.
std::pair<std::vector<std::string>, std::vector<std::vector<std::string>>> group_by_dir(
    const std::vector<std::string>& files);

// test-visible: private in Rust
std::vector<std::string> display_ordered(const std::vector<std::string>& files);

// test-visible: private in Rust
std::string build_capped_listing(const std::vector<std::string>& files, size_t max_results);

}  // namespace detail

}  // namespace rtk::cmds::system::find_cmd
