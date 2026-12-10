// Port of the `#[cfg(test)] mod tests` block of src/cmds/jvm/gradlew_cmd.rs.
#include "cmds/jvm/gradlew_cmd.hpp"

#include "compat/str.hpp"
#include "support/fixture.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

namespace rtk::cmds::jvm::gradlew_cmd {
namespace {

using detail::detect_task;
using detail::filter_build_line;
using detail::filter_connected;
using detail::filter_dependencies;
using detail::filter_lint;
using detail::filter_test;
using detail::is_framework_frame;

size_t count_tokens(std::string_view text) {
  return rtk::str::split_whitespace(text).size();
}

/// `input.lines().filter(|l| filter_build_line(l)).collect::<Vec<_>>()` — the Rust tests spell
/// this out at each call site.
std::vector<std::string_view> filtered_build_lines(std::string_view input) {
  std::vector<std::string_view> filtered;
  for (std::string_view l : rtk::str::lines(input)) {
    if (filter_build_line(l)) {
      filtered.push_back(l);
    }
  }
  return filtered;
}

std::string join_lines(const std::vector<std::string_view>& lines) {
  return rtk::str::join(lines, "\n");
}

bool any_contains(const std::vector<std::string_view>& lines, std::string_view needle) {
  for (std::string_view l : lines) {
    if (rtk::str::contains(l, needle)) {
      return true;
    }
  }
  return false;
}

bool any_starts_with(const std::vector<std::string_view>& lines, std::string_view prefix) {
  for (std::string_view l : lines) {
    if (rtk::str::starts_with(l, prefix)) {
      return true;
    }
  }
  return false;
}

// ── TASK DETECTION ────────────────────────────────────────────────────────

TEST(GradlewCmd, test_detect_connected_wins_over_test) {
  // connectedAndroidTest contains "test" — ConnectedTest must win
  const std::vector<std::string> args = {"connectedDebugAndroidTest"};
  EXPECT_EQ(detect_task(args), GradlewTask::ConnectedTest);
}

TEST(GradlewCmd, test_detect_assemble_debug) {
  const std::vector<std::string> args = {"assembleDebug"};
  EXPECT_EQ(detect_task(args), GradlewTask::Build);
}

TEST(GradlewCmd, test_detect_test_debug_unit_test) {
  const std::vector<std::string> args = {"testDebugUnitTest"};
  EXPECT_EQ(detect_task(args), GradlewTask::Test);
}

TEST(GradlewCmd, test_detect_module_prefixed_task) {
  const std::vector<std::string> args = {":app:testDebugUnitTest"};
  EXPECT_EQ(detect_task(args), GradlewTask::Test);
}

TEST(GradlewCmd, test_detect_module_prefixed_assemble) {
  const std::vector<std::string> args = {":app:assembleDebug"};
  EXPECT_EQ(detect_task(args), GradlewTask::Build);
}

TEST(GradlewCmd, test_detect_flag_value_does_not_trigger_test) {
  // -Pflavor=testRelease should NOT match Test when task is assemble
  const std::vector<std::string> args = {"assembleRelease", "-Pflavor=testRelease"};
  EXPECT_EQ(detect_task(args), GradlewTask::Build);
}

TEST(GradlewCmd, test_detect_multi_task_uses_last) {
  // clean assembleDebug → Build (last non-clean task)
  const std::vector<std::string> args = {"clean", "assembleDebug"};
  EXPECT_EQ(detect_task(args), GradlewTask::Build);
}

TEST(GradlewCmd, test_detect_lint) {
  const std::vector<std::string> args = {"lint"};
  EXPECT_EQ(detect_task(args), GradlewTask::Lint);
}

TEST(GradlewCmd, test_detect_ktlint) {
  const std::vector<std::string> args = {"ktlintCheck"};
  EXPECT_EQ(detect_task(args), GradlewTask::Lint);
}

TEST(GradlewCmd, test_detect_bundle) {
  const std::vector<std::string> args = {"bundleRelease"};
  EXPECT_EQ(detect_task(args), GradlewTask::Build);
}

TEST(GradlewCmd, test_detect_unknown_passthrough) {
  const std::vector<std::string> args = {"signingReport"};
  EXPECT_EQ(detect_task(args), GradlewTask::Other);
}

TEST(GradlewCmd, test_detect_clean_alone_is_build) {
  // "clean" alone → task.is_empty() after filtering → Build (strips task noise)
  const std::vector<std::string> args = {"clean"};
  EXPECT_EQ(detect_task(args), GradlewTask::Build);
}

TEST(GradlewCmd, test_detect_install_debug) {
  const std::vector<std::string> args = {"installDebug"};
  EXPECT_EQ(detect_task(args), GradlewTask::Build);
}

TEST(GradlewCmd, test_detect_uninstall_debug) {
  // "uninstallDebug" contains "install" → Build
  const std::vector<std::string> args = {"uninstallDebug"};
  EXPECT_EQ(detect_task(args), GradlewTask::Build);
}

TEST(GradlewCmd, test_detect_clean_install) {
  // clean installDebug → last non-clean task is installDebug → Build
  const std::vector<std::string> args = {"clean", "installDebug"};
  EXPECT_EQ(detect_task(args), GradlewTask::Build);
}

TEST(GradlewCmd, test_detect_check) {
  const std::vector<std::string> args = {"check"};
  EXPECT_EQ(detect_task(args), GradlewTask::Test);
}

TEST(GradlewCmd, test_detect_dependencies) {
  const std::vector<std::string> args = {"dependencies"};
  EXPECT_EQ(detect_task(args), GradlewTask::Dependencies);
}

TEST(GradlewCmd, test_detect_dependencies_with_module) {
  // :app:dependencies → contains "dependencies"
  const std::vector<std::string> args = {":app:dependencies"};
  EXPECT_EQ(detect_task(args), GradlewTask::Dependencies);
}

// ── BUILD FILTER ──────────────────────────────────────────────────────────

TEST(GradlewCmd, test_build_success_strips_task_lines) {
  const std::string input = R"(> Configure project :app
> Task :app:preBuild UP-TO-DATE
> Task :app:generateDebugBuildConfig UP-TO-DATE
> Task :app:generateDebugResValues UP-TO-DATE
> Task :app:generateDebugResources UP-TO-DATE
> Task :app:mergeDebugResources UP-TO-DATE
> Task :app:processDebugManifest UP-TO-DATE
> Task :app:compileDebugKotlin UP-TO-DATE
> Task :app:compileDebugJavaWithJavac UP-TO-DATE
> Task :app:validateSigningDebug UP-TO-DATE
> Task :app:packageDebug UP-TO-DATE
> Task :app:assembleDebug UP-TO-DATE

BUILD SUCCESSFUL in 1m 23s
42 actionable tasks: 42 executed)";

