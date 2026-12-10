#include "cmds/dotnet/binlog.hpp"

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "support/fixture.hpp"

#include <gtest/gtest.h>

#include <zlib.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rtk::cmds::dotnet::binlog {
namespace {

void write_7bit_i32(std::string& buf, int32_t value) {
  uint32_t v = static_cast<uint32_t>(value);
  while (v >= 0x80) {
    buf.push_back(static_cast<char>((v & 0x7F) | 0x80));
    v >>= 7;
  }
  buf.push_back(static_cast<char>(v));
}

void write_dotnet_string(std::string& buf, std::string_view value) {
  write_7bit_i32(buf, static_cast<int32_t>(value.size()));
  buf.append(value);
}

void write_event_record(std::string& target, int32_t kind, std::string_view payload) {
  write_7bit_i32(target, kind);
  write_7bit_i32(target, static_cast<int32_t>(payload.size()));
  target.append(payload);
}

std::string gzip_for_test(std::string_view data) {
  z_stream stream{};
  if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK) {
    rtk::panic("deflateInit2");
  }
  struct End {
    z_stream* stream;
    ~End() { deflateEnd(stream); }
  } end{&stream};

  std::string out;
  char buffer[16384];
  size_t fed = 0;
  while (true) {
    if (stream.avail_in == 0 && fed < data.size()) {
      const size_t chunk = std::min<size_t>(data.size() - fed, 0xffffffffu);
      stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data() + fed));
      stream.avail_in = static_cast<uInt>(chunk);
      fed += chunk;
    }
    stream.next_out = reinterpret_cast<Bytef*>(buffer);
    stream.avail_out = sizeof buffer;
    const int code = deflate(&stream, Z_FINISH);
    if (code == Z_STREAM_ERROR) rtk::panic("deflate");
    out.append(buffer, sizeof buffer - stream.avail_out);
    if (code == Z_STREAM_END) break;
  }
  return out;
}

std::string build_minimal_binlog(std::string_view records) {
  std::string plain;
  const auto le32 = [&plain](int32_t value) {
    for (int index = 0; index < 4; index++) {
      plain.push_back(static_cast<char>((static_cast<uint32_t>(value) >> (8 * index)) & 0xFF));
    }
  };
  le32(25);
  le32(18);
  plain.append(records);
  // `GzEncoder::new(Vec::new(), Compression::default())`: zlib's default level, gzip
  // wrapper, which is what `flate2` writes too.
  return gzip_for_test(plain);
}

TEST(binlog, test_scrub_sensitive_env_vars_masks_values) {
  const std::string input = "PATH=/usr/local/bin HOME: /Users/daniel GITHUB_TOKEN=ghp_123";
  const std::string scrubbed = scrub_sensitive_env_vars(input);

  EXPECT_TRUE(rtk::str::contains(scrubbed, "PATH=[REDACTED]"));
  EXPECT_TRUE(rtk::str::contains(scrubbed, "HOME: [REDACTED]"));
  EXPECT_TRUE(rtk::str::contains(scrubbed, "GITHUB_TOKEN=[REDACTED]"));
  EXPECT_FALSE(rtk::str::contains(scrubbed, "/usr/local/bin"));
  EXPECT_FALSE(rtk::str::contains(scrubbed, "ghp_123"));
}

TEST(binlog, test_scrub_sensitive_env_vars_masks_token_and_connection_values) {
  const std::string input =
      "GH_TOKEN=ghs_abc AWS_SESSION_TOKEN=aws_xyz CONNECTION_STRING=Server=localhost";
  const std::string scrubbed = scrub_sensitive_env_vars(input);

  EXPECT_TRUE(rtk::str::contains(scrubbed, "GH_TOKEN=[REDACTED]"));
  EXPECT_TRUE(rtk::str::contains(scrubbed, "AWS_SESSION_TOKEN=[REDACTED]"));
  EXPECT_TRUE(rtk::str::contains(scrubbed, "CONNECTION_STRING=[REDACTED]"));
  EXPECT_FALSE(rtk::str::contains(scrubbed, "ghs_abc"));
  EXPECT_FALSE(rtk::str::contains(scrubbed, "aws_xyz"));
  EXPECT_FALSE(rtk::str::contains(scrubbed, "Server=localhost"));
}

