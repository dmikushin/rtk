#include "cmds/dotnet/dotnet_trx.hpp"

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/test_isolation.hpp"

#include <gtest/gtest.h>

#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>
#include <string>
#include <vector>

namespace rtk::cmds::dotnet::dotnet_trx {
namespace {

/// Force a file's mtime instead of relying on write ordering: filesystem
/// mtime granularity (1 s on some CI filesystems, 2 s on FAT) can make two
/// files written microseconds apart indistinguishable.
void set_mtime(const rtk::Path& path, rtk::SystemTime time) {
  // `File::options().write(true).open(path)?.set_modified(time)`: compat/fs has no
  // `set_modified`, so the same effect is `futimens` on the open descriptor.
  rtk::fs::OpenOptions options;
  options.write = true;
  rtk::fs::File file = options.open(path).expect("open for mtime");

  const int64_t ns = time.unix_nanos();
  struct timespec times[2];
  times[0].tv_sec = static_cast<time_t>(ns / 1000000000ll);
  times[0].tv_nsec = static_cast<long>(ns % 1000000000ll);
  times[1] = times[0];
  if (futimens(file.fd(), times) != 0) rtk::panic("set mtime");
}

TEST(dotnet_trx, test_parse_trx_content_extracts_passed_counts) {
  const std::string trx = R"(<?xml version="1.0" encoding="utf-8"?>
<TestRun xmlns="http://microsoft.com/schemas/VisualStudio/TeamTest/2010">
  <Times creation="2026-02-21T12:57:28.3323710+01:00" queuing="2026-02-21T12:57:28.3323710+01:00" start="2026-02-21T12:57:27.7149650+01:00" finish="2026-02-21T12:57:30.2214710+01:00" />
  <ResultSummary outcome="Completed">
    <Counters total="42" executed="42" passed="40" failed="2" error="0" timeout="0" aborted="0" inconclusive="0" />
  </ResultSummary>
</TestRun>)";

  const TestSummary summary = rtk::expect(detail::parse_trx_content(trx), "valid TRX");
  EXPECT_EQ(summary.total, 42u);
  EXPECT_EQ(summary.passed, 40u);
  EXPECT_EQ(summary.failed, 2u);
  EXPECT_EQ(summary.skipped, 0u);
  EXPECT_EQ(summary.duration_text, std::optional<std::string>("2.5 s"));
}

TEST(dotnet_trx, test_parse_trx_content_extracts_failed_tests_with_details) {
  const std::string trx = R"(<?xml version="1.0" encoding="utf-8"?>
<TestRun>
  <Results>
    <UnitTestResult testName="MyTests.Calculator.Add&amp;Subtract_ShouldFail" outcome="Failed">
      <Output>
        <ErrorInfo>
          <Message>Expected: &lt;5&gt; &amp; got 4</Message>
          <StackTrace>at MyTests.Calculator.Add_ShouldFail()\nat line 42</StackTrace>
        </ErrorInfo>
      </Output>
    </UnitTestResult>
  </Results>
  <ResultSummary><Counters total="1" executed="1" passed="0" failed="1" /></ResultSummary>
</TestRun>)";

  const TestSummary summary = rtk::expect(detail::parse_trx_content(trx), "valid TRX");
  EXPECT_EQ(summary.failed_tests.size(), 1u);
  EXPECT_EQ(summary.failed_tests[0].name, "MyTests.Calculator.Add&Subtract_ShouldFail");
  EXPECT_EQ(summary.failed_tests[0].details[0], "Expected: <5> & got 4");
}

TEST(dotnet_trx, test_parse_trx_content_keeps_cdata_normalizes_crlf_and_unknown_entities) {
  const std::string trx =
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n"
      "<TestRun><Results>\r\n"
      "<UnitTestResult testName=\"T\" outcome=\"Failed\"><Output><ErrorInfo>\r\n"
      "<Message>Assert failed\r\n  at <![CDATA[a<b && c]]> &custom; &#x41;</Message>\r\n"
      "</ErrorInfo></Output></UnitTestResult>\r\n"
      "</Results></TestRun>";

  const TestSummary summary = rtk::expect(detail::parse_trx_content(trx), "valid TRX");
  EXPECT_EQ(summary.failed_tests[0].details,
            std::vector<std::string>{"Assert failed\n  at a<b && c &custom; A"});
}

