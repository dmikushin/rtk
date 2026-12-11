// Tests for cmds/ruby/rspec_cmd.cpp, translated from the `#[cfg(test)] mod tests`
// of src/cmds/ruby/rspec_cmd.rs. Inputs, assertions and assertion messages are
// the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "cmds/ruby/rspec_cmd.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"

namespace {

using rtk::cmds::ruby::rspec_cmd::detail::filter_rspec_output;
using rtk::cmds::ruby::rspec_cmd::detail::filter_rspec_text;
using rtk::cmds::ruby::rspec_cmd::detail::strip_noise;

std::string_view all_pass_json() {
  return R"({
          "version": "3.12.0",
          "examples": [
            {
              "id": "./spec/models/user_spec.rb[1:1]",
              "description": "is valid with valid attributes",
              "full_description": "User is valid with valid attributes",
              "status": "passed",
              "file_path": "./spec/models/user_spec.rb",
              "line_number": 5,
              "run_time": 0.001234,
              "pending_message": null,
              "exception": null
            },
            {
              "id": "./spec/models/user_spec.rb[1:2]",
              "description": "validates email format",
              "full_description": "User validates email format",
              "status": "passed",
              "file_path": "./spec/models/user_spec.rb",
              "line_number": 12,
              "run_time": 0.0008,
              "pending_message": null,
              "exception": null
            }
          ],
          "summary": {
            "duration": 0.015,
            "example_count": 2,
            "failure_count": 0,
            "pending_count": 0,
            "errors_outside_of_examples_count": 0
          },
          "summary_line": "2 examples, 0 failures"
        })";
}

std::string_view with_failures_json() {
  return R"({
          "version": "3.12.0",
          "examples": [
            {
              "id": "./spec/models/user_spec.rb[1:1]",
              "description": "is valid",
              "full_description": "User is valid",
              "status": "passed",
              "file_path": "./spec/models/user_spec.rb",
              "line_number": 5,
              "run_time": 0.001,
              "pending_message": null,
              "exception": null
            },
            {
              "id": "./spec/models/user_spec.rb[1:2]",
              "description": "saves to database",
              "full_description": "User saves to database",
              "status": "failed",
              "file_path": "./spec/models/user_spec.rb",
              "line_number": 10,
              "run_time": 0.002,
              "pending_message": null,
              "exception": {
                "class": "RSpec::Expectations::ExpectationNotMetError",
                "message": "expected true but got false",
                "backtrace": [
                  "/usr/local/lib/ruby/gems/3.2.0/gems/rspec-expectations-3.12.0/lib/rspec/expectations/fail_with.rb:37:in `fail_with'",
                  "./spec/models/user_spec.rb:11:in `block (2 levels) in <top (required)>'"
                ]
              }
            }
          ],
          "summary": {
            "duration": 0.123,
            "example_count": 2,
            "failure_count": 1,
            "pending_count": 0,
            "errors_outside_of_examples_count": 0
          },
          "summary_line": "2 examples, 1 failure"
        })";
}

std::string_view with_pending_json() {
  return R"({
          "version": "3.12.0",
          "examples": [
            {
              "id": "./spec/models/post_spec.rb[1:1]",
              "description": "creates a post",
              "full_description": "Post creates a post",
              "status": "passed",
              "file_path": "./spec/models/post_spec.rb",
              "line_number": 4,
              "run_time": 0.002,
              "pending_message": null,
              "exception": null
            },
            {
              "id": "./spec/models/post_spec.rb[1:2]",
              "description": "validates title",
              "full_description": "Post validates title",
              "status": "pending",
              "file_path": "./spec/models/post_spec.rb",
              "line_number": 8,
              "run_time": 0.0,
              "pending_message": "Not yet implemented",
              "exception": null
            }
          ],
          "summary": {
            "duration": 0.05,
            "example_count": 2,
            "failure_count": 0,
            "pending_count": 1,
            "errors_outside_of_examples_count": 0
          },
          "summary_line": "2 examples, 0 failures, 1 pending"
        })";
}

