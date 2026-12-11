// Port of the `#[cfg(test)] mod tests` block of src/cmds/system/read.rs.

#include "cmds/system/read.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "compat/fs.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "core/user_env.hpp"

namespace {

using rtk::cmds::system::read::cat_label;
using rtk::cmds::system::read::detail::apply_line_window;
using rtk::cmds::system::read::detail::format_with_line_numbers;
using rtk::cmds::system::read::detail::head_window;
using rtk::cmds::system::read::detail::raw_byte_window;
using rtk::cmds::system::read::detail::READ_CHUNK;
using rtk::cmds::system::read::detail::read_head_lines;
using rtk::cmds::system::read::detail::tracking_baseline;
using rtk::cmds::system::read::detail::windowed_raw;
using rtk::core::filter::FilterLevel;

TEST(read, cat_label_quotes_a_path_as_one_word) {
  EXPECT_EQ(cat_label(rtk::Path("src/main.rs")), "cat src/main.rs");
  EXPECT_EQ(cat_label(rtk::Path("my notes.txt")), "cat 'my notes.txt'");
}

/// `read_head_lines` must agree with `head_window` byte-for-byte on every shape, since it
/// replaces it on the unfiltered path -- CRLF endings and an unterminated last line
/// included.
///
/// The inputs have to span more than one `READ_CHUNK`, because reading across chunks is
/// the only thing the rewrite added: a set that all fits in the first chunk passes just as
/// happily with the loop stopped after that chunk.
TEST(read, test_read_head_lines_matches_head_window) {
  std::string long_line(READ_CHUNK * 2, 'x');
  // A newline sitting exactly on a chunk boundary, and on either side of it.
  auto boundary = [](size_t at) {
    return fmt::format("{}\n{}\n", std::string(at - 1, 'y'), std::string(100, 'z'));
  };

  std::vector<std::string> contents;
  for (const char* c : {"", "a", "a\n", "a\nb\nc\n", "a\nb\nc", "a\r\nb\r\nc\r\n", "\n\n\n"}) {
    contents.push_back(c);
  }
  contents.push_back(long_line);
  contents.push_back(fmt::format("{}\n", long_line));
  contents.push_back(boundary(READ_CHUNK));
  contents.push_back(boundary(READ_CHUNK + 1));
  contents.push_back(boundary(READ_CHUNK - 1));
  // Many short lines over several chunks, so the Nth newline lands deep in.
  {
    std::string many;
    for (int i = 0; i < 4000; i++) many += fmt::format("line {}\n", i);
    contents.push_back(many);
  }
  // A CRLF straddling a chunk boundary: the `\r` and its `\n` must not come apart.
  contents.push_back(
      fmt::format("{}\r\n{}\r\n", std::string(READ_CHUNK - 1, 'w'), std::string(50, 'v')));

  for (const auto& content : contents) {
    rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
    rtk::Path path = dir.path().join("probe");
    ASSERT_TRUE(rtk::fs::write(path, content).is_ok()) << path.display();
    for (size_t n : {size_t{0}, size_t{1}, size_t{2}, size_t{3}, size_t{10}, size_t{1000},
                     size_t{4000}}) {
      rtk::Result<std::string> read = read_head_lines(path, n);
      ASSERT_TRUE(read.is_ok()) << read.error().to_string();
      EXPECT_EQ(read.value(), std::string(head_window(content, n)))
          << "content of " << content.size() << " bytes, n " << n;
    }
  }
}

/// The point of reading in chunks: a source with no end still returns. A FIFO nobody ever
/// closes stands in for the `/dev/urandom` case, which `head -n N` now rewrites to.
TEST(read, test_read_head_lines_returns_from_an_endless_source) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  rtk::Path fifo = dir.path().join("endless");
  // Shelled out rather than called through libc: `unsafe` is not allowed outside proxy
  // mode's signal handling.
  rtk::Command mkfifo("mkfifo");
  mkfifo.arg(fifo.as_str());
  rtk::Result<rtk::Output> status = mkfifo.output();
  ASSERT_TRUE(status.is_ok());
  ASSERT_TRUE(status.value().status.success()) << "mkfifo failed";

  // The writer opens the FIFO for writing and never closes on its own: the read side has to
  // stop itself. Rust spawns a thread for it; the child process here is the same endless
  // source and cannot leak into the test's own file descriptors.
  rtk::Command writer("sh");
  writer.arg("-c").arg(fmt::format("while true; do printf 'line\\n'; done >> '{}'", fifo.as_str()));
  writer.stdin(rtk::Stdio::null()).stdout(rtk::Stdio::null()).stderr(rtk::Stdio::null());
  rtk::Result<rtk::Child> child = writer.spawn();
  ASSERT_TRUE(child.is_ok()) << child.error().to_string();

