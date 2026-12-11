// Port of tests/read_window_bytes_test.rs.

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"

#include <fmt/format.h>

namespace {

/// `Some(n)` in an `assert_eq!` against `Option<i32>`.
std::optional<int> some(int code) { return std::optional<int>(code); }

/// `{args:?}` for a slice of `&str`.
std::string debug_args(const std::vector<std::string>& args) {
  std::string out = "[";
  for (size_t i = 0; i < args.size(); ++i) {
    if (i > 0) out += ", ";
    out += rtk::str::debug(args[i]);
  }
  out += "]";
  return out;
}

rtk::Output read_stdin(std::string_view input, const std::vector<std::string>& args) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.args({"read", "-"}).args(args).stdin(rtk::Stdio::piped()).stdout(rtk::Stdio::piped()).stderr(
      rtk::Stdio::piped());
  rtk::Child child = cmd.spawn().expect("run rtk read from stdin");
  rtk::expect(child.take_stdin(), "piped stdin").write_all(input).expect("write stdin");
  return std::move(child).wait_with_output().expect("wait for rtk read");
}

TEST(read_window_bytes_test, read_windows_preserve_non_utf8_files) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path file = dir.path().join(rtk::Path("binary.log"));
  rtk::fs::write(file, "\xff\xfe bad\nline2\nline3\n").expect("write binary file");

  for (const auto& [flag, expected] :
       std::vector<std::pair<std::string, std::string>>{
           {"--head-lines", "\xff\xfe bad\nline2\n"},
           {"--tail-lines", "line2\nline3\n"},
       }) {
    rtk::Command cmd = rtk::test::rtk_command();
    const rtk::Output output =
        cmd.arg("read").arg(file.as_str()).args({flag, "2"}).output().expect("run rtk read");

    EXPECT_TRUE(output.status.success())
        << flag << ": " << rtk::str::debug(rtk::str::from_utf8_lossy(output.stderr_));
    EXPECT_EQ(output.stdout_, expected) << flag;
  }
}

TEST(read_window_bytes_test, read_windows_preserve_binary_boundaries_for_files_and_stdin) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path file = dir.path().join(rtk::Path("binary.log"));
  // `std::string` (not `std::string_view`) for every literal below: a
  // `string_view` built from a string literal is `traits::length`, which stops
  // at the first NUL — `"\xff\r\nvalid\n\0\xfe"` would arrive 9 bytes long,
  // without the `\0\xfe` this test is about. Rust's `b"..."` carries the NUL.
  // Explicit lengths: a `std::string` built from a `const char*` stops at the
  // first NUL too, so these two would otherwise both arrive as
  // `"\xff\r\nvalid\n"` and the `\0\xfe` this test is about would never exist.
  for (const std::string& input :
       std::vector<std::string>{std::string("\xff\r\nvalid\n\0\xfe", 11),
                                std::string("\xff\r\nvalid\n\0\xfe\n", 12)}) {
    rtk::fs::write(file, input).expect("write binary file");
    const std::string last =
        // Rust's `b"\0\xfe"` is a byte string; a C++ `std::string("\0\xfe")`
        // stops at the NUL and yields the empty string, so the length is explicit.
        rtk::str::ends_with(input, "\n") ? std::string("\0\xfe\n", 3) : std::string("\0\xfe", 2);
    for (const auto& [flag, count, expected] :
         std::vector<std::tuple<std::string, std::string, std::string>>{
             {"--head-lines", "0", ""},
             {"--tail-lines", "0", ""},
             {"--head-lines", "1", "\xff\r\n"},
             {"--tail-lines", "1", std::string(last)},
             {"--head-lines", "99", std::string(input)},
             {"--tail-lines", "99", std::string(input)},
         }) {
      rtk::Command cmd = rtk::test::rtk_command();
      rtk::Output from_file =
          cmd.arg("read").arg(file.as_str()).args({flag, count}).output().expect("run rtk read");
      rtk::Output from_stdin = read_stdin(input, {flag, count});
      for (const rtk::Output& output : {from_file, from_stdin}) {
        EXPECT_TRUE(output.status.success())
            << flag << " " << count << ": " << rtk::str::debug(rtk::str::from_utf8_lossy(output.stderr_));
        EXPECT_EQ(output.stdout_, expected) << flag << " " << count;
      }
    }
  }
}

