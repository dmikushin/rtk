// Formats token counts and savings tables for terminal display.
//
// Eliminates duplication in gain.rs by providing
// a unified trait-based system for displaying daily/weekly/monthly data.
//
// Mapping notes:
//  * `pub trait PeriodStats` has nine methods taking `&self` and four
//    associated functions with no receiver (`icon`, `label`, `period_width`,
//    `separator_width`). It becomes the class template `PeriodStats<T>`, and
//    the three `impl PeriodStats for DayStats` / `for WeekStats` /
//    `for MonthStats` blocks become its three explicit specialisations, which
//    declare all thirteen items. `self.period()` is `PeriodStats<T>::period(d)`
//    and `T::icon()` is `PeriodStats<T>::icon()`; `print_period_table` is
//    generic over `T` as in Rust, and the bound `T: PeriodStats` is the
//    existence of a specialisation (`T` naming the data struct, not the traits
//    class, keeps the call sites — `print_period_table(&days)` — unchanged).
//  * A members-on-the-data-struct mapping was not available: `DayStats`,
//    `WeekStats` and `MonthStats` are declared in `core::tracking`, are
//    aggregates there (their tests build them with brace initialisers), and
//    cannot acquire members or a base class without that module naming this one.
//  * `println!("{:<width$} …", .., width = period_width)` cannot be kept
//    verbatim for two reasons, both measured against {fmt} 11 rather than
//    assumed:
//      - a named width (`fmt::arg("width", ..)`) cannot be combined with the
//        automatic `{}` indexing the other columns use ({fmt} refuses with
//        "cannot switch from manual to automatic argument indexing");
//      - Rust's `{:<width$}` pads by chars, {fmt} by display width, so the
//        Weekly row's "01-20 → 01-26" comes out two columns wide of Rust's.
//    The period column is therefore `rtk::str::pad_left_align(s, period_width)`
//    (the porting guide's rule for non-ASCII padding) and the rest stay in one
//    `{}` format string.
//  * `{:.1}` in `{:>6.1}` would be {fmt}'s general-format precision, which
//    prints 40.0 as "4e+01"; Rust's `{:.1}` is one fractional digit, so the
//    spec becomes `{:.1f}`.
//  * `"═".repeat(n)` / `"─".repeat(n)` are `rtk::str::repeat`, which counts
//    chars as Rust's `str::repeat` does.
//  * `format_tokens` and `average_time_ms` are the `use`s at the top of the Rust
//    file: `using` declarations here.
#pragma once

#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::core::display_helpers {

// `use crate::core::tracking::{DayStats, MonthStats, WeekStats, average_time_ms};`
using rtk::core::tracking::average_time_ms;
using rtk::core::tracking::DayStats;
using rtk::core::tracking::MonthStats;
using rtk::core::tracking::WeekStats;
// `use crate::core::utils::format_tokens;`
using rtk::core::utils::format_tokens;

/// Trait for period-based statistics that can be displayed in tables
///
/// `T` is the period type (`DayStats`); the three `impl PeriodStats for ..`
/// blocks below are the specialisations that answer these questions for it.
/// Rust's bound `T: PeriodStats` on [`print_period_table`] is the existence of
/// a specialisation.
///
/// The nine `&self` methods take the struct as an argument because the three
/// structs live in `core::tracking` and cannot gain members; the four
/// associated functions keep their `T::icon()` spelling as `S::icon()`.
template <typename T>
struct PeriodStats;

/// Format duration in milliseconds to human-readable string
std::string format_duration(uint64_t ms);

/// Mean exec time across all periods, weighted by each period's timed commands.
///
/// Hoisted above [`print_period_table`], which calls it, and so above its own
/// Rust position: C++ needs the declaration first, and a template's body lives
/// in the header. private in Rust, but the test module calls it
/// (`test_total_avg_time_ignores_untimed_commands`), so it is declared here.
template <typename T>
uint64_t total_avg_time_ms(const std::vector<T>& data) {
  uint64_t total_time = 0;
  size_t timed_cmds = 0;
  for (const T& d : data) {
    total_time += PeriodStats<T>::total_time_ms(d);
    timed_cmds += PeriodStats<T>::timed_commands(d);
  }
  return average_time_ms(total_time, timed_cmds);
}

