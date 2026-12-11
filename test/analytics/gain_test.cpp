// Tests for analytics/gain.hpp: `rtk gain`'s report renderers.
//
// The Rust test module is `#[cfg(test)] mod tests` at the bottom of
// src/analytics/gain.rs. Its one `#[cfg(windows)]` test
// (`plain_output_only_for_consoles_that_cannot_render_ansi`) has no C++
// counterpart, as PORTING.md's Platform section says, so it is not here.
//
// The fixtures the failure tests record through `Tracker::new_in_memory` need
// core/tracking.cpp; where it is absent the test cannot link, and the report
// names it.

#include "analytics/gain.hpp"

#include "compat/str.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using rtk::analytics::gain::detail::command_time_label;
using rtk::analytics::gain::detail::failure_location;
using rtk::analytics::gain::detail::recall_verdict;
using rtk::analytics::gain::detail::render_failures;
using rtk::analytics::gain::detail::VERDICT_WIDTH;
using rtk::analytics::gain::detail::watch_dispatch;
using rtk::analytics::gain::detail::WatchDispatch;

}  // namespace

TEST(Gain, watch_without_tty_falls_back_to_text) {
  EXPECT_EQ(watch_dispatch(true, false), WatchDispatch::TextFallback);
}

TEST(Gain, watch_with_tty_launches_tui) {
  EXPECT_EQ(watch_dispatch(true, true), WatchDispatch::Tui);
}

TEST(Gain, no_watch_request_stays_on_text_view) {
  EXPECT_EQ(watch_dispatch(false, true), WatchDispatch::Text);
  EXPECT_EQ(watch_dispatch(false, false), WatchDispatch::Text);
}

TEST(Gain, test_recall_verdict_needs_a_sample_before_judging) {
  EXPECT_EQ(recall_verdict(4, 4), "-");
  EXPECT_EQ(recall_verdict(0, 0), "-");
  EXPECT_EQ(recall_verdict(5, 5), "too aggressive");
}

TEST(Gain, test_recall_verdict_bands_match_the_colour_bands) {
  EXPECT_EQ(recall_verdict(100, 29), "watch");
  EXPECT_EQ(recall_verdict(100, 30), "too aggressive");
  EXPECT_EQ(recall_verdict(100, 9), "ok");
  EXPECT_EQ(recall_verdict(100, 10), "watch");
  EXPECT_EQ(recall_verdict(100, 0), "ok");
}

TEST(Gain, test_recall_verdict_fits_its_column) {
  for (const char* v : {"-", "ok", "watch", "too aggressive"}) {
    EXPECT_LE(std::string_view(v).size(), VERDICT_WIDTH) << v << " overflows the column";
  }
}

