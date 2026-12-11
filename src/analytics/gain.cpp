// Shows users how many tokens RTK has saved them over time.

#include "analytics/gain.hpp"

#include "analytics/gain_tui.hpp"
#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/config.hpp"
#include "core/display_helpers.hpp"
#include "core/retriever.hpp"
#include "core/tee_file.hpp"
#include "core/tracking.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"
#include "core/utils.hpp"
#include "hooks/trust.hpp"

#include <fmt/format.h>

#include <cmath>
#include <iterator>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rtk::analytics::gain {

using rtk::core::display_helpers::format_duration;
using rtk::core::display_helpers::print_period_table;
using rtk::core::tracking::DayStats;
using rtk::core::tracking::MonthStats;
using rtk::core::tracking::ParseFailureSummary;
using rtk::core::tracking::Tracker;
using rtk::core::tracking::WeekStats;
using rtk::core::utils::format_tokens;
using rtk::core::utils::truncate;

// `namespace detail` exists only so the test module can reach the items that are
// private in Rust; this file's own code names them unqualified, as Rust's does.
using detail::command_time_label;
using detail::failure_location;
using detail::recall_verdict;
using detail::render_failures;
using detail::watch_dispatch;
using detail::WatchDispatch;

namespace {

// Declared before their users; Rust declares them in place.
void report_not_upgraded(std::optional<std::string> note);
rtk::Result<Tracker> tracker_for_report(std::string_view context);
void print_oversized_excluded(size_t count);
std::string styled(std::string_view text, bool strong);
void print_kpi(std::string_view label, std::string value);
void print_efficiency_meter(double pct);
std::string shorten_path(std::string_view path);
void print_ascii_graph(const std::vector<std::tuple<std::string, size_t>>& data);
rtk::Result<rtk::Unit> print_daily_full(const Tracker& tracker,
                                       std::optional<std::string_view> project_scope);
rtk::Result<rtk::Unit> print_weekly(const Tracker& tracker,
                                   std::optional<std::string_view> project_scope);
rtk::Result<rtk::Unit> print_monthly(const Tracker& tracker,
                                    std::optional<std::string_view> project_scope);
rtk::Result<rtk::Unit> show_recall_stats();
rtk::Result<std::optional<std::string>> resolve_project_scope(bool project);
std::optional<std::string_view> as_deref(const std::optional<std::string>& s);
std::string truncate_for_column(std::string_view text, size_t width);
std::string colorize_pct_cell(double pct, std::string_view padded);
std::string style_command_cell(std::string_view cmd);
std::string mini_bar(size_t value, size_t max, size_t width);
rtk::Result<rtk::Unit> export_json(const Tracker& tracker, bool history, bool daily, bool weekly,
                                  bool monthly, bool all,
                                  std::optional<std::string_view> project_scope);
rtk::Result<rtk::Unit> export_csv(const Tracker& tracker, bool daily, bool weekly, bool monthly,
                                 bool all, std::optional<std::string_view> project_scope);
rtk::Result<rtk::Unit> show_failures(const Tracker& tracker,
                                    std::optional<std::string_view> project_scope);
rtk::Result<bool> confirm_reset();

// ── The `colored` crate ──
//
// gain.rs styles text through `colored` (`text.bold().green()`, `bar.cyan()`,
// …). Its escape sequences and its on/off rules are reproduced here byte for
// byte: `control::ShouldColorize::from_env` in coloured-3.1.1/src/control.rs and
// `Display for ColoredString` in …/src/lib.rs, whose `compute_style` emits
// "\x1B[" + styles (";") + background + foreground + "m" and whose `Display`
// appends "\x1B[0m", escaping every reset sequence already inside the text.

/// `Color::to_fg_str` for the colours gain.rs names.
enum class Ansi : int {
  Red = 31,
  Green = 32,
  Yellow = 33,
  Cyan = 36,
  BrightCyan = 96,
};

/// Rust's `f64 as usize`: NaN is 0, negatives saturate to 0, values past
/// `usize::MAX` saturate to it. C++ leaves a negative-to-unsigned conversion
/// undefined, so the two cases Rust defines are spelled out.
size_t float_to_usize(double v) {
  if (!(v >= 0.0)) return 0;  // NaN and negatives
  if (v >= static_cast<double>(std::numeric_limits<size_t>::max())) {
    return std::numeric_limits<size_t>::max();
  }
  return static_cast<size_t>(v);
}

/// `ShouldColorize::normalize_env`: an unset (or non-UTF-8) variable is `None`,
/// anything but the literal "0" is `Some(true)`.
std::optional<bool> normalize_env(const std::optional<std::string>& value) {
  if (!value) return std::nullopt;
  return *value != "0";
}

/// `ShouldColorize::from_env` + `should_colorize`. A manual override is only
/// ever set by `configure_console_color`, which is `#[cfg(windows)]`, so on the
/// platforms rtk is built for there is none. As with the Rust `LazyLock
/// SHOULD_COLORIZE`, the environment is read once.
bool should_colorize() {
  static const bool colorize = [] {
    const std::optional<bool> clicolor =
        normalize_env(rtk::core::user_env::var("CLICOLOR"));
    // `resolve_clicolor_force(env::var("NO_COLOR"), env::var("CLICOLOR_FORCE"))`
    std::optional<bool> clicolor_force;
    if (normalize_env(rtk::core::user_env::var("CLICOLOR_FORCE")) == std::optional<bool>(true)) {
      clicolor_force = true;
    } else if (normalize_env(rtk::core::user_env::var("NO_COLOR")).has_value()) {
      clicolor_force = false;
    }
    if (clicolor_force) return *clicolor_force;
    return clicolor.value_or(true) && rtk::io::stdout_is_terminal();
  }();
  return colorize;
}

/// `Display for ColoredString` for a foreground colour plus COLORS' bold style:
/// `compute_style()`, the input with inner reset sequences escaped, "\x1B[0m".
std::string paint(std::string_view input, Ansi fg, bool bold) {
  // `Self::has_colors()`; `is_plain()` is false for every call here, a
  // foreground colour always being set.
  if (!should_colorize()) return std::string(input);

  std::string style = "\x1B[";
  if (bold) style.push_back('1');
  if (bold) style.push_back(';');
  style += std::to_string(static_cast<int>(fg));
  style.push_back('m');

  // `escape_inner_reset_sequences`
  const std::string reset = "\x1B[0m";
  std::string body(input);
  const std::vector<size_t> matches = rtk::str::match_indices(input, reset);
  for (size_t i = 0; i < matches.size(); ++i) {
    const size_t offset = matches[i] + reset.size() + i * style.size();
    body.insert(offset, style);
  }
  return style + body + "\x1B[0m";
}

}  // namespace

