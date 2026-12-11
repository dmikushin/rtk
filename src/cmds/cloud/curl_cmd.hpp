//! Runs curl and condenses long output for human consumption.
//!
//! For pipes / redirects (non-TTY) and JSON bodies the full response is passed
//! through unchanged — truncating mid-stream would break downstream parsers.
//! The condensed-form-with-tee-hint path is reserved for non-JSON bodies on
//! a real terminal where a human reads the output and the tee file gives the
//! LLM a way to recover the raw response.
//!
//! Binary downloads (any non-UTF-8 byte sequence) are written through to
//! stdout as raw bytes, bypassing the UTF-8 lossy conversion that would
//! otherwise replace non-UTF-8 bytes with U+FFFD and corrupt the stream
//! (`#1087`).
#pragma once

#include "compat/result.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace rtk::cmds::cloud::curl_cmd {

inline constexpr size_t MAX_RESPONSE_SIZE = 500;

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// Returns `true` if `bytes` is not valid UTF-8 — which is exactly the
/// condition under which `from_utf8_lossy` would replace invalid bytes
/// with U+FFFD and corrupt downstream consumers (`#1087`).
///
/// This is correct by construction: the only reason to passthrough raw
/// bytes is to avoid the lossy conversion, and the only bytes that suffer
/// from it are the non-UTF-8 ones.
bool is_binary(std::string_view bytes);

/// Rust: `struct FilterResult<'a> { content: Cow<'a, str>, tee_hint: Option<String> }`.
///
/// `Cow` is a `std::variant`: `Borrowed` keeps a view of the input, `Owned`
/// holds the built string. The Rust test module reads `result.content` through
/// `&*` and `matches!(.., Cow::Borrowed(_))`, so both arms stay nameable.
struct FilterResult {
  std::variant<std::string_view, std::string> content;
  std::optional<std::string> tee_hint;

  /// `&*result.content`.
  std::string_view view() const {
    return std::holds_alternative<std::string_view>(content) ? std::get<std::string_view>(content)
                                                             : std::string_view(std::get<std::string>(content));
  }
  bool is_borrowed() const { return std::holds_alternative<std::string_view>(content); }
};

// test-visible: private in Rust
FilterResult filter_curl_output(std::string_view raw, bool is_tty);

}  // namespace detail

}  // namespace rtk::cmds::cloud::curl_cmd
