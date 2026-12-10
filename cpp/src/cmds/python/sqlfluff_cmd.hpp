//! Filters SQLFluff SQL linter output.
//!
//! `plan` is the single statement of how rtk invokes sqlfluff and how it
//! reads the result back; both `rtk sqlfluff ...` and `rtk lint sqlfluff ...`
//! go through it so the two entry points cannot drift apart.
#pragma once

#include "compat/result.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::python::sqlfluff_cmd {

/// How rtk should invoke sqlfluff, and how to read the result back.
///
/// Both entry points - `rtk sqlfluff ...` and `rtk lint sqlfluff ...` - build
/// one of these and hand it the raw stdout afterwards, so the "is this lint
/// JSON?" decision is stated once instead of once per call site.
struct Invocation {
  /// Full sqlfluff argv (subcommand included), with `--format json` appended
  /// when rtk owns the output format.
  std::vector<std::string> args;
  /// Whether stdout is expected to be `sqlfluff lint --format json` output.
  /// Private in Rust; `render` is the only reader, and it is a member.
  bool expect_json = false;

  /// Render sqlfluff's stdout for display.
  ///
  /// `exit_code` only disambiguates output the filter could not read. It
  /// never suppresses the summary on its own: sqlfluff exits 1 whenever it
  /// finds violations, which is the normal case this filter exists for.
  std::string render(std::string_view stdout_, int32_t exit_code) const;
};

/// Build the sqlfluff invocation for a user-supplied argv (tool name excluded).
Invocation plan(const std::vector<std::string>& args);

/// Build the invocation for `rtk lint sqlfluff ...`.
///
/// The generic lint command supplies the linter name separately, so an
/// unrecognised first positional is a lint path or option value. Known
/// SQLFluff subcommands still pass through unchanged, preserving the direct
/// command's meaning for `parse`, `fix`, and the other native commands.
Invocation plan_for_lint(const std::vector<std::string>& args);

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// Filter `sqlfluff lint --format json` output - group violations by rule and file.
///
/// Used where no exit code is available (pipes, direct re-entry); any parse
/// failure is then a genuine filter failure.
std::string filter_sqlfluff_lint_json(std::string_view output);

namespace detail {

// test-visible: private in Rust
/// Cap classes from the shared truncation policy (`src/core/README.md`).
inline constexpr size_t MAX_REPORTED_RULES = rtk::core::truncate::CAP_WARNINGS;
// test-visible: private in Rust
inline constexpr size_t MAX_REPORTED_FILES = rtk::core::truncate::CAP_WARNINGS;

// test-visible: private in Rust
/// Compact file path for dbt/SQL projects, preserving meaningful directory prefixes.
std::string compact_path(std::string_view path);

}  // namespace detail

}  // namespace rtk::cmds::python::sqlfluff_cmd
