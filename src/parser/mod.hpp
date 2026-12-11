// Parser infrastructure for tool output transformation
//
// This module provides a unified interface for parsing tool outputs with graceful degradation:
// - Tier 1 (Full): Complete JSON parsing with all fields
// - Tier 2 (Degraded): Partial parsing with warnings
// - Tier 3 (Passthrough): Raw output truncation with error marker
//
// The three-tier system ensures RTK never returns false data silently.
//
// Mapping notes:
//  * `enum ParseResult<T> { Full(T), Degraded(T, Vec<String>), Passthrough(String) }`
//    has data, so it becomes `std::variant<Full<T>, Degraded<T>, Passthrough>`
//    behind a class of that name. The three structs keep the variant names and
//    convert implicitly (`return Full{data};`, `return Passthrough{raw};`,
//    `return Degraded{data, warnings};`, and the bare `return data;` of Rust's
//    `Ok`-style arms), so a Rust `match` becomes `if (auto* f = r.full()) .. ;
//    else if (auto* d = r.degraded()) .. ; else ..`. The `impl<T> ParseResult<T>`
//    methods (`unwrap`, `tier`, `is_ok`, `map`, `warnings`) are members.
//  * `pub trait OutputParser: Sized { type Output; fn parse(input: &str) ->
//    ParseResult<Self::Output>; fn parse_with_tier(input: &str, max_tier: u8) ->
//    ParseResult<Self::Output> { .. } }` is a static trait — no `self`, one
//    associated type, one provided method. It becomes the concept
//    `OutputParser` plus the function template `parse_with_tier<Parser>`:
//      - an abstract class would give every parser an object and a vtable
//        although parsers are never instantiated (`VitestParser::parse(s)`);
//      - CRTP is ill-formed here, because `parse_with_tier` names
//        `Self::Output`/`Self::parse` and the base would be instantiated while
//        the derived class is still incomplete.
//    A parser keeps its Rust shape — `struct VitestParser { using Output =
//    TestResult; static ParseResult<Output> parse(std::string_view); };` — and
//    call sites read `VitestParser::parse(input)` and
//    `parse_with_tier<VitestParser>(input, 2)`.
//
// The file's own test module reaches only items declared here: `Full`,
// `Degraded`, `Passthrough`, `ParseResult`, `truncate_output` and
// `extract_json_object`. It also does `serde_json::from_str::<Value>(extracted)`
// on a slice of its own input, which is why `extract_json_object` returns a
// `std::string_view` into its argument rather than an owned string.
#pragma once

#include "compat/json.hpp"
#include "compat/result.hpp"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "parser/formatter.hpp"
#include "parser/types.hpp"

namespace rtk::parser {

// `pub use formatter::{FormatMode, TokenFormatter};`
using formatter::FormatMode;
using formatter::from_verbosity;
using formatter::format;
using formatter::TokenFormatter;
// `pub use types::*;`
using types::Dependency;
using types::DependencyState;
using types::TestFailure;
using types::TestResult;

/// Tier 1: Full parse with complete structured data
template <typename T>
struct Full {
  T data;
};

/// Tier 2: Degraded parse with partial data and warnings
template <typename T>
struct Degraded {
  T data;
  std::vector<std::string> warnings;
};

/// Tier 3: Passthrough - parsing failed, returning truncated raw output
struct Passthrough {
  std::string raw;
};

/// Truncate output using configured passthrough limit
/// (declared before ParseResult, which its `parse_with_tier` user calls)
std::string truncate_passthrough(std::string_view output);

/// Parse result with degradation tier
template <typename T>
class ParseResult {
 public:
  // Rust writes `ParseResult::Full(data)`, `ParseResult::Degraded(data, warnings)`,
  // `ParseResult::Passthrough(raw)`; here the variant struct named after the
  // variant converts implicitly, so the same expressions read
  // `Full{data}`, `Degraded{data, warnings}`, `Passthrough{raw}` and are valid
  // both in a `return` and in a `ParseResult<T> v = ...;`.
  ParseResult(Full<T> f) : v_(std::move(f)) {}      // NOLINT
  ParseResult(Degraded<T> d) : v_(std::move(d)) {}  // NOLINT
  ParseResult(Passthrough p) : v_(std::move(p)) {}  // NOLINT