  rtk::Result<std::string> read = read_head_lines(fifo, 3);
  ASSERT_TRUE(read.is_ok()) << read.error().to_string();
  EXPECT_EQ(read.value(), "line\nline\nline\n");
  rtk::Child& spawned = child.value();
  (void)spawned.kill();
}

TEST(read, test_read_rust_file) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  rtk::Path file = dir.path().join("probe.rs");
  ASSERT_TRUE(rtk::fs::write(file,
                             "// Comment\nfn main() {\n    println!(\"Hello\");\n}\n")
                  .is_ok());

  // Just verify it doesn't panic
  EXPECT_TRUE(rtk::cmds::system::read::run(file, FilterLevel::Minimal, std::nullopt,
                                           std::nullopt, std::nullopt, false, 0)
                  .is_ok());
}

TEST(read, test_stdin_support_signature) {
  // Test that run_stdin has correct signature and compiles
  // We don't actually run it because it would hang waiting for stdin
  // Compile-time verification that the function exists with correct signature
}

// What a windowed read books as its raw side (#2805/#1045): the cases are
// documented on `tracking_baseline`.

TEST(read, test_tracking_baseline_shown_raw_books_no_saving) {
  std::string_view raw = "alpha\nbravo\n";
  std::string baseline =
      tracking_baseline(raw, raw, true, [] { return std::string("alpha\n[1 more lines]\n"); });

  EXPECT_EQ(baseline, std::string(raw));
}

TEST(read, test_tracking_baseline_window_that_cut_nothing_borrows_raw) {
  std::string_view raw = "// comment\nalpha\nbravo\n";
  std::string_view shown = "alpha\nbravo\n";
  std::string baseline =
      tracking_baseline(raw, shown, false, [] { return std::string(); });

  EXPECT_EQ(baseline, std::string(raw));
}

TEST(read, test_tracking_baseline_without_a_window_borrows_raw) {
  std::string raw = format_with_line_numbers("alpha\nbravo\n");
  std::string shown = format_with_line_numbers("alpha\n");
  std::string baseline =
      tracking_baseline(raw, shown, false, [] { return std::string(); });

  EXPECT_EQ(baseline, raw);
}

TEST(read, test_tracking_baseline_cut_window_is_the_windowed_raw) {
  std::string_view raw = "alpha\nbravo\ncharlie\ndelta\n";
  std::string_view shown = "charlie\ndelta\n";
  std::string baseline = tracking_baseline(raw, shown, true, [&] {
    return windowed_raw(raw, std::nullopt, std::nullopt, 2, false);
  });

  EXPECT_EQ(baseline, "charlie\ndelta\n");
}

TEST(read, test_tracking_baseline_cut_window_never_goes_below_shown) {
  std::string_view raw = "alpha\nbravo\ncharlie\ndelta\n";
  std::string_view shown = "a much longer shown line than the window\nand another one\n";
  std::string baseline = tracking_baseline(raw, shown, true, [] { return std::string("alpha\n"); });

  EXPECT_EQ(baseline, std::string(shown));
}

TEST(read, test_windowed_raw_max_lines_windows_the_raw_side) {
  std::string_view input = "alpha\nbravo\ncharlie\ndelta\n";
  std::string baseline = windowed_raw(input, 2, std::nullopt, std::nullopt, false);

  EXPECT_TRUE(rtk::str::starts_with(baseline, "alpha\n")) << baseline;
  EXPECT_TRUE(rtk::str::contains(baseline, "more lines")) << baseline;
  EXPECT_FALSE(rtk::str::contains(baseline, "bravo")) << baseline;
  EXPECT_FALSE(rtk::str::contains(baseline, "charlie")) << baseline;
}

TEST(read, test_windowed_raw_head_lines_windows_the_raw_side) {
  std::string_view input = "alpha\nbravo\ncharlie\ndelta\n";
  EXPECT_EQ(windowed_raw(input, std::nullopt, 1, std::nullopt, false), "alpha\n");
}

TEST(read, test_windowed_raw_with_line_numbers_numbers_the_window) {
  std::string_view input = "alpha\nbravo\ncharlie\ndelta\n";
  std::string baseline = windowed_raw(input, std::nullopt, std::nullopt, 2, true);

  EXPECT_EQ(baseline, format_with_line_numbers("charlie\ndelta\n"));
}

TEST(read, test_apply_line_window_tail_lines) {
  std::string_view input = "a\nb\nc\nd\n";
  std::string output = apply_line_window(input, std::nullopt, std::nullopt, 2);
  EXPECT_EQ(output, "c\nd\n");
}