TEST(read_window_bytes_test, plain_reads_pass_non_utf8_bytes_through_for_files_and_stdin) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path file = dir.path().join(rtk::Path("latin1.log"));
  // `std::string` for the same reason as above: a `string_view` literal stops
  // at the `\0`, so the second input would lose the `\0\xfe` it asserts on.
  for (const std::string& input :
       std::vector<std::string>{"line one\nlatin-1 byte: \xe9\nline three\n",
                                "\xff\r\nvalid\n\0\xfe"}) {
    rtk::fs::write(file, input).expect("write non-UTF-8 file");
    rtk::Command from_file_cmd = rtk::test::rtk_command();
    const rtk::Output from_file =
        from_file_cmd.arg("read").arg(file.as_str()).output().expect("run rtk read");
    const rtk::Output from_stdin = read_stdin(input, {});
    for (const rtk::Output& output : {from_file, from_stdin}) {
      EXPECT_TRUE(output.status.success())
          << rtk::str::debug(rtk::str::from_utf8_lossy(output.stderr_));
      EXPECT_EQ(output.stdout_, std::string(input));
    }
  }
}

TEST(read_window_bytes_test, text_options_still_report_non_utf8_input) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path file = dir.path().join(rtk::Path("latin1.log"));
  const std::string input = "line one\nlatin-1 byte: \xe9\nline three\n";
  rtk::fs::write(file, input).expect("write non-UTF-8 file");
  const rtk::Path valid_file = dir.path().join(rtk::Path("valid.log"));
  const std::string valid = "line one\nascii\nline three\n";
  rtk::fs::write(valid_file, valid).expect("write valid file");
  for (const std::vector<std::string>& args :
       std::vector<std::vector<std::string>>{
           {"-l", "minimal"}, {"--level", "aggressive"}, {"--line-numbers"}, {"--max-lines", "2"}}) {
    rtk::Command from_file_cmd = rtk::test::rtk_command();
    const rtk::Output from_file =
        from_file_cmd.arg("read").arg(file.as_str()).args(args).output().expect("run rtk read");
    const rtk::Output from_stdin = read_stdin(input, args);
    for (const auto& [source, output] :
         std::vector<std::pair<std::string, rtk::Output>>{{file.display(), from_file},
                                                          {"-", from_stdin}}) {
      EXPECT_EQ(output.status.code(), some(1)) << debug_args(args) << " on " << source;
      EXPECT_TRUE(output.stdout_.empty())
          << debug_args(args) << ": " << rtk::str::debug(rtk::str::from_utf8_lossy(output.stdout_));
      const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
      EXPECT_TRUE(rtk::str::contains(stderr_text, fmt::format("cat: {}: ", source)))
          << debug_args(args) << ": " << stderr_text;
    }
    // The same options accept valid input, so the failure above is the decode.
    rtk::Command from_valid_cmd = rtk::test::rtk_command();
    const rtk::Output from_valid_file =
        from_valid_cmd.arg("read").arg(valid_file.as_str()).args(args).output().expect("run rtk read");
    for (const rtk::Output& output : {from_valid_file, read_stdin(valid, args)}) {
      EXPECT_TRUE(output.status.success())
          << debug_args(args) << ": " << rtk::str::debug(rtk::str::from_utf8_lossy(output.stderr_));
    }
  }
}

TEST(read_window_bytes_test, read_windows_accept_invalid_bytes_outside_the_selected_window) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  for (const auto& [input, flag] :
       std::vector<std::pair<std::string, std::string>>{{"valid\n\xff\n", "--head-lines"},
                                                        {"\xff\nvalid\n", "--tail-lines"}}) {
    const rtk::Output output = read_stdin(input, {flag, "1"});
    EXPECT_TRUE(output.status.success())
        << flag << ": " << rtk::str::debug(rtk::str::from_utf8_lossy(output.stderr_));
    EXPECT_EQ(output.stdout_, std::string("valid\n"));
  }
}

