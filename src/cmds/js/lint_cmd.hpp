// Filters ESLint and Biome linter output, grouping violations by rule.
//
// Mapping notes:
//  * `#[derive(Debug, Deserialize, Serialize)]` structs declare both
//    `static rtk::Result<T> from_json(const json::Value&)` and
//    `json::Value to_json() const` (compat/json.hpp). `PylintDiagnostic` is
//    `#[derive(Deserialize)]` only. All are private in Rust; they are here
//    because the filters are written against them.
//  * `#[serde(rename = "type")]` on a field spelled `msg_type` is a comment on
//    the struct: the C++ field keeps Rust's name and `from_json` reads `"type"`.
//  * `#[allow(dead_code)]` marks fields nothing reads; they are kept (the
//    width of the struct is part of it) and marked as such.
//  * The `lint_cmd` entry point routes Python linters to `sqlfluff_cmd`,
//    `ruff_cmd` and `mypy_cmd`, whose headers do not exist yet — see the `.cpp`
//    for exactly what is deferred and the report for the status.
#pragma once

#include "compat/json.hpp"
#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::lint_cmd {

struct EslintMessage {
  std::optional<std::string> rule_id;
  uint8_t severity = 0;
  std::string message;
  size_t line = 0;
  size_t column = 0;

  static rtk::Result<EslintMessage> from_json(const json::Value& v);
  json::Value to_json() const;
};

struct EslintResult {
  std::string file_path;
  std::vector<EslintMessage> messages;
  size_t error_count = 0;
  size_t warning_count = 0;

  static rtk::Result<EslintResult> from_json(const json::Value& v);
  json::Value to_json() const;
};

struct PylintDiagnostic {
  std::string msg_type;  // "warning", "error", "convention", "refactor"
  // #[allow(dead_code)]
  std::string module;
  // #[allow(dead_code)]
  std::string obj;
  // #[allow(dead_code)]
  size_t line = 0;
  // #[allow(dead_code)]
  size_t column = 0;
  std::string path;
  std::string symbol;  // rule code like "unused-variable"
  // #[allow(dead_code)]
  std::string message;
  std::string message_id;  // e.g., "W0612"

  static rtk::Result<PylintDiagnostic> from_json(const json::Value& v);
};

/// `runner` is the package runner the user named (`bunx eslint`), or None when
/// nothing was named and lockfile detection applies.
rtk::Result<int32_t> run(std::optional<std::string_view> runner,
                         const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// Check if a linter is Python-based (uses pip/pipx, not npm/pnpm)
bool is_python_linter(std::string_view linter);

// test-visible: private in Rust
/// Strip package manager prefixes (npx, bunx, pnpm, pnpm exec, yarn) from args.
/// Returns the number of args to skip.
size_t strip_pm_prefix(const std::vector<std::string>& args);

// test-visible: private in Rust
/// The package runner named at the front of the args, if any. `bunx eslint`
/// and `pnpm exec eslint` both name one; a bare `exec` does not.
std::optional<std::string_view> named_runner(const std::vector<std::string>& args, size_t skip);

// test-visible: private in Rust
/// Detect the linter name from args (after stripping PM prefixes).
/// Returns the linter name and whether it was explicitly specified.
///
/// The name is either `"eslint"` (a literal) or the first argument, so the
/// returned view borrows either `args` or a string literal: `std::string_view`
/// covers both, exactly as `&'a str` does in Rust.
std::pair<std::string_view, bool> detect_linter(const std::vector<std::string>& args);

// test-visible: private in Rust
/// Filter ESLint JSON output - group by rule and file
std::string filter_eslint_json(std::string_view output);

// test-visible: private in Rust
/// Filter pylint JSON2 output - group by symbol and file
std::string filter_pylint_json(std::string_view output);

// test-visible: private in Rust
/// Filter generic linter output (fallback for non-ESLint linters)
std::string filter_generic_lint(std::string_view output);

// test-visible: private in Rust
/// Compact file path (remove common prefixes)
std::string compact_path(std::string_view path);

}  // namespace detail

}  // namespace rtk::cmds::js::lint_cmd
