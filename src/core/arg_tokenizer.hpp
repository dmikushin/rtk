// Shared tokenizer for re-classifying an already-`--`-restored passthrough args slice
// (see [`crate::core::args_utils::restore_double_dash`]) into flags, their values, and
// positionals, matching the GNU/POSIX-ish conventions used by git, cargo, rg, and friends.
// Each tool declares its flag grammar once, as [`Grammar`] data (which flags take a value, and
// how), and [`tokenize_grammar`] does the token-walking around it.
//
// Not merged with `restore_double_dash`: `Token` borrows straight from `args` (a
// `std::string_view`), so tokenizing an owned `std::vector<std::string>` built *inside* this
// module would tie every `Token` to a value dropped when the function returns.
//
// C++ mapping notes
// -----------------
//  * `&'static [Flag]` / `&'static [&'static [Flag]]` are `std::span<const Flag>` /
//    `std::span<const FlagTable>`. A span over a `constexpr` array is itself a constant
//    expression, so every grammar a filter declares is `inline constexpr`, exactly as the Rust
//    `const` was. `std::span` cannot be built from a braced list (the array would die at the end
//    of the initializer) and does not deduce from a `std::vector`, so every table, table list
//    and atomic name list a filter writes carries a name — see the example above [`Grammar`].
//  * `Token<'a>` borrows `text: &'a str`; the C++ token holds `std::string_view`, and the
//    `args` it was read from must outlive it, as in Rust.
//  * Declaration order is C++'s, not Rust's: a by-value parameter or member needs a complete
//    type, so `detail::Declared` is spelled out ahead of `Token` (Rust declares it after) and
//    `Flag::is_spelled`/`has_long_prefix` take a `Dialect` by `const&` although Rust takes it by
//    value. Everything else keeps the Rust order.
//  * `TokenKind`/`SingleDash`/`Attach`/`DashDashRole`/`NameCase`/`Abbreviation` carry no data,
//    so they are `enum class`; `Attachment` does, so it is a `std::variant` of structs named
//    after its variants (the form `discover/registry.hpp` uses), and so is the private
//    `detail::Spelling`, which `Flag` holds by value.
//  * Items private in Rust stay in the `.cpp` unless the header needs them: `Declared` and
//    `Spelling` (members of `Token` and `Flag`), `Attachment::whole_argument` and
//    `ValueSpec::is_solo_only` (called from the `constexpr` `Flag::takes` defined here), and the
//    three the test module reaches (`STRUCTURAL`, `Grammar`'s fields,
//    `spelling_declared_twice`) — which live in `namespace detail` with a `// test-visible`
//    note. Everything else private (`Scanner`, `FlagPrefix`, `split_attached`,
//    `flag_name_matches`, `name_begins_with`, `is_long_named`, `is_double_dash_flag`) is in the
//    `.cpp`'s anonymous namespace.
//  * `std::span` has no `operator==` before C++26, so the places where Rust derives a slice
//    comparison (`detail::Spelling::Atomic`, `TakesValueRow`) write it out element-wise.
//  * `Declared` compares by address, as Rust's `std::ptr::eq` does. `Grammar`'s derived
//    comparison, by contrast, is by value: Rust compares the flags themselves.
//  * A `panic!` reached from a `const fn` inside a `const`/`static` initializer is a compile
//    error in Rust. In C++ the `constexpr` constructors below `throw` when
//    `std::is_constant_evaluated()` (a compile error inside constant evaluation) and call
//    `rtk::panic` otherwise.
//  * `pub(crate)` items reached only by other files' test modules (`TakesValueRow`,
//    `assert_takes_value_table`) are `#ifdef RTK_TEST`, as is `Grammar::takes_value`, which
//    Rust itself gates on `#[cfg(test)]`.
#pragma once

#include "compat/result.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::core::arg_tokenizer {

// Spelled out below, in the Rust file's order. C++ needs them named first: `Token` holds a
// `const Flag*`, the free functions take a `Grammar`, and a few helpers take a `Dialect`.
struct Flag;
struct Dialect;
struct Grammar;
struct ValueSpec;

/// What kind of unit a [`Token`] represents.
///
/// `#[derive(Debug, Clone, Copy, PartialEq, Eq)]`: a scoped enum is copyable and comparable by
/// default in C++.
enum class TokenKind {
  /// The literal `--` separator. Emitted exactly once, for the first `--` encountered. What it
  /// does to the arguments after it is the dialect's [`DashDashRole`] axis.
  DashDash,
  /// `--name` (see `Token::text` for the name, without the leading `--`).
  Long,
  /// A positional/value token — either free-standing or consumed by a preceding `Long`/`Short`
  /// as its separate-token value (see `Token::linked`).
  Positional,
  /// One character of a `-x` / `-xyz` short-option cluster (see `Token::text`, without the
  /// leading `-`). A run of only digits (`-20`) is a widely-used shorthand for a numeric
  /// value in its own right (git log/head/tail's `-N` count) rather than a cluster of
  /// per-digit boolean flags, so it is kept as one `Short` token with the whole digit run as
  /// `text`.
  Short,
};

/// `#[derive(Debug)]` on [`TokenKind`], i.e. `format!("{:?}", kind)`: the bare variant name.
/// Printed by the assertion messages of `assert_takes_value_table` and of this module's tests
/// (`"{kind:?} {name:?} declared"`), which is why the derivation is spelled out at all.
std::string to_string_debug(TokenKind kind);

/// One flag table, as a grammar lists it: `&'static [Flag]` in Rust.
using FlagTable = std::span<const Flag>;

namespace detail {

/// A grammar's flag tables as a [`Token`] keeps them. Its `Debug` leaves the tables out, so a
/// printed token stays one line.
///
/// Private in Rust (`struct Declared`), and spelled out ahead of [`Token`] because a by-value
/// member needs a complete type (Rust declares it after, which its borrow checker does not mind).
struct Declared {
  /// Rust's `Declared(&'static [&'static [Flag]])`.
  std::span<const FlagTable> tables;

  /// Tables compare by address: every token of one [`tokenize_grammar`] call holds the same one.
  /// Tokens of two calls compare equal only when their grammars' tables share an address, which
  /// Rust does not promise for two uses of one `const`.
  constexpr bool operator==(const Declared& other) const {
    return tables.data() == other.tables.data();
  }
  constexpr bool operator!=(const Declared& other) const { return !(*this == other); }

  /// `impl std::fmt::Debug`: the line `Declared(..)`.
  std::string to_string_debug() const;

