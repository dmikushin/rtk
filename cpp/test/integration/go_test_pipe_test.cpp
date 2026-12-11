// Port of tests/go_test_pipe_test.rs: `pipe` cannot recover an upstream exit
// status, but it must retain the report.
//
// One TEST(go_test_pipe, <rust_test_name>) per `#[test]`, in the Rust file's
// order. The Rust file carries no `cfg` attribute, so nothing is dropped. Every
// case spawns the built `rtk`, so a restricted build skips
// (rtk::test::rtk_binary_is_built() is false there). The `include_str!` fixtures
// become `rtk::test::fixture("tests/fixtures/go_test_pipe/..")`.

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "support/fixture.hpp"
#include "support/integration.hpp"

namespace {

constexpr const char* kNoBinary = "rtk binary not built";

std::string pipe_mode(std::string_view input, bool auto_detect);

/// `pipe(input)`.
std::string pipe(std::string_view input) { return pipe_mode(input, false); }

/// `pipe_mode(input, auto)`: `["pipe", "-f", "go-test"]`, or `["pipe"]` when
/// `auto`.
std::string pipe_mode(std::string_view input, bool auto_detect) {
  rtk::Command cmd = rtk::test::rtk_command();
  if (auto_detect) {
    cmd.args({"pipe"});
  } else {
    cmd.args({"pipe", "-f", "go-test"});
  }
  cmd.stdin(rtk::Stdio::piped()).stdout(rtk::Stdio::piped()).stderr(rtk::Stdio::piped());
  rtk::Child child = cmd.spawn().expect("spawn rtk pipe");
  rtk::expect(child.take_stdin(), "piped stdin").write_all(input).expect("write input");
  const rtk::Output out = std::move(child).wait_with_output().expect("read output");
  EXPECT_EQ(out.status.code(), std::optional<int>(0));
  EXPECT_TRUE(out.stderr_.empty()) << "unexpected stderr: " << rtk::str::debug(out.stderr_);
  return out.stdout_;
}

/// `input.replace(events, "")`.
std::string replace_all(std::string_view s, std::string_view from) {
  return rtk::str::replace(s, from, "");
}

/// `s.split_inclusive('\n').filter(..).collect::<String>()`.
std::string join_lines_if(std::string_view input,
                          const std::function<bool(std::string_view)>& keep) {
  std::string out;
  for (std::string_view line : rtk::str::split_inclusive(input, '\n')) {
    if (keep(line)) out += line;
  }
  return out;
}

/// `s.lines().next()`: the first line, or None for no lines.
std::optional<std::string_view> first_line(std::string_view s) {
  const std::vector<std::string_view> lines = rtk::str::lines(s);
  if (lines.empty()) return std::nullopt;
  return lines.front();
}

/// `Some("x")` in an `assert_eq!` against `Option<&str>`.
std::optional<std::string_view> some(std::string_view s) { return std::optional<std::string_view>(s); }

const std::string CORE = rtk::test::fixture("tests/fixtures/go_test_pipe/core.jsonl");
constexpr std::string_view CORE_SUMMARY = "Go test: 3 passed in 2 packages";

}  // namespace

TEST(go_test_pipe, plain_failure_after_many_successes_is_preserved_in_full) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  std::string input;
  for (int i = 0; i < 25; ++i) input += fmt::format("ok  \texample.com/proj/pkg{}\t0.001s\n", i);
  input +=
      "--- FAIL: TestX (0.00s)\n    x_test.go:12: expected 1, got 2\nFAIL\texample.com/proj/zz\t0.01s\n"
      "FAIL\n";
  EXPECT_EQ(pipe(input), input);
}

