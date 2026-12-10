// Port of src/core/runner.rs.
//
// `Cow<'a, str>` (the return of `with_hint`, `terminated`, `forwarded_stderr`) becomes
// `std::string`: borrowed-or-owned is an allocation detail, and the bytes are the same.
// `#[cfg(test)]` items (only `filter_errors`) are `#ifdef RTK_TEST`, as in the Rust file.
#include "core/runner.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/path.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

// NOT TRANSLATED 1:1 — `asks_for_usage` below.
//
// Rust starts `asks_for_usage` by stripping Cargo's prefix options with
// `crate::cmds::rust::cargo_cmd::CargoCommand::parse`, so `cargo -C dir install --version 1.2.3`
// is read with the CARGO_INSTALL grammar, where `--version` takes a value and is not a usage
// request. That header does not exist yet (the command filters are the last modules to be
// ported) and its signature is not knowable from here, so the strip is not emitted rather than
// guessed: the whole argv is scanned instead. The only divergence it causes is an invocation
// carrying a Cargo prefix option together with a value-taking usage spelling — there the
// request is reported where Rust reports none. See the report accompanying this port.

#include <fmt/format.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::core::runner {

namespace {

/// `text` under a trailing newline, and none at all when it is empty.
///
/// Only ever adds the missing one: a text that ends in a blank line keeps it,
/// since the blank line is the command's output and not a stray terminator.
std::string terminated(std::string_view text) {
  if (text.empty() || rtk::str::ends_with(text, '\n')) {
    return std::string(text);
  }
  return fmt::format("{}\n", text);
}

/// `#[derive(Debug)]` of a `Vec<_>` of strings: `["a", "b"]`, or `[]` when empty. This is
/// `{:?}` on `Vec<OsString>` in `run_passthrough`, where every element is valid UTF-8.
std::string debug_list(const std::vector<std::string>& items) {
  std::string out = "[";
  for (size_t i = 0; i < items.size(); i++) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(items[i]);
  }
  out += "]";
  return out;
}

/// [`emit_guarded`], with the guard waived when `raw` is one of `clean_outputs`
/// (see [`guard_stdout`]).
std::string emit(std::string_view filtered, std::optional<std::string_view> hint,
                 std::string_view raw, const std::vector<std::string_view>& clean_outputs) {
  const std::string shown = detail::guarded_output(filtered, hint, raw, clean_outputs);
  rtk::io::print("{}", shown);
  return shown;
}

}  // namespace

std::string emit_guarded(std::string_view filtered, std::optional<std::string_view> hint,
                         std::string_view raw) {
  return emit(filtered, hint, raw, {});
}

std::string with_hint(std::string_view filtered, std::optional<std::string_view> hint) {
  if (hint.has_value()) {
    return fmt::format("{}{}", terminated(filtered), *hint);
  }
  return std::string(filtered);
}

std::string print_with_hint(std::string_view filtered, std::string_view tee_raw,
                            std::string_view guard_raw, std::string_view tee_label,
                            int32_t exit_code) {
  auto hint = rtk::core::tee::tee_and_hint(tee_raw, tee_label, exit_code);
  return emit_guarded(filtered, hint ? std::optional<std::string_view>(*hint) : std::nullopt,
                      guard_raw);
}

namespace detail {

std::string guarded_output(std::string_view filtered, std::optional<std::string_view> hint,
                           std::string_view raw,
                           const std::vector<std::string_view>& clean_outputs) {
  std::string body = with_hint(filtered, hint);
  // Both sides weighed as they will be printed. The printer's terminator is paid by
  // whichever form wins, so charging it to one side only decides close calls on a
  // byte that is not the difference between them.
  body = terminated(body);
  const std::string raw_terminated = terminated(raw);
  return std::string(guard_stdout(raw_terminated, body, clean_outputs));
}

/// The stdout to show: `filtered`, unless it costs more tokens than `raw`.
///
/// A `raw` that is exactly one of `clean_outputs` is the empty form of a format rtk injected,
/// not output the user asked for, so the filter's summary is shown even though it is longer.
std::string_view guard_stdout(std::string_view raw, std::string_view filtered,
                              const std::vector<std::string_view>& clean_outputs) {
  const std::string_view trimmed = rtk::str::trim(raw);
  for (std::string_view clean : clean_outputs) {
    if (clean == trimmed) {
      return filtered;
    }
  }
  return rtk::core::guard::never_worse(raw, filtered);
}

}  // namespace detail

RunOptions RunOptions::with_tee(std::string_view label) {
  RunOptions opts{};
  opts.tee_label = label;
  return opts;
}

RunOptions RunOptions::unguarded_help() {
  // `mut self` in Rust: the receiver is the value being built, so it is returned.
  this->unguarded_help_ = true;
  return *this;
}

RunOptions RunOptions::stdout_only() {
  RunOptions opts{};
  opts.filter_stdout_only = true;
  return opts;
}

RunOptions RunOptions::tee(std::string_view label) {
  this->tee_label = label;
  return *this;
}

RunOptions RunOptions::early_exit_on_failure() {
  this->skip_filter_on_failure = true;
  return *this;
}

RunOptions RunOptions::no_trailing_newline() {
  this->no_trailing_newline_ = true;
  return *this;
}

RunOptions RunOptions::inherit_stdin() {
  this->inherit_stdin_ = true;
  return *this;
}

RunOptions RunOptions::clean_outputs(const std::vector<std::string_view>& outputs) {
  this->clean_outputs_ = outputs;
  return *this;
}

namespace detail {

std::string forwarded_stderr(
    std::string_view stderr_, int32_t exit_code, std::string_view shown_stdout,
    const std::function<std::optional<std::string>(std::string_view)>& recovery_hint) {
  if (exit_code != 0 || rtk::str::trim(shown_stdout).empty()) {
    return std::string(stderr_);
  }
  // Below the recovery store's own floor there is nothing to gain and a file to write for
  // it: the store would hold a stderr smaller than the note and hint that point at it, and
  // every write evicts an older entry. `tsc_cmd` declines on the same threshold.
  if (stderr_.size() < rtk::core::tee::MIN_TEE_SIZE) {
    return std::string(stderr_);
  }
  const auto tail = last_lines_offset(stderr_, MAX_FORWARDED_STDERR_LINES);
  if (!tail.has_value()) {
    return std::string(stderr_);
  }
  const size_t offset = tail->first;
  const size_t held_back = tail->second;
  auto hint = recovery_hint(stderr_);
  if (!hint.has_value()) {
    return std::string(stderr_);
  }
  const std::string capped = fmt::format(
      "... (+{} earlier stderr {} not shown)\n{}{}\n", held_back,
      held_back == 1 ? "line" : "lines", rtk::str::slice(stderr_, offset), *hint);
  if (capped.size() >= stderr_.size()) {
    return std::string(stderr_);
  }
  return capped;
}

std::optional<std::pair<size_t, size_t>> last_lines_offset(std::string_view text, size_t n) {
  const size_t line_count = rtk::str::lines(text).size();
  if (line_count < n) {
    return std::nullopt;
  }
  const size_t skipped = line_count - n;
  if (!(skipped > 0)) {
    return std::nullopt;
  }
  // `text.match_indices('\n').nth(skipped - 1)`
  const std::vector<size_t> newlines = rtk::str::match_indices(text, "\n");
  if (newlines.size() < skipped) {
    return std::nullopt;
  }
  return std::make_pair(newlines[skipped - 1] + 1, skipped);
}

}  // namespace detail