  /// Panics, in a debug build, unless `flag` is declared in these tables exactly as given. A
  /// flag a grammar does not declare, or a copy that differs from the declaration in one
  /// field, can never be a token's flag; asking a token about one is a caller's mistake that
  /// would otherwise read as a plain `false`. Private in Rust, reached by [`Token::is`] and
  /// [`Token::is_one_of`].
  void assert_declares(const Flag& flag) const;
};

}  // namespace detail

/// One classified unit of an args slice, as produced by [`tokenize`].
///
/// `#[derive(Debug, Clone, Copy, PartialEq, Eq)]`; equality includes `declared`, which compares
/// by address.
struct Token {
  TokenKind kind = TokenKind::Positional;
  /// Flag name without leading dash(es) for `Long`/`Short`; raw text for `Positional`; empty
  /// for `DashDash`.
  std::string_view text;
  /// Value attached directly to this token: `--flag=value`, or the trailing remainder of a
  /// short cluster (`-A3` → `Short` "A" with `attached: Some("3")`).
  std::optional<std::string_view> attached;
  /// For `Long`/`Short`: index into the returned vector of the `Positional` token consumed as
  /// this flag's separate-token value (only set when the grammar gives this flag a separate
  /// value and there was no attached value). For a consumed `Positional`: index of the flag
  /// token that owns it. `None` for a free-standing positional, an unconsumed flag, or
  /// `DashDash`.
  std::optional<size_t> linked;
  /// Index into the original `args` slice this token was produced from. Every `Short` token
  /// from the same `-xyz` cluster shares one `source_index` (they came from one arg); a
  /// consumed separate-token value always has its own, since it's a distinct arg. Lets a
  /// caller that needs to rebuild exact per-arg boundaries (e.g. whether `-r`/`-n` were typed
  /// as one cluster or two separate flags) do so without re-scanning `args` itself.
  size_t source_index = 0;
  /// True if a `Long` token was written with a literal `--` prefix, as opposed to `-flag` or
  /// `/flag` (which tokenize uniformly as `Long` under [`SingleDash::Atomic`], but are *not*
  /// uniformly valid dotnet CLI syntax — see [`has_flag`] vs [`has_double_dash_flag`]). Also
  /// true for `-flag` under [`SingleDash::AtomicAliasingLong`], where the two spellings are
  /// one flag. Always `false` for `Short`/`Positional`/`DashDash`.
  bool double_dash = false;
  /// True for the `/flag` spelling (dialects with `slash_flags`), which is MSBuild's own switch
  /// syntax rather than dotnet's CLI syntax -- `/l:` is MSBuild's logger-assembly switch, not
  /// dotnet's `-l`/`--logger`. Always `false` otherwise.
  bool slash = false;
  /// For `Long`/`Short`: the flag this token is in the grammar that read it
  /// ([`Grammar::flag`]), looked up once while tokenizing, so every question asked about the
  /// token ([`Token::is`], [`Token::is_one_of`]) compares against it rather than searching the
  /// grammar again. `nullptr` for an undeclared flag, for every token [`tokenize`] produces,
  /// and for `Positional`/`DashDash`. Read through [`Token::flag`].
  ///
  /// The Rust field is named `flag` and sits beside the `flag()` accessor; C++ cannot have a
  /// data member and a member function of one name, so the field is `flag_ptr` and only the
  /// accessor keeps the Rust name. Private in Rust, as is `declared`.
  // test-visible: private in Rust
  const Flag* flag_ptr = nullptr;
  /// The flags of the grammar that read this token, which [`Token::is`] and
  /// [`Token::is_one_of`] hold each flag they are asked about to.
  // test-visible: private in Rust
  detail::Declared declared{};

  /// `#[derive(Debug)]`, as Rust renders one token:
  /// `Token { kind: Short, text: "v", attached: None, linked: None, source_index: 0,
  /// double_dash: false, slash: false, flag: Some(Flag { .. }), declared: Declared(..) }`.
  /// This module's tests print a whole vector of them on failure.
  std::string to_string_debug() const;

  constexpr bool operator==(const Token& other) const {
    return kind == other.kind && text == other.text && attached == other.attached &&
           linked == other.linked && source_index == other.source_index &&
           double_dash == other.double_dash && slash == other.slash &&
           flag_ptr == other.flag_ptr && declared == other.declared;
  }
  constexpr bool operator!=(const Token& other) const { return !(*this == other); }

  /// This token's value, whether attached (`--flag=value`, `-fvalue`) or consumed as a
  /// separate token (`--flag value`, `-f value`). `None` for a boolean flag, an unrecognized
  /// flag, or a non-flag token. `tokens` must be the same slice `self` came from.
  std::optional<std::string_view> value(std::span<const Token> tokens) const;

  /// True for a genuine free-standing positional: `Positional` kind, not itself consumed as
  /// some preceding flag's separate-token value (`Token::linked`).
  bool is_free_positional() const;

  /// Whether this token is `flag`, as the grammar that read it declares it. Flags compare by
  /// their spellings, which name one declaration per grammar (`assert_takes_value_table`
  /// rejects a spelling declared twice).
  ///
  /// `flag` must be declared in the grammar the token was read with, as given. A debug build
  /// panics on any other flag, whatever the token; a release build answers `false`, since no
  /// token of that grammar can be that flag. The caller keeps the two together: a predicate
  /// that asks for a flag only some grammars declare either takes tokens whose type names
  /// the grammar, or states which grammar its tokens are read with.
  bool is(const Flag& flag) const;

  /// Whether this token is one of `flags`, as the grammar that read it declares them. Every
  /// flag in `flags` must be declared in that grammar, checked as for [`Token::is`].
  /// A crate `const ... : &[Flag]` is a `constexpr Flag[]`, which converts to the span.
  bool is_one_of(std::span<const Flag> flags) const;

  /// The flag this token is, as the grammar that read it declares it: `None` for an
  /// undeclared flag and for a non-flag token. Made to be matched on, against the `const`s
  /// the grammar declares: Rust's
  /// `match token.flag() { Some(&PATCH) => .., Some(&STAT | &RAW) => .., _ => .. }` becomes
  /// `if (const Flag* f = token.flag()) { if (f == &PATCH) .. else if (f == &STAT || f == &RAW)
  /// .. }`.
  ///
  /// A pattern must be the very `const` the grammar declares. A pattern compares the whole
  /// [`Flag`], value spec included, where [`Token::is`] compares spellings only, so a copy
  /// that differs in one field never matches. A pattern also skips [`Token::is`]'s debug
  /// check that the flag is declared in the token's grammar: an arm naming a flag the
  /// grammar does not declare compiles, and never matches.
  const Flag* flag() const { return flag_ptr; }