/// The `--reset` action, shared by every `rtk gain` arm so no flag
/// combination can silently drop it. Returns whether the reset ran.
Result<bool> run_reset(bool yes) {
  if (!yes && !RTK_TRY(confirm_reset())) {
    rtk::io::println("Aborted.");
    return false;
  }
  Tracker tracker = RTK_TRY(Tracker::new_().context("Failed to initialize tracking database"));
  RTK_TRY_VOID(tracker.reset_all().context("Failed to reset token savings"));
  // The reset replays the steps, so only a new open knows whether that worked.
  if (rtk::Result<Tracker> reopened = Tracker::new_(); reopened.is_ok()) {
    report_not_upgraded(reopened.value().not_upgraded());
  }
  // The tracking history is already gone, so that is said before the failure of an
  // unusable recall store (another database's file, a locked or failed migration,
  // read-only) is returned.
  if (rtk::Result<rtk::Unit> reset = rtk::core::retriever::reset_stats(); reset.is_err()) {
    rtk::Error e = std::move(reset).error();
    rtk::core::retriever::report_missing_table(e);
    rtk::io::println("{}", styled("Token savings reset to zero.", true));
    return rtk::Err(std::move(e).context("recall stats were not reset"));
  }
  report_not_upgraded(rtk::core::retriever::not_upgraded());
  rtk::io::println("{}", styled("Token savings and recall stats reset to zero.", true));
  return true;
}

namespace {

/// A database that failed to upgrade is used as it is, so a report says so.
void report_not_upgraded(std::optional<std::string> note) {
  if (note) {
    rtk::io::eprintln("rtk: {}", *note);
  }
}

/// The tracking database for a report.
rtk::Result<Tracker> tracker_for_report(std::string_view context) {
  Tracker tracker = RTK_TRY(Tracker::new_().context(std::string(context)));
  report_not_upgraded(tracker.not_upgraded());
  return tracker;
}

}  // namespace