  /// Unwrap the parsed data, panicking on Passthrough
  T unwrap() && {
    if (auto* data = std::get_if<Degraded<T>>(&v_)) return std::move(data->data);
    if (auto* data = std::get_if<Full<T>>(&v_)) return std::move(data->data);
    rtk::panic("Called unwrap on Passthrough result");
  }
  T unwrap() const& {
    if (auto* data = std::get_if<Degraded<T>>(&v_)) return data->data;
    if (auto* data = std::get_if<Full<T>>(&v_)) return data->data;
    rtk::panic("Called unwrap on Passthrough result");
  }

  /// Get the tier level (1 = Full, 2 = Degraded, 3 = Passthrough)
  uint8_t tier() const { return static_cast<uint8_t>(v_.index() + 1); }

  /// Check if parsing succeeded (Full or Degraded)
  bool is_ok() const { return !std::holds_alternative<Passthrough>(v_); }

  /// Map the parsed data while preserving tier
  template <typename F>
  ParseResult<std::invoke_result_t<F, const T&>> map(F&& f) const {
    using U = std::invoke_result_t<F, const T&>;
    if (auto* full = std::get_if<Full<T>>(&v_)) {
      return ParseResult<U>(Full<U>{f(full->data)});
    }
    if (auto* degraded = std::get_if<Degraded<T>>(&v_)) {
      return ParseResult<U>(Degraded<U>{f(degraded->data), degraded->warnings});
    }
    return ParseResult<U>(Passthrough{std::get<Passthrough>(v_).raw});
  }

  /// Get warnings if Degraded tier
  std::vector<std::string> warnings() const {
    if (auto* degraded = std::get_if<Degraded<T>>(&v_)) return degraded->warnings;
    return {};
  }

  /// The `match self { ParseResult::Full(data) => .. }` arms.
  const Full<T>* full() const { return std::get_if<Full<T>>(&v_); }
  const Degraded<T>* degraded() const { return std::get_if<Degraded<T>>(&v_); }
  const Passthrough* passthrough() const { return std::get_if<Passthrough>(&v_); }
  Full<T>* full() { return std::get_if<Full<T>>(&v_); }
  Degraded<T>* degraded() { return std::get_if<Degraded<T>>(&v_); }
  Passthrough* passthrough() { return std::get_if<Passthrough>(&v_); }

 private:
  std::variant<Full<T>, Degraded<T>, Passthrough> v_;
};

/// Unified parser trait for tool outputs: the associated type `Output` and the
/// static `parse` a parser type must provide.
template <typename P>
concept OutputParser = requires(std::string_view input) {
  typename P::Output;
  { P::parse(input) } -> std::same_as<ParseResult<typename P::Output>>;
};

/// Parse with explicit tier preference (for testing/debugging)
/// (the trait's provided `parse_with_tier`)
template <OutputParser P>
ParseResult<typename P::Output> parse_with_tier(std::string_view input, uint8_t max_tier) {
  auto result = P::parse(input);
  if (result.tier() > max_tier) {
    // Force degradation to passthrough if exceeds max tier
    return Passthrough{truncate_passthrough(input)};
  }
  return result;
}

/// Truncate output to max length with ellipsis
std::string truncate_output(std::string_view output, size_t max_chars);

/// Helper to emit degradation warning
void emit_degradation_warning(std::string_view tool, std::string_view reason);

/// Helper to emit passthrough warning
void emit_passthrough_warning(std::string_view tool, std::string_view reason);

/// Extract a complete JSON object from input that may have non-JSON prefix (pnpm banner, dotenv messages, etc.)
///
/// Strategy:
/// 1. Find `"numTotalTests"` (vitest-specific marker) or first standalone `{`
/// 2. Brace-balance forward to find matching `}`
/// 3. Return slice containing complete JSON object
///
/// Handles: nested braces, string escapes, pnpm prefixes, dotenv banners
///
/// Returns `None` if no valid JSON object found.
std::optional<std::string_view> extract_json_object(std::string_view input);

}  // namespace rtk::parser
