// Formats token counts and savings tables for terminal display.
//
// Eliminates duplication in gain.rs by providing
// a unified trait-based system for displaying daily/weekly/monthly data.

#include "core/display_helpers.hpp"

#include <fmt/format.h>

#include <string>

namespace rtk::core::display_helpers {

/// Format duration in milliseconds to human-readable string
std::string format_duration(uint64_t ms) {
  if (ms < 1000) {
    return fmt::format("{}ms", ms);
  } else if (ms < 60'000) {
    return fmt::format("{:.1f}s", static_cast<double>(ms) / 1000.0);
  } else {
    const uint64_t minutes = ms / 60'000;
    const uint64_t seconds = (ms % 60'000) / 1000;
    return fmt::format("{}m{}s", minutes, seconds);
  }
}

// ── Trait Implementations ──

std::string_view PeriodStats<DayStats>::icon() { return "D"; }

std::string_view PeriodStats<DayStats>::label() { return "Daily"; }

std::string PeriodStats<DayStats>::period(const DayStats& self) { return self.date; }

size_t PeriodStats<DayStats>::commands(const DayStats& self) { return self.commands; }

size_t PeriodStats<DayStats>::input_tokens(const DayStats& self) { return self.input_tokens; }

size_t PeriodStats<DayStats>::output_tokens(const DayStats& self) { return self.output_tokens; }

size_t PeriodStats<DayStats>::saved_tokens(const DayStats& self) { return self.saved_tokens; }

double PeriodStats<DayStats>::savings_pct(const DayStats& self) { return self.savings_pct; }

uint64_t PeriodStats<DayStats>::total_time_ms(const DayStats& self) { return self.total_time_ms; }

uint64_t PeriodStats<DayStats>::avg_time_ms(const DayStats& self) { return self.avg_time_ms; }

size_t PeriodStats<DayStats>::timed_commands(const DayStats& self) { return self.timed_commands; }

size_t PeriodStats<DayStats>::period_width() { return 12; }

size_t PeriodStats<DayStats>::separator_width() { return 74; }

std::string_view PeriodStats<WeekStats>::icon() { return "W"; }

std::string_view PeriodStats<WeekStats>::label() { return "Weekly"; }

std::string PeriodStats<WeekStats>::period(const WeekStats& self) {
  // `&self.week_start[5..]` panics in Rust when byte 5 is not a char boundary,
  // so the slice goes through `rtk::str::slice`, which does the same.
  const std::string_view start = self.week_start.size() > 5
                                     ? rtk::str::slice(self.week_start, 5)
                                     : std::string_view(self.week_start);
  const std::string_view end = self.week_end.size() > 5
                                   ? rtk::str::slice(self.week_end, 5)
                                   : std::string_view(self.week_end);
  return fmt::format("{} → {}", start, end);
}

size_t PeriodStats<WeekStats>::commands(const WeekStats& self) { return self.commands; }

size_t PeriodStats<WeekStats>::input_tokens(const WeekStats& self) { return self.input_tokens; }

size_t PeriodStats<WeekStats>::output_tokens(const WeekStats& self) { return self.output_tokens; }

size_t PeriodStats<WeekStats>::saved_tokens(const WeekStats& self) { return self.saved_tokens; }

double PeriodStats<WeekStats>::savings_pct(const WeekStats& self) { return self.savings_pct; }

uint64_t PeriodStats<WeekStats>::total_time_ms(const WeekStats& self) { return self.total_time_ms; }

uint64_t PeriodStats<WeekStats>::avg_time_ms(const WeekStats& self) { return self.avg_time_ms; }

size_t PeriodStats<WeekStats>::timed_commands(const WeekStats& self) { return self.timed_commands; }

size_t PeriodStats<WeekStats>::period_width() { return 22; }

size_t PeriodStats<WeekStats>::separator_width() { return 82; }

std::string_view PeriodStats<MonthStats>::icon() { return "M"; }

std::string_view PeriodStats<MonthStats>::label() { return "Monthly"; }

std::string PeriodStats<MonthStats>::period(const MonthStats& self) { return self.month; }

size_t PeriodStats<MonthStats>::commands(const MonthStats& self) { return self.commands; }

size_t PeriodStats<MonthStats>::input_tokens(const MonthStats& self) { return self.input_tokens; }

size_t PeriodStats<MonthStats>::output_tokens(const MonthStats& self) { return self.output_tokens; }

size_t PeriodStats<MonthStats>::saved_tokens(const MonthStats& self) { return self.saved_tokens; }

double PeriodStats<MonthStats>::savings_pct(const MonthStats& self) { return self.savings_pct; }

uint64_t PeriodStats<MonthStats>::total_time_ms(const MonthStats& self) {
  return self.total_time_ms;
}

uint64_t PeriodStats<MonthStats>::avg_time_ms(const MonthStats& self) { return self.avg_time_ms; }

size_t PeriodStats<MonthStats>::timed_commands(const MonthStats& self) {
  return self.timed_commands;
}

size_t PeriodStats<MonthStats>::period_width() { return 10; }

size_t PeriodStats<MonthStats>::separator_width() { return 74; }

}  // namespace rtk::core::display_helpers
