// Strips comments and boilerplate from source code to save tokens.
//
// Mapping notes:
//  * `impl FromStr for FilterLevel` (`type Err = String`) is the free function
//    `from_str(std::string_view) -> rtk::Result<FilterLevel>`, whose error is
//    `Error::msg` carrying the same text; a C++ `enum class` cannot hold a
//    member.
//  * `impl std::fmt::Display for FilterLevel` is `to_string()` plus a
//    `fmt::formatter`, because `src/cmds/system/read.rs` prints the level with
//    `eprintln!("Reading: {} (filter: {})", ..)`.
//  * `pub trait FilterStrategy { fn filter(&self, ..) -> String; }` is an
//    abstract class with one pure virtual member. The three implementations
//    are empty structs in Rust (`pub struct NoFilter;`), values rather than
//    trait objects until `get_filter` boxes them; the C++ structs derive from
//    the base so that `NoFilter{}.filter(..)` and the boxed form both work.
//  * `pub use rtk_text::smart_truncate;` is a `using` declaration, and the
//    three `rtk_text::` uses in the aggressive filter's body become
//    `rtk::text::` calls (`cpp/src/text/lib.hpp`).
//  * `Option<&'static str>` is `std::optional<std::string_view>`.
//  * `impl Language { pub fn from_extension(..); pub fn comment_patterns(..) }`:
//    a C++ `enum class` cannot hold the members either, so they are the free
//    functions `from_extension(ext)` and `comment_patterns(lang)`.
//  * Private and reached by no test, so their bodies stay in filter.cpp, with
//    the `MULTIPLE_BLANK_LINES` `LazyLock` as a function-local static there:
//    `advance_triple_quote`, `has_interpolation_prefix`, `filter_python_minimal`
//    and the `MULTIPLE_BLANK_LINES` static.
#pragma once

#include "compat/result.hpp"
#include "text/lib.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::core::filter {

/// A filter level, as `rtk read --filter <level>` names it.
//
// #[derive(Debug, Clone, Copy, PartialEq, Eq)] — a scoped enum is copyable and
// comparable by default in C++.
enum class FilterLevel {
  None,
  Minimal,
  Aggressive,
};

/// `impl FromStr for FilterLevel`: `"none"`, `"minimal"`, `"aggressive"`,
/// matched case-insensitively. Any other value is the error
/// `Unknown filter level: {}`.
rtk::Result<FilterLevel> from_str(std::string_view s);

/// `impl std::fmt::Display for FilterLevel`.
std::string to_string(FilterLevel level);

// `pub enum Language` — declared here, defined below: `FilterStrategy::filter`
// names it by reference, so a forward declaration has to come first in C++, as
// the Rust file's own order requires. An opaque scoped-enum declaration needs
// its fixed underlying type spelled out, and the definition repeats it so both
// declare one type.
enum class Language : int;

/// `pub trait FilterStrategy { fn filter(&self, content: &str, lang: &Language) -> String; }`
class FilterStrategy {
 public:
  virtual ~FilterStrategy() = default;
  virtual std::string filter(std::string_view content, const Language& lang) const = 0;
};

/// `pub use rtk_text::smart_truncate;`
using rtk::text::smart_truncate;

/// `enum Language` — the twelve source languages `from_extension` knows, plus the
/// data formats that are never code-filtered and the unknown fallback.
enum class Language : int {
  Rust,
  Python,
  JavaScript,
  TypeScript,
  Go,
  C,
  Cpp,
  Java,
  Ruby,
  Shell,
  Data,
  Unknown,
};

/// impl Language
Language from_extension(std::string_view ext);

/// The comment syntax of one language, as `impl Language::comment_patterns`
/// reports it.
//
// #[derive(Debug, Clone)]
struct CommentPatterns {
  std::optional<std::string_view> line;
  std::optional<std::string_view> block_start;
  std::optional<std::string_view> block_end;
  std::optional<std::string_view> doc_line;
  std::optional<std::string_view> doc_block_start;
};

CommentPatterns comment_patterns(Language lang);

/// `pub struct NoFilter;` — `impl FilterStrategy for NoFilter` returns the
/// content unchanged.
struct NoFilter : FilterStrategy {
  std::string filter(std::string_view content, const Language& lang) const override;
};

/// `pub struct MinimalFilter;` — removes comments and block comments, keeps
/// docstrings, normalises runs of blank lines.
struct MinimalFilter : FilterStrategy {
  std::string filter(std::string_view content, const Language& lang) const override;
};

/// `pub struct AggressiveFilter;` — the minimal filter's output with
/// implementation bodies collapsed and non-signature lines dropped.
struct AggressiveFilter : FilterStrategy {
  std::string filter(std::string_view content, const Language& lang) const override;
};

/// A heap-allocated strategy for the given level, as `get_filter` returns it.
std::unique_ptr<FilterStrategy> get_filter(FilterLevel level);

}  // namespace rtk::core::filter

/// `format!("{}", level)` — needed by `eprintln!("Reading: {} (filter: {})", ..)`
/// in `src/cmds/system/read.rs`.
template <>
struct fmt::formatter<rtk::core::filter::FilterLevel> : fmt::formatter<std::string_view> {
  template <typename Ctx>
  auto format(rtk::core::filter::FilterLevel level, Ctx& ctx) const {
    return fmt::formatter<std::string_view>::format(rtk::core::filter::to_string(level), ctx);
  }
};
