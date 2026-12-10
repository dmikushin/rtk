// Filters golangci-lint output, grouping issues by rule.
//
// Mapping notes:
//  * `Flag::long(..)` is `Flag::long_(..)` (a C++ keyword), as everywhere in this tree.
//  * Every `&'static [Flag]` is a `std::span<const Flag>` over a named `constexpr` array: a
//    span cannot be built from a braced list (the array would die at the end of the
//    initializer). Where Rust writes `&global_flags(..)`, a borrow of a promoted constant
//    temporary, the array gets a `_STORAGE` name beside the span.
//  * `GLOBAL_FLAGS`, `GLOBAL_GRAMMAR`, `RUN_FLAGS`, `OUT_FORMAT`, `OUTPUT_JSON_PATH`,
//    `OUTPUT_PATH_FLAGS`, `RUN_GRAMMAR`, `RunInvocation` and `Invocation` are private in Rust;
//    this file's test module reaches all of them through `use super::*`, so they are in
//    `namespace detail`. They also have to be here rather than in the `.cpp`: `RUN_GRAMMAR` and
//    `GLOBAL_GRAMMAR` are `constexpr`, and a `constexpr` grammar cannot be named across
//    translation units. `GLOBAL_FLAGS_CLAIMING_DASH_DASH` is `pub(crate)` and `discover` reads
//    it, so it stays in the module namespace.
//  * `struct Position`, `Issue` and `GolangciOutput` are `#[derive(Deserialize)]` and private;
//    nothing outside the `.cpp` names them, so they stay there with their `from_json` bodies.
//  * `enum Invocation` carries data, so it is a tagged class holding a `std::variant` of structs
//    named after the variants (the form `discover/registry.hpp` uses). Each variant struct
//    converts implicitly, so `Invocation::Passthrough{}` stands wherever the Rust variant does.
//  * `#[derive(PartialEq, Eq)]` on the two structs becomes a defaulted `operator==`.
//  * `run_filtered`, `run_passthrough` and `format_command` are private and no test reaches
//    them: they are in the `.cpp`'s anonymous namespace.
#pragma once

#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::cmds::go::golangci_cmd {

using rtk::core::arg_tokenizer::Flag;
using rtk::core::arg_tokenizer::ValueSpec;

/// `--flag=v` or `--flag v`: every long flag below.
inline constexpr ValueSpec VALUE = ValueSpec::value();

/// Like [`VALUE`], but the short spelling takes a separate value only when it is the whole
/// argument: every short flag below.
inline constexpr ValueSpec SOLO = ValueSpec::solo_only();

/// Rust: `const fn global_flags(value: ValueSpec, solo: ValueSpec) -> [Flag; 5]` — the names
/// of golangci-lint's global flags, given how their values are read.
///
/// A `const fn` returning an array is an ordinary `constexpr` function here; its result is
/// held by the two tables below rather than being spelled out twice.
constexpr std::array<Flag, 5> global_flags(ValueSpec value, ValueSpec solo) {
  return {
      Flag::long_("color").takes(value),
      Flag::pair("c", "config").takes(solo),
      Flag::long_("cpu-profile-path").takes(value),
      Flag::long_("mem-profile-path").takes(value),
      Flag::long_("trace-path").takes(value),
  };
}

/// [`GLOBAL_FLAGS`] with every value also able to be a literal `--`: cobra reads `--config --` as
/// the config path `--`, not as the end of options (2.13.1: "can't read viper config: open --").
/// `discover` reads a command line this way; the names stay in [`global_flags`].
///
/// Rust writes `&global_flags(..)`, a borrow of a constant-promoted temporary; C++ needs the
/// array to have a name, so it is `GLOBAL_FLAGS_CLAIMING_DASH_DASH_STORAGE` and the table is the
/// span over it, as every `&[Flag]` in `arg_tokenizer` is.
inline constexpr auto GLOBAL_FLAGS_CLAIMING_DASH_DASH_STORAGE =
    global_flags(VALUE.claiming_dash_dash(), SOLO.claiming_dash_dash());
inline constexpr std::span<const Flag> GLOBAL_FLAGS_CLAIMING_DASH_DASH =
    GLOBAL_FLAGS_CLAIMING_DASH_DASH_STORAGE;

