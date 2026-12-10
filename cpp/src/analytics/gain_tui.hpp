// `rtk gain --watch`: a live, full-screen dashboard over the same source
// the static `rtk gain` view reads -- RTK's command-filtering DB
// (`core::tracking::Tracker`). Refreshes on a timer; `q`/Esc/
// Ctrl-C quits, `r` forces an immediate refresh.
//
// Opt-in only (`--watch`), so this never touches the plain-text default
// view or the <10ms startup budget the rest of `rtk` is held to.
//
// Mapping notes:
//  * The renderer is rewritten on FTXUI instead of ratatui (PORTING.md does not
//    port third-party UI libraries). Only the entry point keeps its Rust
//    signature — `pub fn run(project_scope: Option<&str>) -> Result<()>` becomes
//    `Result<Unit> run(std::optional<std::string_view> project_scope)` — because
//    that is the only thing analytics/gain.rs calls.
//  * `State` and `draw` are private in Rust, but this file's test module (the
//    frame-rendering test PORTING.md's brief asks for) builds a `State` and
//    renders `draw` into a fixed `ftxui::Screen`, so both are in
//    `namespace detail`. `refresh`, `event_loop`, the palette and the tier
//    thresholds stay in gain_tui.cpp: the test reaches them through `refresh`.
//  * ratatui's `Frame` argument of `draw(f: &mut Frame, state: &State)`
//    disappears: FTXUI renders an element tree, so `draw` returns it.
#pragma once

#include "compat/result.hpp"
#include "compat/time.hpp"
#include "core/tracking.hpp"

#include <ftxui/dom/elements.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace rtk::analytics::gain_tui {

Result<Unit> run(std::optional<std::string_view> project_scope);

// ---------------------------------------------------------------------------
// Test-visible private items (a `#[cfg(test)] mod tests` would reach these)
// ---------------------------------------------------------------------------

namespace detail {

struct State {
  std::optional<rtk::core::tracking::GainSummary> tracker_summary;
  rtk::Instant last_refresh;
  std::optional<std::string> project_scope;

  void refresh();
};

/// `fn draw(f: &mut Frame, state: &State)` without the frame.
ftxui::Element draw(const State& state);

}  // namespace detail

}  // namespace rtk::analytics::gain_tui
