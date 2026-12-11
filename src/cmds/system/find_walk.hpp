// Gitignore-aware directory walk, as `cmds/system/find_cmd` needs it.
//
// `find_cmd.rs` walks with the `ignore` crate's `WalkBuilder` (ignore 0.4.34, over walkdir
// 2.5.1 and globset 0.4.18) and asks it for exactly this:
//
//     WalkBuilder::new(path)
//         .hidden(!search_hidden)   // skip dotfiles unless the pattern targets them
//         .git_ignore(true)
//         .git_global(ambient_ignores)
//         .parents(ambient_ignores)
//         .git_exclude(true)
//         .max_depth(..)            // when -maxdepth was given
//
// Each of those settings is reproduced here: the same override/type matchers (both empty —
// find_cmd sets neither), the same precedence chain (.gitignore, .git/info/exclude, the
// global excludes file, the ignore files of the directories above the root, and the hidden
// rule last), the same gitignore line syntax (globset's, with `literal_separator` and
// `backslash_escape`, `allow_unclosed_class`, and gitignore's own `**/`, `/**` and `/`
// rewrites), and the same traversal order (walkdir's, unsorted: the order the file system
// returns, depth-first, a directory before its contents).
//
// This file is C++-only: Rust got all of it from three crates, so there is no Rust file it
// mirrors. It is in `namespace detail` for that reason and is not part of any Rust API.
#pragma once

#include "compat/path.hpp"
#include "compat/regex.hpp"
#include "compat/result.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::system::find_cmd::detail::walk {

/// One compiled gitignore glob, as globset's `Glob` holds it: the original line, the
/// "actual" glob the rewrites produced, and the two flags the match reports.
struct IgnoreGlob {
  std::optional<rtk::PathBuf> from;
  std::string original;
  std::string actual;
  bool is_whitelist = false;
  bool is_only_dir = false;

  /// One `GlobBuilder` output: gitignore matches each glob against the whole path with
  /// `^(?:<regex>)$`. Held by pointer because `rtk::Regex` has no default constructor,
  /// which `GlobSet::compile` below is.
  std::shared_ptr<const rtk::Regex> regex;
};

/// globset's `GlobSet`: a list of globs, matched in order, and the LAST match wins
/// (`matches_candidate_into` collects every match and `matched_stripped` walks the list in
/// reverse). `literal_separator` is on for gitignore globs, so `*` and `?` never cross a `/`.
class GlobSet {
 public:
  /// Compile `glob` (already through gitignore's rewrites) the way
  /// `GlobBuilder::new(glob).literal_separator(true).case_insensitive(..)
  /// .backslash_escape(true).allow_unclosed_class(..)` would. The error text is globset's
  /// `ErrorKind` Display, which `find_cmd` never reads (a bad glob is dropped from the
  /// matcher), so a failed compile is reported as `false`.
  static std::optional<GlobSet> compile(std::string_view glob, bool case_insensitive,
                                        bool allow_unclosed_class);
  bool matches(std::string_view candidate) const;
  const std::shared_ptr<const rtk::Regex>& regex() const { return regex_; }
  /// `GlobSet::empty()` — no globs, matches nothing.
  GlobSet() = default;

 private:
  std::shared_ptr<const rtk::Regex> regex_;
};

/// What one glob decided, as `ignore::Match<&Glob>` carries it.
struct IgnoreMatch {
  enum class Kind { None, Ignore, Whitelist };
  Kind kind = Kind::None;
  const IgnoreGlob* glob = nullptr;
};

/// `ignore::Gitignore`: the globs of one or more gitignore files in one directory, matched
/// relative to that directory (`root`).
class Gitignore {
 public:
  /// `Gitignore::empty()`
  Gitignore() = default;

  /// `GitignoreBuilder::new(root)` + `add_line(..)` per line of `contents`, which is
  /// `GitignoreBuilder::add`'s line loop: a UTF-8 BOM stripped from the first line, then
  /// [`add_line`].
  static Gitignore from_contents(rtk::PathBuf root, std::string_view contents);

  bool is_empty() const { return globs_.empty(); }

  /// `matched`: strip the root off `path`, then [`matched_stripped`].
  IgnoreMatch matched(std::string_view path, bool is_dir) const;

  /// `Gitignore::strip`: the path relative to this matcher's root.
  std::string_view strip(std::string_view path) const;

  /// `matched_stripped`
  IgnoreMatch matched_stripped(std::string_view path, bool is_dir) const;

  /// `GitignoreBuilder::add`'s tail: one compiled glob joins the set, in file order.
  void push_glob(IgnoreGlob glob) { globs_.push_back(std::move(glob)); }
  size_t glob_count() const { return globs_.size(); }

 private:
  rtk::PathBuf root_ = ".";
  std::vector<IgnoreGlob> globs_;
};