  /// How this token takes its value: its declared flag's [`Flag::value`] for this spelling,
  /// `None` for a boolean or undeclared flag and for a non-flag token.
  ///
  /// Rust keeps this in `impl Token`; C++ defines it after [`Flag`], which it calls.
  std::optional<ValueSpec> value_spec() const;
};

/// True if `text` is a non-empty run of ASCII digits, e.g. a `Short` token's text for `-20`
/// (git/head/tail's `-N` count shorthand — see [`TokenKind::Short`]). Exposed so callers that
/// need to tell "this Short token is a digit-run flag" from "this Short token is a single
/// boolean-flag letter" don't re-derive the same predicate the tokenizer itself already used to
/// decide clustering.
bool is_digit_run(std::string_view text);

/// Index into `tokens` of the `--` boundary, if one was emitted (see [`TokenKind::DashDash`]).
/// `tokens[i].source_index` recovers its position in the original args slice, for a caller that
/// needs to insert/compare against raw arg indices rather than the token vec's own index.
std::optional<size_t> dashdash_index(std::span<const Token> tokens);

/// The tokens before the `--` boundary, or all of them when there is none. Every
/// [`DashDashRole`] except `EndsOptions` keeps classifying past `--`, so a lookup for the flags
/// the tool reads *globally* has to slice here first -- otherwise it reads what the user
/// forwarded to the test runner, or typed as a gradle task option, as if the tool had seen it
/// as a global flag.
std::span<const Token> before_dashdash(std::span<const Token> tokens);

/// Where RTK's own flags have to be spliced into `args`: before the user's `--`, since no
/// [`DashDashRole`] lets the tool read a *global* option past the boundary -- it is a pathspec,
/// an argument forwarded to another program, or a task's own option. `args_len` when there is
/// no boundary.
///
/// Takes the **whole** token vec, never a slice: `dashdash_index` on a slice whose `--` was
/// cut off reports "no boundary" and this returns `args_len`, which would splice RTK's flags
/// past the boundary -- the exact thing it exists to prevent.
size_t injection_point(std::span<const Token> tokens, size_t args_len);

/// True if `tokens` has a `--` boundary at all.
bool has_dashdash(std::span<const Token> tokens);

/// True if `name` appears as a `Long` token anywhere in `tokens`. Under [`Dialect::Msbuild`],
/// this matches `-flag`/`--flag`/`/flag` uniformly — correct only for legacy MSBuild.exe
/// passthrough switches (`nologo`, `bl`, `v`); see [`has_double_dash_flag`] for anything else.
///
/// `grammar` is the one `tokens` were read with, and the lookup reads its naming rules: `name`
/// matches a token's text exactly, or folding ASCII case under a [`NameCase::Folded`] dialect,
/// so `name` need not be declared; a switch that takes no value, like MSBuild's `bl`, has
/// nothing for a grammar to record. Under [`Abbreviation::UniquePrefix`] it also matches a
/// `Long` token that the grammar resolved by prefix to a flag spelled `name`, when the typed
/// text abbreviates `name` itself (`--alm` for `almost-all`): an atomic flag's other names
/// match only if the text abbreviates them too, and a whole spelling matches only itself. The
/// same holds for [`has_double_dash_flag`], [`double_dash_flag_value`] and
/// [`double_dash_flag_values`].
bool has_flag(std::span<const Token> tokens, const Grammar& grammar, std::string_view name);

/// Like [`double_dash_flag_value`], but only reports presence, not the value; only matches a
/// token written with a literal `--` prefix (`Token::double_dash`), not `-flag`/`/flag` under
/// [`Dialect::Msbuild`]. There, a single-dash or slash spelling of a modern
/// System.CommandLine option (e.g. dotnet's `--logger`) doesn't just get rejected — it gets
/// misparsed as an unrelated legacy MSBuild switch — so use this (not [`has_flag`]) for any
/// option that isn't a genuine legacy MSBuild.exe passthrough switch. `name` matches per
/// `grammar`'s naming rules, see [`has_flag`].
bool has_double_dash_flag(std::span<const Token> tokens, const Grammar& grammar,
                          std::string_view name);

/// This flag's value, if `name` (matched per `grammar`'s naming rules, see [`has_flag`])
/// appears as a `Long` token written with a literal `--` prefix (`Token::double_dash`) anywhere
/// in `tokens`. See [`has_double_dash_flag`] for why this distinction is load-bearing under
/// [`Dialect::Msbuild`].
std::optional<std::string_view> double_dash_flag_value(std::span<const Token> tokens,
                                                       const Grammar& grammar,
                                                       std::string_view name);

/// Every value for `name` (matched per `grammar`'s naming rules, see [`has_flag`]), in order,
/// for a `--`-prefixed flag that can legitimately repeat (e.g. dotnet test's `--logger`,
/// usable more than once) — unlike [`double_dash_flag_value`], which only reports the first
/// match. Occurrences with no value are skipped rather than yielding `None`.
///
/// Rust returns `impl Iterator<Item = &'a str> + 't`. A C++ equivalent would be a view holding
/// the tokens, the grammar and the name; the only in-tree call site chains the result into an
/// `any`, so the values are handed back collected, in order, and `Value(param)` stays the
/// borrow of `tokens` elements. This is the one place the translation changes shape.
std::vector<std::string_view> double_dash_flag_values(std::span<const Token> tokens,
                                                      const Grammar& grammar,
                                                      std::string_view name);

/// What a single-dash multi-character argument (`-abc`) means.
enum class SingleDash {
  /// A cluster of one-character flags, scanned char by char (`-rn` is `-r -n`). A run of only
  /// digits is exempt — see [`TokenKind::Short`]. git, cargo, rg, golangci-lint, gradle.
  Cluster,
  /// One atomic flag name, distinct from its `--` spelling. dotnet's legacy MSBuild switches,
  /// maven's `-pl`/`-gs`/`-amd`. Tagged `TokenKind::Long` despite the single dash — these are
  /// "short options" only in their own tool's vocabulary — so `takes_value` is asked about
  /// them as `Long`, and `Short` is never produced under this value or the next.
  Atomic,
  /// One atomic flag name, and the same flag as its `--` spelling — the token carries
  /// `double_dash: true` whichever prefix was typed. Go's `flag` package.
  AtomicAliasingLong,
};

/// Which separator attaches a value to a flag name (`--flag=v`).
enum class Attach {
  /// `=` only.
  Equals,
  /// `=` or `:`, whichever comes first — `--logger:trx` and `--logger=trx` are both valid
  /// dotnet CLI syntax.
  EqualsOrColon,
};

