// Filters git output — log, status, diff, and more — keeping just the essential info.
//
// Port of `src/cmds/git/git_cmd.rs`, production half (lines 1-5017; the file's
// `#[cfg(test)] mod tests` starts at 5018 and is ported to
// `cpp/test/cmds/git/git_cmd_test.cpp` and `git_cmd_2_test.cpp`).
//
// C++ mapping notes
// -----------------
//  * `pub enum GitCommand` carries an `impl` block, which a C++ `enum class` cannot, so it is a
//    class holding Rust's discriminant as `Tag`, and each variant is a nested empty struct that
//    converts to it — which is what keeps the Rust call sites readable: `GitCommand::Log{}`,
//    `GitCommand::Stash{std::optional<std::string>{"list"}}`, and a bare `GitCommand::Status` in
//    the `gt` forwarder all spell as they do in Rust.
//  * `mod read`'s `LogTokens`/`DiffTokens` are newtypes over `Vec<Token>` that exist only to
//    type-check which grammar a predicate may ask a flag of. `Token` already carries the grammar
//    it was read with (`detail::Declared`), so the check stays and only the compile-time half is
//    gone: both are `std::vector<Token>` here, and a predicate given tokens of the other grammar
//    panics in a debug build exactly as Rust's does.
//  * Every `const X: &[Flag]` becomes a named `constexpr Flag X[]` (a `std::span` cannot be built
//    from a braced list without the array dying with the initializer), and every `Grammar` a named
//    table array. `Flag::short`/`Flag::long`/`Grammar::new` are `Flag::short_`/`Flag::long_`/
//    `Grammar::new_` — `short` and `long` are C++ keywords.
//  * Items `pub`/`pub(crate)` in Rust are declared here; the rest are private and live in
//    `namespace detail` only where this file's own test module reaches them (`// test-visible:
//    private in Rust`). Everything else stays in the `.cpp`'s anonymous namespace.
#pragma once

#include "compat/process.hpp"
#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/stream.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::cmds::git::git_cmd {

using rtk::core::arg_tokenizer::Dialect;
using rtk::core::arg_tokenizer::Flag;
using rtk::core::arg_tokenizer::FlagTable;
using rtk::core::arg_tokenizer::Grammar;
using rtk::core::arg_tokenizer::Token;
using rtk::core::arg_tokenizer::TokenKind;
using rtk::core::arg_tokenizer::ValueSpec;

/// Rust: `#[derive(Debug, Clone)] pub enum GitCommand { .. Stash { subcommand: Option<String> } }`.
///
/// The variants are the nested structs below, which convert to this type; `Tag` is Rust's
/// discriminant.
class GitCommand {
 public:
  enum class Tag {
    Diff,
    Log,
    Status,
    Show,
    Add,
    Commit,
    Checkout,
    Push,
    Pull,
    Branch,
    Fetch,
    Stash,
    Worktree,
    LsTree,
  };

  constexpr GitCommand() = default;
  constexpr explicit GitCommand(Tag tag) : tag_(tag) {}  // NOLINT: `GitCommand::Log` is a value

  /// The word git expects, for rebuilding the argv clap took apart.
  std::string_view git_name() const;

  Tag tag() const { return tag_; }
  /// `GitCommand::Stash { subcommand }`: the subcommand clap carved out of the trailing args.
  const std::optional<std::string>& subcommand() const { return subcommand_; }

  struct Diff {
    constexpr operator GitCommand() const;  // NOLINT: `GitCommand::Diff{}` in Rust
  };
  struct Log {
    constexpr operator GitCommand() const;
  };
  struct Status {
    constexpr operator GitCommand() const;
  };
  struct Show {
    constexpr operator GitCommand() const;
  };
  struct Add {
    constexpr operator GitCommand() const;
  };
  struct Commit {
    constexpr operator GitCommand() const;
  };
  struct Checkout {
    constexpr operator GitCommand() const;
  };
  struct Push {
    constexpr operator GitCommand() const;
  };
  struct Pull {
    constexpr operator GitCommand() const;
  };
  struct Branch {
    constexpr operator GitCommand() const;
  };
  struct Fetch {
    constexpr operator GitCommand() const;
  };
  /// `GitCommand::Stash { subcommand: Option<String> }`.
  struct Stash {
    std::optional<std::string> subcommand;

    operator GitCommand() const;  // NOLINT: payload-carrying variant, so not `constexpr`
  };
  struct Worktree {
    constexpr operator GitCommand() const;
  };
  struct LsTree {
    constexpr operator GitCommand() const;
  };

 private:
  Tag tag_ = Tag::Diff;
  std::optional<std::string> subcommand_;
};

// A class's own `constexpr` member functions cannot construct it while the type is incomplete,
// so the converting operators are defined here, after the class.
inline constexpr GitCommand::Diff::operator GitCommand() const { return GitCommand(Tag::Diff); }
inline constexpr GitCommand::Log::operator GitCommand() const { return GitCommand(Tag::Log); }
inline constexpr GitCommand::Status::operator GitCommand() const { return GitCommand(Tag::Status); }
inline constexpr GitCommand::Show::operator GitCommand() const { return GitCommand(Tag::Show); }
inline constexpr GitCommand::Add::operator GitCommand() const { return GitCommand(Tag::Add); }
inline constexpr GitCommand::Commit::operator GitCommand() const { return GitCommand(Tag::Commit); }
inline constexpr GitCommand::Checkout::operator GitCommand() const {
  return GitCommand(Tag::Checkout);
}
inline constexpr GitCommand::Push::operator GitCommand() const { return GitCommand(Tag::Push); }
inline constexpr GitCommand::Pull::operator GitCommand() const { return GitCommand(Tag::Pull); }
inline constexpr GitCommand::Branch::operator GitCommand() const { return GitCommand(Tag::Branch); }
inline constexpr GitCommand::Fetch::operator GitCommand() const { return GitCommand(Tag::Fetch); }
inline GitCommand::Stash::operator GitCommand() const {
  GitCommand cmd(Tag::Stash);
  cmd.subcommand_ = subcommand;
  return cmd;
}
inline constexpr GitCommand::Worktree::operator GitCommand() const {
  return GitCommand(Tag::Worktree);
}
inline constexpr GitCommand::LsTree::operator GitCommand() const { return GitCommand(Tag::LsTree); }

/// The filtered entry point: `git <subcommand>` with RTK's shape.
rtk::Result<int32_t> run(GitCommand cmd, const std::vector<std::string>& args,
                         std::optional<size_t> max_lines, uint8_t verbose,
                         const std::vector<std::string>& global_args);

/// Runs an unsupported git subcommand by passing it through directly.
rtk::Result<int32_t> run_passthrough(const std::vector<std::string>& args,
                                     const std::vector<std::string>& global_args, uint8_t verbose);

// ── pub(crate) items ─────────────────────────────────────────────────────────

/// Compacted unified diff: file headers with per-file `+n -m` counts, and the change lines of
/// each hunk up to its declared length. `pub(crate)` in Rust: `stash show` compacts its patch
/// with it too.
std::string compact_diff(std::string_view diff, size_t max_lines);

/// Compacted `git log` output for RTK's injected `---END---` format. `pub(crate)` in Rust.
std::string filter_log_output(std::string_view output, size_t limit, bool user_set_limit);

/// `<branch>` header plus the porcelain body. `pub(crate)` in Rust.
std::string format_status_output(std::string_view porcelain);

/// [`format_status_output`] with the explicit `HEAD detached at/from <ref>` line to show.
std::string format_status_output_detached(std::string_view porcelain,
                                          std::string_view detached_ref);