rtk::Result<rtk::Unit> run(
    bool project,  // added: per-project scope flag
    bool graph, bool history, bool quota, std::string_view tier, bool daily, bool weekly,
    bool monthly, bool all, std::string_view format, bool failures, bool recalls, bool reset,
    bool yes, bool watch, uint8_t _verbose) {
  (void)_verbose;
  if (recalls && !reset) {
    return show_recall_stats();
  }
  std::optional<std::string> project_scope =
      RTK_TRY(resolve_project_scope(project));  // added: resolve project path

  if (reset) {
    RTK_TRY_VOID(run_reset(yes));
    return rtk::Ok();
  }

  Tracker tracker =
      RTK_TRY(tracker_for_report("Failed to initialize tracking database"));

  if (failures) {
    return show_failures(tracker, as_deref(project_scope));
  }

  const bool stdout_is_tty = rtk::io::stdout_is_terminal();

  switch (detail::watch_dispatch(watch, stdout_is_tty)) {
    case detail::WatchDispatch::Tui: {
      const std::optional<std::string_view> scope_arg = as_deref(project_scope);
      return gain_tui::run(scope_arg);
    }
    case detail::WatchDispatch::TextFallback:
      rtk::io::eprintln("rtk: --watch needs a terminal; showing the text view instead");
      break;
    case detail::WatchDispatch::Text:
      break;
  }

  // Handle export formats
  if (format == "json") {
    return export_json(
        tracker, history, daily, weekly, monthly, all,
        as_deref(project_scope));  // added: pass project scope
  }
  if (format == "csv") {
    return export_csv(
        tracker, daily, weekly, monthly, all,
        as_deref(project_scope));  // added: pass project scope
  }
  // Continue with text format

  rtk::core::tracking::GainSummary summary = RTK_TRY(
      tracker.get_summary_filtered(as_deref(project_scope))  // changed: use filtered variant
          .context("Failed to load token savings summary from database"));

  if (rtk::core::tee_file::legacy_tee_migration_pending()) {
    rtk::io::eprintln("{}",
                      paint(fmt::format("[rtk] {}", rtk::core::tee_file::LEGACY_TEE_NOTICE),
                            Ansi::Yellow, false));
    rtk::io::eprintln();
  }

  // `total_commands` counts only the rows that made it under the headline
  // input cap (`HEADLINE_INPUT_CAP_TOKENS`); every row above it is counted
  // in `oversized_excluded` instead. So a tracker whose rows are all
  // oversized has rows but no headline rows, and asking only about
  // `total_commands` would call that an empty database. The empty state is
  // for a tracker with no rows at all.
  if (summary.total_commands == 0 && summary.oversized_excluded == 0) {
    rtk::io::println("No tracking data yet.");
    rtk::io::println("Run some rtk commands to start tracking savings.");
    rtk::io::println();
    return rtk::Ok();
  }

  // Default view (summary)
  if (!daily && !weekly && !monthly && !all) {
    // added: scope-aware styled header // changed: merged upstream styled + project scope
    const std::string_view title = project_scope
                                       ? "RTK Token Savings (Project Scope)"
                                       : "RTK Token Savings (Global Scope)";
    rtk::io::println("{}", styled(title, true));
    rtk::io::println("{}", rtk::str::repeat("═", 60));
    // added: show project path when scoped
    if (project_scope) {
      rtk::io::println("Scope: {}", shorten_path(*project_scope));
    }
    rtk::io::println();

    // added: KPI-style aligned output
    print_kpi("Total commands", std::to_string(summary.total_commands));
    print_kpi("Input tokens", format_tokens(summary.total_input));
    print_kpi("Output tokens", format_tokens(summary.total_output));
    print_kpi(
        "Tokens saved",
        fmt::format("{} ({:.1f}%)", format_tokens(summary.total_saved), summary.avg_savings_pct));
    print_kpi(
        "Total exec time",
        fmt::format("{} (avg {})", format_duration(summary.total_time_ms),
                    format_duration(summary.avg_time_ms)));
    print_efficiency_meter(summary.avg_savings_pct);
    print_oversized_excluded(summary.oversized_excluded);
    rtk::io::println();

    const size_t untrusted_filters = rtk::hooks::trust::untrusted_active_filter_count();
    if (untrusted_filters > 0) {
      rtk::io::eprintln(
          "{}",
          paint(fmt::format(
                    "[rtk] {} untrusted custom filter(s) not applied — run `rtk trust`",
                    untrusted_filters),
                Ansi::Yellow, false));
      rtk::io::eprintln();
    }

    if (!summary.by_command.empty()) {
      // added: styled section header
      // The per-command table is not capped, so when rows were excluded
      // from the headline it counts more commands (and savings) than the
      // summary above it. Say so, rather than leave two figures on one
      // page with no explanation.
      const std::string_view by_command_header =
          summary.oversized_excluded > 0 ? "By Command (unfiltered)" : "By Command";
      rtk::io::println("{}", styled(by_command_header, true));

      // added: dynamic column widths for clean alignment
      const size_t cmd_width = 24;
      const size_t impact_width = 10;
      size_t count_width = 5;
      for (const auto& row : summary.by_command) {
        const size_t w = std::to_string(std::get<1>(row)).size();
        if (w > count_width) count_width = w;
      }
      size_t saved_width = 5;
      for (const auto& row : summary.by_command) {
        const size_t w = format_tokens(std::get<2>(row)).size();
        if (w > saved_width) saved_width = w;
      }
      size_t time_width = 6;
      for (const auto& row : summary.by_command) {
        const size_t w = command_time_label(std::get<0>(row), std::get<4>(row)).size();
        if (w > time_width) time_width = w;
      }

      const size_t table_width = 3 + 2 + cmd_width + 2 + count_width + 2 + saved_width + 2 + 6 +
                                 2 + time_width + 2 + impact_width;
      rtk::io::println("{}", rtk::str::repeat("─", table_width));
      rtk::io::println(
          "{}  {}  {}  {}  {}  {}  {}", rtk::str::pad_right_align("#", 3),
          rtk::str::pad_left_align("Command", cmd_width),
          rtk::str::pad_right_align("Count", count_width),
          rtk::str::pad_right_align("Saved", saved_width), rtk::str::pad_right_align("Total%", 6),
          rtk::str::pad_right_align("Time", time_width),
          rtk::str::pad_left_align("Impact", impact_width));
      rtk::io::println("{}", rtk::str::repeat("─", table_width));

      // `.max().unwrap_or(1)`: the rows are non-empty here, so the maximum is
      // over them, and 0 is a value it can take.
      size_t max_saved = std::get<2>(summary.by_command[0]);
      for (const auto& row : summary.by_command) {
        const size_t saved = std::get<2>(row);
        if (saved > max_saved) max_saved = saved;
      }

      for (size_t idx = 0; idx < summary.by_command.size(); ++idx) {
        const auto& [cmd, count, saved, pct, avg_time] = summary.by_command[idx];
        const std::string row_idx = rtk::str::pad_right_align(std::to_string(idx + 1), 2) + ".";
        const std::string cmd_cell =
            style_command_cell(truncate_for_column(
                cmd, cmd_width));  // added: colored command
        const std::string count_cell = rtk::str::pad_right_align(std::to_string(count), count_width);
        const std::string saved_cell =
            rtk::str::pad_right_align(format_tokens(saved), saved_width);
        const std::string pct_plain =
            rtk::str::pad_right_align(fmt::format("{:.1f}%", pct), 6);
        const std::string pct_cell =
            colorize_pct_cell(pct, pct_plain);  // added: color-coded percentage
        const std::string time_cell =
            rtk::str::pad_right_align(command_time_label(cmd, avg_time), time_width);
        const std::string impact = mini_bar(saved, max_saved, impact_width);  // added: impact bar
        rtk::io::println("{}  {}  {}  {}  {}  {}  {}", row_idx, cmd_cell, count_cell, saved_cell,
                         pct_cell, time_cell, impact);
      }
      rtk::io::println("{}", rtk::str::repeat("─", table_width));
      rtk::io::println();
    }

    if (graph && !summary.by_day.empty()) {
      rtk::io::println("{}",
                       styled("Daily Savings (last 30 days)", true));  // added: styled header
      rtk::io::println("──────────────────────────────────────────────────────────");
      print_ascii_graph(summary.by_day);
      rtk::io::println();
    }

    if (history) {
      std::vector<rtk::core::tracking::CommandRecord> recent = RTK_TRY(
          tracker.get_recent_filtered(10, as_deref(project_scope)));  // changed: filtered
      if (!recent.empty()) {
        rtk::io::println("{}", styled("Recent Commands", true));  // added: styled header
        rtk::io::println("──────────────────────────────────────────────────────────");
        for (const auto& rec : recent) {
          const std::string time = rec.timestamp.to_local().format("%m-%d %H:%M");
          const std::string cmd_short = truncate(rec.rtk_cmd, 25);
          // added: tier indicators by savings level
          const std::string_view sign = rec.savings_pct >= 70.0   ? "▲"
                                        : rec.savings_pct >= 30.0 ? "■"
                                                                  : "•";
          // `{:<25}` on `cmd_short`, whose char count is at most 28 by then
          // (`truncate` keeps 22 chars + "..." for a longer command).
          rtk::io::println("{} {} {} -{:.0f}% ({})", time, sign,
                           rtk::str::pad_left_align(cmd_short, 25), rec.savings_pct,
                           format_tokens(rec.saved_tokens));
        }
        rtk::io::println();
      }
    }

    if (quota) {
      const size_t ESTIMATED_PRO_MONTHLY = 6'000'000;

      size_t quota_tokens = 0;
      std::string_view tier_name;
      if (tier == "pro") {
        quota_tokens = ESTIMATED_PRO_MONTHLY;
        tier_name = "Pro ($20/mo)";
      } else if (tier == "5x") {
        quota_tokens = ESTIMATED_PRO_MONTHLY * 5;
        tier_name = "Max 5x ($100/mo)";
      } else if (tier == "20x") {
        quota_tokens = ESTIMATED_PRO_MONTHLY * 20;
        tier_name = "Max 20x ($200/mo)";
      } else {
        quota_tokens = ESTIMATED_PRO_MONTHLY;
        tier_name = "Pro ($20/mo)";
      }

      const double quota_pct =
          (static_cast<double>(summary.total_saved) / static_cast<double>(quota_tokens)) * 100.0;

      rtk::io::println("{}",
                       styled("Monthly Quota Analysis", true));  // added: styled header
      rtk::io::println("──────────────────────────────────────────────────────────");
      print_kpi("Subscription tier", std::string(tier_name));  // added: KPI style
      print_kpi("Estimated monthly quota", format_tokens(quota_tokens));
      print_kpi("Tokens saved (lifetime)", format_tokens(summary.total_saved));
      print_kpi("Quota preserved", fmt::format("{:.1f}%", quota_pct));
      rtk::io::println();
      rtk::io::println("Note: Heuristic estimate based on ~44K tokens/5h (Pro baseline)");
      rtk::io::println("      Actual limits use rolling 5-hour windows, not monthly caps.");
    }

    return rtk::Ok();
  }

  // Time breakdown views
  if (all || daily) {
    RTK_TRY_VOID(print_daily_full(tracker, as_deref(project_scope)));  // changed: pass project scope
  }

  if (all || weekly) {
    RTK_TRY_VOID(print_weekly(tracker, as_deref(project_scope)));  // changed: pass project scope
  }

  if (all || monthly) {
    RTK_TRY_VOID(print_monthly(tracker, as_deref(project_scope)));  // changed: pass project scope
  }

  // The period tables apply the same headline cap, so a tracker whose rows
  // are all oversized prints only "No daily data available." here. Name the
  // exclusion, as the summary view does, so that does not read as nothing
  // having been tracked.
  print_oversized_excluded(summary.oversized_excluded);

  return rtk::Ok();
}