std::string_view large_suite_json() {
  return R"({
          "version": "3.12.0",
          "examples": [
            {"id":"1","description":"test1","full_description":"Suite test1","status":"passed","file_path":"./spec/a_spec.rb","line_number":1,"run_time":0.01,"pending_message":null,"exception":null},
            {"id":"2","description":"test2","full_description":"Suite test2","status":"passed","file_path":"./spec/a_spec.rb","line_number":2,"run_time":0.01,"pending_message":null,"exception":null},
            {"id":"3","description":"test3","full_description":"Suite test3","status":"passed","file_path":"./spec/a_spec.rb","line_number":3,"run_time":0.01,"pending_message":null,"exception":null},
            {"id":"4","description":"test4","full_description":"Suite test4","status":"passed","file_path":"./spec/a_spec.rb","line_number":4,"run_time":0.01,"pending_message":null,"exception":null},
            {"id":"5","description":"test5","full_description":"Suite test5","status":"passed","file_path":"./spec/a_spec.rb","line_number":5,"run_time":0.01,"pending_message":null,"exception":null},
            {"id":"6","description":"test6","full_description":"Suite test6","status":"passed","file_path":"./spec/a_spec.rb","line_number":6,"run_time":0.01,"pending_message":null,"exception":null},
            {"id":"7","description":"test7","full_description":"Suite test7","status":"passed","file_path":"./spec/a_spec.rb","line_number":7,"run_time":0.01,"pending_message":null,"exception":null},
            {"id":"8","description":"test8","full_description":"Suite test8","status":"passed","file_path":"./spec/a_spec.rb","line_number":8,"run_time":0.01,"pending_message":null,"exception":null},
            {"id":"9","description":"test9","full_description":"Suite test9","status":"passed","file_path":"./spec/a_spec.rb","line_number":9,"run_time":0.01,"pending_message":null,"exception":null},
            {"id":"10","description":"test10","full_description":"Suite test10","status":"passed","file_path":"./spec/a_spec.rb","line_number":10,"run_time":0.01,"pending_message":null,"exception":null}
          ],
          "summary": {
            "duration": 1.234,
            "example_count": 10,
            "failure_count": 0,
            "pending_count": 0,
            "errors_outside_of_examples_count": 0
          },
          "summary_line": "10 examples, 0 failures"
        })";
}

}  // namespace

TEST(rspec_cmd, test_filter_rspec_all_pass) {
  const std::string result = filter_rspec_output(all_pass_json());
  EXPECT_TRUE(rtk::str::starts_with(result, "✓ RSpec:"));
  EXPECT_TRUE(rtk::str::contains(result, "2 passed"));
  EXPECT_TRUE(rtk::str::contains(result, "0.01s") || rtk::str::contains(result, "0.02s"));
}

TEST(rspec_cmd, test_filter_rspec_with_failures) {
  const std::string result = filter_rspec_output(with_failures_json());
  EXPECT_TRUE(rtk::str::contains(result, "1 passed, 1 failed"));
  EXPECT_TRUE(rtk::str::contains(result, "✗ User saves to database"));
  EXPECT_TRUE(rtk::str::contains(result, "user_spec.rb:10"));
  EXPECT_TRUE(rtk::str::contains(result, "ExpectationNotMetError"));
  EXPECT_TRUE(rtk::str::contains(result, "expected true but got false"));
}

TEST(rspec_cmd, test_filter_rspec_with_pending) {
  const std::string result = filter_rspec_output(with_pending_json());
  EXPECT_TRUE(rtk::str::starts_with(result, "✓ RSpec:"));
  EXPECT_TRUE(rtk::str::contains(result, "1 passed"));
  EXPECT_TRUE(rtk::str::contains(result, "1 pending"));
}

TEST(rspec_cmd, test_filter_rspec_empty_output) {
  const std::string result = filter_rspec_output("");
  EXPECT_EQ(result, "RSpec: No output");
}

TEST(rspec_cmd, test_filter_rspec_no_examples) {
  const std::string_view json = R"({
          "version": "3.12.0",
          "examples": [],
          "summary": {
            "duration": 0.001,
            "example_count": 0,
            "failure_count": 0,
            "pending_count": 0,
            "errors_outside_of_examples_count": 0
          }
        })";
  const std::string result = filter_rspec_output(json);
  EXPECT_EQ(result, "RSpec: No examples found");
}

