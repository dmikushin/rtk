// `rtk gain --watch`: a live, full-screen dashboard over the same source
// the static `rtk gain` view reads -- RTK's command-filtering DB
// (`core::tracking::Tracker`). Refreshes on a timer; `q`/Esc/
// Ctrl-C quits, `r` forces an immediate refresh.
//
// Opt-in only (`--watch`), so this never touches the plain-text default
// view or the <10ms startup budget the rest of `rtk` is held to.
//
// The renderer is FTXUI, not ratatui: the panels, the data, the refresh
// interval, the keys and the colours are the Rust ones, the widget vocabulary
// is FTXUI's. `draw*` therefore return the `ftxui::Element` of their area
// instead of painting into a `Frame`; the four `Rect`s `draw` splits the area
// into are the four `vbox` constraints in `draw`, and a ratatui `Block` (a
// border with a title drawn over its top border) is `TitledBlock`, FTXUI's
// `Border` arithmetic plus the title row. The helpers C++ needs before their
// definition (the `draw*` functions, `tier_color`, the style helpers) are
// declared at the top; Rust declares them after `draw`, in the order below.
#include "analytics/gain_tui.hpp"

#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/screen.hpp>

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace rtk::analytics::gain_tui {

namespace {

using rtk::core::tracking::GainSummary;
using rtk::core::tracking::Tracker;

const rtk::Duration REFRESH_INTERVAL = rtk::Duration::from_secs(2);
const rtk::Duration POLL_INTERVAL = rtk::Duration::from_millis(200);

using detail::State;

// ── Forward declarations of the items the Rust file declares further down ──
// (C++ needs a declaration before a use; Rust does not.)

rtk::Result<rtk::Unit> event_loop(ftxui::ScreenInteractive& terminal, State& state);

ftxui::Element draw_header(const State& state);
ftxui::Element draw_tracker_panel(const GainSummary* summary);
ftxui::Element draw_table(const State& state);
ftxui::Element draw_footer();
ftxui::Color tier_color(double pct);
ftxui::Decorator label_style();
ftxui::Decorator value_style();
ftxui::Element kpi_line(std::string_view label, std::string value);
ftxui::Element kpi_line_tiered(std::string_view label, std::string value, double pct);
ftxui::Element savings_gauge(double pct);

// A ratatui `Block`: a border in `accent`, with `title` painted over the top
// border starting one column in, as `Block::title` paints it.
ftxui::Element titled_block(ftxui::Element content, ftxui::Element title, ftxui::Color accent);
// The same block whose title is `" {title} "` in the accent, bold: ratatui's
// `accent_block`.
ftxui::Element accent_block(ftxui::Element content, std::string title, ftxui::Color accent);

}  // namespace

// ── The dashboard ──

rtk::Result<rtk::Unit> run(std::optional<std::string_view> project_scope) {
  // `ratatui::init()`: raw mode on, the alternate screen entered, a panic hook
  // that restores the terminal. FTXUI's Fullscreen screen is the same setup;
  // its Loop uninstalls it on return, so `ratatui::restore()` has no call here.
  ftxui::ScreenInteractive terminal = ftxui::ScreenInteractive::Fullscreen();
  // ratatui never asks for mouse reports; FTXUI turns them on by default.
  terminal.TrackMouse(false);
  State state{
      /*tracker_summary=*/std::nullopt,
      // Forces the very first draw to fetch data instead of showing "no data
      // yet" for one frame.
      // Rust backdates this by REFRESH_INTERVAL (`Instant::now() -
      // REFRESH_INTERVAL`); `rtk::Instant` has no subtraction, and `refresh()`
      // right below stamps it, so the backdating changed nothing anyway.
      /*last_refresh=*/rtk::Instant::now(),
      /*project_scope=*/project_scope ? std::optional<std::string>(std::string(*project_scope))
                                      : std::nullopt,
  };
  state.refresh();

  rtk::Result<rtk::Unit> result = event_loop(terminal, state);
  return result;
}

namespace {

// ── Event loop ──
//
// Rust's loop is: draw, `event::poll(200ms)`, read the key if there was one,
// then refresh on the 2 s timer. FTXUI owns that loop, so the 200 ms poll is a
// ticker thread that posts one event per poll, which makes FTXUI redraw — the
// equivalent of the `terminal.draw(..)?` at the top of each iteration — and the
// key handling runs in the component's event handler. Neither `draw` nor
// `event::poll` can fail here: FTXUI reports no I/O error to its caller, so the
// `?`s of the Rust loop have nothing to propagate.
rtk::Result<rtk::Unit> event_loop(ftxui::ScreenInteractive& terminal, State& state) {
  std::atomic<bool> stop{false};
  std::thread poller([&terminal, &stop] {
    while (!stop.load()) {
      std::this_thread::sleep_for(
          std::chrono::milliseconds(static_cast<int64_t>(POLL_INTERVAL.as_millis())));
      // Dropped once the screen has quit, as `Post` on an inactive screen is.
      terminal.PostEvent(ftxui::Event::Custom);
    }
  });

  auto component = ftxui::Renderer([&state] { return detail::draw(state); });
  component = ftxui::CatchEvent(component, [&state, &terminal](ftxui::Event key) -> bool {
    if (key == ftxui::Event::Custom) {
      // A poll, or a SIGWINCH resize, which FTXUI also reports as this event.
      if (state.last_refresh.elapsed() >= REFRESH_INTERVAL) {
        state.refresh();
      }
      return true;
    }
    if (key.input() == "q" || key == ftxui::Event::Escape) {
      terminal.ExitLoopClosure()();
      return true;
    }
    // Ctrl-C is the raw 0x03 byte: the terminal is in raw mode, so crossterm
    // and FTXUI both hand it over as a key rather than raising SIGINT.
    if (key.input() == "\x03") {
      terminal.ExitLoopClosure()();
      return true;
    }
    if (key.input() == "r") {
      state.refresh();
      return true;
    }
    return false;
  });

  terminal.Loop(component);

  stop.store(true);
  poller.join();
  return rtk::Ok();
}

}  // namespace

namespace detail {

void State::refresh() {
  // `Tracker::new().ok().and_then(|t| t.get_summary_filtered(..).ok())`: a
  // database that cannot be opened, or a query that fails, shows "no data yet".
  std::optional<Tracker> tracker = Tracker::new_().ok();
  if (tracker) {
    tracker_summary = tracker->get_summary_filtered(project_scope).ok();
  } else {
    tracker_summary = std::nullopt;
  }
  last_refresh = rtk::Instant::now();
}

/// `fn draw(f: &mut Frame, state: &State)`: the four vertical chunks ratatui's
/// `Layout` computes become four `vbox` children, `Length` their exact height
/// and `Min(5)` the table's minimum, which also takes the slack.
ftxui::Element draw(const State& state) {
  return ftxui::vbox({
      draw_header(state) | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, 3),
      draw_tracker_panel(state.tracker_summary ? &*state.tracker_summary : nullptr) |
          ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, 9),
      draw_table(state) | ftxui::size(ftxui::HEIGHT, ftxui::GREATER_THAN, 5) | ftxui::yflex,
      draw_footer() | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, 1),
  });
}

}  // namespace detail