namespace {

/// The `Excluded:` KPI: rows left out of the capped aggregates. Prints nothing
/// when no row was excluded.
void print_oversized_excluded(size_t count) {
  if (count > 0) {
    print_kpi("Excluded",
              fmt::format("{} oversized outputs (input past the ~30k-char agent cap)", count));
  }
}

// ── Display helpers (TTY-aware) ── // added: entire section

/// Format text with bold styling (TTY-aware). // added
std::string styled(std::string_view text, bool strong) {
  if (!rtk::io::stdout_is_terminal()) {
    return std::string(text);
  }
  if (strong) {
    return paint(text, Ansi::Green, true);
  }
  return std::string(text);
}

void print_kpi(std::string_view label, std::string value) {
  // `{:<18}` on `format!("{label}:")`: Rust pads by char count.
  rtk::io::println("{} {}", rtk::str::pad_left_align(fmt::format("{}:", label), 18), value);
}

}  // namespace

namespace detail {

std::string command_time_label(std::string_view command, uint64_t avg_time_ms) {
  if (rtk::core::tracking::is_timed_command(command)) {
    return format_duration(avg_time_ms);
  }
  return "-";
}

}  // namespace detail

namespace {

/// Colorize percentage based on savings tier (TTY-aware). // added
std::string colorize_pct_cell(double pct, std::string_view padded) {
  if (!rtk::io::stdout_is_terminal()) {
    return std::string(padded);
  }
  if (pct >= 70.0) {
    return paint(padded, Ansi::Green, true);
  }
  if (pct >= 40.0) {
    return paint(padded, Ansi::Yellow, true);
  }
  return paint(padded, Ansi::Red, true);
}

/// Truncate text to fit column width with ellipsis. // added
std::string truncate_for_column(std::string_view text, size_t width) {
  if (width == 0) {
    return std::string();
  }
  const size_t char_count = rtk::str::char_count(text);
  if (char_count <= width) {
    return rtk::str::pad_left_align(text, width);
  }
  if (width <= 3) {
    return rtk::str::take_chars(text, width);
  }
  std::string out = rtk::str::take_chars(text, width - 3);
  out += "...";
  return out;
}

/// Style command names with cyan+bold (TTY-aware). // added
std::string style_command_cell(std::string_view cmd) {
  if (!rtk::io::stdout_is_terminal()) {
    return std::string(cmd);
  }
  return paint(cmd, Ansi::BrightCyan, true);
}

/// Render a proportional bar chart segment (TTY-aware). // added
std::string mini_bar(size_t value, size_t max, size_t width) {
  if (max == 0 || width == 0) {
    return std::string();
  }
  size_t filled = float_to_usize(std::round((static_cast<double>(value) /
                                             static_cast<double>(max)) *
                                            static_cast<double>(width)));
  filled = filled < width ? filled : width;
  std::string bar = rtk::str::repeat("█", filled);
  bar += rtk::str::repeat("░", width - filled);
  if (rtk::io::stdout_is_terminal()) {
    return paint(bar, Ansi::Cyan, false);
  }
  return bar;
}

/// Print an efficiency meter with colored progress bar (TTY-aware). // added
void print_efficiency_meter(double pct) {
  const size_t width = 24;
  size_t filled = float_to_usize(std::round((pct / 100.0) * static_cast<double>(width)));
  filled = filled < width ? filled : width;
  const std::string meter = rtk::str::repeat("█", filled) + rtk::str::repeat("░", width - filled);
  if (rtk::io::stdout_is_terminal()) {
    const std::string pct_str = fmt::format("{:.1f}%", pct);
    std::string colored_pct;
    if (pct >= 70.0) {
      colored_pct = paint(pct_str, Ansi::Green, true);
    } else if (pct >= 40.0) {
      colored_pct = paint(pct_str, Ansi::Yellow, true);
    } else {
      colored_pct = paint(pct_str, Ansi::Red, true);
    }
    rtk::io::println("Efficiency meter: {} {}", paint(meter, Ansi::Green, false), colored_pct);
  } else {
    rtk::io::println("Efficiency meter: {} {:.1f}%", meter, pct);
  }
}

const std::string_view ISSUES_URL = "https://github.com/rtk-ai/rtk/issues";

}  // namespace

