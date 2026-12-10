// Port of src/core/stream.rs — the streaming and capturing process runners.
//
// An enum with data (FilterMode, StdinMode) is a tagged class whose static
// functions carry the Rust variant names, so `FilterMode::Passthrough` is
// `FilterMode::Passthrough()` and `if let FilterMode::Streaming(mut f) = m` is
// `if (StreamFilter* f = m.streaming())`. Traits become abstract classes; the
// generic filters over a handler (`BlockStreamFilter<H>`) are templates with H
// the concrete handler type.
#pragma once

#include "compat/io.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef RTK_TEST
#include "compat/regex.hpp"  // Rust: `#[cfg(test)] use regex::Regex;`
#endif

namespace rtk::core::stream {

namespace detail {

/// The `Read` impl of `&[u8]`: the reader a test passes to `read_lines_lossy`.
class SliceReader {
 public:
  explicit SliceReader(std::string_view bytes) : bytes_(bytes) {}
  /// 0 at EOF, as `Read::read` reports it.
  rtk::Result<size_t> read(char* buf, size_t n);

 private:
  std::string_view bytes_;
  size_t pos_ = 0;
};

// test-visible: private in Rust
/// The iterator `read_lines_lossy` returns (`impl Iterator<Item = String>`): the bytes of one
/// reader, one line at a time. `next` is `Iterator::next`, and `false` means the iterator is
/// spent.
template <typename R>
class LossyLines {
 public:
  explicit LossyLines(R reader) : reader_(std::move(reader)) {}

  /// `next()`: the next line without its "\n" and with a trailing "\r" dropped, decoded
  /// through the console code page with lossy UTF-8 as the fallback.
  bool next(std::string& out) {
    if (done_) {
      return false;
    }
    for (;;) {
      const size_t nl = pending_.find('\n');
      if (nl != std::string::npos) {
        std::string line = pending_.substr(0, nl);
        pending_.erase(0, nl + 1);
        if (!line.empty() && line.back() == '\r') {
          line.pop_back();
        }
        out = rtk::core::utils::decode_process_output(line);
        return true;
      }
      std::vector<char> buf(8192);
      auto res = reader_.read(buf.data(), buf.size());
      if (res.is_err()) {
        // `filter_map`'s None arm: this item is skipped and the next one is asked for. A
        // reader that recovers yields its remaining lines; one that never does reports on
        // every call, which is what the Rust loop does too (it has no "stop" state either).
        rtk::io::eprintln("rtk: stream read error: {}", std::move(res).error().to_string());
        continue;
      }
      const size_t got = res.value();
      if (got == 0) {
        done_ = true;
        if (pending_.empty()) {
          return false;
        }
        std::string line = std::move(pending_);
        pending_.clear();
        if (!line.empty() && line.back() == '\r') {
          line.pop_back();
        }
        out = rtk::core::utils::decode_process_output(line);
        return true;
      }
      pending_.append(buf.data(), got);
    }
  }

 private:
  R reader_;
  std::string pending_;
  bool done_ = false;
};

// test-visible: private in Rust
/// Read `reader` line by line, decoding each line through the console code
/// page and falling back to lossy UTF-8 (invalid bytes become U+FFFD) instead
/// of erroring.
///
/// `BufRead::lines()` returns `Err` for a non-UTF-8 line, and callers
/// commonly chain `.map_while(Result::ok)` to skip bad lines — but
/// `map_while` stops at the *first* `None`, so one invalid-UTF-8 line (e.g.
/// OEM/ANSI bytes from a non-English-locale Windows tool) silently discards
/// every line after it too, not just the bad one. This reads raw bytes and
/// never fails on the source encoding, so a garbled line still surfaces
/// instead of vanishing along with everything downstream of it.
///
/// The OEM/ANSI lines this guards against are exactly what
/// [`decode_process_output`](super::utils::decode_process_output) exists to
/// read, so the streamed path decodes them the same way the captured path
/// does rather than going straight to U+FFFD.
template <typename R>
LossyLines<R> read_lines_lossy(R reader) {
  return LossyLines<R>(std::move(reader));
}

}  // namespace detail

class StreamFilter {
 public:
  virtual ~StreamFilter() = default;
  virtual std::optional<std::string> feed_line(std::string_view line) = 0;
  virtual std::string flush() = 0;
  virtual std::optional<std::string> on_exit(int32_t exit_code, std::string_view raw) {
    (void)exit_code;
    (void)raw;
    return std::nullopt;
  }
};

class BlockHandler {
 public:
  virtual ~BlockHandler() = default;
  /// Rewrite a raw line before it is matched or emitted — the place to
  /// strip ANSI escapes for tools that colour by default. Identity unless
  /// a handler opts in, so the rest of the pipeline sees raw bytes.
  ///
  /// `Cow<'a, str>` becomes `std::string`: `Cow::Borrowed(line)` is the copy of
  /// the same bytes, `Cow::Owned(s)` that string.
  virtual std::string normalize_line(std::string_view line) const { return std::string(line); }
  virtual bool should_skip(std::string_view line) = 0;
  virtual bool is_block_start(std::string_view line) = 0;
  virtual bool is_block_continuation(std::string_view line,
                                     const std::vector<std::string>& block) = 0;
  /// `&self` in Rust, so `const` here.
  virtual std::optional<std::string> format_summary(int32_t exit_code,
                                                    std::string_view raw) const = 0;
};

template <typename H>
class BlockStreamFilter : public StreamFilter {
 public:
  explicit BlockStreamFilter(H handler)
      : handler_(std::move(handler)), in_block_(false), blocks_emitted_(0) {}

