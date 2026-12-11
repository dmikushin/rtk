// Applies TOML-defined filter rules to command output.
//
// Provides a declarative pipeline of 8 stages that can be configured
// via TOML files. Lookup priority (first match wins):
//   1. `.rtk/filters.toml`              — project-local, committable with the repo
//   2. `~/.config/rtk/filters.toml`     — user-global, applies to all projects
//   3. Built-in TOML                     — `src/filters/*.toml`, concatenated by build.rs and embedded at compile time
//   4. Passthrough                       — no match, handled by caller
//
// Environment variables:
//   - `RTK_NO_TOML=1`     — bypass TOML engine entirely
//   - `RTK_TOML_DEBUG=1`  — print which filter matched and line counts to stderr
//
// Pipeline stages (applied in order):
//   1. strip_ansi           — remove ANSI escape codes
//   2. replace              — regex substitutions, line-by-line, chainable
//   3. match_output         — short-circuit: if blob matches a pattern, return message immediately
//   4. strip/keep_lines     — filter lines by regex
//   5. truncate_lines_at    — truncate each line to N chars
//   6. head/tail_lines      — keep first/last N lines
//   7. max_lines            — absolute line cap
//   8. on_empty             — message if result is empty
//
// Mapping notes:
//  * Rust deserialises with serde and the `toml` crate; C++ reads toml++ with
//    `TOML_EXCEPTIONS=0`, so a failed parse is a `toml::parse_error` value
//    rather than a thrown exception. Each `#[derive(Deserialize)]` struct
//    declares `static rtk::Result<T> from_toml(const toml::table&)`,
//    reproducing serde's rules (the same treatment compat/json.hpp documents
//    for JSON): a missing field is an error unless the Rust field is `Option`
//    (→ nullopt) or carries `#[serde(default)]` (→ the default); a wrong type
//    is an error (an integer for a `bool` is not, a table for a string is not);
//    unknown fields are ignored unless `#[serde(deny_unknown_fields)]`; the
//    attributes are kept as comments above the fields they decorate. Error
//    text need not match serde's.
//  * `const BUILTIN_TOML: &str = include_str!(concat!(env!("OUT_DIR"), …))` has
//    no C++ equivalent: there is no compile-time file concatenation. The same
//    `src/filters/*.toml` files are concatenated into a generated source, which
//    defines `builtin_filters_toml()` (declared below).
//  * `Result<_, String>` (the compile errors) is `rtk::Result<_>`, whose
//    `Error::msg` carries the same text.
//  * Enums with data (`LineFilter`, `Lossiness`) become classes holding a
//    `std::variant` of structs named after their variants, declared inside the
//    class: the variants keep their Rust spelling (`Lossiness::Tail { .. }`
//    becomes `std::get_if<Lossiness::Tail>`), and the two distinct `None`
//    variants cannot collide.
//  * Rust's privacy is module-wide, so the fields of `CompiledFilter` and the
//    associated functions of `TomlFilterRegistry` that this module's own free
//    functions call are declared here and commented "private in Rust": a C++
//    `private` member could not be reached from those free functions without
//    friend declarations.
#pragma once

#include "compat/path.hpp"
#include "compat/regex.hpp"
#include "compat/result.hpp"

