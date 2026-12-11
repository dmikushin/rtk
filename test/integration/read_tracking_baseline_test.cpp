// Port of tests/read_tracking_baseline_test.rs.
//
// What `rtk read` books in the savings history, read back from the row it
// wrote: the raw side (`input_tokens`) must describe the same span as the
// printed output, so a window the user asked for is never counted as a saving
// and a filter's real saving is never erased.

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/db.hpp"

#include <fmt/format.h>

namespace {

using rtk::core::db::Connection;
using rtk::core::db::Params;

/// The one row `rtk read` wrote. `#[derive(Debug, Clone, Copy)]`.
struct Row {
  int64_t input = 0;
  int64_t output = 0;

  friend bool operator==(const Row&, const Row&) = default;
  /// `{row:?}`, as `#[derive(Debug)]` spells it.
  std::string debug() const { return fmt::format("Row {{ input: {}, output: {} }}", input, output); }
};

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

/// A home of the test's own, so every read starts from an empty history.
auto home() { return rtk::test::tempdir(); }

/// Run `rtk read <args>`, feeding `stdin` when given, and return what it
/// printed with the row it booked. Every row must be non-negative.
std::pair<std::string, Row> read(const rtk::Path& home, const std::vector<std::string>& args,
                                 std::optional<std::string_view> stdin_text) {
  const rtk::Path db = home.join(rtk::Path("rtk.db"));
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("read")
      .args(args)
      .current_dir(home.as_str())
      .env("HOME", home.as_str())
      .env("RTK_DB_PATH", db.as_str())
      .env("XDG_CONFIG_HOME", home.join(rtk::Path(".config")).as_str())
      .env("XDG_DATA_HOME", home.join(rtk::Path(".local")).join(rtk::Path("share")).as_str())
      .stdout(rtk::Stdio::piped())
      .stderr(rtk::Stdio::piped())
      .stdin(stdin_text ? rtk::Stdio::piped() : rtk::Stdio::null());
  rtk::Child child = cmd.spawn().expect("spawn rtk read");
  if (stdin_text) {
    auto pipe = rtk::expect(child.take_stdin(), "stdin pipe");
    pipe.write_all(*stdin_text).expect("feed stdin");
  }
  const rtk::Output out = std::move(child).wait_with_output().expect("wait rtk read");
  if (!out.status.success()) {
    rtk::panic(fmt::format("rtk read {} failed: {}", debug_args(args),
                           rtk::str::from_utf8_lossy(out.stderr_)));
  }

  Connection conn = Connection::open(db).expect("open tracking db");
  std::tuple<int64_t, int64_t, int64_t> counted =
      conn
          .query_row("SELECT COUNT(*), MAX(input_tokens), MAX(output_tokens) FROM commands",
                     Params{}, [](const rtk::core::db::Row& r) -> rtk::Result<std::tuple<int64_t, int64_t, int64_t>> {
                       return std::make_tuple(RTK_TRY(r.get<int64_t>(0)),
                                              RTK_TRY(r.get<int64_t>(1)),
                                              RTK_TRY(r.get<int64_t>(2)));
                     })
          .expect("read the commands row");
  const int64_t count = std::get<0>(counted);
  const int64_t input = std::get<1>(counted);
  const int64_t output = std::get<2>(counted);
  if (count != 1) {
    rtk::panic(fmt::format("rtk read {} booked {} rows, expected one", debug_args(args), count));
  }
  const Row row{input, output};
  if (!(row.input >= row.output)) {
    rtk::panic(fmt::format("rtk read {} booked a negative saving: {}", debug_args(args),
                           row.debug()));
  }
  return {rtk::str::from_utf8_lossy(out.stdout_), row};
}

/// rtk's token estimate of `text`, so a row can be compared with a span.
int64_t tokens(std::string_view text) { return static_cast<int64_t>((text.size() + 3) / 4); }

/// Fifty distinct lines, long enough that a window is a small part of it.
std::string plain_text() {
  std::string out;
  for (int i = 1; i <= 50; ++i) {
    out += fmt::format("line {:02} with some padding so a window is a small share\n", i);
  }
  return out;
}

/// A Rust file whose comments `--level minimal` strips, with a comment on
/// every other line to the very end, so any window of the raw text holds some.
std::string commented_rust() {
  std::string out;
  for (int i = 1; i <= 20; ++i) {
    out += fmt::format(
        "// comment {} that minimal filtering strips from what is shown to the reader\n"
        "let value_{} = compute_{}();\n",
        i, i, i);
  }
  return out;
}

std::string write(const rtk::Path& home, std::string_view name, std::string_view text) {
  const rtk::Path path = home.join(rtk::Path(name));
  rtk::fs::write(path, text).expect("write fixture");
  return path.to_string_lossy();
}

TEST(read_tracking_baseline_test, file_windows_book_the_window_on_both_sides) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::string text = plain_text();
  const int64_t whole = tokens(text);
  for (const std::vector<std::string>& window :
       std::vector<std::vector<std::string>>{
           {"--head-lines", "3"}, {"--tail-lines", "3"}, {"--max-lines", "3"},
           {"-n", "--tail-lines", "3"}}) {
    auto home_dir = home();
    const std::string path = write(home_dir.path(), "plain.txt", text);
    std::vector<std::string> args{path};
    args.insert(args.end(), window.begin(), window.end());
    const Row row = read(home_dir.path(), args, std::nullopt).second;
    EXPECT_EQ(row.input, row.output)
        << debug_args(window) << ": a window the user asked for is not a saving: " << row.debug();
    EXPECT_TRUE(row.input * 4 < whole)
        << debug_args(window) << ": the raw side must be the window, not the file: " << row.debug()
        << ", file " << whole;
  }
}