// ── flags, shared by several grammars ────────────────────────────────────────
//
// Every `const NAME: Flag` of the Rust file, in its order. A `constexpr` array per
// `const X: &[Flag]`, named, because a `std::span` over a braced list would outlive it.
namespace detail {

/// `--flag=v` or `--flag v`, the spec of most rows below.
inline constexpr ValueSpec VALUE = ValueSpec::value();

/// The `git status` flags RTK's compact form reproduces.
inline constexpr Flag SHORT_FORMAT = Flag::pair("s", "short");
inline constexpr Flag SHOW_BRANCH = Flag::pair("b", "branch");

/// `-n`/`--max-count`. `-n` takes a separate value only when solo.
inline constexpr Flag MAX_COUNT = Flag::pair("n", "max-count").takes(ValueSpec::solo_only());
inline constexpr Flag DIFF_FILTER = Flag::long_("diff-filter").takes(VALUE);
inline constexpr Flag DIFF_MERGES = Flag::long_("diff-merges").takes(VALUE);
inline constexpr Flag FIND_OBJECT = Flag::long_("find-object").takes(VALUE);
inline constexpr Flag LINE_PREFIX = Flag::long_("line-prefix").takes(VALUE);
inline constexpr Flag OUTPUT = Flag::long_("output").takes(VALUE);
inline constexpr Flag SKIP = Flag::long_("skip").takes(VALUE);
inline constexpr Flag WORD_DIFF_REGEX = Flag::long_("word-diff-regex").takes(VALUE);
inline constexpr Flag OUTPUT_INDICATOR_NEW = Flag::long_("output-indicator-new").takes(VALUE);
inline constexpr Flag OUTPUT_INDICATOR_OLD = Flag::long_("output-indicator-old").takes(VALUE);
inline constexpr Flag OUTPUT_INDICATOR_CONTEXT =
    Flag::long_("output-indicator-context").takes(VALUE);
inline constexpr Flag STAT_WIDTH = Flag::long_("stat-width").takes(VALUE);
inline constexpr Flag STAT_NAME_WIDTH = Flag::long_("stat-name-width").takes(VALUE);
inline constexpr Flag STAT_GRAPH_WIDTH = Flag::long_("stat-graph-width").takes(VALUE);
inline constexpr Flag STAT_COUNT = Flag::long_("stat-count").takes(VALUE);

inline constexpr Flag UNIFIED = Flag::pair("U", "unified").takes(ValueSpec::attached_only());
inline constexpr Flag DIRSTAT = Flag::pair("X", "dirstat").takes(ValueSpec::attached_only());
inline constexpr Flag LINE_LOG = Flag::short_("L").takes(VALUE);
inline constexpr Flag PICKAXE_G = Flag::short_("G").takes(VALUE);
inline constexpr Flag PICKAXE_S = Flag::short_("S").takes(VALUE);

inline constexpr Flag GRAPH = Flag::long_("graph");
inline constexpr Flag REVERSE = Flag::long_("reverse");
inline constexpr Flag BOUNDARY = Flag::long_("boundary");
inline constexpr Flag LOG_SIZE = Flag::long_("log-size");
inline constexpr Flag SHOW_SIGNATURE = Flag::long_("show-signature");
inline constexpr Flag SHOW_LINEAR_BREAK =
    Flag::long_("show-linear-break").takes(ValueSpec::attached_only());
inline constexpr Flag NOTES = Flag::long_("notes").takes(ValueSpec::attached_only());
inline constexpr Flag SHOW_NOTES = Flag::long_("show-notes").takes(ValueSpec::attached_only());
inline constexpr Flag STANDARD_NOTES = Flag::long_("standard-notes");
inline constexpr Flag SHOW_NOTES_BY_DEFAULT = Flag::long_("show-notes-by-default");

inline constexpr Flag PATCH = Flag::pair("p", "patch");
inline constexpr Flag PATCH_U = Flag::short_("u");
inline constexpr Flag NO_PATCH = Flag::pair("s", "no-patch");
inline constexpr Flag PATCH_WITH_RAW = Flag::long_("patch-with-raw");
inline constexpr Flag PATCH_WITH_STAT = Flag::long_("patch-with-stat");
inline constexpr Flag FUNCTION_CONTEXT = Flag::pair("W", "function-context");
inline constexpr Flag COMBINED = Flag::short_("c");
inline constexpr Flag DENSE_COMBINED = Flag::long_("cc");
inline constexpr Flag REMERGE_DIFF = Flag::long_("remerge-diff");
inline constexpr Flag BINARY = Flag::long_("binary");
inline constexpr Flag CHECK = Flag::long_("check");
inline constexpr Flag COMPACT_SUMMARY = Flag::long_("compact-summary");
inline constexpr Flag EXIT_CODE = Flag::long_("exit-code");
inline constexpr Flag NAME_ONLY = Flag::long_("name-only");
inline constexpr Flag NAME_STATUS = Flag::long_("name-status");
inline constexpr Flag NUMSTAT = Flag::long_("numstat");
inline constexpr Flag DIFF_QUIET = Flag::long_("quiet");
inline constexpr Flag LOG_QUIET = Flag::pair("q", "quiet");
inline constexpr Flag RAW = Flag::long_("raw");
inline constexpr Flag SHORTSTAT = Flag::long_("shortstat");
inline constexpr Flag STAT = Flag::long_("stat").takes(ValueSpec::attached_only());
inline constexpr Flag SUMMARY = Flag::long_("summary");
inline constexpr Flag DIRSTAT_BY_FILE =
    Flag::long_("dirstat-by-file").takes(ValueSpec::attached_only());
inline constexpr Flag CUMULATIVE = Flag::long_("cumulative");
inline constexpr Flag DD = Flag::long_("dd");
inline constexpr Flag NUL_TERMINATED = Flag::short_("z");
inline constexpr Flag ONELINE = Flag::long_("oneline");
inline constexpr Flag FORMAT = Flag::long_("format").takes(ValueSpec::attached_only());
inline constexpr Flag PRETTY = Flag::long_("pretty").takes(ValueSpec::attached_only());
inline constexpr Flag WORD_DIFF = Flag::long_("word-diff").takes(ValueSpec::attached_only());
inline constexpr Flag COLOR_WORDS = Flag::long_("color-words").takes(ValueSpec::attached_only());
inline constexpr Flag MERGES = Flag::long_("merges");
inline constexpr Flag NO_MERGES = Flag::long_("no-merges");
inline constexpr Flag MIN_PARENTS = Flag::long_("min-parents").takes(ValueSpec::attached_only());
inline constexpr Flag PICKAXE_ALL = Flag::long_("pickaxe-all");
inline constexpr Flag PICKAXE_REGEX = Flag::long_("pickaxe-regex");
inline constexpr Flag TEXTCONV = Flag::long_("textconv");
inline constexpr Flag FILTERS = Flag::long_("filters");
inline constexpr Flag EXT_DIFF = Flag::long_("ext-diff");

inline constexpr Flag GLOBAL_CONFIG = Flag::short_("c").takes(VALUE);
inline constexpr Flag GLOBAL_CONFIG_ENV = Flag::long_("config-env").takes(VALUE);
inline constexpr Flag SET_UPSTREAM_TO = Flag::pair("u", "set-upstream-to").takes(VALUE);
inline constexpr Flag BRANCH_FORMAT = Flag::long_("format").takes(VALUE);
inline constexpr Flag SHOW_CURRENT = Flag::long_("show-current");
inline constexpr Flag DRY_RUN = Flag::pair("n", "dry-run");
inline constexpr Flag VERBOSE = Flag::pair("v", "verbose");
inline constexpr Flag ORPHAN = Flag::long_("orphan").takes(VALUE);
inline constexpr Flag NEW_BRANCH = Flag::short_("b").takes(VALUE);
inline constexpr Flag RESET_BRANCH = Flag::short_("B").takes(VALUE);

// The revision-walk rows git has no short spelling for, named so a row can hold them.
inline constexpr Flag AFTER_FLAG = Flag::long_("after").takes(VALUE);
inline constexpr Flag ANCHORED_FLAG = Flag::long_("anchored").takes(VALUE);
inline constexpr Flag AUTHOR_FLAG = Flag::long_("author").takes(VALUE);
inline constexpr Flag BEFORE_FLAG = Flag::long_("before").takes(VALUE);
inline constexpr Flag COLOR_MOVED_WS_FLAG = Flag::long_("color-moved-ws").takes(VALUE);
inline constexpr Flag COMMITTER_FLAG = Flag::long_("committer").takes(VALUE);
inline constexpr Flag DATE_FLAG = Flag::long_("date").takes(VALUE);
inline constexpr Flag DECORATE_REFS_FLAG = Flag::long_("decorate-refs").takes(VALUE);
inline constexpr Flag DECORATE_REFS_EXCLUDE_FLAG =
    Flag::long_("decorate-refs-exclude").takes(VALUE);
inline constexpr Flag DIFF_ALGORITHM_FLAG = Flag::long_("diff-algorithm").takes(VALUE);
inline constexpr Flag DST_PREFIX_FLAG = Flag::long_("dst-prefix").takes(VALUE);
inline constexpr Flag ENCODING_FLAG = Flag::long_("encoding").takes(VALUE);
inline constexpr Flag EXCLUDE_FLAG = Flag::long_("exclude").takes(VALUE);
inline constexpr Flag GLOB_FLAG = Flag::long_("glob").takes(VALUE);
inline constexpr Flag GREP_FLAG = Flag::long_("grep").takes(VALUE);
inline constexpr Flag GREP_REFLOG_FLAG = Flag::long_("grep-reflog").takes(VALUE);
inline constexpr Flag INTER_HUNK_CONTEXT_FLAG = Flag::long_("inter-hunk-context").takes(VALUE);
inline constexpr Flag MAX_AGE_FLAG = Flag::long_("max-age").takes(VALUE);
inline constexpr Flag MAX_DEPTH_FLAG = Flag::long_("max-depth").takes(VALUE);
inline constexpr Flag MIN_AGE_FLAG = Flag::long_("min-age").takes(VALUE);
inline constexpr Flag ROTATE_TO_FLAG = Flag::long_("rotate-to").takes(VALUE);
inline constexpr Flag SINCE_FLAG = Flag::long_("since").takes(VALUE);
inline constexpr Flag SINCE_AS_FILTER_FLAG = Flag::long_("since-as-filter").takes(VALUE);
inline constexpr Flag SKIP_TO_FLAG = Flag::long_("skip-to").takes(VALUE);
inline constexpr Flag SRC_PREFIX_FLAG = Flag::long_("src-prefix").takes(VALUE);
inline constexpr Flag UNTIL_FLAG = Flag::long_("until").takes(VALUE);
inline constexpr Flag WS_ERROR_HIGHLIGHT_FLAG = Flag::long_("ws-error-highlight").takes(VALUE);

inline constexpr Flag BREAK_REWRITES_FLAG =
    Flag::pair("B", "break-rewrites").takes(ValueSpec::attached_only());
inline constexpr Flag FIND_COPIES_FLAG =
    Flag::pair("C", "find-copies").takes(ValueSpec::attached_only());
inline constexpr Flag FIND_RENAMES_FLAG =
    Flag::pair("M", "find-renames").takes(ValueSpec::attached_only());
inline constexpr Flag IGNORE_MATCHING_LINES_FLAG =
    Flag::pair("I", "ignore-matching-lines").takes(VALUE);
inline constexpr Flag RENAME_LIMIT_FLAG = Flag::short_("l").takes(VALUE);
inline constexpr Flag ORDER_FILE_FLAG = Flag::short_("O").takes(VALUE);

inline constexpr Flag ATTR_SOURCE_FLAG = Flag::long_("attr-source").takes(VALUE);
inline constexpr Flag GIT_DIR_FLAG = Flag::long_("git-dir").takes(VALUE);
inline constexpr Flag NAMESPACE_FLAG = Flag::long_("namespace").takes(VALUE);
inline constexpr Flag SUPER_PREFIX_FLAG = Flag::long_("super-prefix").takes(VALUE);
inline constexpr Flag WORK_TREE_FLAG = Flag::long_("work-tree").takes(VALUE);
inline constexpr Flag CHDIR_FLAG = Flag::short_("C").takes(VALUE);

inline constexpr Flag COPY_BRANCH_FLAG = Flag::pair("c", "copy");
inline constexpr Flag DEL_BRANCH_FLAG = Flag::short_("D");
inline constexpr Flag DELETE_BRANCH_FLAG = Flag::pair("d", "delete");
inline constexpr Flag EDIT_DESCRIPTION_FLAG = Flag::long_("edit-description");
inline constexpr Flag MOVE_BRANCH_FLAG = Flag::pair("m", "move");
inline constexpr Flag MOVE_BRANCH_UPPER_FLAG = Flag::short_("M");
inline constexpr Flag COPY_BRANCH_UPPER_FLAG = Flag::short_("C");
inline constexpr Flag UNSET_UPSTREAM_FLAG = Flag::long_("unset-upstream");

inline constexpr Flag ALL_BRANCHES_FLAG = Flag::pair("a", "all");
inline constexpr Flag CONTAINS_FLAG = Flag::long_("contains").takes(VALUE);
inline constexpr Flag LIST_BRANCHES_FLAG = Flag::pair("l", "list");
inline constexpr Flag MERGED_FLAG = Flag::long_("merged").takes(VALUE);
inline constexpr Flag NO_CONTAINS_FLAG = Flag::long_("no-contains").takes(VALUE);
inline constexpr Flag NO_MERGED_FLAG = Flag::long_("no-merged").takes(VALUE);
inline constexpr Flag POINTS_AT_FLAG = Flag::long_("points-at").takes(VALUE);
inline constexpr Flag REMOTES_FLAG = Flag::pair("r", "remotes");
inline constexpr Flag SORT_FLAG = Flag::long_("sort").takes(VALUE);

inline constexpr Flag CONFLICT_STYLE_FLAG = Flag::long_("conflict").takes(VALUE);
inline constexpr Flag PATHSPEC_FROM_FILE_FLAG = Flag::long_("pathspec-from-file").takes(VALUE);
inline constexpr Flag INCLUDE_UNTRACKED_FLAG = Flag::pair("u", "include-untracked");
inline constexpr Flag NO_INCLUDE_UNTRACKED_FLAG = Flag::long_("no-include-untracked");
inline constexpr Flag ONLY_UNTRACKED_FLAG = Flag::long_("only-untracked");
inline constexpr Flag ABBREV_FLAG = Flag::long_("abbrev").takes(ValueSpec::attached_only());
inline constexpr Flag DIRECTORY_ONLY_FLAG = Flag::short_("d");
inline constexpr Flag FULL_NAME_FLAG = Flag::long_("full-name");
inline constexpr Flag FULL_TREE_FLAG = Flag::long_("full-tree");
inline constexpr Flag RECURSE_FLAG = Flag::short_("r");
inline constexpr Flag SHOW_TREES_FLAG = Flag::short_("t");

// ── the flag lists ───────────────────────────────────────────────────────────
//
// Each `const X: &[Flag]` of the Rust file, in its order. A row is a `Flag[]` array; a grammar's
// table list is a `FlagTable[]`, the shape `gh_cmd.hpp` uses.

inline constexpr Flag STATUS_FLAGS[] = {SHOW_BRANCH, SHORT_FORMAT};
inline constexpr Flag CONTENT_TRANSFORMS[] = {EXT_DIFF, FILTERS, TEXTCONV};
inline constexpr Flag PATCH_REQUESTS[] = {
    FUNCTION_CONTEXT, PATCH, PATCH_WITH_RAW, PATCH_WITH_STAT, PATCH_U, UNIFIED,
};
inline constexpr Flag SHOW_RAW_SHAPES[] = {
    CHECK, EXIT_CODE, OUTPUT_INDICATOR_CONTEXT, OUTPUT_INDICATOR_NEW, OUTPUT_INDICATOR_OLD,
    NUL_TERMINATED,
};
inline constexpr Flag LOG_RAW_SHAPES[] = {
    BINARY, COMBINED, DENSE_COMBINED, REMERGE_DIFF, COMPACT_SUMMARY, CUMULATIVE, DD, DIRSTAT,
    DIRSTAT_BY_FILE, LINE_LOG, LINE_PREFIX, NAME_ONLY, NAME_STATUS, NUMSTAT, PATCH,
    PATCH_WITH_RAW, PATCH_WITH_STAT, RAW, SHORTSTAT, STAT, STAT_COUNT, STAT_GRAPH_WIDTH,
    STAT_NAME_WIDTH, STAT_WIDTH, SUMMARY, PATCH_U, UNIFIED,
};

inline constexpr Flag REV_WALK_LONG_FLAGS[] = {
    AFTER_FLAG, ANCHORED_FLAG, AUTHOR_FLAG, BEFORE_FLAG, COLOR_MOVED_WS_FLAG, COMMITTER_FLAG,
    DATE_FLAG, DECORATE_REFS_FLAG, DECORATE_REFS_EXCLUDE_FLAG, DIFF_ALGORITHM_FLAG, DIFF_FILTER,
    DIFF_MERGES, DST_PREFIX_FLAG, ENCODING_FLAG, EXCLUDE_FLAG, FIND_OBJECT, GLOB_FLAG, GREP_FLAG,
    GREP_REFLOG_FLAG, INTER_HUNK_CONTEXT_FLAG, LINE_PREFIX, MAX_AGE_FLAG, MAX_COUNT,
    MAX_DEPTH_FLAG, MIN_AGE_FLAG, OUTPUT, OUTPUT_INDICATOR_CONTEXT, OUTPUT_INDICATOR_NEW,
    OUTPUT_INDICATOR_OLD, ROTATE_TO_FLAG, SINCE_FLAG, SINCE_AS_FILTER_FLAG, SKIP, SKIP_TO_FLAG,
    SRC_PREFIX_FLAG, STAT_COUNT, STAT_GRAPH_WIDTH, STAT_NAME_WIDTH, STAT_WIDTH, UNTIL_FLAG,
    WORD_DIFF_REGEX, WS_ERROR_HIGHLIGHT_FLAG,
};
inline constexpr Flag REV_WALK_SHORT_FLAGS[] = {
    BREAK_REWRITES_FLAG, DIRSTAT, FIND_COPIES_FLAG, FIND_RENAMES_FLAG, PICKAXE_G,
    IGNORE_MATCHING_LINES_FLAG, LINE_LOG, RENAME_LIMIT_FLAG, ORDER_FILE_FLAG, PICKAXE_S, UNIFIED,
};
inline constexpr Flag REV_WALK_OUTPUT_FLAGS[] = {
    BINARY, BOUNDARY, COMBINED, DENSE_COMBINED, CHECK, COLOR_WORDS, COMPACT_SUMMARY, CUMULATIVE,
    DD, DIRSTAT_BY_FILE, EXIT_CODE, EXT_DIFF, FILTERS, FORMAT, FUNCTION_CONTEXT, GRAPH, LOG_SIZE,
    MERGES, MIN_PARENTS, NAME_ONLY, NAME_STATUS, NO_MERGES, NO_PATCH, NOTES, NUMSTAT, ONELINE,
    PATCH, PATCH_WITH_RAW, PATCH_WITH_STAT, PICKAXE_ALL, PICKAXE_REGEX, PRETTY, RAW, REMERGE_DIFF,
    REVERSE, SHORTSTAT, SHOW_LINEAR_BREAK, SHOW_NOTES, SHOW_NOTES_BY_DEFAULT, SHOW_SIGNATURE,
    STANDARD_NOTES, STAT, SUMMARY, TEXTCONV, WORD_DIFF, NUL_TERMINATED,
};
inline constexpr Flag LOG_PROPER_FLAGS[] = {LOG_QUIET, PATCH_U};
inline constexpr FlagTable LOG_GRAMMAR_TABLES[] = {
    REV_WALK_LONG_FLAGS, REV_WALK_OUTPUT_FLAGS, REV_WALK_SHORT_FLAGS, LOG_PROPER_FLAGS};
inline constexpr Grammar LOG_GRAMMAR = Grammar::new_(Dialect::Posix, LOG_GRAMMAR_TABLES);

inline constexpr Flag DIFF_PROPER_FLAGS[] = {DIFF_QUIET, PATCH_U};
inline constexpr FlagTable DIFF_GRAMMAR_TABLES[] = {
    REV_WALK_LONG_FLAGS, REV_WALK_OUTPUT_FLAGS, REV_WALK_SHORT_FLAGS, DIFF_PROPER_FLAGS};
inline constexpr Grammar DIFF_GRAMMAR = Grammar::new_(Dialect::Posix, DIFF_GRAMMAR_TABLES);

inline constexpr FlagTable STATUS_TABLES[] = {STATUS_FLAGS};
inline constexpr Grammar STATUS_GRAMMAR = Grammar::new_(Dialect::Posix, STATUS_TABLES);

inline constexpr Flag GLOBAL_FLAGS[] = {
    ATTR_SOURCE_FLAG, CHDIR_FLAG, GLOBAL_CONFIG, GLOBAL_CONFIG_ENV, GIT_DIR_FLAG, NAMESPACE_FLAG,
    SUPER_PREFIX_FLAG, WORK_TREE_FLAG,
};
inline constexpr FlagTable GLOBAL_GRAMMAR_TABLES[] = {GLOBAL_FLAGS};
inline constexpr Grammar GLOBAL_GRAMMAR = Grammar::new_(Dialect::Posix, GLOBAL_GRAMMAR_TABLES);

inline constexpr Flag BRANCH_ACTIONS[] = {
    COPY_BRANCH_UPPER_FLAG, COPY_BRANCH_FLAG, DEL_BRANCH_FLAG, DELETE_BRANCH_FLAG,
    EDIT_DESCRIPTION_FLAG, MOVE_BRANCH_UPPER_FLAG, MOVE_BRANCH_FLAG, SET_UPSTREAM_TO,
    UNSET_UPSTREAM_FLAG,
};
inline constexpr Flag BRANCH_LIST_MODES[] = {
    ALL_BRANCHES_FLAG, CONTAINS_FLAG, BRANCH_FORMAT, LIST_BRANCHES_FLAG, MERGED_FLAG,
    NO_CONTAINS_FLAG, NO_MERGED_FLAG, POINTS_AT_FLAG, REMOTES_FLAG, SORT_FLAG,
};
inline constexpr Flag BRANCH_SHOW_FLAGS[] = {SHOW_CURRENT};
inline constexpr FlagTable BRANCH_GRAMMAR_TABLES[] = {BRANCH_ACTIONS, BRANCH_LIST_MODES,
                                                      BRANCH_SHOW_FLAGS};
inline constexpr Grammar BRANCH_GRAMMAR = Grammar::new_(Dialect::Posix, BRANCH_GRAMMAR_TABLES);

inline constexpr Flag WORKTREE_FLAGS[] = {DRY_RUN, VERBOSE};
inline constexpr FlagTable WORKTREE_GRAMMAR_TABLES[] = {WORKTREE_FLAGS};
inline constexpr Grammar WORKTREE_GRAMMAR =
    Grammar::new_(Dialect::Posix, WORKTREE_GRAMMAR_TABLES);

inline constexpr Flag CHECKOUT_FLAGS[] = {
    RESET_BRANCH, NEW_BRANCH, CONFLICT_STYLE_FLAG, ORPHAN, PATHSPEC_FROM_FILE_FLAG,
};
inline constexpr FlagTable CHECKOUT_GRAMMAR_TABLES[] = {CHECKOUT_FLAGS};
inline constexpr Grammar CHECKOUT_GRAMMAR =
    Grammar::new_(Dialect::Posix, CHECKOUT_GRAMMAR_TABLES);

inline constexpr Flag STASH_UNTRACKED[] = {
    INCLUDE_UNTRACKED_FLAG, NO_INCLUDE_UNTRACKED_FLAG, ONLY_UNTRACKED_FLAG,
};
inline constexpr Flag STASH_SHOW_PROPER_FLAGS[] = {DIFF_QUIET};
inline constexpr FlagTable STASH_SHOW_GRAMMAR_TABLES[] = {
    REV_WALK_LONG_FLAGS, REV_WALK_OUTPUT_FLAGS, REV_WALK_SHORT_FLAGS, STASH_UNTRACKED,
    STASH_SHOW_PROPER_FLAGS};
inline constexpr Grammar STASH_SHOW_GRAMMAR =
    Grammar::new_(Dialect::Posix, STASH_SHOW_GRAMMAR_TABLES);

inline constexpr Flag LS_TREE_PATH_LIST_FLAGS[] = {
    ABBREV_FLAG, DIRECTORY_ONLY_FLAG, FULL_NAME_FLAG, FULL_TREE_FLAG, NAME_ONLY, NAME_STATUS,
    RECURSE_FLAG, SHOW_TREES_FLAG,
};
inline constexpr FlagTable LS_TREE_GRAMMAR_TABLES[] = {LS_TREE_PATH_LIST_FLAGS};
inline constexpr Grammar LS_TREE_GRAMMAR = Grammar::new_(Dialect::Posix, LS_TREE_GRAMMAR_TABLES);


}  // namespace detail

