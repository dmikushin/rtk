// Tests for cpp/src/cmds/python/uv_cmd.cpp, translated from the `#[cfg(test)] mod tests`
// block of src/cmds/python/uv_cmd.rs.
#include "cmds/python/uv_cmd.hpp"

#include "compat/str.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"
#include "support/fixture.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using rtk::cmds::python::uv_cmd::detail::MAX_TRACEBACK_FRAMES;
using rtk::cmds::python::uv_cmd::detail::TEE_SLUG_STDERR;
using rtk::cmds::python::uv_cmd::detail::TEE_SLUG_STDOUT;
using rtk::cmds::python::uv_cmd::detail::filter_uv_run_output;
using rtk::cmds::python::uv_cmd::detail::program_output;
using rtk::cmds::python::uv_cmd::detail::runs_unfiltered;

constexpr size_t CAP_INVENTORY = rtk::core::truncate::CAP_INVENTORY;

std::vector<std::string> owned(const std::vector<std::string_view>& a) {
  std::vector<std::string> out;
  out.reserve(a.size());
  for (std::string_view s : a) out.emplace_back(s);
  return out;
}

TEST(uv_cmd, uv_routes_a_usage_request_to_the_unfiltered_path) {
  EXPECT_TRUE(runs_unfiltered(owned({"run", "--help"})));
  EXPECT_TRUE(runs_unfiltered(owned({"run", "-h"})));
  EXPECT_TRUE(runs_unfiltered(owned({"run", "--", "pytest", "--help"})));
  EXPECT_TRUE(runs_unfiltered(owned({"pip", "list"})));
  EXPECT_FALSE(runs_unfiltered(owned({"run", "pytest"})));
  EXPECT_FALSE(runs_unfiltered(owned({"run", "pytest", "-q"})));
}

TEST(uv_cmd, test_filter_uv_run_keeps_program_output_on_success) {
  const std::string stdout_ = "hello from script\n";

  EXPECT_EQ(filter_uv_run_output(stdout_, stdout_, "", 0), "hello from script");
}

TEST(uv_cmd, test_filter_uv_run_keeps_data_producing_stdout) {
  const std::string stdout_ = "{\n  \"users\": 42,\n  \"active\": 37\n}\n";
  const std::string raw = stdout_;

  const std::string result = filter_uv_run_output(raw, stdout_, "", 0);

  EXPECT_TRUE(result.find("\"users\": 42") != std::string::npos);
  EXPECT_TRUE(result.find("\"active\": 37") != std::string::npos);
}

TEST(uv_cmd, test_filter_uv_run_keeps_non_error_stderr_on_success) {
  // uv's own chatter is suppressed upstream by `-q`, so whatever reaches
  // the filter on stderr belongs to the program and must survive.
  const std::string stderr_ = "INFO:root:connected to db\nINFO:root:migrated 3 tables\n";
  const std::string stdout_ = "done\n";
  const std::string raw = fmt::format("{}{}", stderr_, stdout_);

  const std::string result = filter_uv_run_output(raw, stdout_, stderr_, 0);

  EXPECT_TRUE(result.find("done") != std::string::npos);
  EXPECT_TRUE(result.find("INFO:root:connected to db") != std::string::npos);
  EXPECT_TRUE(result.find("INFO:root:migrated 3 tables") != std::string::npos);
}

TEST(uv_cmd, test_stdout_and_stderr_tee_slugs_are_distinct) {
  // Tee filenames are `{epoch_secs}_{slug}.log`. Both streams can need a
  // tee within the same second, so a shared slug would make the stderr
  // write clobber the stdout one and leave the stdout hint resolving to
  // stderr's bytes - the omitted stdout lines become unrecoverable.
  EXPECT_NE(TEE_SLUG_STDOUT, TEE_SLUG_STDERR);
}

TEST(uv_cmd, test_program_output_truncates_over_line_cap_keeping_both_ends) {
  std::string stdout_;
  for (int i = 0; i < 120; i++) stdout_ += fmt::format("line{}\n", i);

  const std::string result = program_output(stdout_, TEE_SLUG_STDOUT);

  EXPECT_TRUE(result.find("line0") != std::string::npos) << "head must survive";
  EXPECT_TRUE(result.find("line119") != std::string::npos) << "tail must survive";
  EXPECT_TRUE(result.find("lines omitted") != std::string::npos);
  EXPECT_LT(rtk::str::lines(result).size(), 120u);
}

TEST(uv_cmd, test_program_output_head_cut_switches_away_from_the_tail_hint) {
  // 60 lines with a long line 4: the tail hint would start past it.
  std::string stdout_;
  for (int i = 0; i < 60; i++) {
    if (i == 3) {
      stdout_ += fmt::format("{}\n", std::string(900, 'x'));
    } else {
      stdout_ += fmt::format("line{}\n", i);
    }
  }

  const std::string result = program_output(stdout_, TEE_SLUG_STDOUT);

  EXPECT_TRUE(result.find("lines omitted") != std::string::npos);
  EXPECT_FALSE(result.find("see remaining") != std::string::npos)
      << "a head-region cut must not be reported with a tail offset that skips it, got: "
      << result;
}

