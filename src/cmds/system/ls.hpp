//! Filters directory listings into a compact tree format.
#pragma once

#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rtk::cmds::system::ls {

using rtk::core::arg_tokenizer::Dialect;
using rtk::core::arg_tokenizer::Flag;
using rtk::core::arg_tokenizer::Grammar;
using rtk::core::arg_tokenizer::Token;
using rtk::core::arg_tokenizer::TokenKind;
using rtk::core::arg_tokenizer::ValueSpec;

namespace detail {

// test-visible: private in Rust
/// Matches the date+time portion in `ls -la` output, which serves as a
/// stable anchor regardless of owner/group column width.
/// E.g.: " Mar 31 16:18 " or " Dec 25  2024 "
const rtk::Regex& LS_DATE_RE();

/// A `[=WHEN]` option's value: attached only, since real `ls --color always` lists a file
/// named `always` rather than reading it as the value.
inline constexpr ValueSpec WHEN = ValueSpec::attached_only();

/// A mandatory value, which claims a literal `--` as its value, as `ls -I -- -al` does.
inline constexpr ValueSpec MANDATORY = ValueSpec::value().claiming_dash_dash();

inline constexpr Flag ALL = Flag::long_("all");
inline constexpr Flag ALMOST_ALL = Flag::long_("almost-all");
inline constexpr Flag FORMAT = Flag::long_("format").takes(MANDATORY);
inline constexpr Flag FULL_TIME = Flag::long_("full-time");
inline constexpr Flag HUMAN_READABLE = Flag::long_("human-readable");
/// `-n`'s long spelling: a long listing with numeric owner and group.
inline constexpr Flag NUMERIC_UID_GID = Flag::long_("numeric-uid-gid");
inline constexpr Flag SI = Flag::long_("si");

// test-visible: private in Rust
/// Every long option GNU ls accepts, transcribed from its own `--help`. Needed in full, not
/// just the value-taking ones: ls resolves unambiguous abbreviations (`--sor time` sorts by
/// time), and an abbreviation is only unambiguous against the whole set. Both flavours share it:
/// they differ in their short options.
inline constexpr Flag LONG_FLAGS[] = {
    ALL,
    ALMOST_ALL,
    Flag::long_("author"),
    Flag::long_("block-size").takes(MANDATORY),
    Flag::long_("classify").takes(WHEN),
    Flag::long_("color").takes(WHEN),
    Flag::long_("context"),
    Flag::long_("dereference"),
    Flag::long_("dereference-command-line"),
    Flag::long_("dereference-command-line-symlink-to-dir"),
    Flag::long_("directory"),
    Flag::long_("dired"),
    Flag::long_("escape"),
    Flag::long_("file-type"),
    FORMAT,
    FULL_TIME,
    Flag::long_("group-directories-first"),
    Flag::long_("help"),
    Flag::long_("hide").takes(MANDATORY),
    Flag::long_("hide-control-chars"),
    HUMAN_READABLE,
    Flag::long_("hyperlink").takes(WHEN),
    Flag::long_("ignore").takes(MANDATORY),
    Flag::long_("ignore-backups"),
    Flag::long_("indicator-style").takes(MANDATORY),
    Flag::long_("inode"),
    Flag::long_("kibibytes"),
    Flag::long_("literal"),
    Flag::long_("no-group"),
    NUMERIC_UID_GID,
    Flag::long_("quote-name"),
    Flag::long_("quoting-style").takes(MANDATORY),
    Flag::long_("recursive"),
    Flag::long_("reverse"),
    Flag::long_("show-control-chars"),
    SI,
    Flag::long_("size"),
    Flag::long_("sort").takes(MANDATORY),
    Flag::long_("tabsize").takes(MANDATORY),
    Flag::long_("time").takes(MANDATORY),
    Flag::long_("time-style").takes(MANDATORY),
    Flag::long_("version"),
    Flag::long_("width").takes(MANDATORY),
    Flag::long_("zero"),
};

// test-visible: private in Rust
/// Every word GNU ls accepts for `--format=WORD`. ls resolves an unambiguous abbreviation of a
/// *value* the same way it does an option name, so `--format=lon` is still a long listing.
inline constexpr std::string_view FORMAT_WORDS[] = {
    "across", "commas", "horizontal", "long", "single-column", "verbose", "vertical",
};

// test-visible: private in Rust
/// The entry of `candidates` that `name` abbreviates. `None` when it matches nothing or is
/// ambiguous (`--ign` spans `--ignore` and `--ignore-backups`, `--format=ver` spans `verbose`
/// and `vertical`), both of which real ls rejects. An exact match wins outright, so `--ignore`
/// is not ambiguous with itself.
std::optional<std::string_view> resolve_abbrev(const std::vector<std::string_view>& candidates,
                                               std::string_view name);

// test-visible: private in Rust
/// Which `ls` the child process will be. The two disagree on short-option grammar outright:
/// GNU's `-I`/`-T`/`-w` take `--ignore`/`--tabsize`/`--width` values, while on BSD all three
/// are booleans and only `-D` takes one (a strftime format). Reading a BSD operand as a value
/// moves it ahead of the `--`, which BSD's non-permuting getopt then lists as a file.
//
// `#[derive(Debug, Clone, Copy, PartialEq, Eq)]`
enum class Flavor {
  Gnu,
  Bsd,
};

#ifdef __APPLE__
inline constexpr Flavor HOST_FLAVOR = Flavor::Bsd;
#else
inline constexpr Flavor HOST_FLAVOR = Flavor::Gnu;
#endif

// test-visible: private in Rust
/// GNU ls reads its options with `getopt_long`: short flags cluster, and a long one may be
/// abbreviated to any prefix that names it alone.
inline constexpr Dialect LS_DIALECT{rtk::core::arg_tokenizer::SingleDash::Cluster,
                                    rtk::core::arg_tokenizer::Attach::Equals,
                                    rtk::core::arg_tokenizer::DashDashRole::EndsOptions,
                                    rtk::core::arg_tokenizer::NameCase::Sensitive,
                                    false,
                                    rtk::core::arg_tokenizer::Abbreviation::UniquePrefix};

// test-visible: private in Rust
/// GNU ls's short options that take a value: `-I`, `-T` and `-w` take `--ignore`/`--tabsize`/
/// `--width` values.
inline constexpr Flag GNU_SHORT[] = {
    Flag::short_("I").takes(MANDATORY),
    Flag::short_("T").takes(MANDATORY),
    Flag::short_("w").takes(MANDATORY),
};

// test-visible: private in Rust
/// FreeBSD/macOS `ls(1)`: `-I`/`-T`/`-w` are booleans there, and only `-D` takes a value (a
/// strftime format).
inline constexpr Flag BSD_SHORT[] = {Flag::short_("D").takes(MANDATORY)};

// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::FlagTable GNU_TABLES[] = {GNU_SHORT, LONG_FLAGS};
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::FlagTable BSD_TABLES[] = {BSD_SHORT, LONG_FLAGS};
// test-visible: private in Rust
inline constexpr Grammar GNU_GRAMMAR =
    Grammar::new_(LS_DIALECT, GNU_TABLES);
// test-visible: private in Rust
inline constexpr Grammar BSD_GRAMMAR =
    Grammar::new_(LS_DIALECT, BSD_TABLES);

// test-visible: private in Rust
/// The grammar of the `ls` the child process will be.
const Grammar& grammar(Flavor flavor);

// test-visible: private in Rust
/// True if `token` is a short flag spelled as exactly one of `letters` — never a digit run
/// like `-20`, which is one token carrying the whole number.
bool is_short_in(const Token& token, const std::vector<char32_t>& letters);

// test-visible: private in Rust
/// `-a`/`--all` and `-A`/`--almost-all` both make ls print dotfiles;
/// in either case RTK must show everything the child listed.
bool shows_dotfiles(const std::vector<Token>& tokens);

// test-visible: private in Rust
/// What the user's arguments ask for: how to render the listing, and the argv to hand the
/// child `ls`.
struct LsPlan {
  bool show_all = false;
  bool show_long = false;
  std::vector<std::string> child_args;

