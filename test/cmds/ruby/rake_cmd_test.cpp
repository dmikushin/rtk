// Tests for cmds/ruby/rake_cmd.cpp, translated from the `#[cfg(test)] mod tests`
// of src/cmds/ruby/rake_cmd.rs. Inputs, assertions and assertion messages are
// the Rust ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "cmds/ruby/rake_cmd.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"

namespace {

using rtk::cmds::ruby::rake_cmd::detail::filter_minitest_output;
using rtk::cmds::ruby::rake_cmd::detail::looks_like_test_path;
using rtk::cmds::ruby::rake_cmd::detail::parse_minitest_summary;
using rtk::cmds::ruby::rake_cmd::detail::select_runner;

}  // namespace

TEST(rake_cmd, test_filter_minitest_all_pass) {
  const std::string_view output = R"(Run options: --seed 12345

# Running:

........

Finished in 0.123456s, 64.8 runs/s, 72.9 assertions/s.

8 runs, 9 assertions, 0 failures, 0 errors, 0 skips)";

  const std::string result = filter_minitest_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "ok rake test"));
  EXPECT_TRUE(rtk::str::contains(result, "8 runs"));
  EXPECT_TRUE(rtk::str::contains(result, "0 failures"));
}

TEST(rake_cmd, test_filter_minitest_with_failures) {
  const std::string_view output = R"(Run options: --seed 54321

# Running:

..F....

Finished in 0.234567s, 29.8 runs/s

  1) Failure:
TestSomething#test_that_fails [/path/to/test.rb:15]:
Expected: true
  Actual: false

7 runs, 7 assertions, 1 failures, 0 errors, 0 skips)";

  const std::string result = filter_minitest_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "1 failures"));
  EXPECT_TRUE(rtk::str::contains(result, "test_that_fails"));
  EXPECT_TRUE(rtk::str::contains(result, "Expected: true"));
}

TEST(rake_cmd, test_filter_minitest_with_errors) {
  const std::string_view output = R"(Run options: --seed 99999

# Running:

.E....

Finished in 0.345678s, 17.4 runs/s

  1) Error:
TestOther#test_boom [/path/to/test.rb:42]:
RuntimeError: something went wrong
    /path/to/test.rb:42:in `test_boom'

6 runs, 5 assertions, 0 failures, 1 errors, 0 skips)";

  const std::string result = filter_minitest_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "1 errors"));
  EXPECT_TRUE(rtk::str::contains(result, "test_boom"));
  EXPECT_TRUE(rtk::str::contains(result, "RuntimeError"));
}

TEST(rake_cmd, test_filter_minitest_empty) {
  const std::string result = filter_minitest_output("");
  EXPECT_TRUE(rtk::str::contains(result, "no tests ran"));
}

TEST(rake_cmd, test_filter_minitest_skip) {
  const std::string_view output = R"(Run options: --seed 11111

# Running:

..S..

Finished in 0.100000s, 50.0 runs/s

5 runs, 4 assertions, 0 failures, 0 errors, 1 skips)";

  const std::string result = filter_minitest_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "ok rake test"));
  EXPECT_TRUE(rtk::str::contains(result, "1 skips"));
}

TEST(rake_cmd, test_token_savings) {
  std::string dots;
  for (int i = 0; i < 20; ++i) {
    dots += "......................................................................\n";
  }
  const std::string output = fmt::format(
      "Run options: --seed 12345\n\n\
             # Running:\n\n\
             {}\n\
             Finished in 2.345678s, 213.4 runs/s, 428.7 assertions/s.\n\n\
             500 runs, 1003 assertions, 0 failures, 0 errors, 0 skips",
      dots);

  const size_t input_tokens = rtk::core::utils::count_tokens(output);
  const std::string result = filter_minitest_output(output);
  const size_t output_tokens = rtk::core::utils::count_tokens(result);

  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_TRUE(savings >= 80.0) << fmt::format(
      "Expected >= 80% savings, got {:.1f}% (input: {}, output: {})", savings, input_tokens,
      output_tokens);
}

TEST(rake_cmd, test_parse_minitest_summary) {
  EXPECT_EQ(parse_minitest_summary("8 runs, 9 assertions, 0 failures, 0 errors, 0 skips"),
            std::make_tuple(8u, 9u, 0u, 0u, 0u));
  EXPECT_EQ(parse_minitest_summary("5 runs, 4 assertions, 1 failures, 1 errors, 2 skips"),
            std::make_tuple(5u, 4u, 1u, 1u, 2u));
  // minitest-reporters uses "tests" instead of "runs"
  EXPECT_EQ(parse_minitest_summary("57 tests, 378 assertions, 0 failures, 0 errors, 0 skips"),
            std::make_tuple(57u, 378u, 0u, 0u, 0u));
}

TEST(rake_cmd, test_filter_minitest_multiple_failures) {
  const std::string_view output = R"(Run options: --seed 77777

# Running:

.FF.E.

Finished in 0.500000s, 12.0 runs/s

  1) Failure:
TestFoo#test_alpha [/test.rb:10]:
Expected: 1
  Actual: 2

  2) Failure:
TestFoo#test_beta [/test.rb:20]:
Expected: "hello"
  Actual: "world"

  3) Error:
TestBar#test_gamma [/test.rb:30]:
NoMethodError: undefined method `blah'

