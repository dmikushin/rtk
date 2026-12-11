// The port of `#[cfg(test)] mod tests` in src/core/stream.rs. Every test keeps its Rust
// name and its assertions; the helpers the Rust test module defines (LineFilter,
// UpperHandler, TestHandler, CargoLikeHandler, CountingLineHandler, run_line_filter) are
// here too, since only the tests use them.
#include "core/stream.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rtk::core::stream {
namespace {

using detail::LossyLines;
using detail::read_lines_lossy;
using detail::SliceReader;

/// The `FailingReader` the Rust test module defines: good lines, then one genuine I/O error
/// (distinct from clean EOF), then EOF.
class FailingReader {
 public:
  explicit FailingReader(std::string data) : data_(std::move(data)) {}

  rtk::Result<size_t> read(char* buf, size_t n) {
    if (pos_ >= data_.size()) {
      if (!failed_) {
        failed_ = true;
        return rtk::Err(rtk::Error::msg("simulated read failure"));
      }
      return static_cast<size_t>(0);
    }
    const size_t left = data_.size() - pos_;
    const size_t take = left < n ? left : n;
    std::memcpy(buf, data_.data() + pos_, take);
    pos_ += take;
    return take;
  }

 private:
  std::string data_;
  size_t pos_ = 0;
  bool failed_ = false;
};

/// `read_lines_lossy(&bytes[..]).collect::<Vec<String>>()`.
std::vector<std::string> collect_lines(std::string_view bytes) {
  std::vector<std::string> lines;
  for (auto it = read_lines_lossy(SliceReader(bytes));;) {
    std::string line;
    if (!it.next(line)) {
      break;
    }
    lines.push_back(std::move(line));
  }
  return lines;
}

template <typename R>
std::vector<std::string> collect_lines_reader(R reader) {
  std::vector<std::string> lines;
  for (auto it = read_lines_lossy(std::move(reader));;) {
    std::string line;
    if (!it.next(line)) {
      break;
    }
    lines.push_back(std::move(line));
  }
  return lines;
}

/// `struct LineFilter<F: FnMut(&str) -> Option<String>>` — a `StreamFilter` over a closure.
class LineFilter : public StreamFilter {
 public:
  explicit LineFilter(std::function<std::optional<std::string>(std::string_view)> f)
      : f_(std::move(f)) {}

  std::optional<std::string> feed_line(std::string_view line) override { return f_(line); }

  std::string flush() override { return std::string(); }