  const std::vector<std::string_view> filtered = filtered_build_lines(input);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(join_lines(filtered))) /
                   static_cast<double>(count_tokens(input)) *
               100.0);
  EXPECT_TRUE(savings >= 70.0) << fmt::format("Expected ≥70% savings, got {:.1f}%", savings);
  EXPECT_TRUE(any_contains(filtered, "BUILD SUCCESSFUL"));
  EXPECT_FALSE(any_starts_with(filtered, "> Task :"));
}

TEST(GradlewCmd, test_build_failure_preserves_errors_strips_try) {
  const std::string input = R"(> Task :app:compileDebugKotlin FAILED

FAILURE: Build failed with an exception.

* What went wrong:
e: /src/app/MainActivity.kt: (42, 5): Unresolved reference: MyService

* Try:
> Run with --stacktrace option to get the stack trace.
> Run with --info or --debug option to get more log output.
> Get more help at https://help.gradle.org

BUILD FAILED in 12s)";

  const std::vector<std::string_view> filtered = filtered_build_lines(input);
  EXPECT_TRUE(any_contains(filtered, "Unresolved reference"));
  EXPECT_TRUE(any_contains(filtered, "BUILD FAILED"));
  EXPECT_FALSE(any_contains(filtered, "Run with --stacktrace"));
  EXPECT_FALSE(any_contains(filtered, "Get more help at"));
}

TEST(GradlewCmd, test_build_filter_never_empty_on_success) {
  const std::string input = R"(> Task :app:assembleDebug UP-TO-DATE
BUILD SUCCESSFUL in 3s
1 actionable tasks: 1 up-to-date)";
  const std::vector<std::string_view> filtered = filtered_build_lines(input);
  EXPECT_TRUE(!filtered.empty()) << "Filter must not produce empty output on success";
}

TEST(GradlewCmd, test_build_daemon_lines_stripped) {
  const std::string input = R"(Starting a Gradle Daemon (subsequent builds will be faster)
Daemon will be stopped at the end of the build after running out of JVM memory
> Task :app:assembleDebug
BUILD SUCCESSFUL in 5s)";
  const std::vector<std::string_view> filtered = filtered_build_lines(input);
  EXPECT_FALSE(any_contains(filtered, "Daemon"));
  EXPECT_TRUE(any_contains(filtered, "BUILD SUCCESSFUL"));
}

