// Token-efficient formatting trait for canonical types
//
// Mapping notes:
//  * `pub trait TokenFormatter` has three required methods and one provided one.
//    The three are members of the two implementors, `TestResult` and
//    `DependencyState` (declared in parser/types.hpp, defined in formatter.cpp),
//    and the provided `format(mode)` is *also* a member of each, with its one
//    body here as `format(value, mode)` — so every Rust call site
//    (`data.format(mode)`, `data.format_compact()`) is written identically in
//    C++ and the dispatch is not duplicated per type. The concept
//    `TokenFormatter` names the requirement, as the trait does.
//    It is deliberately not an abstract class: both implementors are built in
//    Rust with struct literals (`TestResult { total: .., .. }`) and a base class
//    would make them non-aggregates, breaking those literals.
//  * `impl FormatMode { pub fn from_verbosity(..) }`: a C++ `enum class` cannot
//    hold a member function, so it becomes the free function `from_verbosity(v)`;
//    `FormatMode::from_verbosity(verbose)` becomes `from_verbosity(verbose)`.
//
// `const MAX_DEPS_LISTING: usize = CAP_INVENTORY;` is private in Rust and no test
// reaches it, so it stays in formatter.cpp reading `core::truncate::CAP_INVENTORY`.
#pragma once

#include <concepts>
#include <cstdint>
#include <string>

namespace rtk::parser::formatter {

/// Output formatting modes
enum class FormatMode {
  /// Ultra-compact: Summary only (default)
  Compact,
  /// Verbose: Include details
  Verbose,
  /// Ultra-compressed: Symbols and abbreviations
  Ultra,
};

/// impl FormatMode
FormatMode from_verbosity(uint8_t verbosity);

/// Trait for formatting canonical types into token-efficient strings
template <typename T>
concept TokenFormatter = requires(const T& t) {
  { t.format_compact() } -> std::same_as<std::string>;
  { t.format_verbose() } -> std::same_as<std::string>;
  { t.format_ultra() } -> std::same_as<std::string>;
};

/// Format according to mode: the single body of the trait's provided `format`,
/// which each implementor's `format(mode)` member forwards to.
template <TokenFormatter T>
std::string format(const T& value, FormatMode mode) {
  switch (mode) {
    case FormatMode::Compact:
      return value.format_compact();
    case FormatMode::Verbose:
      return value.format_verbose();
    case FormatMode::Ultra:
      return value.format_ultra();
  }
  return {};
}

}  // namespace rtk::parser::formatter