namespace detail {

/// golangci-lint's *global* flags: the value-taking flags accepted before a subcommand. `-c`
/// is `--config`'s shorthand; this list is wider than `--help`'s "Global Flags" section, which
/// omits several of these.
///
/// Solo-only, like every short flag here: Cobra does not let a value-taking shorthand sit
/// inside a cluster (`golangci-lint -vc foo.yml run` is "unknown shorthand flag: 'c' in -c",
/// verified against 2.13.1). Reading one as value-taking there swallowed the next token --
/// `-Egosec run` lost `run`, and with it the subcommand detection this list exists for.
// test-visible: private in Rust
inline constexpr auto GLOBAL_FLAGS_STORAGE = global_flags(VALUE, SOLO);
// test-visible: private in Rust
inline constexpr std::span<const Flag> GLOBAL_FLAGS = GLOBAL_FLAGS_STORAGE;

/// One named array per `&[..]` of a grammar's `&[&[Flag]]` (`arg_tokenizer` takes no braced
/// list).
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::FlagTable GLOBAL_TABLES[] = {GLOBAL_FLAGS};

// test-visible: private in Rust
/// golangci-lint's grammar before a subcommand.
inline constexpr rtk::core::arg_tokenizer::Grammar GLOBAL_GRAMMAR =
    rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix,
                                            GLOBAL_TABLES);

// test-visible: private in Rust
/// v1-only legacy flag (golangci-lint 2.x's --help no longer lists it, replaced by
/// output.json.path/etc.), kept for v1 installs since [`has_output_flag`] checks for it.
inline constexpr Flag OUT_FORMAT = Flag::long_("out-format").takes(VALUE);

// test-visible: private in Rust
/// The json sink, the one RTK itself injects.
inline constexpr Flag OUTPUT_JSON_PATH = Flag::long_("output.json.path").takes(VALUE);

// test-visible: private in Rust
/// The nine `--output.<format>.path` sinks golangci-lint 2.x accepts, enumerated rather than
/// pattern-matched: `starts_with("output.")` would also swallow spellings golangci rejects.
/// One table, listed by [`RUN_GRAMMAR`] and asked about by the collision check, so the two cannot
/// drift apart.
inline constexpr Flag OUTPUT_PATH_FLAGS[] = {
    Flag::long_("output.checkstyle.path").takes(VALUE),
    Flag::long_("output.code-climate.path").takes(VALUE),
    Flag::long_("output.html.path").takes(VALUE),
    OUTPUT_JSON_PATH,
    Flag::long_("output.junit-xml.path").takes(VALUE),
    Flag::long_("output.sarif.path").takes(VALUE),
    Flag::long_("output.tab.path").takes(VALUE),
    Flag::long_("output.teamcity.path").takes(VALUE),
    Flag::long_("output.text.path").takes(VALUE),
};

// test-visible: private in Rust
/// The `run` subcommand's own flags -- a wider list than [`GLOBAL_FLAGS`], which is scoped to
/// the flags valid before a subcommand. Missing an entry here risks a value like
/// `--path-prefix --out-format` tokenizing as its own flag and being misdetected by
/// [`has_output_flag`].
inline constexpr Flag RUN_FLAGS[] = {
    Flag::long_("build-tags").takes(VALUE),
    Flag::pair("j", "concurrency").takes(SOLO),
    Flag::long_("default").takes(VALUE),
    Flag::pair("D", "disable").takes(SOLO),
    Flag::pair("E", "enable").takes(SOLO),
    Flag::long_("enable-only").takes(VALUE),
    Flag::long_("issues-exit-code").takes(VALUE),
    Flag::long_("max-issues-per-linter").takes(VALUE),
    Flag::long_("max-same-issues").takes(VALUE),
    Flag::long_("modules-download-mode").takes(VALUE),
    Flag::long_("new-from-merge-base").takes(VALUE),
    Flag::long_("new-from-patch").takes(VALUE),
    Flag::long_("new-from-rev").takes(VALUE),
    OUT_FORMAT,
    Flag::long_("path-mode").takes(VALUE),
    Flag::long_("path-prefix").takes(VALUE),
    // Deprecated in 2.x but still value-taking there ("flag needs an argument"), and current in
    // the 1.x installs run_filtered still supports.
    Flag::long_("deadline").takes(VALUE),
    // `-e`/`-p` are 1.x's --exclude/--presets; 2.x rejects them outright either way.
    Flag::pair("e", "exclude").takes(SOLO),
    Flag::pair("p", "presets").takes(SOLO),
    Flag::long_("skip-dirs").takes(VALUE),
    Flag::long_("skip-files").takes(VALUE),
    Flag::long_("timeout").takes(VALUE),
};

// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::FlagTable RUN_TABLES[] = {GLOBAL_FLAGS,
                                                                     OUTPUT_PATH_FLAGS,
                                                                     RUN_FLAGS};

// test-visible: private in Rust
/// The `run` subcommand's grammar. Every flag valid before `run` stays valid after it, so `run`
/// lists the global table next to its own, the way any subcommand after which its parent's
/// flags stay valid shares them (`src/core/README.md`). Grammars that merely intersect get a
/// table each.
inline constexpr rtk::core::arg_tokenizer::Grammar RUN_GRAMMAR =
    rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix, RUN_TABLES);

// test-visible: private in Rust
// #[derive(Debug, PartialEq, Eq)]
struct RunInvocation {
  std::vector<std::string> global_args;
  std::vector<std::string> run_args;

  bool operator==(const RunInvocation&) const = default;
};

// test-visible: private in Rust
/// `#[derive(Debug, PartialEq, Eq)] enum Invocation { FilteredRun(RunInvocation), Passthrough }`
/// — an enum with data, so a tagged class over a `std::variant` of structs named after the
/// variants.
class Invocation {
 public:
  struct FilteredRun {
    RunInvocation invocation;

    bool operator==(const FilteredRun&) const = default;
  };
  struct Passthrough {
    bool operator==(const Passthrough&) const = default;
  };

  using Value = std::variant<FilteredRun, Passthrough>;

  Invocation(FilteredRun v) : value(std::move(v)) {}  // NOLINT: FilteredRun(..)
  Invocation(Passthrough v) : value(std::move(v)) {}  // NOLINT: Passthrough

  /// `if let Invocation::FilteredRun(invocation) = ..`
  const FilteredRun* filtered_run() const { return std::get_if<FilteredRun>(&value); }
  /// `if let Invocation::Passthrough = ..`
  const Passthrough* passthrough() const { return std::get_if<Passthrough>(&value); }

  Value value;

  /// `#[derive(PartialEq)]`. A free function rather than a member so that a bare variant
  /// (`Invocation::Passthrough{}`) converts on either side.
  friend bool operator==(const Invocation&, const Invocation&) = default;
};

// test-visible: private in Rust
Invocation classify_invocation(const std::vector<std::string>& args);

// test-visible: private in Rust
/// Finds the index in `args` of the first non-flag token, stopping (and returning `None`)
/// entirely at `--` or at a non-flag token that isn't a recognized subcommand — mirroring
/// golangci-lint's own arg parsing just enough to locate `run`, not fully replicate it.
std::optional<size_t> find_subcommand_index(const std::vector<std::string>& args);

// test-visible: private in Rust
std::vector<std::string> build_filtered_args(const RunInvocation& invocation, uint32_t version);

// test-visible: private in Rust
/// True when RTK's own `--output.json.path stdout` would collide with what the user asked for:
/// they already configured the json sink (whatever its destination -- golangci takes one path
/// per format), or they directed some other format at stdout, where two reports would
/// interleave and the json parse would choke on whichever landed first. A *file* sink for some
/// other format takes nothing away from stdout, so RTK still injects there or it is left with
/// nothing to parse.
bool has_output_flag(const std::vector<std::string>& args);

// test-visible: private in Rust
/// Compact file path (remove common prefixes)
std::string compact_path(std::string_view path);

}  // namespace detail

/// Parse major version number from `golangci-lint --version` output.
/// Returns 1 on any failure (safe fallback — v1 behaviour).
uint32_t parse_major_version(std::string_view version_output);

/// Run `golangci-lint --version` and return the major version number.
/// Returns 1 on any failure.
uint32_t detect_major_version();

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// Filter golangci-lint JSON output - group by linter and file
std::string filter_golangci_json(std::string_view output, uint32_t version);

}  // namespace rtk::cmds::go::golangci_cmd
