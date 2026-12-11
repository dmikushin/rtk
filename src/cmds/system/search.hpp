//! Shared search-output filter for `rtk grep` and `rtk rg`.
//!
//! Runs the agent's exact engine (grep or rg) — never substituting one for the other — and
//! compresses its output by grouping matches by file, capping, and teeing overflow.
//
//! Header notes
//! ------------
//!  * `impl Engine` is spelled inside `enum Engine`, which C++ allows and which keeps every
//!    method's Rust name and call shape (`engine.bin()`). The members that answer with a flag
//!    or a grammar are defined in the `.cpp`, after the tables they return.
//!  * The flag constants and the six tables are private in Rust. They live here because the
//!    two `constexpr` grammar tables the test module hands to `assert_takes_value_table` are
//!    built from them, and a `constexpr` table has to be visible where it is used. Rust
//!    declares them after the grammars that use them; C++ needs each operand first.
//!  * Generic functions whose every call site is a `std::vector<std::string>` are written for
//!    that concrete type rather than as templates, so their bodies can live in the `.cpp`;
//!    each such signature says so. The two that a test or another module reaches with a
//!    different element type stay templates, with the body here.
//!  * The items this file's Rust test module reaches through `use super::*` are declared in
//!    `namespace detail`, with a `// test-visible: private in Rust` note.
#pragma once

#include "compat/process.hpp"
#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/stream.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace rtk::cmds::system::search {

using rtk::core::arg_tokenizer::Flag;
using rtk::core::arg_tokenizer::FlagTable;
using rtk::core::arg_tokenizer::Grammar;
using rtk::core::arg_tokenizer::Token;
using rtk::core::arg_tokenizer::TokenKind;
using rtk::core::arg_tokenizer::ValueSpec;

/// Every grep/rg value-taking flag claims even a literal `--` as its value, unlike git/cargo --
/// verified against both engines for short and long, numeric- and file-typed flags alike.
inline constexpr ValueSpec VALUE = ValueSpec::value().claiming_dash_dash();

/// `-A`/`--after-context`, both engines.
inline constexpr Flag AFTER_CONTEXT = Flag::pair("A", "after-context").takes(VALUE);
/// `-B`/`--before-context`, both engines.
inline constexpr Flag BEFORE_CONTEXT = Flag::pair("B", "before-context").takes(VALUE);
/// `-C`/`--context`, both engines.
inline constexpr Flag CONTEXT = Flag::pair("C", "context").takes(VALUE);
/// `-e`/`--regexp`, both engines.
inline constexpr Flag REGEXP = Flag::pair("e", "regexp").takes(VALUE);
/// `-f`/`--file`, both engines.
inline constexpr Flag FILE = Flag::pair("f", "file").takes(VALUE);
/// `-H`/`--with-filename`, both engines.
inline constexpr Flag WITH_FILENAME = Flag::pair("H", "with-filename");
/// `-n`/`--line-number`, both engines.
inline constexpr Flag LINE_NUMBER = Flag::pair("n", "line-number");
/// grep's `-h`/`--no-filename`; rg's `-h` is `--help`.
inline constexpr Flag GREP_NO_FILENAME = Flag::pair("h", "no-filename");
/// rg's `-I`/`--no-filename`; grep's `-I` is `--binary-files=without-match`.
inline constexpr Flag RG_NO_FILENAME = Flag::pair("I", "no-filename");
/// rg's `-N`/`--no-line-number`; GNU grep has neither spelling.
inline constexpr Flag NO_LINE_NUMBER = Flag::pair("N", "no-line-number");
/// grep's `-r`/`--recursive`; rg's `-r` is `--replace`.
inline constexpr Flag RECURSIVE = Flag::pair("r", "recursive");
/// grep's `-d ACTION`/`--directories=ACTION`, ACTION being `read`, `recurse` or `skip`; rg's
/// `-d` is `--max-depth`.
inline constexpr Flag DIRECTORIES = Flag::pair("d", "directories").takes(VALUE);
/// grep's `-R`/`--dereference-recursive`.
inline constexpr Flag DEREFERENCE_RECURSIVE = Flag::pair("R", "dereference-recursive");
/// grep's `--help`, which has no short spelling: grep's `-h` is `--no-filename`.
inline constexpr Flag GREP_HELP = Flag::long_("help");
/// rg's `-h`/`--help`.
inline constexpr Flag RG_HELP = Flag::pair("h", "help");
/// `-V`/`--version`, both engines.
inline constexpr Flag VERSION = Flag::pair("V", "version");
/// `-l`/`--files-with-matches`, both engines.
inline constexpr Flag FILES_WITH_MATCHES = Flag::pair("l", "files-with-matches");
/// `-b`/`--byte-offset`, both engines.
inline constexpr Flag BYTE_OFFSET = Flag::pair("b", "byte-offset");
/// `-c`/`--count`, both engines.
inline constexpr Flag COUNT = Flag::pair("c", "count");
/// `-o`/`--only-matching`, both engines.
inline constexpr Flag ONLY_MATCHING = Flag::pair("o", "only-matching");
/// `-q`/`--quiet`, both engines.
inline constexpr Flag QUIET = Flag::pair("q", "quiet");