TEST(rspec_cmd, test_filter_rspec_errors_outside_examples) {
  const std::string_view json = R"({
          "version": "3.12.0",
          "examples": [],
          "summary": {
            "duration": 0.01,
            "example_count": 0,
            "failure_count": 0,
            "pending_count": 0,
            "errors_outside_of_examples_count": 1
          }
        })";
  const std::string result = filter_rspec_output(json);
  // Should NOT say "No examples found" — there was an error outside examples
  EXPECT_TRUE(!rtk::str::contains(result, "No examples found"))
      << "errors outside examples should not be treated as 'no examples': " << result;
}

TEST(rspec_cmd, test_filter_rspec_text_fallback) {
  const std::string_view text = R"(
..F.

Failures:

  1) User is valid
     Failure/Error: expect(user).to be_valid
       expected true got false
     # ./spec/models/user_spec.rb:5

4 examples, 1 failure
)";
  const std::string result = filter_rspec_output(text);
  EXPECT_TRUE(rtk::str::contains(result, "RSpec:"));
  EXPECT_TRUE(rtk::str::contains(result, "4 examples, 1 failure"));
  EXPECT_TRUE(rtk::str::contains(result, "✗")) << "should show failure marker";
}

TEST(rspec_cmd, test_filter_rspec_text_fallback_extracts_failures) {
  const std::string_view text = R"(Randomized with seed 12345
..F...E..

Failures:

  1) User#full_name returns first and last name
     Failure/Error: expect(user.full_name).to eq("John Doe")
       expected: "John Doe"
            got: "John D."
     # /usr/local/lib/ruby/gems/3.2.0/gems/rspec-expectations-3.12.0/lib/rspec/expectations/fail_with.rb:37
     # ./spec/models/user_spec.rb:15

  2) Api::Controller#index fails
     Failure/Error: get :index
       expected 200 got 500
     # ./spec/controllers/api_spec.rb:42

9 examples, 2 failures
)";
  const std::string result = filter_rspec_text(text);
  EXPECT_TRUE(rtk::str::contains(result, "2 failures"));
  EXPECT_TRUE(rtk::str::contains(result, "✗"));
  // Should show spec file path, not gem backtrace
  EXPECT_TRUE(rtk::str::contains(result, "spec/models/user_spec.rb:15"));
}

TEST(rspec_cmd, test_filter_rspec_backtrace_filters_gems) {
  const std::string result = filter_rspec_output(with_failures_json());
  // Should show the spec file backtrace, not the gem one
  EXPECT_TRUE(rtk::str::contains(result, "user_spec.rb:11"));
  EXPECT_TRUE(!rtk::str::contains(result, "gems/rspec-expectations"));
}

TEST(rspec_cmd, test_filter_rspec_exception_class_shortened) {
  const std::string result = filter_rspec_output(with_failures_json());
  // Should show "ExpectationNotMetError" not "RSpec::Expectations::ExpectationNotMetError"
  EXPECT_TRUE(rtk::str::contains(result, "ExpectationNotMetError"));
  EXPECT_TRUE(!rtk::str::contains(result, "RSpec::Expectations::ExpectationNotMetError"));
}