TEST(GradlewCmd, test_build_scan_url_preserved) {
  const std::string input = R"(> Task :app:assembleDebug
BUILD SUCCESSFUL in 5s
Publishing build scan...
https://gradle.com/s/abc123)";
  const std::vector<std::string_view> filtered = filtered_build_lines(input);
  EXPECT_TRUE(any_contains(filtered, "gradle.com/s/"));
}

// ── TEST FILTER ───────────────────────────────────────────────────────────

TEST(GradlewCmd, test_unit_test_failures_preserved_passes_stripped) {
  // Realistic test run with multi-frame JUnit stack traces
  const std::string input = R"(> Task :app:testDebugUnitTest
com.example.FooTest > test1 PASSED
com.example.FooTest > test2 PASSED
com.example.FooTest > test3 PASSED
com.example.FooTest > test4 PASSED
com.example.FooTest > test5 PASSED
com.example.FooTest > test6 PASSED
com.example.FooTest > test7 PASSED
com.example.FooTest > testBar FAILED
    java.lang.AssertionError: expected:<3> but was:<-1>
        at org.junit.Assert.fail(Assert.java:89)
        at org.junit.Assert.assertEquals(Assert.java:197)
        at com.example.FooTest.testBar(FooTest.kt:25)
com.example.FooTest > testQux PASSED

10 tests completed, 1 failed)";
  const std::string out = filter_test(input);
  EXPECT_TRUE(rtk::str::contains(out, "testBar FAILED")) << "FAILED test must be preserved";
  EXPECT_TRUE(rtk::str::contains(out, "AssertionError")) << "Exception class must be preserved";
  EXPECT_TRUE(rtk::str::contains(out, "FooTest.testBar")) << "User code frame must be preserved";
  EXPECT_FALSE(rtk::str::contains(out, "org.junit.Assert.fail"))
      << "Framework frames must be skipped";
  EXPECT_FALSE(rtk::str::contains(out, "PASSED")) << "PASSED tests must be stripped";
  EXPECT_TRUE(rtk::str::contains(out, "10 tests completed, 1 failed"))
      << "Summary must be preserved";

  const double savings =
      100.0 - (static_cast<double>(count_tokens(out)) / static_cast<double>(count_tokens(input)) *
               100.0);
  EXPECT_TRUE(savings >= 60.0) << fmt::format("Expected ≥60% savings, got {:.1f}%", savings);
}

TEST(GradlewCmd, test_unit_test_skips_framework_frames) {
  const std::string input = R"(com.example.CalcTest > testAdd FAILED
    java.lang.AssertionError: expected:<5> but was:<3>
        at org.junit.Assert.fail(Assert.java:89)
        at org.junit.Assert.assertEquals(Assert.java:197)
        at java.lang.reflect.Method.invoke(Method.java:498)
        at com.example.CalcTest.testAdd(CalcTest.kt:10))";
  const std::string out = filter_test(input);
  EXPECT_TRUE(rtk::str::contains(out, "com.example.CalcTest.testAdd"))
      << "User code frame must be shown";
  EXPECT_FALSE(rtk::str::contains(out, "org.junit.Assert")) << "JUnit frames must be skipped";
  EXPECT_FALSE(rtk::str::contains(out, "java.lang.reflect"))
      << "Reflection frames must be skipped";
}

TEST(GradlewCmd, test_unit_test_gradle_default_no_testlogging) {
  // Gradle default: no per-test lines shown
  const std::string input = R"(> Task :app:testDebugUnitTest

BUILD SUCCESSFUL in 15s
3 actionable tasks: 1 executed, 2 up-to-date)";
  const std::string out = filter_test(input);
  EXPECT_TRUE(rtk::str::contains(out, "BUILD SUCCESSFUL") || rtk::str::contains(out, "ok ✓"))
      << "Must output something on success";
  EXPECT_FALSE(out.empty()) << "must not produce empty output";
}

TEST(GradlewCmd, test_unit_test_report_path_preserved) {
  const std::string input =
      R"(There were failing tests. See the report at: file:///app/build/reports/tests/testDebugUnitTest/index.html
BUILD FAILED in 20s)";
  const std::string out = filter_test(input);
  EXPECT_TRUE(rtk::str::contains(out, "See the report at"));
  EXPECT_TRUE(rtk::str::contains(out, "BUILD FAILED"));
}