  std::optional<std::string> feed_line(std::string_view line) override {
    const std::string normalized = handler_.normalize_line(line);
    const std::string_view l = normalized;
    if (handler_.should_skip(l)) {
      return std::nullopt;
    }

    if (handler_.is_block_start(l)) {
      std::optional<std::string> prev = emit_block();
      current_block_.push_back(std::string(l));
      in_block_ = true;
      return prev;
    }
    if (in_block_) {
      if (handler_.is_block_continuation(l, current_block_)) {
        current_block_.push_back(std::string(l));
        return std::nullopt;
      }
      in_block_ = false;
      return emit_block();
    }
    return std::nullopt;
  }

  std::string flush() override { return emit_block().value_or(std::string()); }

  std::optional<std::string> on_exit(int32_t exit_code, std::string_view raw) override {
    return handler_.format_summary(exit_code, raw);
  }

 private:
  std::optional<std::string> emit_block() {
    if (current_block_.empty()) {
      return std::nullopt;
    }
    const std::string block = rtk::str::join(current_block_, "\n");
    current_block_.clear();
    ++blocks_emitted_;
    return fmt::format("{}\n", block);
  }

  H handler_;
  bool in_block_;
  std::vector<std::string> current_block_;
  size_t blocks_emitted_;
};

/// Counterpart to [`BlockHandler`] for line-oriented streams.
///
/// Default behaviour is KEEP — every line is emitted unchanged. Implementors
/// opt in to dropping noise via [`LineHandler::should_skip`] and may capture
/// state for the final summary via [`LineHandler::observe_line`].
class LineHandler {
 public:
  virtual ~LineHandler() = default;
  virtual bool should_skip(std::string_view line) {
    (void)line;
    return false;
  }

  virtual void observe_line(std::string_view line) { (void)line; }

  /// `&self` in Rust, so `const` here.
  virtual std::optional<std::string> format_summary(int32_t exit_code,
                                                    std::string_view raw) const = 0;
};

template <typename H>
class LineStreamFilter : public StreamFilter {
 public:
  explicit LineStreamFilter(H handler) : handler_(std::move(handler)) {}

  std::optional<std::string> feed_line(std::string_view line) override {
    if (handler_.should_skip(line)) {
      return std::nullopt;
    }
    handler_.observe_line(line);
    return fmt::format("{}\n", line);
  }

  std::string flush() override { return std::string(); }

  std::optional<std::string> on_exit(int32_t exit_code, std::string_view raw) override {
    return handler_.format_summary(exit_code, raw);
  }

 private:
  H handler_;
};

#ifdef RTK_TEST
/// `#[cfg(test)] // available for command modules; currently used in tests only`.
///
/// The builder methods take `mut self` and return it, as in Rust, so they are non-const
/// members here: `RegexBlockFilter::new(..).skip_prefix("warning:")` moves the filter
/// through the chain.
class RegexBlockFilter : public BlockHandler {
 public:
  RegexBlockFilter(std::string_view tool_name, std::string_view start_pattern);

  RegexBlockFilter skip_prefix(std::string_view prefix);
  RegexBlockFilter skip_prefixes(const std::vector<std::string_view>& prefixes);

  bool should_skip(std::string_view line) override;
  bool is_block_start(std::string_view line) override;
  bool is_block_continuation(std::string_view line,
                             const std::vector<std::string>& block) override;
  std::optional<std::string> format_summary(int32_t exit_code,
                                            std::string_view raw) const override;

  rtk::Regex start_re;
  /// Rust's field `skip_prefixes`; `skip_prefixes(..)` above is the builder, so it carries a
  /// trailing underscore — the same clash as `RunOptions`' own (see runner.hpp).
  std::vector<std::string> skip_prefixes_;
  std::string tool_name;
  size_t block_count = 0;
};
#endif

class StdinFilter {
 public:
  virtual ~StdinFilter() = default;
  virtual std::optional<std::string> feed_line(std::string_view line) = 0;
  virtual std::string flush() = 0;
};

/// Rust: `pub enum FilterMode<'a>` — `Streaming(Box<dyn StreamFilter + 'a>)`,
/// `Buffered(Box<dyn Fn(&str) -> String + 'a>)`, `CaptureOnly`, `Passthrough`.
class FilterMode {
 public:
  enum class Tag {
    Streaming,
    Buffered,
    CaptureOnly,
    Passthrough,
  };

  static FilterMode Streaming(std::unique_ptr<StreamFilter> filter);
  static FilterMode Buffered(std::function<std::string(std::string_view)> filter_fn);
  static FilterMode CaptureOnly();
  static FilterMode Passthrough();

