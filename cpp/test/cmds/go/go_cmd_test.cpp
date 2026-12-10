// Tests for cpp/src/cmds/go/go_cmd.cpp, ported from `#[cfg(test)] mod tests` in
// src/cmds/go/go_cmd.rs.
#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

#include "cmds/go/go_cmd.hpp"
#include "compat/str.hpp"

using namespace rtk::cmds::go::go_cmd;  // NOLINT: `use super::*;`

namespace {

/// Rust's `os(&["a", "b"])`: the `Vec<OsString>` the GoTool tests build, here the same words.
std::vector<std::string> os(const std::vector<std::string_view>& args) {
  return std::vector<std::string>(args.begin(), args.end());
}

}  // namespace

TEST(GoCmd, auto_detection_requires_leading_stream_evidence) {
  const std::string event = R"({"Action":"pass","Package":"example.com/proj","Test":"TestOK"})";
  for (const std::string& prefix :
       {std::string(), std::string("\uFEFF"), std::string(" \r\n"),
        std::string("go: downloading example.com/dep v1.0.0\n")}) {
    EXPECT_TRUE(is_go_test_json(fmt::format("{}{}", prefix, event)))
        << "prefix: " << rtk::str::debug(prefix);
  }
  for (const std::string& prefix :
       {std::string("diff --git a/report b/report\n "), std::string("```json\n"),
        std::string("# Notes\n\n"), std::string("Diagnostic example:\n")}) {
    EXPECT_FALSE(is_go_test_json(fmt::format("{}{}", prefix, event)))
        << "prefix: " << rtk::str::debug(prefix);
  }
  EXPECT_FALSE(is_go_test_json("go: downloading example.com/dep v1.0.0\n"));
  EXPECT_FALSE(is_go_test_json(R"({"Action":"start"})"));
}

TEST(GoCmd, test_filter_go_test_all_pass) {
  const std::string output =
      R"({"Time":"2024-01-01T10:00:00Z","Action":"run","Package":"example.com/foo","Test":"TestBar"}
{"Time":"2024-01-01T10:00:01Z","Action":"output","Package":"example.com/foo","Test":"TestBar","Output":"=== RUN   TestBar\n"}
{"Time":"2024-01-01T10:00:02Z","Action":"pass","Package":"example.com/foo","Test":"TestBar","Elapsed":0.5}
{"Time":"2024-01-01T10:00:02Z","Action":"pass","Package":"example.com/foo","Elapsed":0.5})";

  const std::string result = filter_go_test_json(output);
  EXPECT_TRUE(rtk::str::contains(result, "Go test"));
  EXPECT_TRUE(rtk::str::contains(result, "1 passed"));
  EXPECT_TRUE(rtk::str::contains(result, "1 packages"));
}

TEST(GoCmd, test_filter_go_test_with_failures) {
  const std::string output =
      R"({"Time":"2024-01-01T10:00:00Z","Action":"run","Package":"example.com/foo","Test":"TestFail"}
{"Time":"2024-01-01T10:00:01Z","Action":"output","Package":"example.com/foo","Test":"TestFail","Output":"=== RUN   TestFail\n"}
{"Time":"2024-01-01T10:00:02Z","Action":"output","Package":"example.com/foo","Test":"TestFail","Output":"    Error: expected 5, got 3\n"}
{"Time":"2024-01-01T10:00:03Z","Action":"fail","Package":"example.com/foo","Test":"TestFail","Elapsed":0.5}
{"Time":"2024-01-01T10:00:03Z","Action":"fail","Package":"example.com/foo","Elapsed":0.5})";

  const std::string result = filter_go_test_json(output);
  EXPECT_TRUE(rtk::str::contains(result, "1 failed"));
  EXPECT_TRUE(rtk::str::contains(result, "TestFail"));
  EXPECT_TRUE(rtk::str::contains(result, "expected 5, got 3"));
}