/// What a literal `--` does to the arguments after it.
enum class DashDashRole {
  /// Ends option parsing: everything after it is a `Positional`. git, cargo, rg, maven.
  EndsOptions,
  /// Forwards the tail to another program. Classification continues past it, so a lookup for
  /// the tool's *own* flags has to slice with [`before_dashdash`] first. dotnet.
  Forwards,
  /// Ends the tool's *global* option region only; tasks past it, and their own options, keep
  /// the same grammar. gradle.
  ///
  /// Tokenizes identically to `Forwards` — both keep classifying — and differs only in what
  /// the tail belongs to, which decides what a caller may read from it: a `Forwards` tail is
  /// another program's, so reading a flag out of it is always wrong, while this tail is still
  /// the tool's own, just not its global region.
  ///
  /// `#[allow(dead_code)] // No in-tree caller yet: gradlew still parses its args by hand.`
  EndsGlobalOptions,
};

/// Whether flag names are matched exactly or ASCII case-insensitively.
enum class NameCase {
  /// Exact. git, cargo, rg, gradle, go, and maven (which distinguishes `-b` from `-B`).
  Sensitive,
  /// ASCII case-insensitive — MSBuild-ecosystem tools fold broadly (`/nologo` == `/NoLogo`).
  Folded,
};

/// Whether a long flag may be typed as a prefix of its spelling.
enum class Abbreviation {
  /// Only the whole spelling. clap (cargo, rg), MSBuild, and commons-cli as RTK reads it.
  Never,
  /// The whole spelling, or a prefix of exactly one declared flag's long spelling, as GNU
  /// `getopt_long` reads it (`ls --sor time` sorts by time). A whole spelling wins over a
  /// longer one it prefixes (`--all` is `--all`, not `--almost-all`), and a prefix of two
  /// flags is neither. Resolved against the grammar's declared flags, so a grammar under
  /// this value declares every long option its tool has, booleans included: a prefix is only
  /// unambiguous against the whole set.
  UniquePrefix,
};

/// One tool's flag grammar, as independent axes.
///
/// A preset ([`Dialect::Posix`] and friends) names a grammar *family* several tools can share —
/// a parser library or a real convention — so the name answers "can my tool reuse this?". A
/// single tool's bespoke parser composes its axes at the call site instead; that is what keeps
/// this list from growing one preset per tool.
///
/// `#[derive(Debug, Clone, Copy, PartialEq, Eq)]`: an aggregate, so copy and comparison are
/// defaulted here.
struct Dialect {
  SingleDash single_dash = SingleDash::Cluster;
  Attach attach = Attach::Equals;
  DashDashRole dash_dash = DashDashRole::EndsOptions;
  NameCase name_case = NameCase::Sensitive;
  /// Whether `/flag` is a switch spelling (MSBuild's own) rather than a path.
  bool slash_flags = false;
  Abbreviation abbreviation = Abbreviation::Never;

  bool operator==(const Dialect&) const = default;
  bool operator!=(const Dialect&) const = default;

  /// `#[derive(Debug)]`: `Dialect { single_dash: Cluster, attach: Equals, dash_dash:
  /// EndsOptions, name_case: Sensitive, slash_flags: false, abbreviation: Never }`. One test
  /// asserts on a preset's abbreviation and prints the preset on failure.
  std::string to_string_debug() const;

  /// GNU/POSIX-ish: git, cargo, rg, golangci-lint.
  static const Dialect Posix;

  /// MSBuild/dotnet-CLI-ish. `-flag`, `--flag` and `/flag` are all one atomic flag name, so
  /// every flag is tagged `TokenKind::Long` and `TokenKind::Short` is never produced here.
  static const Dialect Msbuild;

  /// Apache commons-cli: POSIX, except that a short option is a whole multi-character word
  /// (`-pl`, `-am`, `-gs`, `-emp`), so `-abc` never clusters. Maven is the first consumer.
  ///
  /// Does **not** model commons-cli's Java-property options: `-DskipTests=true` tokenizes as
  /// the flag `DskipTests`, not `D` with the value `skipTests=true`. A caller that reads `-D`
  /// values has to split the name itself; one that only needs "this is not a positional" does
  /// not care.
  static const Dialect CommonsCli;

  /// Go's `flag` package: atomic single-dash options, with `-flag` and `--flag` equivalent.
  ///
  /// `#[allow(dead_code)] // No in-tree caller yet: go still parses its args by hand.`
  static const Dialect GoFlag;

  /// Whether arguments are still classified as flags after the `--` boundary.
  constexpr bool classifies_past_dash_dash() const {
    return dash_dash != DashDashRole::EndsOptions;
  }

  /// Whether a single-dash multi-character argument is one flag name rather than a cluster.
  constexpr bool single_dash_is_one_word() const { return single_dash != SingleDash::Cluster; }
};

// Presets read as grammar names at their call sites, not as constants — the Rust
// `#[allow(non_upper_case_globals)]` on the `impl` block is exactly these names.
//
// A class's own `constexpr` static member cannot be initialized inside the class body (the type
// is still incomplete there), so the presets are declared above and defined here, which keeps
// them constant expressions at every call site.
inline constexpr Dialect Dialect::Posix{SingleDash::Cluster, Attach::Equals,
                                        DashDashRole::EndsOptions, NameCase::Sensitive, false,
                                        Abbreviation::Never};
inline constexpr Dialect Dialect::Msbuild{SingleDash::Atomic, Attach::EqualsOrColon,
                                          DashDashRole::Forwards, NameCase::Folded, true,
                                          Abbreviation::Never};
// `{ single_dash: Atomic, ..Self::Posix }` in Rust: a C++ aggregate initializer has no
// struct-update form, so each axis is written out; these are `Posix`'s values.
inline constexpr Dialect Dialect::CommonsCli{SingleDash::Atomic, Attach::Equals,
                                             DashDashRole::EndsOptions, NameCase::Sensitive,
                                             false, Abbreviation::Never};
inline constexpr Dialect Dialect::GoFlag{SingleDash::AtomicAliasingLong, Attach::Equals,
                                         DashDashRole::EndsOptions, NameCase::Sensitive, false,
                                         Abbreviation::Never};