RunMode RunMode::Filtered(CaptureFilter filter_fn) {
  RunMode mode;
  mode.tag_ = Tag::Filtered;
  mode.filtered_ = std::move(filter_fn);
  return mode;
}

RunMode RunMode::FilteredWithExit(ExitAwareCaptureFilter filter_fn) {
  RunMode mode;
  mode.tag_ = Tag::FilteredWithExit;
  mode.filtered_with_exit_ = std::move(filter_fn);
  return mode;
}

RunMode RunMode::Streamed(std::unique_ptr<rtk::core::stream::StreamFilter> filter) {
  RunMode mode;
  mode.tag_ = Tag::Streamed;
  mode.streamed_ = std::move(filter);
  return mode;
}

RunMode RunMode::Passthrough() {
  RunMode mode;
  mode.tag_ = Tag::Passthrough;
  return mode;
}

namespace {

/// Rust's `run_captured_filter`: generic over `F: Fn(&str, i32) -> String` there, and
/// `F` here.
rtk::Result<int32_t> run_captured_filter(
    rtk::Command cmd, std::string_view tool_name, std::string_view cmd_label,
    const std::function<std::string(std::string_view, int32_t)>& filter_fn, RunOptions& opts,
    const rtk::core::tracking::TimedExecution& timer) {
  rtk::core::stream::StdinMode stdin_mode = opts.inherit_stdin_
                                                ? rtk::core::stream::StdinMode::Inherit()
                                                : rtk::core::stream::StdinMode::Null();
  auto result = RTK_TRY(rtk::core::stream::run_streaming(
                            cmd, std::move(stdin_mode),
                            rtk::core::stream::FilterMode::CaptureOnly())
                            .with_context([&] { return fmt::format("Failed to run {}", tool_name); }));

  const int32_t exit_code = result.exit_code;
  const std::string& raw = result.raw;
  const std::string& raw_stdout = result.raw_stdout;

  if (opts.skip_filter_on_failure && exit_code != 0) {
    if (!rtk::str::trim(result.raw_stdout).empty()) {
      rtk::io::print("{}", result.raw_stdout);
    }
    if (!rtk::str::trim(result.raw_stderr).empty()) {
      rtk::io::eprint("{}", result.raw_stderr);
    }
    timer.track(cmd_label, fmt::format("rtk {}", cmd_label), raw, raw);
    return exit_code;
  }

  const std::string& text_to_filter = opts.filter_stdout_only ? raw_stdout : raw;
  const std::string filtered = filter_fn(text_to_filter, exit_code);

  const std::string& raw_for_tracking = opts.filter_stdout_only ? raw_stdout : raw;

  // The guard governs the stdout rtk replaces. stderr is forwarded separately below, and
  // only ever shrinks there, so it cannot push the total past what the command emitted.
  std::string shown;
  if (opts.tee_label.has_value()) {
    const std::string_view label = *opts.tee_label;
    shown = print_with_hint(filtered, raw, raw_for_tracking, label, exit_code);
  } else if (opts.no_trailing_newline_) {
    // The filters that opt out own their line endings: what they return is already
    // exactly what the command would have printed, terminator included.
    std::string guarded =
        std::string(detail::guard_stdout(raw_for_tracking, filtered, opts.clean_outputs_));
    rtk::io::print("{}", guarded);
    shown = std::move(guarded);
  } else {
    shown = emit(filtered, std::nullopt, raw_for_tracking, opts.clean_outputs_);
  }

  // Stdout-only filters parse structured stdout; stderr still carries diagnostics
  // (config errors, missing linters) that the user needs.
  std::optional<std::string> forwarded;
  if (opts.filter_stdout_only && !rtk::str::trim(result.raw_stderr).empty()) {
    const std::string_view tee_base = opts.tee_label.value_or(tool_name);
    forwarded = detail::forwarded_stderr(
        result.raw_stderr, exit_code, shown,
        [&](std::string_view stderr_view) {
          return rtk::core::tee::force_tee_hint(stderr_view,
                                                fmt::format("{}-stderr", tee_base));
        });
  }
  if (forwarded.has_value()) {
    rtk::io::eprint("{}", *forwarded);
  }

  // Forwarded stderr reaches the user just as much as stdout does, so counting only
  // stdout would book a passed-through stream as if the filter had removed it.
  const std::string emitted =
      forwarded.has_value() ? fmt::format("{}{}", shown, *forwarded) : shown;
  timer.track(cmd_label, fmt::format("rtk {}", cmd_label), raw, emitted);
  return exit_code;
}

rtk::Result<int32_t> run_inner(rtk::Command& cmd, std::string_view tool_name,
                               std::string_view args_display, RunMode& mode, RunOptions& opts) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  const std::string cmd_label = rtk::core::shell::with_args(tool_name, args_display);