TEST(go_test_pipe, plain_success_empty_and_non_event_json_are_not_misclassified) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (std::string_view input : {
           "ok  \texample.com/proj\t0.003s\n?   \texample.com/tools\t[no test files]\n",
           "",
           " \n\t\n",
           "{\"message\":\"build failed\"}\n",
           "{\"Action\":\"deploy\",\"Package\":\"example.com/proj\"}\n",
           "{\"Action\":\"pass\"}\n",
           "{\"Action\":\"output\",\"Package\":\"example.com/proj\",\"Output\":42}\n",
       }) {
    EXPECT_EQ(pipe(input), std::string(input));
  }
}

TEST(go_test_pipe, mixed_json_and_text_summarizes_events_and_keeps_diagnostics) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string events =
      "{\"Action\":\"pass\",\"Package\":\"example.com/proj\",\"Test\":\"TestOK\"}\n";
  for (const std::string& input : {
           fmt::format("go: downloading example.com/dep v1.0.0\n{}", events),
           fmt::format("{}setup failed: missing dependency\n", events),
           fmt::format("{}{{\"error\":\"not a Go test event\"}}\n", events),
           fmt::format("{}{{malformed json\n", events),
       }) {
    const std::string residual = replace_all(input, events);
    EXPECT_EQ(pipe(input), fmt::format("Go test: 1 passed in 1 packages\n{}", residual));
  }
}

TEST(go_test_pipe, valid_json_events_still_use_the_existing_filter) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string pass =
      "{\"Action\":\"run\",\"Package\":\"example.com/proj\",\"Test\":\"TestOK\"}\n"
      "{\"Action\":\"pass\",\"Package\":\"example.com/proj\",\"Test\":\"TestOK\"}\n"
      "{\"Action\":\"pass\",\"Package\":\"example.com/proj\"}\n";
  EXPECT_EQ(pipe(pass), "Go test: 1 passed in 1 packages");
  const std::string fail =
      "{\"Action\":\"output\",\"Package\":\"example.com/proj\",\"Test\":\"TestX\",\"Output\":\"    "
      "x_test.go:12: expected 1, got 2\\n\"}\n"
      "{\"Action\":\"fail\",\"Package\":\"example.com/proj\",\"Test\":\"TestX\"}\n"
      "{\"Action\":\"fail\",\"Package\":\"example.com/proj\"}\n";
  const std::string shown = pipe(fail);
  EXPECT_NE(shown, fail);
  EXPECT_EQ(first_line(shown), some("Go test: 0 passed, 1 failed in 1 packages"));
  EXPECT_TRUE(rtk::str::contains(shown, "TestX")) << shown;
  EXPECT_TRUE(rtk::str::contains(shown, "x_test.go:12")) << shown;
  EXPECT_FALSE(rtk::str::contains(shown, "No tests found")) << shown;
}

TEST(go_test_pipe, raw_fallback_preserves_line_endings_and_unterminated_text) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (std::string_view input : {
           " \t\r\nFAIL\texample.com/proj\t0.01s\r\n  ",
           "--- FAIL: TestUnicode\n    expected \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e, got \xe4\xb8\xad\xe6\x96\x87",
           "{\"message\":\"failure without newline\"}",
       }) {
    EXPECT_EQ(pipe(input), std::string(input));
  }
}

TEST(go_test_pipe, output_shaped_json_without_output_is_not_a_test_report) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (std::string_view input : {
           R"({"Action":"output","Package":"example.com/proj","message":"setup failed"})",
           R"({"Action":"build-output","ImportPath":"example.com/proj","message":"compile failed"})",
       }) {
    EXPECT_EQ(pipe(input), std::string(input));
  }
}

TEST(go_test_pipe, padded_json_and_build_failures_keep_existing_summaries) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string input =
      " \r\n \t{\"Action\":\"pass\",\"Package\":\"example.com/proj\",\"Test\":\"TestOK\"} \r\n\t";
  EXPECT_EQ(pipe(input), "Go test: 1 passed in 1 packages");
  const std::string build =
      "{\"Action\":\"build-output\",\"ImportPath\":\"example.com/proj\",\"Output\":\"main.go:4: "
      "undefined: missing\\n\"}\n"
      "{\"Action\":\"build-fail\",\"ImportPath\":\"example.com/proj\"}\n"
      "{\"Action\":\"fail\",\"Package\":\"example.com/proj\",\"FailedBuild\":\"example.com/proj\"}\n";
  const std::string shown = pipe(build);
  EXPECT_TRUE(rtk::str::contains(shown, "main.go:4: undefined: missing")) << shown;
  EXPECT_TRUE(rtk::str::contains(shown, "[build failed]")) << shown;
  EXPECT_NE(shown, build);
}