/// How a flag's value may be written. The tokenizer branches on this; a tool states it once,
/// per flag, in its [`Grammar`].
///
/// Rust's `enum Attachment { AttachedOnly, AttachedOrSeparate { solo_only } }` has data, so it
/// is a `std::variant` of structs named after its variants: `Attachment::AttachedOnly{}`,
/// `Attachment::AttachedOrSeparate{solo_only}` and `std::get_if` in place of `match`. The
/// `constexpr` converting constructors are what let a `constexpr Flag` hold one.
class Attachment {
 public:
  /// `Attachment::AttachedOnly`.
  struct AttachedOnly {
    bool operator==(const AttachedOnly&) const = default;
  };
  /// `Attachment::AttachedOrSeparate { solo_only }`.
  struct AttachedOrSeparate {
    bool solo_only = false;
    bool operator==(const AttachedOrSeparate&) const = default;
  };

  using Value = std::variant<AttachedOnly, AttachedOrSeparate>;

  constexpr Attachment(AttachedOnly v) : value(v) {}        // NOLINT: AttachedOnly
  constexpr Attachment(AttachedOrSeparate v) : value(v) {}  // NOLINT: AttachedOrSeparate{..}

  Value value;

  bool operator==(const Attachment&) const = default;
  bool operator!=(const Attachment&) const = default;

  /// This attachment for a spelling that is always the whole argument, where `solo_only`
  /// has nothing left to restrict. Private in Rust (`const fn whole_argument`), reached by
  /// [`Flag::takes`], which this header defines; a private item no test reaches would otherwise
  /// go to the `.cpp`, and this one cannot.
  constexpr Attachment whole_argument() const {
    if (std::holds_alternative<AttachedOrSeparate>(value)) return AttachedOrSeparate{false};
    return AttachedOnly{};
  }
};

/// How one flag takes its value ([`Flag::value`]). Held in an `Option`, so "takes no value" is
/// `None` and there is one table per tool rather than one per question asked about the same
/// flag.
struct ValueSpec {
  Attachment attachment;
  /// Whether a not-yet-seen literal `--` may be this flag's value rather than the
  /// end-of-options boundary. A per-tool split, confirmed against each: grep and rg let any
  /// value-taking flag swallow it, git and cargo reject it whichever flag is asking.
  bool claims_dash_dash = false;

  bool operator==(const ValueSpec&) const = default;
  bool operator!=(const ValueSpec&) const = default;

  /// `--flag=v` or `--flag v`, and a literal `--` is the boundary rather than a value. The
  /// common case.
  static constexpr ValueSpec value() {
    return ValueSpec{Attachment::AttachedOrSeparate{false}, false};
  }

  /// `--flag=v` only; the next argument stays a separate argument.
  static constexpr ValueSpec attached_only() {
    return ValueSpec{Attachment::AttachedOnly{}, false};
  }

  /// Like [`ValueSpec::value`], but a `Short` flag takes a separate value only when it is the
  /// whole argument.
  static constexpr ValueSpec solo_only() {
    return ValueSpec{Attachment::AttachedOrSeparate{true}, false};
  }

  /// Lets a literal `--` be this flag's value instead of the end-of-options boundary.
  constexpr ValueSpec claiming_dash_dash() const { return ValueSpec{attachment, true}; }

  /// Whether a `Short` flag takes a separate value only when it is the whole argument.
  /// Private in Rust (`const fn is_solo_only`), reached by [`Flag::takes`].
  constexpr bool is_solo_only() const {
    if (const Attachment::AttachedOrSeparate* spec =
            std::get_if<Attachment::AttachedOrSeparate>(&attachment.value)) {
      return spec->solo_only;
    }
    return false;
  }
};

namespace detail {

/// How a [`Flag`] is spelled: bare names, without leading dashes (the [`Token::text`]
/// convention). Which form a grammar may declare is its dialect's [`SingleDash`] axis, checked
/// by [`Grammar::new_`].
///
/// Private in Rust (`enum Spelling`), reached by [`Flag`], [`Grammar::flag`] and the test
/// helper; the layout is needed by [`Flag`], which holds one by value.
/// `#[derive(Debug, Clone, Copy, PartialEq, Eq)]`: a `std::variant` of two structs.
class Spelling {
 public:
  /// A getopt flag: a short spelling read as a `Short` token, a long one read as a `Long`
  /// token, either of which may be absent. The two never match each other's tokens, the way
  /// getopt keeps `-v` and `--v` apart.
  struct Getopt {
    std::optional<std::string_view> short_;
    std::optional<std::string_view> long_;
    bool operator==(const Getopt&) const = default;
  };

  /// An atomic flag: every name is one whole word, read as a `Long` token whatever its
  /// prefix, and all of them are this one flag (`-c` and `--configuration`).
  struct Atomic {
    std::span<const std::string_view> names;

    /// Rust's `&'static [&'static str]` compares element-wise; `std::span` has no
    /// `operator==` before C++26, so the comparison is written out (and `constexpr`, since a
    /// filter's `static_assert` may compare two `Flag`s).
    constexpr bool operator==(const Atomic& other) const {
      if (names.size() != other.names.size()) return false;
      for (size_t index = 0; index < names.size(); index++) {
        if (names[index] != other.names[index]) return false;
      }
      return true;
    }
  };

  /// Which alternative is live. A tag rather than `std::variant`: these flags are
  /// `inline constexpr` data, and libstdc++ 12 — the release image's compiler —
  /// refuses to evaluate a `variant` in a constant expression (`__addressof` of an
  /// alternative), while it evaluates a tagged struct freely. Same reason
  /// `TokenKind` and `PipelineSafety` above are tagged structs.
  enum class Kind { Getopt, Atomic };

  constexpr Spelling(Getopt v) : kind(Kind::Getopt), getopt(v) {}  // NOLINT: Getopt { short, long }
  constexpr Spelling(Atomic v) : kind(Kind::Atomic), atomic(v) {}  // NOLINT: Atomic(names)

  Kind kind = Kind::Getopt;
  Getopt getopt{};
  Atomic atomic{};

  /// The live alternatives. Returned by value: taking a member's address inside a
  /// `constexpr` function is what libstdc++ 12 refuses, and these are read from
  /// constant-evaluated flag tables.
  constexpr bool is_getopt() const { return kind == Kind::Getopt; }

  constexpr bool operator==(const Spelling& other) const {
    if (kind != other.kind) return false;
    return kind == Kind::Getopt ? getopt == other.getopt : atomic == other.atomic;
  }
  constexpr bool operator!=(const Spelling& other) const { return !(*this == other); }
};

}  // namespace detail