TEST(GoCmd, test_filter_go_test_preserves_file_location_and_followup_context) {
  const std::string output =
      R"({"Time":"2024-01-01T10:00:00Z","Action":"run","Package":"example.com/foo","Test":"TestFail"}
{"Time":"2024-01-01T10:00:01Z","Action":"output","Package":"example.com/foo","Test":"TestFail","Output":"=== RUN   TestFail\n"}
{"Time":"2024-01-01T10:00:02Z","Action":"output","Package":"example.com/foo","Test":"TestFail","Output":"    foo_test.go:42:\n"}
{"Time":"2024-01-01T10:00:03Z","Action":"output","Package":"example.com/foo","Test":"TestFail","Output":"        values differ after normalization\n"}
{"Time":"2024-01-01T10:00:04Z","Action":"fail","Package":"example.com/foo","Test":"TestFail","Elapsed":0.5}
{"Time":"2024-01-01T10:00:04Z","Action":"fail","Package":"example.com/foo","Elapsed":0.5})";

  const std::string result = filter_go_test_json(output);
  EXPECT_TRUE(rtk::str::contains(result, "foo_test.go:42:"));
  EXPECT_TRUE(rtk::str::contains(result, "values differ after normalization"));
}

TEST(GoCmd, test_filter_go_test_timeout_package_fail) {
  // When go test times out, the JSON stream has a package-level "fail"
  // with no Test field and no FailedBuild field. This should be reported
  // as a failure, not "No tests found".
  const std::string output =
      R"({"Time":"2024-01-01T10:00:00Z","Action":"start","Package":"example.com/foo"}
{"Time":"2024-01-01T10:01:03Z","Action":"output","Package":"example.com/foo","Output":"*** Test killed with quit: ran too long (1m3s).\n"}
{"Time":"2024-01-01T10:01:03Z","Action":"output","Package":"example.com/foo","Output":"FAIL\texample.com/foo\t63.001s\n"}
{"Time":"2024-01-01T10:01:03Z","Action":"fail","Package":"example.com/foo","Elapsed":63.003})";

  const std::string result = filter_go_test_json(output);
  EXPECT_TRUE(rtk::str::contains(result, "1 failed"))
      << "Expected '1 failed' in output, got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "No tests found"))
      << "Should not say 'No tests found' on timeout, got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "FAIL"))
      << "Expected failure output in summary, got: " << result;
}

TEST(GoCmd, test_filter_go_test_no_double_count_on_test_failure) {
  // go test -json always emits a package-level {"action":"fail"} after each
  // test-level failure. The package-level event is a cascade, not an additional
  // failure. The summary header must show "1 failed", not "2 failed".
  const std::string output =
      R"({"Time":"2024-01-01T10:00:00Z","Action":"run","Package":"example.com/foo","Test":"TestFail"}
{"Time":"2024-01-01T10:00:01Z","Action":"output","Package":"example.com/foo","Test":"TestFail","Output":"=== RUN   TestFail\n"}
{"Time":"2024-01-01T10:00:02Z","Action":"output","Package":"example.com/foo","Test":"TestFail","Output":"    Error: expected 5, got 3\n"}
{"Time":"2024-01-01T10:00:03Z","Action":"fail","Package":"example.com/foo","Test":"TestFail","Elapsed":0.5}
{"Time":"2024-01-01T10:00:03Z","Action":"fail","Package":"example.com/foo","Elapsed":0.5})";

  const std::string result = filter_go_test_json(output);
  // The summary header must say "1 failed", not "2 failed" (no double-counting).
  EXPECT_TRUE(rtk::str::starts_with(result, "Go test: 0 passed, 1 failed"))
      << "Expected header 'Go test: 0 passed, 1 failed', got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "TestFail"));
  EXPECT_TRUE(rtk::str::contains(result, "expected 5, got 3"));
  // The package must NOT appear twice (once as "[FAIL]" and once with test details).
  EXPECT_EQ(rtk::str::matches_count(result, "foo"), 1u)
      << "Package name should appear exactly once, got: " << result;
}

TEST(GoCmd, test_filter_go_test_timeout_with_signal_quit_output) {
  // Exact reproduction of the scenario from issue #958: the signal: quit line
  // appears as a separate JSON output event.
  const std::string output =
      R"({"Action":"start","Package":"example.com/pkg"}
{"Action":"output","Package":"example.com/pkg","Output":"*** Test killed with quit: ran too long (1m30s).\n"}
{"Action":"output","Package":"example.com/pkg","Output":"signal: quit\n"}
{"Action":"output","Package":"example.com/pkg","Output":"FAIL\texample.com/pkg\t90.000s\n"}
{"Action":"fail","Package":"example.com/pkg","Elapsed":90.001})";

  const std::string result = filter_go_test_json(output);
  EXPECT_TRUE(rtk::str::starts_with(result, "Go test: 0 passed, 1 failed"))
      << "Expected 'Go test: 0 passed, 1 failed', got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "No tests found"))
      << "Must not say 'No tests found' on timeout, got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Test killed with quit"))
      << "Should show the timeout message, got: " << result;
}

