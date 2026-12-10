// Filters Go command output — test results, build errors, vet warnings.
//
// Mapping notes:
//  * `struct GoTestEvent`, `struct PackageResult` and every other item private in Rust stay in
//    the `.cpp` except the ones this file's test module reaches through `use super::*`, which
//    sit in `namespace detail`.
//  * `#[derive(Deserialize)] struct GoTestEvent` has no field-level counterpart here: it is
//    private, so its `static rtk::Result<GoTestEvent> from_json(const rtk::json::Value&)` is
//    declared and defined in the `.cpp` (see `compat/json.hpp` for the mapping).
//  * `fn filter_go_test_json(&str) -> String` and friends are `pub(crate)` and are called by
//    `cmds::system::pipe_cmd`, so they are declared here.
//  * `enum GoTool` carries no data, so it is an `enum class`; it is private in Rust but the test
//    module names it, which is what puts it in `detail`.
//  * `match_go_tool` returns `Option<(GoTool, &[OsString])>`: the borrow of `args` becomes a
//    `std::span` over the caller's vector, which must outlive the result.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::go::go_cmd {

rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_build(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_vet(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_other(const std::vector<std::string>& args, uint8_t verbose);

/// Auto-detect only a leading Go stream, not events quoted inside other text.
/// Cold-cache downloads may precede events; arbitrary prose, Markdown fences and
/// diff headers must instead keep the whole input on the lossless fallback path.
/// Build events alone are not a test report and must retain their diagnostics.
bool is_go_test_json(std::string_view input);

/// Reduce piped test events while retaining unrelated or unrecognized records.
/// This adapter deliberately leaves the runner's reducer and completeness
/// semantics unchanged; a partial stream still reports only the events seen.
std::string filter_go_test_pipe(std::string_view input);

/// Parse go test -json output (NDJSON format)
std::string filter_go_test_json(std::string_view output);

/// Filter go build output - show only errors
std::string filter_go_build(std::string_view output);

namespace detail {

// test-visible: private in Rust
/// Known `go tool` subcommands that RTK provides filtered output for.
enum class GoTool {
  GolangciLint,
};

// test-visible: private in Rust
/// `fn GoTool::from_name(name: &str) -> Option<Self>`
std::optional<GoTool> go_tool_from_name(std::string_view name);

// test-visible: private in Rust
/// If the first arg is `tool` identify if it is a tool we already handle.
std::optional<std::pair<GoTool, std::span<const std::string>>> match_go_tool(
    const std::vector<std::string>& args);

// test-visible: private in Rust
bool has_golangci_format_flag(std::span<const std::string> args);

// test-visible: private in Rust
std::string filter_go_build_with_exit(std::string_view output, int32_t exit_code);

// test-visible: private in Rust
/// Filter go vet output - show issues
std::string filter_go_vet(std::string_view output);

// test-visible: private in Rust
bool is_go_build_error_line(std::string_view line);

// test-visible: private in Rust
/// Compact package name (remove long paths)
std::string compact_package_name(std::string_view package);

}  // namespace detail

}  // namespace rtk::cmds::go::go_cmd