/// One flag of a [`Grammar`]: its spelling, and how each spelling takes its value.
///
/// The value ([`Flag::value`]) is `None` for a boolean flag, and the [`ValueSpec`] given to
/// [`Flag::takes`] otherwise, except that a spelling that is always the whole argument — a long
/// spelling, or any name of an atomic flag — is never solo-only.
///
/// `#[derive(Debug, Clone, Copy, PartialEq, Eq)]`: `std::string_view` and `std::span` are
/// trivially copyable, so the aggregate is too, and equality is defaulted — which is what makes
/// `token.flag() == &SOME_FLAG` (Rust's `Some(&SOME_FLAG)` pattern) a whole-value comparison.
///
/// The spelling and both value specs are private in Rust; their order is kept, and [`takes`]
/// plus [`value`] are the only way in. The two `static` helpers are private too, so they sit in
/// a `private` section that does not stop `Flag` being an aggregate.
struct Flag {
  /// `#[derive(Debug)]`: `{flag:?}` is printed by `Declared::assert_declares`' panic message.
  std::string to_string_debug() const;

  /// All three fields are private in Rust, reached by [`takes`], [`value`] and the accessors
  /// below; this file's own test module and `assert_takes_value_table` read `flag.spelling`
  /// directly, holding it to the spellings a grammar declares, which is what keeps them here as
  /// public data.
  // test-visible: private in Rust
  detail::Spelling spelling{detail::Spelling::Getopt{{}, {}}};
  // test-visible: private in Rust
  std::optional<ValueSpec> short_value;
  // test-visible: private in Rust
  std::optional<ValueSpec> long_value;

  bool operator==(const Flag&) const = default;
  bool operator!=(const Flag&) const = default;

  /// A boolean getopt flag spelled `-name` only.
  ///
  /// Rust spells the three getopt constructors `short`/`long`/`pair`; `short` and `long` are C++
  /// keywords (a type and a modifier), which no declaration can be named, so they take the
  /// codebase's trailing underscore (`Regex::new_`). `pair` needed no such change.
  static constexpr Flag short_(std::string_view name) { return getopt(name, std::nullopt); }

  /// A boolean getopt flag spelled `--name` only.
  static constexpr Flag long_(std::string_view name) { return getopt(std::nullopt, name); }

  /// A boolean getopt flag spelled both `-short` and `--long`.
  static constexpr Flag pair(std::string_view short_, std::string_view long_) {
    return getopt(short_, long_);
  }

  /// A boolean atomic flag: each of `names` is one whole word naming this flag, whichever
  /// prefix it is typed with (`-c`, `--configuration`, `/c`). The only form an atomic dialect
  /// reads. Panics on an empty list, which could never match a token.
  ///
  /// Rust writes `Flag::atomic(&["a", "b"])`, which is `'static` data. A C++ braced list is a
  /// temporary array that dies with the initializer, so a grammar names its list:
  ///
  /// ```cpp
  /// inline constexpr std::string_view LOGGER_NAMES[] = {"l", "logger"};
  /// inline constexpr Flag LOGGER = Flag::atomic(LOGGER_NAMES);
  /// ```
  static constexpr Flag atomic(std::span<const std::string_view> names) {
    if (names.empty()) {
      if (std::is_constant_evaluated()) throw "an atomic flag needs at least one name";
      rtk::panic("an atomic flag needs at least one name");
    }
    return Flag{detail::Spelling{detail::Spelling::Atomic{names}}, std::nullopt,
                std::nullopt};
  }

  /// This flag, taking a value as `spec` says. A short spelling records `spec` as given; a
  /// spelling that is always the whole argument records it without `solo_only`, which only
  /// restricts a `Short` flag inside a cluster. A solo-only spec on a flag with no short
  /// spelling would restrict nothing, so the call panics: such a flag declares
  /// [`ValueSpec::value`]. Evaluated in a `const` or `static` initializer, as every flag of
  /// this crate is, the panic is a compile error; a call evaluated at run time panics at run
  /// time.
  constexpr Flag takes(ValueSpec spec) const {
    const bool has_short = spelling.is_getopt() && spelling.getopt.short_.has_value();
    const bool has_whole = !spelling.is_getopt() || spelling.getopt.long_.has_value();
    if (!(has_short || !spec.is_solo_only())) {
      if (std::is_constant_evaluated()) {
        throw "a flag with no short spelling cannot be solo-only: declare ValueSpec::value()";
      }
      rtk::panic("a flag with no short spelling cannot be solo-only: declare ValueSpec::value()");
    }
    return Flag{
        spelling,
        has_short ? std::optional<ValueSpec>(spec) : std::nullopt,
        has_whole ? std::optional<ValueSpec>(
                        ValueSpec{spec.attachment.whole_argument(), spec.claims_dash_dash})
                  : std::nullopt,
    };
  }

  /// How this flag takes its value when spelled as a `kind` token: `None` for a boolean flag,
  /// for a spelling the flag does not have, and for any kind but `Short` and `Long`.
  constexpr std::optional<ValueSpec> value(TokenKind kind) const {
    switch (kind) {
      case TokenKind::Short:
        return short_value;
      case TokenKind::Long:
        return long_value;
      case TokenKind::DashDash:
      case TokenKind::Positional:
        return std::nullopt;
    }
    return std::nullopt;
  }

  /// Whether `other` is this declaration: the same spelling. A grammar declares each spelling
  /// once, so two of its flags never share one. Private in Rust, reached by [`Token::is`],
  /// [`Token::is_one_of`] and [`Grammar::flag`].
  bool same_declaration(const Flag& other) const { return spelling == other.spelling; }

  /// Whether a `kind` token named `name` is this flag, under `dialect`'s naming rules. Private
  /// in Rust, reached by [`Grammar::flag`] and `assert_takes_value_table`.
  bool is_spelled(TokenKind kind, std::string_view name, const Dialect& dialect) const;

  /// Whether `prefix` begins one of this flag's `Long` spellings — a getopt flag's long one,
  /// or any name of an atomic flag — under `dialect`'s naming rules. Private in Rust, reached
  /// by [`Grammar::flag`].
  bool has_long_prefix(std::string_view prefix, const Dialect& dialect) const;

  /// Whether a grammar under `single_dash` can read this flag's spelling. A getopt flag needs
  /// clustering, where `-x` is a `Short` token; an atomic flag needs the opposite, where every
  /// name is a whole word. One `switch` on the axis, so a new axis value has to say which
  /// spellings it reads before anything compiles. Private in Rust (`const fn fits`), reached by
  /// [`Grammar::new_`].
  constexpr bool fits(SingleDash single_dash) const {
    switch (single_dash) {
      case SingleDash::Cluster:
        return spelling.kind == detail::Spelling::Kind::Getopt;
      case SingleDash::Atomic:
      case SingleDash::AtomicAliasingLong:
        return spelling.kind == detail::Spelling::Kind::Atomic;
    }
    return false;
  }