/// `ignore::gitignore::GitignoreBuilder`'s `add_line`: the single place gitignore's glob
/// syntax is interpreted. Returns false when globset rejects the rewritten glob (the line is
/// then dropped, as `add` reports the error and the builder keeps going).
bool add_line(Gitignore& gitignore, std::optional<rtk::PathBuf> from, std::string line,
              bool case_insensitive, bool allow_unclosed_class);

/// `ignore::dir::IgnoreOptions` — the fields `find_cmd` sets, with the crate's defaults for
/// the rest, so the values `WalkBuilder` starts from are visible next to where they are read.
struct IgnoreOptions {
  bool hidden = true;
  bool ignore_ = true;
  bool parents = true;
  bool git_global = true;
  bool git_ignore = true;
  bool git_exclude = true;
  // `ignore_case_insensitive` and `require_git` are fixed: `find_cmd` sets neither, and the
  // crate's own defaults are `false` and `true`.
};

/// One node of the matcher chain: the ignore files of one directory, plus a link to its
/// parent. `ignore::dir::IgnoreInner` with the pieces `find_cmd`'s walk actually consults.
struct IgnoreNode {
  rtk::PathBuf dir;
  std::shared_ptr<const IgnoreNode> parent;
  bool is_absolute_parent = false;
  bool has_git = false;
  Gitignore ignore_matcher;        // .ignore
  Gitignore git_ignore_matcher;    // .gitignore
  Gitignore git_exclude_matcher;   // .git/info/exclude
};

/// `ignore::dir::Ignore`: the matcher chain and the options, with the same `matched` /
/// `matched_dir_entry` answers. The global gitignore (one matcher, `ignore::Gitignore`) and
/// the type/override matchers (empty for `find_cmd`) are held beside it, as the crate holds
/// them on its root node.
class Ignore {
 public:
  /// `WalkBuilder::build_ignore`: the root node, with the global gitignore read from
  /// `gitconfig_excludes_path()` when `git_global` is on.
  static Ignore root(IgnoreOptions opts);

  /// `Ignore::add_parents` for the walk's root path: the ignore files of every directory
  /// above `path`, built from the file system root down, plus the repository markers that
  /// decide `has_git`. The chain returned is the matcher for `path` itself.
  Ignore add_parents(const rtk::Path& path) const;

  /// `Ignore::add_child` — the ignore files of `dir`, hung off this node.
  Ignore add_child(const rtk::Path& dir) const;

  const IgnoreNode& node() const { return *node_; }

  /// `matched(path, is_dir)`
  IgnoreMatch matched(std::string_view path, bool is_dir) const;

  /// `matched_dir_entry`: [`matched`], then the hidden rule (only when no ignore rule fired).
  IgnoreMatch matched_dir_entry(std::string_view path, bool is_dir) const;

  /// The `opts.hidden` flag the hidden rule reads.
  bool ignores_hidden() const { return opts_.hidden; }

 private:
  std::shared_ptr<const IgnoreNode> node_;
  IgnoreOptions opts_;
  Gitignore git_global_matcher_;
};

/// The global gitignore in effect, as `ignore` resolves it: `core.excludesFile` from
/// $GIT_CONFIG_GLOBAL, then ~/.gitconfig, then $XDG_CONFIG_HOME/git/config, then
/// /etc/gitconfig, and otherwise $XDG_CONFIG_HOME/git/ignore (or ~/.config/git/ignore).
/// C++-only, beside the walk it serves; the Rust file has no equivalent because the crate
/// owns it.
std::optional<rtk::PathBuf> gitconfig_excludes_path();

/// One entry the walk yields. `ignore::DirEntry`, with the pieces `find_cmd` reads: the path,
/// the depth, and whether the entry is a directory.
struct WalkEntry {
  rtk::PathBuf path;
  size_t depth = 0;
  bool is_dir = false;
  bool is_symlink = false;
};

/// `ignore::WalkBuilder`'s settings that `find_cmd` uses.
struct WalkBuilderOptions {
  bool hidden = true;
  bool git_ignore = true;
  bool git_global = true;
  bool parents = true;
  bool git_exclude = true;
  std::optional<size_t> max_depth;
};

/// The walk `WalkBuilder::new(path)....build()` produces, as a vector: `find_cmd` iterates it
/// once, flattening the errors away (`.flatten()`), so an entry that could not be read simply
/// does not appear.
std::vector<WalkEntry> walk(const rtk::Path& path, const WalkBuilderOptions& options);

/// `pathutil::file_name`: the final component, `None` for an empty path and for a path whose
/// final component is exactly `.` or `..`.
std::optional<std::string_view> file_name(std::string_view path);

/// `pathutil::is_hidden_path`: the final component starts with a `.`.
bool is_hidden_path(std::string_view path);

}  // namespace rtk::cmds::system::find_cmd::detail::walk