  switch (mode.tag()) {
    case RunMode::Tag::Filtered: {
      CaptureFilter filter_fn = std::move(*mode.filtered());
      // `move |text, _| filter_fn(text)`
      std::function<std::string(std::string_view, int32_t)> adapted =
          [filter_fn = std::move(filter_fn)](std::string_view text, int32_t) {
            return filter_fn(text);
          };
      return run_captured_filter(std::move(cmd), tool_name, cmd_label, adapted, opts, timer);
    }
    case RunMode::Tag::FilteredWithExit: {
      ExitAwareCaptureFilter filter_fn = std::move(*mode.filtered_with_exit());
      std::function<std::string(std::string_view, int32_t)> adapted =
          [filter_fn = std::move(filter_fn)](std::string_view text, int32_t exit_code) {
            return filter_fn(text, exit_code);
          };
      return run_captured_filter(std::move(cmd), tool_name, cmd_label, adapted, opts, timer);
    }
    case RunMode::Tag::Streamed: {
      auto result = RTK_TRY(
          rtk::core::stream::run_streaming(
              cmd, rtk::core::stream::StdinMode::Null(),
              rtk::core::stream::FilterMode::Streaming(mode.take_streamed()))
              .with_context([&] { return fmt::format("Failed to run {}", tool_name); }));

      if (opts.tee_label.has_value()) {
        auto hint = rtk::core::tee::tee_and_hint(result.raw, *opts.tee_label, result.exit_code);
        if (hint.has_value()) {
          rtk::io::println("{}", *hint);
        }
      }

      timer.track(cmd_label, fmt::format("rtk {}", cmd_label), result.raw, result.filtered);
      return result.exit_code;
    }
    case RunMode::Tag::Passthrough: {
      auto result = RTK_TRY(
          rtk::core::stream::run_streaming(cmd, rtk::core::stream::StdinMode::Inherit(),
                                           rtk::core::stream::FilterMode::Passthrough())
              .with_context([&] { return fmt::format("Failed to run {}", tool_name); }));

      timer.track_passthrough(cmd_label, rtk::core::tracking::passthrough_label(cmd_label));
      return result.exit_code;
    }
  }
  // Rust's `match` over the four variants has no fifth arm; reaching here is impossible.
  rtk::panic("unreachable: RunMode tag");
}

}  // namespace

rtk::Result<int32_t> run(rtk::Command cmd, std::string_view tool_name,
                         std::string_view args_display, RunMode mode, RunOptions opts) {
  RunMode effective = std::move(mode);
  if (!opts.unguarded_help_ && requests_help(cmd)) {
    effective = RunMode::Passthrough();
  }
  rtk::Result<int32_t> result =
      run_inner(cmd, tool_name, args_display, effective, opts);
  // #2375
  rtk::core::stream::die_by_relayed_signal();
  return result;
}

rtk::Result<int32_t> run_filtered(rtk::Command cmd, std::string_view tool_name,
                                  std::string_view args_display, const CaptureFilter& filter_fn,
                                  RunOptions opts) {
  return run(std::move(cmd), tool_name, args_display, RunMode::Filtered(filter_fn),
             std::move(opts));
}

rtk::Result<int32_t> run_filtered_with_exit(rtk::Command cmd, std::string_view tool_name,
                                            std::string_view args_display,
                                            const ExitAwareCaptureFilter& filter_fn,
                                            RunOptions opts) {
  return run(std::move(cmd), tool_name, args_display, RunMode::FilteredWithExit(filter_fn),
             std::move(opts));
}

rtk::Result<int32_t> run_passthrough(std::string_view tool, const std::vector<std::string>& args,
                                     uint8_t verbose) {
  if (verbose > 0) {
    rtk::io::eprintln("{} passthrough: {}", tool, debug_list(args));
  }
  rtk::Command cmd = rtk::core::utils::resolved_command(tool);
  rtk::core::utils::child_args(cmd, args);
  const std::string args_str = rtk::core::tracking::args_display(args);
  return run(std::move(cmd), tool, args_str, RunMode::Passthrough(), RunOptions{});
}

rtk::Result<int32_t> run_streamed(rtk::Command cmd, std::string_view tool_name,
                                  std::string_view args_display,
                                  std::unique_ptr<rtk::core::stream::StreamFilter> filter,
                                  RunOptions opts) {
  return run(std::move(cmd), tool_name, args_display, RunMode::Streamed(std::move(filter)),
             std::move(opts));
}

namespace detail {

HelpSpelling help_spelling(std::string_view stem, std::optional<std::string_view> first) {
  // `!matches!(stem, "psql" | "ls" | "tree" | "grep")`
  const bool short_h = !(stem == "psql" || stem == "ls" || stem == "tree" || stem == "grep");

  const rtk::core::arg_tokenizer::Grammar* grammar = &POSIX_BARE;
  if (stem == "dotnet") {
    grammar = &MSBUILD_BARE;
  } else if (stem == "cargo" && first == std::optional<std::string_view>("install")) {
    grammar = &CARGO_INSTALL;
  } else if (stem == "git") {
    grammar = &GIT;
  }

  // `match (stem, first.unwrap_or_default()) { .. }`
  const std::string_view first_or_default = first.value_or(std::string_view());
  const bool past_boundary =
      stem == "npx" ||
      ((stem == "cargo" && (first_or_default == "test" || first_or_default == "bench" ||
                            first_or_default == "run" || first_or_default == "nextest")) ||
       (stem == "go" && (first_or_default == "test" || first_or_default == "run")) ||
       (stem == "uv" && first_or_default == "run") ||
       ((stem == "npm" || stem == "pnpm" || stem == "yarn" || stem == "bun") &&
        (first_or_default == "run" || first_or_default == "exec" ||
         first_or_default == "test")));

  std::vector<std::string_view> whole_arg;
  if (stem == "go") {
    whole_arg.push_back("-help");
  }

  HelpSpelling spelling;
  spelling.short_h = short_h;
  spelling.grammar = grammar;
  spelling.past_boundary = past_boundary;
  spelling.whole_arg = std::move(whole_arg);
  return spelling;
}

}  // namespace detail