namespace {

// ── Palette ──
//
// ratatui names ANSI colours; FTXUI indexes the same 16 slots, with a different
// spelling. The four that differ are mapped here once: ratatui's `Gray` is ANSI
// 37, "white", which FTXUI calls `GrayLight`; `DarkGray` is ANSI 90, FTXUI's
// `GrayDark`; ratatui's `White` is ANSI 97, FTXUI's `White`. Every other name
// is the same slot in both.

ftxui::Color ratatui_gray() { return ftxui::Color::GrayLight; }     // Color::Gray
ftxui::Color ratatui_dark_gray() { return ftxui::Color::GrayDark; }  // Color::DarkGray
ftxui::Color ratatui_white() { return ftxui::Color::White; }         // Color::White

/// Accent colors, one per data source, reused across its panel's border,
/// title, and table so the eye can tell the two apart at a glance.
const ftxui::Color TRACKER_ACCENT = ftxui::Color::Cyan;

/// Green/yellow/red tiering shared by every gauge and percentage figure, so
/// "this number is good/ok/bad" reads the same way everywhere on screen.
ftxui::Color tier_color(double pct) {
  if (pct >= 70.0) {
    return ftxui::Color::Green;
  } else if (pct >= 40.0) {
    return ftxui::Color::Yellow;
  } else {
    return ftxui::Color::Red;
  }
}

ftxui::Decorator label_style() { return ftxui::color(ratatui_gray()); }

ftxui::Decorator value_style() { return ftxui::color(ratatui_white()) | ftxui::bold; }

ftxui::Element kpi_line(std::string_view label, std::string value) {
  return ftxui::hbox({
      ftxui::text(rtk::str::pad_left_align(label, 9)) | label_style(),
      ftxui::text(std::move(value)) | value_style(),
  });
}

ftxui::Element kpi_line_tiered(std::string_view label, std::string value, double pct) {
  return ftxui::hbox({
      ftxui::text(rtk::str::pad_left_align(label, 9)) | label_style(),
      ftxui::text(std::move(value)) | ftxui::color(tier_color(pct)) | ftxui::bold,
  });
}

/// ratatui's `Block` with `Borders::ALL` and one top-left `title`: FTXUI's own
/// `Border` draws the box but no title, so this is that border — same charset,
/// same layout arithmetic — with the title laid over the top border from one
/// column in, as `Block` paints it, after the border, so its own colours win.
class TitledBlock : public ftxui::Node {
 public:
  TitledBlock(ftxui::Element content, ftxui::Element title, ftxui::Color accent)
      : ftxui::Node(ftxui::Elements{std::move(content), std::move(title)}),
        accent_(accent) {}