 private:
  /// The common body of `short_`/`long_`/`pair`, private in Rust.
  static constexpr Flag getopt(std::optional<std::string_view> short_,
                               std::optional<std::string_view> long_) {
    return Flag{detail::Spelling{detail::Spelling::Getopt{short_, long_}}, std::nullopt,
                std::nullopt};
  }
};

/// `Token::value_spec`, declared with [`Token`] and defined here because it calls
/// [`Flag::value`]. Rust keeps it in the same `impl Token` block as the rest.
inline std::optional<ValueSpec> Token::value_spec() const {
  if (flag_ptr == nullptr) return std::nullopt;
  return flag_ptr->value(kind);
}

#ifdef RTK_TEST
/// One `(TokenKind, names, spec)` row of an [`assert_takes_value_table`] table: every name
/// listed is a declared flag of this kind, taking its value as the spec says, or none for
/// `None` (a boolean flag).
///
/// `#[cfg(test)] pub(crate) type TakesValueRow = (TokenKind, &'static [&'static str],
/// Option<ValueSpec>)`: the tuple's `.0`/`.1`/`.2` become fields. The names are a
/// `std::vector<std::string_view>` rather than a `std::span` — unlike a grammar's tables these
/// rows live only inside a test function, and a `std::span` could not accept the
/// `{"all", "almost-all"}` brace-list the Rust tuple is written with, so a vector (which owns
/// the names) is what keeps the call sites readable.
struct TakesValueRow {
  TokenKind kind = TokenKind::Long;
  std::vector<std::string_view> names;
  std::optional<ValueSpec> spec;

  constexpr bool operator==(const TakesValueRow& other) const {
    return kind == other.kind && names == other.names && spec == other.spec;
  }
};
#endif

/// One tool's (or one subcommand's) flag grammar, declared once as `const`/`static` data and
/// handed to [`tokenize_grammar`]: a [`Dialect`] and the flags read under it, built through
/// [`Grammar::new_`], which holds every flag to a spelling the dialect can read.
///
/// `flags` is a list of flag tables, searched in order, first match wins, and a grammar's
/// table test (`assert_takes_value_table`) holds it to one declaration per spelling. A
/// subcommand whose parent's flags all stay valid after it lists the parent's table next to its
/// own (golangci-lint's `run` lists the global table).
///
/// A filter declares its grammar exactly like this — the shape [`STRUCTURAL`] below uses:
///
/// ```cpp
/// inline constexpr Flag SHOW_BRANCH = Flag::short_("b");
/// inline constexpr Flag SHORT_FORMAT = Flag::short_("s");
/// inline constexpr Flag GREP = Flag::long_("grep").takes(ValueSpec::value());
/// inline constexpr std::string_view LOGGER_NAMES[] = {"l", "logger"};
/// inline constexpr Flag LOGGER = Flag::atomic(LOGGER_NAMES).takes(ValueSpec::value());
///
/// // One named array per `&[..]` of the Rust `&[&[Flag]]`:
/// inline constexpr Flag STATUS_FLAGS[] = {SHOW_BRANCH, SHORT_FORMAT};
/// inline constexpr Flag LOG_FLAGS[] = {GREP, LOGGER};
/// // One named array per grammar's list of tables:
/// inline constexpr FlagTable STATUS_TABLES[] = {STATUS_FLAGS};
/// inline constexpr FlagTable MSB_TABLES[] = {LOG_FLAGS};
///
/// inline constexpr Grammar STATUS_GRAMMAR = Grammar::new_(Dialect::Posix, STATUS_TABLES);
/// inline constexpr Grammar MSB_GRAMMAR = Grammar::new_(Dialect::Msbuild, MSB_TABLES);
/// inline constexpr Grammar BARE = Grammar::new_(Dialect::Posix, {});  // Rust: `&[]`
/// ```
///
/// The names are unavoidable: `std::span` over a braced list would point into a temporary that
/// dies at the end of the initializer. An array converts to `std::span` implicitly, so nothing
/// else about the declaration differs from the Rust.
///
/// `#[derive(Debug, Clone, Copy, PartialEq, Eq)]`: `dialect` compares by value and `flags`
/// element by element, each `Flag` compared by value — which is what Rust's derived `PartialEq`
/// on `&'static [&'static [Flag]]` does.
struct Grammar {
  /// Both fields are private in Rust, so they would live in the `.cpp`; this file's own test
  /// module reads `grammar.flags[0][0]` and `grammar.dialect` to hold a grammar to its table,
  /// which is what puts them here.
  // test-visible: private in Rust
  Dialect dialect;
  // test-visible: private in Rust
  std::span<const FlagTable> flags;

  constexpr bool operator==(const Grammar& other) const {
    if (dialect != other.dialect) return false;
    if (flags.size() != other.flags.size()) return false;
    for (size_t table = 0; table < flags.size(); table++) {
      const FlagTable& ours = flags[table];
      const FlagTable& theirs = other.flags[table];
      if (ours.size() != theirs.size()) return false;
      for (size_t index = 0; index < ours.size(); index++) {
        if (!(ours[index] == theirs[index])) return false;
      }
    }
    return true;
  }
  constexpr bool operator!=(const Grammar& other) const { return !(*this == other); }

  /// The grammar of `flags`, read under `dialect`.
  ///
  /// Every flag must be spelled in a form `dialect` can read ([`Flag::fits`]): getopt flags
  /// ([`Flag::short_`], [`Flag::long_`], [`Flag::pair`]) under a clustering dialect, where `-x`
  /// is a `Short` token; atomic flags ([`Flag::atomic`]) under an atomic one, where every name
  /// is a whole word read as `Long`. Any other flag could never match a token as declared, so
  /// the call panics on it. Evaluated in a `const` or `static` initializer, as every grammar of
  /// this crate is, the panic is a compile error; a call evaluated at run time panics at run
  /// time.
  ///
  /// Rust spells this `Grammar::new`; `new` is a C++ keyword, and the codebase's convention for
  /// that is a trailing underscore (`Regex::new_`, `Tracker::new_`).
  static constexpr Grammar new_(Dialect dialect, std::span<const FlagTable> flags) {
    for (size_t table = 0; table < flags.size(); table++) {
      for (size_t flag = 0; flag < flags[table].size(); flag++) {
        if (!(flags[table][flag].fits(dialect.single_dash))) {
          if (std::is_constant_evaluated()) {
            throw "a clustering dialect reads Flag::short/long/pair, an atomic one "
                  "Flag::atomic";
          }
          rtk::panic(
              "a clustering dialect reads Flag::short/long/pair, an atomic one Flag::atomic");
        }
      }
    }
    return Grammar{dialect, flags};
  }