 private:
  std::function<std::optional<std::string>(std::string_view)> f_;
};

std::string lower_upper(std::string_view l) {
  // `l.to_uppercase()`
  return rtk::str::to_uppercase(l);
}

// ---- read_lines_lossy ---------------------------------------------------------

TEST(Stream, test_read_lines_lossy_preserves_lines_after_invalid_utf8) {
  // Line 2 contains a lone 0xE3 byte (the cp850 case from the bug report).
  // `BufRead::lines().map_while(Result::ok)` would stop at that Err and
  // silently lose line 3 as well — not just the bad byte.
  std::string data;
  data.append("ERRO A: ascii\n");
  const char bad[] = {'E', 'R', 'R', 'O', ' ', 'B', ':', ' ', static_cast<char>(0xE3), '\n'};
  data.append(bad, sizeof bad);
  data.append("ERRO C: ascii again\n");

  const std::vector<std::string> lines = collect_lines(data);
  ASSERT_EQ(lines.size(), 3u) << rtk::str::debug(rtk::str::join(lines, ", "));
  EXPECT_EQ(lines[0], "ERRO A: ascii");
  EXPECT_TRUE(rtk::str::starts_with(lines[1], "ERRO B: ")) << lines[1];
  EXPECT_TRUE(rtk::str::contains(lines[1], U'\uFFFD')) << lines[1];
  EXPECT_EQ(lines[2], "ERRO C: ascii again");
}

TEST(Stream, test_read_lines_lossy_strips_crlf) {
  const std::vector<std::string> lines = collect_lines("a\r\nb\n");
  const std::vector<std::string> expected{"a", "b"};
  EXPECT_EQ(lines, expected);
}

TEST(Stream, test_read_lines_lossy_no_trailing_newline) {
  const std::vector<std::string> lines = collect_lines("only line");
  const std::vector<std::string> expected{"only line"};
  EXPECT_EQ(lines, expected);
}

TEST(Stream, test_read_lines_lossy_empty_input) {
  const std::vector<std::string> lines = collect_lines("");
  EXPECT_TRUE(lines.empty());
}

TEST(Stream, test_read_lines_lossy_stops_on_io_error_without_panicking) {
  // The two good lines are still yielded; the simulated failure after them must not panic
  // or hang -- it just ends the iterator, same as clean EOF would, but via the Err arm
  // instead of Ok(0).
  const std::vector<std::string> lines =
      collect_lines_reader(FailingReader("line one\nline two\n"));
  const std::vector<std::string> expected{"line one", "line two"};
  EXPECT_EQ(lines, expected);
}

// ---- status_to_exit_code ------------------------------------------------------

TEST(Stream, test_exit_code_zero) {
  rtk::ExitStatus status = rtk::Command("true").status().unwrap();
  EXPECT_EQ(status_to_exit_code(status), 0);
}

TEST(Stream, test_exit_code_nonzero) {
  rtk::ExitStatus status = rtk::Command("false").status().unwrap();
  EXPECT_EQ(status_to_exit_code(status), 1);
}

TEST(Stream, test_exit_code_signal_kill) {
  rtk::Child child = rtk::Command("sleep").arg("60").spawn().unwrap();
  (void)child.kill().unwrap();
  rtk::ExitStatus status = child.wait().unwrap();
  EXPECT_EQ(status_to_exit_code(status), 137);
}

// ---- exec_capture -------------------------------------------------------------

TEST(Stream, test_exec_capture_decodes_and_reports_exit_code) {
  rtk::Command cmd("false");
  const CaptureResult captured = exec_capture(cmd).expect("spawn");
  EXPECT_EQ(captured.exit_code, 1);
  EXPECT_FALSE(captured.success());
}

/// A signal-killed child keeps the `128 + signal` code that `exit_code_from_output` reports,
/// so callers that moved off a hand-rolled `.output()` neither lose the code nor the stderr
/// diagnostic with it.
TEST(Stream, test_exec_capture_reports_signal_exit_code) {
  // `kill -TERM $$` makes the shell terminate itself by signal 15.
  rtk::Command cmd("sh");
  cmd.arg("-c").arg("kill -TERM $$");
  const CaptureResult captured = exec_capture(cmd).expect("spawn");
  EXPECT_EQ(captured.exit_code, 128 + 15);
}

// ---- LineFilter ---------------------------------------------------------------

TEST(Stream, test_line_filter_passes_lines) {
  LineFilter f([](std::string_view l) -> std::optional<std::string> {
    return fmt::format("{}\n", lower_upper(l));
  });
  EXPECT_EQ(f.feed_line("hello"), std::optional<std::string>("HELLO\n"));
}

TEST(Stream, test_line_filter_drops_lines) {
  LineFilter f([](std::string_view l) -> std::optional<std::string> {
    if (rtk::str::starts_with(l, '#')) {
      return std::nullopt;
    }
    return std::string(l);
  });
  EXPECT_EQ(f.feed_line("# comment"), std::nullopt);
  EXPECT_EQ(f.feed_line("code"), std::optional<std::string>("code"));
}

TEST(Stream, test_line_filter_flush_empty) {
  LineFilter f(
      [](std::string_view l) -> std::optional<std::string> { return std::string(l); });
  EXPECT_EQ(f.flush(), std::string());
}

// ---- StreamResult -------------------------------------------------------------

TEST(Stream, test_stream_result_success) {
  StreamResult r{};
  r.exit_code = 0;
  EXPECT_TRUE(r.success());
}

TEST(Stream, test_stream_result_failure) {
  StreamResult r{};
  r.exit_code = 1;
  EXPECT_FALSE(r.success());
}

TEST(Stream, test_stream_result_signal_not_success) {
  StreamResult r{};
  r.exit_code = 137;
  EXPECT_FALSE(r.success());
}

// ---- run_streaming ------------------------------------------------------------

TEST(Stream, test_run_streaming_passthrough_echo) {
  rtk::Command cmd("echo");
  cmd.arg("hello");
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::Passthrough()).unwrap();
  EXPECT_EQ(result.exit_code, 0);
  // Passthrough inherits TTY — raw/filtered are empty
  EXPECT_TRUE(result.raw.empty());
}

