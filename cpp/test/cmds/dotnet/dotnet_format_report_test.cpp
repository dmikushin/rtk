#include "cmds/dotnet/dotnet_format_report.hpp"

#include "compat/path.hpp"
#include "compat/fs.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "support/fixture.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>

namespace rtk::cmds::dotnet::dotnet_format_report {
namespace {

/// The Rust test's `fixture(name)` hands the path to `parse_format_report`; here
/// `rtk::test::fixture` is the *contents* of an `include_str!`, so a temp file holds them
/// for the duration of one test.
class FixtureFile {
 public:
  explicit FixtureFile(const std::string& name) : dir_(rtk::core::test_isolation::tempdir()) {
    path_ = dir_.path().join(rtk::Path(name));
    rtk::fs::write(path_, rtk::test::fixture("tests/fixtures/dotnet/" + name))
        .expect("write fixture");
  }
  const rtk::Path& path() const { return path_; }

 private:
  rtk::core::test_isolation::TempDir dir_;
  rtk::PathBuf path_;
};

TEST(dotnet_format_report, test_parse_format_report_all_formatted) {
  const FormatSummary summary =
      parse_format_report(FixtureFile("format_success.json").path()).expect("parse report");

  EXPECT_EQ(summary.total_files, 2u);
  EXPECT_EQ(summary.files_unchanged, 2u);
  EXPECT_TRUE(summary.files_with_changes.empty());
}

TEST(dotnet_format_report, test_parse_format_report_with_changes) {
  const FormatSummary summary =
      parse_format_report(FixtureFile("format_changes.json").path()).expect("parse report");

  EXPECT_EQ(summary.total_files, 3u);
  EXPECT_EQ(summary.files_unchanged, 1u);
  EXPECT_EQ(summary.files_with_changes.size(), 2u);
  EXPECT_TRUE(rtk::str::contains(summary.files_with_changes[0].path, "Program.cs"));
  EXPECT_EQ(summary.files_with_changes[0].changes[0].line_number, 42u);
}

TEST(dotnet_format_report, test_parse_format_report_empty) {
  const FormatSummary summary =
      parse_format_report(FixtureFile("format_empty.json").path()).expect("parse report");

  EXPECT_EQ(summary.total_files, 0u);
  EXPECT_EQ(summary.files_unchanged, 0u);
  EXPECT_TRUE(summary.files_with_changes.empty());
}

}  // namespace
}  // namespace rtk::cmds::dotnet::dotnet_format_report