TEST(read_tracking_baseline_test, stdin_windows_book_the_window_on_both_sides) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::string text = plain_text();
  const int64_t whole = tokens(text);
  for (const std::vector<std::string>& window :
       std::vector<std::vector<std::string>>{
           {"--tail-lines", "3"}, {"--max-lines", "3"}, {"-n", "--tail-lines", "3"}}) {
    auto home_dir = home();
    std::vector<std::string> args{"-"};
    args.insert(args.end(), window.begin(), window.end());
    const Row row = read(home_dir.path(), args, text).second;
    EXPECT_EQ(row.input, row.output)
        << "stdin " << debug_args(window) << ": a window the user asked for is not a saving: "
        << row.debug();
    EXPECT_TRUE(row.input * 4 < whole)
        << "stdin " << debug_args(window) << ": the raw side must be the window, not the input: "
        << row.debug() << ", input " << whole;
  }
}

TEST(read_tracking_baseline_test, filtered_window_books_only_the_filter_saving) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::string text = commented_rust();
  const int64_t whole = tokens(text);
  auto home_dir = home();
  const std::string path = write(home_dir.path(), "commented.rs", text);
  auto [stdout_text, row] = read(home_dir.path(), {path, "--level", "minimal", "--tail-lines", "4"},
                                 std::nullopt);
  EXPECT_FALSE(rtk::str::contains(stdout_text, "// comment"))
      << "minimal filtering strips the comments: " << rtk::str::debug(stdout_text);
  EXPECT_TRUE(row.input > row.output)
      << "the comments the filter removed from the window are a saving: " << row.debug();
  EXPECT_TRUE(row.input * 4 < whole) << "the raw side is the window of the file, not the file: "
                                     << row.debug() << ", file " << whole;
}

TEST(read_tracking_baseline_test, max_lines_shown_as_cat_books_no_saving) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // Three lines: the truncation marker makes the cut version longer than
  // the file, so never_worse prints the file as cat would.
  const std::string text = "one\ntwo\nthree\n";
  auto home_dir = home();
  const std::string path = write(home_dir.path(), "short.txt", text);
  auto [stdout_text, row] = read(home_dir.path(), {path, "--max-lines", "2"}, std::nullopt);
  EXPECT_EQ(stdout_text, text) << "never_worse prints the whole file";
  EXPECT_EQ(row.input, row.output) << "what cat prints is no saving: " << row.debug();
  EXPECT_EQ(row.input, tokens(text)) << "the row is the file: " << row.debug();
}