TEST(binlog, test_parse_build_from_text_extracts_issues) {
  const std::string input = R"(
Build FAILED.
src/Program.cs(42,15): error CS0103: The name 'foo' does not exist
src/Program.cs(25,10): warning CS0219: Variable 'x' is assigned but never used
    1 Warning(s)
    1 Error(s)
Time Elapsed 00:00:03.45
)";

  const BuildSummary summary = parse_build_from_text(input);
  EXPECT_FALSE(summary.succeeded);
  EXPECT_EQ(summary.errors.size(), 1u);
  EXPECT_EQ(summary.warnings.size(), 1u);
  EXPECT_EQ(summary.errors[0].code, "CS0103");
  EXPECT_EQ(summary.warnings[0].code, "CS0219");
  EXPECT_EQ(summary.duration_text, std::optional<std::string>("00:00:03.45"));
}

TEST(binlog, test_parse_build_from_text_extracts_warning_without_code) {
  const std::string input = R"(
/Users/dev/sdk/Microsoft.TestPlatform.targets(48,5): warning
Build succeeded with 1 warning(s) in 0.5s
)";

  const BuildSummary summary = parse_build_from_text(input);
  EXPECT_EQ(summary.warnings.size(), 1u);
  EXPECT_EQ(summary.warnings[0].file, "/Users/dev/sdk/Microsoft.TestPlatform.targets");
  EXPECT_EQ(summary.warnings[0].code, "");
}

TEST(binlog, test_parse_build_from_text_extracts_inline_warning_counts) {
  const std::string input = R"(
Build failed with 1 error(s) and 4 warning(s) in 4.7s
)";

  const BuildSummary summary = parse_build_from_text(input);
  EXPECT_EQ(summary.errors.size(), 1u);
  EXPECT_EQ(summary.warnings.size(), 4u);
}

TEST(binlog, test_parse_build_from_text_extracts_msbuild_global_error) {
  const std::string input = R"(
MSBUILD : error MSB1009: Project file does not exist.
Switch: /tmp/nonexistent.csproj
)";

  const BuildSummary summary = parse_build_from_text(input);
  EXPECT_EQ(summary.errors.size(), 1u);
  EXPECT_EQ(summary.errors[0].code, "MSB1009");
  EXPECT_EQ(summary.errors[0].file, "MSBUILD");
  EXPECT_TRUE(rtk::str::contains(summary.errors[0].message, "Project file does not exist"));
}

TEST(binlog, test_parse_test_from_text_extracts_failure_summary) {
  const std::string input = R"(
Failed!  - Failed:     2, Passed:   245, Skipped:     0, Total:   247, Duration: 1 s
  Failed MyApp.Tests.UnitTests.CalculatorTests.Add_ShouldReturnSum [5 ms]
  Error Message:
   Assert.Equal() Failure: Expected 5, Actual 4

  Failed MyApp.Tests.IntegrationTests.DatabaseTests.CanConnect [20 ms]
  Error Message:
   System.InvalidOperationException: Connection refused
)";

  const TestSummary summary = parse_test_from_text(input);
  EXPECT_EQ(summary.passed, 245u);
  EXPECT_EQ(summary.failed, 2u);
  EXPECT_EQ(summary.total, 247u);
  EXPECT_EQ(summary.failed_tests.size(), 2u);
  EXPECT_TRUE(rtk::str::contains(summary.failed_tests[0].name,
                                "CalculatorTests.Add_ShouldReturnSum"));
}

