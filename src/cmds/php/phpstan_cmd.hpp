// PHPStan static analysis filter.
//
// Injects `--error-format=json` for structured output, parses errors grouped by
// file and sorted by error count. Falls back to text parsing when the user
// specifies a custom format or when injected JSON output fails to parse.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::php::phpstan_cmd {

// ── Public entry point ───────────────────────────────────────────────────────

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// `pub(crate)` in Rust: `pipe_cmd` calls both directly.
std::string filter_phpstan_json(std::string_view output);

std::string filter_phpstan_text(std::string_view output);

/// The file's own tests reach these through `use super::*`.
namespace detail {

// test-visible: private in Rust
/// `enum ErrorFormat` — which `--error-format` the user requested, if any.
enum class ErrorFormat {
  /// No format flag — rtk injects `--error-format=json`.
  Unspecified,
  /// User explicitly asked for json — keep it, don't duplicate the flag.
  Json,
  /// User asked for a non-json format — leave args alone, use the text filter.
  Custom,
};

// test-visible: private in Rust
/// True when the invocation runs the `analyse`/`analyze` subcommand. The
/// subcommand may appear after global options (`phpstan -c x.neon analyse src/`),
/// so scan every arg rather than just the first.
bool is_analyse_command(const std::vector<std::string>& args);

// test-visible: private in Rust
/// Parse `--error-format=<v>` / `--error-format <v>` from the args.
ErrorFormat detect_error_format(const std::vector<std::string>& args);

// test-visible: private in Rust
/// Compact a PHP file path to its last two components (`dir/File.php`),
/// which is enough context across frameworks without a per-convention list.
std::string compact_php_path(std::string_view path);

}  // namespace detail

}  // namespace rtk::cmds::php::phpstan_cmd