TEST(GoCmd, test_filter_go_test_timeout_with_passing_tests_before_kill) {
  // Some tests pass before the package times out.
  // Summary should show both pass and fail counts.
  const std::string output =
      R"({"Action":"run","Package":"example.com/foo","Test":"TestFast"}
{"Action":"pass","Package":"example.com/foo","Test":"TestFast","Elapsed":0.001}
{"Action":"run","Package":"example.com/foo","Test":"TestHang"}
{"Action":"output","Package":"example.com/foo","Output":"*** Test killed with quit: ran too long (30s).\n"}
{"Action":"fail","Package":"example.com/foo","Elapsed":30.001})";

  const std::string result = filter_go_test_json(output);
  EXPECT_TRUE(rtk::str::starts_with(result, "Go test: 1 passed, 1 failed"))
      << "Expected 'Go test: 1 passed, 1 failed', got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "No tests found"))
      << "Must not say 'No tests found', got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Test killed with quit"))
      << "Should show timeout message, got: " << result;
}

TEST(GoCmd, test_filter_go_build_success) {
  const std::string output;
  const std::string result = filter_go_build(output);
  EXPECT_TRUE(rtk::str::contains(result, "Go build"));
  EXPECT_TRUE(rtk::str::contains(result, "Success"));
}

TEST(GoCmd, test_filter_go_build_errors) {
  const std::string output =
      "# example.com/foo\n"
      "main.go:10:5: undefined: missingFunc\n"
      "main.go:15:2: cannot use x (type int) as type string";

  const std::string result = filter_go_build(output);
  EXPECT_TRUE(rtk::str::contains(result, "2 errors"));
  EXPECT_TRUE(rtk::str::contains(result, "undefined: missingFunc"));
  EXPECT_TRUE(rtk::str::contains(result, "cannot use x"));
}

TEST(GoCmd, test_filter_go_build_ignores_download_lines_with_error_in_package_names) {
  const std::string output =
      "go: downloading github.com/go-errors/errors v1.5.1\n"
      "go: finding module for package example.com/foo\n"
      "go: extracting github.com/pkg/errors v0.9.1\n"
      "go: downloading github.com/pkg/errors v0.9.1\n"
      "go: downloading github.com/hashicorp/go-multierror v1.1.1\n"
      "go: downloading golang.org/x/xerrors v0.0.0-20220907171357-04be3eba64a2";

  const std::string result = filter_go_build(output);
  EXPECT_EQ(result, "Go build: Success");
}

TEST(GoCmd, test_is_go_build_error_line_recognizes_real_compiler_errors) {
  EXPECT_TRUE(detail::is_go_build_error_line("undefined: missingFunc"));
  EXPECT_TRUE(detail::is_go_build_error_line("cannot find package \"foo/bar\""));
  EXPECT_TRUE(detail::is_go_build_error_line(
      "found packages a (a.go) and b (b.go) in /tmp/rtk-go-build-probe-mix"));
  EXPECT_TRUE(detail::is_go_build_error_line(
      "imports example.com/cycle/a: import cycle not allowed"));
  EXPECT_TRUE(detail::is_go_build_error_line(
      "package example.com/buildtag: build constraints exclude all Go files in "
      "/tmp/rtk-go-build-probe-buildtag"));
  EXPECT_TRUE(detail::is_go_build_error_line(
      "go.mod:3: invalid go version 'not-a-version': must match format 1.23.0"));
  EXPECT_TRUE(detail::is_go_build_error_line(
      "go.work:1: invalid go version 'not-a-version': must match format 1.23.0"));
  EXPECT_TRUE(detail::is_go_build_error_line(
      "go: go.mod file not found in current directory or any parent directory; see 'go help "
      "modules'"));
  EXPECT_TRUE(detail::is_go_build_error_line("no Go files in /tmp/example"));
  EXPECT_TRUE(detail::is_go_build_error_line(
      "go: cannot load module missing listed in go.work file: open missing/go.mod: no such file "
      "or directory"));
  EXPECT_TRUE(detail::is_go_build_error_line(
      "runtime.main_main·f: function main is undeclared in the main package"));
  EXPECT_TRUE(detail::is_go_build_error_line("main.go:10:5: undefined: missingFunc"));
  EXPECT_TRUE(detail::is_go_build_error_line("error: failed to load module"));
  EXPECT_FALSE(detail::is_go_build_error_line("go: downloading github.com/pkg/errors v0.9.1"));
  EXPECT_FALSE(detail::is_go_build_error_line("go: finding module for package example.com/foo"));
  EXPECT_FALSE(detail::is_go_build_error_line("go: extracting github.com/pkg/errors v0.9.1"));
  EXPECT_FALSE(detail::is_go_build_error_line("# example.com/foo"));
}