/// Which flags consume a value, transcribed per engine from that engine's own `--help`.
/// grep and rg only intersect -- 13 of ~50 entries -- and disagree outright on `-T`, `-r`,
/// `-E` and `--color`, so one merged table with per-flag exceptions misreads whichever engine
/// it wasn't written for. `-e`/`--regexp`'s value is routed to `patterns` downstream, not
/// `flags`; both tables still declare it, since this only answers "does the next token belong
/// to this flag".
///
/// grep's `--color[=WHEN]`/`--colour[=WHEN]` attach their value, so they never consume a
/// token and are not declared.
///
/// The boolean flags RTK checks for are declared too, each with the spellings its engine pairs,
/// so a check reads the pairing from the grammar: the output-shape flags
/// ([`GREP_FILE_LISTS`], [`GREP_SHAPES`]) and the help and version requests.
///
/// grep's flags other than the output-shape ones.
// test-visible: private in Rust
inline constexpr Flag GREP_FLAGS[] = {
    AFTER_CONTEXT,
    BEFORE_CONTEXT,
    Flag::long_("binary-files").takes(VALUE),
    CONTEXT,
    DEREFERENCE_RECURSIVE,
    Flag::pair("D", "devices").takes(VALUE),
    DIRECTORIES,
    Flag::long_("exclude").takes(VALUE),
    Flag::long_("exclude-dir").takes(VALUE),
    Flag::long_("exclude-from").takes(VALUE),
    FILE,
    Flag::long_("group-separator").takes(VALUE),
    GREP_HELP,
    Flag::long_("include").takes(VALUE),
    Flag::long_("label").takes(VALUE),
    LINE_NUMBER,
    Flag::pair("m", "max-count").takes(VALUE),
    GREP_NO_FILENAME,
    RECURSIVE,
    REGEXP,
    VERSION,
    WITH_FILENAME,
    // `-X` is grep's undocumented matcher selector, still accepted and still value-taking.
    Flag::short_("X").takes(VALUE),
};

/// rg's flags other than the output-shape ones.
// test-visible: private in Rust
inline constexpr Flag RG_FLAGS[] = {
    AFTER_CONTEXT,
    BEFORE_CONTEXT,
    Flag::long_("color").takes(VALUE),
    Flag::long_("colors").takes(VALUE),
    CONTEXT,
    Flag::long_("context-separator").takes(VALUE),
    Flag::long_("dfa-size-limit").takes(VALUE),
    Flag::pair("E", "encoding").takes(VALUE),
    Flag::long_("engine").takes(VALUE),
    Flag::long_("field-context-separator").takes(VALUE),
    Flag::long_("field-match-separator").takes(VALUE),
    FILE,
    Flag::long_("generate").takes(VALUE),
    Flag::pair("g", "glob").takes(VALUE),
    RG_HELP,
    Flag::long_("hostname-bin").takes(VALUE),
    Flag::long_("hyperlink-format").takes(VALUE),
    Flag::long_("iglob").takes(VALUE),
    Flag::long_("ignore-file").takes(VALUE),
    LINE_NUMBER,
    Flag::pair("M", "max-columns").takes(VALUE),
    Flag::pair("m", "max-count").takes(VALUE),
    Flag::pair("d", "max-depth").takes(VALUE),
    Flag::long_("max-filesize").takes(VALUE),
    RG_NO_FILENAME,
    NO_LINE_NUMBER,
    Flag::long_("path-separator").takes(VALUE),
    Flag::long_("pre").takes(VALUE),
    Flag::long_("pre-glob").takes(VALUE),
    Flag::long_("regex-size-limit").takes(VALUE),
    REGEXP,
    Flag::pair("r", "replace").takes(VALUE),
    Flag::long_("sort").takes(VALUE),
    Flag::long_("sortr").takes(VALUE),
    Flag::pair("j", "threads").takes(VALUE),
    Flag::pair("t", "type").takes(VALUE),
    Flag::long_("type-add").takes(VALUE),
    Flag::long_("type-clear").takes(VALUE),
    Flag::pair("T", "type-not").takes(VALUE),
    VERSION,
    WITH_FILENAME,
};

