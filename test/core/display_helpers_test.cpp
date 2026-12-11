// Tests for core/display_helpers.cpp, translated from `#[cfg(test)] mod tests`
// in src/core/display_helpers.rs. Inputs, assertions and assertion messages are
// the Rust ones.
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "core/display_helpers.hpp"
#include "core/tracking.hpp"

namespace {

using rtk::core::display_helpers::DayStats;
using rtk::core::display_helpers::MonthStats;
using rtk::core::display_helpers::PeriodStats;
using rtk::core::display_helpers::WeekStats;
using rtk::core::display_helpers::print_period_table;
using rtk::core::display_helpers::total_avg_time_ms;

TEST(display_helpers, test_day_stats_trait) {
  const DayStats day{
      .date = "2026-01-20",
      .commands = 10,
      .input_tokens = 1000,
      .output_tokens = 500,
      .saved_tokens = 200,
      .savings_pct = 20.0,
      .total_time_ms = 1500,
      .avg_time_ms = 150,
      .timed_commands = 10,
  };

  EXPECT_EQ(PeriodStats<DayStats>::period(day), "2026-01-20");
  EXPECT_EQ(PeriodStats<DayStats>::commands(day), 10);
  EXPECT_EQ(PeriodStats<DayStats>::saved_tokens(day), 200);
  EXPECT_EQ(PeriodStats<DayStats>::avg_time_ms(day), 150);
  EXPECT_EQ(PeriodStats<DayStats>::icon(), "D");
  EXPECT_EQ(PeriodStats<DayStats>::label(), "Daily");
}

TEST(display_helpers, test_week_stats_trait) {
  const WeekStats week{
      .week_start = "2026-01-20",
      .week_end = "2026-01-26",
      .commands = 50,
      .input_tokens = 5000,
      .output_tokens = 2500,
      .saved_tokens = 1000,
      .savings_pct = 40.0,
      .total_time_ms = 5000,
      .avg_time_ms = 100,
      .timed_commands = 50,
  };

  EXPECT_EQ(PeriodStats<WeekStats>::period(week), "01-20 → 01-26");
  EXPECT_EQ(PeriodStats<WeekStats>::avg_time_ms(week), 100);
  EXPECT_EQ(PeriodStats<WeekStats>::icon(), "W");
  EXPECT_EQ(PeriodStats<WeekStats>::label(), "Weekly");
}

TEST(display_helpers, test_month_stats_trait) {
  const MonthStats month{
      .month = "2026-01",
      .commands = 200,
      .input_tokens = 20000,
      .output_tokens = 10000,
      .saved_tokens = 5000,
      .savings_pct = 50.0,
      .total_time_ms = 20000,
      .avg_time_ms = 100,
      .timed_commands = 200,
  };

  EXPECT_EQ(PeriodStats<MonthStats>::period(month), "2026-01");
  EXPECT_EQ(PeriodStats<MonthStats>::avg_time_ms(month), 100);
  EXPECT_EQ(PeriodStats<MonthStats>::icon(), "M");
  EXPECT_EQ(PeriodStats<MonthStats>::label(), "Monthly");
}

TEST(display_helpers, test_print_period_table_empty) {
  const std::vector<DayStats> data;
  print_period_table(data);
  // Should print "No daily data available."
}

TEST(display_helpers, test_print_period_table_with_data) {
  const std::vector<DayStats> data = {
      DayStats{
          .date = "2026-01-20",
          .commands = 10,
          .input_tokens = 1000,
          .output_tokens = 500,
          .saved_tokens = 200,
          .savings_pct = 20.0,
          .total_time_ms = 1500,
          .avg_time_ms = 150,
          .timed_commands = 10,
      },
      DayStats{
          .date = "2026-01-21",
          .commands = 15,
          .input_tokens = 1500,
          .output_tokens = 750,
          .saved_tokens = 300,
          .savings_pct = 30.0,
          .total_time_ms = 2250,
          .avg_time_ms = 150,
          .timed_commands = 15,
      },
  };
  print_period_table(data);
  // Should print table with 2 rows + total
}

// #4003: the TOTAL row averages over timed commands, like each period's own average.
// Day 1 holds two 150 ms filtered commands plus an 11 h zero-input TUI session.
TEST(display_helpers, test_total_avg_time_ignores_untimed_commands) {
  const std::vector<DayStats> data = {
      DayStats{
          .date = "2026-01-20",
          .commands = 3,
          .input_tokens = 1000,
          .output_tokens = 500,
          .saved_tokens = 500,
          .savings_pct = 50.0,
          .total_time_ms = 300,
          .avg_time_ms = 150,
          .timed_commands = 2,
      },
      DayStats{
          .date = "2026-01-21",
          .commands = 2,
          .input_tokens = 1000,
          .output_tokens = 500,
          .saved_tokens = 500,
          .savings_pct = 50.0,
          .total_time_ms = 300,
          .avg_time_ms = 150,
          .timed_commands = 2,
      },
  };

  EXPECT_EQ(total_avg_time_ms(data), 150);
}

}  // namespace