namespace detail {

/// Bands match `colorize_recall_rate` so the colour and the wording never disagree.
std::string_view recall_verdict(int64_t elisions, int64_t recalls) {
  if (elisions < VERDICT_MIN_ELISIONS) {
    return "-";
  }
  const int64_t p = recalls * 100 / elisions;
  if (p >= 30) return "too aggressive";
  if (p >= 10) return "watch";
  return "ok";
}

}  // namespace detail

namespace {

std::string colorize_recall_rate(int64_t pct, std::string_view padded) {
  if (!rtk::io::stdout_is_terminal()) {
    return std::string(padded);
  }
  if (pct >= 30) {
    return paint(padded, Ansi::Red, true);
  }
  if (pct >= 10) {
    return paint(padded, Ansi::Yellow, true);
  }
  return paint(padded, Ansi::Green, true);
}

rtk::Result<rtk::Unit> show_recall_stats() {
  using rtk::core::retriever::RecoveryMode;

  const RecoveryMode mode = rtk::core::config::Config::load().unwrap_or_default().retriever.mode;
  std::string_view mode_label;
  switch (mode) {
    case RecoveryMode::Sqlite: mode_label = "sqlite"; break;
    case RecoveryMode::Tee: mode_label = "tee"; break;
    case RecoveryMode::Disabled: mode_label = "disabled"; break;
  }
  rtk::Result<std::vector<rtk::core::retriever::RecallStat>> snapshot =
      rtk::core::retriever::stats_snapshot();
  if (snapshot.is_err()) {
    rtk::core::retriever::report_missing_table(snapshot.error());
  }
  std::vector<rtk::core::retriever::RecallStat> stats =
      RTK_TRY(std::move(snapshot).context("Recall store unavailable"));
  report_not_upgraded(rtk::core::retriever::not_upgraded());

  rtk::io::println("{}", styled("RTK Recall Efficiency", true));
  rtk::io::println("{}", rtk::str::repeat("═", 60));
  rtk::io::println("Mode: {}", mode_label);
  rtk::io::println();

  if (stats.empty()) {
    rtk::io::println("No recall activity recorded yet.");
    rtk::io::println("Stats appear once filters elide output (failures, trimmed lists).");
    return rtk::Ok();
  }

  // `.max().unwrap_or(6).clamp(6, 24)`
  size_t slug_width = rtk::str::char_count(stats[0].slug);
  for (const auto& s : stats) {
    const size_t w = rtk::str::char_count(s.slug);
    if (w > slug_width) slug_width = w;
  }
  slug_width = slug_width < 6 ? 6 : (slug_width > 24 ? 24 : slug_width);
  const size_t table_width =
      slug_width + 2 + 8 + 2 + 8 + 2 + 6 + 2 + detail::VERDICT_WIDTH;

  const auto render = [&](std::string_view title, std::string_view mode_key,
                          std::string_view prefix) {
    std::vector<const rtk::core::retriever::RecallStat*> rows;
    for (const auto& s : stats) {
      if (std::string_view(s.mode) == mode_key) rows.push_back(&s);
    }
    if (rows.empty()) {
      return;
    }
    rtk::io::println("{}", styled(title, true));
    rtk::io::println("{}", rtk::str::repeat("─", table_width));
    rtk::io::println("{}  {}  {}  {}  Verdict", rtk::str::pad_left_align("Filter", slug_width),
                     rtk::str::pad_right_align("Elisions", 8),
                     rtk::str::pad_right_align("Recalled", 8),
                     rtk::str::pad_right_align("Rate", 6));
    rtk::io::println("{}", rtk::str::repeat("─", table_width));
    for (const rtk::core::retriever::RecallStat* s : rows) {
      int64_t pct = 0;
      std::string rate;
      if (s->elisions > 0) {
        pct = s->recalls * 100 / s->elisions;
        rate = fmt::format("{}{}%", prefix, pct);
      } else {
        pct = 0;
        rate = "-";
      }
      rtk::io::println("{}  {}  {}  {}  {}", truncate_for_column(s->slug, slug_width),
                       rtk::str::pad_right_align(std::to_string(s->elisions), 8),
                       rtk::str::pad_right_align(std::to_string(s->recalls), 8),
                       colorize_recall_rate(pct, rtk::str::pad_right_align(rate, 6)),
                       colorize_recall_rate(pct, detail::recall_verdict(s->elisions, s->recalls)));
    }
    rtk::io::println();
  };

  render("Sqlite (exact — reads go through rtk recall)", "sqlite", "");
  render("Tee (approximate — bash-observed reads only)", "tee", "≥");

  rtk::io::println("\"too aggressive\" means the filter hides output the agent comes back for.");
  rtk::io::println("Each recall costs an extra API turn plus the full output, so it cancels");
  rtk::io::println("the savings on that command instead of adding to them.");
  rtk::io::println(
      "\"-\" means fewer than {} elisions so far: not enough data to judge.",
      detail::VERDICT_MIN_ELISIONS);
  rtk::io::println();
  rtk::io::println("Raise that filter's cap, or report it: {}", ISSUES_URL);
  return rtk::Ok();
}

}  // namespace