TEST(Stream, test_run_streaming_exit_code_preserved) {
  rtk::Command cmd("sh");
  cmd.args({"-c", "exit 42"});
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::Passthrough()).unwrap();
  EXPECT_EQ(result.exit_code, 42);
}

TEST(Stream, test_run_streaming_exit_code_zero) {
  rtk::Command cmd("true");
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::Passthrough()).unwrap();
  EXPECT_EQ(result.exit_code, 0);
  EXPECT_TRUE(result.success());
}

TEST(Stream, test_run_streaming_exit_code_one) {
  rtk::Command cmd("false");
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::Passthrough()).unwrap();
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_FALSE(result.success());
}

TEST(Stream, test_run_streaming_streaming_filter_drops_lines) {
  rtk::Command cmd("printf");
  cmd.arg("a\nb\nc\n");
  auto filter = std::make_unique<LineFilter>(
      [](std::string_view l) -> std::optional<std::string> {
        if (l == "b") {
          return std::nullopt;
        }
        return fmt::format("{}\n", l);
      });
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::Streaming(std::move(filter))).unwrap();
  EXPECT_TRUE(rtk::str::contains(result.filtered, 'a'));
  EXPECT_FALSE(rtk::str::contains(result.filtered, 'b'));
  EXPECT_TRUE(rtk::str::contains(result.filtered, 'c'));
  EXPECT_EQ(result.exit_code, 0);
}

TEST(Stream, test_run_streaming_buffered_filter) {
  rtk::Command cmd("printf");
  cmd.arg("line1\nline2\nline3\n");
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(),
                    FilterMode::Buffered(
                        [](std::string_view s) { return rtk::str::to_uppercase(s); }))
          .unwrap();
  EXPECT_TRUE(rtk::str::contains(result.filtered, "LINE1"));
  EXPECT_TRUE(rtk::str::contains(result.filtered, "LINE2"));
  EXPECT_EQ(result.exit_code, 0);
}

TEST(Stream, test_run_streaming_raw_cap_at_10mb) {
  rtk::Command cmd("sh");
  // ~11 MiB of 80-char lines (fast: fewer lines than `yes | head -6M`)
  cmd.args({"-c",
            "dd if=/dev/zero bs=1024 count=11264 2>/dev/null | tr '\\0' 'a' | fold -w 80"});
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::CaptureOnly()).unwrap();
  EXPECT_TRUE(result.raw.size() <= 10'485'760 + 100)
      << "raw should be capped at ~10 MiB, got " << result.raw.size() << " bytes";
  EXPECT_TRUE(result.raw.size() > 1'000'000) << "Should have captured significant data";
}

TEST(Stream, test_run_streaming_stderr_cap_at_10mb) {
  rtk::Command cmd("sh");
  // ~11 MiB on stderr, nothing on stdout
  cmd.args({"-c",
            "dd if=/dev/zero bs=1024 count=11264 2>/dev/null | tr '\\0' 'a' | fold -w 80 1>&2"});
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::CaptureOnly()).unwrap();
  // raw = raw_stdout + raw_stderr; stdout is empty so raw ≈ stderr size
  EXPECT_TRUE(result.raw.size() <= RAW_CAP + 200)
      << "stderr in raw should be capped at ~10 MiB, got " << result.raw.size() << " bytes";
}

TEST(Stream, test_child_guard_prevents_zombie) {
  rtk::Command cmd("true");
  rtk::Result<StreamResult> result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::CaptureOnly());
  EXPECT_TRUE(result.is_ok());
  EXPECT_EQ(std::move(result).unwrap().exit_code, 0);
}

TEST(Stream, test_run_streaming_null_stdin_cat) {
  rtk::Command cmd("cat");
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::Passthrough()).unwrap();
  EXPECT_EQ(result.exit_code, 0);
}

TEST(Stream, test_run_streaming_raw_contains_stdout) {
  rtk::Command cmd("echo");
  cmd.arg("test_output_xyz");
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::CaptureOnly()).unwrap();
  EXPECT_TRUE(rtk::str::contains(result.raw, "test_output_xyz"));
}