/// grep's file-list flags: every output line is one plain path (see [`is_bare_file_list`]).
// test-visible: private in Rust
inline constexpr Flag GREP_FILE_LISTS[] = {FILES_WITH_MATCHES,
                                           Flag::pair("L", "files-without-match")};

/// rg's file-list flags; `--files` lists what rg would search, with no pattern. rg's
/// `--files-without-match` has no short spelling: rg's `-L` is `--follow`.
// test-visible: private in Rust
inline constexpr Flag RG_FILE_LISTS[] = {Flag::long_("files"), FILES_WITH_MATCHES,
                                         Flag::long_("files-without-match")};

/// grep's other output-shape flags: the minimal or reshaped forms the agent already chose
/// (counts, offsets, NUL separators, `-q`), which RTK passes through (see
/// [`is_format_flag_token`]). `--initial-tab` pads and tabs every match line, so RTK's own
/// `-H --null -n` parse reads nothing back.
// test-visible: private in Rust
inline constexpr Flag GREP_SHAPES[] = {
    BYTE_OFFSET,
    COUNT,
    // rg's `-T` is `--type-not`.
    Flag::pair("T", "initial-tab"),
    Flag::pair("Z", "null"),
    // rg's `-z` is `--search-zip`.
    Flag::pair("z", "null-data"),
    ONLY_MATCHING,
    QUIET,
    // A second long spelling of `-q`/`--quiet`.
    Flag::long_("silent"),
};

/// rg's other output-shape flags; see [`GREP_SHAPES`].
// test-visible: private in Rust
inline constexpr Flag RG_SHAPES[] = {
    BYTE_OFFSET,
    Flag::long_("column"),
    COUNT,
    Flag::long_("count-matches"),
    Flag::long_("json"),
    // The tokenizer reads `-0` as a one-digit run, one `Short` token "0".
    Flag::pair("0", "null"),
    Flag::long_("null-data"),
    ONLY_MATCHING,
    Flag::long_("passthru"),
    QUIET,
    Flag::long_("vimgrep"),
};

/// One named array per `&[..]` of the Rust `&[&[Flag]]`, as `core/arg_tokenizer.hpp` requires.
// test-visible: private in Rust
inline constexpr FlagTable GREP_TABLES[] = {GREP_FILE_LISTS, GREP_FLAGS, GREP_SHAPES};
/// see [`GREP_TABLES`].
// test-visible: private in Rust
inline constexpr FlagTable RG_TABLES[] = {RG_FILE_LISTS, RG_FLAGS, RG_SHAPES};

/// grep's grammar.
// test-visible: private in Rust
inline constexpr Grammar GREP_GRAMMAR =
    Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix, GREP_TABLES);

/// rg's grammar; see [`GREP_GRAMMAR`].
// test-visible: private in Rust
inline constexpr Grammar RG_GRAMMAR =
    Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix, RG_TABLES);

/// `-n -H --null` are parse aids (NUL keeps the regroup unambiguous, #1436); `-I` skips binary
/// noise (`-a` overrides): grep's half of [`Engine::parse_flags`].
// test-visible: private in Rust
inline constexpr std::string_view GREP_PARSE_FLAGS[] = {"-n", "-H", "-I", "--null"};
/// rg's half of [`Engine::parse_flags`].
// test-visible: private in Rust
inline constexpr std::string_view RG_PARSE_FLAGS[] = {"-n", "--with-filename", "--null"};

/// The search engine the agent actually invoked. RTK runs this binary verbatim
/// and never substitutes one for the other.
///
/// `#[derive(Clone, Copy, PartialEq, Eq)]`: a scoped enum is copyable and comparable by default
/// in C++. A C++ enum carries no members, so Rust's `impl Engine` is the free functions below,
/// each keeping its Rust name with the engine as the first parameter (`engine.bin()` reads
/// `bin(engine)`), as `core/arg_tokenizer.hpp` does for `Dialect`'s presets.
enum class Engine {
  Grep,
  Rg,
};