namespace detail {

/// The `rtk gain --failures` report, scoped to `project_scope` when given.
std::string render_failures(const ParseFailureSummary& summary,
                            std::optional<std::string_view> project_scope) {
  std::string out;

  if (summary.total == 0) {
    if (project_scope) {
      out += "No parse failures recorded for this project.\n";
    } else {
      out += "No parse failures recorded.\n";
      out +=
          "This means all commands parsed successfully (or fallback hasn't triggered yet).\n";
    }
    return out;
  }

  const std::string_view title = project_scope ? "RTK Parse Failures (Project Scope)"
                                               : "RTK Parse Failures";
  fmt::format_to(std::back_inserter(out), "{}\n", styled(title, true));
  fmt::format_to(std::back_inserter(out), "{}\n", rtk::str::repeat("═", 60));
  if (project_scope) {
    fmt::format_to(std::back_inserter(out), "Scope: {}\n", shorten_path(*project_scope));
  }
  out.push_back('\n');

  fmt::format_to(std::back_inserter(out), "{} {}\n",
                 rtk::str::pad_left_align("Total failures:", 18), summary.total);
  fmt::format_to(std::back_inserter(out), "{} {:.1f}%\n",
                 rtk::str::pad_left_align("Recovery rate:", 18), summary.recovery_rate);
  out.push_back('\n');

  if (!summary.top_commands.empty()) {
    fmt::format_to(std::back_inserter(out), "{}\n", styled("Top Commands (by frequency)", true));
    fmt::format_to(std::back_inserter(out), "{}\n", rtk::str::repeat("─", 60));
    for (const auto& [cmd, count] : summary.top_commands) {
      fmt::format_to(std::back_inserter(out), "  {}x  {}\n", rtk::str::pad_right_align(
                         std::to_string(count), 4),
                     truncate(cmd, 50));
    }
    out.push_back('\n');
  }

  if (!summary.recent.empty()) {
    fmt::format_to(std::back_inserter(out), "{}\n", styled("Recent Failures (last 10)", true));
    fmt::format_to(std::back_inserter(out), "{}\n", rtk::str::repeat("─", 60));
    for (const rtk::core::tracking::ParseFailureRecord& rec : summary.recent) {
      // ISSUE #2787: floor to the previous char boundary so the prefix
      // never exceeds 16 bytes and never lands mid-character
      const std::string_view ts_short =
          rtk::str::slice(rec.timestamp, 0, rtk::str::floor_char_boundary(rec.timestamp, 16));
      const std::string_view status = rec.fallback_succeeded ? "ok" : "FAIL";
      std::string location;
      if (std::optional<std::string> l = failure_location(rec.project_path, project_scope)) {
        location = fmt::format("  ({})", *l);
      } else {
        location = "";
      }
      fmt::format_to(std::back_inserter(out), "  {} [{}] {}{}\n", ts_short, status,
                     truncate(rec.raw_command, 40), location);
    }
    out.push_back('\n');
  }

  return out;
}

}  // namespace detail

namespace {

/// Resolve project scope from --project flag. // added
rtk::Result<std::optional<std::string>> resolve_project_scope(bool project) {
  if (!project) {
    return std::optional<std::string>{};
  }
  rtk::PathBuf cwd = RTK_TRY(rtk::core::user_dirs::current_dir()
                                 .context("Failed to resolve current working directory"));
  // `cwd.canonicalize().unwrap_or(cwd)`
  rtk::Result<rtk::Path> canonical = rtk::fs::canonicalize(cwd);
  const rtk::Path resolved = canonical.is_ok() ? std::move(canonical).value() : std::move(cwd);
  return std::optional<std::string>(resolved.to_string_lossy());
}

/// `Option<&str>` of an owned `Option<String>`: `.as_deref()`.
std::optional<std::string_view> as_deref(const std::optional<std::string>& s) {
  if (!s) return std::nullopt;
  return std::string_view(*s);
}

}  // namespace

namespace detail {

/// Where a failure row happened, relative to what the view is already showing.
///
/// Unscoped, the full project path: the last component alone cannot tell
/// `projA/sub` from `proj1/sub`. Scoped, the subdirectory below the scope, and
/// nothing for a row at the scope root. Rows recorded before `project_path`
/// existed carry `''` and have no location.
std::optional<std::string> failure_location(std::string_view project_path,
                                            std::optional<std::string_view> project_scope) {
  if (project_path.empty()) {
    return std::nullopt;
  }
  if (!project_scope) {
    return std::string(project_path);
  }
  const std::string_view scope = *project_scope;
  if (project_path == scope) {
    return std::nullopt;
  }
  std::optional<std::string_view> below;
  if (std::optional<std::string_view> rest = rtk::str::strip_prefix(project_path, scope)) {
    std::string_view trimmed = rtk::str::trim_start_matches_if(
        *rest, [](char32_t c) { return c == '/' || c == '\\'; });
    if (!trimmed.empty()) below = trimmed;
  }
  return std::string(below ? *below : project_path);
}

}  // namespace detail