TEST(Stream, test_run_streaming_capture_only_filtered_equals_raw) {
  rtk::Command cmd("echo");
  cmd.arg("check_equality");
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::CaptureOnly()).unwrap();
  EXPECT_EQ(rtk::str::trim(result.filtered), rtk::str::trim(result.raw_stdout));
}

// ---- CaptureResult ------------------------------------------------------------

TEST(Stream, test_exec_capture_success) {
  rtk::Command cmd("echo");
  cmd.arg("hello_capture");
  const CaptureResult result = exec_capture(cmd).unwrap();
  EXPECT_TRUE(result.success());
  EXPECT_EQ(result.exit_code, 0);
  EXPECT_TRUE(rtk::str::contains(result.stdout, "hello_capture"));
}

TEST(Stream, test_exec_capture_failure) {
  rtk::Command cmd("false");
  const CaptureResult result = exec_capture(cmd).unwrap();
  EXPECT_FALSE(result.success());
  EXPECT_EQ(result.exit_code, 1);
}

TEST(Stream, test_exec_capture_stderr) {
  rtk::Command cmd("sh");
  cmd.args({"-c", "echo err_msg >&2"});
  const CaptureResult result = exec_capture(cmd).unwrap();
  EXPECT_TRUE(rtk::str::contains(result.stderr, "err_msg"));
}

TEST(Stream, test_exec_capture_combined) {
  rtk::Command cmd("sh");
  cmd.args({"-c", "echo out_msg; echo err_msg >&2"});
  const CaptureResult result = exec_capture(cmd).unwrap();
  const std::string combined = result.combined();
  EXPECT_TRUE(rtk::str::contains(combined, "out_msg"));
  EXPECT_TRUE(rtk::str::contains(combined, "err_msg"));
}

TEST(Stream, test_capture_result_combined_empty) {
  CaptureResult r{};
  EXPECT_EQ(r.combined(), "");
}

// ---- run_block_filter ---------------------------------------------------------

/// `run_block_filter(filter, input, exit_code)`, defined in the header's `tests` namespace.
std::string run_block(StreamFilter& filter, std::string_view input, int32_t exit_code) {
  return tests::run_block_filter(filter, input, exit_code);
}

std::string run_line(StreamFilter& filter, std::string_view input, int32_t exit_code) {
  return tests::run_line_filter(filter, input, exit_code);
}

struct UpperHandler : BlockHandler {
  std::string normalize_line(std::string_view line) const override {
    return rtk::str::to_uppercase(line);
  }
  bool should_skip(std::string_view line) override {
    (void)line;
    return false;
  }
  bool is_block_start(std::string_view line) override {
    return rtk::str::starts_with(line, "ERR");
  }
  bool is_block_continuation(std::string_view line,
                             const std::vector<std::string>& block) override {
    (void)block;
    return rtk::str::starts_with(line, "  ");
  }
  std::optional<std::string> format_summary(int32_t exit_code,
                                            std::string_view raw) const override {
    (void)exit_code;
    (void)raw;
    return std::nullopt;
  }
};

TEST(Stream, block_handler_normalize_line_feeds_matching_and_emission) {
  // Both the match and the emitted block see the normalized line.
  BlockStreamFilter<UpperHandler> f{UpperHandler()};
  const std::string out = run_block(f, "err: one\n  detail\nnoise\n", 0);
  EXPECT_EQ(out, "ERR: ONE\n  DETAIL\n");
}

struct TestHandler : BlockHandler {
  bool should_skip(std::string_view line) override {
    return rtk::str::starts_with(line, "SKIP");
  }
  bool is_block_start(std::string_view line) override {
    return rtk::str::starts_with(line, "ERROR");
  }
  bool is_block_continuation(std::string_view line,
                             const std::vector<std::string>& block) override {
    (void)block;
    return rtk::str::starts_with(line, "  ");
  }
  std::optional<std::string> format_summary(int32_t exit_code,
                                            std::string_view raw) const override {
    (void)exit_code;
    (void)raw;
    return std::optional<std::string>("DONE\n");
  }
};

TEST(Stream, test_block_filter_emits_blocks) {
  BlockStreamFilter<TestHandler> f{TestHandler()};
  const std::string input =
      "SKIP noise\nERROR first\n  detail1\nnon-block\nERROR second\n  detail2\n";
  const std::string result = run_block(f, input, 0);
  EXPECT_TRUE(rtk::str::contains(result, "ERROR first\n  detail1")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "ERROR second\n  detail2")) << result;
  EXPECT_FALSE(rtk::str::contains(result, "SKIP")) << result;
  EXPECT_TRUE(rtk::str::ends_with(result, "DONE\n")) << result;
}