TEST(read_tracking_baseline_test, max_lines_that_cuts_nothing_books_the_filter_saving) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // The filter leaves two lines, which fit the window: the window removed
  // nothing, so the saving is the filter's, against the whole file.
  const std::string text =
      "// first comment stripped by minimal\n// second comment stripped by minimal\nfn alpha() {}\nfn bravo() {}\n";
  auto home_dir = home();
  const std::string path = write(home_dir.path(), "tiny.rs", text);
  auto [stdout_text, row] =
      read(home_dir.path(), {path, "--level", "minimal", "--max-lines", "2"}, std::nullopt);
  EXPECT_FALSE(rtk::str::contains(stdout_text, "comment"))
      << "comments are stripped: " << rtk::str::debug(stdout_text);
  EXPECT_EQ(row.input, tokens(text)) << "the raw side is the whole file: " << row.debug();
  EXPECT_EQ(row.output, tokens(stdout_text))
      << "the output side is what was printed: " << row.debug();
  EXPECT_TRUE(row.input > row.output) << "the filter's saving is kept: " << row.debug();
}

TEST(read_tracking_baseline_test, stdin_max_lines_that_cuts_nothing_books_the_filter_saving) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // Minimal trims the blank lines whatever the language, leaving exactly as
  // many lines as the window holds: the window removed nothing, so the
  // saving is the filter's, against the whole input.
  const std::string text = "\n\n\n\nfn alpha() {}\nfn bravo() {}\n\n\n\n";
  auto home_dir = home();
  auto [stdout_text, row] =
      read(home_dir.path(), {"-", "--level", "minimal", "--max-lines", "2"}, text);
  std::vector<std::string> got;
  for (std::string_view line : rtk::str::lines(stdout_text)) got.emplace_back(line);
  EXPECT_EQ(got, (std::vector<std::string>{"fn alpha() {}", "fn bravo() {}"}))
      << "the blank lines are trimmed";
  EXPECT_EQ(row.input, tokens(text)) << "the raw side is the whole input: " << row.debug();
  EXPECT_EQ(row.output, tokens(stdout_text))
      << "the output side is what was printed: " << row.debug();
  EXPECT_TRUE(row.input > row.output) << "the filter's saving is kept: " << row.debug();
}

TEST(read_tracking_baseline_test, max_lines_that_cuts_books_the_windowed_file) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  const std::string text = plain_text();
  auto home_dir = home();
  const std::string path = write(home_dir.path(), "plain.txt", text);
  auto [stdout_text, row] = read(home_dir.path(), {path, "--max-lines", "5"}, std::nullopt);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "more lines"))
      << "the window cut: " << rtk::str::debug(stdout_text);
  EXPECT_EQ(row.input, row.output)
      << "a cut the user asked for is no saving: " << row.debug();
}

TEST(read_tracking_baseline_test, max_lines_prints_the_filtered_content_not_a_raw_window) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  // The tracking baseline is a windowed copy of the raw content. It is only
  // ever recorded: what is printed stays the filtered content.
  const std::string text =
      "short\n// a comment that minimal filtering should strip\na_very_long_real_code_line_that_should_still_print();\n";
  auto home_dir = home();
  const std::string path = write(home_dir.path(), "leak.rs", text);
  const std::string stdout_text =
      read(home_dir.path(), {path, "--level", "minimal", "--max-lines", "2"}, std::nullopt).first;
  EXPECT_FALSE(rtk::str::contains(stdout_text, "// a comment"))
      << "the comment must be filtered out, not leak in via the raw baseline: "
      << rtk::str::debug(stdout_text);
  EXPECT_TRUE(rtk::str::contains(stdout_text, "a_very_long_real_code_line_that_should_still_print();"))
      << "the filtered code line is printed: " << rtk::str::debug(stdout_text);
}

}  // namespace