/// This engine's binary name.
///
/// The engine's methods are private in Rust, reached by this module's free functions and by
/// its test module; C++ has no module-wide privacy, so they are public here, and those that
/// answer with a flag or a grammar are defined in the `.cpp` beside the tables they return.
// test-visible: private in Rust
constexpr std::string_view bin(Engine engine) {
  switch (engine) {
    case Engine::Grep:
      return "grep";
    case Engine::Rg:
      return "rg";
  }
  return "";
}

// test-visible: private in Rust
constexpr std::string_view label(Engine engine) { return bin(engine); }

/// This engine's flag grammar.
// test-visible: private in Rust
const Grammar& grammar(Engine engine);

/// The flags whose every output line is one plain path.
// test-visible: private in Rust
std::span<const Flag> file_lists(Engine engine);

/// The output-shape flags other than the file lists.
// test-visible: private in Rust
std::span<const Flag> shapes(Engine engine);

/// This engine's `--no-filename`: grep's `-h`, rg's `-I`.
// test-visible: private in Rust
const Flag& no_filename(Engine engine);

/// This engine's `-N`/`--no-line-number`, which GNU grep does not have.
// test-visible: private in Rust
const Flag* no_line_number(Engine engine);

/// This engine's help flag: `-h`/`--help` for rg, `--help` alone for grep.
// test-visible: private in Rust
const Flag& help(Engine engine);

/// `-n -H --null` are parse aids (NUL keeps the regroup unambiguous, #1436);
/// `-I` skips binary noise (`-a` overrides).
// test-visible: private in Rust
std::span<const std::string_view> parse_flags(Engine engine);

namespace detail {

/// Flags detected during [`extract_pattern_path`]'s own token pass, replacing the
/// reconstructed-string scans `show_file`/`show_line`/`has_context_flag` used to rely on (see
/// the ambiguity this avoids: a value-taking flag's own value,
/// pushed into `flags` as a bare string, could otherwise be misread as one of these).
///
/// `#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]`: an aggregate, so copy, comparison
/// and the `Default` values are spelled out here.
// test-visible: private in Rust
struct DetectedFlags {
  /// What the user asked for with `-H`/`--with-filename` (`true`) or
  /// `-h`/`--no-filename` (`false`), last spelling winning as both engines do; `nullopt`
  /// when they said neither, leaving the decision to `recursive` and to the paths (multiple
  /// paths, a directory among them), which the call sites check against `paths` themselves.
  std::optional<bool> show_file;
  /// `-n`/`--line-number`, unless negated by `-N`/`--no-line-number`.
  bool show_line = false;
  /// grep's `-r`/`-R` in either spelling: not a filename request, only a reason to show one by
  /// default, so it feeds `show_file`'s fallback ([`wants_show_file`]) rather than overriding
  /// it.
  bool recursive = false;
  /// `-A`/`-B`/`-C` or their long forms.
  bool context = false;

  bool operator==(const DetectedFlags&) const = default;
};

/// Emits each piped match as it arrives. Buffered search waits for EOF, so
/// `tail -f app.log | rtk grep ERROR` would otherwise show no matches.
///
/// Rust implements `StreamFilter` for this struct; the C++ counterpart derives from it. The
/// five fields keep their names and their order — the Rust struct literal that builds it is
/// this constructor's argument list, `shown` and `cap_reported` included.
// test-visible: private in Rust
class SearchStreamFilter : public rtk::core::stream::StreamFilter {
 public:
  SearchStreamFilter(bool show_file, bool show_line, size_t max_results, size_t shown,
                     bool cap_reported);

  std::optional<std::string> feed_line(std::string_view line) override;
  std::string flush() override;