  bool operator==(const LsPlan&) const = default;
};

// test-visible: private in Rust
LsPlan plan(const std::vector<std::string>& args);

// test-visible: private in Rust
LsPlan plan_for(const std::vector<std::string>& args, Flavor flavor);

// test-visible: private in Rust
/// The index of a trailing flag left without the value it requires, if any. Such a flag can only
/// be the user's very last argument — anything after it would have been consumed as its value —
/// so no positional before it can have been `--`-protected.
std::optional<size_t> dangling_value_flag(const std::vector<Token>& tokens);

// test-visible: private in Rust
/// Rebuilds the user's options as argv for the child `ls`, re-attaching every flag's value to
/// the flag rather than letting it drift into the path list.
std::vector<std::string> build_child_args(const std::vector<Token>& tokens);

// test-visible: private in Rust
std::optional<std::pair<std::string, bool>> native_listing(const std::vector<std::string>& args);

// test-visible: private in Rust
std::string render(std::string_view raw, std::optional<std::string_view> native, bool show_all,
                   bool show_long, uint8_t verbose);

// test-visible: private in Rust
/// Build the recovery hint for entries dropped from the listing —
/// truncated past the display cap and/or RTK-filtered noise.
///
/// Standard RTK pattern: a truncation note plus a one-shot command to
/// retrieve the remaining. The tee file contains ONLY the dropped
/// entries (truncated first, then filtered), so `tail -n +1` (whole
/// file) retrieves nothing the agent has already seen.
std::optional<std::string> hidden_hint(const std::vector<std::string>& truncated,
                                      const std::vector<std::string>& filtered);

// test-visible: private in Rust
/// Format bytes into human-readable size
std::string human_size(uint64_t bytes);

// test-visible: private in Rust
/// Parse a single `ls -la` line, returning `(file_type_char, perms, size, name)`.
///
/// `perms` is the raw 10-char string from ls (e.g. `-rw-r--r--`); use
/// [`perms_to_octal`] to render it.
///
/// Uses the date field as a stable anchor — the date format in `ls -la` is
/// always three tokens (`Mon DD HH:MM` or `Mon DD  YYYY`), so we locate it
/// with a regex, then extract size (rightmost number before the date) and
/// filename (everything after the date). This handles owner/group names that
/// contain spaces, which break the old fixed-column approach.
std::optional<std::tuple<char, std::string, uint64_t, std::string>> parse_ls_line(
    std::string_view line);

// test-visible: private in Rust
/// Returns true if the line represents a . or .. directory entry.
///
/// POSIX.1-2017 (IEEE Std 1003.1) specifies that each directory contains
/// entries for "." (the directory itself) and ".." (its parent). These entries
/// always appear in `ls -la` output and are skipped during parsing since they
/// carry no meaningful content for token reduction.
bool is_dotdir(std::string_view line);

// test-visible: private in Rust
/// Convert an `ls`-style permission string (e.g. `-rw-r--r--`, `drwxr-xr-x`,
/// `-rwsr-xr-t`) into octal notation (e.g. `644`, `755`, `4755`).
///
/// Returns `None` if the input does not look like a permission field.
/// Special bits (setuid/setgid/sticky) are encoded as a leading 4th digit when
/// any are set; otherwise we emit a 3-digit value to stay compact.
std::optional<std::string> perms_to_octal(std::string_view perms);

// test-visible: private in Rust
/// What `compact_ls` returns, as one struct: Rust's tuple
/// `(String, usize, Vec<String>, Vec<String>)`.
struct CompactLs {
  std::string entries;
  size_t parsed_count = 0;
  std::vector<std::string> truncated;
  std::vector<std::string> filtered;
};

// test-visible: private in Rust
/// Parse ls -la output into compact format.
///
/// Without `show_long`:
///   name/        (dirs)
///   name         (files)
///
/// With `show_long` (user passed `-l`):
///   755  name/        (dirs)
///   644  name  size   (files)
///
/// Returns (entries, parsed_count, truncated, filtered) so caller can emit
/// a recovery hint when anything was dropped.
/// parsed_count tracks how many non-header lines were successfully parsed.
/// truncated holds compact lines beyond the CAP_INVENTORY display cap.
/// filtered holds the display name of each entry RTK removed from view
/// (noise dirs without -a/-A as `name/`, plus raw unparsable non-dotdir
/// lines).
/// If parsed_count == 0 but raw had content, caller should fall back to raw output.
CompactLs compact_ls(std::string_view raw, bool show_all, bool show_long);

}  // namespace detail

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

}  // namespace rtk::cmds::system::ls
