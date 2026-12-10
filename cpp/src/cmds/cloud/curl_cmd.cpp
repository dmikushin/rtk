//! Runs curl and condenses long output for human consumption.

#include "cmds/cloud/curl_cmd.hpp"

#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <optional>
#include <string>
#include <utility>

namespace rtk::cmds::cloud::curl_cmd {

using detail::FilterResult;
using detail::is_binary;

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  rtk::Command cmd = rtk::core::utils::resolved_command("curl");
  cmd.arg("-s");  // Silent mode (no progress bar)

  for (const auto& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: curl -s {}", rtk::str::join(args, " "));
  }

  // Forward our stdin: `Command::output()` gives the child an immediate-EOF
  // stdin, which empties stdin-based bodies (`-d @-`, `--data-binary @-`,
  // `-T -`, `-K -`). Mirrors `RunOptions::inherit_stdin` (#4084).
  cmd.stdin(rtk::Stdio::inherit());

  // Capture stdout as raw bytes (not UTF-8 String) so binary downloads
  // survive intact. `String::from_utf8_lossy` would otherwise replace
  // every non-UTF-8 byte with U+FFFD (3 bytes), corrupting e.g. gzip
  // magic `1f 8b 08 00` into `1f ef bf bd 08 00` (#1087).
  rtk::Output output = RTK_TRY(cmd.output().context("Failed to run curl"));
  int32_t exit_code = output.status.code().value_or(1);

  // Skip filtering on failure: curl can return HTML error bodies that would
  // be misleading to summarize, and we want the real exit code surfaced.
  if (!output.status.success()) {
    // stderr is curl's own diagnostics, which do follow the console code
    // page. The body on stdout does not — see the note below.
    std::string stderr_str = rtk::core::utils::decode_process_output(output.stderr_);
    std::string stdout_str = rtk::str::from_utf8_lossy(output.stdout_);
    std::string msg = rtk::str::trim(stderr_str).empty() ? std::string(rtk::str::trim(stdout_str))
                                                         : std::string(rtk::str::trim(stderr_str));
    rtk::io::eprintln("FAILED: curl {}", msg);
    return exit_code;
  }

  // Binary detection: if the body is not valid UTF-8, `from_utf8_lossy`
  // would replace every invalid byte with U+FFFD and corrupt the stream
  // (gzip, zip, png, pdf, elf, ... — any binary format). Write raw bytes
  // through and skip filtering. Tracking is recorded as passthrough
  // (0% savings) since token counts over binary content have no meaning.
  if (is_binary(output.stdout_)) {
    RTK_TRY_VOID(rtk::io::stdout_write_all(output.stdout_)
                     .context("Failed to write binary response to stdout"));
    std::string tracked = fmt::format("curl {}", rtk::core::shell::display_args(args));
    timer.track_passthrough(tracked, fmt::format("rtk {}", tracked));
    return exit_code;
  }

  // Deliberately not `decode_process_output`: a response body is a network
  // payload whose encoding comes from the HTTP charset, not from the local
  // console code page, so decoding it as GBK/CP850 would only ever be right
  // by accident. Anything that is not valid UTF-8 already took the raw
  // binary passthrough above, so this conversion is lossless in practice.
  std::string raw = rtk::str::from_utf8_lossy(output.stdout_);
  bool is_tty = rtk::io::stdout_is_terminal();
  FilterResult filtered = detail::filter_curl_output(raw, is_tty);

  std::string shown = rtk::core::runner::emit_guarded(
      filtered.view(),
      filtered.tee_hint ? std::optional<std::string_view>(*filtered.tee_hint) : std::nullopt, raw);

  std::string tracked = fmt::format("curl {}", rtk::core::shell::display_args(args));
  timer.track(tracked, fmt::format("rtk {}", tracked), raw, shown);

  return exit_code;
}

namespace detail {

bool is_binary(std::string_view bytes) { return !rtk::str::is_valid_utf8(bytes); }

FilterResult filter_curl_output(std::string_view raw, bool is_tty) {
  std::string_view trimmed = rtk::str::trim(raw);

  // Heuristic: looks like a top-level JSON document. Numbers / booleans / null
  // are always under MAX_RESPONSE_SIZE so they don't need detection here.
  bool looks_like_json = (rtk::str::starts_with(trimmed, '{') && rtk::str::ends_with(trimmed, '}')) ||
                         (rtk::str::starts_with(trimmed, '[') && rtk::str::ends_with(trimmed, ']')) ||
                         (rtk::str::starts_with(trimmed, '"') && rtk::str::ends_with(trimmed, '"') &&
                          trimmed.size() >= 2);

  // Pass through unchanged when:
  // - body looks like JSON (mid-stream truncation produces invalid JSON, #1536)
  // - stdout is not a terminal (pipes / redirects need the full body, #1282)
  // - body fits under the truncation threshold
  //
  // Critically, do NOT call `force_tee_hint` on this path — it has a side effect
  // (writes the raw body to a tee log file) and we don't need a recovery file
  // when the consumer already receives the full body.
  if (!is_tty || looks_like_json || trimmed.size() < MAX_RESPONSE_SIZE) {
    return FilterResult{std::string_view(trimmed), std::nullopt};
  }

  // We're about to truncate for a human reader. Write a tee file so they (or
  // the LLM in their stead) can recover the full body from the printed hint.
  std::optional<std::string> hint = rtk::core::tee::force_tee_hint(raw, "curl");
  if (!hint) {
    // Tee disabled (RTK_TEE=0 or below MIN_TEE_SIZE): we have nowhere to
    // point a recovery hint to, so pass through rather than emit an
    // unrecoverable truncation marker.
    return FilterResult{std::string_view(trimmed), std::nullopt};
  }

  size_t end = MAX_RESPONSE_SIZE;
  // Don't cut in the middle of a UTF-8 character — .len() counts bytes.
  while (!rtk::str::is_char_boundary(trimmed, end)) {
    end -= 1;
  }
  // `&trimmed[..end]` counts bytes, not chars: the slice is taken directly.
  return FilterResult{std::string(fmt::format("{}... ({} bytes total)", trimmed.substr(0, end),
                                              trimmed.size())),
                      std::move(hint)};
}

}  // namespace detail

}  // namespace rtk::cmds::cloud::curl_cmd