TEST(Stream, test_block_filter_no_blocks) {
  BlockStreamFilter<TestHandler> f{TestHandler()};
  const std::string result = run_block(f, "nothing here\njust text\n", 0);
  EXPECT_EQ(result, "DONE\n");
}

TEST(Stream, test_regex_block_filter_emits_blocks) {
  RegexBlockFilter handler("test", R"re(^error\[)re");
  BlockStreamFilter<RegexBlockFilter> f{std::move(handler)};
  const std::string input =
      "ok line\nerror[E0308]: mismatched types\n  expected `u32`\nok again\nerror[E0599]: "
      "no method\n  help: try\n";
  const std::string result = run_block(f, input, 1);
  EXPECT_TRUE(rtk::str::contains(result, "error[E0308]: mismatched types\n  expected `u32`"))
      << result;
  EXPECT_TRUE(rtk::str::contains(result, "error[E0599]: no method\n  help: try")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "test: 2 blocks in output")) << result;
}

TEST(Stream, test_regex_block_filter_skip_prefix) {
  RegexBlockFilter handler = RegexBlockFilter("test", R"re(^error)re").skip_prefix("warning:");
  BlockStreamFilter<RegexBlockFilter> f{std::move(handler)};
  const std::string input = "warning: unused var\nerror: bad type\n  detail\nwarning: dead code\n";
  const std::string result = run_block(f, input, 1);
  EXPECT_TRUE(rtk::str::contains(result, "error: bad type")) << result;
  EXPECT_FALSE(rtk::str::contains(result, "warning:")) << result;
}

TEST(Stream, test_regex_block_filter_no_blocks) {
  RegexBlockFilter handler("mytest", R"re(^FAIL)re");
  BlockStreamFilter<RegexBlockFilter> f{std::move(handler)};
  const std::string result = run_block(f, "all passed\nok\n", 0);
  EXPECT_EQ(result, "mytest: no errors found\n");
}

TEST(Stream, test_regex_block_filter_indent_continuation) {
  RegexBlockFilter handler("test", R"re(^ERR)re");
  BlockStreamFilter<RegexBlockFilter> f{std::move(handler)};
  const std::string input = "ERR space indent\n  two spaces\n\ttab indent\nnon-indent\n";
  const std::string result = run_block(f, input, 1);
  EXPECT_TRUE(rtk::str::contains(result, "ERR space indent\n  two spaces\n\ttab indent"))
      << result;
  EXPECT_FALSE(rtk::str::contains(result, "non-indent")) << result;
}

TEST(Stream, test_regex_block_filter_multiple_skip_prefixes) {
  RegexBlockFilter handler = RegexBlockFilter("test", R"re(^error)re")
                                 .skip_prefixes({"note:", "warning:", "help:"});
  BlockStreamFilter<RegexBlockFilter> f{std::move(handler)};
  const std::string input =
      "note: see docs\nwarning: unused\nhelp: try this\nerror: fatal\n  details\n";
  const std::string result = run_block(f, input, 1);
  EXPECT_FALSE(rtk::str::contains(result, "note:")) << result;
  EXPECT_FALSE(rtk::str::contains(result, "warning:")) << result;
  EXPECT_FALSE(rtk::str::contains(result, "help:")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "error: fatal\n  details")) << result;
}