TEST(GradlewCmd, test_try_section_stripped_from_test_output) {
  const std::string input = R"(com.example.FooTest > testBar FAILED
    java.lang.AssertionError: expected true

* Try:
> Run with --stacktrace option to get the stack trace.
> Run with --info or --debug option to get more log output.
> Get more help at https://help.gradle.org

BUILD FAILED in 5s)";
  const std::string out = filter_test(input);
  EXPECT_FALSE(rtk::str::contains(out, "Run with --stacktrace"));
  EXPECT_FALSE(rtk::str::contains(out, "Get more help at"));
  EXPECT_TRUE(rtk::str::contains(out, "BUILD FAILED"));
}

// ── CONNECTED TEST FILTER ─────────────────────────────────────────────────

TEST(GradlewCmd, test_connected_strips_device_noise) {
  const std::string input = R"(Starting 3 tests on Pixel_6_API_33(AVD) - 13
INSTRUMENTATION_STATUS: numtests=3
INSTRUMENTATION_STATUS_CODE: 1
com.example.MainActivityTest > exampleTest[Pixel_6_API_33] FAILED
    AssertionError: expected true
INSTRUMENTATION_STATUS_CODE: -2
Tests run: 3, Failures: 1, Errors: 0, Skipped: 0)";
  const std::string out = filter_connected(input);
  EXPECT_TRUE(rtk::str::contains(out, "FAILED")) << "FAILED test must be preserved";
  EXPECT_FALSE(rtk::str::contains(out, "INSTRUMENTATION_STATUS:"))
      << "Instrumentation lines must be stripped";
  EXPECT_FALSE(rtk::str::contains(out, "Starting 3 tests"))
      << "Starting tests line must be stripped";
}

TEST(GradlewCmd, test_connected_no_device_error) {
  const std::string input =
      "com.android.builder.testing.api.DeviceException: No connected devices!";
  const std::string out = filter_connected(input);
  EXPECT_TRUE(rtk::str::contains(out, "No connected devices")) << "Must show actionable error";
}

// ── LINT FILTER ───────────────────────────────────────────────────────────

TEST(GradlewCmd, test_lint_preserves_violations) {
  const std::string input = R"(Wrote HTML report to file:/path/app/build/reports/lint-results-debug.html
src/main/java/com/example/MainActivity.kt:45: Error: Format string invalid [StringFormatInvalid]
  String.format(getString(R.string.no_args), arg)
  ^
0 errors, 4 warnings)";
  const std::string out = filter_lint(input);
  EXPECT_TRUE(rtk::str::contains(out, "StringFormatInvalid")) << "Lint violation must be preserved";
  EXPECT_TRUE(rtk::str::contains(out, "0 errors, 4 warnings")) << "Summary must be preserved";
  EXPECT_FALSE(rtk::str::contains(out, "Wrote HTML report")) << "Report path must be stripped";
}

TEST(GradlewCmd, test_lint_preserves_warnings) {
  const std::string input = R"(src/main/java/com/example/Utils.kt:89: Warning: HardcodedText [HardcodedText]
    return "Hello World"
           ~~~~~~~~~~~~~
src/main/res/layout/activity_main.xml:15: Warning: Missing contentDescription attribute on image [ContentDescription]
    <ImageView
Ran lint on variant debug: 2 warnings)";
  const std::string out = filter_lint(input);
  EXPECT_TRUE(rtk::str::contains(out, "HardcodedText")) << "Warning violation must be preserved";
  EXPECT_TRUE(rtk::str::contains(out, "ContentDescription"))
      << "Warning violation must be preserved";
  EXPECT_TRUE(rtk::str::contains(out, "2 warnings")) << "Summary must be preserved";
}

TEST(GradlewCmd, test_lint_no_violations_success) {
  const std::string input = R"(> Task :app:lint
BUILD SUCCESSFUL in 8s
3 actionable tasks: 1 executed, 2 up-to-date)";
  const std::string out = filter_lint(input);
  EXPECT_FALSE(out.empty()) << "Must produce output on lint success";
  EXPECT_TRUE(rtk::str::contains(out, "BUILD SUCCESSFUL") || rtk::str::contains(out, "ok ✓"))
      << "Must indicate success";
}

// ── FIXTURE-BASED TESTS ──────────────────────────────────────────────────