namespace {

bool names_usage(std::span<const rtk::core::arg_tokenizer::Token> tokens,
                 const std::vector<std::string>& args, const detail::HelpSpelling& spelling) {
  for (const auto& t : tokens) {
    const std::optional<std::string_view> arg =
        t.source_index < args.size() ? std::optional<std::string_view>(args[t.source_index])
                                     : std::nullopt;
    bool whole_arg_hit = false;
    for (std::string_view w : spelling.whole_arg) {
      if (arg == std::optional<std::string_view>(w)) {
        whole_arg_hit = true;
        break;
      }
    }
    if (whole_arg_hit) {
      return true;
    }
    switch (t.kind) {
      case rtk::core::arg_tokenizer::TokenKind::Long: {
        const bool names_a_meta = t.text == "help" || t.text == "version" || t.text == "?" ||
                                  (spelling.short_h && t.text == "h");
        if (names_a_meta && !t.linked.has_value() &&
            // `--version=1.2.3` on a flag that carries a value names a version too.
            (!t.attached.has_value() || !t.value_spec().has_value())) {
          return true;
        }
        break;
      }
      case rtk::core::arg_tokenizer::TokenKind::Short:
        if (spelling.short_h && t.text == "h" &&
            arg == std::optional<std::string_view>("-h")) {
          return true;
        }
        break;
      default:
        break;
    }
  }
  return false;
}

bool asks_for_usage(std::string_view stem, const std::vector<std::string>& argv) {
  // Cargo's prefix does not change the command's existing help/version semantics.
  //
  // Rust strips it here with `CargoCommand::parse(args)` and scans `&args[index..]`. That
  // module is not translated yet (see the note at the top of this file), so the slice is the
  // whole argv, which differs only for an invocation carrying a Cargo prefix option.
  //
  //   let args = if stem == "cargo" && let Some((_, index)) = CargoCommand::parse(args) {
  //       &args[index..]
  //   } else {
  //       args
  //   };

  const std::optional<std::string_view> first =
      !argv.empty() ? std::optional<std::string_view>(argv.front()) : std::nullopt;
  const detail::HelpSpelling spelling = detail::help_spelling(stem, first);
  const std::vector<rtk::core::arg_tokenizer::Token> tokens =
      rtk::core::arg_tokenizer::tokenize_grammar(argv, *spelling.grammar);
  if (names_usage(rtk::core::arg_tokenizer::before_dashdash(tokens), argv, spelling)) {
    return true;
  }
  if (!spelling.past_boundary) {
    return false;
  }
  std::optional<size_t> boundary;
  for (const auto& t : tokens) {
    if (t.kind == rtk::core::arg_tokenizer::TokenKind::DashDash) {
      boundary = t.source_index;
      break;
    }
  }
  if (!boundary.has_value()) {
    return false;
  }
  // `&args[boundary + 1..]`
  const size_t start = *boundary + 1;
  const std::vector<std::string> forwarded(argv.begin() + static_cast<std::ptrdiff_t>(start),
                                           argv.end());
  const std::vector<rtk::core::arg_tokenizer::Token> inner =
      rtk::core::arg_tokenizer::tokenize(forwarded);
  detail::HelpSpelling forwarded_spelling;
  forwarded_spelling.short_h = true;
  forwarded_spelling.grammar = &detail::POSIX_BARE;
  forwarded_spelling.past_boundary = false;
  forwarded_spelling.whole_arg = {};
  return names_usage(rtk::core::arg_tokenizer::before_dashdash(inner), forwarded,
                     forwarded_spelling);
}

}  // namespace

bool requests_help(const rtk::Command& cmd) {
  const std::optional<std::string> stem_opt = rtk::Path(cmd.get_program()).file_stem();
  const std::string_view stem = stem_opt ? std::string_view(*stem_opt) : std::string_view();
  const std::vector<std::string>& args = cmd.get_args();
  return asks_for_usage(stem, args);
}

bool requests_help_args(std::string_view tool, const std::vector<std::string>& args) {
  const std::optional<std::string> stem_opt = rtk::Path(tool).file_stem();
  const std::string_view stem = stem_opt ? std::string_view(*stem_opt) : tool;
  return asks_for_usage(stem, args);
}

// Ecosystem-agnostic err/test command runners. Used by cargo, bun, deno, and the
// shell-string wrappers in cmds::rust::runner.

namespace {

const rtk::Regex& ERROR_RE_0() {
  static const rtk::Regex re(R"((?i)^.*error[\s:\[].*$)");
  return re;
}
const rtk::Regex& ERROR_RE_1() {
  static const rtk::Regex re(R"((?i)^.*\berr\b.*$)");
  return re;
}
const rtk::Regex& ERROR_RE_2() {
  static const rtk::Regex re(R"((?i)^.*warning[\s:\[].*$)");
  return re;
}
const rtk::Regex& ERROR_RE_3() {
  static const rtk::Regex re(R"((?i)^.*\bwarn\b.*$)");
  return re;
}
const rtk::Regex& ERROR_RE_4() {
  static const rtk::Regex re(R"((?i)^.*failed.*$)");
  return re;
}
const rtk::Regex& ERROR_RE_5() {
  static const rtk::Regex re(R"((?i)^.*failure.*$)");
  return re;
}
const rtk::Regex& ERROR_RE_6() {
  static const rtk::Regex re(R"((?i)^.*exception.*$)");
  return re;
}
const rtk::Regex& ERROR_RE_7() {
  static const rtk::Regex re(R"((?i)^.*panic.*$)");
  return re;
}
const rtk::Regex& ERROR_RE_8() {
  static const rtk::Regex re(R"(^error\[E\d+\]:.*$)");
  return re;
}
const rtk::Regex& ERROR_RE_9() {
  static const rtk::Regex re(R"(^\s*--> .*:\d+:\d+$)");
  return re;
}
const rtk::Regex& ERROR_RE_10() {
  static const rtk::Regex re(R"(^Traceback.*$)");
  return re;
}
const rtk::Regex& ERROR_RE_11() {
  static const rtk::Regex re(R"(^\s*File ".*", line \d+.*$)");
  return re;
}
const rtk::Regex& ERROR_RE_12() {
  static const rtk::Regex re(R"(^\s*at .*:\d+:\d+.*$)");
  return re;
}
const rtk::Regex& ERROR_RE_13() {
  static const rtk::Regex re(R"(^.*\.go:\d+:.*$)");
  return re;
}

/// `static ERROR_PATTERNS: LazyLock<Vec<Regex>>`, in the Rust file's order. A function-local
/// static vector is the `LazyLock`: every pattern is in it, in order, exactly once.
const std::vector<const rtk::Regex*>& ERROR_PATTERNS() {
  static const std::vector<const rtk::Regex*> patterns = {
      // Generic errors
      &ERROR_RE_0(), &ERROR_RE_1(), &ERROR_RE_2(), &ERROR_RE_3(), &ERROR_RE_4(), &ERROR_RE_5(),
      &ERROR_RE_6(), &ERROR_RE_7(),
      // Rust specific
      &ERROR_RE_8(), &ERROR_RE_9(),
      // Python
      &ERROR_RE_10(), &ERROR_RE_11(),
      // JavaScript/TypeScript
      &ERROR_RE_12(),
      // Go
      &ERROR_RE_13(),
  };
  return patterns;
}

bool is_error_line(std::string_view line) {
  for (const rtk::Regex* p : ERROR_PATTERNS()) {
    if (p->is_match(line)) return true;
  }
  return false;
}

class ErrorStreamFilter : public rtk::core::stream::StreamFilter {
 public:
  static ErrorStreamFilter new_() { return ErrorStreamFilter(); }