TEST(Gain, command_time_label_distinguishes_untimed_groups_from_zero_ms_filters) {
  EXPECT_EQ(command_time_label("rtk fallback: claude", 2'000), "-");
  EXPECT_EQ(command_time_label("rtk:passthrough git show HEAD", 1'000), "-");
  EXPECT_EQ(command_time_label("rtk bypass echo hi", 3'002), "-");
  EXPECT_EQ(command_time_label("rtk proxy git log -20", 4'003), "-");
  EXPECT_EQ(command_time_label("rtk git zz (passthrough)", 3'002), "-");
  EXPECT_EQ(command_time_label("rtk grep", 0), "0ms");
}

namespace {

/// Records `<root>/a`, `<root>/a/sub` and `<root>/b/sub` and returns the tracker.
struct FailureFixture {
  rtk::core::tracking::Tracker tracker;
  std::string a;
  std::string a_sub;
  std::string b_sub;
};

FailureFixture failure_fixture() {
  rtk::core::tracking::Tracker tracker =
      rtk::core::tracking::Tracker::new_in_memory().expect("in-memory tracker");
  const char sep = rtk::MAIN_SEPARATOR;
  const std::string a = fmt::format("{0}w{0}a", sep);
  const std::string a_sub = fmt::format("{}{}", a, sep) + "sub";
  const std::string b_sub = fmt::format("{0}w{0}b{0}sub", sep);
  const std::vector<std::pair<std::string, std::string>> rows = {
      {a, "cmd_a"}, {a_sub, "cmd_a_sub"}, {b_sub, "cmd_b_sub"}};
  for (const auto& [path, cmd] : rows) {
    tracker.record_parse_failure_in(path, cmd, "err", false).expect("record should succeed");
  }
  return FailureFixture{std::move(tracker), a, a_sub, b_sub};
}

}  // namespace

TEST(Gain, test_failure_location) {
  const char sep = rtk::MAIN_SEPARATOR;
  const std::string scope = fmt::format("{0}w{0}a", sep);
  const std::string sub = fmt::format("{}{}", scope, sep) + "sub";
  // Unscoped: the full path, so `a/sub` and `b/sub` stay distinct
  EXPECT_EQ(failure_location(sub, std::nullopt), std::optional<std::string>(sub));
  // Scoped: nothing at the scope root, the subdirectory below it otherwise
  EXPECT_EQ(failure_location(scope, std::optional<std::string_view>(scope)), std::nullopt);
  EXPECT_EQ(failure_location(sub, std::optional<std::string_view>(scope)),
            std::optional<std::string>("sub"));
  // Pre-migration rows carry '' and get no location in either view
  EXPECT_EQ(failure_location("", std::nullopt), std::nullopt);
  EXPECT_EQ(failure_location("", std::optional<std::string_view>(scope)), std::nullopt);
}

TEST(Gain, test_render_failures_unscoped_labels_are_distinct) {
  FailureFixture fixture = failure_fixture();
  const rtk::core::tracking::ParseFailureSummary summary =
      fixture.tracker.get_parse_failure_summary_filtered(std::nullopt).expect("summary");
  const std::string out = render_failures(summary, std::nullopt);
  EXPECT_TRUE(out.find("RTK Parse Failures\n") != std::string::npos)
      << "unscoped title: " << out;
  EXPECT_TRUE(out.find("Scope:") == std::string::npos)
      << "unscoped has no Scope line: " << out;
  for (const std::string& path : {fixture.a, fixture.a_sub, fixture.b_sub}) {
    EXPECT_TRUE(out.find(fmt::format("({})", path)) != std::string::npos)
        << "missing label " << path << ": " << out;
  }
}

TEST(Gain, test_render_failures_scoped_view) {
  FailureFixture fixture = failure_fixture();
  const std::string& a = fixture.a;
  const rtk::core::tracking::ParseFailureSummary summary =
      fixture.tracker.get_parse_failure_summary_filtered(std::optional<std::string_view>(a))
          .expect("summary");
  const std::string out = render_failures(summary, std::optional<std::string_view>(a));
  EXPECT_TRUE(out.find("RTK Parse Failures (Project Scope)") != std::string::npos) << out;
  EXPECT_TRUE(out.find(fmt::format("Scope: {}", a)) != std::string::npos) << out;
  EXPECT_TRUE(out.find("cmd_a_sub") != std::string::npos && out.find("(sub)") != std::string::npos)
      << out;
  EXPECT_TRUE(out.find("cmd_b_sub") == std::string::npos)
      << "sibling must not appear: " << out;
  // `let root_row = out.lines().find(|l| l.contains("cmd_a ") || l.ends_with("cmd_a"))`
  std::optional<std::string> root_row;
  for (std::string_view line : rtk::str::lines(out)) {
    if (rtk::str::contains(line, "cmd_a ") || rtk::str::ends_with(line, "cmd_a")) {
      root_row = std::string(line);
      break;
    }
  }
  ASSERT_TRUE(root_row.has_value()) << "root row present";
  EXPECT_TRUE(root_row->find('(') == std::string::npos)
      << "a row at the scope root has no label: " << *root_row;
}

TEST(Gain, test_render_failures_empty) {
  FailureFixture fixture = failure_fixture();
  const std::string nowhere = std::string(1, rtk::MAIN_SEPARATOR) + "nowhere";
  const rtk::core::tracking::ParseFailureSummary summary =
      fixture.tracker.get_parse_failure_summary_filtered(std::optional<std::string_view>(nowhere))
          .expect("summary");
  EXPECT_EQ(render_failures(summary, std::optional<std::string_view>(nowhere)),
            "No parse failures recorded for this project.\n");
  rtk::core::tracking::Tracker none =
      rtk::core::tracking::Tracker::new_in_memory().expect("in-memory tracker");
  const rtk::core::tracking::ParseFailureSummary summary_none =
      none.get_parse_failure_summary_filtered(std::nullopt).expect("summary");
  const std::string out = render_failures(summary_none, std::nullopt);
  EXPECT_TRUE(rtk::str::starts_with(out, "No parse failures recorded.\n")) << out;
}
