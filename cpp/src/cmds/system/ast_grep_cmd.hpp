// Filters `ast-grep run` plain-mode output by grouping matches by file and
// capping how many are shown. `--json` is left near-passthrough (explicit
// structured-output request — see Correctness vs Token Savings), and so is
// every subcommand other than `run`.
#pragma once

#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::system::ast_grep_cmd {

inline constexpr size_t DEFAULT_MAX_TOTAL = rtk::core::truncate::CAP_INVENTORY;
inline constexpr size_t DEFAULT_MAX_PER_FILE = 5;

/// Recovery slug for the match lines the caps hold back.
inline constexpr std::string_view TEE_SLUG = "ast-grep";

/// Bytes the compaction must save before it is worth storing the output to point at. Writing
/// the store is what produces the path the hint names, so the hint -- a few dozen bytes for a
/// store under the default directory -- cannot be measured before the decision that would
/// create it; the margin is required to clear this reserve instead. A `tee_directory` long
/// enough to outgrow it is the one case left that can strand an archive nothing points at.
inline constexpr size_t HINT_RESERVE = 256;

/// Every subcommand `ast-grep --help` lists except `run` (read from ast-grep 0.45.3). Only
/// `run`'s plain output has the `path:line:content` shape this module parses: `scan` reports
/// diagnostics, whose `--report-style short` form parses well enough to be capped as if it
/// were a match list; `test` reports rule results; `outline` reports symbols; `help` and
/// `completions` print text meant to be read verbatim; and `lsp` speaks a protocol over stdin,
/// which capturing closes.
///
/// A subcommand ast-grep adds that this list lacks is filtered like a `run`: it runs with a
/// closed stdin and no live output, and is capped when every line of its output parses as
/// `path:line:content`. An entry ast-grep has since dropped costs only compression, on the
/// patterns and paths spelled like it.
inline constexpr std::string_view OTHER_SUBCOMMANDS[] = {
    "scan",
    "test",
    "new",
    "lsp",
    "outline",
    "completions",
    "help",
};

/// `--flag=v` or `--flag v`.
inline constexpr rtk::core::arg_tokenizer::ValueSpec VALUE =
    rtk::core::arg_tokenizer::ValueSpec::value();

/// The value-taking options ast-grep accepts *ahead of* a subcommand. `ast-grep --help`
/// (0.45.3) lists three global options -- `-c/--config`, `-h/--help`, `-V/--version` -- and
/// only the first takes a value; every other option, `--color` among them, belongs to a
/// subcommand and is rejected before one. An entry missing here puts an option's value where
/// the subcommand is looked for, and a value reading as `run` (`-c run lsp`) hands an editor a
/// closed stdin.
inline constexpr rtk::core::arg_tokenizer::Flag GLOBAL_FLAGS_ARR[] = {
    rtk::core::arg_tokenizer::Flag::pair("c", "config").takes(VALUE)};
inline constexpr rtk::core::arg_tokenizer::FlagTable GLOBAL_FLAGS[] = {GLOBAL_FLAGS_ARR};

/// ast-grep's grammar before a subcommand.
inline constexpr rtk::core::arg_tokenizer::Grammar GLOBAL_GRAMMAR =
    rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix,
                                            GLOBAL_FLAGS);

/// `--stdin`: the source comes from the pipe.
inline constexpr rtk::core::arg_tokenizer::Flag STDIN = rtk::core::arg_tokenizer::Flag::long_("stdin");

/// `-i`/`--interactive`: a full-screen session -- one prompt per match with a rewrite, a match
/// browser without one -- written to stdout while the answers are read from /dev/tty.
inline constexpr rtk::core::arg_tokenizer::Flag INTERACTIVE =
    rtk::core::arg_tokenizer::Flag::pair("i", "interactive");

/// `--json[=<STYLE>]`. ast-grep 0.45.3's `run --help`: "the json flag must use `=` to specify its
/// value".
inline constexpr rtk::core::arg_tokenizer::Flag JSON =
    rtk::core::arg_tokenizer::Flag::long_("json").takes(
        rtk::core::arg_tokenizer::ValueSpec::attached_only());

/// `run`'s own options, consulted only once the invocation is known to be a `run`: every
/// value-taking one ast-grep 0.45.3's `run --help` lists, and the ones RTK checks for. Being
/// wrong here costs compression, never correctness: the worst a value-taking entry missing from
/// this table does is leave a pattern looking like a free positional.
inline constexpr rtk::core::arg_tokenizer::Flag RUN_FLAGS_ARR[] = {
    rtk::core::arg_tokenizer::Flag::pair("A", "after").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::pair("B", "before").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("color").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::pair("C", "context").takes(VALUE),
    // `--debug-query[=<format>]`: the next argument stays a path.
    rtk::core::arg_tokenizer::Flag::long_("debug-query").takes(
        rtk::core::arg_tokenizer::ValueSpec::attached_only()),
    rtk::core::arg_tokenizer::Flag::long_("globs").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("heading").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("inspect").takes(VALUE),
    INTERACTIVE,
    JSON,
    rtk::core::arg_tokenizer::Flag::pair("k", "kind").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::pair("l", "lang").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("no-ignore").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::pair("p", "pattern").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::pair("r", "rewrite").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("selector").takes(VALUE),
    STDIN,
    rtk::core::arg_tokenizer::Flag::long_("strictness").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::pair("j", "threads").takes(VALUE),
};
inline constexpr rtk::core::arg_tokenizer::FlagTable RUN_FLAGS[] = {GLOBAL_FLAGS_ARR,
                                                                   RUN_FLAGS_ARR};

/// `run`'s grammar: the global options, which stay valid after `run`, and its own.
inline constexpr rtk::core::arg_tokenizer::Grammar RUN_GRAMMAR =
    rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix, RUN_FLAGS);

/// What [`filter_ast_grep`] produced: the text to print, and how many match lines the caps
/// held back. The count drives the recovery hint, which only [`run`] can emit because storing
/// the full output is I/O.
struct Filtered {
  std::string text;
  size_t hidden_lines = 0;
};

rtk::Result<int32_t> run(const std::vector<std::string>& args);

namespace detail {

// test-visible: private in Rust
/// `static MATCH_LINE_RE: LazyLock<Regex>`
const rtk::Regex& MATCH_LINE_RE();

// test-visible: private in Rust
bool filters_this_invocation(const std::vector<std::string>& args);
// test-visible: private in Rust
bool requests_json(const std::vector<std::string>& args);
// test-visible: private in Rust
size_t unparsed_signal(std::string_view raw);
// test-visible: private in Rust
Filtered filter_ast_grep(std::string_view raw, size_t max_per_file, size_t max_total);

// test-visible: private in Rust
/// The array of OTHER_SUBCOMMANDS as Rust's slice: `OTHER_SUBCOMMANDS.contains(n)`.
bool is_other_subcommand(std::string_view name);

}  // namespace detail

}  // namespace rtk::cmds::system::ast_grep_cmd