TEST(read, test_apply_line_window_tail_lines_no_trailing_newline) {
  std::string_view input = "a\nb\nc\nd";
  std::string output = apply_line_window(input, std::nullopt, std::nullopt, 2);
  EXPECT_EQ(output, "c\nd");
}

TEST(read, test_head_window_matches_native_head) {
  std::string_view input = "1\n2\n3\n4\n5\n";
  EXPECT_EQ(apply_line_window(input, std::nullopt, 3, std::nullopt), "1\n2\n3\n");
}

/// The defect this window exists to fix: `--max-lines N` keeps only about
/// N/2 lines, so it could never stand in for `head -N`.
TEST(read, test_head_window_keeps_all_n_lines_unlike_max_lines) {
  std::string input;
  for (int n = 1; n <= 200; n++) {
    if (n > 1) input += "\n";
    input += std::to_string(n);
  }
  input += "\n";
  std::string head = apply_line_window(input, std::nullopt, 10, std::nullopt);
  EXPECT_EQ(rtk::str::lines(head).size(), size_t{10});
  std::vector<std::string_view> lines = rtk::str::lines(head);
  EXPECT_EQ(lines.back(), "10");
}

TEST(read, test_head_window_single_line) {
  std::string_view input = "1\n2\n3\n";
  EXPECT_EQ(apply_line_window(input, std::nullopt, 1, std::nullopt), "1\n");
}

TEST(read, test_head_window_zero_is_empty) {
  EXPECT_EQ(apply_line_window("a\nb\n", std::nullopt, 0, std::nullopt), "");
}

TEST(read, test_head_window_n_exceeds_line_count) {
  std::string input = "a\nb\n";
  EXPECT_EQ(apply_line_window(input, std::nullopt, 99, std::nullopt), input);
}

TEST(read, test_head_window_empty_input) {
  EXPECT_EQ(apply_line_window("", std::nullopt, 5, std::nullopt), "");
}

TEST(read, test_head_window_unterminated_final_line) {
  EXPECT_EQ(apply_line_window("a\nb\nc", std::nullopt, 3, std::nullopt), "a\nb\nc");
}

TEST(read, test_head_window_preserves_crlf) {
  EXPECT_EQ(apply_line_window("a\r\nb\r\nc\r\n", std::nullopt, 2, std::nullopt), "a\r\nb\r\n");
}

TEST(read, test_tail_window_preserves_crlf) {
  EXPECT_EQ(apply_line_window("a\r\nb\r\nc\r\n", std::nullopt, std::nullopt, 2), "b\r\nc\r\n");
}

/// Without discounting the terminal newline, counting separators backwards
/// selects one line too few for newline-terminated input.
TEST(read, test_tail_window_unterminated_single_line) {
  EXPECT_EQ(apply_line_window("a\nb\nc", std::nullopt, std::nullopt, 1), "c");
}

TEST(read, test_tail_window_n_exceeds_line_count) {
  std::string input = "a\nb\n";
  EXPECT_EQ(apply_line_window(input, std::nullopt, std::nullopt, 99), input);
}

TEST(read, test_tail_window_empty_input) {
  EXPECT_EQ(apply_line_window("", std::nullopt, std::nullopt, 5), "");
}

TEST(read, test_max_lines_zero_is_empty) {
  EXPECT_EQ(apply_line_window("a\nb\nc\n", 0, std::nullopt, std::nullopt), "");
}

TEST(read, test_head_window_mixed_line_endings) {
  EXPECT_EQ(apply_line_window("a\r\nb\nc\r\n", std::nullopt, 2, std::nullopt), "a\r\nb\n");
}

TEST(read, test_tail_window_mixed_line_endings) {
  EXPECT_EQ(apply_line_window("a\r\nb\nc\r\n", std::nullopt, std::nullopt, 2), "b\nc\r\n");
}

TEST(read, test_windows_preserve_multibyte_utf8) {
  std::string_view input = "héllo\n日本語\nثالث\n";
  EXPECT_EQ(apply_line_window(input, std::nullopt, 2, std::nullopt), "héllo\n日本語\n");
  EXPECT_EQ(apply_line_window(input, std::nullopt, std::nullopt, 2), "日本語\nثالث\n");
}

TEST(read, test_windows_on_blank_lines_only) {
  EXPECT_EQ(apply_line_window("\n\n\n", std::nullopt, 2, std::nullopt), "\n\n");
  EXPECT_EQ(apply_line_window("\n\n\n", std::nullopt, std::nullopt, 2), "\n\n");
}

TEST(read, test_tail_window_zero_is_empty) {
  EXPECT_EQ(apply_line_window("a\nb\n", std::nullopt, std::nullopt, 0), "");
}