  bool show_file;
  bool show_line;
  size_t max_results;
  size_t shown;
  bool cap_reported;
};

/// True if stdin is something the engine actually reads: a regular file, FIFO or socket --
/// ripgrep's own `is_readable_stdin` rule, and confirmed for both engines (`rg foo < file`
/// searches the file; `rg foo < /dev/null`, a character device, searches the cwd instead).
/// `!is_terminal()` is wider and wrongly matches that `/dev/null` case.
///
/// The Rust `#[cfg(not(unix))]` half (the wider `!is_terminal()` rule) is dropped: this build
/// is Unix-only.
// test-visible: private in Rust
bool stdin_is_readable();

/// rg accepts the attached spellings `-A=1`/`-e=PAT` and strips the `=` itself; GNU grep does
/// not ("invalid context length argument"), so only rg's is unwrapped. Attached only: a
/// separate-token value is the user's own text, and `rg -e '=='` must search for `==`.
// test-visible: private in Rust
std::string_view unwrap_attached_value(Engine engine, std::string_view value);

/// The module's single tokenizer entry point. Shared so a pre-check and `extract_pattern_path`
/// cannot classify the same argument differently. Every predicate below that takes an `engine`
/// asks about tokens this function read with that same engine: a flag one engine declares and
/// the other does not is never true of the other engine's tokens.
///
/// Rust is generic over `T: AsRef<str>`; the tokens borrow their text, so `args` must outlive
/// them.
// test-visible: private in Rust
template <typename T>
std::vector<Token> tokenize_search_args(std::span<const T> args, Engine engine) {
  return rtk::core::arg_tokenizer::tokenize_grammar(args, grammar(engine));
}

/// Unique, descriptive tee slug for a file's overflow matches. `idx` disambiguates
/// files within one grep; the tee filename's epoch handles separate runs.
// test-visible: private in Rust
std::string grep_slug(size_t idx, std::string_view path);

/// Format a file's matches as `path<sep>line<sep>content`. Tee blocks use the
/// real (un-compacted) `path` so recovered lines stay openable.
// test-visible: private in Rust
std::string match_block(std::string_view path,
                        const std::vector<std::tuple<size_t, bool, std::string>>& entries);

/// Extracts `(patterns, paths, flags, has_format_flag, detected)` from the trailing args'
/// tokens, read with `engine`'s grammar ([`tokenize_search_args`]). `patterns` is the positional
/// pattern plus all `-e`/`--regexp` values (empty → error); `paths` is the remaining
/// positionals (empty → caller defaults to `["."]`); `flags` is everything else forwarded
/// verbatim; `has_format_flag`/`detected` ([`DetectedFlags`]) are computed from this same token
/// pass rather than a second scan over the reconstructed `flags` strings.
// test-visible: private in Rust
std::tuple<std::vector<std::string>, std::vector<std::string>, std::vector<std::string>, bool,
           DetectedFlags>
extract_pattern_path(std::span<const Token> tokens, Engine engine);

// test-visible: private in Rust
size_t unparsed_signal(std::string_view stdout_text);

// test-visible: private in Rust
bool is_unsupported_parse_flag_stderr(std::string_view stderr_text);

// test-visible: private in Rust
bool grep_supports_flags(const std::vector<std::string_view>& flags);

/// Rust is generic over `T: AsRef<str>`; the only call sites pass `std::vector<std::string>`.
// test-visible: private in Rust
rtk::Result<rtk::core::stream::CaptureResult> engine_capture(
    Engine engine, const std::vector<std::string>& extra_args,
    const std::vector<std::string>& patterns, const std::vector<std::string>& paths);

/// Rust is generic over `T: AsRef<str>`; the only call sites pass `std::vector<std::string>`.
// test-visible: private in Rust
rtk::Command engine_command(Engine engine, const std::vector<std::string>& extra_args,
                            const std::vector<std::string>& patterns,
                            const std::vector<std::string>& paths, bool line_buffered);

// test-visible: private in Rust
std::optional<std::string> format_match_line(std::string_view line, bool show_file, bool show_line);

/// The default for "should the filename be shown", when the user asked for neither `-H` nor
/// `-h` (`DetectedFlags::show_file`): multiple paths, or a directory among them, or any
/// recursion, however many operands. BSD grep prefixes a lone file operand under `-r`, and GNU
/// grep 3.12 does not; RTK forces `-H` on the engine and cannot tell which grep it runs, so it
/// keeps the prefix, which is never wrong information.
// test-visible: private in Rust
bool wants_show_file(const std::vector<std::string>& paths, bool recursive);

// test-visible: private in Rust
rtk::Result<int32_t> run_streaming_search(const rtk::core::tracking::TimedExecution& timer,
                                          Engine engine,
                                          const std::vector<std::string>& extra_args,
                                          const std::vector<std::string>& patterns,
                                          const std::vector<std::string>& paths,
                                          size_t max_results, std::string_view real_cmd,
                                          DetectedFlags detected_flags);

/// Runs the agent's command verbatim for forms RTK does not group: format/shape
/// flags and pattern-less modes (`--files`, `--type-list`).
///
/// One exception: a bare file list (`-l`/`-L`/`--files`, see [`is_bare_file_list`]) has its
/// shared directory prefix folded into a header when captured. The streaming form reads
/// stdin, where the only "file" is `(standard input)`, so it has nothing to fold.
///
/// Rust is generic over `T: AsRef<str>`; the only call sites pass `std::vector<std::string>`.
// test-visible: private in Rust
rtk::Result<int32_t> passthrough(const rtk::core::tracking::TimedExecution& timer, Engine engine,
                                 const std::vector<std::string>& args, std::string_view real_cmd,
                                 bool stream_stdin, bool fold_file_list);

/// Folds the directory prefix every line of a file list shares into a one-line header, then
/// emits each path's remaining tail in engine order:
///
/// ```text
/// /home/u/proj/src/ (3 files)
/// a/foo.rs
/// a/bar.rs
/// b/baz.rs
/// ```
///
/// Agents search from absolute roots, so `-l` output restates the same long prefix on every
/// line; that prefix is the whole redundancy of the list. The transform is lossless (each path
/// is `prefix + tail`) and needs no cap or tee. `nullopt` when there is nothing to fold: fewer
/// than two lines, a line that is not a plain path (empty, NUL-joined under `-Z`, carrying a
/// `\r` that `lines()` would drop, or an escape such as an rg `--hyperlink-format` OSC 8 link
/// that `strip_ansi` leaves in place), or no shared directory component. The prefix is cut on
/// whole components, never inside one, so `/a/foobar/x` and `/a/foobaz/y` share `/a/`, not
/// `/a/fooba`.
///
/// KNOWN LIMITATION: only `/` separates components, so Windows-style `\` paths never fold.
// test-visible: private in Rust
std::optional<std::string> fold_path_prefix(std::string_view raw);

/// Parses a single rg/grep match or context line of the form `file\0line_number[:-]content`.
/// Requires `-0`/`--null` so the filename is NUL-separated -- NUL can't appear in file paths,
/// so this stays unambiguous even with `:` in the content or path. The `bool` is `true` for a
/// match line (`:` separator), `false` for context (`-`, from `-A`/`-B`/`-C`).
// test-visible: private in Rust
std::optional<std::tuple<std::string, size_t, bool, std::string_view>> parse_match_line(
    std::string_view line);

/// True for `--version` and the engine's help flag before the boundary: those pass through to
/// the engine unfiltered. Past `--` they are the pattern, since `rtk grep -- --version`
/// searches *for* that string. `-h` is rg's `--help` and grep's `--no-filename`. `tokens` are
/// read with `engine`'s grammar ([`tokenize_search_args`]).
// test-visible: private in Rust
bool asks_for_help(Engine engine, std::span<const Token> tokens);

/// Minimal/shape forms the agent already chose (`-c`/`-l`/`--json`/...): a file list or
/// another shape flag, each as its own engine declares it ([`GREP_SHAPES`], [`RG_SHAPES`]).
/// The same letter can mean something unrelated to output shape on the other engine: `-L` is
/// grep's `--files-without-match` but rg's `--follow`, `-z` is grep's `--null-data` but rg's
/// `--search-zip`, and `-T` is grep's `--initial-tab` but rg's value-taking `--type-not`.
/// `token` is read with `engine`'s grammar ([`tokenize_search_args`]).
// test-visible: private in Rust
bool is_format_flag_token(Engine engine, const Token& token);

/// [`is_bare_file_list`] for args already read with the engine's grammar.
// test-visible: private in Rust
bool tokens_are_bare_file_list(Engine engine, std::span<const Token> tokens);

/// True for `-H`/`--with-filename`, an explicit request for the filename prefix (same meaning
/// for both engines).
// test-visible: private in Rust
bool is_show_file_token(const Token& token);

/// Whether `token` sets grep's directory action, and if so whether that action is recursion:
/// `-r`/`--recursive` and `-R`/`--dereference-recursive` recurse, and `-d`/`--directories`
/// recurses for `recurse` and not for `read` or `skip`. grep keeps the last one: `-r -d read`
/// reads a directory operand as a file, and `-d read -r` walks it. grep also takes any prefix
/// that names one action alone, so `rec` is `recurse` and `re` is an error.
///
/// Recursion is not a filename request: it only makes the prefix the default, and an explicit
/// `-h` still wins whichever side of it the recursion flag is typed on (see [`wants_show_file`]
/// for when it counts). ripgrep has none of these spellings (`-r` is `--replace` and `-d` is
/// `--max-depth`, see [`RG_FLAGS`]), so an rg token never sets it. `token` is read with
/// `engine`'s grammar ([`tokenize_search_args`]).
// test-visible: private in Rust
std::optional<bool> recursion_set_by(Engine engine, const Token& token,
                                     std::span<const Token> tokens);

/// True for `-n`/`--line-number` (identical meaning for both engines).
// test-visible: private in Rust
bool is_show_line_on_token(const Token& token);

/// True for `--no-filename` and its short spelling, grep's `-h` and rg's `-I` (negates
/// [`is_show_file_token`]). RTK forces `-H` so it can parse the output, so the user's request
/// has to be honoured at display time instead -- leaving it in the engine command would defeat
/// RTK's own parse and force a second run. `token` is read with `engine`'s grammar
/// ([`tokenize_search_args`]).
// test-visible: private in Rust
bool is_show_file_off_token(Engine engine, const Token& token);

/// True for `-N`/`--no-line-number` (negates [`is_show_line_on_token`]). ripgrep-only: GNU grep
/// has neither spelling and exits 2 on both, so its grammar does not declare them and
/// recognising them there would swallow a flag the engine itself refuses. `token` is read with
/// `engine`'s grammar ([`tokenize_search_args`]).
// test-visible: private in Rust
bool is_show_line_off_token(Engine engine, const Token& token);

/// True for a context-window flag: `-A`/`-B`/`-C`, their long forms, or -- grep only -- the
/// `-NUM` shorthand for `--context=NUM` (the tokenizer keeps that digit run as one `Short`
/// token). ripgrep has no `-NUM`; its `-0` is `--null`, so reading a digit as context there
/// changes the output shape for a flag that has nothing to do with context.
// test-visible: private in Rust
bool is_context_token(Engine engine, const Token& token);

// test-visible: private in Rust
std::string clean_line(std::string_view line, size_t max_len, const rtk::Regex* context_re,
                       std::string_view pattern);

// test-visible: private in Rust
std::string compact_path(std::string_view path);

}  // namespace detail

