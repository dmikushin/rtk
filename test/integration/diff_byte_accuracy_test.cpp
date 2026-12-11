// Port of tests/diff_byte_accuracy_test.rs: `rtk diff` explains a byte-only
// difference (CRLF against LF) instead of showing two indistinguishable blobs
// or calling them identical.
//
// One TEST(diff_byte_accuracy, <rust_test_name>) per `#[test]`, in the Rust
// file's order. The Rust file carries no `cfg` attribute at all, so nothing is
// dropped. Every case spawns the built `rtk`, so a restricted build skips
// (rtk::test::rtk_binary_is_built() is false there).

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "support/integration.hpp"

namespace {

constexpr const char* kNoBinary = "rtk binary not built";

constexpr std::string_view DIFF_SUBCOMMAND = "diff";
constexpr std::string_view LF_FILE = "lf.txt";
constexpr std::string_view CRLF_FILE = "crlf.txt";
constexpr std::string_view LF_CONTENT = "alpha\nbeta\n";
constexpr std::string_view CRLF_CONTENT = "alpha\r\nbeta\r\n";
constexpr std::string_view ONE_LINE_LF_CONTENT = "x\n";
constexpr std::string_view ONE_LINE_CRLF_CONTENT = "x\r\n";
constexpr std::string_view BOTH_FILES_SEPARATOR = "\n---\n";
constexpr std::string_view WHITESPACE_ONLY_MESSAGE = "whitespace or line endings";
constexpr std::string_view IDENTICAL_MESSAGE = "[ok] Files are identical";
constexpr int32_t DIFF_EXIT_CODE = 1;

using rtk::core::test_isolation::TempDir;

rtk::Output run_rtk_diff(const rtk::Path& file1, const rtk::Path& file2) {
  const std::string f1 = file1.display();
  const std::string f2 = file2.display();

  return rtk::test::rtk_command()
      .args({std::string(DIFF_SUBCOMMAND), f1, f2})
      .output()
      .expect("run rtk diff");
}

void assert_explains_invisible_difference(std::string_view lf_content, std::string_view crlf_content) {
  TempDir dir = rtk::test::tempdir();
  const rtk::Path lf = dir.path().join(rtk::Path(LF_FILE));
  const rtk::Path crlf = dir.path().join(rtk::Path(CRLF_FILE));

  rtk::fs::write(lf, lf_content).expect("write LF fixture");
  rtk::fs::write(crlf, crlf_content).expect("write CRLF fixture");

  const rtk::Output output = run_rtk_diff(lf, crlf);
  const std::string stdout_ = rtk::str::from_utf8_lossy(output.stdout_);

  EXPECT_EQ(output.status.code(), std::optional<int32_t>(DIFF_EXIT_CODE)) << stdout_;
  EXPECT_TRUE(rtk::str::contains(stdout_, WHITESPACE_ONLY_MESSAGE))
      << "CRLF-vs-LF diff should explain the byte-only difference:\n" << stdout_;
  EXPECT_FALSE(rtk::str::contains(stdout_, BOTH_FILES_SEPARATOR))
      << "the two indistinguishable blobs must not replace the explanation:\n" << stdout_;
  EXPECT_FALSE(rtk::str::contains(stdout_, IDENTICAL_MESSAGE))
      << "byte-different files must not be reported identical:\n" << stdout_;
}

}  // namespace

TEST(diff_byte_accuracy, small_crlf_vs_lf_diff_prints_whitespace_message) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  assert_explains_invisible_difference(LF_CONTENT, CRLF_CONTENT);
}

TEST(diff_byte_accuracy, one_line_crlf_vs_lf_diff_prints_whitespace_message) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  // The message is ~20 tokens and a one-line pair ~2, so any fixed allowance
  // above raw drops it here. It is shown regardless of size.
  assert_explains_invisible_difference(ONE_LINE_LF_CONTENT, ONE_LINE_CRLF_CONTENT);
}

TEST(diff_byte_accuracy, missing_operand_exits_two_and_names_the_failed_path) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const rtk::Path existing = dir.path().join(rtk::Path("existing.txt"));
  const rtk::Path missing = dir.path().join(rtk::Path("missing.txt"));
  rtk::fs::write(existing, "content\n").unwrap();

  const std::vector<std::pair<const rtk::Path*, const rtk::Path*>> cases = {{&missing, &existing},
                                                                           {&existing, &missing}};
  for (const auto& [left, right] : cases) {
    const rtk::Output output = run_rtk_diff(*left, *right);
    const std::string stderr_ = rtk::str::from_utf8_lossy(output.stderr_);
    EXPECT_EQ(output.status.code(), std::optional<int32_t>(2)) << stderr_;
    EXPECT_TRUE(output.stdout_.empty()) << "read errors belong on stderr";
    EXPECT_TRUE(rtk::str::contains(stderr_, missing.to_string_lossy())) << stderr_;
  }
}