  std::optional<std::string> feed_line(std::string_view line) override {
    const bool is_error = is_error_line(line);
    if (is_error) {
      in_error_block_ = true;
      blank_count_ = 0;
      emitted_any_ = true;
      return fmt::format("{}\n", line);
    } else if (in_error_block_) {
      if (rtk::str::trim(line).empty()) {
        blank_count_ += 1;
        if (blank_count_ >= 2) {
          in_error_block_ = false;
          return std::nullopt;
        } else {
          emitted_any_ = true;
          return fmt::format("{}\n", line);
        }
      } else if (rtk::str::starts_with(line, ' ') || rtk::str::starts_with(line, '\t')) {
        blank_count_ = 0;
        emitted_any_ = true;
        return fmt::format("{}\n", line);
      } else {
        in_error_block_ = false;
        return std::nullopt;
      }
    } else {
      return std::nullopt;
    }
  }

  std::string flush() override { return std::string(); }

  std::optional<std::string> on_exit(int32_t exit_code, std::string_view raw) override {
    if (emitted_any_) {
      return std::nullopt;
    }
    if (exit_code == 0) {
      return std::string("[ok] Command completed successfully (no errors)");
    } else {
      std::string msg = fmt::format("[FAIL] Command failed (exit code: {})\n", exit_code);
      const std::vector<std::string_view> lines = rtk::str::lines(raw);
      // `lines.iter().rev().take(10).rev()`
      const size_t take = lines.size() < size_t{10} ? lines.size() : size_t{10};
      for (size_t i = lines.size() - take; i < lines.size(); i++) {
        msg += fmt::format("  {}\n", lines[i]);
      }
      return msg;
    }
  }

 private:
  bool in_error_block_ = false;
  size_t blank_count_ = 0;
  bool emitted_any_ = false;
};

}  // namespace

rtk::Result<int32_t> run_err_cmd(rtk::Command cmd, std::string_view tool, std::string_view display,
                                 std::string_view tee_label, uint8_t verbose) {
  if (verbose > 0) {
    rtk::io::eprintln("Running: {}", display);
  }
  return run_streamed(std::move(cmd), tool, display,
                      std::make_unique<ErrorStreamFilter>(ErrorStreamFilter::new_()),
                      RunOptions::with_tee(tee_label).unguarded_help());
}

namespace {

template <typename Render>
int32_t report_unrunnable(std::string_view tool, std::string_view display,
                          const rtk::core::shell::Unrunnable& outcome, uint8_t verbose,
                          Render&& render) {
  if (verbose > 0) {
    rtk::io::eprintln("Running: {}", display);
  }
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  const std::string rendered = render(outcome.message, outcome.code);
  rtk::io::println("{}", rtk::str::trim_end(rendered));

  const std::string label = fmt::format("{} {}", tool, display);
  timer.track(label, fmt::format("rtk {}", label), outcome.message, rendered);
  return outcome.code;
}

}  // namespace

int32_t run_err_unrunnable(std::string_view tool, std::string_view display,
                           const rtk::core::shell::Unrunnable& outcome, uint8_t verbose) {
  return report_unrunnable(tool, display, outcome, verbose,
                           [](std::string_view raw, int32_t code) {
                             ErrorStreamFilter filter = ErrorStreamFilter::new_();
                             return filter.on_exit(code, raw).value_or(std::string());
                           });
}

int32_t run_test_unrunnable(std::string_view tool, std::string_view display,
                            const rtk::core::shell::Unrunnable& outcome, TestEcosystem eco,
                            uint8_t verbose) {
  return report_unrunnable(tool, display, outcome, verbose,
                           [eco](std::string_view raw, int32_t) {
                             return detail::extract_test_summary(raw, eco);
                           });
}

TestEcosystem detect(std::string_view command) {
  if (rtk::str::contains(command, "cargo test")) {
    return TestEcosystem::Cargo;
  } else if (rtk::str::contains(command, "pytest")) {
    return TestEcosystem::Pytest;
  } else if (rtk::str::contains(command, "jest") || rtk::str::contains(command, "npm test") ||
             rtk::str::contains(command, "yarn test")) {
    return TestEcosystem::Jest;
  } else if (rtk::str::contains(command, "bun test")) {
    return TestEcosystem::Bun;
  } else if (rtk::str::contains(command, "deno test")) {
    return TestEcosystem::Deno;
  } else if (rtk::str::contains(command, "go test")) {
    return TestEcosystem::Go;
  } else {
    return TestEcosystem::Unknown;
  }
}

bool is_watch_mode(const std::vector<std::string>& args) {
  for (const auto& a : args) {
    if (a == "--watch" || rtk::str::starts_with(a, "--watch=")) {
      return true;
    }
  }
  return false;
}

rtk::Result<int32_t> run_test_cmd(rtk::Command cmd, std::string_view tool, std::string_view display,
                                  std::string_view tee_label, TestEcosystem eco, uint8_t verbose,
                                  bool caller_named_command) {
  if (verbose > 0) {
    rtk::io::eprintln("Running tests: {}", display);
  }
  CaptureFilter filter = [eco](std::string_view raw) {
    return detail::extract_test_summary(raw, eco);
  };
  return run_filtered(std::move(cmd), tool, display, filter,
                      caller_named_command ? RunOptions::with_tee(tee_label).unguarded_help()
                                           : RunOptions::with_tee(tee_label));
}

#ifdef RTK_TEST
namespace detail {

std::string filter_errors(std::string_view output) {
  std::vector<std::string> result;
  bool in_error_block = false;
  size_t blank_count = 0;

  for (std::string_view line : rtk::str::lines(output)) {
    const bool is_an_error_line = is_error_line(line);

    if (is_an_error_line) {
      in_error_block = true;
      blank_count = 0;
      result.push_back(std::string(line));
    } else if (in_error_block) {
      if (rtk::str::trim(line).empty()) {
        blank_count += 1;
        if (blank_count >= 2) {
          in_error_block = false;
        } else {
          result.push_back(std::string(line));
        }
      } else if (rtk::str::starts_with(line, ' ') || rtk::str::starts_with(line, '\t')) {
        result.push_back(std::string(line));
        blank_count = 0;
      } else {
        in_error_block = false;
      }
    }
  }

  return rtk::str::join(result, "\n");
}

}  // namespace detail
#endif