TEST(GoCmd, test_filter_go_build_preserves_non_file_error_shapes) {
  const std::string output =
      "undefined: missingFunc\n"
      "cannot find package \"foo/bar\"\n"
      "found packages a (a.go) and b (b.go) in /tmp/rtk-go-build-probe-mix\n"
      "imports example.com/cycle/a: import cycle not allowed\n"
      "package example.com/buildtag: build constraints exclude all Go files in "
      "/tmp/rtk-go-build-probe-buildtag\n"
      "runtime.main_main·f: function main is undeclared in the main package";

  const std::string result = filter_go_build(output);
  EXPECT_TRUE(rtk::str::contains(result, "6 errors"));
  EXPECT_TRUE(rtk::str::contains(result, "undefined: missingFunc"));
  EXPECT_TRUE(rtk::str::contains(result, "cannot find package \"foo/bar\""));
  EXPECT_TRUE(rtk::str::contains(result, "found packages a (a.go) and b (b.go)"));
  EXPECT_TRUE(rtk::str::contains(result, "import cycle not allowed"));
  EXPECT_TRUE(rtk::str::contains(result, "build constraints exclude all Go files"));
  EXPECT_TRUE(rtk::str::contains(result, "function main is undeclared in the main package"));
}

TEST(GoCmd, test_filter_go_build_preserves_go_config_parse_errors) {
  const std::string output =
      "go: errors parsing go.mod:\n"
      "go.mod:3: invalid go version 'not-a-version': must match format 1.23.0\n"
      "go: errors parsing go.work:\n"
      "go.work:1: invalid go version 'not-a-version': must match format 1.23.0";

  const std::string result = filter_go_build(output);
  EXPECT_TRUE(rtk::str::contains(result, "2 errors"));
  EXPECT_TRUE(rtk::str::contains(result, "go.mod:3: invalid go version"));
  EXPECT_TRUE(rtk::str::contains(result, "go.work:1: invalid go version"));
  EXPECT_FALSE(rtk::str::contains(result, "go: errors parsing go.mod:"));
  EXPECT_FALSE(rtk::str::contains(result, "go: errors parsing go.work:"));
}

TEST(GoCmd, test_filter_go_build_preserves_module_root_and_workspace_errors) {
  const std::string output =
      "go: go.mod file not found in current directory or any parent directory; see 'go help "
      "modules'\n"
      "no Go files in /tmp/example\n"
      "go: cannot load module missing listed in go.work file: open missing/go.mod: no such file "
      "or directory";

  const std::string result = filter_go_build(output);
  EXPECT_TRUE(rtk::str::contains(result, "3 errors"));
  EXPECT_TRUE(
      rtk::str::contains(result, "go.mod file not found in current directory or any parent directory"));
  EXPECT_TRUE(rtk::str::contains(result, "no Go files in /tmp/example"));
  EXPECT_TRUE(rtk::str::contains(result, "go: cannot load module missing listed in go.work file"));
}

TEST(GoCmd, test_filter_go_build_preserves_package_pattern_errors) {
  const std::string output =
      "pattern ./...: directory prefix . does not contain main module or its selected "
      "dependencies\n"
      "pattern ./...: directory prefix . does not contain modules listed in go.work or their "
      "selected dependencies";

  const std::string result = filter_go_build(output);
  EXPECT_TRUE(rtk::str::contains(result, "2 errors"));
  EXPECT_TRUE(rtk::str::contains(result, "does not contain main module"));
  EXPECT_TRUE(rtk::str::contains(result, "does not contain modules listed in go.work"));
  EXPECT_FALSE(rtk::str::contains(result, "Success"));
}

TEST(GoCmd, test_filter_go_build_nonzero_exit_never_reports_success) {
  const std::string output = "opaque go build failure from stderr";

  const std::string result = detail::filter_go_build_with_exit(output, 1);
  EXPECT_TRUE(rtk::str::contains(result, "Go build: failed (exit 1)"));
  EXPECT_TRUE(rtk::str::contains(result, output));
  EXPECT_FALSE(rtk::str::contains(result, "Success"));
}

