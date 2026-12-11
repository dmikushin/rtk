// Shows users how many tokens RTK has saved them over time.
//
// Mapping notes:
//  * `#[cfg(windows)] fn requires_plain_console_output` and
//    `#[cfg(windows)] pub(crate) fn configure_console_color` are dropped with the
//    rest of the `#[cfg(windows)]` code (PORTING.md, "Platform"); the latter's
//    only test is `#[cfg(windows)]` too, so nothing is lost. lib.rs calls
//    `configure_console_color` under the same `#[cfg(windows)]`, and that call
//    goes with it.
//  * `enum WatchDispatch { Tui, TextFallback, Text }` is private in Rust but the
//    test module matches on it (`matches!(watch_dispatch(..), TextFallback)`), so
//    it and `watch_dispatch` are in `namespace detail`.
//  * `recall_verdict`, `command_time_label`, `failure_location`, `render_failures`
//    and the two consts the tests read (`VERDICT_MIN_ELISIONS`,
//    `VERDICT_WIDTH`) are in `detail` for the same reason. `ISSUES_URL` is
//    private and reached only from `show_recall_stats`, so it stays in gain.cpp.
//  * The `#[derive(Serialize)] struct ExportData` / `ExportSummary` exist only to
//    be `serde_json::to_string_pretty`'d inside `export_json` and no test touches
//    them: they stay in gain.cpp with their `to_json()` bodies.
//  * `run` takes 17 parameters because Rust does; no builder object is invented.
#pragma once

#include "compat/result.hpp"
#include "core/tracking.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace rtk::analytics::gain {

/// The `--reset` action, shared by every `rtk gain` arm so no flag
/// combination can silently drop it. Returns whether the reset ran.
Result<bool> run_reset(bool yes);

Result<Unit> run(
    bool project,  // added: per-project scope flag
    bool graph,
    bool history,
    bool quota,
    std::string_view tier,
    bool daily,
    bool weekly,
    bool monthly,
    bool all,
    std::string_view format,
    bool failures,
    bool recalls,
    bool reset,
    bool yes,
    bool watch,
    uint8_t _verbose);

// ---------------------------------------------------------------------------
// Test-visible private items (`#[cfg(test)] mod tests` reaches these)
// ---------------------------------------------------------------------------

namespace detail {

/// `enum WatchDispatch`
enum class WatchDispatch {
  Tui,
  TextFallback,
  Text,
};

// test-visible: private in Rust
WatchDispatch watch_dispatch(bool watch, bool stdout_is_tty);

// test-visible: private in Rust
/// `const VERDICT_MIN_ELISIONS: i64 = 5;`
inline constexpr int64_t VERDICT_MIN_ELISIONS = 5;

// test-visible: private in Rust
/// `const VERDICT_WIDTH: usize = 14;`
inline constexpr size_t VERDICT_WIDTH = 14;

// test-visible: private in Rust
/// Bands match `colorize_recall_rate` so the colour and the wording never disagree.
std::string_view recall_verdict(int64_t elisions, int64_t recalls);

// test-visible: private in Rust
std::string command_time_label(std::string_view command, uint64_t avg_time_ms);

// test-visible: private in Rust
std::optional<std::string> failure_location(std::string_view project_path,
                                            std::optional<std::string_view> project_scope);

// test-visible: private in Rust
/// The `rtk gain --failures` report, scoped to `project_scope` when given.
std::string render_failures(const core::tracking::ParseFailureSummary& summary,
                            std::optional<std::string_view> project_scope);

}  // namespace detail

}  // namespace rtk::analytics::gain