namespace detail {

namespace {

/// Whether a block's ending vouches for it. `Vouched` means the ending itself
/// attributes the block to a real failure (bun's `(fail)` marker).
enum class Close {
  Vouched,
  Plain,
};

/// Whether the runner is currently printing its own diagnostics or relaying the
/// test's stdout.
enum class Section {
  Trusted,
  Untrusted,
};

const rtk::Regex& DENO_TS_ERROR() {
  static const rtk::Regex re(R"(^TS\d+ \[ERROR\]:)");
  return re;
}

/// `BUN_RAN_FOOTER`, "Ran 4 tests across 1 file. [12.00ms]".
const rtk::Regex& BUN_RAN_FOOTER() {
  static const rtk::Regex re(R"(^Ran \d+ test)");
  return re;
}

/// `BUN_BAILED_OUT`, "Bailed out after 1 failure".
const rtk::Regex& BUN_BAILED_OUT() {
  static const rtk::Regex re(R"(^Bailed out after \d+ failure)");
  return re;
}

/// `BUN_SNAPSHOT_LINE`, "snapshots: +1 added", "1 snapshots, 4 expect() calls".
const rtk::Regex& BUN_SNAPSHOT_LINE() {
  static const rtk::Regex re(R"(^(?:snapshots:\s|\d+ snapshots?,))");
  return re;
}

/// `BUN_FAILURE_MARKER`, "(fail) name [1.86ms]", "✗ name [200.27ms]".
const rtk::Regex& BUN_FAILURE_MARKER() {
  static const rtk::Regex re(R"(^(?:\(fail\)|✗)\s.*\[[\d.]+(?:µ|m)?s\]$)");
  return re;
}

/// `DENO_FAILURE_ENTRY`, "name => file:line:col".
const rtk::Regex& DENO_FAILURE_ENTRY() {
  static const rtk::Regex re(R"(^\S.* => \S+:\d+:\d+$)");
  return re;
}

}  // namespace

const rtk::Regex& BUN_COVERAGE_HEADER() {
  static const rtk::Regex re(R"(^File\s*\|.*%\s*Funcs)");
  return re;
}

std::optional<bool> deno_output_fence(std::string_view trimmed) {
  if (!rtk::str::starts_with(trimmed, "-----") || !rtk::str::contains(trimmed, "output")) {
    return std::nullopt;
  }
  return !rtk::str::contains(trimmed, "output end");
}

bool is_bun_count_line(std::string_view trimmed) {
  const std::vector<std::string_view> parts = rtk::str::split_whitespace(trimmed);
  // `matches!((parts.next(), parts.next(), parts.next()), (Some(count),
  // Some("pass" | "fail" | "skip" | "todo" | "error"), None) if
  // count.chars().all(|c| c.is_ascii_digit()))`
  if (parts.size() != 2) {
    return false;
  }
  const std::string_view count = parts[0];
  const std::string_view word = parts[1];
  if (!(word == "pass" || word == "fail" || word == "skip" || word == "todo" ||
        word == "error")) {
    return false;
  }
  if (count.empty()) {
    return false;
  }
  for (char32_t c : rtk::str::chars(count)) {
    if (!rtk::str::is_ascii_digit(c)) {
      return false;
    }
  }
  return true;
}

namespace {

/// Which lines belong to a real failure rather than to the test's own stdout.
///
/// Bun and deno answer the same questions (what opens a diagnostic block, what
/// closes it and whether that ending vouches for it, and where the runner's own
/// output begins and ends), so they share one engine
/// and differ only in this table. As two separate state machines they drifted:
/// a guard added on one side had to be rediscovered on the other, and deno had
/// no proof rule at all, reporting passing suites as failed.
struct BlockPolicy {
  /// Opens a diagnostic block. Opening also closes any block already open.
  bool (*opens)(std::string_view);
  /// Ends the current block. A vouched close is the runner's own marker
  /// claiming what came before it.
  std::optional<Close> (*closes)(std::string_view);
  /// Keeps a line inside the block. Separator rules are noise.
  bool (*keeps)(std::string_view);
  /// Moves in and out of the region where the runner prints its own
  /// diagnostics. A block opened outside it needs a vouched close to count.
  std::optional<Section> (*section)(std::string_view);
};

/// Buffers a diagnostic block until something decides whether the runner wrote
/// it. Kept when it opened inside a trusted section, or when the runner's own
/// marker vouches for it. Anything else is the test's own stdout and is dropped.
struct FailureBlocks {
  std::vector<std::string> pending{};
  bool open = false;
  bool opened_trusted = false;
  bool trusted = false;
  std::vector<std::string> kept{};

  void feed(std::string_view line, std::string_view trimmed, const BlockPolicy& policy) {
    if (auto section = policy.section(trimmed); section.has_value()) {
      close(std::nullopt);
      trusted = *section == Section::Trusted;
    }
    if (auto closing = policy.closes(trimmed); closing.has_value()) {
      close(closing);
      return;
    }
    if (policy.opens(trimmed)) {
      close(std::nullopt);
      open = true;
      opened_trusted = trusted;
      pending.push_back(std::string(line));
      return;
    }
    if (open && policy.keeps(trimmed)) {
      pending.push_back(std::string(line));
    }
  }