TEST(go_test_pipe, captured_core_events_are_consumed_not_returned_raw) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (const char* action : {"start", "output", "skip", "pause", "cont"}) {
    EXPECT_TRUE(rtk::str::contains(CORE, fmt::format(R"("Action":"{}")", action))) << action;
  }
  EXPECT_TRUE(rtk::str::contains(CORE, "[no test files]"));
  EXPECT_TRUE(rtk::str::contains(CORE, "captured benchmark log"));
  for (bool auto_detect : {false, true}) {
    EXPECT_EQ(pipe_mode(CORE, auto_detect), CORE_SUMMARY);
  }
}

TEST(go_test_pipe, captured_auxiliary_actions_do_not_disable_summaries) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string input = rtk::test::fixture("tests/fixtures/go_test_pipe/auxiliary.jsonl");
  EXPECT_TRUE(rtk::str::contains(input, R"("Action":"attr")"));
  EXPECT_TRUE(rtk::str::contains(input, R"("Action":"artifacts")"));
  // Auxiliary records are retained, not guessed away or used to veto the stream.
  const std::string auxiliary = join_lines_if(input, [](std::string_view line) {
    return rtk::str::contains(line, R"("Action":"attr")") ||
           rtk::str::contains(line, R"("Action":"artifacts")");
  });
  for (bool auto_detect : {false, true}) {
    EXPECT_EQ(pipe_mode(input, auto_detect),
              fmt::format("Go test: 2 passed in 2 packages\n{}", auxiliary));
  }
}

TEST(go_test_pipe, captured_package_less_test2json_with_and_without_timestamps_is_summarized) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (const std::string& input : {
           rtk::test::fixture("tests/fixtures/go_test_pipe/package_less.jsonl"),
           rtk::test::fixture("tests/fixtures/go_test_pipe/package_less_no_time.jsonl"),
       }) {
    EXPECT_FALSE(rtk::str::contains(input, R"("Package")"));
    for (bool auto_detect : {false, true}) {
      EXPECT_EQ(pipe_mode(input, auto_detect),
                "Go test: 3 passed, 1 failed, 1 skipped in 1 packages\n"
                "\nunknown (3 passed, 1 failed)\n"
                "  [FAIL] TestFail\n"
                "     capture_test.go:26: expected 1, got 2");
    }
  }
}

TEST(go_test_pipe, captured_failure_is_reduced_and_keeps_the_exact_diagnostic) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string input = rtk::test::fixture("tests/fixtures/go_test_pipe/failure.jsonl");
  const std::string shown = pipe(input);
  EXPECT_NE(shown, input);
  EXPECT_EQ(first_line(shown), some("Go test: 1 passed, 1 failed in 1 packages"));
  EXPECT_TRUE(rtk::str::contains(shown, "capture_test.go:26: expected 1, got 2")) << shown;
}

TEST(go_test_pipe, leading_bom_does_not_disable_a_captured_stream) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (bool auto_detect : {false, true}) {
    EXPECT_EQ(pipe_mode(fmt::format("\xef\xbb\xbf{}", CORE), auto_detect), CORE_SUMMARY);
  }
  EXPECT_EQ(pipe("\xef\xbb\xbfnot a Go event\r\n"), "\xef\xbb\xbfnot a Go event\r\n");
}

