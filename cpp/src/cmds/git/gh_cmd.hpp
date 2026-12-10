//! GitHub CLI (gh) command output compression.
//!
//! Provides token-optimized alternatives to verbose `gh` commands.
//! Focuses on extracting essential information from JSON outputs.
#pragma once

#include "compat/json.hpp"
#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::git::gh_cmd {

rtk::Result<int32_t> run(std::string_view subcommand, const std::vector<std::string>& args,
                         uint8_t verbose);

namespace detail {

using rtk::core::arg_tokenizer::Dialect;
using rtk::core::arg_tokenizer::Flag;
using rtk::core::arg_tokenizer::FlagTable;
using rtk::core::arg_tokenizer::Grammar;
using rtk::core::arg_tokenizer::ValueSpec;

// Everything below is private in Rust (`fn`, `const`, `static`, `enum`) and reached by this
// file's own test module through `use super::*`; the `run` dispatch chain uses it too, which
// is why the definitions live in the `.cpp`. The grammar tables have to be `inline constexpr`
// data here: `Grammar` holds spans, and a span over a braced list inside the `.cpp` would die
// with its initializer, so every Rust `&[Flag]` gets a named array, as `arg_tokenizer.hpp`
// documents.

/// Every value-taking gh flag swallows a following literal `--` as its value rather than
/// treating it as the end-of-options boundary (`gh run view --job -- 1` queries job "--"),
/// and a value-taking shorthand is legal inside a cluster (`gh run view -vj 1`).
// test-visible: private in Rust
inline constexpr ValueSpec GH_VALUE = ValueSpec::value().claiming_dash_dash();

/// gh's inherited flags, available on every subcommand. `--help` takes no value.
// test-visible: private in Rust
inline constexpr Flag INHERITED_FLAGS[] = {Flag::pair("R", "repo").takes(GH_VALUE)};

/// `gh pr view` and `gh issue view` share one grammar — their `--help` flag sets are identical.
/// Each table here is the union over gh 2.46 (still distro-shipped) through 2.100, which kept
/// adding flags to these subcommands.
// test-visible: private in Rust
inline constexpr Flag VIEW_FLAGS[] = {
    Flag::pair("q", "jq").takes(GH_VALUE),
    Flag::long_("json").takes(GH_VALUE),
    Flag::pair("t", "template").takes(GH_VALUE),
};
// test-visible: private in Rust
inline constexpr FlagTable VIEW_TABLES[] = {INHERITED_FLAGS, VIEW_FLAGS};
// test-visible: private in Rust
inline constexpr Grammar VIEW_GRAMMAR = Grammar::new_(Dialect::Posix, VIEW_TABLES);

/// `gh pr checks`: a strict superset of the view grammar, adding `-i/--interval`.
// test-visible: private in Rust
inline constexpr Flag PR_CHECKS_FLAGS[] = {Flag::pair("i", "interval").takes(GH_VALUE)};
// test-visible: private in Rust
inline constexpr FlagTable PR_CHECKS_TABLES[] = {INHERITED_FLAGS, PR_CHECKS_FLAGS, VIEW_FLAGS};
// test-visible: private in Rust
inline constexpr Grammar PR_CHECKS_GRAMMAR = Grammar::new_(Dialect::Posix, PR_CHECKS_TABLES);

/// `gh run view`: a strict superset of the view grammar, adding `-a/--attempt` and `-j/--job`.
/// `-v` is `--verbose` here, not a value-taking flag.
// test-visible: private in Rust
inline constexpr Flag RUN_VIEW_FLAGS[] = {
    Flag::pair("a", "attempt").takes(GH_VALUE),
    Flag::pair("j", "job").takes(GH_VALUE),
};
// test-visible: private in Rust
inline constexpr FlagTable RUN_VIEW_TABLES[] = {INHERITED_FLAGS, RUN_VIEW_FLAGS, VIEW_FLAGS};
// test-visible: private in Rust
inline constexpr Grammar RUN_VIEW_GRAMMAR = Grammar::new_(Dialect::Posix, RUN_VIEW_TABLES);

/// `gh pr comment`: `--attach`, `-b/--body` and `-F/--body-file`. It has none of the JSON
/// flags, so it does not build on the view grammar.
// test-visible: private in Rust
inline constexpr Flag PR_COMMENT_FLAGS[] = {
    Flag::long_("attach").takes(GH_VALUE),
    Flag::pair("b", "body").takes(GH_VALUE),
    Flag::pair("F", "body-file").takes(GH_VALUE),
};
// test-visible: private in Rust
inline constexpr FlagTable PR_COMMENT_TABLES[] = {INHERITED_FLAGS, PR_COMMENT_FLAGS};
// test-visible: private in Rust
inline constexpr Grammar PR_COMMENT_GRAMMAR = Grammar::new_(Dialect::Posix, PR_COMMENT_TABLES);

/// `gh pr edit`: nearly every flag takes a value, so a missing entry turns a label or a login
/// into the PR number. `--remove-milestone` is the one boolean.
// test-visible: private in Rust
inline constexpr Flag PR_EDIT_FLAGS[] = {
    Flag::long_("add-assignee").takes(GH_VALUE),
    Flag::long_("add-label").takes(GH_VALUE),
    Flag::long_("add-project").takes(GH_VALUE),
    Flag::long_("add-reviewer").takes(GH_VALUE),
    Flag::long_("attach").takes(GH_VALUE),
    Flag::pair("B", "base").takes(GH_VALUE),
    Flag::pair("b", "body").takes(GH_VALUE),
    Flag::pair("F", "body-file").takes(GH_VALUE),
    Flag::pair("m", "milestone").takes(GH_VALUE),
    Flag::long_("remove-assignee").takes(GH_VALUE),
    Flag::long_("remove-label").takes(GH_VALUE),
    Flag::long_("remove-project").takes(GH_VALUE),
    Flag::long_("remove-reviewer").takes(GH_VALUE),
    Flag::pair("t", "title").takes(GH_VALUE),
};
// test-visible: private in Rust
inline constexpr FlagTable PR_EDIT_TABLES[] = {INHERITED_FLAGS, PR_EDIT_FLAGS};
// test-visible: private in Rust
inline constexpr Grammar PR_EDIT_GRAMMAR = Grammar::new_(Dialect::Posix, PR_EDIT_TABLES);

/// Splits `args` into the PR/issue/run identifier — the first free positional under
/// `grammar` — and everything else, verbatim and in order. `gh` keeps reading positionals
/// past `--` (`gh pr view -- 42` views PR 42), so the search reaches past the boundary, but only
/// while the boundary escapes a lone token that is not itself flag-shaped.
// test-visible: private in Rust
std::pair<std::optional<std::string>, std::vector<std::string>> split_identifier(
    const std::vector<std::string>& args, const Grammar& grammar);

/// The `#<number>` detail of a `gh pr comment`/`gh pr edit` confirmation line. Empty when the
/// user gave no identifier and let gh resolve the current branch's PR.
// test-visible: private in Rust
std::string action_target(const std::vector<std::string>& args, const Grammar& grammar);

/// Check if args contain --json flag (user wants specific JSON fields, not RTK filtering)
// test-visible: private in Rust
bool has_json_flag(const std::vector<std::string>& args);

/// Filter markdown body to remove noise while preserving meaningful content.
/// Removes HTML comments, badge lines, image-only lines, horizontal rules,
/// and collapses excessive blank lines. Preserves code blocks untouched.
// test-visible: private in Rust
std::string filter_markdown_body(std::string_view body);

// test-visible: private in Rust
bool should_passthrough_pr_view(const std::vector<std::string>& extra_args);

// test-visible: private in Rust
bool should_passthrough_issue_view(const std::vector<std::string>& extra_args);

// test-visible: private in Rust
bool should_passthrough_pr_status(const std::vector<std::string>& args);

// test-visible: private in Rust
std::string_view pr_status_json_fields();

// test-visible: private in Rust
std::string format_pr_list(const rtk::json::Value& json);

// test-visible: private in Rust
std::string format_pr_view(const rtk::json::Value& json);

// test-visible: private in Rust
std::string format_issue_list(const rtk::json::Value& json);

// test-visible: private in Rust
std::string format_run_list(const rtk::json::Value& json);

// test-visible: private in Rust
std::string format_repo_view(const rtk::json::Value& json);

// test-visible: private in Rust
std::string format_pr_checks(std::string_view stdout);

// test-visible: private in Rust
std::string format_pr_status(const rtk::json::Value& json);

// test-visible: private in Rust
std::string format_run_view(std::string_view stdout, std::string_view run_id);

// test-visible: private in Rust
std::string format_issue_view(const rtk::json::Value& json);

/// Flags that change `gh pr diff` output from unified diff to a different format.
/// When present, compact_diff would produce empty output since it expects diff headers.
///
/// `--patch` is here because GitHub's `.patch` is an mbox of `format-patch`
/// output, not a unified diff: each patch carries a commit message, a bare
/// `---` before the diffstat, and a `-- ` signature. Someone asking for a patch
/// wants one that applies, so it passes through whole.
// test-visible: private in Rust
bool has_non_diff_format_flag(const std::vector<std::string>& args);

// test-visible: private in Rust
bool should_passthrough_run_view(const std::vector<std::string>& extra_args);

}  // namespace detail

}  // namespace rtk::cmds::git::gh_cmd