TEST(rspec_cmd, test_filter_rspec_many_failures_caps_at_five) {
  const std::string_view json = R"({
          "version": "3.12.0",
          "examples": [
            {"id":"1","description":"test 1","full_description":"A test 1","status":"failed","file_path":"./spec/a_spec.rb","line_number":5,"run_time":0.001,"pending_message":null,"exception":{"class":"RuntimeError","message":"boom 1","backtrace":["./spec/a_spec.rb:6:in `block'"]}},
            {"id":"2","description":"test 2","full_description":"A test 2","status":"failed","file_path":"./spec/a_spec.rb","line_number":10,"run_time":0.001,"pending_message":null,"exception":{"class":"RuntimeError","message":"boom 2","backtrace":["./spec/a_spec.rb:11:in `block'"]}},
            {"id":"3","description":"test 3","full_description":"A test 3","status":"failed","file_path":"./spec/a_spec.rb","line_number":15,"run_time":0.001,"pending_message":null,"exception":{"class":"RuntimeError","message":"boom 3","backtrace":["./spec/a_spec.rb:16:in `block'"]}},
            {"id":"4","description":"test 4","full_description":"A test 4","status":"failed","file_path":"./spec/a_spec.rb","line_number":20,"run_time":0.001,"pending_message":null,"exception":{"class":"RuntimeError","message":"boom 4","backtrace":["./spec/a_spec.rb:21:in `block'"]}},
            {"id":"5","description":"test 5","full_description":"A test 5","status":"failed","file_path":"./spec/a_spec.rb","line_number":25,"run_time":0.001,"pending_message":null,"exception":{"class":"RuntimeError","message":"boom 5","backtrace":["./spec/a_spec.rb:26:in `block'"]}},
            {"id":"6","description":"test 6","full_description":"A test 6","status":"failed","file_path":"./spec/a_spec.rb","line_number":30,"run_time":0.001,"pending_message":null,"exception":{"class":"RuntimeError","message":"boom 6","backtrace":["./spec/a_spec.rb:31:in `block'"]}}
          ],
          "summary": {
            "duration": 0.05,
            "example_count": 6,
            "failure_count": 6,
            "pending_count": 0,
            "errors_outside_of_examples_count": 0
          },
          "summary_line": "6 examples, 6 failures"
        })";
  const std::string result = filter_rspec_output(json);
  EXPECT_TRUE(rtk::str::contains(result, "1. ✗")) << "should show first failure";
  EXPECT_TRUE(rtk::str::contains(result, "5. ✗")) << "should show fifth failure";
  EXPECT_TRUE(!rtk::str::contains(result, "6. ✗")) << "should not show sixth inline";
  EXPECT_TRUE(rtk::str::contains(result, "+1 more"))
      << "should show overflow count: " << result;
}

TEST(rspec_cmd, test_filter_rspec_text_fallback_no_summary) {
  // If no summary line, returns last 5 lines (does not panic)
  const std::string_view text = "some output\nwithout a summary line";
  const std::string result = filter_rspec_output(text);
  EXPECT_TRUE(!result.empty());
}

TEST(rspec_cmd, test_filter_rspec_invalid_json_falls_back) {
  const std::string_view garbage = "not json at all { broken";
  const std::string result = filter_rspec_output(garbage);
  EXPECT_TRUE(!result.empty()) << "should not panic on invalid JSON";
}

// ── Noise stripping tests ────────────────────────────────────────────────

TEST(rspec_cmd, test_strip_noise_spring) {
  const std::string_view input =
      "Running via Spring preloader in process 12345\n...\n3 examples, 0 failures";
  const std::string result = strip_noise(input);
  EXPECT_TRUE(!rtk::str::contains(result, "Spring"));
  EXPECT_TRUE(rtk::str::contains(result, "3 examples"));
}

TEST(rspec_cmd, test_strip_noise_simplecov) {
  const std::string_view input =
      "...\n\nCoverage report generated for RSpec to /app/coverage.\n142 / 200 LOC (71.0%) "
      "covered.\n\n3 examples, 0 failures";
  const std::string result = strip_noise(input);
  EXPECT_TRUE(!rtk::str::contains(result, "Coverage report"));
  EXPECT_TRUE(!rtk::str::contains(result, "LOC"));
  EXPECT_TRUE(rtk::str::contains(result, "3 examples"));
}

TEST(rspec_cmd, test_strip_noise_deprecation) {
  const std::string_view input =
      "DEPRECATION WARNING: Using `return` in before callbacks is deprecated.\n...\n3 examples, 0 "
      "failures";
  const std::string result = strip_noise(input);
  EXPECT_TRUE(!rtk::str::contains(result, "DEPRECATION"));
  EXPECT_TRUE(rtk::str::contains(result, "3 examples"));
}

TEST(rspec_cmd, test_strip_noise_finished_in) {
  const std::string_view input =
      "...\nFinished in 12.34 seconds (files took 3.21 seconds to load)\n3 examples, 0 failures";
  const std::string result = strip_noise(input);
  EXPECT_TRUE(!rtk::str::contains(result, "Finished in 12.34"));
  EXPECT_TRUE(rtk::str::contains(result, "3 examples"));
}