TEST(go_test_pipe, captured_cold_cache_stderr_survives_next_to_the_summary) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string input = rtk::test::fixture("tests/fixtures/go_test_pipe/mixed_downloads.jsonl");
  const std::string downloads = join_lines_if(input, [](std::string_view line) {
    return rtk::str::starts_with(line, "go: downloading ");
  });
  EXPECT_EQ(rtk::str::lines(downloads).size(), 2u);
  EXPECT_TRUE(rtk::str::contains(downloads, "go: downloading golang.org/x/text v0.21.0\n"));
  EXPECT_TRUE(rtk::str::contains(downloads, "go: downloading golang.org/x/sync v0.10.0\n"));
  for (bool auto_detect : {false, true}) {
    EXPECT_EQ(pipe_mode(input, auto_detect), fmt::format("{}\n{}", CORE_SUMMARY, downloads));
  }
}

TEST(go_test_pipe, captured_stream_cut_mid_object_keeps_the_exact_fragment) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // `CORE.trim_end_matches('\n')`: every trailing newline goes, as Rust does.
  const std::string trimmed(rtk::str::trim_end_matches(CORE, '\n'));
  const size_t last_start = rtk::expect(rtk::str::rfind(trimmed, '\n'), "a newline") + 1;
  const size_t cut = rtk::str::floor_char_boundary(
      trimmed, last_start + (trimmed.size() - last_start) / 2);
  const std::string input = trimmed.substr(0, cut);
  const std::string fragment = input.substr(last_start);
  // Pin the existing reducer's counts, not new incomplete-run semantics (#4693).
  for (bool auto_detect : {false, true}) {
    EXPECT_EQ(pipe_mode(input, auto_detect), fmt::format("{}\n{}", CORE_SUMMARY, fragment));
  }
}

TEST(go_test_pipe, captured_build_only_and_unmatched_build_errors_are_not_lost) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string build = rtk::test::fixture("tests/fixtures/go_test_pipe/build_only.jsonl");
  EXPECT_TRUE(rtk::str::contains(build, "broken/broken.go:3:9: undefined: missing"));
  for (bool auto_detect : {false, true}) {
    EXPECT_EQ(pipe_mode(build, auto_detect), build);
    EXPECT_EQ(pipe_mode(fmt::format("{}{}", CORE, build), auto_detect),
              fmt::format("{}\n{}", CORE_SUMMARY, build));
  }
}

TEST(go_test_pipe, unknown_actions_and_non_event_bytes_survive_without_disabling_events) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string future =
      "{\"Action\":\"future-action\",\"Package\":\"example.com/rtk-pipe-fixture/cases\",\"Detail\":"
      "\"keep me\"}\r\n";
  const std::string before = "  setup diagnostic: \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e  \r\n";
  const std::string tail = "  {\"truncated\": ";
  const std::string input = fmt::format("{}{}{}{}", before, CORE, future, tail);
  // Explicit filtering can reduce events in arbitrary mixed input. Auto-detect
  // cannot distinguish such a preamble from prose quoting a test stream.
  EXPECT_EQ(pipe(input), fmt::format("{}\n{}{}{}", CORE_SUMMARY, before, future, tail));
  EXPECT_EQ(pipe_mode(input, true), input);
  // Once a stream is identified, unknown records still survive in both modes.
  for (bool auto_detect : {false, true}) {
    EXPECT_EQ(pipe_mode(fmt::format("{}{}{}", CORE, future, tail), auto_detect),
              fmt::format("{}\n{}{}", CORE_SUMMARY, future, tail));
  }
}