TEST(read, test_apply_line_window_max_lines_still_works) {
  std::string_view input = "a\nb\nc\nd\n";
  std::string output = apply_line_window(input, 2, std::nullopt, std::nullopt);
  EXPECT_TRUE(rtk::str::starts_with(output, "a\n")) << output;
  EXPECT_TRUE(rtk::str::contains(output, "more lines")) << output;
}

TEST(read, test_raw_byte_window_passes_a_plain_read_through) {
  std::string_view input = "alpha\nbravo\n";
  std::optional<std::string_view> window =
      raw_byte_window(input, FilterLevel::None, std::nullopt, std::nullopt, std::nullopt, false);
  ASSERT_TRUE(window.has_value());
  EXPECT_EQ(*window, input);
}

TEST(read, test_raw_byte_window_declines_when_decoding_is_needed) {
  std::string_view input = "alpha\nbravo\n";
  struct Case {
    FilterLevel level;
    std::optional<size_t> max_lines;
    bool line_numbers;
  };
  for (const Case& c : {Case{FilterLevel::Minimal, std::nullopt, false},
                        Case{FilterLevel::Aggressive, std::nullopt, false},
                        Case{FilterLevel::None, std::nullopt, true},
                        Case{FilterLevel::None, 1, false}}) {
    EXPECT_FALSE(
        raw_byte_window(input, c.level, c.max_lines, std::nullopt, std::nullopt, c.line_numbers)
            .has_value());
  }
}

TEST(read, test_raw_byte_window_keeps_line_windows) {
  std::string_view input = "alpha\nbravo\ncharlie\n";
  std::optional<std::string_view> head =
      raw_byte_window(input, FilterLevel::None, std::nullopt, 1, std::nullopt, false);
  ASSERT_TRUE(head.has_value());
  EXPECT_EQ(*head, "alpha\n");
  std::optional<std::string_view> tail =
      raw_byte_window(input, FilterLevel::None, std::nullopt, std::nullopt, 1, false);
  ASSERT_TRUE(tail.has_value());
  EXPECT_EQ(*tail, "charlie\n");
}

// --- the three `#[ignore]` integration tests: they shell out to the built rtk binary ---

TEST(read, DISABLED_test_read_two_valid_files_concatenated) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  rtk::Path f1 = dir.path().join("one.txt");
  rtk::Path f2 = dir.path().join("two.txt");
  ASSERT_TRUE(rtk::fs::write(f1, "alpha\nbravo\n").is_ok());
  ASSERT_TRUE(rtk::fs::write(f2, "charlie\ndelta\n").is_ok());

  rtk::Command cmd = rtk::core::test_isolation::rtk_command();
  cmd.args({"read", f1.as_str(), f2.as_str()});
  rtk::Result<rtk::Output> output = cmd.output();
  ASSERT_TRUE(output.is_ok());

  EXPECT_TRUE(output.value().status.success());
  std::string stdout_text = output.value().stdout_;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "alpha")) << "first file content missing";
  EXPECT_TRUE(rtk::str::contains(stdout_text, "charlie")) << "second file content missing";
}

TEST(read, DISABLED_test_read_valid_and_nonexistent) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  rtk::Path f1 = dir.path().join("valid.txt");
  ASSERT_TRUE(rtk::fs::write(f1, "valid content\n").is_ok());

  rtk::Command cmd = rtk::core::test_isolation::rtk_command();
  cmd.args({"read", f1.as_str(), "/tmp/rtk_nonexistent_file.txt"});
  rtk::Result<rtk::Output> output = cmd.output();
  ASSERT_TRUE(output.is_ok());

  EXPECT_FALSE(output.value().status.success()) << "should exit non-zero on missing file";
  std::string stdout_text = output.value().stdout_;
  std::string stderr_text = output.value().stderr_;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "valid content"))
      << "valid file should still be printed";
  EXPECT_TRUE(rtk::str::contains(stderr_text, "rtk_nonexistent_file"))
      << "should report missing file on stderr";
}

TEST(read, DISABLED_test_read_stdin_dedup_warning) {
  rtk::Command cmd = rtk::core::test_isolation::rtk_command();
  cmd.args({"read", "-", "-"});
  cmd.stdin(rtk::Stdio::piped());
  rtk::Result<rtk::Output> output = cmd.output();
  ASSERT_TRUE(output.is_ok());

  std::string stderr_text = output.value().stderr_;
  EXPECT_TRUE(rtk::str::contains(stderr_text, "stdin specified more than once"))
      << "should warn about duplicate stdin, got stderr: " << stderr_text;
}

}  // namespace