TEST(GradlewCmd, test_build_fixture_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_build_raw.txt");
  const std::vector<std::string_view> filtered = filtered_build_lines(input);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(join_lines(filtered))) /
                   static_cast<double>(count_tokens(input)) *
               100.0);
  EXPECT_TRUE(savings >= 70.0)
      << fmt::format("Build fixture: expected ≥70% savings, got {:.1f}%", savings);
  EXPECT_FALSE(any_starts_with(filtered, "> Task :"));
}

TEST(GradlewCmd, test_build_failed_fixture_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_build_failed_raw.txt");
  const std::vector<std::string_view> filtered = filtered_build_lines(input);
  EXPECT_TRUE(any_contains(filtered, "BUILD FAILED")) << "BUILD FAILED must be preserved";
  EXPECT_FALSE(any_contains(filtered, "Run with --stacktrace")) << "Try section must be stripped";
}

TEST(GradlewCmd, test_test_fixture_preserves_failures) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_test_raw.txt");
  const std::string out = filter_test(input);
  EXPECT_FALSE(rtk::str::contains(out, "PASSED")) << "PASSED tests must be stripped";
  const double savings =
      100.0 - (static_cast<double>(count_tokens(out)) / static_cast<double>(count_tokens(input)) *
               100.0);
  EXPECT_TRUE(savings >= 60.0)
      << fmt::format("Test fixture: expected ≥60% savings, got {:.1f}%", savings);
}

TEST(GradlewCmd, test_test_failed_fixture_shows_user_code) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_test_failed_raw.txt");
  const std::string out = filter_test(input);
  EXPECT_TRUE(rtk::str::contains(out, "FAILED")) << "FAILED tests must be preserved";
  EXPECT_TRUE(rtk::str::contains(out, "CalculatorTest.testSubtraction") ||
              rtk::str::contains(out, "MainViewModelTest.loadDataError"))
      << "User code frame must be shown";
  EXPECT_TRUE(rtk::str::contains(out, "5 tests completed, 2 failed")) << "Summary must be preserved";
}

TEST(GradlewCmd, test_connected_fixture_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_connected_raw.txt");
  const std::string out = filter_connected(input);
  EXPECT_FALSE(rtk::str::contains(out, "INSTRUMENTATION_STATUS"))
      << "Instrumentation lines must be stripped";
}

TEST(GradlewCmd, test_lint_fixture_token_savings) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_lint_raw.txt");
  const std::string out = filter_lint(input);
  EXPECT_FALSE(rtk::str::contains(out, "Wrote HTML report")) << "Report lines must be stripped";
  const double savings =
      100.0 - (static_cast<double>(count_tokens(out)) / static_cast<double>(count_tokens(input)) *
               100.0);
  EXPECT_TRUE(savings >= 60.0)
      << fmt::format("Lint fixture: expected ≥60% savings, got {:.1f}%", savings);
}

// ── OUTPUT FORMAT TESTS ──────────────────────────────────────────────────

TEST(GradlewCmd, test_build_success_output_format) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_build_raw.txt");
  const std::string output = join_lines(filtered_build_lines(input));
  EXPECT_TRUE(rtk::str::contains(output, "BUILD SUCCESSFUL")) << "should keep BUILD SUCCESSFUL";
  EXPECT_TRUE(rtk::str::contains(output, "actionable tasks"))
      << "should keep actionable tasks line";
  EXPECT_FALSE(rtk::str::contains(output, "> Task :")) << "should strip task progress lines";
}

TEST(GradlewCmd, test_build_failed_output_format) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_build_failed_raw.txt");
  const std::string output = join_lines(filtered_build_lines(input));
  EXPECT_TRUE(rtk::str::contains(output, "BUILD FAILED")) << "should keep BUILD FAILED";
  EXPECT_TRUE(rtk::str::contains(output, "FAILURE:")) << "should keep failure header";
  EXPECT_TRUE(rtk::str::contains(output, "e: ")) << "should keep error lines";
  EXPECT_FALSE(rtk::str::contains(output, "> Task :")) << "should strip task progress lines";
}

TEST(GradlewCmd, test_test_success_output_format) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_test_raw.txt");
  const std::string output = filter_test(input);
  EXPECT_TRUE(rtk::str::contains(output, "tests completed")) << "should keep test summary";
  EXPECT_TRUE(rtk::str::contains(output, "BUILD SUCCESSFUL")) << "should keep BUILD SUCCESSFUL";
  EXPECT_FALSE(rtk::str::contains(output, "PASSED")) << "should strip passing test lines";
}