  void ComputeRequirement() override {
    ftxui::Node::ComputeRequirement();
    requirement_ = children_[0]->requirement();
    requirement_.min_x += 2;
    requirement_.min_y += 2;
    requirement_.min_x =
        std::max(requirement_.min_x, children_[1]->requirement().min_x + 2);
    requirement_.selected_box.x_min++;
    requirement_.selected_box.x_max++;
    requirement_.selected_box.y_min++;
    requirement_.selected_box.y_max++;
  }

  void SetBox(ftxui::Box box) override {
    ftxui::Node::SetBox(box);
    // The title gets the single row of the top border, from one column past the
    // left border, no wider than what is left inside them.
    ftxui::Box title_box;
    title_box.x_min = box.x_min + 1;
    title_box.x_max = std::min(box.x_max - 1,
                               title_box.x_min + children_[1]->requirement().min_x - 1);
    title_box.y_min = box.y_min;
    title_box.y_max = box.y_min;
    children_[1]->SetBox(title_box);
    box.x_min++;
    box.x_max--;
    box.y_min++;
    box.y_max--;
    children_[0]->SetBox(box);
  }

  void Render(ftxui::Screen& screen) override {
    children_[0]->Render(screen);
    if (box_.x_min >= box_.x_max || box_.y_min >= box_.y_max) {
      return;
    }
    screen.at(box_.x_min, box_.y_min) = "┌";
    screen.at(box_.x_max, box_.y_min) = "┐";
    screen.at(box_.x_min, box_.y_max) = "└";
    screen.at(box_.x_max, box_.y_max) = "┘";
    for (int x = box_.x_min + 1; x < box_.x_max; ++x) {
      screen.at(x, box_.y_min) = "─";
      screen.at(x, box_.y_max) = "─";
    }
    for (int y = box_.y_min + 1; y < box_.y_max; ++y) {
      screen.at(box_.x_min, y) = "│";
      screen.at(box_.x_max, y) = "│";
    }
    for (int x = box_.x_min; x <= box_.x_max; ++x) {
      screen.PixelAt(x, box_.y_min).foreground_color = accent_;
      screen.PixelAt(x, box_.y_max).foreground_color = accent_;
    }
    for (int y = box_.y_min; y <= box_.y_max; ++y) {
      screen.PixelAt(box_.x_min, y).foreground_color = accent_;
      screen.PixelAt(box_.x_max, y).foreground_color = accent_;
    }
    children_[1]->Render(screen);
  }