  FilterMode(FilterMode&&) noexcept = default;
  FilterMode& operator=(FilterMode&&) noexcept = default;

  Tag tag() const { return tag_; }
  /// The boxed filter, or nullptr unless this is `Streaming`.
  StreamFilter* streaming() const { return streaming_.get(); }
  /// Moves the boxed filter out — Rust's `if let FilterMode::Streaming(mut filter) = mode`.
  std::unique_ptr<StreamFilter> take_streaming() { return std::move(streaming_); }
  /// The boxed function, or nullptr unless this is `Buffered`.
  const std::function<std::string(std::string_view)>* buffered() const {
    return buffered_ ? &*buffered_ : nullptr;
  }

 private:
  FilterMode() = default;
  Tag tag_ = Tag::CaptureOnly;
  std::unique_ptr<StreamFilter> streaming_;
  std::optional<std::function<std::string(std::string_view)>> buffered_;
};

/// Rust: `pub enum StdinMode { Inherit, Filter(Box<dyn StdinFilter + Send>), Null }`.
/// `Send` has no C++ counterpart: a `StdinFilter` is handed to the stdin thread
/// as it is.
class StdinMode {
 public:
  enum class Tag {
    Inherit,
    Filter,
    Null,
  };

  static StdinMode Inherit();
  static StdinMode Filter(std::unique_ptr<StdinFilter> filter);
  static StdinMode Null();

  StdinMode(StdinMode&&) noexcept = default;
  StdinMode& operator=(StdinMode&&) noexcept = default;

  Tag tag() const { return tag_; }
  StdinFilter* filter() const { return filter_.get(); }
  std::unique_ptr<StdinFilter> take_filter() { return std::move(filter_); }

 private:
  StdinMode() = default;
  Tag tag_ = Tag::Inherit;
  std::unique_ptr<StdinFilter> filter_;
};

struct StreamResult {
  int32_t exit_code = 0;
  std::string raw;
  std::string raw_stdout;
  std::string raw_stderr;
  std::string filtered;
#ifdef RTK_TEST
  bool success() const { return exit_code == 0; }
#endif
};

// #2375
/// A signal the child relayed, re-raised on the rtk process once its output is out.
void die_by_relayed_signal();

int32_t status_to_exit_code(rtk::ExitStatus status);

// ISSUE #897: ChildGuard RAII prevents zombie processes that caused kernel panic
inline constexpr size_t RAW_CAP = 10'485'760;  // 10 MiB

rtk::Result<StreamResult> run_streaming(rtk::Command& cmd, StdinMode stdin_mode,
                                        FilterMode stdout_mode);

struct CaptureResult {
  std::string stdout;
  std::string stderr;
  int32_t exit_code = 0;

  bool success() const { return exit_code == 0; }

  std::string combined() const { return fmt::format("{}{}", stdout, stderr); }
};

rtk::Result<CaptureResult> exec_capture(rtk::Command& cmd);

/// Like [`exec_capture`] but inherits stdin so a wrapped engine can read a piped stdin, and
/// without the usage guard: its callers pass the caller's argv through verbatim or decide on
/// it first.
rtk::Result<CaptureResult> exec_capture_stdin(rtk::Command& cmd);

/// Buffered capture with verbatim decoded streams, stdin and cancellation relay.
///
/// Unlike the line-oriented streaming runner, this preserves CRLF and a missing
/// final newline and does not cap either stream. The caller must emit the result,
/// flush its output, then call [`die_by_relayed_signal`], as the shared runner does.
rtk::Result<CaptureResult> exec_capture_stdin_with_relay(rtk::Command& cmd);

/// Like [`exec_capture`] without the usage guard, for an argv whose `--help`, `--version` or
/// `-h` is not the caller asking the tool for its usage: a probe RTK runs for itself, or a
/// command whose flags RTK does not read. A caller that has already answered the usage
/// question on the caller's own argv uses it too.
rtk::Result<CaptureResult> exec_capture_unguarded(rtk::Command& cmd);

/// Raw-byte capture result, for callers that must control decoding themselves —
/// e.g. non-UTF-8 output that [`exec_capture`]'s `from_utf8_lossy` would corrupt.
struct CaptureBytes {
  std::string stdout;
  std::string stderr;
  int32_t exit_code = 0;

  bool success() const { return exit_code == 0; }
};

/// Like [`exec_capture`] but returns raw bytes so the caller decides how to decode.
rtk::Result<CaptureBytes> exec_capture_bytes(rtk::Command& cmd);

#ifdef RTK_TEST
/// `pub(crate) mod tests`: the helpers other modules' test modules import.
namespace tests {

/// Feeds `input`'s lines, then the flush and the exit summary, through `filter` — the loop the
/// streaming runner runs, for a test that has only text.
std::string run_block_filter(StreamFilter& filter, std::string_view input, int32_t exit_code);

/// `run_block_filter`'s twin for a line-oriented filter; private to the test module in Rust and
/// in `stream::tests` here because the module's own tests reach it.
std::string run_line_filter(StreamFilter& filter, std::string_view input, int32_t exit_code);

}  // namespace tests
#endif

}  // namespace rtk::core::stream