TEST(go_test_pipe, captured_legacy_benchmark_pins_all_six_auxiliary_lifecycle_actions) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string core = rtk::test::fixture("tests/fixtures/go_test_pipe/legacy_core.jsonl");
  const std::string bench = rtk::test::fixture("tests/fixtures/go_test_pipe/legacy_bench.jsonl");
  for (const char* action : {"start", "output", "skip", "pause", "cont", "bench"}) {
    EXPECT_TRUE(rtk::str::contains(core, fmt::format(R"("Action":"{}")", action)) ||
                rtk::str::contains(bench, fmt::format(R"("Action":"{}")", action)))
        << "missing " << action;
  }
  EXPECT_TRUE(rtk::str::contains(core, "[no test files]"));
  EXPECT_TRUE(rtk::str::contains(bench, "captured benchmark log"));
  for (bool auto_detect : {false, true}) {
    EXPECT_EQ(pipe_mode(core, auto_detect), CORE_SUMMARY);
    // Benchmark counts are unchanged: the existing reducer counts tests only.
    EXPECT_EQ(pipe_mode(bench, auto_detect), "Go test: No tests found");
  }
}

TEST(go_test_pipe, malformed_output_records_remain_raw_inside_a_test_stream) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (std::string_view record : {
           R"({"Action":"output","Package":"example.com/proj","message":"setup failed"})",
           R"({"Action":"output","Package":"example.com/proj","Output":42})",
           R"({"Action":"build-output","ImportPath":"example.com/proj","message":"compile failed"})",
       }) {
    EXPECT_EQ(pipe(fmt::format("{}{}", CORE, record)),
              fmt::format("{}\n{}", CORE_SUMMARY, record));
  }
}

TEST(go_test_pipe, build_records_require_a_later_matching_package_failure_to_be_consumed) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string build = rtk::test::fixture("tests/fixtures/go_test_pipe/build_only.jsonl");
  for (std::string_view before_record : {
           R"({"Action":"fail","Package":"example.com/rtk-pipe-fixture/broken","FailedBuild":"example.com/rtk-pipe-fixture/broken"})",
           R"({"Action":"fail","Package":"example.com/rtk-pipe-fixture/broken","Test":"TestX","FailedBuild":"example.com/rtk-pipe-fixture/broken"})",
       }) {
    const std::string input = fmt::format("{}{}\n{}", CORE, before_record, build);
    const std::string shown = pipe(input);
    EXPECT_NE(shown, input);
    EXPECT_TRUE(rtk::str::starts_with(shown,
                                      "Go test: 3 passed, 1 failed, 1 skipped in 3 packages"))
        << shown;
    EXPECT_TRUE(rtk::str::ends_with(shown, build)) << shown;
  }
}

TEST(go_test_pipe, repeated_build_failures_keep_both_diagnostic_batches) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string build = rtk::test::fixture("tests/fixtures/go_test_pipe/build_only.jsonl");
  const std::string second = rtk::str::replace(build, "undefined: missing", "undefined: second_missing");
  const std::string fail =
      "{\"Action\":\"fail\",\"Package\":\"example.com/rtk-pipe-fixture/broken\",\"FailedBuild\":"
      "\"example.com/rtk-pipe-fixture/broken\"}\n";
  const std::string input = fmt::format("{}{}{}{}{}", CORE, build, fail, second, fail);
  const std::string shown = pipe(input);
  EXPECT_NE(shown, input);
  EXPECT_EQ(first_line(shown), some("Go test: 3 passed, 1 failed, 1 skipped in 3 packages"));
  EXPECT_TRUE(rtk::str::ends_with(shown, fmt::format("{}{}", build, second))) << shown;
}

TEST(go_test_pipe, a_test_level_failure_does_not_claim_build_diagnostics) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string build = rtk::test::fixture("tests/fixtures/go_test_pipe/build_only.jsonl");
  const std::string fail =
      "{\"Action\":\"fail\",\"Test\":\"TestX\",\"Package\":\"example.com/rtk-pipe-fixture/"
      "broken\",\"FailedBuild\":\"example.com/rtk-pipe-fixture/broken\"}\n";
  const std::string input = fmt::format("{}{}{}", CORE, build, fail);
  const std::string shown = pipe(input);
  EXPECT_NE(shown, input);
  EXPECT_TRUE(rtk::str::ends_with(shown, build)) << shown;
}