#include <toml++/toml.hpp>

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::core::toml_filter {

/// Built-in filters: concatenated from src/filters/*.toml by build.rs at
/// compile time.
///
/// Rust: `const BUILTIN_TOML: &str = include_str!(concat!(env!("OUT_DIR"),
/// "/builtin_filters.toml"));`. In C++ that file is generated, and this
/// function returns its contents.
std::string_view builtin_filters_toml();

// ---------------------------------------------------------------------------
// Deserialization types (TOML schema)
// ---------------------------------------------------------------------------

/// A match-output rule: if `pattern` matches anywhere in the full output blob,
/// the filter short-circuits and returns `message` immediately.
/// First matching rule wins; remaining rules are not evaluated.
/// Optional `unless`: if this regex also matches the blob, the rule is skipped
/// (prevents short-circuiting when errors or warnings are present).
//
// #[derive(Deserialize)]
// #[serde(deny_unknown_fields)]
struct MatchOutputRule {
  std::string pattern;
  std::string message;
  // #[serde(default)]
  std::optional<std::string> unless;

  static rtk::Result<MatchOutputRule> from_toml(const toml::table& t);
};

/// A regex substitution applied line-by-line. Rules are chained sequentially:
/// rule N+1 operates on the output of rule N.
/// Backreferences (`$1`, `$2`, ...) are supported via the `regex` crate.
//
// #[derive(Deserialize)]
// #[serde(deny_unknown_fields)]
struct ReplaceRule {
  std::string pattern;
  std::string replacement;

  static rtk::Result<ReplaceRule> from_toml(const toml::table& t);
};

/// An inline test case attached to a filter in the TOML.
/// Lives in `[[tests.<filter-name>]]` sections, separate from `[filters.*]`.
//
// #[derive(Deserialize)]
// #[serde(deny_unknown_fields)]
struct TomlFilterTestDef {
  std::string name;
  std::string input;
  std::string expected;

  static rtk::Result<TomlFilterTestDef> from_toml(const toml::table& t);
};

/// Forward declaration, as Rust's file order requires: `TomlFilterFile` holds a
/// map of these and is declared before the struct's own definition below.
struct TomlFilterDef;

// #[derive(Deserialize)]
struct TomlFilterFile {
  uint32_t schema_version = 0;
  // #[serde(default)]
  std::map<std::string, TomlFilterDef> filters;
  /// Inline tests keyed by filter name. Kept separate from `filters` so that
  /// `TomlFilterDef` can keep `deny_unknown_fields` without touching test data.
  // #[serde(default)]
  std::map<std::string, std::vector<TomlFilterTestDef>> tests;

  static rtk::Result<TomlFilterFile> from_toml(const toml::table& t);
};

// #[derive(Deserialize)]
// #[serde(deny_unknown_fields)]
struct TomlFilterDef {
  std::optional<std::string> description;
  std::string match_command;
  /// Optional regex for invocations this filter must not match (passes through
  /// unfiltered when matched). Useful because the `regex` crate has no lookahead.
  // #[serde(default)]
  std::optional<std::string> exclude_command;
  // #[serde(default)]
  bool strip_ansi = false;
  /// Regex substitutions, applied line-by-line before match_output (stage 2).
  // #[serde(default)]
  std::vector<ReplaceRule> replace;
  /// Short-circuit rules: if the full output blob matches, return the message (stage 3).
  // #[serde(default)]
  std::vector<MatchOutputRule> match_output;
  // #[serde(default)]
  std::vector<std::string> strip_lines_matching;
  // #[serde(default)]
  std::vector<std::string> keep_lines_matching;
  std::optional<size_t> truncate_lines_at;
  std::optional<size_t> head_lines;
  std::optional<size_t> tail_lines;
  std::optional<size_t> max_lines;
  std::optional<std::string> on_empty;
  /// When true, stderr is captured and merged with stdout before filtering.
  /// Use for tools like liquibase that emit banners/logs to stderr.
  // #[serde(default)]
  bool filter_stderr = false;

  static rtk::Result<TomlFilterDef> from_toml(const toml::table& t);
};

// ---------------------------------------------------------------------------
// Compiled types (post-validation, ready to use)
// ---------------------------------------------------------------------------

// #[derive(Debug)]
/// private in Rust; declared here because `CompiledFilter` holds them.
struct CompiledMatchOutputRule {
  rtk::Regex pattern;
  std::string message;
  /// If set and matches the blob, this rule is skipped (prevents swallowing errors).
  std::optional<rtk::Regex> unless;
};

// #[derive(Debug)]
/// private in Rust; declared here because `CompiledFilter` holds them.
struct CompiledReplaceRule {
  rtk::Regex pattern;
  std::string replacement;
};

// #[derive(Debug)]
/// `enum LineFilter` — private in Rust, declared here because `CompiledFilter`
/// holds one. An enum with data: the structs named after its variants, held in
/// a `std::variant`; a variant's field is its tuple element (Rust's `.0`).
class LineFilter {
 public:
  struct None {};

  struct Strip {
    rtk::RegexSet set;
  };

  struct Keep {
    rtk::RegexSet set;
  };

  LineFilter(None v) : v_(v) {}              // NOLINT: LineFilter::None
  LineFilter(Strip v) : v_(std::move(v)) {}  // NOLINT: LineFilter::Strip
  LineFilter(Keep v) : v_(std::move(v)) {}   // NOLINT: LineFilter::Keep

  /// The variant, for `match &filter.line_filter` at the call site.
  const std::variant<None, Strip, Keep>& value() const { return v_; }

 private:
  std::variant<None, Strip, Keep> v_;
};

/// A filter that has been parsed and compiled — all regexes are ready.
//
// #[derive(Debug)]
struct CompiledFilter {
  std::string name;
  // #[allow(dead_code)]
  std::optional<std::string> description;
  // private in Rust. Declared here because `apply_filter_with_info` and
  // `matches` (this module's own code) read it, and the test module matches
  // against it directly to check the built-in filters' patterns.
  rtk::Regex match_regex;
  // private in Rust
  std::optional<rtk::Regex> exclude_regex;
  // private in Rust
  bool strip_ansi = false;
  // private in Rust
  std::vector<CompiledReplaceRule> replace;
  // private in Rust
  std::vector<CompiledMatchOutputRule> match_output;
  // private in Rust
  LineFilter line_filter = LineFilter(LineFilter::None{});
  // private in Rust
  std::optional<size_t> truncate_lines_at;
  // private in Rust
  std::optional<size_t> head_lines;
  // private in Rust
  std::optional<size_t> tail_lines;
  std::optional<size_t> max_lines;
  // private in Rust
  std::optional<std::string> on_empty;
  /// When true, the runner should capture stderr and merge it with stdout.
  bool filter_stderr = false;

  /// Returns true when `command` matches `match_command` and does not match
  /// `exclude_command`.
  bool matches(std::string_view command) const;
};

// ---------------------------------------------------------------------------
// Results for `rtk verify`
// ---------------------------------------------------------------------------

/// Outcome of running a single inline test.
struct TestOutcome {
  std::string filter_name;
  std::string test_name;
  bool passed = false;
  std::string actual;
  std::string expected;
};

/// Aggregated results from `run_filter_tests`.
struct VerifyResults {
  /// Individual test outcomes (all filters, or just the requested one).
  std::vector<TestOutcome> outcomes;
  /// Filter names that have no inline tests (used by `--require-all`).
  std::vector<std::string> filters_without_tests;
};

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

struct TomlFilterRegistry {
  std::vector<CompiledFilter> filters;

  /// Load registry from disk + built-in. Emits warnings to stderr on parse
  /// errors but never panics — bad files are silently ignored.
  ///
  /// private in Rust: the process-wide `REGISTRY` is built through it by
  /// `find_matching_filter`.
  static TomlFilterRegistry load();

  /// private in Rust. Reached from `load` and from the test module, which
  /// checks the trust gate on a file of its own.
  static void extend_with_trusted(std::vector<CompiledFilter>& filters, const rtk::Path& path);

  /// private in Rust. Reached from `load`, `extend_with_trusted`,
  /// `collect_match_rules`, `match_rules_in` and the test module.
  static rtk::Result<std::vector<CompiledFilter>> parse_and_compile(std::string_view content,
                                                                    std::string_view source);
};

/// Commands already handled by dedicated Rust modules (routed by Clap before TOML).
/// A TOML filter whose match_command matches one of these will never activate —
/// Clap routes the command before `run_fallback()` is reached.
//
// Rust: `const RUST_HANDLED_COMMANDS: &[&str]`, private and reached by no test,
// so its value lives in toml_filter.cpp, as do `strip_inline_flags`,
// `top_level_branches`, `build_match_rules`, `collect_match_rules`,
// `match_rules_in`, `compile_filter` (the only `TomlFilterRegistry` caller of
// it) and the `REGISTRY` / `MATCH_RULES` `LazyLock` statics.

bool is_rtk_reserved_command(std::string_view name);

// ---------------------------------------------------------------------------
// Singleton (lazy-loaded, one-time cost)
// ---------------------------------------------------------------------------

// Rust: `static REGISTRY: LazyLock<TomlFilterRegistry>` — private; it is the
// function-local static of `find_matching_filter`, which lives in
// toml_filter.cpp.
//
// Rust: `static MATCH_RULES: LazyLock<(RegexSet, Vec<Option<Regex>>)>` — private,
// likewise the function-local static of `command_matches_filter` and of
// `build_match_rules`.

bool toml_disabled();

std::vector<std::pair<std::string, std::string>> active_filter_summaries(std::string_view content);

std::optional<std::string> filter_parse_error(std::string_view content);

bool command_matches_filter(std::string_view command);

// ---------------------------------------------------------------------------
// Public API — pure functions (testable without global state)
// ---------------------------------------------------------------------------

/// Find the first matching filter in a slice. O(N) on the number of filters.
/// Tests should call this directly with a local filter list.
const CompiledFilter* find_filter_in(std::string_view command,
                                     const std::vector<CompiledFilter>& filters);

/// Apply a compiled filter pipeline to raw stdout. Pure String -> String.
///
/// Pipeline stages (in order):
///   1. strip_ansi           — remove ANSI escape codes
///   2. replace              — regex substitutions, line-by-line, chainable
///   3. match_output         — short-circuit if blob matches a pattern
///   4. strip/keep_lines     — filter lines by regex
///   5. truncate_lines_at    — truncate each line to N chars
///   6. head/tail_lines      — keep first/last N lines
///   7. max_lines            — absolute line cap
///   8. on_empty             — message if result is empty
std::string apply_filter(const CompiledFilter& filter, std::string_view stdout);

// #[derive(Debug, PartialEq)]
/// `enum Lossiness` — an enum with data: the structs named after its variants,
/// held in a `std::variant`, so the variants keep their Rust spelling. Rust's
/// derived `Debug` is printed only by the test module's
/// `panic!("expected Tail, got {:?}", other)`; `PartialEq` is the defaulted
/// `operator==` below. `std::variant`'s `==` compares alternatives, so each
/// nested struct needs its own defaulted `operator==` for it to compile.
class Lossiness {
 public:
  struct None {
    bool operator==(const None&) const = default;
  };

  struct Tail {
    /// `tail -n +{tail_offset}` over `tee_payload` reproduces the dropped lines,
    /// up to the tee `max_file_size` cap (larger payloads are truncated in the tee file).
    std::string tee_payload;
    size_t tail_offset = 0;

    bool operator==(const Tail&) const = default;
  };

  struct Whole {
    bool operator==(const Whole&) const = default;
  };

  Lossiness(None v) : v_(v) {}             // NOLINT: Lossiness::None
  Lossiness(Tail v) : v_(std::move(v)) {}  // NOLINT: Lossiness::Tail
  Lossiness(Whole v) : v_(v) {}            // NOLINT: Lossiness::Whole

  bool operator==(const Lossiness&) const = default;

  /// The variant, for the `matches!` / `match` at the call sites.
  const std::variant<None, Tail, Whole>& value() const { return v_; }

 private:
  std::variant<None, Tail, Whole> v_;
};

std::pair<std::string, Lossiness> apply_filter_with_info(const CompiledFilter& filter,
                                                         std::string_view stdout);

// ---------------------------------------------------------------------------
// rtk verify — inline test execution
// ---------------------------------------------------------------------------

/// Run inline tests from loaded TOML files (builtin + project-local).
///
/// - `filter_name_opt`: if `Some`, only run tests for that filter name.
/// - Returns `VerifyResults` with all outcomes and filters that have no tests.
VerifyResults run_filter_tests(std::optional<std::string_view> filter_name_opt);

// ---------------------------------------------------------------------------
// Convenience wrapper (uses singleton — for run_fallback)
// ---------------------------------------------------------------------------

/// Find a matching filter from the global registry. Initialises the registry
/// lazily on first call. Returns `nullptr` if no filter matches.
const CompiledFilter* find_matching_filter(std::string_view command);

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

/// Private items the file's own test module reaches through `use super::*`.
namespace detail {

/// A filter selects on `argv[0]`, but its regex runs against the whole command
/// line. A top-level branch that does not start with `^` therefore matches a
/// path component or wrapper argument mid-line, so `timeout 5 /usr/bin/liquibase
/// update` activates the liquibase filter and rewrites the wrapper instead.
bool is_fully_anchored(std::string_view pattern);

/// private in Rust. `run_filter_tests` and the test module both call it.
void collect_test_outcomes(std::string_view content,
                           std::optional<std::string_view> filter_name_opt,
                           std::vector<TestOutcome>& outcomes,
                           std::vector<std::string>& all_filter_names,
                           std::unordered_set<std::string>& tested_filter_names);

#ifdef RTK_TEST
/// test-visible: private in Rust (`#[cfg(test)] fn match_patterns_in`).
std::vector<std::string> match_patterns_in(std::string_view content);
#endif

}  // namespace detail

}  // namespace rtk::core::toml_filter