TEST(dotnet_trx, test_parse_trx_content_reads_bare_ampersands_and_control_references) {
  const std::string trx = R"re(<TestRun><Results>
<UnitTestResult testName="Parse(&#x1B;[2Ja&#x8;)" outcome="Failed"><Output><ErrorInfo>
<Message>&#x1B;[2J&#x1B;[HExpected a & b&#xD;got c&#x7; &#0;</Message>
<StackTrace>at A()&#xD;&#xA;at B()</StackTrace>
</ErrorInfo></Output></UnitTestResult>
<UnitTestResult testName="Bare(&#x1B;[Hb)" outcome="Failed"/>
</Results></TestRun>)re";

  const TestSummary summary =
      rtk::expect(detail::parse_trx_content(trx), "a bare & must not discard the file");
  EXPECT_EQ(summary.failed_tests[0].name, "Parse(a)");
  EXPECT_EQ(summary.failed_tests[1].name, "Bare(b)");
  EXPECT_EQ(summary.failed_tests[0].details,
            (std::vector<std::string>{
                "Expected a & b\ngot c &#0;",
                "at A()\nat B()",
            }));
}

TEST(dotnet_trx, test_parse_trx_time_bounds_reads_past_a_bare_ampersand) {
  const std::string trx = R"(<TestRun name="Tom & Jerry"><Description>A & B</Description>
<Times start="2026-01-01T10:00:00+00:00" finish="2026-01-01T10:00:02+00:00" />
</TestRun>)";

  const auto [start, finish] = rtk::expect(detail::parse_trx_time_bounds(trx), "time bounds");
  EXPECT_EQ(finish.signed_seconds_since(start), 2);
}

TEST(dotnet_trx, test_parse_trx_content_extracts_counters_when_attribute_order_varies) {
  const std::string trx = R"(<?xml version="1.0" encoding="utf-8"?>
<TestRun>
  <ResultSummary outcome="Completed">
    <Counters failed="3" passed="7" executed="10" total="10" />
  </ResultSummary>
</TestRun>)";

  const TestSummary summary = rtk::expect(detail::parse_trx_content(trx), "valid TRX");
  EXPECT_EQ(summary.total, 10u);
  EXPECT_EQ(summary.passed, 7u);
  EXPECT_EQ(summary.failed, 3u);
}

TEST(dotnet_trx, test_parse_trx_content_extracts_failed_tests_when_attribute_order_varies) {
  const std::string trx = R"(<?xml version="1.0" encoding="utf-8"?>
<TestRun>
  <Results>
    <UnitTestResult outcome="Failed" testName="MyTests.Ordering.ShouldStillParse">
      <Output>
        <ErrorInfo>
          <Message>Boom</Message>
          <StackTrace>at MyTests.Ordering.ShouldStillParse()</StackTrace>
        </ErrorInfo>
      </Output>
    </UnitTestResult>
  </Results>
  <ResultSummary><Counters failed="1" passed="0" executed="1" total="1" /></ResultSummary>
</TestRun>)";

  const TestSummary summary = rtk::expect(detail::parse_trx_content(trx), "valid TRX");
  EXPECT_EQ(summary.failed, 1u);
  EXPECT_EQ(summary.failed_tests.size(), 1u);
  EXPECT_EQ(summary.failed_tests[0].name, "MyTests.Ordering.ShouldStillParse");
}

TEST(dotnet_trx, test_parse_trx_content_returns_none_for_invalid_xml) {
  const std::string not_trx = "This is not a TRX file";
  EXPECT_FALSE(detail::parse_trx_content(not_trx).has_value());
}

TEST(dotnet_trx, test_find_recent_trx_in_dir_returns_none_when_missing) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path missing_dir = temp_dir.path().join(rtk::Path("TestResults"));

  const std::optional<rtk::PathBuf> found = detail::find_recent_trx_in_dir(missing_dir);
  EXPECT_FALSE(found.has_value());
}

TEST(dotnet_trx, test_find_recent_trx_in_dir_picks_newest_trx) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path testresults_dir = temp_dir.path().join(rtk::Path("TestResults"));
  rtk::fs::create_dir_all(testresults_dir).expect("create TestResults");

  const rtk::Path old_trx = testresults_dir.join(rtk::Path("old.trx"));
  const rtk::Path new_trx = testresults_dir.join(rtk::Path("new.trx"));
  rtk::fs::write(old_trx, "old").expect("write old");
  set_mtime(old_trx, rtk::SystemTime::now() - rtk::Duration::from_secs(10));
  rtk::fs::write(new_trx, "new").expect("write new");
  set_mtime(new_trx, rtk::SystemTime::now() + rtk::Duration::from_secs(10));

  const rtk::PathBuf found =
      rtk::expect(detail::find_recent_trx_in_dir(testresults_dir), "should find newest trx");
  EXPECT_EQ(found, new_trx);
}