TEST(Stream, test_streaming_filters_both_fds_and_routes_to_correct_fd) {
  rtk::Command cmd("sh");
  cmd.args({"-c",
            "echo 'error[E0308]: type mismatch'; echo '   Compiling foo v1.0' >&2; echo '   "
            "Downloading bar v2.0' >&2; echo '   Finished dev' >&2; echo 'real error on "
            "stderr' >&2"});

  struct CargoLikeHandler : BlockHandler {
    bool should_skip(std::string_view line) override {
      const std::string_view trimmed = rtk::str::trim_start(line);
      return rtk::str::starts_with(trimmed, "Compiling") ||
             rtk::str::starts_with(trimmed, "Downloading") ||
             rtk::str::starts_with(trimmed, "Finished");
    }
    bool is_block_start(std::string_view line) override {
      return rtk::str::starts_with(line, "error");
    }
    bool is_block_continuation(std::string_view line,
                               const std::vector<std::string>& block) override {
      (void)block;
      return rtk::str::starts_with(line, ' ');
    }
    std::optional<std::string> format_summary(int32_t, std::string_view) const override {
      return std::nullopt;
    }
  };

  auto filter = std::make_unique<BlockStreamFilter<CargoLikeHandler>>(CargoLikeHandler());
  const StreamResult result =
      run_streaming(cmd, StdinMode::Null(), FilterMode::Streaming(std::move(filter))).unwrap();

  EXPECT_TRUE(rtk::str::contains(result.filtered, "error[E0308]"))
      << "filtered should contain stdout errors, got: " << result.filtered;
  EXPECT_FALSE(rtk::str::contains(result.filtered, "Compiling"))
      << "cargo noise should be filtered out, got: " << result.filtered;
  EXPECT_FALSE(rtk::str::contains(result.filtered, "Downloading"))
      << "cargo noise should be filtered out, got: " << result.filtered;
  EXPECT_TRUE(rtk::str::contains(result.raw_stderr, "Compiling"))
      << "raw_stderr should capture all stderr lines";
  EXPECT_TRUE(rtk::str::contains(result.raw_stderr, "real error on stderr"))
      << "raw_stderr should capture all stderr lines";
}

// ---- LineHandler / LineStreamFilter -------------------------------------------

struct CountingLineHandler : LineHandler {
  std::vector<std::string> observed;
  std::vector<std::string> skip_prefixes;
  std::string summary_tag;

  bool should_skip(std::string_view line) override {
    for (const std::string& p : skip_prefixes) {
      if (rtk::str::starts_with(line, p)) {
        return true;
      }
    }
    return false;
  }

  void observe_line(std::string_view line) override { observed.emplace_back(line); }

  std::optional<std::string> format_summary(int32_t exit_code,
                                            std::string_view raw) const override {
    (void)raw;
    return fmt::format("{}: {} kept, exit={}\n", summary_tag, observed.size(), exit_code);
  }
};

TEST(Stream, test_line_filter_defaults_keep_all) {
  struct DefaultHandler : LineHandler {
    std::optional<std::string> format_summary(int32_t, std::string_view) const override {
      return std::nullopt;
    }
  };
  LineStreamFilter<DefaultHandler> f{DefaultHandler()};
  const std::string result = run_line(f, "a\nb\nc\n", 0);
  EXPECT_EQ(result, "a\nb\nc\n");
}

TEST(Stream, test_line_filter_skip_drops_matching_lines) {
  CountingLineHandler handler;
  handler.skip_prefixes = {"NOISE:"};
  handler.summary_tag = "demo";
  LineStreamFilter<CountingLineHandler> f{std::move(handler)};
  const std::string input = "NOISE: progress 10%\nkeep me\nNOISE: progress 90%\nalso keep\n";
  const std::string result = run_line(f, input, 0);
  EXPECT_FALSE(rtk::str::contains(result, "NOISE:")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "keep me\n"));
  EXPECT_TRUE(rtk::str::contains(result, "also keep\n"));
  EXPECT_TRUE(rtk::str::contains(result, "demo: 2 kept, exit=0\n"));
}

TEST(Stream, test_line_filter_summary_propagates_exit_code) {
  CountingLineHandler handler;
  handler.summary_tag = "demo";
  LineStreamFilter<CountingLineHandler> f{std::move(handler)};
  const std::string result = run_line(f, "one\n", 42);
  EXPECT_TRUE(rtk::str::contains(result, "exit=42")) << result;
}

TEST(Stream, test_line_filter_observe_only_called_for_kept_lines) {
  CountingLineHandler handler;
  handler.skip_prefixes = {"DROP"};
  handler.summary_tag = "demo";
  LineStreamFilter<CountingLineHandler> f{std::move(handler)};
  const std::string result = run_line(f, "DROP a\nDROP b\nkeep\n", 0);
  // Only "keep" was observed, so summary says "1 kept"
  EXPECT_TRUE(rtk::str::contains(result, "demo: 1 kept")) << result;
}

}  // namespace
}  // namespace rtk::core::stream