TEST(rspec_cmd, test_strip_noise_capybara_screenshot) {
  const std::string_view input =
      "...\n     saved screenshot to /tmp/capybara/screenshots/2026_failed.png\n3 examples, 1 "
      "failure";
  const std::string result = strip_noise(input);
  EXPECT_TRUE(rtk::str::contains(result, "[screenshot:"));
  EXPECT_TRUE(rtk::str::contains(result, "failed.png"));
  EXPECT_TRUE(!rtk::str::contains(result, "saved screenshot to"));
}

// ── Token savings tests ──────────────────────────────────────────────────

TEST(rspec_cmd, test_token_savings_all_pass) {
  const std::string_view input = large_suite_json();
  const std::string output = filter_rspec_output(input);

  const size_t input_tokens = rtk::core::utils::count_tokens(input);
  const size_t output_tokens = rtk::core::utils::count_tokens(output);
  const double savings = 100.0 - (static_cast<double>(output_tokens) /
                                      static_cast<double>(input_tokens) *
                                  100.0);

  EXPECT_TRUE(savings >= 60.0) << fmt::format(
      "RSpec all-pass: expected ≥60% savings, got {:.1f}% (in={}, out={})", savings, input_tokens,
      output_tokens);
}

TEST(rspec_cmd, test_token_savings_with_failures) {
  const std::string_view input = with_failures_json();
  const std::string output = filter_rspec_output(input);

  const size_t input_tokens = rtk::core::utils::count_tokens(input);
  const size_t output_tokens = rtk::core::utils::count_tokens(output);
  const double savings = 100.0 - (static_cast<double>(output_tokens) /
                                      static_cast<double>(input_tokens) *
                                  100.0);

  EXPECT_TRUE(savings >= 60.0) << fmt::format(
      "RSpec failures: expected ≥60% savings, got {:.1f}% (in={}, out={})", savings, input_tokens,
      output_tokens);
}

TEST(rspec_cmd, test_token_savings_text_fallback) {
  const std::string_view input = R"(Running via Spring preloader in process 12345
Randomized with seed 54321
..F...E..F..

Failures:

  1) User#full_name returns first and last name
     Failure/Error: expect(user.full_name).to eq("John Doe")
       expected: "John Doe"
            got: "John D."
     # /usr/local/lib/ruby/gems/3.2.0/gems/rspec-expectations-3.12.0/lib/rspec/expectations/fail_with.rb:37
     # ./spec/models/user_spec.rb:15
     # /usr/local/lib/ruby/gems/3.2.0/gems/rspec-core-3.12.0/lib/rspec/core/example.rb:258

  2) Api::Controller#index returns success
     Failure/Error: get :index
       expected 200 got 500
     # /usr/local/lib/ruby/gems/3.2.0/gems/rspec-expectations-3.12.0/lib/rspec/expectations/fail_with.rb:37
     # ./spec/controllers/api_spec.rb:42
     # /usr/local/lib/ruby/gems/3.2.0/gems/rspec-core-3.12.0/lib/rspec/core/example.rb:258

Failed examples:

rspec ./spec/models/user_spec.rb:15 # User#full_name returns first and last name
rspec ./spec/controllers/api_spec.rb:42 # Api::Controller#index returns success

12 examples, 2 failures

Coverage report generated for RSpec to /app/coverage.
142 / 200 LOC (71.0%) covered.
)";
  const std::string output = filter_rspec_text(input);

  const size_t input_tokens = rtk::core::utils::count_tokens(input);
  const size_t output_tokens = rtk::core::utils::count_tokens(output);
  const double savings = 100.0 - (static_cast<double>(output_tokens) /
                                      static_cast<double>(input_tokens) *
                                  100.0);

  EXPECT_TRUE(savings >= 30.0) << fmt::format(
      "RSpec text fallback: expected ≥30% savings, got {:.1f}% (in={}, out={})", savings,
      input_tokens, output_tokens);
}

// ── ANSI handling tests ────────────────────────────────────────────────