/// True when `git ls-tree` with `args` prints a plain path list: `--name-only` (or its alias
/// `--name-status`) with nothing but `-r`, `-t`, `-d`, `--full-name`, `--full-tree`,
/// `--abbrev` and positionals beside it. Everything else -- the default
/// `<mode> <type> <object>\t<path>` lines, `-l`, `-z`, `--format`, `--object-only`, or a
/// flag rtk does not know, including git's abbreviations of the ones it does -- is not one
/// path per line, so it passes through byte-identical.
///
/// Rust: `pub(crate) fn ls_tree_folds<T: AsRef<str>>(args: &[T]) -> bool`. A template, so its
/// body is here, after the grammar it reads.
template <typename T>
bool ls_tree_folds(std::span<const T> args) {
  const std::vector<Token> tokens =
      rtk::core::arg_tokenizer::tokenize_grammar(args, detail::LS_TREE_GRAMMAR);
  bool name_only = false;
  for (const Token& token : tokens) {
    const Flag* flag = token.flag();
    if (flag != nullptr && (flag->same_declaration(detail::NAME_ONLY) ||
                            flag->same_declaration(detail::NAME_STATUS))) {
      name_only = true;
    }
  }
  for (const Token& token : tokens) {
    switch (token.kind) {
      case TokenKind::Positional:
      case TokenKind::DashDash:
        break;
      case TokenKind::Short:
      case TokenKind::Long:
        if (!token.is_one_of(detail::LS_TREE_PATH_LIST_FLAGS)) return false;
        break;
    }
  }
  return name_only;
}