 private:
  ftxui::Color accent_;
};

ftxui::Element titled_block(ftxui::Element content, ftxui::Element title,
                            ftxui::Color accent) {
  return std::make_shared<TitledBlock>(std::move(content), std::move(title), accent);
}

ftxui::Element accent_block(ftxui::Element content, std::string title, ftxui::Color accent) {
  return titled_block(
      std::move(content),
      ftxui::text(fmt::format(" {} ", title)) | ftxui::color(accent) | ftxui::bold, accent);
}

ftxui::Element draw_header(const State& state) {
  ftxui::Element title = ftxui::hbox({
      ftxui::text(" rtk gain ") | ftxui::color(ftxui::Color::Black) |
          ftxui::bgcolor(ftxui::Color::Green) | ftxui::bold,
      ftxui::text(" live ") | ftxui::color(ftxui::Color::Green),
  });
  const uint64_t ago = state.last_refresh.elapsed().as_secs();
  ftxui::Decorator ago_style =
      ago == 0 ? ftxui::color(ftxui::Color::Green) : ftxui::color(ratatui_gray());
  ftxui::Element line = ftxui::hbox({
      ftxui::text(fmt::format("refreshed {}s ago", ago)) | ago_style,
      ftxui::text("  ·  ") | ftxui::color(ratatui_dark_gray()),
      ftxui::text("r") | ftxui::color(ftxui::Color::Yellow) | ftxui::bold,
      ftxui::text(" refresh now  ·  ") | ftxui::color(ratatui_dark_gray()),
      ftxui::text("q") | ftxui::color(ftxui::Color::Yellow) | ftxui::bold,
      ftxui::text("/") | ftxui::color(ratatui_dark_gray()),
      ftxui::text("Esc") | ftxui::color(ftxui::Color::Yellow) | ftxui::bold,
      ftxui::text(" quit") | ftxui::color(ratatui_dark_gray()),
  });
  return titled_block(std::move(line), std::move(title), ftxui::Color::Green);
}

ftxui::Element draw_tracker_panel(const GainSummary* summary) {
  const std::string title = "Command filtering (rtk git/npm/cargo/...)";
  if (summary == nullptr) {
    return accent_block(ftxui::text("no data yet") | label_style(), title, TRACKER_ACCENT);
  }
  const GainSummary& s = *summary;
  // `kpi_layout`: the inner area split into 5 rows of figures and 1 row of
  // gauge; anything taller is left blank, as ratatui leaves it.
  ftxui::Elements lines = {
      kpi_line("Commands", fmt::format("{}", s.total_commands)),
      kpi_line("Input", rtk::core::utils::format_tokens(s.total_input)),
      kpi_line("Output", rtk::core::utils::format_tokens(s.total_output)),
      kpi_line_tiered(
          "Saved",
          fmt::format("{} ({:.1f}%)", rtk::core::utils::format_tokens(s.total_saved),
                      s.avg_savings_pct),
          s.avg_savings_pct),
  };
  if (s.oversized_excluded > 0) {
    lines.push_back(kpi_line(
        "Excluded", fmt::format("{} oversized outputs", s.oversized_excluded)));
  }
  ftxui::Element text_area =
      ftxui::vbox(std::move(lines)) | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, 5);
  ftxui::Element gauge_area =
      savings_gauge(s.avg_savings_pct) | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, 1);
  return accent_block(ftxui::vbox({std::move(text_area), std::move(gauge_area)}), title,
                      TRACKER_ACCENT);
}

ftxui::Element savings_gauge(double pct) {
  // `f64::clamp` leaves a NaN alone; `round() as u16` saturates it to 0.
  const double clamped = std::isnan(pct) ? pct : std::clamp(pct, 0.0, 100.0);
  const ftxui::Color color = tier_color(clamped);
  const uint16_t percent = std::isnan(clamped) ? 0 : static_cast<uint16_t>(std::round(clamped));
  // ratatui's Gauge draws the label over the filled part with the gauge's
  // foreground and background swapped, which is a default-ink label on an
  // accent background.
  return ftxui::dbox({
      ftxui::gauge(static_cast<float>(percent) / 100.0f) | ftxui::color(color) | ftxui::bold,
      ftxui::text(fmt::format("{:.1f}%", clamped)) | ftxui::color(ftxui::Color::Default) |
          ftxui::bgcolor(color) | ftxui::hcenter,
  });
}

