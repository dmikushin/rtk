//! Filters Ruff linter and formatter output.
#pragma once

#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::cmds::python::ruff_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// Filter ruff check JSON output - group by rule and file
std::string filter_ruff_check_json(std::string_view output);

/// Filter ruff format output - show files that need formatting
std::string filter_ruff_format(std::string_view output);

namespace detail {

// Everything below is private in Rust; this file's own test module reaches it through
// `use super::*`, and the other files that call into this module (`format_cmd`,
// `lint_cmd`, `pipe_cmd`) reach the two `pub` filters above.

// test-visible: private in Rust
inline constexpr std::string_view RUFF_SUBCOMMANDS[] = {
    "analyze",
    "check",
    "clean",
    "config",
    "format",
    "generate-shell-completion",
    "help",
    "linter",
    "rule",
    "server",
    "version",
};

// test-visible: private in Rust
/// `Ruff's global options (`ruff --help`, 0.17): `--config` and `--color` consume a separate
/// value, the rest are booleans. Help and version are global too, but the scan answers them
/// first (`requests_top_level`).`
inline constexpr rtk::core::arg_tokenizer::Flag RUFF_GLOBAL_FLAGS[] = {
    rtk::core::arg_tokenizer::Flag::long_("color").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::long_("config").takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::long_("isolated"),
    rtk::core::arg_tokenizer::Flag::pair("q", "quiet"),
    rtk::core::arg_tokenizer::Flag::pair("s", "silent"),
    rtk::core::arg_tokenizer::Flag::pair("v", "verbose"),
};

// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::FlagTable RUFF_GLOBAL_FLAG_TABLES[] = {
    RUFF_GLOBAL_FLAGS};

// test-visible: private in Rust
/// The grammar ruff's arguments are read with before the subcommand.
inline constexpr rtk::core::arg_tokenizer::Grammar RUFF_GLOBAL_GRAMMAR =
    rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix,
                                            RUFF_GLOBAL_FLAG_TABLES);

/// How an invocation routes once global option values are consumed.
///
/// `#[derive(Clone, Copy, Debug)] enum RuffRoute` — an enum with data, so a tagged class whose
/// accessors carry the Rust variant names (the shape `discover::registry::Classification` uses).
class RuffRoute {
 public:
  /// Run `ruff check`. `explicit_at` is the index of the user's `check`
  /// token when present, so it can be forwarded without duplication.
  struct Check {
    std::optional<size_t> explicit_at;

    bool operator==(const Check&) const = default;
  };
  /// An explicit non-check subcommand at `at`; forwarded verbatim.
  struct Subcommand {
    size_t at = 0;

    bool operator==(const Subcommand&) const = default;
  };
  /// Forwarded verbatim with its whole stdout: a help or version flag read
  /// before any subcommand, path or check-only option, or a `--` that only
  /// global options precede.
  struct TopLevel {
    bool operator==(const TopLevel&) const = default;
  };

  using Value = std::variant<Check, Subcommand, TopLevel>;

  RuffRoute(Check v) : value(std::move(v)) {}            // NOLINT: Check { .. }
  RuffRoute(Subcommand v) : value(std::move(v)) {}       // NOLINT: Subcommand { .. }
  RuffRoute(TopLevel v) : value(std::move(v)) {}         // NOLINT: TopLevel

  /// `if let RuffRoute::Check { explicit_at } = route`
  const Check* check() const { return std::get_if<Check>(&value); }
  const Subcommand* subcommand() const { return std::get_if<Subcommand>(&value); }
  const TopLevel* top_level() const { return std::get_if<TopLevel>(&value); }

  Value value;
};

// test-visible: private in Rust
/// Route an invocation through the shared tokenizer, consuming the values of
/// ruff's value-taking global options so an option value is never mistaken
/// for the subcommand or a path.
RuffRoute route_ruff_args(const std::vector<std::string>& args);

// test-visible: private in Rust
/// The complete argument vector rtk passes to ruff.
std::vector<std::string> plan_ruff_command(const std::vector<std::string>& args);

// test-visible: private in Rust
bool is_analyze_graph_invocation(const std::vector<std::string>& args);

// test-visible: private in Rust
std::string filter_ruff_output(const std::vector<std::string>& args, std::string_view stdout_);

// test-visible: private in Rust
/// Compact file path (remove common prefixes)
std::string compact_path(std::string_view path);

}  // namespace detail

}  // namespace rtk::cmds::python::ruff_cmd