TEST(GoCmd, test_filter_go_vet_no_issues) {
  const std::string output;
  const std::string result = detail::filter_go_vet(output);
  EXPECT_TRUE(rtk::str::contains(result, "Go vet"));
  EXPECT_TRUE(rtk::str::contains(result, "No issues found"));
}

TEST(GoCmd, test_filter_go_vet_with_issues) {
  const std::string output =
      "main.go:42:2: Printf format %d has arg x of wrong type string\n"
      "utils.go:15:5: unreachable code";

  const std::string result = detail::filter_go_vet(output);
  EXPECT_TRUE(rtk::str::contains(result, "2 issues"));
  EXPECT_TRUE(rtk::str::contains(result, "Printf format"));
  EXPECT_TRUE(rtk::str::contains(result, "unreachable code"));
}

TEST(GoCmd, test_compact_package_name) {
  EXPECT_EQ(detail::compact_package_name("github.com/user/repo/pkg"), "pkg");
  EXPECT_EQ(detail::compact_package_name("example.com/foo"), "foo");
  EXPECT_EQ(detail::compact_package_name("simple"), "simple");
}

TEST(GoCmd, test_match_go_tool_golangci_lint) {
  const std::vector<std::string> args = os({"tool", "golangci-lint", "run", "./..."});
  const std::optional<std::pair<detail::GoTool, std::span<const std::string>>> matched =
      detail::match_go_tool(args);
  ASSERT_TRUE(matched.has_value()) << "should match";
  EXPECT_EQ(matched->first, detail::GoTool::GolangciLint);
  EXPECT_EQ(matched->second.size(), 2u);  // ["run", "./..."]
}

TEST(GoCmd, test_match_go_tool_bare) {
  const std::vector<std::string> args = os({"tool", "golangci-lint"});
  const std::optional<std::pair<detail::GoTool, std::span<const std::string>>> matched =
      detail::match_go_tool(args);
  ASSERT_TRUE(matched.has_value()) << "should match";
  EXPECT_EQ(matched->first, detail::GoTool::GolangciLint);
  EXPECT_TRUE(matched->second.empty());
}

TEST(GoCmd, test_match_go_tool_rejects_unknown) {
  EXPECT_FALSE(detail::match_go_tool(os({"tool", "pprof"})).has_value());
  EXPECT_FALSE(detail::match_go_tool(os({"tool"})).has_value());
  EXPECT_FALSE(detail::match_go_tool(os({"test", "./..."})).has_value());
  EXPECT_FALSE(detail::match_go_tool(os({})).has_value());
}

TEST(GoCmd, test_has_golangci_format_flag_v1) {
  EXPECT_TRUE(detail::has_golangci_format_flag(os({"--out-format=json"})));
  EXPECT_TRUE(detail::has_golangci_format_flag(os({"./...", "--out-format", "json"})));
}

TEST(GoCmd, test_has_golangci_format_flag_v2) {
  EXPECT_TRUE(detail::has_golangci_format_flag(os({"--output.json.path", "stdout"})));
  EXPECT_TRUE(detail::has_golangci_format_flag(os({"--output.json.path=stdout"})));
}

TEST(GoCmd, test_has_golangci_format_flag_absent) {
  EXPECT_FALSE(detail::has_golangci_format_flag(os({"run", "./..."})));
  EXPECT_FALSE(detail::has_golangci_format_flag(os({})));
  EXPECT_FALSE(detail::has_golangci_format_flag(os({"--fix"})));
}

TEST(GoCmd, test_filter_go_test_fuzz_keeps_last_elapsed_line) {
  const std::string output =
      R"({"Action":"start","Package":"example.com/foo"}
{"Action":"run","Package":"example.com/foo","Test":"FuzzBar"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzBar","Output":"=== RUN   FuzzBar\n"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzBar","Output":"fuzz: elapsed: 0s, gathering baseline coverage: 0/6 completed\n"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzBar","Output":"fuzz: elapsed: 3s, execs: 224325 (74749/sec), new interesting: 0 (total: 6)\n"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzBar","Output":"fuzz: elapsed: 10s, execs: 842077 (78542/sec), new interesting: 0 (total: 6)\n"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzBar","Output":"--- PASS: FuzzBar (10.10s)\n"}
{"Action":"pass","Package":"example.com/foo","Test":"FuzzBar","Elapsed":10.1}
{"Action":"output","Package":"example.com/foo","Output":"PASS\n"}
{"Action":"pass","Package":"example.com/foo","Elapsed":10.414})";

  const std::string result = filter_go_test_json(output);

  EXPECT_EQ(result,
            "Go test: 1 passed, 1 fuzz in 1 packages\nfoo\n  fuzz: elapsed: 10s, execs: 842077 "
            "(78542/sec), new interesting: 0 (total: 6)");
}