TEST(dotnet_trx, test_find_recent_trx_in_dir_ignores_non_trx_files) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path testresults_dir = temp_dir.path().join(rtk::Path("TestResults"));
  rtk::fs::create_dir_all(testresults_dir).expect("create TestResults");

  const rtk::Path txt = testresults_dir.join(rtk::Path("notes.txt"));
  rtk::fs::write(txt, "noop").expect("write txt");

  const std::optional<rtk::PathBuf> found = detail::find_recent_trx_in_dir(testresults_dir);
  EXPECT_FALSE(found.has_value());
}

TEST(dotnet_trx, test_parse_trx_files_in_dir_aggregates_counts_and_wall_clock_duration) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path trx_dir = temp_dir.path().join(rtk::Path("TestResults"));
  rtk::fs::create_dir_all(trx_dir).expect("create TestResults");

  const std::string trx_one = R"(<?xml version="1.0" encoding="utf-8"?>
<TestRun>
  <Times start="2026-02-21T12:57:27.0000000+01:00" finish="2026-02-21T12:57:30.0000000+01:00" />
  <ResultSummary outcome="Completed">
    <Counters total="10" executed="10" passed="9" failed="1" />
  </ResultSummary>
</TestRun>)";

  const std::string trx_two = R"(<?xml version="1.0" encoding="utf-8"?>
<TestRun>
  <Times start="2026-02-21T12:57:28.0000000+01:00" finish="2026-02-21T12:57:29.0000000+01:00" />
  <ResultSummary outcome="Completed">
    <Counters total="20" executed="20" passed="20" failed="0" />
  </ResultSummary>
</TestRun>)";

  rtk::fs::write(trx_dir.join(rtk::Path("a.trx")), trx_one).expect("write first trx");
  rtk::fs::write(trx_dir.join(rtk::Path("b.trx")), trx_two).expect("write second trx");

  const TestSummary summary = rtk::expect(parse_trx_files_in_dir(trx_dir), "merged summary");
  EXPECT_EQ(summary.total, 30u);
  EXPECT_EQ(summary.passed, 29u);
  EXPECT_EQ(summary.failed, 1u);
  EXPECT_EQ(summary.duration_text, std::optional<std::string>("3.0 s"));
}

TEST(dotnet_trx, test_parse_trx_files_in_dir_since_ignores_older_files) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path trx_dir = temp_dir.path().join(rtk::Path("TestResults"));
  rtk::fs::create_dir_all(trx_dir).expect("create TestResults");

  const std::string trx_old =
      R"(<?xml version="1.0" encoding="utf-8"?>
<TestRun><ResultSummary><Counters total="2" executed="2" passed="2" failed="0" /></ResultSummary></TestRun>)";
  const rtk::Path old_path = trx_dir.join(rtk::Path("old.trx"));
  rtk::fs::write(old_path, trx_old).expect("write old trx");
  set_mtime(old_path, rtk::SystemTime::now() - rtk::Duration::from_secs(10));

  const rtk::SystemTime since = rtk::SystemTime::now();

  const std::string trx_new =
      R"(<?xml version="1.0" encoding="utf-8"?>
<TestRun><ResultSummary><Counters total="3" executed="3" passed="2" failed="1" /></ResultSummary></TestRun>)";
  const rtk::Path new_path = trx_dir.join(rtk::Path("new.trx"));
  rtk::fs::write(new_path, trx_new).expect("write new trx");
  set_mtime(new_path, rtk::SystemTime::now() + rtk::Duration::from_secs(10));

  const TestSummary summary =
      rtk::expect(parse_trx_files_in_dir_since(trx_dir, since), "merged summary");
  EXPECT_EQ(summary.total, 3u);
  EXPECT_EQ(summary.failed, 1u);
}

TEST(dotnet_trx, test_parse_trx_files_in_dir_since_handles_uppercase_extension) {
  const rtk::core::test_isolation::TempDir temp_dir = rtk::core::test_isolation::tempdir();
  const rtk::Path trx_dir = temp_dir.path().join(rtk::Path("TestResults"));
  rtk::fs::create_dir_all(trx_dir).expect("create TestResults");

  const std::string trx =
      R"(<?xml version="1.0" encoding="utf-8"?>
<TestRun><ResultSummary><Counters total="3" executed="3" passed="2" failed="1" /></ResultSummary></TestRun>)";
  rtk::fs::write(trx_dir.join(rtk::Path("UPPER.TRX")), trx).expect("write trx");

  const TestSummary summary =
      rtk::expect(parse_trx_files_in_dir_since(trx_dir, std::nullopt), "summary");
  EXPECT_EQ(summary.total, 3u);
  EXPECT_EQ(summary.failed, 1u);
}

}  // namespace
}  // namespace rtk::cmds::dotnet::dotnet_trx