namespace {

/// Shorten long absolute paths for display.
std::string shorten_path(std::string_view path) {
  const rtk::PathBuf path_buf = rtk::PathBuf(path);
  std::vector<std::string> comps;
  for (const std::string& c : path_buf.components()) {
    comps.push_back(c);
  }
  if (comps.size() <= 4) {
    return std::string(path);
  }
  const std::string& root = comps[0];
  if (root == "/" || root.empty()) {
    return fmt::format("/.../{}/{}", comps[comps.size() - 2], comps[comps.size() - 1]);
  }
  return fmt::format("{}/.../{}/{}", root, comps[comps.size() - 2], comps[comps.size() - 1]);
}

void print_ascii_graph(const std::vector<std::tuple<std::string, size_t>>& data) {
  if (data.empty()) {
    return;
  }

  size_t max_val = std::get<1>(data[0]);
  for (const auto& [date, v] : data) {
    if (v > max_val) max_val = v;
  }
  const size_t width = 40;

  for (const auto& [date, value] : data) {
    const std::string_view date_short =
        date.size() >= 10 ? rtk::str::slice(date, 5, 10) : std::string_view(date);

    const size_t bar_len =
        max_val > 0 ? float_to_usize((static_cast<double>(value) / static_cast<double>(max_val)) *
                                     static_cast<double>(width))
                    : 0;

    const std::string bar = rtk::str::repeat("█", bar_len);
    const std::string spaces = rtk::str::repeat(" ", width - bar_len);

    rtk::io::println("{} │{}{} {}", date_short, bar, spaces, format_tokens(value));
  }
}

rtk::Result<rtk::Unit> print_daily_full(const Tracker& tracker,
                                        std::optional<std::string_view> project_scope) {
  // changed: add project scope
  std::vector<DayStats> days =
      RTK_TRY(tracker.get_all_days_filtered(project_scope));  // changed: use filtered variant
  print_period_table(days);
  return rtk::Ok();
}

rtk::Result<rtk::Unit> print_weekly(const Tracker& tracker,
                                    std::optional<std::string_view> project_scope) {
  // changed: add project scope
  std::vector<WeekStats> weeks =
      RTK_TRY(tracker.get_by_week_filtered(project_scope));  // changed: use filtered variant
  print_period_table(weeks);
  return rtk::Ok();
}

rtk::Result<rtk::Unit> print_monthly(const Tracker& tracker,
                                     std::optional<std::string_view> project_scope) {
  // changed: add project scope
  std::vector<MonthStats> months =
      RTK_TRY(tracker.get_by_month_filtered(project_scope));  // changed: use filtered variant
  print_period_table(months);
  return rtk::Ok();
}

}  // namespace

namespace {

struct ExportSummary {
  size_t total_commands = 0;
  size_t total_input = 0;
  size_t total_output = 0;
  size_t total_saved = 0;
  double avg_savings_pct = 0.0;
  uint64_t total_time_ms = 0;
  uint64_t avg_time_ms = 0;
  size_t oversized_excluded = 0;

  /// `#[derive(Serialize)]`: field declaration order.
  rtk::json::Value to_json() const {
    rtk::json::Value v = rtk::json::Value::object();
    v["total_commands"] = total_commands;
    v["total_input"] = total_input;
    v["total_output"] = total_output;
    v["total_saved"] = total_saved;
    v["avg_savings_pct"] = avg_savings_pct;
    v["total_time_ms"] = total_time_ms;
    v["avg_time_ms"] = avg_time_ms;
    v["oversized_excluded"] = oversized_excluded;
    return v;
  }
};

struct ExportData {
  ExportSummary summary;
  std::optional<rtk::core::tracking::OutputAccounting> output_accounting;
  std::optional<std::vector<rtk::core::tracking::InvocationRecord>> commands;
  std::optional<std::vector<rtk::core::tracking::RecallEventRecord>> recall_events;
  std::optional<std::vector<DayStats>> daily;
  std::optional<std::vector<WeekStats>> weekly;
  std::optional<std::vector<MonthStats>> monthly;

