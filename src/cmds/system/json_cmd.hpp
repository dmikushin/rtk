//! Inspects JSON structure without showing values, saving tokens on large payloads.
#pragma once

#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/result.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace rtk::cmds::system::json_cmd {

/// Show JSON (compact with values by default, or keys-only with --keys-only)
rtk::Result<rtk::Unit> run(const rtk::Path& file, size_t max_depth, bool schema_only,
                           uint8_t verbose);

/// Show JSON from stdin
rtk::Result<rtk::Unit> run_stdin(size_t max_depth, bool schema_only, uint8_t verbose);

/// Parse a JSON string and return compact representation with values preserved.
/// Long strings are truncated, arrays are summarized.
rtk::Result<std::string> filter_json_compact(std::string_view json_str, size_t max_depth);

/// Parse a JSON string and return its schema representation (types only, no values).
/// Useful for piping JSON from other commands (e.g., `gh api`, `curl`).
rtk::Result<std::string> filter_json_string(std::string_view json_str, size_t max_depth);

namespace detail {

// test-visible: private in Rust
rtk::Result<rtk::Unit> validate_json_extension(const rtk::Path& file);

// test-visible: private in Rust
std::string compact_json(const rtk::json::Value& value, size_t depth, size_t max_depth);

// test-visible: private in Rust
std::string extract_schema(const rtk::json::Value& value, size_t depth, size_t max_depth);

/// Rust returns `Cow<'_, str>` borrowed from `key`; the C++ return is a view into `key` in the
/// bare case and an owned allocation otherwise. The `std::string` overload below is what a call
/// site uses when the owned branch has to outlive `key`.
// test-visible: private in Rust
std::string schema_key(std::string_view key);

/// `render_json` — private in Rust, reached by this file's test module through `use super::*`.
///
/// Rust returns `Cow<'a, str>`; the C++ return names which of the two it is with `borrowed`, so
/// `test_render_json_fallback_strips_bom_when_filtered_is_larger` can assert the zero-copy arm
/// exactly as it asserts `matches!(shown, Cow::Borrowed(_))`.
// test-visible: private in Rust
struct Rendered {
  std::string text;
  bool borrowed = false;  // rust: the Cow::Borrowed(content) arm
};
// test-visible: private in Rust
rtk::Result<Rendered> render_json(std::string_view content, size_t max_depth, bool schema_only);

/// `MAX_SCHEMA_KEYS`: keys rendered per object.
// test-visible: private in Rust (the tests build objects right at the cap)
inline constexpr size_t MAX_SCHEMA_KEYS = 16;

}  // namespace detail

}  // namespace rtk::cmds::system::json_cmd