TEST(rspec_cmd, test_filter_rspec_ansi_wrapped_json) {
  // ANSI codes around JSON should fall back to text, not panic
  const std::string_view input = "\x1b[32m{\"version\":\"3.12.0\"\x1b[0m broken json";
  const std::string result = filter_rspec_output(input);
  EXPECT_TRUE(!result.empty()) << "should not panic on ANSI-wrapped JSON";
}

// ── Text fallback >5 failures truncation (Issue 9) ─────────────────────

TEST(rspec_cmd, test_filter_rspec_text_many_failures_caps_at_five) {
  const std::string_view text = R"(Randomized with seed 12345
.......FFFFFFF

Failures:

  1) User#full_name fails
     Failure/Error: expect(true).to eq(false)
     # ./spec/models/user_spec.rb:5

  2) Post#title fails
     Failure/Error: expect(true).to eq(false)
     # ./spec/models/post_spec.rb:10

  3) Comment#body fails
     Failure/Error: expect(true).to eq(false)
     # ./spec/models/comment_spec.rb:15

  4) Session#token fails
     Failure/Error: expect(true).to eq(false)
     # ./spec/models/session_spec.rb:20

  5) Profile#avatar fails
     Failure/Error: expect(true).to eq(false)
     # ./spec/models/profile_spec.rb:25

  6) Team#members fails
     Failure/Error: expect(true).to eq(false)
     # ./spec/models/team_spec.rb:30

  7) Role#permissions fails
     Failure/Error: expect(true).to eq(false)
     # ./spec/models/role_spec.rb:35

14 examples, 7 failures
)";
  const std::string result = filter_rspec_text(text);
  EXPECT_TRUE(rtk::str::contains(result, "1. ✗")) << "should show first failure";
  EXPECT_TRUE(rtk::str::contains(result, "5. ✗")) << "should show fifth failure";
  EXPECT_TRUE(!rtk::str::contains(result, "6. ✗")) << "should not show sixth inline";
  EXPECT_TRUE(rtk::str::contains(result, "+2 more"))
      << "should show overflow count: " << result;
}

// ── Header -> FailedExamples transition (Issue 13) ──────────────────────

TEST(rspec_cmd, test_filter_rspec_text_header_to_failed_examples) {
  // Input that has "Failed examples:" directly (no "Failures:" block),
  // followed by a summary line
  const std::string_view text = R"(..F..

Failed examples:

rspec ./spec/models/user_spec.rb:5 # User is valid

5 examples, 1 failure
)";
  const std::string result = filter_rspec_text(text);
  EXPECT_TRUE(rtk::str::contains(result, "5 examples, 1 failure"))
      << "should contain summary: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "RSpec:")) << "should have RSpec prefix: " << result;
}

// ── Format flag detection tests (from PR #534) ───────────────────────
//
// The Rust tests re-derive the `has_format` predicate over an argument list,
// since it is a closure inside `run`. The same predicate is reproduced here.

namespace {

bool has_format_flag(const std::vector<std::string>& args) {
  for (const auto& a : args) {
    if (a == "--format" || a == "-f" || rtk::str::starts_with(a, "--format=") ||
        (rtk::str::starts_with(a, "-f") && a.size() > 2 && !rtk::str::starts_with(a, "--"))) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST(rspec_cmd, test_has_format_flag_none) {
  const std::vector<std::string> args = {};
  EXPECT_TRUE(!has_format_flag(args));
}

TEST(rspec_cmd, test_has_format_flag_long) {
  const std::vector<std::string> args = {"--format", "documentation"};
  bool any = false;
  for (const auto& a : args) {
    if (a == "--format") any = true;
  }
  EXPECT_TRUE(any);
}

TEST(rspec_cmd, test_has_format_flag_short_combined) {
  // -fjson, -fj, -fdocumentation
  for (const char* flag : {"-fjson", "-fj", "-fdocumentation"}) {
    const std::vector<std::string> args = {flag};
    EXPECT_TRUE(has_format_flag(args)) << "should detect " << flag;
  }
}

TEST(rspec_cmd, test_has_format_flag_equals) {
  const std::vector<std::string> args = {"--format=json"};
  EXPECT_TRUE(has_format_flag(args));
}
