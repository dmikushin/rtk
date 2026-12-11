//! GitLab CLI (glab) command output compression.
//!
//! Provides token-optimized alternatives to verbose `glab` commands.
//! Mirrors gh_cmd.rs patterns, adapted for glab-specific differences:
//! - MR notation: `!42` (not `#42`)
//! - States: `opened`/`merged`/`closed` (lowercase, not UPPER)
//! - Author: `author.username` (not `author.login`)
//! - URL: `web_url` (not `url`)
//! - Description: `description` (not `body`)
//! - Merge status: `merge_status` ("can_be_merged") (not `mergeable`)
//! - Pipeline: `head_pipeline.status` (not `statusCheckRollup`)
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

namespace rtk::cmds::git::glab_cmd {

/// Run a glab command with token-optimized output. `repo` and `group` are rtk's own `-R`/`-g`
/// options, which it forwards to glab.
rtk::Result<int32_t> run(std::string_view subcommand, const std::vector<std::string>& args,
                         std::optional<std::string_view> repo, std::optional<std::string_view> group,
                         uint8_t verbose);

namespace detail {

using rtk::core::arg_tokenizer::Dialect;
using rtk::core::arg_tokenizer::Flag;
using rtk::core::arg_tokenizer::FlagTable;
using rtk::core::arg_tokenizer::Grammar;
using rtk::core::arg_tokenizer::ValueSpec;

// Private in Rust (`fn`, `const`, `static`), reached by this file's own test module through
// `use super::*`. The grammars are data, so they are `inline constexpr` here: `Grammar` holds
// spans, and each Rust `&[Flag]` needs a named array behind it.

/// pflag reads a literal `--` as the value of a value-taking flag rather than as the
/// end-of-options boundary: `glab mr view --page -- 5` rejects `--` as the page number.
// test-visible: private in Rust
inline constexpr ValueSpec GLAB_VALUE = ValueSpec::value().claiming_dash_dash();

/// glab's inherited flags, available on every subcommand. `--group` is only glab's own on the
/// list/search family, but rtk's `Commands::Glab` injects it into any subcommand's args, so it
/// has to be classified everywhere or its value is read as the identifier.
// test-visible: private in Rust
inline constexpr Flag INHERITED_FLAGS[] = {
    Flag::pair("g", "group").takes(GLAB_VALUE),
    Flag::pair("R", "repo").takes(GLAB_VALUE),
};

/// `glab mr view` and `glab issue view` share one grammar — their value-taking flag sets are
/// identical on both glab 1.36 and 1.117. The table is the union over those two: 1.117 added
/// `--jq` and `-F/--output` to the `-p/-P/-R` set 1.36 had.
// test-visible: private in Rust
inline constexpr Flag VIEW_FLAGS[] = {
    Flag::long_("jq").takes(GLAB_VALUE),
    Flag::pair("F", "output").takes(GLAB_VALUE),
    Flag::pair("p", "page").takes(GLAB_VALUE),
    Flag::pair("P", "per-page").takes(GLAB_VALUE),
};
// test-visible: private in Rust
inline constexpr FlagTable VIEW_TABLES[] = {INHERITED_FLAGS, VIEW_FLAGS};
// test-visible: private in Rust
inline constexpr Grammar VIEW_GRAMMAR = Grammar::new_(Dialect::Posix, VIEW_TABLES);

/// `glab mr merge`: `-s` is the boolean `--squash` here but the value-taking `--sha` on
/// `glab mr approve`, so the two cannot share a grammar.
// test-visible: private in Rust
inline constexpr Flag MR_MERGE_FLAGS[] = {
    Flag::pair("m", "message").takes(GLAB_VALUE),
    Flag::long_("sha").takes(GLAB_VALUE),
    Flag::long_("squash-message").takes(GLAB_VALUE),
};
// test-visible: private in Rust
inline constexpr FlagTable MR_MERGE_TABLES[] = {INHERITED_FLAGS, MR_MERGE_FLAGS};
// test-visible: private in Rust
inline constexpr Grammar MR_MERGE_GRAMMAR = Grammar::new_(Dialect::Posix, MR_MERGE_TABLES);

/// `glab mr approve`: `-s/--sha` is its only own value-taking flag.
// test-visible: private in Rust
inline constexpr Flag MR_APPROVE_FLAGS[] = {Flag::pair("s", "sha").takes(GLAB_VALUE)};
// test-visible: private in Rust
inline constexpr FlagTable MR_APPROVE_TABLES[] = {INHERITED_FLAGS, MR_APPROVE_FLAGS};
// test-visible: private in Rust
inline constexpr Grammar MR_APPROVE_GRAMMAR = Grammar::new_(Dialect::Posix, MR_APPROVE_TABLES);

/// `glab mr note`: `-m/--message` carries the comment body. 1.117 moved it onto the
/// `note create` sub-subcommand; 1.36 still takes it here, so the grammar keeps both.
// test-visible: private in Rust
inline constexpr Flag MR_NOTE_FLAGS[] = {Flag::pair("m", "message").takes(GLAB_VALUE)};
// test-visible: private in Rust
inline constexpr FlagTable MR_NOTE_TABLES[] = {INHERITED_FLAGS, MR_NOTE_FLAGS};
// test-visible: private in Rust
inline constexpr Grammar MR_NOTE_GRAMMAR = Grammar::new_(Dialect::Posix, MR_NOTE_TABLES);

/// `glab mr update`: nearly every flag takes a value, so a missing entry turns a label, a
/// title or a username into the MR number.
// test-visible: private in Rust
inline constexpr Flag MR_UPDATE_FLAGS[] = {
    Flag::pair("a", "assignee").takes(GLAB_VALUE),
    Flag::long_("attach").takes(GLAB_VALUE),
    Flag::pair("d", "description").takes(GLAB_VALUE),
    Flag::long_("description-file").takes(GLAB_VALUE),
    Flag::pair("l", "label").takes(GLAB_VALUE),
    Flag::pair("m", "milestone").takes(GLAB_VALUE),
    Flag::long_("reviewer").takes(GLAB_VALUE),
    Flag::long_("target-branch").takes(GLAB_VALUE),
    Flag::pair("t", "title").takes(GLAB_VALUE),
    Flag::pair("u", "unlabel").takes(GLAB_VALUE),
};
// test-visible: private in Rust
inline constexpr FlagTable MR_UPDATE_TABLES[] = {INHERITED_FLAGS, MR_UPDATE_FLAGS};
// test-visible: private in Rust
inline constexpr Grammar MR_UPDATE_GRAMMAR = Grammar::new_(Dialect::Posix, MR_UPDATE_TABLES);

/// Splits `args` into the MR/issue identifier — the first free positional under `grammar` —
/// and everything else, verbatim and in order. glab keeps reading positionals past `--`
/// (`glab mr view -- 42` views MR 42), so the search reaches past the boundary, but only while
/// the boundary escapes a lone token that is not itself flag-shaped.
// test-visible: private in Rust
std::pair<std::optional<std::string>, std::vector<std::string>> split_identifier(
    const std::vector<std::string>& args, const Grammar& grammar);

/// Splits a restored `glab` region back into subcommand and remainder, the way clap did before
/// the `--` came back: a leading token that is neither a flag nor the boundary.
// test-visible: private in Rust
std::optional<std::pair<std::string, std::vector<std::string>>> split_glab_region(
    const std::vector<std::string>& region);

/// Check if user explicitly requested JSON/custom output format.
/// When present, passthrough to avoid double JSON injection. `--jq` counts: its result is the
/// user's own projection, and reformatting it as an MR would print a summary of fields the
/// projection does not have.
// test-visible: private in Rust
bool has_output_flag(const std::vector<std::string>& args);

/// Check if view subcommand should passthrough (--web, --comments, etc.).
// test-visible: private in Rust
bool should_passthrough_view(const std::vector<std::string>& extra_args);

/// Filter markdown body to remove noise while preserving meaningful content.
/// Removes HTML comments, badge lines, image-only lines, horizontal rules,
/// and collapses excessive blank lines. Preserves code blocks untouched.
// test-visible: private in Rust
std::string filter_markdown_body(std::string_view body);

/// State icon for MR/issue states (glab uses lowercase).
// test-visible: private in Rust
std::string_view state_icon(std::string_view state);

/// Pipeline status icon: text tags for parity with `gh_cmd.rs` (avoids
/// multi-byte terminal rendering quirks; aligns with the rest of the codebase).
// test-visible: private in Rust
std::string_view pipeline_icon(std::string_view status);

/// Extract MR number from glab output URL or text.
// test-visible: private in Rust
std::optional<std::string> extract_mr_number(std::string_view text);

// test-visible: private in Rust
std::string format_mr_list(const rtk::json::Value& json);

// test-visible: private in Rust
std::string format_mr_view(const rtk::json::Value& json);

// test-visible: private in Rust
std::string format_issue_list(const rtk::json::Value& json);

// test-visible: private in Rust
std::string format_issue_view(const rtk::json::Value& json);

// test-visible: private in Rust
std::string format_ci_list(const rtk::json::Value& json);

/// Format `glab ci status` text output (English keyword parsing, raw fallback).
/// Returns the raw input when no status keyword is recognized on any line
/// (e.g. non-English locale).
// test-visible: private in Rust
std::string format_ci_status(std::string_view raw);

/// Filter CI job trace output: strip ANSI codes, section markers, and runner
/// boilerplate. Keep warnings, errors, and build output.
// test-visible: private in Rust
std::string filter_ci_trace(std::string_view raw);

/// Format `glab release list` tab-separated output into compact form.
/// Input format: "Name\tTag\tCreated\n" header + data rows.
// test-visible: private in Rust
std::optional<std::string> format_release_list(std::string_view raw);

/// Filter release view output: strip SOURCES block, image lines, HTML comments,
/// horizontal rules, and collapse blank lines.
// test-visible: private in Rust
std::string filter_release_view(std::string_view raw);

}  // namespace detail

}  // namespace rtk::cmds::git::glab_cmd