TEST(go_test_pipe, metadata_only_logs_with_unrelated_fields_stay_verbatim) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (std::string_view record : {
           R"({"Action":"fail","message":"important setup diagnostic"})",
           R"({"Action":"pass","message":"keep me"})",
           R"({"Action":"fail","Time":"2026-10-21T00:00:00Z","message":"important setup diagnostic"})",
           R"({"Action":"pass","Elapsed":0,"message":"keep elapsed-shaped log"})",
           R"({"Action":"start","Time":"2026-10-21T00:00:00Z","Elapsed":0,"diagnostic":"keep metadata-shaped log"})",
           R"({"Action":"start","Time":null,"diagnostic":"keep null-shaped log"})",
       }) {
    for (bool auto_detect : {false, true}) {
      EXPECT_EQ(pipe_mode(fmt::format("{}{}", CORE, record), auto_detect),
                fmt::format("{}\n{}", CORE_SUMMARY, record));
    }
  }
}

TEST(go_test_pipe, auto_detection_preserves_a_diff_quoting_go_events) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string input = rtk::test::fixture("tests/fixtures/go_test_pipe/quoted.diff");
  EXPECT_EQ(pipe_mode(input, true), input);
}

TEST(go_test_pipe, auto_detection_preserves_markdown_quoting_go_events) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string input =
      "# Investigating a flaky test\n\n"
      "Keep this example and its diagnostic intact:\n\n```json\n"
      "{\"Action\":\"run\",\"Package\":\"example.com/proj\",\"Test\":\"TestFlaky\"}\n"
      "{\"Action\":\"output\",\"Package\":\"example.com/proj\",\"Test\":\"TestFlaky\",\"Output\":\"   "
      " flaky_test.go:12: got 3, want 4\\n\"}\n"
      "{\"Action\":\"pass\",\"Package\":\"example.com/proj\",\"Test\":\"TestFlaky\"}\n"
      "```\n\nThis is documentation, not a test run.\n";
  EXPECT_EQ(pipe_mode(input, true), input);
}

TEST(go_test_pipe, captured_build_failure_has_an_exact_summary_without_raw_json) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string input = rtk::test::fixture("tests/fixtures/go_test_pipe/build_failure.jsonl");
  for (bool auto_detect : {false, true}) {
    EXPECT_EQ(pipe_mode(input, auto_detect),
              "Go test: 0 passed, 1 failed in 1 packages\n"
              "\nbroken [build failed]\n"
              "  broken/b.go:3:23: undefined: missing");
  }
}

TEST(go_test_pipe, captured_cold_cache_build_failure_is_summarized_past_its_build_records) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string input = rtk::test::fixture("tests/fixtures/go_test_pipe/cold_build_failure.jsonl");
  // The download line comes first, so auto-detection must scan past it and
  // the build records rather than match the leading `{` heuristic.
  EXPECT_TRUE(rtk::str::starts_with(input, "go: downloading "));
  for (bool auto_detect : {false, true}) {
    EXPECT_EQ(pipe_mode(input, auto_detect),
              "Go test: 1 passed, 1 failed in 2 packages\n"
              "\nbroken [build failed]\n"
              "  broken/b.go:3:23: undefined: missing\n"
              "go: downloading github.com/google/go-cmp v0.7.0\n");
  }
}

TEST(go_test_pipe, captured_stream_after_other_go_command_output_is_not_auto_detected) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  const std::string input = rtk::test::fixture("tests/fixtures/go_test_pipe/finding_module.jsonl");
  EXPECT_TRUE(rtk::str::starts_with(input, "go: finding module for package "));
  EXPECT_EQ(pipe_mode(input, true), input);
  EXPECT_EQ(pipe(input),
            "Go test: 1 passed in 1 packages\n"
            "go: finding module for package github.com/google/go-cmp/cmp\n"
            "go: downloading github.com/google/go-cmp v0.7.0\n"
            "go: found github.com/google/go-cmp/cmp in github.com/google/go-cmp v0.7.0\n");
}
