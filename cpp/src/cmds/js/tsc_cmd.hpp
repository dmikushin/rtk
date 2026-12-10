// Filters TypeScript compiler errors, grouping them by file and error code.
//
// Mapping notes:
//  * `struct Diagnostic<'a>` borrows from the line it was parsed out of, so it
//    is `Diagnostic` holding `std::string_view`s: the returned value borrows
//    the `line` argument exactly as Rust's does.
//  * `clean_line` returns `Cow<'_, str>`; the C++ port returns `std::string`
//    (see core/stream.hpp's `BlockHandler::normalize_line`), which is the same
//    bytes and keeps `line.as_ref()` call sites as plain strings.
//  * `TscHandler` implements `BlockHandler` (core/stream.hpp) by inheriting it;
//    `BlockStreamFilter<TscHandler>` is the template that drives it.
//  * The test module reaches the private helpers, which are in `namespace detail`.
#pragma once

#include "compat/result.hpp"
#include "core/stream.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rtk::cmds::js::tsc_cmd {

/// `runner` is the package runner the user named (`bunx tsc`, `npx tsc`), or
/// None for a bare `rtk tsc` where nothing was specified and detection applies.
rtk::Result<int32_t> run(std::optional<std::string_view> runner,
                         const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

/// `struct Diagnostic<'a>` — borrows its slices from the line parsed.
struct Diagnostic {
  std::optional<std::string_view> file;
  std::optional<std::string_view> line;
  std::string_view code;
  std::string_view message;
};

// test-visible: private in Rust
/// Match default, `--pretty`, and file-less TypeScript diagnostics without allocating.
std::optional<Diagnostic> parse_diagnostic(std::string_view line);

// test-visible: private in Rust
void push_dump_line(std::string& summary, std::string_view line);

// test-visible: private in Rust
std::string clean_line(std::string_view line);

// test-visible: private in Rust
struct TscHandler : rtk::core::stream::BlockHandler {
  size_t error_count = 0;
  std::unordered_set<std::string> files;
  std::unordered_map<std::string, size_t> code_counts;

  static TscHandler new_();

  /// `--pretty` wraps every field in ANSI escapes; strip them once so
  /// matching and the emitted block both see plain text.
  std::string normalize_line(std::string_view line) const override;
  bool should_skip(std::string_view line) override;
  bool is_block_start(std::string_view line) override;
  bool is_block_continuation(std::string_view line,
                             const std::vector<std::string>& block) override;
  std::optional<std::string> format_summary(int32_t exit_code, std::string_view raw) const override;
};

}  // namespace detail

/// `pub(crate) fn filter_tsc_output` — the captured (non-streaming) filter.
std::string filter_tsc_output(std::string_view output);

}  // namespace rtk::cmds::js::tsc_cmd