  void close(std::optional<Close> closing) {
    if (!open) {
      pending.clear();
      return;
    }
    if (opened_trusted || (closing.has_value() && *closing == Close::Vouched)) {
      // `kept.append(&mut pending)`: the block moves over and the buffer is drained.
      kept.insert(kept.end(), pending.begin(), pending.end());
      pending.clear();
    } else {
      pending.clear();
    }
    open = false;
  }
};

// BUN_POLICY's four rules, written as free functions because a `BlockPolicy` holds pointers.
bool bun_opens(std::string_view t) { return rtk::str::starts_with(t, "error:"); }

std::optional<Close> bun_closes(std::string_view t) {
  if (BUN_FAILURE_MARKER().is_match(t)) {
    return Close::Vouched;
  } else if (rtk::str::starts_with(t, "(pass)") || is_bun_count_line(t) ||
             BUN_RAN_FOOTER().is_match(t)) {
    return Close::Plain;
  } else {
    return std::nullopt;
  }
}

bool bun_keeps(std::string_view t) {
  if (t.empty()) return false;
  for (char32_t c : rtk::str::chars(t)) {
    if (c != '-') return true;
  }
  return false;
}

std::optional<Section> bun_section(std::string_view t) {
  if (t == "# Unhandled error between tests") {
    return Section::Trusted;
  } else if (is_bun_count_line(t) || BUN_RAN_FOOTER().is_match(t)) {
    return Section::Untrusted;
  } else {
    return std::nullopt;
  }
}

const BlockPolicy BUN_POLICY = BlockPolicy{&bun_opens, &bun_closes, &bun_keeps, &bun_section};

bool deno_opens(std::string_view t) {
  return rtk::str::starts_with(t, "error:") && t != "error: Test failed";
}

std::optional<Close> deno_closes(std::string_view t) {
  // A frame ends a block, and so does the next entry's "name => file:line"
  // header: consecutive leak failures carry no frames at all.
  if (rtk::str::starts_with(t, "at ") || DENO_FAILURE_ENTRY().is_match(t)) {
    return Close::Plain;
  } else {
    return std::nullopt;
  }
}

bool deno_keeps(std::string_view t) {
  return !t.empty() && t != "^" && !rtk::str::starts_with(t, "throw ");
}

std::optional<Section> deno_section(std::string_view t) {
  if (t == "ERRORS") {
    return Section::Trusted;
  } else if (t == "FAILURES" || rtk::str::starts_with(t, "FAILED |") ||
             rtk::str::starts_with(t, "ok |") || rtk::str::contains(t, "test result:") ||
             rtk::str::starts_with(t, "failures:") || deno_output_fence(t).has_value()) {
    return Section::Untrusted;
  } else {
    return std::nullopt;
  }
}

const BlockPolicy DENO_POLICY = BlockPolicy{&deno_opens, &deno_closes, &deno_keeps, &deno_section};

/// A line of bun's coverage table that is not a per-file row: the header, the
/// rules around it, and the `All files` aggregate. These carry the repo-wide
/// numbers and the columns, so they are never what the cap drops.
bool is_coverage_structure(std::string_view line) {
  const std::string_view trimmed = rtk::str::trim(line);
  if (BUN_COVERAGE_HEADER().is_match(trimmed) || rtk::str::starts_with(trimmed, "All files")) {
    return true;
  }
  if (trimmed.empty()) {
    return false;
  }
  for (char32_t c : rtk::str::chars(trimmed)) {
    if (!(c == '-' || c == '|')) return false;
  }
  return true;
}

/// True when a coverage row reports less than full coverage. The two numeric
/// columns are `% Funcs` and `% Lines`; a row whose numbers will not parse is
/// treated as a gap, since dropping it is the one outcome that loses a finding.
bool coverage_row_has_gap(std::string_view line) {
  const std::vector<std::string_view> cols = rtk::str::split(line, '|');
  size_t next = 1;  // `.skip(1)`
  size_t full = 0;
  for (int i = 0; i < 2; i++) {
    if (next >= cols.size()) {
      return true;  // `cols.next()` is None: the `_ =>` arm
    }
    const std::string_view cell = rtk::str::trim(cols[next]);
    next += 1;
    const std::optional<double> pct = rtk::str::parse<double>(cell);
    if (pct.has_value() && *pct >= 100.0) {
      full += 1;
    } else {
      return true;
    }
  }
  return full != 2;
}

/// Emit the buffered coverage table under the row cap and clear the buffer.
///
/// Bun sorts the table by path, so a plain head of it keeps whichever files
/// come first alphabetically. Nobody passes `--coverage` to read the files that
/// are already covered, so past the cap the rows that keep their place are the
/// ones reporting a gap, in bun's own order. What is dropped is announced and
/// written out, so it stays reachable instead of being lost.
void push_coverage_table(std::vector<std::string>& result, std::vector<std::string>& table) {
  if (table.empty()) {
    return;
  }
  if (table.size() <= MAX_BUN_COVERAGE_ROWS) {
    // `result.append(table)` moves the rows out and leaves the buffer empty, so the call at
    // the end of `extract_test_summary` cannot repeat a table already emitted.
    result.insert(result.end(), table.begin(), table.end());
    table.clear();
    return;
  }

  // Three passes in priority order: the table's own structure, then the rows
  // reporting a gap, then whatever still fits, each in bun's order.
  std::vector<bool> keep(table.size(), false);
  size_t budget = MAX_BUN_COVERAGE_ROWS;
  for (int pass = 0; pass < 3; pass++) {
    for (size_t i = 0; i < table.size(); i++) {
      if (budget == 0) {
        break;
      }
      if (keep[i]) {
        continue;
      }
      bool wanted = false;
      if (pass == 0) {
        wanted = is_coverage_structure(table[i]);
      } else if (pass == 1) {
        wanted = coverage_row_has_gap(table[i]);
      } else {
        wanted = true;
      }
      if (wanted) {
        keep[i] = true;
        budget -= 1;
      }
    }
  }

  // Draining leaves the buffer empty, so a second call cannot repeat a table.
  std::vector<std::string> hidden;
  for (size_t i = 0; i < table.size(); i++) {
    if (keep[i]) {
      result.push_back(table[i]);
    } else {
      hidden.push_back(table[i]);
    }
  }
  table.clear();

  result.push_back(fmt::format("... +{} more files", hidden.size()));
  // Offset 1: what is written is exactly what was dropped, not the whole
  // table, so "the remaining lines" is the literal truth in both modes.
  auto hint = rtk::core::tee::force_tee_tail_hint(rtk::str::join(hidden, "\n"), "bun-coverage",
                                                  1);
  if (hint.has_value()) {
    result.push_back(*hint);
  }
}

}  // namespace

std::string extract_test_summary(std::string_view output, TestEcosystem eco) {
  // Test runners colorize even when piped (deno does), so anchor on clean text.
  const std::string cleaned = rtk::core::utils::strip_ansi(output);
  const std::vector<std::string_view> lines = rtk::str::lines(cleaned);

  std::vector<std::string> result;
  std::vector<std::string> failures;
  std::vector<std::string> failure_lines;
  bool in_failure = false;
  bool in_failures_list = false;
  bool in_test_output = false;
  bool in_ts_error = false;
  bool in_bun_coverage = false;
  std::vector<std::string> bun_coverage;
  FailureBlocks blocks;

  for (std::string_view line : lines) {
    switch (eco) {
      case TestEcosystem::Cargo: {
        if (rtk::str::contains(line, "test result:")) {
          result.push_back(std::string(line));
        }
        if (rtk::str::contains(line, "FAILED") && !rtk::str::contains(line, "test result")) {
          failures.push_back(std::string(line));
        }
        if (rtk::str::starts_with(line, "failures:")) {
          in_failure = true;
        }
        if (in_failure && rtk::str::starts_with(line, "    ")) {
          failure_lines.push_back(std::string(line));
        }
        break;
      }

      case TestEcosystem::Pytest: {
        if (rtk::str::contains(line, " passed") || rtk::str::contains(line, " failed") ||
            rtk::str::contains(line, " error")) {
          result.push_back(std::string(line));
        }
        if (rtk::str::contains(line, "FAILED")) {
          failures.push_back(std::string(line));
        }
        break;
      }

      case TestEcosystem::Jest: {
        if (rtk::str::contains(line, "Tests:") || rtk::str::contains(line, "Test Suites:")) {
          result.push_back(std::string(line));
        }
        if (rtk::str::contains(line, "✕") || rtk::str::contains(line, "FAIL")) {
          failures.push_back(std::string(line));
        }
        break;
      }

      case TestEcosystem::Go: {
        if (rtk::str::starts_with(line, "ok") || rtk::str::starts_with(line, "FAIL") ||
            rtk::str::starts_with(line, "---")) {
          result.push_back(std::string(line));
        }
        if (rtk::str::contains(line, "FAIL")) {
          failures.push_back(std::string(line));
        }
        break;
      }

      case TestEcosystem::Bun: {
        const std::string_view trimmed = rtk::str::trim_start(line);
        // The `--coverage` table was asked for by name, so it survives
        // up to the row cap. It runs from its header to the next blank
        // line, and is buffered whole because which rows to keep is a
        // decision about the table, not about one line.
        if (BUN_COVERAGE_HEADER().is_match(trimmed)) {
          in_bun_coverage = true;
        }
        if (in_bun_coverage) {
          if (trimmed.empty()) {
            in_bun_coverage = false;
            push_coverage_table(result, bun_coverage);
          } else {
            bun_coverage.push_back(std::string(line));
            continue;
          }
        }
        // Anchored count lines (" 6 pass", " 4 fail") and the "Ran N tests"
        // footer. A loose `contains(" fail")` also matches bun's echoed
        // source context when a test NAME contains "fails".
        if (is_bun_count_line(trimmed) || BUN_RAN_FOOTER().is_match(trimmed) ||
            BUN_BAILED_OUT().is_match(trimmed) || BUN_SNAPSHOT_LINE().is_match(trimmed)) {
          result.push_back(std::string(line));
        }
        if (BUN_FAILURE_MARKER().is_match(trimmed)) {
          failures.push_back(std::string(line));
        }
        blocks.feed(line, trimmed, BUN_POLICY);
        break;
      }

      case TestEcosystem::Deno: {
        // Full trim: ANSI background padding leaves " FAILURES " with
        // trailing whitespace after stripping.
        const std::string_view trimmed = rtk::str::trim(line);
        // Current deno (2.x): "FAILED | 3 passed | 2 failed (17ms)" footer,
        // " FAILURES " section listing "name => file:line:col".
        // Legacy deno mimicked cargo ("test result:", "failures:").
        // Deno fences a test's own stdout between output rules. A
        // test is free to log "FAILURES" in there, so nothing inside
        // the fence is read as deno's own bookkeeping.
        const std::optional<bool> fence = deno_output_fence(trimmed);
        if (fence.has_value()) {
          in_test_output = *fence;
        }
        // Inside the fence the test is talking, so neither the failures
        // list nor the block engine reads it as deno's own output. The
        // rules themselves are fed, so they close anything still open.
        if (fence.has_value() || !in_test_output) {
          // A type error aborts the run before any test executes, so
          // the diagnostic and the frame under it are the only things
          // naming what broke and where. The echoed source line and
          // its caret are dropped like bun's.
          if (DENO_TS_ERROR().is_match(trimmed)) {
            failures.push_back(std::string(line));
            in_ts_error = true;
            continue;
          }
          if (in_ts_error) {
            if (rtk::str::starts_with(trimmed, "at ")) {
              failures.push_back(std::string(line));
              in_ts_error = false;
              continue;
            }
            if (trimmed.empty()) {
              in_ts_error = false;
            }
            continue;
          }
          if (rtk::str::starts_with(trimmed, "FAILED |") || rtk::str::starts_with(trimmed, "ok |") ||
              rtk::str::contains(line, "test result:")) {
            result.push_back(std::string(line));
            in_failures_list = false;
          } else if (trimmed == "FAILURES" || rtk::str::starts_with(line, "failures:")) {
            in_failures_list = true;
          } else if (in_failures_list && !trimmed.empty()) {
            failures.push_back(std::string(line));
          }
          blocks.feed(line, trimmed, DENO_POLICY);
        }
        break;
      }

      case TestEcosystem::Unknown:
        break;
    }
  }

  // A table that ran to EOF never saw its closing blank line. Bun always
  // prints the counts after it, so this only catches a truncated capture.
  push_coverage_table(result, bun_coverage);

  blocks.close(std::nullopt);
  failure_lines.insert(failure_lines.end(), blocks.kept.begin(), blocks.kept.end());

  std::string out;

  // failure_lines can carry the only diagnostic there is: bun prints no
  // "(fail)" marker when a test file fails to load, and the count lines it
  // still prints keep the raw-tail fallback below from firing.
  if (!failures.empty() || !failure_lines.empty()) {
    if (failures.empty()) {
      out += "[FAIL] ERRORS:\n";
    } else {
      out += "[FAIL] FAILURES:\n";
    }
    for (size_t i = 0; i < failures.size() && i < MAX_RUNNER_FAILURES; i++) {
      out += fmt::format("  {}\n", rtk::str::trim(failures[i]));
    }
    if (failures.size() > MAX_RUNNER_FAILURES) {
      out += fmt::format("  ... +{} more failures\n", failures.size() - MAX_RUNNER_FAILURES);
    }
    for (size_t i = 0; i < failure_lines.size() && i < MAX_RUNNER_LINES; i++) {
      out += fmt::format("  {}\n", rtk::str::trim(failure_lines[i]));
    }
    if (failure_lines.size() > MAX_RUNNER_LINES) {
      out += fmt::format("  ... +{} more\n", failure_lines.size() - MAX_RUNNER_LINES);
    }
    out += '\n';
  }

  if (!result.empty()) {
    out += "SUMMARY:\n";
    for (const auto& r : result) {
      out += fmt::format("  {}\n", r);
    }
  } else {
    out += "OUTPUT (last 5 lines):\n";
    const size_t start = lines.size() > 5 ? lines.size() - 5 : 0;
    for (size_t i = start; i < lines.size(); i++) {
      if (!rtk::str::trim(lines[i]).empty()) {
        out += fmt::format("  {}\n", lines[i]);
      }
    }
  }

  return out;
}

}  // namespace detail

}  // namespace rtk::core::runner