/// True when the command's only shape flag is a file list -- `-l`/`--files-with-matches`,
/// `--files-without-match` (with grep's `-L`), or rg's `--files` -- so every stdout line is one
/// plain path and [`detail::fold_path_prefix`] applies. Any other shape flag changes the line
/// (`-c` appends `:count`, `-Z`/`--null` joins with NUL, `--json` wraps it) or removes it
/// (`-q`), so the list is left verbatim.
///
/// `pub(crate)` in Rust, and generic over `T: AsRef<str>`: the one in-tree caller
/// (`discover/registry.cpp`) passes a `std::vector<std::string>`, so the body is in the `.cpp`
/// for that type.
bool is_bare_file_list(Engine engine, const std::vector<std::string>& args);

/// Rust's `run`, the entry `rtk grep` and `rtk rg` call.
rtk::Result<int32_t> run(Engine engine, size_t max_line_len, size_t max_results, bool context_only,
                         const std::vector<std::string>& args, uint8_t verbose);

#ifdef RTK_TEST
/// Test-only convenience wrapper; the production call site gets this from the
/// `has_format_flag` extract_pattern_path already returns, computed in the same token pass
/// instead of tokenizing the reconstructed `flags` strings a second time.
///
/// `#[cfg(test)]` in Rust, hence `#ifdef RTK_TEST`.
template <typename T>
bool has_format_flag(Engine engine, const std::vector<T>& extra_args) {
  // The module's shared tokenizer, so a value-taking flag's value (e.g. `-e --json`, where
  // "--json" is -e's pattern, not the real --json flag) is classified exactly as
  // extract_pattern_path classifies it.
  const std::vector<Token> tokens =
      detail::tokenize_search_args(std::span<const T>(extra_args), engine);
  for (const Token& t : tokens) {
    if (detail::is_format_flag_token(engine, t)) return true;
  }
  return false;
}
#endif

}  // namespace rtk::cmds::system::search
