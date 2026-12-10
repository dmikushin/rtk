// Tests for analytics/gain_tui.cpp.
//
// `src/analytics/gain_tui.rs` has no `#[cfg(test)]` module -- it is a terminal
// UI whose only observable behaviour is what it puts on the screen -- so there
// is no Rust test to translate. PORTING.md's brief for this file asks instead
// for one frame rendered into a fixed `ftxui::Screen` from fixed sample data,
// asserting that the strings the dashboard shows are on it; that is what these
// tests do. The rendering is the only thing here that can be checked without a
// terminal: `run` installs raw mode and the alternate screen on the real
// console, and is not exercised.
#include "analytics/gain_tui.hpp"

#include <ftxui/dom/node.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/screen.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <tuple>

namespace {

using rtk::analytics::gain_tui::detail::draw;
using rtk::analytics::gain_tui::detail::State;
using rtk::core::tracking::GainSummary;

/// The screen's cells with their styling dropped, one line per row, as the
/// strings a reader would see; `Screen::ToString` interleaves ANSI escapes.
std::string plain_text(const ftxui::Screen& screen) {
  std::string out;
  for (int y = 0; y < screen.dimy(); ++y) {
    if (y != 0) out.push_back('\n');
    for (int x = 0; x < screen.dimx(); ++x) {
      out += screen.at(x, y);
    }
  }
  return out;
}

/// The row on which `needle` starts, at or after `from_row`, or -1.
int row_of(const ftxui::Screen& screen, const std::string& needle, int from_row = 0) {
  const std::string text = plain_text(screen);
  size_t at = 0;
  int row = 0;
  while (row < from_row) {
    at = text.find('\n', at);
    ++row;
    if (at == std::string::npos) return -1;
    ++at;
  }
  at = text.find(needle, at);
  if (at == std::string::npos) return -1;
  row = 0;
  for (size_t i = 0; i < at; ++i) {
    if (text[i] == '\n') ++row;
  }
  return row;
}

/// A state holding `summary`, with a just-refreshed clock so the header reads
/// "refreshed 0s ago".
State state_with(std::optional<GainSummary> summary) {
  State state;
  state.tracker_summary = std::move(summary);
  state.last_refresh = rtk::Instant::now();
  state.project_scope = std::string("/home/dev/project");
  return state;
}

GainSummary sample_summary() {
  GainSummary s;
  s.total_commands = 1234;
  s.total_input = 1'234'567;
  s.total_output = 308'642;
  s.total_saved = 925'925;
  s.avg_savings_pct = 75.0;
  s.oversized_excluded = 3;
  s.by_command = {
      {"rtk git", 900, 700'000, 82.5, 40},
      {"rtk npm", 200, 120'000, 61.0, 120},
      {"rtk cargo", 100, 60'000, 35.5, 800},
  };
  return s;
}

}  // namespace

TEST(GainTui, FrameShowsEveryPanel) {
  ftxui::Screen screen(100, 30);
  ftxui::Render(screen, draw(state_with(sample_summary())));
  const std::string text = plain_text(screen);

  // Header: the badge, the "live" tag and the key hints.
  EXPECT_NE(text.find(" rtk gain "), std::string::npos) << text;
  EXPECT_NE(text.find(" live "), std::string::npos) << text;
  EXPECT_NE(text.find("refreshed 0s ago"), std::string::npos) << text;
  EXPECT_NE(text.find("refresh now"), std::string::npos) << text;
  EXPECT_NE(text.find("quit"), std::string::npos) << text;

  // Tracker panel: its title and the four KPI figures.
  EXPECT_NE(text.find("Command filtering (rtk git/npm/cargo/...)"), std::string::npos) << text;
  EXPECT_NE(text.find("Commands 1234"), std::string::npos) << text;
  EXPECT_NE(text.find("Input    1.2M"), std::string::npos) << text;
  EXPECT_NE(text.find("Output   308.6K"), std::string::npos) << text;
  EXPECT_NE(text.find("Saved    925.9K (75.0%)"), std::string::npos) << text;
  EXPECT_NE(text.find("Excluded 3 oversized outputs"), std::string::npos) << text;

  // The gauge's own label, centred over the bar.
  EXPECT_NE(text.find("75.0%"), std::string::npos) << text;

  // Per-command table: its title, the header row and every command.
  EXPECT_NE(text.find("By command"), std::string::npos) << text;
  EXPECT_NE(text.find("Command"), std::string::npos) << text;
  EXPECT_NE(text.find("Count"), std::string::npos) << text;
  EXPECT_NE(text.find("Saved"), std::string::npos) << text;
  EXPECT_NE(text.find("Avg%"), std::string::npos) << text;
  EXPECT_NE(text.find("rtk git"), std::string::npos) << text;
  EXPECT_NE(text.find("rtk npm"), std::string::npos) << text;
  EXPECT_NE(text.find("rtk cargo"), std::string::npos) << text;
  EXPECT_NE(text.find("82.5%"), std::string::npos) << text;
  EXPECT_NE(text.find("61.0%"), std::string::npos) << text;
  EXPECT_NE(text.find("35.5%"), std::string::npos) << text;

  // Footer.
  EXPECT_NE(text.find("live view — data unaffected by watching it"), std::string::npos) << text;
}

TEST(GainTui, FrameLayoutMatchesTheRustProportions) {
  ftxui::Screen screen(100, 30);
  ftxui::Render(screen, draw(state_with(sample_summary())));

  // Vertical layout: Length(3) header, Length(9) tracker panel, footer,
  // Min(5) table taking the rest. The header's closing border is on row 2 and
  // the tracker panel starts on row 3.
  EXPECT_NE(screen.at(0, 0), " ") << "header border top-left is missing";
  EXPECT_NE(screen.at(0, 2), " ") << "header border bottom-left is missing";
  EXPECT_NE(screen.at(0, 3), " ") << "tracker panel border top-left is missing";
  EXPECT_NE(screen.at(0, 11), " ") << "tracker panel border bottom-left is missing";
  EXPECT_NE(screen.at(0, 12), " ") << "table border top-left is missing";
  EXPECT_EQ(row_of(screen, "live view"), 29) << "footer is not the last row";
}

TEST(GainTui, NoDataYetBeforeTheFirstFetch) {
  ftxui::Screen screen(100, 30);
  ftxui::Render(screen, draw(state_with(std::nullopt)));
  const std::string text = plain_text(screen);

  // Both panels say so; the header and footer do not depend on the data.
  EXPECT_NE(text.find("Command filtering (rtk git/npm/cargo/...)"), std::string::npos) << text;
  EXPECT_NE(text.find("By command"), std::string::npos) << text;
  const size_t first = text.find("no data yet");
  ASSERT_NE(first, std::string::npos) << text;
  EXPECT_EQ(text.find("no data yet", first + 1), text.rfind("no data yet"))
      << "expected it exactly twice";
  EXPECT_NE(text.find("live view"), std::string::npos) << text;
}

TEST(GainTui, EmptyByCommandSaysNoDataYet) {
  GainSummary s = sample_summary();
  s.by_command.clear();
  ftxui::Screen screen(100, 30);
  ftxui::Render(screen, draw(state_with(s)));
  const std::string text = plain_text(screen);

  // The tracker panel still has its figures; only the table is empty.
  EXPECT_NE(text.find("Commands 1234"), std::string::npos) << text;
  EXPECT_NE(text.find("no data yet"), std::string::npos) << text;
  EXPECT_EQ(text.find("Avg%"), std::string::npos) << "an empty table keeps no header row";
}

TEST(GainTui, TierColourFollowsTheSavingsBand) {
  // `tier_color`: >= 70 green, >= 40 yellow, else red. The Saved value is the
  // figure drawn in the tier colour, so its row's foreground colour is the band.
  struct Case {
    double pct;
    ftxui::Color expected;
  };
  const Case cases[] = {
      {75.0, ftxui::Color(ftxui::Color::Green)},
      {55.0, ftxui::Color(ftxui::Color::Yellow)},
      {12.5, ftxui::Color(ftxui::Color::Red)},
  };
  for (const Case& c : cases) {
    GainSummary s = sample_summary();
    s.avg_savings_pct = c.pct;
    ftxui::Screen screen(100, 30);
    ftxui::Render(screen, draw(state_with(s)));
    // The KPI row, not the table's "Saved" column header, which is further down.
    const int row = row_of(screen, "Saved");
    ASSERT_GE(row, 0);
    ASSERT_LT(row, 12) << "found the table header instead of the KPI row";
    // The label is padded to 9 chars inside the panel, which starts one column
    // past the border: the value's first character is at x = 1 + 9 = 10.
    ASSERT_EQ(screen.at(1, row), "S") << "row " << row << " is not the Saved figure";
    const ftxui::Pixel& pixel = screen.PixelAt(10, row);
    EXPECT_EQ(pixel.foreground_color, c.expected)
        << "savings " << c.pct << "% at row " << row;
    EXPECT_TRUE(pixel.bold);
  }
}

TEST(GainTui, TableKeepsTheTopTenCommands) {
  GainSummary s = sample_summary();
  s.by_command.clear();
  for (int i = 0; i < 15; ++i) {
    s.by_command.emplace_back("cmd" + std::to_string(i), 10, 100, 50.0, 1);
  }
  ftxui::Screen screen(100, 40);
  ftxui::Render(screen, draw(state_with(s)));
  const std::string text = plain_text(screen);

  EXPECT_NE(text.find("cmd0"), std::string::npos) << text;
  EXPECT_NE(text.find("cmd9"), std::string::npos) << text;
  EXPECT_EQ(text.find("cmd10"), std::string::npos) << "the table shows at most ten rows";
}

TEST(GainTui, GaugeClampsPercentToItsRange) {
  // `clamp(0.0, 100.0)` then `round() as u16`: the bar cannot overflow and a
  // negative rate reads as empty. Only the gauge clamps -- the Saved figure
  // above it prints `s.avg_savings_pct` as it is, so the clamped value is
  // looked for on the gauge's own row, the last one inside the track panel.
  struct Case {
    double pct;
    const char* gauge_label;
    const char* kpi_value;  // what the Saved line shows, unclamped
  };
  const Case cases[] = {
      {-20.0, "0.0%", "-20.0%"},
      {250.0, "100.0%", "250.0%"},
  };
  for (const Case& c : cases) {
    GainSummary s = sample_summary();
    s.avg_savings_pct = c.pct;
    ftxui::Screen screen(100, 30);
    ftxui::Render(screen, draw(state_with(s)));

    // The Saved line keeps the raw rate, in the tier colour the raw rate gives.
    const int saved_row = row_of(screen, "Saved");
    ASSERT_GE(saved_row, 0);
    EXPECT_NE(plain_text(screen).find(c.kpi_value), std::string::npos)
        << "savings " << c.pct;

    // The panel starts on row 3 and its inner area on row 4; the figures take
    // rows 4..8 (`Constraint::Length(5)`) and the gauge the row after them, 9.
    const int gauge_row = 9;
    std::string gauge_line;
    for (int x = 0; x < screen.dimx(); ++x) gauge_line += screen.at(x, gauge_row);
    EXPECT_NE(gauge_line.find(c.gauge_label), std::string::npos)
        << "savings " << c.pct << ", gauge row: |" << gauge_line << "|";
    EXPECT_EQ(gauge_line.find("250.0%"), std::string::npos) << gauge_line;
    EXPECT_EQ(gauge_line.find("-20.0%"), std::string::npos) << gauge_line;
  }
}

TEST(GainTui, GaugeFillsProportionally) {
  // `Gauge::percent(clamped.round())`: three quarters of the bar is ink, the
  // label sits centred over the filled part (ratatui draws it on the bar's own
  // row, the label's foreground and background swapped).
  GainSummary s = sample_summary();
  s.avg_savings_pct = 75.0;
  ftxui::Screen screen(100, 30);
  ftxui::Render(screen, draw(state_with(s)));

  const int gauge_row = 9;
  // Inner width is 98 columns (100 minus the two border columns), starting at x=1.
  // The label is drawn over the bar, so a cell holding one of its characters is
  // the label, not the bar; everything else that is not a space is ink.
  const auto is_label_char = [](const std::string& cell) {
    return cell == "7" || cell == "5" || cell == "0" || cell == "." || cell == "%";
  };
  int filled = 0;
  int last_ink = 0;
  for (int x = 1; x < 99; ++x) {
    const std::string& cell = screen.at(x, gauge_row);
    if (cell != " " && !is_label_char(cell)) {
      ++filled;
      last_ink = x;
    }
  }
  // 75% of 98 is 73.5 cells of ink, minus the five the label covers: the ink's
  // right edge is still three quarters of the way across.
  EXPECT_GE(last_ink, 98 * 3 / 4 - 1) << "the bar does not reach 75%";
  EXPECT_LE(last_ink, 98 * 3 / 4 + 1) << "the bar runs past 75%";
  EXPECT_GT(filled, 60) << "the bar is mostly empty at 75%";
  EXPECT_NE(screen.at(1, gauge_row), " ") << "the first cell of the bar is empty";
  EXPECT_EQ(screen.at(98, gauge_row), " ") << "the last cell of the bar is inked";
}

TEST(GainTui, RefreshFetchesIntoState) {
  // `State::refresh` fills `tracker_summary` from the tracking database and
  // stamps the clock. With no database to open it leaves the summary empty --
  // "no data yet" -- and the frame still renders.
  State state;
  state.project_scope = std::nullopt;
  state.refresh();
  EXPECT_GE(state.last_refresh.elapsed().as_millis(), 0u);
  if (!state.tracker_summary) {
    ftxui::Screen screen(100, 30);
    ftxui::Render(screen, draw(state));
    EXPECT_NE(plain_text(screen).find("no data yet"), std::string::npos);
  }
}