/// Generic table printer for any period statistics
template <typename T>
void print_period_table(const std::vector<T>& data) {
  using S = PeriodStats<T>;

  if (data.empty()) {
    rtk::io::println("No {} data available.", rtk::str::to_lowercase(S::label()));
    return;
  }

  const size_t period_width = S::period_width();
  const std::string separator = rtk::str::repeat("═", S::separator_width());

  rtk::io::println("\n{} {} Breakdown ({} {}s)", S::icon(), S::label(), data.size(),
                   rtk::str::to_lowercase(S::label()));
  rtk::io::println("{}", separator);
  rtk::io::println("{} {:>7} {:>10} {:>10} {:>10} {:>7} {:>8}",
                   rtk::str::pad_left_align(S::label() == "Weekly"    ? "Week"
                                            : S::label() == "Monthly" ? "Month"
                                                                      : "Date",
                                            period_width),
                   "Cmds", "Input", "Output", "Saved", "Save%", "Time");
  rtk::io::println("{}", rtk::str::repeat("─", S::separator_width()));

  for (const T& period : data) {
    rtk::io::println("{} {:>7} {:>10} {:>10} {:>10} {:>6.1f}% {:>8}",
                     rtk::str::pad_left_align(S::period(period), period_width), S::commands(period),
                     format_tokens(S::input_tokens(period)),
                     format_tokens(S::output_tokens(period)),
                     format_tokens(S::saved_tokens(period)), S::savings_pct(period),
                     format_duration(S::avg_time_ms(period)));
  }

  // Compute totals
  size_t total_cmds = 0;
  size_t total_input = 0;
  size_t total_output = 0;
  size_t total_saved = 0;
  for (const T& d : data) {
    total_cmds += S::commands(d);
    total_input += S::input_tokens(d);
    total_output += S::output_tokens(d);
    total_saved += S::saved_tokens(d);
  }
  double avg_pct = 0.0;
  if (total_input > 0) {
    avg_pct = (static_cast<double>(total_saved) / static_cast<double>(total_input)) * 100.0;
  }
  const uint64_t avg_time = total_avg_time_ms(data);

  rtk::io::println("{}", rtk::str::repeat("─", S::separator_width()));
  rtk::io::println("{} {:>7} {:>10} {:>10} {:>10} {:>6.1f}% {:>8}",
                   rtk::str::pad_left_align("TOTAL", period_width), total_cmds,
                   format_tokens(total_input), format_tokens(total_output),
                   format_tokens(total_saved), avg_pct, format_duration(avg_time));
  rtk::io::println();
}

// ── Trait Implementations ──

/// `impl PeriodStats for DayStats`
template <>
struct PeriodStats<DayStats> {
  /// Icon for this period type (e.g., "D", "W", "M")
  static std::string_view icon();
  /// Label for this period type (e.g., "Daily", "Weekly", "Monthly")
  static std::string_view label();
  /// Period identifier (e.g., "2026-01-20", "01-20 → 01-26", "2026-01")
  static std::string period(const DayStats& self);
  /// Number of commands in this period
  static size_t commands(const DayStats& self);
  /// Input tokens in this period
  static size_t input_tokens(const DayStats& self);
  /// Output tokens in this period
  static size_t output_tokens(const DayStats& self);
  /// Saved tokens in this period
  static size_t saved_tokens(const DayStats& self);
  /// Savings percentage
  static double savings_pct(const DayStats& self);
  /// Total execution time in milliseconds
  static uint64_t total_time_ms(const DayStats& self);
  /// Average execution time per timed command in milliseconds
  static uint64_t avg_time_ms(const DayStats& self);
  /// Commands whose execution time counts toward `total_time_ms`
  static size_t timed_commands(const DayStats& self);
  /// Period column width for alignment
  static size_t period_width();
  /// Total separator line width
  static size_t separator_width();
};

/// `impl PeriodStats for WeekStats`
template <>
struct PeriodStats<WeekStats> {
  static std::string_view icon();
  static std::string_view label();
  static std::string period(const WeekStats& self);
  static size_t commands(const WeekStats& self);
  static size_t input_tokens(const WeekStats& self);
  static size_t output_tokens(const WeekStats& self);
  static size_t saved_tokens(const WeekStats& self);
  static double savings_pct(const WeekStats& self);
  static uint64_t total_time_ms(const WeekStats& self);
  static uint64_t avg_time_ms(const WeekStats& self);
  static size_t timed_commands(const WeekStats& self);
  static size_t period_width();
  static size_t separator_width();
};

/// `impl PeriodStats for MonthStats`
template <>
struct PeriodStats<MonthStats> {
  static std::string_view icon();
  static std::string_view label();
  static std::string period(const MonthStats& self);
  static size_t commands(const MonthStats& self);
  static size_t input_tokens(const MonthStats& self);
  static size_t output_tokens(const MonthStats& self);
  static size_t saved_tokens(const MonthStats& self);
  static double savings_pct(const MonthStats& self);
  static uint64_t total_time_ms(const MonthStats& self);
  static uint64_t avg_time_ms(const MonthStats& self);
  static size_t timed_commands(const MonthStats& self);
  static size_t period_width();
  static size_t separator_width();
};

}  // namespace rtk::core::display_helpers