TEST(binlog, test_parse_test_from_text_keeps_multiline_failure_details) {
  const std::string input = R"(
Failed!  - Failed:     1, Passed:   10, Skipped:     0, Total:   11, Duration: 1 s
  Failed MyApp.Tests.SampleTests.ShouldFail [5 ms]
  Error Message:
   Assert.That(messageInstance, Is.Null)
   Expected: null
   But was:  <MyApp.Tests.SampleTests+Impl>

   Stack Trace:
      at MyApp.Tests.SampleTests.ShouldFail() in /repo/SampleTests.cs:line 42
)";

  const TestSummary summary = parse_test_from_text(input);
  EXPECT_EQ(summary.failed, 1u);
  EXPECT_EQ(summary.failed_tests.size(), 1u);
  const std::string details = rtk::str::join(summary.failed_tests[0].details, "\n");
  EXPECT_TRUE(rtk::str::contains(details, "Expected: null"));
  EXPECT_TRUE(rtk::str::contains(details, "But was:"));
  EXPECT_TRUE(rtk::str::contains(details, "Stack Trace:"));
}

TEST(binlog, test_parse_test_from_text_ignores_non_test_failed_prefix_lines) {
  const std::string input = R"(
Passed!  - Failed:     0, Passed:   940, Skipped:     7, Total:   947, Duration: 1 s
  Failed to load prune package data from PrunePackageData folder, loading from targeting packs instead
)";

  const TestSummary summary = parse_test_from_text(input);
  EXPECT_EQ(summary.failed, 0u);
  EXPECT_TRUE(summary.failed_tests.empty());
}

TEST(binlog, test_parse_test_from_text_aggregates_multiple_project_summaries) {
  const std::string input = R"(
Passed!  - Failed:     0, Passed:   914, Skipped:     7, Total:   921, Duration: 00:00:08.20
Failed!  - Failed:     1, Passed:    26, Skipped:     0, Total:    27, Duration: 00:00:00.54
Time Elapsed 00:00:12.34
)";

  const TestSummary summary = parse_test_from_text(input);
  EXPECT_EQ(summary.passed, 940u);
  EXPECT_EQ(summary.failed, 1u);
  EXPECT_EQ(summary.skipped, 7u);
  EXPECT_EQ(summary.total, 948u);
  EXPECT_EQ(summary.duration_text, std::optional<std::string>("00:00:12.34"));
}

TEST(binlog, test_parse_test_from_text_counts_distinct_projects_despite_warnings) {
  // Hand-written after the `dotnet test` shape (.NET 10): two test projects, each named by
  // two restore warnings (NU1900). The warnings name the .csproj, but each project is ONE project
  // (#4844) — the count must not grow with every line that mentions the path.
  const std::string input = R"(
/work/A.Tests.csproj : warning NU1900: Unable to find package 'Coverlet.Collector'. No sets of versions.
/work/A.Tests.csproj : warning NU1900: Unable to find package 'Microsoft.NET.Test.Sdk'. No sets of versions.
  Test run for /work/A.Tests/bin/Debug/A.Tests.dll (.NETCoreApp,Version=v10.0)
  Passed A.Tests.Tests.SaysHello [1 ms]
/work/B.Tests.csproj : warning NU1900: Unable to find package 'Coverlet.Collector'. No sets of versions.
/work/B.Tests.csproj : warning NU1900: Unable to find package 'Microsoft.NET.Test.Sdk'. No sets of versions.
  Test run for /work/B.Tests/bin/Debug/B.Tests.dll (.NETCoreApp,Version=v10.0)
  Passed B.Tests.Tests.SaysBye [2 ms]
Passed! - Failed:     0, Passed:     2, Skipped:     0, Total:     2, Duration: 1 ms - A.Tests.dll
Passed! - Failed:     0, Passed:     1, Skipped:     0, Total:     1, Duration: 1 ms - B.Tests.dll
)";

  const TestSummary summary = parse_test_from_text(input);

  EXPECT_EQ(summary.passed, 3u);
  EXPECT_EQ(summary.failed, 0u);
  EXPECT_EQ(summary.project_count, 2u)
      << "a warning naming a project must not inflate the project count";
}