TEST(GradlewCmd, test_test_failed_output_format) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_test_failed_raw.txt");
  const std::string output = filter_test(input);
  EXPECT_TRUE(rtk::str::contains(output, "FAILED")) << "should keep failed test names";
  EXPECT_TRUE(rtk::str::contains(output, "tests completed")) << "should keep test summary";
  EXPECT_TRUE(rtk::str::contains(output, "BUILD FAILED")) << "should keep BUILD FAILED";
  EXPECT_FALSE(rtk::str::contains(output, "PASSED")) << "should strip passing test lines";
  EXPECT_FALSE(rtk::str::contains(output, "at org.junit.")) << "should strip framework frames";
}

TEST(GradlewCmd, test_connected_output_format) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_connected_raw.txt");
  const std::string output = filter_connected(input);
  EXPECT_TRUE(rtk::str::contains(output, "BUILD SUCCESSFUL")) << "should keep BUILD SUCCESSFUL";
  EXPECT_FALSE(rtk::str::contains(output, "INSTRUMENTATION_STATUS"))
      << "should strip instrumentation noise";
}

TEST(GradlewCmd, test_lint_output_format) {
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_lint_raw.txt");
  const std::string output = filter_lint(input);
  EXPECT_TRUE(rtk::str::contains(output, "Error:")) << "should keep error violations";
  EXPECT_TRUE(rtk::str::contains(output, "Warning:")) << "should keep warning violations";
  EXPECT_TRUE(rtk::str::contains(output, "BUILD FAILED")) << "should keep BUILD FAILED";
  EXPECT_FALSE(rtk::str::contains(output, "Wrote HTML report")) << "should strip report paths";
}

TEST(GradlewCmd, test_lint_preserves_code_context) {
  // Violation on line 1, then snippet + caret + explanation should all be kept
  // (up to 3 context lines, until blank line separator).
  const std::string input = rtk::test::fixture("tests/fixtures/gradlew_lint_raw.txt");
  const std::string output = filter_lint(input);
  EXPECT_TRUE(rtk::str::contains(output, "String.format(getString(R.string.template)"))
      << "code snippet after Android lint error must be preserved";
  EXPECT_TRUE(rtk::str::contains(output, "This format string placeholder index"))
      << "explanation line after caret must be preserved";
  EXPECT_TRUE(rtk::str::contains(output, "return \"Hello World\""))
      << "code snippet after Android lint warning must be preserved";
  EXPECT_TRUE(rtk::str::contains(output, "<ImageView"))
      << "XML snippet after lint warning must be preserved";
}

TEST(GradlewCmd, test_build_filter_keeps_compiler_warnings) {
  const std::string input = R"(> Task :app:compileDebugKotlin
w: /src/Foo.kt: (42, 5): Parameter 'unused' is never used
warning: [options] bootstrap class path not set
Warning: Gradle deprecation detected

BUILD SUCCESSFUL in 4s)";
  const std::string output = join_lines(filtered_build_lines(input));
  EXPECT_TRUE(rtk::str::contains(output, "w: ")) << "kotlinc warnings must be kept";
  EXPECT_TRUE(rtk::str::contains(output, "warning: [options]")) << "javac warnings must be kept";
  EXPECT_TRUE(rtk::str::contains(output, "Warning: Gradle")) << "Gradle warnings must be kept";
  EXPECT_TRUE(rtk::str::contains(output, "BUILD SUCCESSFUL")) << "status must be kept";
  EXPECT_FALSE(rtk::str::contains(output, "> Task :")) << "task progress must be stripped";
}

// ── CHECK (BUILD FILTER ON MIXED OUTPUT) ────────────────────────────────