TEST(read_window_bytes_test, read_windows_still_apply_text_filtering_and_line_numbers) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::string input = "// comment\nfn alpha() {}\nfn beta() {}\nfn gamma() {}\n";
  for (const auto& [args, expected] :
       std::vector<std::pair<std::vector<std::string>, std::string>>{
           {{"--head-lines", "1", "--level", "minimal"}, "fn alpha() {}\n"},
           {{"--tail-lines", "1", "--level", "minimal"}, "fn gamma() {}"},
           {{"--head-lines", "1", "--line-numbers"}, "1\t// comment\n"},
           {{"--tail-lines", "1", "--line-numbers"}, "1\tfn gamma() {}\n"},
       }) {
    const rtk::Output output = read_stdin(input, args);
    EXPECT_TRUE(output.status.success())
        << debug_args(args) << ": " << rtk::str::debug(rtk::str::from_utf8_lossy(output.stderr_));
    EXPECT_EQ(output.stdout_, expected) << debug_args(args);
  }
}

TEST(read_window_bytes_test, read_line_numbers_align_multi_digit_widths_with_a_tab) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::string input = "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl\n";
  const rtk::Output output = read_stdin(input, {"--line-numbers"});
  EXPECT_TRUE(output.status.success())
      << rtk::str::debug(rtk::str::from_utf8_lossy(output.stderr_));
  EXPECT_EQ(output.stdout_,
            std::string(
                " 1\ta\n 2\tb\n 3\tc\n 4\td\n 5\te\n 6\tf\n 7\tg\n 8\th\n 9\ti\n10\tj\n11\tk\n12\tl\n"));
}

TEST(read_window_bytes_test, rewritten_head_spellings_match_native_on_non_utf8_files) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  auto dir = rtk::test::tempdir();
  const rtk::Path claude_dir = dir.path().join(rtk::Path(".claude"));
  rtk::fs::create_dir(claude_dir).expect("create isolated Claude config directory");
  const rtk::Path config_dir = dir.path().join(rtk::Path("config"));
  rtk::fs::create_dir(config_dir).expect("create isolated rtk config directory");
  const rtk::Path file = dir.path().join(rtk::Path("binary.log"));
  rtk::fs::write(file, "\xff\xfe bad\nline2\nline3\n").expect("write binary file");
  for (std::string_view flags : std::vector<std::string_view>{"-2", "-n 2", "--lines 2", "--lines=2", ""}) {
    const std::string command = fmt::format("head {} {}", flags, file.display());
    rtk::Command rewrite_cmd = rtk::test::rtk_command();
    const rtk::Output rewrite = rewrite_cmd.current_dir(dir.path().as_str())
                                    .env("CLAUDE_CONFIG_DIR", claude_dir.as_str())
                                    .env("XDG_CONFIG_HOME", config_dir.as_str())
                                    .args({"rewrite", command})
                                    .output()
                                    .expect("rewrite head command");
    EXPECT_EQ(rewrite.status.code(), some(0))
        << command << ": " << rtk::str::debug(rtk::str::from_utf8_lossy(rewrite.stderr_));
    if (!rtk::str::is_valid_utf8(rewrite.stdout_)) rtk::panic("UTF-8 command");
    const std::string rewritten = rewrite.stdout_;
    const std::string count = flags.empty() ? "10" : "2";
    EXPECT_EQ(std::string(rtk::str::trim(rewritten)),
              fmt::format("rtk read {} --head-lines {}", file.display(), count))
        << command;
    rtk::Command actual_cmd = rtk::test::rtk_command();
    const std::string_view rest =
        rtk::expect(rtk::str::strip_prefix(rtk::str::trim(rewritten), "rtk "), "rtk rewrite prefix");
    const rtk::Output actual =
        actual_cmd.args(rtk::str::split_whitespace(rest)).output().expect("execute rewritten head");
    rtk::Command native_cmd = rtk::test::native_command("head");
    const rtk::Output native = native_cmd.args(rtk::str::split_whitespace(flags)).arg(file.as_str()).output().expect(
        "run native head");
    EXPECT_TRUE(native.status.success())
        << command << ": " << rtk::str::debug(rtk::str::from_utf8_lossy(native.stderr_));
    EXPECT_EQ(actual.status.code(), native.status.code()) << command;
    EXPECT_EQ(actual.stdout_, native.stdout_) << command;
  }
}

}  // namespace