  /// `#[derive(Serialize)]` with `skip_serializing_if = "Option::is_none"`.
  rtk::json::Value to_json() const {
    // serde writes the fields in declaration order: `summary` first.
    rtk::json::Value v = rtk::json::Value::object();
    v["summary"] = summary.to_json();
    if (output_accounting) v["output_accounting"] = output_accounting->to_json();
    if (commands) {
      rtk::json::Value rows = rtk::json::Value::array();
      for (const auto& r : *commands) rows.push_back(r.to_json());
      v["commands"] = std::move(rows);
    }
    if (recall_events) {
      rtk::json::Value rows = rtk::json::Value::array();
      for (const auto& r : *recall_events) rows.push_back(r.to_json());
      v["recall_events"] = std::move(rows);
    }
    if (daily) {
      rtk::json::Value rows = rtk::json::Value::array();
      for (const auto& r : *daily) rows.push_back(r.to_json());
      v["daily"] = std::move(rows);
    }
    if (weekly) {
      rtk::json::Value rows = rtk::json::Value::array();
      for (const auto& r : *weekly) rows.push_back(r.to_json());
      v["weekly"] = std::move(rows);
    }
    if (monthly) {
      rtk::json::Value rows = rtk::json::Value::array();
      for (const auto& r : *monthly) rows.push_back(r.to_json());
      v["monthly"] = std::move(rows);
    }
    return v;
  }
};

rtk::Result<rtk::Unit> export_json(const Tracker& tracker, bool history, bool daily, bool weekly,
                                  bool monthly, bool all,
                                  std::optional<std::string_view> project_scope) {
  rtk::core::tracking::GainSummary summary = RTK_TRY(
      tracker.get_summary_filtered(project_scope)  // changed: use filtered variant
          .context("Failed to load token savings summary from database"));

  ExportData export_data;

  // `history.then(|| tracker.output_accounting(project_scope)).transpose()?`
  if (history) {
    export_data.output_accounting = RTK_TRY(tracker.output_accounting(project_scope));
  }
  if (history) {
    export_data.commands = RTK_TRY(tracker.invocation_history(100, project_scope));
  }
  if (history) {
    export_data.recall_events = RTK_TRY(tracker.recall_event_history(100, project_scope));
  }
  export_data.summary = ExportSummary{summary.total_commands,
                                      summary.total_input,
                                      summary.total_output,
                                      summary.total_saved,
                                      summary.avg_savings_pct,
                                      summary.total_time_ms,
                                      summary.avg_time_ms,
                                      summary.oversized_excluded};
  if (all || daily) {
    export_data.daily =
        RTK_TRY(tracker.get_all_days_filtered(project_scope));  // changed: use filtered
  }
  if (all || weekly) {
    export_data.weekly =
        RTK_TRY(tracker.get_by_week_filtered(project_scope));  // changed: use filtered
  }
  if (all || monthly) {
    export_data.monthly =
        RTK_TRY(tracker.get_by_month_filtered(project_scope));  // changed: use filtered
  }

  const std::string json = rtk::json::to_string_pretty(export_data.to_json());
  rtk::io::println("{}", json);

  return rtk::Ok();
}

rtk::Result<rtk::Unit> export_csv(const Tracker& tracker, bool daily, bool weekly, bool monthly,
                                 bool all, std::optional<std::string_view> project_scope) {
  if (all || daily) {
    std::vector<DayStats> days =
        RTK_TRY(tracker.get_all_days_filtered(project_scope));  // changed: use filtered
    rtk::io::println("# Daily Data");
    rtk::io::println(
        "date,commands,input_tokens,output_tokens,saved_tokens,savings_pct,total_time_ms,"
        "avg_time_ms");
    for (const DayStats& day : days) {
      rtk::io::println("{},{},{},{},{},{:.2f},{},{}", day.date, day.commands, day.input_tokens,
                       day.output_tokens, day.saved_tokens, day.savings_pct, day.total_time_ms,
                       day.avg_time_ms);
    }
    rtk::io::println();
  }

  if (all || weekly) {
    std::vector<WeekStats> weeks =
        RTK_TRY(tracker.get_by_week_filtered(project_scope));  // changed: use filtered
    rtk::io::println("# Weekly Data");
    rtk::io::println(
        "week_start,week_end,commands,input_tokens,output_tokens,saved_tokens,savings_pct,"
        "total_time_ms,avg_time_ms");
    for (const WeekStats& week : weeks) {
      rtk::io::println("{},{},{},{},{},{},{:.2f},{},{}", week.week_start, week.week_end,
                       week.commands, week.input_tokens, week.output_tokens, week.saved_tokens,
                       week.savings_pct, week.total_time_ms, week.avg_time_ms);
    }
    rtk::io::println();
  }

  if (all || monthly) {
    std::vector<MonthStats> months =
        RTK_TRY(tracker.get_by_month_filtered(project_scope));  // changed: use filtered
    rtk::io::println("# Monthly Data");
    rtk::io::println(
        "month,commands,input_tokens,output_tokens,saved_tokens,savings_pct,total_time_ms,"
        "avg_time_ms");
    for (const MonthStats& month : months) {
      rtk::io::println("{},{},{},{},{},{:.2f},{},{}", month.month, month.commands,
                       month.input_tokens, month.output_tokens, month.saved_tokens,
                       month.savings_pct, month.total_time_ms, month.avg_time_ms);
    }
  }

  return rtk::Ok();
}

rtk::Result<rtk::Unit> show_failures(const Tracker& tracker,
                                    std::optional<std::string_view> project_scope) {
  ParseFailureSummary summary = RTK_TRY(
      tracker.get_parse_failure_summary_filtered(project_scope)
          .context("Failed to load parse failure data"));
  rtk::io::print("{}", detail::render_failures(summary, project_scope));
  return rtk::Ok();
}

/// Prompt the user to confirm a destructive reset operation.
/// Defaults to No in non-interactive (piped) environments.
rtk::Result<bool> confirm_reset() {
  rtk::io::eprint(
      "This will permanently delete all tracking data and recall counters (stored outputs are "
      "kept). Continue? [y/N] ");
  (void)rtk::io::stderr_flush();

  if (!rtk::io::stdin_is_terminal()) {
    rtk::io::eprintln("(non-interactive mode, defaulting to N)");
    return false;
  }

  std::string line;
  RTK_TRY_VOID(rtk::io::stdin_read_line(line).context("Failed to read confirmation"));

  const std::string answer = rtk::str::to_lowercase(rtk::str::trim(line));
  return answer == "y" || answer == "yes";
}

}  // namespace

namespace detail {

WatchDispatch watch_dispatch(bool watch, bool stdout_is_tty) {
  if (watch && !stdout_is_tty) {
    return WatchDispatch::TextFallback;
  } else if (watch) {
    return WatchDispatch::Tui;
  } else {
    return WatchDispatch::Text;
  }
}

}  // namespace detail

}  // namespace rtk::analytics::gain