TEST(binlog, test_parse_test_from_text_counts_test_projects_not_referenced_libraries) {
  // `dotnet test -v q` (.NET 10.0.400) on a solution with two test projects and a library
  // they reference: restore warnings name all three .csproj files, but only the two test
  // projects run, so the count comes from the `Test run for` lines.
  const std::string input = rtk::test::fixture("tests/fixtures/dotnet/test_library_restore_warnings.txt");

  const TestSummary summary = parse_test_from_text(input);

  EXPECT_EQ(summary.passed, 3u);
  EXPECT_EQ(summary.project_count, 2u)
      << "a referenced library named by restore warnings is not a test project";
}

TEST(binlog, test_parse_test_from_text_counts_distinct_projects_across_restore_and_warning_lines) {
  // Real `dotnet build` output on a fresh restore of a 3-project solution with NU1900 audit
  // warnings: every project is named by a `Restored <csproj>` line AND by warning lines. The
  // fallback counts DISTINCT project paths (#4844; the keying #4846 uses).
  const std::string input =
      rtk::test::fixture("tests/fixtures/dotnet/fresh_restore_nu1900_warnings.txt");
  const TestSummary summary = parse_test_from_text(input);
  EXPECT_EQ(summary.project_count, 3u);
}

TEST(binlog, test_parse_test_from_text_counts_distinct_csprojs_without_run_lines) {
  // Output without `Test run for` lines counts the distinct lines naming a .csproj, so a
  // project named twice is one project.
  const std::string input = R"(
/work/A.Tests.csproj : warning NU1900: Unable to find package 'Coverlet.Collector'. No sets of versions.
/work/A.Tests.csproj : warning NU1900: Unable to find package 'Microsoft.NET.Test.Sdk'. No sets of versions.
/work/B.Tests.csproj : warning NU1900: Unable to find package 'Coverlet.Collector'. No sets of versions.
)";

  const TestSummary summary = parse_test_from_text(input);

  EXPECT_EQ(summary.project_count, 2u) << "repeat mentions of one project must not inflate the count";
}

TEST(binlog, test_parse_test_from_text_prefers_test_summary_duration_and_counts) {
  const std::string input = R"(
Failed!  - Failed:     1, Passed:   940, Skipped:     7, Total:   948, Duration: 1 s
Test summary: total: 949, failed: 1, succeeded: 940, skipped: 7, duration: 2.7s
Build failed with 1 error(s) and 4 warning(s) in 6.0s
)";

  const TestSummary summary = parse_test_from_text(input);
  EXPECT_EQ(summary.passed, 940u);
  EXPECT_EQ(summary.failed, 1u);
  EXPECT_EQ(summary.skipped, 7u);
  EXPECT_EQ(summary.total, 949u);
  EXPECT_EQ(summary.duration_text, std::optional<std::string>("2.7s"));
}

TEST(binlog, test_parse_restore_from_text_extracts_project_count) {
  const std::string input = R"(
  Restored /tmp/App/App.csproj (in 1.1 sec).
  Restored /tmp/App.Tests/App.Tests.csproj (in 1.2 sec).
)";

  const RestoreSummary summary = parse_restore_from_text(input);
  EXPECT_EQ(summary.restored_projects, 2u);
  EXPECT_EQ(summary.errors, 0u);
}

TEST(binlog, test_parse_restore_from_text_extracts_nuget_error_diagnostic) {
  const std::string input = R"(
/Users/dev/src/App/App.csproj : error NU1101: Unable to find package Foo.Bar. No packages exist with this id in source(s): nuget.org

Restore failed with 1 error(s) in 1.0s
)";

  const RestoreSummary summary = parse_restore_from_text(input);
  EXPECT_EQ(summary.errors, 1u);
  EXPECT_EQ(summary.warnings, 0u);
}

TEST(binlog, test_parse_restore_issues_ignores_summary_warning_error_counts) {
  const std::string input = R"(
  0 Warning(s)
  1 Error(s)

  Time Elapsed 00:00:01.23
)";

  const auto [errors, warnings] = parse_restore_issues_from_text(input);
  EXPECT_EQ(errors.size(), 0u);
  EXPECT_EQ(warnings.size(), 0u);
}