TEST(GoCmd, test_filter_go_test_fuzz_with_unit_tests) {
  const std::string output =
      R"({"Action":"pass","Package":"example.com/foo","Test":"TestUnit","Elapsed":0.01}
{"Action":"output","Package":"example.com/foo","Test":"FuzzBar","Output":"fuzz: elapsed: 3s, execs: 100000 (33333/sec), new interesting: 1 (total: 5)\n"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzBar","Output":"fuzz: elapsed: 5s, execs: 200000 (40000/sec), new interesting: 2 (total: 6)\n"}
{"Action":"pass","Package":"example.com/foo","Test":"FuzzBar","Elapsed":5.0}
{"Action":"pass","Package":"example.com/foo","Elapsed":5.1})";

  const std::string result = filter_go_test_json(output);

  EXPECT_TRUE(rtk::str::starts_with(result, "Go test: 2 passed, 1 fuzz in 1 packages"));
  EXPECT_TRUE(rtk::str::contains(result, "execs: 200000"));
  EXPECT_FALSE(rtk::str::contains(result, "execs: 100000"));
}

TEST(GoCmd, test_filter_go_test_failing_fuzz_reports_failure_not_fuzz_summary) {
  const std::string output =
      R"({"Action":"start","Package":"example.com/foo"}
{"Action":"run","Package":"example.com/foo","Test":"FuzzRev"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzRev","Output":"=== RUN   FuzzRev\n"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzRev","Output":"fuzz: elapsed: 0s, gathering baseline coverage: 0/3 completed\n"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzRev","Output":"fuzz: elapsed: 0s, execs: 1234 (12345/sec), new interesting: 1 (total: 4)\n"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzRev","Output":"--- FAIL: FuzzRev (0.11s)\n"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzRev","Output":"    --- FAIL: FuzzRev (0.00s)\n"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzRev","Output":"        rev_test.go:17: Reverse produced invalid UTF-8 string \"\\x9c\"\n"}
{"Action":"fail","Package":"example.com/foo","Test":"FuzzRev","Elapsed":0.11}
{"Action":"output","Package":"example.com/foo","Output":"FAIL\n"}
{"Action":"fail","Package":"example.com/foo","Elapsed":0.12})";

  const std::string result = filter_go_test_json(output);

  EXPECT_TRUE(rtk::str::starts_with(result, "Go test: 0 passed, 1 failed")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Reverse produced invalid UTF-8")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "fuzz in")) << "got: " << result;
}

TEST(GoCmd, test_filter_go_test_fuzz_package_failure_reports_failure_not_fuzz_summary) {
  // TestMain exits non-zero after a green fuzz run: no test-level `fail`, only the package one
  const std::string output =
      R"({"Action":"start","Package":"example.com/foo"}
{"Action":"run","Package":"example.com/foo","Test":"FuzzRev"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzRev","Output":"fuzz: elapsed: 3s, execs: 199077 (66340/sec), new interesting: 0 (total: 59)\n"}
{"Action":"output","Package":"example.com/foo","Test":"FuzzRev","Output":"fuzz: elapsed: 4s, execs: 199077 (0/sec), new interesting: 0 (total: 59)\n"}
{"Action":"pass","Package":"example.com/foo","Test":"FuzzRev","Elapsed":4.0}
{"Action":"output","Package":"example.com/foo","Output":"PASS\n"}
{"Action":"output","Package":"example.com/foo","Output":"teardown failed\n"}
{"Action":"output","Package":"example.com/foo","Output":"exit status 3\n"}
{"Action":"output","Package":"example.com/foo","Output":"FAIL\texample.com/foo\t4.052s\n"}
{"Action":"fail","Package":"example.com/foo","Elapsed":4.05})";

  const std::string result = filter_go_test_json(output);

  EXPECT_TRUE(rtk::str::starts_with(result, "Go test: 1 passed, 1 failed in 1 packages"))
      << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "foo [FAIL]")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "teardown failed")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "fuzz in")) << "got: " << result;
}