TEST(uv_cmd, test_program_output_caps_a_single_huge_line) {
  const std::string stdout_ = fmt::format("{}\n", std::string(50'000, 'x'));

  const std::string result = program_output(stdout_, TEE_SLUG_STDOUT);

  EXPECT_LT(result.size(), 2000u) << "one huge line must be capped, got " << result.size()
                                  << " bytes";
  EXPECT_TRUE(result.find("...") != std::string::npos);
}

TEST(uv_cmd, test_program_output_exact_cap_is_untouched) {
  std::string stdout_;
  for (size_t i = 0; i < CAP_INVENTORY; i++) stdout_ += fmt::format("line{}\n", i);

  const std::string result = program_output(stdout_, TEE_SLUG_STDOUT);

  EXPECT_FALSE(result.find("lines omitted") != std::string::npos);
  EXPECT_EQ(rtk::str::lines(result).size(), CAP_INVENTORY);
}

TEST(uv_cmd, test_program_output_handles_multibyte_without_panic) {
  std::string stdout_;
  for (int i = 0; i < 80; i++) stdout_ += fmt::format("日本語 🎉 line{}\n", i);

  const std::string result = program_output(stdout_, TEE_SLUG_STDOUT);

  EXPECT_TRUE(result.find("日本語") != std::string::npos);
  EXPECT_TRUE(result.find("lines omitted") != std::string::npos);
}

TEST(uv_cmd, test_filter_uv_run_silent_success_is_ok) {
  EXPECT_EQ(filter_uv_run_output("", "", "", 0), "ok");
}

TEST(uv_cmd, test_filter_uv_run_success_keeps_stderr_warnings_with_payload) {
  const std::string stdout_ = "result: 7\n";
  const std::string stderr_ = "WARNING: deprecated api\n";
  const std::string raw = fmt::format("{}{}", stderr_, stdout_);

  const std::string result = filter_uv_run_output(raw, stdout_, stderr_, 0);

  EXPECT_TRUE(result.find("result: 7") != std::string::npos);
  EXPECT_TRUE(result.find("WARNING: deprecated api") != std::string::npos);
}

TEST(uv_cmd, test_filter_uv_run_truncates_python_tracebacks) {
  const std::string output = R"(
Traceback (most recent call last):
  File "/tmp/project/main.py", line 10, in <module>
    run()
  File "/tmp/project/app.py", line 22, in run
    inner()
  File "/tmp/project/lib.py", line 33, in inner
    boom()
  File "/tmp/project/helpers.py", line 44, in boom
    raise RuntimeError("kaboom")
RuntimeError: kaboom
)";

  const std::string result = filter_uv_run_output(output, "", "", 1);
  EXPECT_TRUE(result.find("Traceback (most recent call last):") != std::string::npos);
  EXPECT_TRUE(result.find(R"(File "/tmp/project/main.py", line 10, in <module>)") !=
              std::string::npos);
  EXPECT_TRUE(result.find("RuntimeError: kaboom") != std::string::npos);
  EXPECT_FALSE(result.find("run()") != std::string::npos);
}

TEST(uv_cmd, test_filter_uv_run_truncates_many_python_frames) {
  std::string output = "Traceback (most recent call last):\n";
  for (size_t i = 0; i < MAX_TRACEBACK_FRAMES + 2; i++) {
    output += fmt::format("  File \"/tmp/project/module_{}.py\", line {}, in call_{}\n", i, i, i);
    output += "    call_next()\n";
  }
  output += "RuntimeError: kaboom\n";

  const std::string result = filter_uv_run_output(output, "", "", 1);
  EXPECT_TRUE(result.find("Traceback (most recent call last):") != std::string::npos);
  EXPECT_TRUE(result.find("... +2 more frames") != std::string::npos);
}

TEST(uv_cmd, test_filter_uv_run_keeps_failure_summary_lines) {
  const std::string output = R"(
Resolved 8 packages in 30ms
============================= test session starts =============================
FAILED tests/test_api.py::test_healthcheck - AssertionError: expected 200
1 failed, 12 passed in 0.31s
)";

  const std::string result = filter_uv_run_output(output, "", "", 1);
  EXPECT_TRUE(result.find("FAILED tests/test_api.py::test_healthcheck") != std::string::npos);
  EXPECT_TRUE(result.find("1 failed, 12 passed in 0.31s") != std::string::npos);
  EXPECT_FALSE(result.find("Resolved 8 packages") != std::string::npos);
}

TEST(uv_cmd, test_filter_uv_run_failure_returns_message_without_added_marker) {
  // The exit code is propagated, so the filter must not restate it.
  const std::string output = "sync aborted by signal";
  const std::string result = filter_uv_run_output(output, "", "", 2);

  EXPECT_EQ(result, "sync aborted by signal");
}

TEST(uv_cmd, test_filter_uv_run_silent_failure_emits_nothing) {
  EXPECT_EQ(filter_uv_run_output("", "", "", 2), "");
}

TEST(uv_cmd, test_filter_uv_run_pytest_fixture_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/uv_run_pytest_failure.txt");
  const std::string output = filter_uv_run_output(input, "", "", 1);
  const size_t input_tokens = rtk::core::utils::count_tokens(input);
  const size_t output_tokens = rtk::core::utils::count_tokens(output);
  const double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);

  EXPECT_TRUE(savings >= 70.0) << fmt::format(
      "uv run pytest: expected >=70% savings, got {:.1f}% ({} -> {} tokens)", savings,
      input_tokens, output_tokens);
  EXPECT_TRUE(output.find("FAILED tests/test_users.py::test_normalize_user_rejects_empty") !=
              std::string::npos);
  EXPECT_TRUE(output.find("1 failed, 1 passed") != std::string::npos);
  EXPECT_FALSE(output.find("Downloading cpython") != std::string::npos);
}

}  // namespace