/// `ls_tree_folds(&args[..])` for a vector, as every call site holds one.
template <typename T>
bool ls_tree_folds(const std::vector<T>& args) {
  return ls_tree_folds(std::span<const T>(args));
}

// ── test-visible items ───────────────────────────────────────────────────────
//
// Private in Rust, reached by this file's own test module through `use super::*`. Declared here
// so `cpp/test/cmds/git/git_cmd_test.cpp` and `git_cmd_2_test.cpp` can call them.

namespace detail {

/// Which `git show` handler an invocation routes to.
enum class ShowRoute {
  /// A blob dump (`<rev>:<path>`, a bare blob id, a peel to a blob) -> byte-safe decode/window.
  Blob,
  /// `--stat`/`--numstat`/`--shortstat`/`--pretty`/`--format` with NO blob target.
  StatOrFormat,
  /// An ordinary commit -> compacted commit-diff.
  CommitDiff,
};

/// Outcome of a `git commit`: a non-success status propagates the exit code rather than being
/// reported as "ok" (#2494).
///
/// Rust's `enum CommitOutcome { Ok(String), Failed(i32) }` has data, so it is a `std::variant` of
/// structs named after the variants — spelled through `CommitOutcomeVariants`, because the alias
/// itself has to stay the variant for the tests' `.index()`/`std::get<0>` to reach it.
/// `CommitOutcome::Ok(s)` is `CommitOutcomeVariants::Ok{s}`.
struct CommitOutcomeVariants {
  struct Ok {
    std::string value;
  };
  struct Failed {
    int32_t code = 0;
  };
};
using CommitOutcome = std::variant<CommitOutcomeVariants::Ok, CommitOutcomeVariants::Failed>;

/// Byte budget after which a blob preview is truncated. A newtype rather than a bare `size_t` so
/// a call site can't silently pass some other length in its place.
struct Budget {
  size_t value = 0;
};

/// Line budget a hunk header declares, and how wide its body prefix is.
struct HunkHeader {
  /// Lines the hunk spans in each parent, in marker-column order. One entry for a unified `@@`,
  /// one per parent for a combined `@@@`.
  std::vector<size_t> parents;
  /// Lines the hunk spans in the result file. Rust's field `new`, which is a keyword here.
  size_t new_ = 0;
  /// Marker columns: 1 for `@@`, and one per parent for a combined `@@@`.
  size_t prefix_width = 0;