6 runs, 5 assertions, 2 failures, 1 errors, 0 skips)";

  const std::string result = filter_minitest_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "2 failures"));
  EXPECT_TRUE(rtk::str::contains(result, "1 errors"));
  EXPECT_TRUE(rtk::str::contains(result, "test_alpha"));
  EXPECT_TRUE(rtk::str::contains(result, "test_beta"));
  EXPECT_TRUE(rtk::str::contains(result, "test_gamma"));
}

TEST(rake_cmd, test_filter_minitest_reporters_format) {
  const std::string_view output =
      "Started with run options --seed 37764\n\n\
            Progress: |========================================|\n\n\
            Finished in 5.79938s\n\
            57 tests, 378 assertions, 0 failures, 0 errors, 0 skips";

  const std::string result = filter_minitest_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "ok rake test"));
  EXPECT_TRUE(rtk::str::contains(result, "57 runs"));
  EXPECT_TRUE(rtk::str::contains(result, "0 failures"));
}

TEST(rake_cmd, test_filter_minitest_with_ansi) {
  const std::string_view output =
      "\x1b[32mRun options: --seed 12345\x1b[0m\n\n\
            # Running:\n\n\
            \x1b[32m....\x1b[0m\n\n\
            Finished in 0.1s, 40.0 runs/s\n\n\
            4 runs, 4 assertions, 0 failures, 0 errors, 0 skips";

  const std::string result = filter_minitest_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "ok rake test"));
  EXPECT_TRUE(rtk::str::contains(result, "4 runs"));
}

// ── select_runner tests ─────────────────────────────

namespace {

std::vector<std::string> args(std::string_view s) {
  std::vector<std::string> out;
  for (std::string_view w : rtk::str::split_whitespace(s)) out.emplace_back(w);
  return out;
}

}  // namespace

TEST(rake_cmd, test_select_runner_single_file_uses_rake) {
  const std::pair<std::string_view, std::vector<std::string>> r =
      select_runner(args("test TEST=test/models/post_test.rb"));
  EXPECT_EQ(r.first, "rake");
}

TEST(rake_cmd, test_select_runner_no_files_uses_rake) {
  const std::pair<std::string_view, std::vector<std::string>> r = select_runner(args("test"));
  EXPECT_EQ(r.first, "rake");
}

TEST(rake_cmd, test_select_runner_multiple_files_uses_rails) {
  const std::pair<std::string_view, std::vector<std::string>> r =
      select_runner(args("test test/models/post_test.rb test/models/user_test.rb"));
  EXPECT_EQ(r.first, "rails");
  EXPECT_EQ(r.second, args("test test/models/post_test.rb test/models/user_test.rb"));
}

TEST(rake_cmd, test_select_runner_line_number_uses_rails) {
  const std::pair<std::string_view, std::vector<std::string>> r =
      select_runner(args("test test/models/post_test.rb:15"));
  EXPECT_EQ(r.first, "rails");
}

TEST(rake_cmd, test_select_runner_multiple_with_line_numbers) {
  const std::pair<std::string_view, std::vector<std::string>> r = select_runner(
      args("test test/models/post_test.rb:15 test/models/user_test.rb:30"));
  EXPECT_EQ(r.first, "rails");
}

TEST(rake_cmd, test_select_runner_non_test_subcommand_uses_rake) {
  const std::pair<std::string_view, std::vector<std::string>> r = select_runner(args("db:migrate"));
  EXPECT_EQ(r.first, "rake");
}

TEST(rake_cmd, test_select_runner_single_positional_file_uses_rails) {
  const std::pair<std::string_view, std::vector<std::string>> r =
      select_runner(args("test test/models/post_test.rb"));
  EXPECT_EQ(r.first, "rails");
}

TEST(rake_cmd, test_select_runner_flags_not_counted_as_files) {
  const std::pair<std::string_view, std::vector<std::string>> r =
      select_runner(args("test --verbose --seed 12345"));
  EXPECT_EQ(r.first, "rake");
}

TEST(rake_cmd, test_looks_like_test_path) {
  EXPECT_TRUE(looks_like_test_path("test/models/post_test.rb"));
  EXPECT_TRUE(looks_like_test_path("test/models/post_test.rb:15"));
  EXPECT_TRUE(looks_like_test_path("spec/models/post_spec.rb"));
  EXPECT_TRUE(looks_like_test_path("my_file.rb"));
  EXPECT_TRUE(!looks_like_test_path("--verbose"));
  EXPECT_TRUE(!looks_like_test_path("12345"));
}