  /// The declared flag that a `kind` token named `name` is, if any: a `Short` token matches a
  /// getopt flag's short spelling, a `Long` token a getopt flag's long spelling or any name of
  /// an atomic flag (per this grammar's dialect's naming rules), and no other kind matches
  /// anything. Under [`Abbreviation::UniquePrefix`], a `Long` name no spelling matches whole is
  /// the one flag it is a prefix of, if there is exactly one. A linear search:
  /// [`tokenize_grammar`] runs it once per flag token and keeps the answer in `Token::flag_ptr`,
  /// which is what a caller holding tokens reads.
  ///
  /// Rust returns `Option<&'static Flag>`; a grammar's tables are `constexpr` statics in every
  /// caller, so what comes back is a `const Flag*` into them.
  const Flag* flag(TokenKind kind, std::string_view name) const;

#ifdef RTK_TEST
  /// How a `kind` flag named `name` takes its value: that flag's [`Flag::value`] for this
  /// spelling, `None` for a boolean or undeclared flag. The question a grammar's table test
  /// asks; a caller holding tokens reads [`Token::value_spec`].
  ///
  /// `#[cfg(test)]` in Rust, so the definition is in the test build of the `.cpp`.
  std::optional<ValueSpec> takes_value(TokenKind kind, std::string_view name) const;
#endif
};

namespace detail {

/// The grammar [`tokenize`] reads under: getopt, with no declared flags.
///
/// A private `const` in Rust, so it would live in the `.cpp`; this module's own test module
/// names it (`has_flag(&tokens, &STRUCTURAL, ..)`), which is what puts it here. `inline` so that
/// taking its address is well defined across translation units.
// test-visible: private in Rust
inline constexpr Grammar STRUCTURAL = Grammar::new_(Dialect::Posix, {});

/// Tokenizes `args` structurally. The elements of `args` must outlive the returned tokens, which
/// borrow their `text`. The body every [`tokenize`] overload shares.
std::vector<Token> tokenize_slice(std::span<const std::string_view> args);

/// Tokenizes `args` under `grammar`, the body every [`tokenize_grammar`] overload shares.
std::vector<Token> tokenize_grammar_slice(std::span<const std::string_view> args,
                                          const Grammar& grammar);

}  // namespace detail

/// Tokenizes `args` structurally, for a caller asking only which arguments are flags, which are
/// positionals, and where `--` is -- subcommand detection, boundary splitting.
///
/// **No flag takes a value here.** Use [`tokenize_grammar`] for anything that reads a flag's
/// value or counts free positionals: without a grammar, `--grep -p` leaves `-p` looking like a
/// flag of its own and `--filter X` leaves `X` looking like a positional path.
///
/// Rust is generic over `T: AsRef<str>`; every call site holds a `std::vector<std::string>` or a
/// slice of one, so a template over the container covers both and `std::span` covers the
/// `&args[i..=i]` subslices. The borrow rule is Rust's: the elements must outlive the tokens.
template <typename T>
std::vector<Token> tokenize(const std::vector<T>& args) {
  std::vector<std::string_view> views;
  views.reserve(args.size());
  for (const auto& arg : args) views.emplace_back(arg);
  return detail::tokenize_slice(views);
}

/// `arg_tokenizer::tokenize(&args)` / `tokenize(region)` where the argument is already a slice.
template <typename T>
std::vector<Token> tokenize(std::span<const T> args) {
  std::vector<std::string_view> views;
  views.reserve(args.size());
  for (const auto& arg : args) views.emplace_back(arg);
  return detail::tokenize_slice(views);
}

/// Tokenizes `args` under one tool's [`Grammar`]. Never panics: a value-taking flag with nothing
/// left to consume simply gets `attached: None, linked: None`.
///
/// Generic over `T: AsRef<str>`, not `OsStr`/`OsString`: `OsStr` exposes almost no
/// string-manipulation API (no `strip_prefix`, `split_once`), so tokenizing it would mean
/// re-deriving that machinery byte-by-byte the way `clap_lex` does internally.
template <typename T>
std::vector<Token> tokenize_grammar(const std::vector<T>& args, const Grammar& grammar) {
  std::vector<std::string_view> views;
  views.reserve(args.size());
  for (const auto& arg : args) views.emplace_back(arg);
  return detail::tokenize_grammar_slice(views, grammar);
}

/// `tokenize_grammar(args, &GRAMMAR)` where `args` is a slice: a `&[String]` parameter, a
/// `&args[1..]`, a `std::span`.
template <typename T>
std::vector<Token> tokenize_grammar(std::span<const T> args, const Grammar& grammar) {
  std::vector<std::string_view> views;
  views.reserve(args.size());
  for (const auto& arg : args) views.emplace_back(arg);
  return detail::tokenize_grammar_slice(views, grammar);
}

#ifdef RTK_TEST
namespace detail {

/// The first `(kind, name)` in `spellings` that names the same flag as an earlier one under
/// `dialect`'s naming rules. `#[cfg(test)]` and private in Rust, reached by
/// [`assert_takes_value_table`] and by this module's own tests.
// test-visible: private in Rust
std::optional<std::pair<TokenKind, std::string_view>> spelling_declared_twice(
    const Dialect& dialect, std::span<const std::pair<TokenKind, std::string_view>> spellings);

}  // namespace detail

/// Asserts that `grammar` answers [`Grammar::flag`] and [`Grammar::takes_value`] exactly as
/// `table` says: for every name the table lists and a few names no table lists, under every
/// token kind, a name listed under a kind is a declared flag taking that row's spec (or no
/// value), and any other is not declared under that spelling — it resolves to no flag, or,
/// under [`Abbreviation::UniquePrefix`], only to the one long flag it abbreviates. Also asserts
/// that `grammar` declares no spelling the table leaves out, so the table is the grammar's full
/// contents, and none twice:
/// the first declaration of a spelling wins, so a second one is dead data that looks live.
/// Spellings compare under the grammar's naming rules, so `NoLogo` and `nologo` are one
/// spelling under a [`NameCase::Folded`] dialect.
///
/// `#[cfg(test)] pub(crate)`, hence `#ifdef RTK_TEST`: every other filter's test calls it, so it
/// stays `pub` here rather than moving into `detail`.
void assert_takes_value_table(const Grammar& grammar, std::span<const TakesValueRow> table);
#endif

}  // namespace rtk::core::arg_tokenizer