  /// Whether every declared line has been accounted for, which is where the hunk body ends.
  bool exhausted() const;

  /// Charge a body line against the budgets it occupies.
  void consume(std::span<const uint8_t> markers);
};

/// An over-fetched run split at its limit: the part RTK shows, and whether a commit lay past it.
struct LogWindow {
  /// The run up to the first commit past the limit, or all of it when nothing lay past, without
  /// the openings of its commits.
  std::string shown;
  /// A commit past the limit existed, which is the whole answer to whether the cap cut.
  bool past = false;
};

/// A commit's opening within a record of git's output.
struct Opening {
  /// Where the opening starts in the record.
  size_t at = 0;
  /// How many bytes it takes up.
  size_t len = 0;
};

/// `git status --porcelain -b` omits the state header, so an in-progress rebase can look like a
/// clean status; `extract_state_header` reads the plain output instead.
enum class GitStatusState {
  Rebase,
  MergeConflicts,
  MergeReadyToCommit,
  CherryPick,
  Revert,
  Bisect,
  Am,
  SparseCheckout,
};

/// What the limit the filtered path injected took away.
///
/// Rust's `enum LogCut { Commits, Lines }` carries no data, so it is a `std::variant` of two empty
/// structs — the shape `std::get_if` reads at the call site, as Rust's `match` does.
class LogCut {
 public:
  struct Commits {
    bool operator==(const Commits&) const = default;
  };
  struct Lines {
    bool operator==(const Lines&) const = default;
  };