TEST(GradlewCmd, test_build_filter_strips_configure_and_dokka_noise) {
  const std::string input = R"(Calculating task graph as no cached configuration is available for tasks: check

> Configure project :core
class org.jetbrains.dokka.gradle.adapters.AndroidExtensionWrapper could not get Android Extension for project :core
[android-junit5]: Cannot configure Jacoco for this project

> Task :core:preBuild UP-TO-DATE
> Task :core:preDebugBuild UP-TO-DATE
> Task :core:compileDebugKotlin UP-TO-DATE
> Task :samplev2:lintDebug FAILED
Lint found 8 errors, 21 warnings. First failure:

/src/LogsScreen.kt:50: Error: Field requires API level 26 [NewApi]
    val uiState = viewModel.uiState.collectAsState()

[Incubating] Problems report is available at: file:///build/reports/problems.html

Deprecated Gradle features were used in this build, making it incompatible with Gradle 10.

You can use '--warning-mode all' to show the individual deprecation warnings.
388 actionable tasks: 97 executed

FAILURE: Build failed with an exception.

* What went wrong:
Execution failed for task ':samplev2:lintDebug'.

* Try:
> Run with --stacktrace option to get the stack trace.

BUILD FAILED in 3s)";

  const std::string out = join_lines(filtered_build_lines(input));

  // Must keep
  EXPECT_TRUE(rtk::str::contains(out, "BUILD FAILED")) << "BUILD FAILED must be preserved";
  EXPECT_TRUE(rtk::str::contains(out, "FAILURE:")) << "FAILURE line must be preserved";
  EXPECT_TRUE(rtk::str::contains(out, "Execution failed"))
      << "Execution failed must be preserved";
  EXPECT_TRUE(rtk::str::contains(out, "Lint found 8 error")) << "Lint summary must be preserved";
  EXPECT_TRUE(rtk::str::contains(out, "Error: Field requires")) << "Lint error must be preserved";

  // Must strip
  EXPECT_FALSE(rtk::str::contains(out, "Configure project")) << "Configure lines must be stripped";
  EXPECT_FALSE(rtk::str::contains(out, "dokka")) << "Dokka warnings must be stripped";
  EXPECT_FALSE(rtk::str::contains(out, "android-junit5")) << "Plugin warnings must be stripped";
  EXPECT_FALSE(rtk::str::contains(out, "> Task :")) << "Task lines must be stripped";
  EXPECT_FALSE(rtk::str::contains(out, "Incubating")) << "Incubating must be stripped";
  EXPECT_FALSE(rtk::str::contains(out, "Deprecated Gradle")) << "Deprecated must be stripped";
  EXPECT_FALSE(rtk::str::contains(out, "Run with --stacktrace")) << "Try section must be stripped";

  const double savings =
      100.0 - (static_cast<double>(count_tokens(out)) / static_cast<double>(count_tokens(input)) *
               100.0);
  EXPECT_TRUE(savings >= 60.0) << fmt::format("Expected ≥60% savings, got {:.1f}%", savings);
}

// ── DEPENDENCIES FILTER ─────────────────────────────────────────────────

TEST(GradlewCmd, test_dependencies_filter_extracts_top_level) {
  const std::string input = R"(> Task :app:dependencies

------------------------------------------------------------
Project ':app'
------------------------------------------------------------

implementation - Implementation dependencies for the 'main' feature.
+--- org.jetbrains.kotlin:kotlin-stdlib:1.9.22
+--- androidx.core:core-ktx:1.12.0
+--- androidx.appcompat:appcompat:1.6.1
|    +--- androidx.annotation:annotation:1.3.0
|    +--- androidx.core:core:1.9.0
|    \--- androidx.cursoradapter:cursoradapter:1.0.0
+--- com.google.android.material:material:1.11.0
|    +--- androidx.annotation:annotation:1.2.0
|    +--- androidx.appcompat:appcompat:1.1.0
|    \--- androidx.recyclerview:recyclerview:1.0.0
\--- com.squareup.retrofit2:retrofit:2.9.0
     +--- com.squareup.okhttp3:okhttp:3.14.9
     \--- com.squareup.okio:okio:1.17.2

testImplementation - Test dependencies for the 'main' feature.
+--- junit:junit:4.13.2
\--- org.mockito:mockito-core:5.8.0

BUILD SUCCESSFUL in 2s
1 actionable tasks: 1 executed)";

  const std::string out = filter_dependencies(input);
  EXPECT_TRUE(rtk::str::contains(out, "implementation (5):"))
      << fmt::format("Must show config with count: {}", out);
  EXPECT_TRUE(rtk::str::contains(out, "testImplementation (2):"))
      << fmt::format("Must show test config: {}", out);
  EXPECT_TRUE(rtk::str::contains(out, "kotlin-stdlib"))
      << fmt::format("Must show top-level dep: {}", out);
  // Should NOT contain transitive deps
  EXPECT_FALSE(rtk::str::contains(out, "cursoradapter"))
      << fmt::format("Transitive deps must be stripped: {}", out);

  const double savings =
      100.0 - (static_cast<double>(count_tokens(out)) / static_cast<double>(count_tokens(input)) *
               100.0);
  EXPECT_TRUE(savings >= 60.0) << fmt::format("Expected ≥60% savings, got {:.1f}%", savings);
}

TEST(GradlewCmd, test_dependencies_filter_empty) {
  EXPECT_EQ(filter_dependencies(""), "");
}