TEST(binlog, test_parse_build_fails_when_binlog_is_unparseable) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path binlog_path = temp_dir.path().join(rtk::Path("build.binlog"));
  const char bytes[] = {0x1f, char(0x8b), char(0x08), 0x00, 0x00, 0x00};
  rtk::fs::write(binlog_path, std::string_view(bytes, sizeof bytes)).expect("write binary file");

  const rtk::Result<BuildSummary> result = parse_build(binlog_path);
  ASSERT_TRUE(result.is_err());
  EXPECT_TRUE(rtk::str::contains(result.error().to_string(), "Failed to parse binlog"))
      << "unexpected error: " << result.error().to_string();
}

TEST(binlog, test_parse_build_fails_when_binlog_missing) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path binlog_path = temp_dir.path().join(rtk::Path("build.binlog"));

  const rtk::Result<BuildSummary> result = parse_build(binlog_path);
  ASSERT_TRUE(result.is_err());
  EXPECT_TRUE(rtk::str::contains(result.error().to_string(), "Failed to parse binlog"))
      << "unexpected error: " << result.error().to_string();
}

TEST(binlog, test_parse_build_reads_structured_events) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path binlog_path = temp_dir.path().join(rtk::Path("build.binlog"));

  std::string records;

  // String records (index starts at 10)
  write_7bit_i32(records, detail::RECORD_STRING);
  write_dotnet_string(records, "Build started");  // 10
  write_7bit_i32(records, detail::RECORD_STRING);
  write_dotnet_string(records, "Build finished");  // 11
  write_7bit_i32(records, detail::RECORD_STRING);
  write_dotnet_string(records, "src/App.csproj");  // 12
  write_7bit_i32(records, detail::RECORD_STRING);
  write_dotnet_string(records, "The name 'foo' does not exist");  // 13
  write_7bit_i32(records, detail::RECORD_STRING);
  write_dotnet_string(records, "CS0103");  // 14
  write_7bit_i32(records, detail::RECORD_STRING);
  write_dotnet_string(records, "src/Program.cs");  // 15

  // BuildStarted (message + timestamp)
  std::string build_started;
  write_7bit_i32(build_started, detail::FLAG_MESSAGE | detail::FLAG_TIMESTAMP);
  write_7bit_i32(build_started, 10);
  for (int index = 0; index < 8; index++) {
    build_started.push_back(static_cast<char>(
        (static_cast<uint64_t>(1'000'000'000ll) >> (8 * index)) & 0xFF));
  }
  write_7bit_i32(build_started, 1);
  write_event_record(records, detail::RECORD_BUILD_STARTED, build_started);

  // ProjectFinished
  std::string project_finished;
  write_7bit_i32(project_finished, 0);
  write_7bit_i32(project_finished, 12);
  project_finished.push_back(1);
  write_event_record(records, detail::RECORD_PROJECT_FINISHED, project_finished);

  // Error event
  std::string error_event;
  write_7bit_i32(error_event, detail::FLAG_MESSAGE);
  write_7bit_i32(error_event, 13);
  write_7bit_i32(error_event, 0);   // subcategory
  write_7bit_i32(error_event, 14);  // code
  write_7bit_i32(error_event, 15);  // file
  write_7bit_i32(error_event, 0);   // project file
  write_7bit_i32(error_event, 42);
  write_7bit_i32(error_event, 10);
  write_7bit_i32(error_event, 42);
  write_7bit_i32(error_event, 10);
  write_event_record(records, detail::RECORD_ERROR, error_event);

  // BuildFinished (message + timestamp + succeeded)
  std::string build_finished;
  write_7bit_i32(build_finished, detail::FLAG_MESSAGE | detail::FLAG_TIMESTAMP);
  write_7bit_i32(build_finished, 11);
  for (int index = 0; index < 8; index++) {
    build_finished.push_back(static_cast<char>(
        (static_cast<uint64_t>(1'010'000'000ll) >> (8 * index)) & 0xFF));
  }
  write_7bit_i32(build_finished, 1);
  build_finished.push_back(1);
  write_event_record(records, detail::RECORD_BUILD_FINISHED, build_finished);

  write_7bit_i32(records, detail::RECORD_END_OF_FILE);

  const std::string binlog_bytes = build_minimal_binlog(records);
  rtk::fs::write(binlog_path, binlog_bytes).expect("write binlog");

  const BuildSummary summary = parse_build(binlog_path).expect("parse should succeed");
  EXPECT_TRUE(summary.succeeded);
  EXPECT_EQ(summary.project_count, 1u);
  EXPECT_EQ(summary.errors.size(), 1u);
  EXPECT_EQ(summary.errors[0].code, "CS0103");
  EXPECT_EQ(summary.duration_text, std::optional<std::string>("00:00:01.00"));
}

TEST(binlog, test_parse_test_reads_message_events) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path binlog_path = temp_dir.path().join(rtk::Path("test.binlog"));

  std::string records;
  write_7bit_i32(records, detail::RECORD_STRING);
  write_dotnet_string(
      records,
      "Failed!  - Failed:     1, Passed:     2, Skipped:     0, Total:     3, Duration: 1 s");  // 10

  std::string message_event;
  write_7bit_i32(message_event, detail::FLAG_MESSAGE | detail::FLAG_IMPORTANCE);
  write_7bit_i32(message_event, 10);
  write_7bit_i32(message_event, 1);
  write_event_record(records, detail::RECORD_MESSAGE, message_event);

  write_7bit_i32(records, detail::RECORD_END_OF_FILE);
  const std::string binlog_bytes = build_minimal_binlog(records);
  rtk::fs::write(binlog_path, binlog_bytes).expect("write binlog");

  const TestSummary summary = parse_test(binlog_path).expect("parse should succeed");
  EXPECT_EQ(summary.failed, 1u);
  EXPECT_EQ(summary.passed, 2u);
  EXPECT_EQ(summary.total, 3u);
}

TEST(binlog, test_parse_test_fails_when_binlog_missing) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path binlog_path = temp_dir.path().join(rtk::Path("test.binlog"));

  const rtk::Result<TestSummary> result = parse_test(binlog_path);
  ASSERT_TRUE(result.is_err());
  EXPECT_TRUE(rtk::str::contains(result.error().to_string(), "Failed to parse binlog"))
      << "unexpected error: " << result.error().to_string();
}

TEST(binlog, test_parse_restore_fails_when_binlog_missing) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path binlog_path = temp_dir.path().join(rtk::Path("restore.binlog"));

  const rtk::Result<RestoreSummary> result = parse_restore(binlog_path);
  ASSERT_TRUE(result.is_err());
  EXPECT_TRUE(rtk::str::contains(result.error().to_string(), "Failed to parse binlog"))
      << "unexpected error: " << result.error().to_string();
}

TEST(binlog, test_parse_build_from_fixture_text) {
  const std::string input = rtk::test::fixture("tests/fixtures/dotnet/build_failed.txt");
  const BuildSummary summary = parse_build_from_text(input);

  EXPECT_EQ(summary.errors.size(), 1u);
  EXPECT_EQ(summary.errors[0].code, "CS1525");
  EXPECT_EQ(summary.duration_text, std::optional<std::string>("00:00:00.76"));
}

TEST(binlog, test_parse_build_from_text_counts_each_restored_project_once) {
  // `dotnet build -bl:<path>` (.NET 10.0.400) after a fresh restore of a library and two test
  // projects, all three with NuGet audit warnings: each project is named by one
  // `Restored <csproj>` line and by its warning lines, and counts once.
  const std::string input =
      rtk::test::fixture("tests/fixtures/dotnet/build_fresh_restore_all_projects_warn.txt");

  const BuildSummary summary = parse_build_from_text(input);

  EXPECT_EQ(summary.project_count, 3u);
}

TEST(binlog, test_parse_build_sets_project_count_floor) {
  const std::string input = R"(
RtkDotnetSmoke -> /tmp/RtkDotnetSmoke.dll

Build succeeded.
    0 Warning(s)
    0 Error(s)

Time Elapsed 00:00:00.12
)";

  const BuildSummary summary = parse_build_from_text(input);
  EXPECT_EQ(summary.project_count, 1u);
  EXPECT_TRUE(summary.succeeded);
}

TEST(binlog, test_parse_build_does_not_infer_binary_errors_on_successful_build) {
  const std::string input =
      "\x0bInvalid expression term ';'\x18\x06" "CS1525\x18%/tmp/App/Broken.cs\x09\nBuild "
      "succeeded.\n    0 Warning(s)\n    0 Error(s)\n";

  const BuildSummary summary = parse_build_from_text(input);
  EXPECT_TRUE(summary.succeeded);
  EXPECT_TRUE(summary.errors.empty());
}

TEST(binlog, test_parse_test_from_fixture_text) {
  const std::string input = rtk::test::fixture("tests/fixtures/dotnet/test_failed.txt");
  const TestSummary summary = parse_test_from_text(input);

  EXPECT_EQ(summary.failed, 1u);
  EXPECT_EQ(summary.passed, 0u);
  EXPECT_EQ(summary.total, 1u);
  EXPECT_EQ(summary.failed_tests.size(), 1u);
  EXPECT_TRUE(rtk::str::contains(summary.failed_tests[0].name, "RtkDotnetSmoke.UnitTest1.Test1"));
}

TEST(binlog, test_extract_binary_like_issues_recovers_code_message_and_path) {
  const std::string noisy =
      "\x0bInvalid expression term ';'\x18\x06" "CS1525\x18%/tmp/RtkDotnetSmoke/Broken.cs\x09";
  const std::vector<BinlogIssue> issues = detail::extract_binary_like_issues(noisy);

  ASSERT_EQ(issues.size(), 1u);
  EXPECT_EQ(issues[0].code, "CS1525");
  EXPECT_EQ(issues[0].file, "/tmp/RtkDotnetSmoke/Broken.cs");
  EXPECT_TRUE(rtk::str::contains(issues[0].message, "Invalid expression term"));
}

TEST(binlog, test_is_likely_diagnostic_code_filters_framework_monikers) {
  EXPECT_TRUE(detail::is_likely_diagnostic_code("CS1525"));
  EXPECT_TRUE(detail::is_likely_diagnostic_code("MSB4018"));
  EXPECT_FALSE(detail::is_likely_diagnostic_code("NET451"));
  EXPECT_FALSE(detail::is_likely_diagnostic_code("NET10"));
}

TEST(binlog, test_select_best_issues_prefers_fallback_when_primary_loses_context) {
  const std::vector<BinlogIssue> primary = {BinlogIssue{
      std::string(),
      "CS1525",
      51,
      1,
      "Invalid expression term ';'",
  }};

  const std::vector<BinlogIssue> fallback = {BinlogIssue{
      "CS1525",
      "/Users/dev/project/src/NServiceBus.Core/Class1.cs",
      1,
      9,
      "Invalid expression term ';'",
  }};

  const std::vector<BinlogIssue> selected = detail::select_best_issues(primary, fallback);
  EXPECT_EQ(selected, fallback);
}

TEST(binlog, test_select_best_issues_keeps_primary_when_context_is_good) {
  const std::vector<BinlogIssue> primary = {BinlogIssue{
      "CS0103",
      "src/Program.cs",
      42,
      15,
      "The name 'foo' does not exist",
  }};

  const std::vector<BinlogIssue> fallback = {BinlogIssue{
      "CS0103",
      std::string(),
      0,
      0,
      "Build error #1 (details omitted)",
  }};

  const std::vector<BinlogIssue> selected = detail::select_best_issues(primary, fallback);
  EXPECT_EQ(selected, primary);
}

}  // namespace
}  // namespace rtk::cmds::dotnet::binlog