TEST(diff_byte_accuracy, non_utf8_files_are_compared_instead_of_reported_as_io_errors) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const rtk::Path left = dir.path().join(rtk::Path("left.bin"));
  const rtk::Path right = dir.path().join(rtk::Path("right.bin"));
  rtk::fs::write(left, "\xff").unwrap();

  // Reading succeeds even though UTF-8 conversion fails.
  const std::vector<std::pair<std::string, int32_t>> cases = {{"\xff", 0}, {"\xfe", 1}};
  for (const auto& [content, expected] : cases) {
    rtk::fs::write(right, content).unwrap();
    const rtk::Output output = run_rtk_diff(left, right);
    EXPECT_EQ(output.status.code(), std::optional<int32_t>(expected));
    EXPECT_TRUE(output.stderr_.empty());
    if (expected == 1) {
      const std::string stdout_ = rtk::str::from_utf8_lossy(output.stdout_);
      EXPECT_TRUE(rtk::str::contains(stdout_, "Binary files")) << stdout_;
      EXPECT_TRUE(rtk::str::contains(stdout_, "differ")) << stdout_;
    }
  }
}

TEST(diff_byte_accuracy, one_file_operand_is_a_usage_error_not_a_stdin_condense) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const rtk::Path file = dir.path().join(rtk::Path("o.txt"));
  rtk::fs::write(file, "a\n").unwrap();

  const rtk::Output output = rtk::test::rtk_command()
                                 .args({std::string(DIFF_SUBCOMMAND), file.display()})
                                 .stdin(rtk::Stdio::null())
                                 .output()
                                 .expect("run rtk diff with one operand");

  const std::string stderr_ = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_EQ(output.status.code(), std::optional<int32_t>(2))
      << "a single file operand is a usage error, not a diff to condense: " << stderr_;
  EXPECT_TRUE(rtk::str::contains(stderr_, "missing operand after"))
      << "the usage error must name the form, like diff does: " << stderr_;
}

TEST(diff_byte_accuracy, one_missing_operand_is_a_usage_error_before_any_read) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const rtk::Path piped = dir.path().join(rtk::Path("piped.diff"));
  rtk::fs::write(piped, "--- a/f\n+++ b/f\n@@ -1 +1 @@\n-x\n+y\n").expect("write piped diff");
  const rtk::Path missing = dir.path().join(rtk::Path("missing.txt"));

  // `stdin(fs::File::open(&piped))`: compat/process.hpp takes an fd, and the
  // `File` owns it until it drops — so it outlives the spawn here, as Rust's
  // `File` does inside `Command`.
  rtk::fs::File piped_file = rtk::fs::open(piped).expect("open piped diff");
  const rtk::Output output = rtk::test::rtk_command()
                                 .args({std::string(DIFF_SUBCOMMAND), missing.display()})
                                 .stdin(rtk::Stdio::from_fd(piped_file.fd()))
                                 .output()
                                 .expect("run rtk diff with one missing operand");

  const std::string stderr_ = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_EQ(output.status.code(), std::optional<int32_t>(2)) << stderr_;
  EXPECT_TRUE(rtk::str::contains(stderr_, "missing operand after"))
      << "the usage error comes before the operand is opened: " << stderr_;
  EXPECT_FALSE(rtk::str::contains(stderr_, "rtk diff:"))
      << "the missing operand is not read: " << stderr_;
  EXPECT_TRUE(output.stdout_.empty())
      << "stdin is not condensed on a usage error: " << rtk::str::from_utf8_lossy(output.stdout_);
}

TEST(diff_byte_accuracy, explicit_stdin_dash_still_condenses) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;

  rtk::Child child = rtk::test::rtk_command()
                         .args({std::string(DIFF_SUBCOMMAND), "-"})
                         .stdin(rtk::Stdio::piped())
                         .stdout(rtk::Stdio::piped())
                         .stderr(rtk::Stdio::piped())
                         .spawn()
                         .expect("spawn rtk diff -");
  std::optional<rtk::PipeWriter> stdin_ = child.take_stdin();
  rtk::expect(std::move(stdin_), "stdin pipe")
      .write_all("--- a/f\n+++ b/f\n@@ -1 +1 @@\n-x\n+y\n")
      .expect("write diff to stdin");
  const rtk::Output output = std::move(child).wait_with_output().expect("wait for rtk diff -");

  EXPECT_EQ(output.status.code(), std::optional<int32_t>(0)) << "the `-` form is the stdin mode";
  const std::string stdout_ = rtk::str::from_utf8_lossy(output.stdout_);
  EXPECT_TRUE(rtk::str::contains(stdout_, "-x") || rtk::str::contains(stdout_, "+y")) << stdout_;
}