  using Value = std::variant<Commits, Lines>;

  LogCut(Commits v) : value(v) {}  // NOLINT: LogCut::Commits{}
  LogCut(Lines v) : value(v) {}    // NOLINT: LogCut::Lines{}

  Value value;

  bool operator==(const LogCut& other) const { return value == other.value; }
};

/// A `git log`/`show`/`diff` argument list, read under one grammar.
///
/// Rust's `read::LogTokens`/`read::DiffTokens` are newtypes over `Vec<Token>`; C++ keeps only the
/// collection. `Token` carries the grammar it was read with, so a predicate asking for a flag of
/// the other grammar still panics in a debug build.
using TokenList = std::vector<Token>;

// ── constants ────────────────────────────────────────────────────────────────

/// Byte budget for a blob preview before truncation kicks in (~2k tokens).
inline constexpr Budget MAX_BLOB_BYTES{8192};
inline constexpr size_t SHA256_NAME_LEN = 64;
/// Closes every commit in the format RTK asks for when the user named none.
inline constexpr std::string_view LOG_ENTRY_MARKER = "---END---";
inline constexpr char32_t LOG_ENTRY_START = U'\u0001';
/// What `%m` prints for a commit of a walk without `--boundary`.
inline constexpr char32_t OPENING_MARKS[4] = {U'<', U'>', U'=', U'^'};
inline constexpr std::string_view DEFAULT_LOG_LIMIT_ARG = "-10";
/// The width a log line is cut to when RTK set the limit.
inline constexpr size_t LOG_LINE_WIDTH = 80;
/// Git push progress prefixes (stderr) — dropped from the stream.
inline constexpr std::string_view GIT_PUSH_NOISE_PREFIXES[] = {
    "Enumerating objects:",
    "Counting objects:",
    "Compressing objects:",
    "Writing objects:",
    "Delta compression using",
    "Total ",
};


// test-visible: private in Rust
/// What git would have seen: the caller's own globals, the subcommand clap matched, the stash
/// subcommand clap carved out of the trailing args, then the rest.
std::vector<std::string> help_passthrough_argv(const GitCommand& cmd,
                                              const std::vector<std::string>& args,
                                              const std::vector<std::string>& global_args);

// test-visible: private in Rust
/// Create a git Command with global options (e.g. -C, -c, --git-dir, --work-tree) prepended
/// before any subcommand arguments.
rtk::Command git_cmd(const std::vector<std::string>& global_args);

// test-visible: private in Rust
/// Create a git Command for internal parsing that must be locale-stable.
rtk::Command git_cmd_c_locale(const std::vector<std::string>& global_args);

// test-visible: private in Rust
bool uses_compact_status_path(const std::vector<std::string>& args);

// test-visible: private in Rust
rtk::Command build_status_command(const std::vector<std::string>& args,
                                  const std::vector<std::string>& global_args);

// test-visible: private in Rust
/// Splits a restored `stash` region back into subcommand and remainder.
std::pair<std::optional<std::string>, std::vector<std::string>> split_stash_region(
    const std::vector<std::string>& region);

// test-visible: private in Rust
/// Whether `git diff`'s arguments ask for no body at all.
bool suppresses_diff_body(const TokenList& tokens);

// test-visible: private in Rust
/// Whether `git show`'s body ends up suppressed once git's own arbitration is applied.
bool body_is_suppressed(const TokenList& tokens);

// test-visible: private in Rust
bool requests_patch_output(const Token& token);

// test-visible: private in Rust
std::vector<std::string> args_without_oneline(const std::vector<std::string>& args,
                                              const TokenList& tokens);

// test-visible: private in Rust
std::vector<std::string> args_without_patch_shape(const std::vector<std::string>& args,
                                                  const TokenList& tokens);

// test-visible: private in Rust
bool show_wants_format(const TokenList& tokens);

// test-visible: private in Rust
bool emits_word_diff(const TokenList& tokens);

// test-visible: private in Rust
bool is_blob_show_arg(std::string_view arg);

// test-visible: private in Rust
/// The positional (non-option) arguments of a `git show` — its objects.
std::vector<const std::string*> show_positionals(const std::vector<std::string>& args,
                                                 const TokenList& tokens);

// test-visible: private in Rust
/// The `git show` positionals that could name a blob object.
std::vector<const std::string*> blob_candidates(const std::vector<std::string>& args,
                                                const TokenList& tokens);

// test-visible: private in Rust
bool has_content_transform_flag(const TokenList& tokens);

// test-visible: private in Rust
ShowRoute show_route(const std::vector<std::string>& args, const TokenList& tokens);

// test-visible: private in Rust
/// Decide how to window a `git show <rev>:<path>` blob.
std::optional<std::tuple<std::string_view, size_t, size_t>> blob_truncation(std::string_view raw,
                                                                           Budget budget);

// test-visible: private in Rust
std::string compact_blob_show(std::string_view raw, std::string_view blob_arg,
                              const std::vector<std::string>& global_args);

// test-visible: private in Rust
std::string diff_header_path(std::string_view line);

// test-visible: private in Rust
std::optional<HunkHeader> parse_hunk_header(std::string_view line);

// test-visible: private in Rust
std::optional<std::string> hunk_truncation_note(size_t deletions, size_t additions);

// test-visible: private in Rust
bool refused_by_git(int32_t exit_code);

// test-visible: private in Rust
std::vector<std::string> raw_log_passthrough_args(const std::vector<std::string>& args,
                                                  bool capped);

// test-visible: private in Rust
bool raw_log_is_capped(const TokenList& tokens);

// test-visible: private in Rust
bool is_commit_name(std::string_view record);

// test-visible: private in Rust
bool selects_by_diff(const TokenList& tokens);

// test-visible: private in Rust
std::vector<std::string> log_probe_args(const std::vector<std::string>& args,
                                        const TokenList& tokens);

// test-visible: private in Rust
/// `env` reads a variable of the environment git will run in.
bool fetches_one_past_the_limit(const std::vector<std::string>& global_args,
                                const std::function<std::optional<std::string>(std::string_view)>& env,
                                const TokenList& tokens);

// test-visible: private in Rust
bool sets_signature_verdict(
    const std::vector<std::string>& global_args,
    const std::function<std::optional<std::string>(std::string_view)>& env);

// test-visible: private in Rust
bool log_wants_merges(const TokenList& tokens);

// test-visible: private in Rust
std::vector<std::string> filtered_probe_args(const std::vector<std::string>& args,
                                             bool wants_merges);

// test-visible: private in Rust
std::string without_openings(std::string_view window, bool graph);

// test-visible: private in Rust
LogWindow entries_window(std::string_view stdout_, size_t limit, bool graph);

// test-visible: private in Rust
bool prints_one_line_per_commit(const TokenList& tokens);

// test-visible: private in Rust
bool is_oneline_entry(std::string_view line);

// test-visible: private in Rust
std::optional<LogWindow> oneline_window(std::string_view stdout_, size_t limit);

// test-visible: private in Rust
bool newline_closes_each_commit(const TokenList& tokens);

// test-visible: private in Rust
std::optional<size_t> at_most_commits(std::string_view stdout_, const TokenList& tokens);

// test-visible: private in Rust
bool asks_for_usage(const TokenList& tokens);

// test-visible: private in Rust
bool log_wants_raw_shape(const Token& token, const TokenList& tokens);

// test-visible: private in Rust
bool diff_wants_raw_shape(const TokenList& tokens);

// test-visible: private in Rust
bool show_wants_raw_shape(const Token& token, const TokenList& tokens);

// test-visible: private in Rust
/// `#[cfg(test)]` in Rust, so it is a `#ifdef RTK_TEST` definition in the `.cpp`.
std::vector<std::string> real_flag_args(const std::vector<std::string>& args);

// test-visible: private in Rust
/// `#[cfg(test)]` convenience wrapper: the user's limit from `git log` args.
std::optional<size_t> parse_user_limit(const std::vector<std::string>& args);

// test-visible: private in Rust
/// `#[cfg(test)]` convenience wrapper: whether any argument asks for a raw log shape.
bool requests_raw_log_output(const std::vector<std::string>& args);

// test-visible: private in Rust
bool has_limit_flag(const TokenList& tokens);

// test-visible: private in Rust
std::vector<std::string> format_user_log_lines(std::string_view output, size_t width);

// test-visible: private in Rust
std::vector<std::string> shown_user_log_lines(const std::vector<std::string>& lines, size_t limit,
                                              bool user_set_limit);

// test-visible: private in Rust
std::optional<std::string> extract_state_header(std::string_view raw);

// test-visible: private in Rust
std::optional<std::string> extract_detached_head(std::string_view raw);

// test-visible: private in Rust
std::string filter_status_with_args(std::string_view output);

// test-visible: private in Rust
rtk::Result<int32_t> run_status(const std::vector<std::string>& args, uint8_t verbose,
                                const std::vector<std::string>& global_args);

// test-visible: private in Rust
rtk::Command build_commit_command(const std::vector<std::string>& args,
                                  const std::vector<std::string>& global_args);

// test-visible: private in Rust
std::string parse_commit_output(std::string_view line);

// test-visible: private in Rust
CommitOutcome classify_commit_outcome(bool success, std::string_view stdout_, int32_t exit_code);

// test-visible: private in Rust
std::optional<std::string_view> checkout_new_branch_arg(const TokenList& tokens);

// test-visible: private in Rust
std::optional<std::string_view> checkout_reset_branch_arg(const TokenList& tokens);

// test-visible: private in Rust
rtk::Command branch_list_cmd(const std::vector<std::string>& args,
                            const std::vector<std::string>& global_args);

// test-visible: private in Rust
std::string filter_branch_output(std::string_view output);

// test-visible: private in Rust
TokenList tokenize_stash_show_args(const std::vector<std::string>& args);

// test-visible: private in Rust
bool stash_show_wants_patch(const TokenList& tokens);

// test-visible: private in Rust
rtk::Result<int32_t> run_stash(std::optional<std::string_view> subcommand,
                               const std::vector<std::string>& args, uint8_t verbose,
                               const std::vector<std::string>& global_args);

// test-visible: private in Rust
std::string filter_stash_list(std::string_view output);

// test-visible: private in Rust
std::string compact_stash_stat(std::string_view raw);

// test-visible: private in Rust
std::string compress_stat_summary(std::string_view summary);

// test-visible: private in Rust
std::pair<std::vector<std::string>, std::string> parse_stash_stat(std::string_view stat);

// test-visible: private in Rust
bool worktree_asked_for_report(const TokenList& tokens);

// test-visible: private in Rust
rtk::Result<int32_t> run_worktree(const std::vector<std::string>& args, uint8_t verbose,
                                 const std::vector<std::string>& global_args);

// test-visible: private in Rust
std::string filter_worktree_list(std::string_view output);

// test-visible: private in Rust
std::optional<std::string> render_ls_tree(const std::vector<std::string>& args,
                                          std::string_view stdout_, bool success);

/// `git log`'s and `git show`'s arguments, read with [`LOG_GRAMMAR`]. Private in Rust, in `mod
/// read`, and reached by this file's own test module.
TokenList tokenize_log_args(const std::vector<std::string>& args);

/// `git diff`'s arguments, read with [`DIFF_GRAMMAR`].
TokenList tokenize_diff_args(const std::vector<std::string>& args);
// ── functions ────────────────────────────────────────────────────────────────

// test-visible: private in Rust
/// What git would have seen: the caller's own globals, the subcommand clap matched, the stash
/// subcommand clap carved out of the trailing args, then the rest.
std::vector<std::string> help_passthrough_argv(const GitCommand& cmd,
                                              const std::vector<std::string>& args,
                                              const std::vector<std::string>& global_args);

// test-visible: private in Rust
/// Create a git Command with global options (e.g. -C, -c, --git-dir, --work-tree) prepended
/// before any subcommand arguments.
rtk::Command git_cmd(const std::vector<std::string>& global_args);

// test-visible: private in Rust
/// Create a git Command for internal parsing that must be locale-stable.
rtk::Command git_cmd_c_locale(const std::vector<std::string>& global_args);

// test-visible: private in Rust
bool uses_compact_status_path(const std::vector<std::string>& args);

// test-visible: private in Rust
rtk::Command build_status_command(const std::vector<std::string>& args,
                                  const std::vector<std::string>& global_args);

// test-visible: private in Rust
/// Splits a restored `stash` region back into subcommand and remainder.
std::pair<std::optional<std::string>, std::vector<std::string>> split_stash_region(
    const std::vector<std::string>& region);

// test-visible: private in Rust
/// Whether `git diff`'s arguments ask for no body at all.

// test-visible: private in Rust
/// Whether `git show`'s body ends up suppressed once git's own arbitration is applied.

// test-visible: private in Rust
bool requests_patch_output(const Token& token);


// test-visible: private in Rust
std::vector<std::string> args_without_patch_shape(const std::vector<std::string>& args,
                                                  const TokenList& tokens);



// test-visible: private in Rust
bool is_blob_show_arg(std::string_view arg);

// test-visible: private in Rust
/// The positional (non-option) arguments of a `git show` — its objects.
std::vector<const std::string*> show_positionals(const std::vector<std::string>& args,
                                                 const TokenList& tokens);

// test-visible: private in Rust
/// The `git show` positionals that could name a blob object.
std::vector<const std::string*> blob_candidates(const std::vector<std::string>& args,
                                                const TokenList& tokens);


// test-visible: private in Rust
bool has_trailing_pathspec(const std::vector<std::string>& args);

// test-visible: private in Rust
ShowRoute show_route(const std::vector<std::string>& args, const TokenList& tokens);

// test-visible: private in Rust
ShowRoute commit_or_stat_route(const TokenList& tokens);

// test-visible: private in Rust
/// Decide how to window a `git show <rev>:<path>` blob.
std::optional<std::tuple<std::string_view, size_t, size_t>> blob_truncation(std::string_view raw,
                                                                           Budget budget);

// test-visible: private in Rust
std::string compact_blob_show(std::string_view raw, std::string_view blob_arg,
                              const std::vector<std::string>& global_args);


// test-visible: private in Rust
std::optional<HunkHeader> parse_hunk_header(std::string_view line);




// test-visible: private in Rust
std::vector<std::string> raw_log_passthrough_args(const std::vector<std::string>& args,
                                                  bool capped);

// test-visible: private in Rust
bool raw_log_is_capped(const TokenList& tokens);

// test-visible: private in Rust
bool is_commit_name(std::string_view record);


// test-visible: private in Rust
std::vector<std::string> log_probe_args(const std::vector<std::string>& args,
                                        const TokenList& tokens);







// test-visible: private in Rust
/// `env` reads a variable of the environment git will run in.
bool fetches_one_past_the_limit(const std::vector<std::string>& global_args,
                                const std::function<std::optional<std::string>(std::string_view)>& env,
                                const TokenList& tokens);

// test-visible: private in Rust
bool prints_ahead_of_a_commit(
    const std::vector<std::string>& global_args,
    const std::function<std::optional<std::string>(std::string_view)>& env, const TokenList& tokens);

// test-visible: private in Rust
bool is_false_boolean(std::string_view value);

// test-visible: private in Rust
bool sets_signature_verdict(
    const std::vector<std::string>& global_args,
    const std::function<std::optional<std::string>(std::string_view)>& env);


// test-visible: private in Rust
std::vector<std::string> filtered_probe_args(const std::vector<std::string>& args,
                                             bool wants_merges);

// test-visible: private in Rust
std::optional<Opening> opening_in(std::string_view record, bool graph);

// test-visible: private in Rust
std::string without_openings(std::string_view window, bool graph);

// test-visible: private in Rust
LogWindow entries_window(std::string_view stdout_, size_t limit, bool graph);



// test-visible: private in Rust
bool is_oneline_entry(std::string_view line);

// test-visible: private in Rust
std::optional<LogWindow> oneline_window(std::string_view stdout_, size_t limit);



// test-visible: private in Rust
std::optional<size_t> at_most_commits(std::string_view stdout_, const TokenList& tokens);


// test-visible: private in Rust
std::optional<LogCut> filtered_log_cut(const std::vector<std::string>& global_args,
                                       const std::vector<std::string>& args,
                                       const TokenList& tokens, std::string_view stdout_,
                                       size_t limit,
                                       const std::optional<std::vector<std::string>>& user_lines,
                                       std::optional<bool> past_window);

// test-visible: private in Rust
bool filtered_walk_exceeds(const std::vector<std::string>& global_args,
                           const std::vector<std::string>& args, const TokenList& tokens,
                           size_t limit);

// test-visible: private in Rust
bool asks_for_usage(const TokenList& tokens);

// test-visible: private in Rust
bool log_wants_raw_shape(const Token& token, const TokenList& tokens);

// test-visible: private in Rust
bool diff_wants_raw_shape(const TokenList& tokens);

// test-visible: private in Rust
bool show_wants_raw_shape(const Token& token, const TokenList& tokens);

// test-visible: private in Rust
/// `#[cfg(test)]` in Rust, so it is a `#ifdef RTK_TEST` definition in the `.cpp`.
std::vector<std::string> real_flag_args(const std::vector<std::string>& args);

// test-visible: private in Rust
/// `#[cfg(test)]` convenience wrapper: the user's limit from `git log` args.
std::optional<size_t> parse_user_limit(const std::vector<std::string>& args);

// test-visible: private in Rust
/// `#[cfg(test)]` convenience wrapper: whether any argument asks for a raw log shape.
bool requests_raw_log_output(const std::vector<std::string>& args);

// test-visible: private in Rust
bool is_numeric_count(const Token& token);

// test-visible: private in Rust
bool has_limit_flag(const TokenList& tokens);

// test-visible: private in Rust
std::optional<size_t> parse_limit_from_tokens(const TokenList& tokens);


// test-visible: private in Rust
std::vector<std::string> format_user_log_lines(std::string_view output, size_t width);

// test-visible: private in Rust
std::vector<std::string> shown_user_log_lines(const std::vector<std::string>& lines, size_t limit,
                                              bool user_set_limit);




// test-visible: private in Rust
std::optional<std::string> extract_state_header(std::string_view raw);

// test-visible: private in Rust
std::optional<std::string> extract_detached_head(std::string_view raw);

// test-visible: private in Rust
std::string filter_status_with_args(std::string_view output);

// test-visible: private in Rust
rtk::Result<int32_t> run_status(const std::vector<std::string>& args, uint8_t verbose,
                                const std::vector<std::string>& global_args);

// test-visible: private in Rust
rtk::Command build_commit_command(const std::vector<std::string>& args,
                                  const std::vector<std::string>& global_args);


// test-visible: private in Rust
CommitOutcome classify_commit_outcome(bool success, std::string_view stdout_, int32_t exit_code);

// test-visible: private in Rust
std::string format_checkout_output(const std::vector<std::string>& args, std::string_view raw,
                                   int32_t exit_code);

// test-visible: private in Rust
std::string format_checkout_success(const std::vector<std::string>& args, std::string_view raw);

// test-visible: private in Rust
std::optional<size_t> checkout_restored_count(const TokenList& tokens);

// test-visible: private in Rust
std::optional<std::string_view> checkout_new_branch_arg(const TokenList& tokens);

// test-visible: private in Rust
std::optional<std::string_view> checkout_reset_branch_arg(const TokenList& tokens);

// test-visible: private in Rust
std::optional<std::string_view> checkout_branch_arg(const TokenList& tokens);



// test-visible: private in Rust
std::string filter_checkout_failure(std::string_view raw);

// test-visible: private in Rust
rtk::Command branch_list_cmd(const std::vector<std::string>& args,
                            const std::vector<std::string>& global_args);

// test-visible: private in Rust
std::string filter_branch_output(std::string_view output);

// test-visible: private in Rust
std::string format_stash_message(std::optional<std::string_view> subcommand,
                                 const rtk::core::stream::CaptureResult& result);

// test-visible: private in Rust
TokenList tokenize_stash_show_args(const std::vector<std::string>& args);

// test-visible: private in Rust
bool stash_show_wants_patch(const TokenList& tokens);

// test-visible: private in Rust
rtk::Result<int32_t> run_stash(std::optional<std::string_view> subcommand,
                               const std::vector<std::string>& args, uint8_t verbose,
                               const std::vector<std::string>& global_args);

// test-visible: private in Rust
std::string filter_stash_list(std::string_view output);

// test-visible: private in Rust
std::string compact_stash_stat(std::string_view raw);

// test-visible: private in Rust
std::string compress_stat_summary(std::string_view summary);

// test-visible: private in Rust
std::pair<std::vector<std::string>, std::string> parse_stash_stat(std::string_view stat);

// test-visible: private in Rust
std::optional<std::string> diffstat_row(std::string_view line);


// test-visible: private in Rust
rtk::Result<int32_t> run_worktree(const std::vector<std::string>& args, uint8_t verbose,
                                 const std::vector<std::string>& global_args);

// test-visible: private in Rust
std::string filter_worktree_list(std::string_view output);


// test-visible: private in Rust
std::optional<std::string> render_ls_tree(const std::vector<std::string>& args,
                                          std::string_view stdout_, bool success);

/// The stream handler `git push` runs its stderr through.
///
/// Rust: `#[derive(Default)] struct GitPushLineHandler` — a private struct the test module builds
/// a `LineStreamFilter` over, which needs the complete type.
class GitPushLineHandler : public rtk::core::stream::LineHandler {
 public:
  bool up_to_date = false;
  std::optional<std::string> pushed_ref;

  bool should_skip(std::string_view line) override;
  void observe_line(std::string_view line) override;
  std::optional<std::string> format_summary(int32_t exit_code,
                                            std::string_view raw) const override;
};

/// `git log`'s and `git show`'s arguments, read with [`LOG_GRAMMAR`].
TokenList tokenize_log_args(const std::vector<std::string>& args);

/// `git diff`'s arguments, read with [`DIFF_GRAMMAR`].
TokenList tokenize_diff_args(const std::vector<std::string>& args);

}  // namespace detail

/// `ShowRoute` is private in Rust but the test module names it unqualified (`use super::*`
/// reaches a module-level item whatever its visibility), while reaching `show_route` through
/// `detail::`. Re-exported here so both spellings work.
using detail::ShowRoute;

}  // namespace rtk::cmds::git::git_cmd
