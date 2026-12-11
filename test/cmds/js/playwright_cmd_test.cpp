// Tests for cmds/js/playwright_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/js/playwright_cmd.rs. Inputs, assertions and assertion messages are
// the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <optional>
#include <string>

#include "cmds/js/playwright_cmd.hpp"
#include "compat/str.hpp"
#include "core/config.hpp"
#include "core/runner.hpp"
#include "parser/mod.hpp"

namespace {

using rtk::cmds::js::playwright_cmd::PlaywrightParser;

TEST(playwright_cmd, test_playwright_parser_json) {
  // Real Playwright JSON structure: suites → specs, with float duration
  const std::string json = R"({
            "config": {},
            "stats": {
                "startTime": "2026-01-01T00:00:00.000Z",
                "expected": 1,
                "unexpected": 0,
                "skipped": 0,
                "flaky": 0,
                "duration": 7300.5
            },
            "suites": [
                {
                    "title": "auth",
                    "specs": [],
                    "suites": [
                        {
                            "title": "login.spec.ts",
                            "specs": [
                                {
                                    "title": "should login",
                                    "ok": true,
                                    "tests": [
                                        {
                                            "status": "expected",
                                            "results": [{"status": "passed", "errors": [], "duration": 2300}]
                                        }
                                    ]
                                }
                            ],
                            "suites": []
                        }
                    ]
                }
            ],
            "errors": []
        })";

  auto result = PlaywrightParser::parse(json);
  EXPECT_EQ(result.tier(), 1);
  EXPECT_TRUE(result.is_ok());

  const auto data = result.unwrap();
  EXPECT_EQ(data.passed, 1u);
  EXPECT_EQ(data.failed, 0u);
  EXPECT_EQ(data.duration_ms, std::optional<uint64_t>(7300));
}

TEST(playwright_cmd, test_playwright_parser_json_float_duration) {
  // Real Playwright output uses float duration (e.g. 3519.7039999999997)
  const std::string json = R"({
            "stats": {
                "startTime": "2026-02-18T10:17:53.187Z",
                "expected": 4,
                "unexpected": 0,
                "skipped": 0,
                "flaky": 0,
                "duration": 3519.7039999999997
            },
            "suites": [],
            "errors": []
        })";

  auto result = PlaywrightParser::parse(json);
  EXPECT_EQ(result.tier(), 1);
  EXPECT_TRUE(result.is_ok());

  const auto data = result.unwrap();
  EXPECT_EQ(data.passed, 4u);
  EXPECT_EQ(data.duration_ms, std::optional<uint64_t>(3519));
}

TEST(playwright_cmd, test_playwright_parser_json_with_failure) {
  const std::string json = R"({
            "stats": {
                "expected": 0,
                "unexpected": 1,
                "skipped": 0,
                "duration": 1500.0
            },
            "suites": [
                {
                    "title": "my.spec.ts",
                    "specs": [
                        {
                            "title": "should work",
                            "ok": false,
                            "tests": [
                                {
                                    "status": "unexpected",
                                    "results": [
                                        {
                                            "status": "failed",
                                            "errors": [{"message": "Expected true to be false"}],
                                            "duration": 500
                                        }
                                    ]
                                }
                            ]
                        }
                    ],
                    "suites": []
                }
            ],
            "errors": []
        })";

  auto result = PlaywrightParser::parse(json);
  EXPECT_EQ(result.tier(), 1);
  EXPECT_TRUE(result.is_ok());

  const auto data = result.unwrap();
  EXPECT_EQ(data.failed, 1u);
  EXPECT_EQ(data.failures.size(), 1u);
  EXPECT_EQ(data.failures[0].test_name, "should work");
  EXPECT_EQ(data.failures[0].error_message, "Expected true to be false");
}

TEST(playwright_cmd, test_playwright_parser_regex_fallback) {
  const std::string text = "3 passed (7.3s)";
  auto result = PlaywrightParser::parse(text);
  EXPECT_EQ(result.tier(), 2);  // Degraded
  EXPECT_TRUE(result.is_ok());

  const auto data = result.unwrap();
  EXPECT_EQ(data.passed, 3u);
  EXPECT_EQ(data.failed, 0u);
}

TEST(playwright_cmd, test_playwright_parser_passthrough) {
  const std::string invalid = "random output";
  auto result = PlaywrightParser::parse(invalid);
  EXPECT_EQ(result.tier(), 3);  // Passthrough
  EXPECT_FALSE(result.is_ok());
}

// --- Tier 3 (Passthrough) content-loss regression tests ---
//
// `run()` shells out to a real `playwright` binary and writes to a real
// SQLite tracking DB, so it isn't practically unit-testable here. Instead
// these tests exercise `truncate_passthrough` directly against the
// function that mirrors exactly what the `ParseResult::Passthrough` arm
// in `run()` does — plus the (already-pure) `emit_guarded` call that
// follows it, so the content-loss fix is verified end-to-end without
// needing a process or a database.

TEST(playwright_cmd, test_passthrough_shown_includes_stdout_when_stderr_empty) {
  const std::string stdout_ = "some captured stdout output that failed all parse tiers";
  const std::string stderr_ = "";
  const std::string raw = fmt::format("{}\n{}", stdout_, stderr_);

  const std::string filtered = rtk::parser::truncate_passthrough(raw);
  const std::string shown = rtk::core::runner::emit_guarded(filtered, std::nullopt, raw);

  EXPECT_TRUE(rtk::str::contains(shown, stdout_));
}

TEST(playwright_cmd, test_passthrough_shown_includes_stderr_when_stdout_empty) {
  // Regression: the old code truncated `result.stdout` alone inside
  // PlaywrightParser::parse, so an empty stdout with a real failure
  // reported only on stderr produced NO visible output at all.
  const std::string stdout_ = "";
  const std::string stderr_ = "Error: browser launch failed with exit code 1";
  const std::string raw = fmt::format("{}\n{}", stdout_, stderr_);

  const std::string filtered = rtk::parser::truncate_passthrough(raw);
  const std::string shown = rtk::core::runner::emit_guarded(filtered, std::nullopt, raw);

  EXPECT_TRUE(rtk::str::contains(shown, stderr_));
}

TEST(playwright_cmd, test_passthrough_shown_empty_when_both_streams_empty) {
  const std::string stdout_ = "";
  const std::string stderr_ = "";
  const std::string raw = fmt::format("{}\n{}", stdout_, stderr_);

  const std::string filtered = rtk::parser::truncate_passthrough(raw);
  const std::string shown = rtk::core::runner::emit_guarded(filtered, std::nullopt, raw);

  // Nothing to show — don't force fake non-empty content.
  EXPECT_TRUE(rtk::str::trim(shown).empty());
}

TEST(playwright_cmd, test_passthrough_shown_truncated_but_keeps_tee_hint) {
  const size_t max_chars = rtk::core::config::limits().passthrough_max_chars;
  const std::string stdout_ = rtk::str::repeat("x", max_chars + 500);
  const std::string stderr_;
  const std::string raw = fmt::format("{}\n{}", stdout_, stderr_);

  const std::string filtered = rtk::parser::truncate_passthrough(raw);
  const std::optional<std::string> hint = std::string("[RTK:TEE] full output saved to /tmp/playwright-abc.log");
  const std::string shown = rtk::core::runner::emit_guarded(filtered, *hint, raw);

  EXPECT_TRUE(shown.size() < raw.size()) << "expected truncation to shrink output";
  EXPECT_TRUE(rtk::str::contains(shown, "[RTK:TEE]")) << "tee hint must survive the guard";
}

}  // namespace