TEST(GradlewCmd, test_dependencies_filter_no_deps) {
  const std::string input = R"(> Task :app:dependencies
No dependencies

BUILD SUCCESSFUL in 1s)";
  const std::string out = filter_dependencies(input);
  EXPECT_TRUE(rtk::str::contains(out, "ok")) << fmt::format("Must show success: {}", out);
}

// ── EDGE CASES ────────────────────────────────────────────────────────────

TEST(GradlewCmd, test_filter_empty_input) {
  EXPECT_EQ(filter_test(""), "");
  EXPECT_EQ(filter_connected(""), "");
  EXPECT_EQ(filter_lint(""), "");
  EXPECT_EQ(filter_dependencies(""), "");
}

TEST(GradlewCmd, test_build_filter_empty_line_preserved) {
  // Blank lines that separate error sections should be preserved
  EXPECT_TRUE(filter_build_line("")) << "empty line must pass through";
  EXPECT_TRUE(filter_build_line("   ")) << "whitespace-only line must pass through";
}

TEST(GradlewCmd, test_verbose_flag_detection) {
  // Verify that verbose flags are detected correctly
  const std::vector<std::string> stacktrace_args = {"assembleDebug", "--stacktrace"};
  EXPECT_TRUE(std::any_of(stacktrace_args.begin(), stacktrace_args.end(),
                          [](const std::string& a) {
                            return a == "--stacktrace" || a == "--info" || a == "--debug" ||
                                   a == "--full-stacktrace";
                          }));

  const std::vector<std::string> info_args = {"testDebugUnitTest", "--info"};
  EXPECT_TRUE(std::any_of(info_args.begin(), info_args.end(), [](const std::string& a) {
    return a == "--stacktrace" || a == "--info" || a == "--debug" || a == "--full-stacktrace";
  }));
}

TEST(GradlewCmd, test_build_token_savings) {
  const std::string input = R"(Starting a Gradle Daemon (subsequent builds will be faster)
> Configure project :app
> Task :app:preBuild UP-TO-DATE
> Task :app:generateDebugBuildConfig UP-TO-DATE
> Task :app:generateDebugResValues UP-TO-DATE
> Task :app:generateDebugResources UP-TO-DATE
> Task :app:mergeDebugResources UP-TO-DATE
> Task :app:processDebugManifest UP-TO-DATE
> Task :app:compileDebugKotlin UP-TO-DATE
> Task :app:compileDebugJavaWithJavac UP-TO-DATE
> Task :app:compileDebugSources UP-TO-DATE
> Task :app:mergeDebugShaders UP-TO-DATE
> Task :app:compileDebugShaders UP-TO-DATE
> Task :app:generateDebugAssets UP-TO-DATE
> Task :app:mergeDebugAssets UP-TO-DATE
> Task :app:mergeDebugJniLibFolders UP-TO-DATE
> Task :app:validateSigningDebug UP-TO-DATE
> Task :app:packageDebug UP-TO-DATE
> Task :app:assembleDebug UP-TO-DATE

BUILD SUCCESSFUL in 3s
18 actionable tasks: 18 up-to-date)";

  const std::vector<std::string_view> filtered = filtered_build_lines(input);
  const double token_savings =
      100.0 - (static_cast<double>(count_tokens(join_lines(filtered))) /
                   static_cast<double>(count_tokens(input)) *
               100.0);
  EXPECT_TRUE(token_savings >= 70.0)
      << fmt::format("Expected ≥70% token savings, got {:.1f}%", token_savings);
}

TEST(GradlewCmd, test_is_framework_frame) {
  EXPECT_TRUE(is_framework_frame("at org.junit.Assert.fail(Assert.java:89)"));
  EXPECT_TRUE(is_framework_frame("at junit.framework.Assert.fail(Assert.java:50)"));
  EXPECT_TRUE(is_framework_frame("at java.lang.reflect.Method.invoke(Method.java:498)"));
  EXPECT_TRUE(is_framework_frame(
      "at org.gradle.api.internal.tasks.testing.SuiteTestClassProcessor.processTestClass("
      "SuiteTestClassProcessor.java:51)"));
  EXPECT_FALSE(is_framework_frame("at com.example.FooTest.testBar(FooTest.kt:25)"));
  EXPECT_FALSE(is_framework_frame("at com.example.MyApp.doSomething(MyApp.java:100)"));
}

}  // namespace
}  // namespace rtk::cmds::jvm::gradlew_cmd