/// One row of the per-command table, its cells given ratatui `Table`'s
/// percentage widths (of what is left after the one-column gaps) instead of one
/// `hbox` cell each. ratatui lets the last column absorb the rounding remainder;
/// so does this.
class PercentageRow : public ftxui::Node {
 public:
  PercentageRow(ftxui::Elements cells, std::vector<int> percents, int spacing)
      : ftxui::Node(std::move(cells)),
        percents_(std::move(percents)),
        spacing_(spacing) {}

  void ComputeRequirement() override {
    ftxui::Node::ComputeRequirement();
    requirement_.min_x = 0;
    requirement_.min_y = 0;
    requirement_.flex_grow_x = 0;
    requirement_.flex_grow_y = 0;
    requirement_.flex_shrink_x = 0;
    requirement_.flex_shrink_y = 0;
    for (const auto& child : children_) {
      requirement_.min_x += child->requirement().min_x;
      requirement_.min_y = std::max(requirement_.min_y, child->requirement().min_y);
    }
    requirement_.min_x += spacing_ * static_cast<int>(children_.size() - 1);
  }

  void SetBox(ftxui::Box box) override {
    ftxui::Node::SetBox(box);
    const int columns = static_cast<int>(children_.size());
    int usable = box.x_max - box.x_min + 1 - spacing_ * (columns - 1);
    int x = box.x_min;
    for (int i = 0; i < columns; ++i) {
      int width = 0;
      if (usable > 0) {
        width = (i == columns - 1) ? usable : usable * percents_[static_cast<size_t>(i)] / 100;
      }
      width = std::max(width, 0);
      ftxui::Box cell;
      cell.x_min = x;
      cell.x_max = x + width - 1;
      cell.y_min = box.y_min;
      cell.y_max = box.y_max;
      children_[static_cast<size_t>(i)]->SetBox(cell);
      x += width + spacing_;
      usable -= width;
    }
  }

 private:
  std::vector<int> percents_;
  int spacing_;
};

ftxui::Element draw_table(const State& state) {
  const std::string title = "By command";
  if (!state.tracker_summary || state.tracker_summary->by_command.empty()) {
    return accent_block(ftxui::text("no data yet") | label_style(), title, TRACKER_ACCENT);
  }
  const GainSummary& s = *state.tracker_summary;

  ftxui::Decorator header_style =
      ftxui::color(TRACKER_ACCENT) | ftxui::bold | ftxui::underlined;
  const std::vector<int> widths = {50, 15, 20, 15};
  ftxui::Elements rows;
  rows.push_back(std::make_shared<PercentageRow>(
                     ftxui::Elements{
                         ftxui::text("Command"),
                         ftxui::text("Count"),
                         ftxui::text("Saved"),
                         ftxui::text("Avg%"),
                     },
                     widths, 1) |
                 header_style);

  const size_t shown = std::min<size_t>(s.by_command.size(), 10);
  for (size_t idx = 0; idx < shown; ++idx) {
    const auto& [cmd, count, saved, pct, _avg_time] = s.by_command[idx];
    ftxui::Decorator row_style = idx % 2 == 1 ? ftxui::dim : ftxui::nothing;
    rows.push_back(
        std::make_shared<PercentageRow>(
            ftxui::Elements{
                ftxui::text(cmd) | ftxui::color(ratatui_white()) | ftxui::bold,
                ftxui::text(fmt::format("{}", count)),
                ftxui::text(rtk::core::utils::format_tokens(saved)),
                ftxui::text(fmt::format("{:.1f}%", pct)) | ftxui::color(tier_color(pct)),
            },
            widths, 1) |
        row_style);
  }

  return accent_block(ftxui::vbox(std::move(rows)), title, TRACKER_ACCENT);
}

ftxui::Element draw_footer() {
  // ratatui's ITALIC has no FTXUI counterpart (FTXUI knows bold, dim,
  // inverted, underlined, blink and strikethrough); `dim` carries the same
  // "less emphasis" weight.
  return ftxui::text(" live view — data unaffected by watching it ") |
         ftxui::color(ratatui_dark_gray()) | ftxui::dim;
}

}  // namespace

}  // namespace rtk::analytics::gain_tui
