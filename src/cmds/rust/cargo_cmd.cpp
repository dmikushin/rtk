// Port of src/cmds/rust/cargo_cmd.rs — production code, in the Rust file's order.
//
// `CargoCommand::parse` is a template over the argument element type, so it lives in the
// header with the rest of the public surface; everything else is here.
//
// C++ mapping notes
// -----------------
//  * The private runners (`run_build`, `run_test`, `run_clippy`, `run_check`, `run_install`,
//    `run_nextest`) are defined after `run` in Rust and called by it; C++ needs them declared
//    first, so they are forward-declared at the top of the anonymous namespace.
//  * `Ok((command, index))` is a `std::optional<std::pair<CargoCommand, size_t>>`, and the
//    variant `match` on `CargoCommand` is a chain of `==` against the static constants.
//  * `HashMap<String, Vec<String>>` in `filter_cargo_clippy` is iterated to build `rule_counts`,
//    which is then sorted by frequency with `sort_by_key(Reverse(len))`. Rust's `HashMap`
//    iteration order is randomised, so the sort is what decides the printed order and the sort
//    must be stable for equal counts to match Rust's (`sort_by_key` is stable). `std::sort` is
//    not, so `std::stable_sort` is used with the same key. Nothing else in this file iterates a
//    hash map.
//  * `.or_default().push(..)` on the same map is `map[key].push_back(..)`.
#include "cmds/rust/cargo_cmd.hpp"

#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/runner.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rtk::cmds::rust::cargo_cmd {

namespace {

using rtk::str::sv;
namespace guard = rtk::core::guard;
namespace runner = rtk::core::runner;
namespace tracking = rtk::core::tracking;

// Defined after `run` in Rust, called by it, so declared here.
rtk::Result<int32_t> run_build(const std::vector<std::string>& args,
                               const std::vector<std::string>& command_args, uint8_t verbose);
rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> run_clippy(const std::vector<std::string>& args,
                                const std::vector<std::string>& command_args, uint8_t verbose);
rtk::Result<int32_t> run_check(const std::vector<std::string>& args,
                               const std::vector<std::string>& command_args, uint8_t verbose);
rtk::Result<int32_t> run_install(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> run_nextest(const std::vector<std::string>& args, uint8_t verbose);

}  // namespace

// `impl CargoCommand`'s `as_str`. Rust declares it above `parse`; C++ defines it here, which is
// where the header's template can reach it.
std::string_view CargoCommand::as_str() const {
  switch (tag_) {
    case Tag::Build:
      return "build";
    case Tag::Test:
      return "test";
    case Tag::Clippy:
      return "clippy";
    case Tag::Check:
      return "check";
    case Tag::Install:
      return "install";
    case Tag::Nextest:
      return "nextest";
    case Tag::Fmt:
      return "fmt";
  }
  return "";
}

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  const std::optional<std::pair<CargoCommand, size_t>> found =
      CargoCommand::parse(std::span<const std::string>(args));
  if (!found) {
    return runner::run_passthrough("cargo", args, verbose);
  }
  const CargoCommand command = found->first;
  const size_t index = found->second;
  std::vector<std::string> command_args;
  command_args.reserve(args.size() > index + 1 ? args.size() - (index + 1) : 0);
  for (size_t i = index + 1; i < args.size(); i++) {
    command_args.push_back(rtk::str::from_utf8_lossy(args[i]));
  }
  if (command == CargoCommand::Build()) {
    return run_build(args, command_args, verbose);
  }
  if (command == CargoCommand::Test()) {
    return run_test(args, verbose);
  }
  if (command == CargoCommand::Clippy()) {
    return run_clippy(args, command_args, verbose);
  }
  if (command == CargoCommand::Check()) {
    return run_check(args, command_args, verbose);
  }
  if (command == CargoCommand::Install()) {
    return run_install(args, verbose);
  }
  if (command == CargoCommand::Nextest()) {
    return run_nextest(args, verbose);
  }
  // CargoCommand::Fmt
  return runner::run_passthrough("cargo", args, verbose);
}

// --- Stream handlers ---

namespace detail {

CargoBuildHandler CargoBuildHandler::with_label(std::string_view label) {
  CargoBuildHandler self;
  self.compiled = 0;
  self.warnings = 0;
  self.error_count = 0;
  self.finished_line = std::nullopt;
  self.label = label;
  return self;
}

bool CargoBuildHandler::should_skip(std::string_view line) {
  const sv trimmed = rtk::str::trim_start(line);
  if (rtk::str::starts_with(trimmed, "Compiling") || rtk::str::starts_with(trimmed, "Checking")) {
    compiled += 1;
    return true;
  }
  if (rtk::str::starts_with(trimmed, "Downloading") ||
      rtk::str::starts_with(trimmed, "Downloaded")) {
    return true;
  }
  if (rtk::str::starts_with(trimmed, "Finished")) {
    finished_line = std::string(trimmed);
    return true;
  }
  if (rtk::str::starts_with(line, "warning:") && rtk::str::contains(line, "generated") &&
      rtk::str::contains(line, "warning")) {
    return true;
  }
  if ((rtk::str::starts_with(line, "error:") || rtk::str::starts_with(line, "error[")) &&
      (rtk::str::contains(line, "aborting due to") ||
       rtk::str::contains(line, "could not compile"))) {
    return true;
  }
  return false;
}

bool CargoBuildHandler::is_block_start(std::string_view line) {
  if (rtk::str::starts_with(line, "error[") || rtk::str::starts_with(line, "error:")) {
    error_count += 1;
    return true;
  }
  if (rtk::str::starts_with(line, "warning:") || rtk::str::starts_with(line, "warning[")) {
    warnings += 1;
    return true;
  }
  return false;
}

bool CargoBuildHandler::is_block_continuation(std::string_view line,
                                              const std::vector<std::string>& block) {
  return !(rtk::str::trim(line).empty() && block.size() > 3);
}

std::optional<std::string> CargoBuildHandler::format_summary(int32_t exit_code,
                                                             std::string_view raw) const {
  if (error_count == 0 && warnings == 0 && exit_code == 0) {
    const std::string summary = cargo_build_success_line(
        compiled, finished_line ? std::optional<sv>(sv(*finished_line)) : std::nullopt, label);
    return std::string(guard::never_worse(raw, summary));
  }
  // The streamed path only runs for non-json build/check; error blocks are
  // emitted live, so the summary carries no rendered diagnostics.
  const JsonDiagnostics empty{};
  return cargo_build_failure_summary(compiled, error_count, warnings, empty, label, exit_code);
}

CargoTestHandler CargoTestHandler::new_() { return CargoTestHandler{}; }

/// Compacted `cargo test` summary, before the never-worse guard.
std::optional<std::string> CargoTestHandler::compute_test_summary(std::string_view raw) const {
  if (summary_lines.empty()) {
    const JsonDiagnostics json = extract_json_diagnostics(raw);
    if (has_compile_errors || !json.errors.empty()) {
      // Content-based (exit 0): a real compile error yields "cargo test: N
      // errors"; a bare "could not compile" leaves the raw tail fallback.
      const std::string build_filtered = filter_cargo_build_labeled(raw, "test", 0);
      if (rtk::str::contains(build_filtered, "cargo test:")) {
        return fmt::format("{}\n", build_filtered);
      }
      // Fallback: last 5 meaningful lines
      std::vector<sv> meaningful;
      for (sv l : rtk::str::lines(raw)) {
        if (!rtk::str::trim(l).empty() &&
            !rtk::str::starts_with(rtk::str::trim_start(l), "Compiling")) {
          meaningful.push_back(l);
        }
      }
      std::vector<sv> last5;
      for (auto it = meaningful.rbegin(); it != meaningful.rend() && last5.size() < 5; ++it) {
        last5.push_back(*it);
      }
      std::reverse(last5.begin(), last5.end());
      return fmt::format("{}\n", rtk::str::join(last5, "\n"));
    }
  }

  // No failures emitted — aggregate pass results
  std::optional<AggregatedTestResult> aggregated;
  bool all_parsed = true;

  for (const std::string& line : summary_lines) {
    std::optional<AggregatedTestResult> parsed = AggregatedTestResult::parse_line(line);
    if (parsed) {
      if (aggregated) {
        aggregated->merge(*parsed);
      } else {
        aggregated = std::move(parsed);
      }
    } else {
      all_parsed = false;
      break;
    }
  }

  if (all_parsed && aggregated && aggregated->suites > 0) {
    return fmt::format("{}\n", aggregated->format_compact());
  }

  // Fallback: show raw summary lines
  if (!summary_lines.empty()) {
    std::string s;
    for (const std::string& line : summary_lines) {
      s += line;
      s.push_back('\n');
    }
    return s;
  }

  return std::nullopt;
}

bool CargoTestHandler::should_skip(std::string_view line) {
  const sv trimmed = rtk::str::trim_start(line);
  if (rtk::str::starts_with(trimmed, "Compiling") ||
      rtk::str::starts_with(trimmed, "Downloading") ||
      rtk::str::starts_with(trimmed, "Downloaded") || rtk::str::starts_with(trimmed, "Finished")) {
    return true;
  }
  if (rtk::str::starts_with(line, "running ")) {
    return true;
  }
  if (rtk::str::starts_with(line, "test ") && rtk::str::ends_with(line, "... ok")) {
    return true;
  }
  // Track compile errors for fallback
  if (rtk::str::starts_with(trimmed, "error[") || rtk::str::starts_with(trimmed, "error:")) {
    has_compile_errors = true;
  }
  // "failures:" toggles section state
  if (line == "failures:") {
    if (in_failure_section) {
      // Second "failures:" = list of failure names — skip them
      in_failure_names = true;
    }
    in_failure_section = true;
    return true;
  }
  // Skip the failure name listing section
  if (in_failure_names) {
    if (rtk::str::starts_with(line, "test result:")) {
      in_failure_names = false;
      in_failure_section = false;
      summary_lines.push_back(std::string(line));
      return true;
    }
    return true;
  }
  if (rtk::str::starts_with(line, "test result:")) {
    summary_lines.push_back(std::string(line));
    in_failure_section = false;
    return true;
  }
  return false;
}

bool CargoTestHandler::is_block_start(std::string_view line) {
  return in_failure_section && rtk::str::starts_with(line, "---- ");
}

bool CargoTestHandler::is_block_continuation(std::string_view line,
                                             const std::vector<std::string>& block) {
  (void)block;
  return in_failure_section && !rtk::str::starts_with(line, "---- ");
}

std::optional<std::string> CargoTestHandler::format_summary(int32_t exit_code,
                                                            std::string_view raw) const {
  (void)exit_code;
  // Same never-worse guard as CargoBuildHandler (#3430 review): if the
  // compacted summary ends up larger than the raw output (e.g. a tiny
  // `cargo test` run), keep the raw output instead of "compacting" it
  // into something bigger.
  const std::optional<std::string> summary = compute_test_summary(raw);
  if (!summary) {
    return std::nullopt;
  }
  return std::string(guard::never_worse(raw, *summary));
}

}  // namespace detail

// --- The runners ---
//
// Rust declares these after the trait impls above; C++ keeps that order, the forward
// declarations at the top of the file having made `run` able to call them.

namespace detail {

bool has_json_message_format(const std::vector<std::string>& args) {
  bool json = false;
  for (size_t i = 0; i < args.size(); i++) {
    const std::string_view arg = args[i];
    const std::optional<sv> val = rtk::str::strip_prefix(arg, "--message-format=");
    if (val) {
      json = rtk::str::contains(*val, "json");
    } else if (arg == "--message-format" && i + 1 < args.size()) {
      json = rtk::str::contains(args[i + 1], "json");
      i += 1;
    }
  }
  return json;
}

}  // namespace detail

namespace {

using detail::has_json_message_format;

/// Generic cargo command runner with filtering.
/// Forwards the complete original argv, including the prefix and any `--` separator.
rtk::Result<int32_t> run_cargo_filtered(
    std::string_view subcommand, const std::vector<std::string>& args, uint8_t verbose,
    const runner::CaptureFilter& filter_fn) {
  rtk::Command cmd = rtk::core::utils::resolved_command("cargo");
  cmd.args(args);
  const std::string args_display = tracking::args_display(args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: cargo {}", args_display);
  }

  return runner::run_filtered(std::move(cmd), "cargo", args_display, filter_fn,
                              runner::RunOptions::with_tee(fmt::format("cargo_{}", subcommand)));
}

/// Same as `run_cargo_filtered` but the filter also receives the child exit code,
/// so it can tell a genuine failure from a clean run when no diagnostics parse.
rtk::Result<int32_t> run_cargo_filtered_with_exit(
    std::string_view subcommand, const std::vector<std::string>& args, uint8_t verbose,
    const runner::ExitAwareCaptureFilter& filter_fn) {
  rtk::Command cmd = rtk::core::utils::resolved_command("cargo");
  cmd.args(args);
  const std::string args_display = tracking::args_display(args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: cargo {}", args_display);
  }

  return runner::run_filtered_with_exit(
      std::move(cmd), "cargo", args_display, filter_fn,
      runner::RunOptions::with_tee(fmt::format("cargo_{}", subcommand)));
}

rtk::Result<int32_t> run_cargo_streamed(
    std::string_view subcommand, const std::vector<std::string>& args, uint8_t verbose,
    std::unique_ptr<rtk::core::stream::StreamFilter> filter) {
  rtk::Command cmd = rtk::core::utils::resolved_command("cargo");
  cmd.args(args);
  const std::string args_display = tracking::args_display(args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: cargo {}", args_display);
  }

  return runner::run_streamed(std::move(cmd), "cargo", args_display, std::move(filter),
                              runner::RunOptions::with_tee(fmt::format("cargo_{}", subcommand)));
}

rtk::Result<int32_t> run_build(const std::vector<std::string>& args,
                               const std::vector<std::string>& command_args, uint8_t verbose) {
  if (has_json_message_format(command_args)) {
    return run_cargo_filtered_with_exit(
        "build", args, verbose,
        [](std::string_view o, int32_t exit) { return detail::filter_cargo_build_labeled(o, "build", exit); });
  }
  return run_cargo_streamed("build", args, verbose,
                            std::make_unique<rtk::core::stream::BlockStreamFilter<detail::CargoBuildHandler>>(
                                detail::CargoBuildHandler::with_label("build")));
}

rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose) {
  // No json branch here on purpose: --message-format=json only reformats the
  // build phase, the test harness output stays human-readable. CargoTestHandler
  // reads both — it aggregates the `test result:` lines and, on a compile error,
  // parses the json diagnostics in format_summary.
  return run_cargo_streamed("test", args, verbose,
                            std::make_unique<rtk::core::stream::BlockStreamFilter<detail::CargoTestHandler>>(
                                detail::CargoTestHandler::new_()));
}

rtk::Result<int32_t> run_clippy(const std::vector<std::string>& args,
                                const std::vector<std::string>& command_args, uint8_t verbose) {
  if (has_json_message_format(command_args)) {
    return run_cargo_filtered_with_exit("clippy", args, verbose,
                                        detail::filter_cargo_clippy_json);
  }
  return run_cargo_filtered("clippy", args, verbose, detail::filter_cargo_clippy);
}

rtk::Result<int32_t> run_check(const std::vector<std::string>& args,
                               const std::vector<std::string>& command_args, uint8_t verbose) {
  if (has_json_message_format(command_args)) {
    return run_cargo_filtered_with_exit(
        "check", args, verbose,
        [](std::string_view o, int32_t exit) { return detail::filter_cargo_build_labeled(o, "check", exit); });
  }
  return run_cargo_streamed("check", args, verbose,
                            std::make_unique<rtk::core::stream::BlockStreamFilter<detail::CargoBuildHandler>>(
                                detail::CargoBuildHandler::with_label("check")));
}

rtk::Result<int32_t> run_install(const std::vector<std::string>& args, uint8_t verbose) {
  return run_cargo_filtered("install", args, verbose, detail::filter_cargo_install);
}

rtk::Result<int32_t> run_nextest(const std::vector<std::string>& args, uint8_t verbose) {
  return run_cargo_filtered("nextest", args, verbose, detail::filter_cargo_nextest);
}

}  // namespace

namespace detail {

/// Format crate name + version into a display string
std::string format_crate_info(std::string_view name, std::string_view version,
                             std::string_view fallback) {
  if (name.empty()) {
    return std::string(fallback);
  } else if (version.empty()) {
    return std::string(name);
  } else {
    return fmt::format("{} {}", name, version);
  }
}

/// Filter cargo install output - strip dep compilation, keep installed/replaced/errors
std::string filter_cargo_install(std::string_view output) {
  std::vector<std::string> errors;
  size_t error_count = 0;
  size_t compiled = 0;
  bool in_error = false;
  std::vector<std::string> current_error;
  std::string installed_crate;
  std::string installed_version;
  std::vector<std::string> replaced_lines;
  bool already_installed = false;
  std::string ignored_line;

  for (sv line : rtk::str::lines(output)) {
    // Cargo may emit ANSI color codes (CARGO_TERM_COLOR=always); strip them
    // before matching prefixes so errors and crate info are not lost.
    const std::string plain_owned = rtk::core::utils::strip_ansi(line);
    const sv plain = plain_owned;
    const sv trimmed = rtk::str::trim_start(plain);

    // Strip noise: dep compilation, downloading, locking, etc.
    if (rtk::str::starts_with(trimmed, "Compiling")) {
      compiled += 1;
      continue;
    }
    if (rtk::str::starts_with(trimmed, "Downloading") ||
        rtk::str::starts_with(trimmed, "Downloaded") ||
        rtk::str::starts_with(trimmed, "Locking") ||
        rtk::str::starts_with(trimmed, "Updating") || rtk::str::starts_with(trimmed, "Adding") ||
        rtk::str::starts_with(trimmed, "Finished") ||
        rtk::str::starts_with(trimmed, "Blocking waiting for file lock")) {
      continue;
    }

    // Keep: Installing line (extract crate name + version)
    if (rtk::str::starts_with(trimmed, "Installing")) {
      const sv rest = rtk::str::trim(rtk::str::strip_prefix(trimmed, "Installing").value_or(""));
      if (!rest.empty() && !rtk::str::starts_with(rest, U'/')) {
        const std::optional<std::pair<sv, sv>> parts = rtk::str::split_once(rest, U' ');
        if (parts) {
          installed_crate = std::string(parts->first);
          installed_version = std::string(parts->second);
        } else {
          installed_crate = std::string(rest);
        }
      }
      continue;
    }

    // Keep: Installed line (extract crate + version if not already set)
    if (rtk::str::starts_with(trimmed, "Installed")) {
      const sv rest = rtk::str::trim(rtk::str::strip_prefix(trimmed, "Installed").value_or(""));
      if (!rest.empty() && installed_crate.empty()) {
        const std::vector<sv> parts = rtk::str::split_whitespace(rest);
        if (parts.size() >= 2) {
          installed_crate = std::string(parts[0]);
          installed_version = std::string(parts[1]);
        }
      }
      continue;
    }

    // Keep: Replacing/Replaced lines
    if (rtk::str::starts_with(trimmed, "Replacing") ||
        rtk::str::starts_with(trimmed, "Replaced")) {
      replaced_lines.push_back(std::string(trimmed));
      continue;
    }

    // Keep: "Ignored package" (already up to date)
    if (rtk::str::starts_with(trimmed, "Ignored package")) {
      already_installed = true;
      ignored_line = std::string(trimmed);
      continue;
    }

    // Keep: actionable warnings (e.g., "be sure to add `/path` to your PATH")
    // Skip summary lines like "warning: `crate` generated N warnings"
    if (rtk::str::starts_with(plain, "warning:")) {
      if (!(rtk::str::contains(plain, "generated") && rtk::str::contains(plain, "warning"))) {
        replaced_lines.push_back(std::string(plain));
      }
      continue;
    }

    // Detect error blocks
    if (rtk::str::starts_with(plain, "error[") || rtk::str::starts_with(plain, "error:")) {
      if (rtk::str::contains(plain, "aborting due to") ||
          rtk::str::contains(plain, "could not compile")) {
        continue;
      }
      if (in_error && !current_error.empty()) {
        errors.push_back(rtk::str::join(current_error, "\n"));
        current_error.clear();
      }
      error_count += 1;
      in_error = true;
      current_error.push_back(std::string(plain));
    } else if (in_error) {
      if (rtk::str::trim(plain).empty() && current_error.size() > 3) {
        errors.push_back(rtk::str::join(current_error, "\n"));
        current_error.clear();
        in_error = false;
      } else {
        current_error.push_back(std::string(plain));
      }
    }
  }

  if (!current_error.empty()) {
    errors.push_back(rtk::str::join(current_error, "\n"));
  }

  // Already installed / up to date
  if (already_installed) {
    const std::vector<sv> parts = rtk::str::split(ignored_line, U'`');
    const sv info = parts.size() > 1 ? parts[1] : sv(ignored_line);
    return fmt::format("cargo install: {} already installed", info);
  }

  // Errors
  if (error_count > 0) {
    const std::string crate_info = format_crate_info(installed_crate, installed_version, "");
    const std::string deps_info = compiled > 0 ? fmt::format(", {} deps compiled", compiled)
                                               : std::string();

    std::string result;
    if (crate_info.empty()) {
      result += fmt::format("cargo install: {} error{}{}\n", error_count,
                            error_count > 1 ? "s" : "", deps_info);
    } else {
      result += fmt::format("cargo install: {} error{} ({}{})\n", error_count,
                            error_count > 1 ? "s" : "", crate_info, deps_info);
    }

    constexpr size_t MAX_INSTALL_ERRORS = rtk::core::truncate::CAP_ERRORS;
    for (size_t i = 0; i < errors.size() && i < MAX_INSTALL_ERRORS; i++) {
      result += errors[i];
      result.push_back('\n');
      if (i < errors.size() - 1) {
        result.push_back('\n');
      }
    }

    if (errors.size() > MAX_INSTALL_ERRORS) {
      result += fmt::format("\n… +{} more issues\n", errors.size() - MAX_INSTALL_ERRORS);
      const std::string all_errors = rtk::str::join(errors, "\n\n");
      const std::optional<std::string> hint =
          rtk::core::tee::force_tee_hint(all_errors, "cargo-build-errors");
      if (hint) {
        result += fmt::format("  {}\n", *hint);
      }
    }

    return std::string(rtk::str::trim(result));
  }

  // Success
  const std::string crate_info = format_crate_info(installed_crate, installed_version, "package");

  std::string result = fmt::format("cargo install ({}, {} deps compiled)", crate_info, compiled);

  for (const std::string& line : replaced_lines) {
    result += fmt::format("\n  {}", line);
  }

  return result;
}

/// Push a completed failure block (header + body) into the failures list, then clear the buffers.
void flush_failure_block(std::string& header, std::vector<std::string>& body,
                         std::vector<std::string>& failures) {
  if (header.empty()) {
    return;
  }
  std::string block = header;
  if (!body.empty()) {
    block.push_back('\n');
    block += rtk::str::join(body, "\n");
  }
  failures.push_back(block);
  header.clear();
  body.clear();
}

/// A nextest status line without the `TRY n ` prefix nextest puts on each attempt of a retried
/// test.
sv nextest_status(sv trimmed) {
  const std::optional<sv> rest = rtk::str::strip_prefix(trimmed, "TRY ");
  if (rest) {
    return rtk::str::trim_start(
        rtk::str::trim_start_matches_if(*rest, [](char32_t c) { return rtk::str::is_ascii_digit(c); }));
  }
  return trimmed;
}

/// The test a nextest status line or failure block names, e.g. `fx tests::hang` in
/// `TRY 1 TMT [   2.003s] (───) fx tests::hang`. The `(1/2)` counter changes between attempts.
sv nextest_test_name(sv block) {
  const std::vector<sv> lines = rtk::str::lines(block);
  const sv line = lines.empty() ? sv() : lines[0];
  const std::optional<std::pair<sv, sv>> after_bracket = rtk::str::split_once(line, U']');
  const sv name = rtk::str::trim(after_bracket ? after_bracket->second : line);
  const std::optional<sv> rest = rtk::str::strip_prefix(name, U'(');
  if (rest) {
    const std::optional<std::pair<sv, sv>> parts = rtk::str::split_once(*rest, ") ");
    if (parts) {
      return parts->second;
    }
  }
  return name;
}


/// Filter cargo nextest output - show failures + compact summary
std::string filter_cargo_nextest(std::string_view output) {
  // nextest annotates `passed` in place, e.g. `2 passed (1 slow), 1 failed`
  static const rtk::Regex summary_re(
      R"(Summary \[\s*([\d.]+)s\]\s+(\d+) tests? run:\s+(\d+) passed(?:\s+\([^)]*\))?(?:,\s+(\d+) failed)?(?:,\s+(\d+) exec failed)?(?:,\s+(\d+) timed out)?(?:,\s+(\d+) skipped)?)");
  static const rtk::Regex starting_re(R"(Starting \d+ tests? across (\d+) binar(?:y|ies))");

  std::vector<std::string> failures;
  bool in_failure_block = false;
  bool past_summary = false;
  std::string current_failure_header;
  std::vector<std::string> current_failure_body;
  std::string summary_line;
  uint32_t binaries = 0;
  bool has_cancel_line = false;

  for (sv line : rtk::str::lines(output)) {
    const sv trimmed = rtk::str::trim(line);

    // Strip compilation noise
    if (rtk::str::starts_with(trimmed, "Compiling") ||
        rtk::str::starts_with(trimmed, "Downloading") ||
        rtk::str::starts_with(trimmed, "Downloaded") ||
        rtk::str::starts_with(trimmed, "Finished") || rtk::str::starts_with(trimmed, "Locking") ||
        rtk::str::starts_with(trimmed, "Updating")) {
      continue;
    }

    // Strip separator lines (────)
    if (rtk::str::starts_with(trimmed, "────")) {
      continue;
    }

    // Skip post-summary recap lines (FAIL duplicates + "error: test run failed")
    if (past_summary) {
      continue;
    }

    // Parse binary count from Starting line
    if (rtk::str::starts_with(trimmed, "Starting")) {
      const std::optional<rtk::Captures> caps = starting_re.captures(trimmed);
      if (caps) {
        const std::optional<rtk::Match> m = caps->get(1);
        if (m) {
          binaries = rtk::str::parse<uint32_t>(m->as_str()).value_or(0);
        }
      }
      continue;
    }

    // A retried attempt reads `TRY 2 FAIL [...]`, a timeout `TIMEOUT [...]`, or `TRY 2 TMT [...]`
    // when it is retried
    const sv status = nextest_status(trimmed);
    const bool is_failure = rtk::str::starts_with(status, "FAIL") ||
                            rtk::str::starts_with(status, "TIMEOUT") ||
                            rtk::str::starts_with(status, "TMT");

    if (is_failure || rtk::str::starts_with(status, "PASS")) {
      // Close previous failure block if any
      if (in_failure_block) {
        flush_failure_block(current_failure_header, current_failure_body, failures);
        in_failure_block = false;
      }
      // Only the last attempt of a test counts. Attempts of different tests interleave,
      // so earlier ones are found by name, not by being the block still open.
      const sv name = nextest_test_name(trimmed);
      failures.erase(std::remove_if(failures.begin(), failures.end(),
                                    [&name](const std::string& block) {
                                      return nextest_test_name(block) == name;
                                    }),
                     failures.end());
      if (is_failure) {
        current_failure_header = std::string(trimmed);
        in_failure_block = true;
      }
      continue;
    }

    // Cancellation notice
    if (rtk::str::starts_with(trimmed, "Cancelling") ||
        rtk::str::starts_with(trimmed, "Canceling")) {
      has_cancel_line = true;
      continue;
    }

    // Nextest run ID line
    if (rtk::str::starts_with(trimmed, "Nextest run ID")) {
      continue;
    }

    // Parse summary
    if (rtk::str::starts_with(trimmed, "Summary")) {
      summary_line = std::string(trimmed);
      if (in_failure_block) {
        flush_failure_block(current_failure_header, current_failure_body, failures);
        in_failure_block = false;
      }
      past_summary = true;
      continue;
    }

    // Collect failure body lines (stdout/stderr sections)
    if (in_failure_block) {
      current_failure_body.push_back(std::string(line));
    }
  }

  // Close last failure block
  if (in_failure_block) {
    flush_failure_block(current_failure_header, current_failure_body, failures);
  }

  // Parse summary with regex
  const std::optional<rtk::Captures> caps = summary_re.captures(summary_line);
  if (caps) {
    const sv duration = caps->get(1) ? caps->get(1)->as_str() : sv("?");
    const uint32_t passed = caps->get(3) ? rtk::str::parse<uint32_t>(caps->get(3)->as_str()).value_or(0) : 0;
    const uint32_t failed = caps->get(4) ? rtk::str::parse<uint32_t>(caps->get(4)->as_str()).value_or(0) : 0;
    const uint32_t exec_failed =
        caps->get(5) ? rtk::str::parse<uint32_t>(caps->get(5)->as_str()).value_or(0) : 0;
    const uint32_t timed_out =
        caps->get(6) ? rtk::str::parse<uint32_t>(caps->get(6)->as_str()).value_or(0) : 0;
    const uint32_t skipped =
        caps->get(7) ? rtk::str::parse<uint32_t>(caps->get(7)->as_str()).value_or(0) : 0;

    std::string binary_text;
    if (binaries > 1) {
      binary_text = fmt::format("{} binaries", binaries);
    } else if (binaries == 1) {
      binary_text = "1 binary";
    } else {
      binary_text = std::string();
    }

    if (failed + exec_failed + timed_out == 0) {
      // All pass - compact single line
      std::vector<std::string> parts{fmt::format("{} passed", passed)};
      if (skipped > 0) {
        parts.push_back(fmt::format("{} skipped", skipped));
      }
      const std::string meta = binary_text.empty() ? fmt::format("{}s", duration)
                                                   : fmt::format("{}, {}s", binary_text, duration);
      return fmt::format("cargo nextest: {} ({})", rtk::str::join(parts, ", "), meta);
    }

    // With failures - show failure details then summary
    std::string result;

    for (const std::string& failure : failures) {
      result += failure;
      result.push_back('\n');
    }

    if (has_cancel_line) {
      result += "Cancelling due to test failure\n";
    }

    std::vector<std::string> summary_parts{fmt::format("{} passed", passed)};
    if (failed > 0) {
      summary_parts.push_back(fmt::format("{} failed", failed));
    }
    if (exec_failed > 0) {
      summary_parts.push_back(fmt::format("{} exec failed", exec_failed));
    }
    if (timed_out > 0) {
      summary_parts.push_back(fmt::format("{} timed out", timed_out));
    }
    if (skipped > 0) {
      summary_parts.push_back(fmt::format("{} skipped", skipped));
    }
    const std::string meta = binary_text.empty() ? fmt::format("{}s", duration)
                                                 : fmt::format("{}, {}s", binary_text, duration);
    result += fmt::format("cargo nextest: {} ({})", rtk::str::join(summary_parts, ", "), meta);

    return std::string(rtk::str::trim(result));
  }

  // Fallback: if summary regex didn't match, show what we have
  if (!failures.empty()) {
    std::string result;
    for (const std::string& failure : failures) {
      result += failure;
      result.push_back('\n');
    }
    if (!summary_line.empty()) {
      result += summary_line;
    }
    return std::string(rtk::str::trim(result));
  }

  if (!summary_line.empty()) {
    return summary_line;
  }

  // Empty or unrecognized
  return std::string();
}


/// `#[derive(Deserialize)] struct CargoDiagnostic { level: String, #[serde(default)] message:
/// String, rendered: Option<String> }`
///
/// Rust declares this after `CargoJsonLine`, which holds it in an `Option`; C++ needs the
/// type complete where that member is declared, so the two swap places.
struct CargoDiagnostic {
  std::string level;
  std::string message;
  std::optional<std::string> rendered;
};

/// `#[derive(Deserialize)] struct CargoJsonLine { reason: String, message: Option<CargoDiagnostic> }`
struct CargoJsonLine {
  std::string reason;
  std::optional<CargoDiagnostic> message;
};

namespace {

/// serde's `#[derive(Deserialize)]` for `CargoDiagnostic`.
rtk::Result<CargoDiagnostic> cargo_diagnostic_from_json(const rtk::json::Value& v) {
  CargoDiagnostic out;
  out.level = RTK_TRY(rtk::json::field<std::string>(v, "level"));
  out.message = RTK_TRY(rtk::json::field_or_default<std::string>(v, "message"));
  out.rendered = RTK_TRY(rtk::json::field_opt<std::string>(v, "rendered"));
  return out;
}

/// serde's `#[derive(Deserialize)]` for `CargoJsonLine`.
rtk::Result<CargoJsonLine> cargo_json_line_from_json(const rtk::json::Value& v) {
  CargoJsonLine out;
  out.reason = RTK_TRY(rtk::json::field<std::string>(v, "reason"));
  const rtk::json::Value* message = rtk::json::get(v, "message");
  if (message != nullptr && !rtk::json::is_null(*message)) {
    out.message = RTK_TRY(cargo_diagnostic_from_json(*message));
  }
  return out;
}

}  // namespace

JsonDiagnostics extract_json_diagnostics(std::string_view raw) {
  std::vector<std::string> errors;
  std::vector<std::string> warnings;
  for (sv line : rtk::str::lines(raw)) {
    const sv trimmed = rtk::str::trim_start(line);
    if (!rtk::str::starts_with(trimmed, U'{')) {
      continue;
    }
    const rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(trimmed);
    if (parsed.is_err()) {
      continue;
    }
    const rtk::Result<CargoJsonLine> entry = cargo_json_line_from_json(parsed.value());
    if (entry.is_err()) {
      continue;
    }
    if (entry.value().reason != "compiler-message") {
      continue;
    }
    if (!entry.value().message) {
      continue;
    }
    const CargoDiagnostic& msg = *entry.value().message;
    std::vector<std::string>* bucket = nullptr;
    if (msg.level == "error" || msg.level == "error: internal compiler error") {
      bucket = &errors;
    } else if (msg.level == "warning") {
      bucket = &warnings;
    } else {
      continue;
    }
    if (rtk::str::starts_with(msg.message, "aborting due to") ||
        rtk::str::starts_with(msg.message, "could not compile") ||
        (rtk::str::contains(msg.message, "warning") &&
         rtk::str::contains(msg.message, "generated"))) {
      continue;
    }
    if (msg.rendered) {
      bucket->push_back(std::string(rtk::str::trim_end(rtk::core::utils::strip_ansi(*msg.rendered))));
    } else if (!msg.message.empty()) {
      bucket->push_back(msg.message);
    }
  }
  return JsonDiagnostics{std::move(errors), std::move(warnings)};
}

std::pair<size_t, size_t> merge_diag_counts(size_t error_count, size_t warnings,
                                            const JsonDiagnostics& json) {
  return {std::max(error_count, json.errors.size()), std::max(warnings, json.warnings.size())};
}

std::string cargo_build_success_line(size_t compiled, std::optional<std::string_view> finished,
                                     std::string_view label) {
  if (finished) {
    return fmt::format("cargo {} ({} crates compiled)\n{}\n", label, compiled, *finished);
  }
  return fmt::format("cargo {} ({} crates compiled)\n", label, compiled);
}

std::string cargo_build_failure_summary(size_t compiled, size_t errors, size_t warnings,
                                        const JsonDiagnostics& json, std::string_view label,
                                        int32_t exit_code) {
  std::string out;
  if (errors == 0 && warnings == 0) {
    out = fmt::format("cargo {}: failed (exit {})\n", label, exit_code);
  } else {
    out = fmt::format("cargo {}: {} errors, {} warnings ({} crates)\n", label, errors, warnings,
                      compiled);
  }
  constexpr size_t CAP_ERRORS = rtk::core::truncate::CAP_ERRORS;
  constexpr size_t CAP_WARNINGS = rtk::core::truncate::CAP_WARNINGS;
  if (!json.errors.empty()) {
    const std::vector<std::string> shown(json.errors.begin(),
                                         json.errors.begin() +
                                             std::min(json.errors.size(), CAP_ERRORS));
    out += rtk::core::utils::join_with_overflow(shown, json.errors.size(), CAP_ERRORS, "errors");
    out.push_back('\n');
  }
  if (!json.warnings.empty()) {
    const std::vector<std::string> shown(json.warnings.begin(),
                                         json.warnings.begin() +
                                             std::min(json.warnings.size(), CAP_WARNINGS));
    out += rtk::core::utils::join_with_overflow(shown, json.warnings.size(), CAP_WARNINGS,
                                                "warnings");
    out.push_back('\n');
  }
  if (json.errors.size() > CAP_ERRORS || json.warnings.size() > CAP_WARNINGS) {
    std::vector<std::string> full;
    full.reserve(json.errors.size() + json.warnings.size());
    for (const std::string& e : json.errors) full.push_back(e);
    for (const std::string& w : json.warnings) full.push_back(w);
    const std::string joined = rtk::str::join(full, "\n\n");
    const std::optional<std::string> hint =
        rtk::core::tee::force_tee_hint(joined, "cargo-json-issues");
    if (hint) {
      out += fmt::format("  {}\n", *hint);
    }
  }
  return out;
}

#ifdef RTK_TEST
std::string filter_cargo_build(std::string_view output) {
  return filter_cargo_build_labeled(output, "build", 0);
}
#endif

std::string filter_cargo_build_labeled(std::string_view output, std::string_view label,
                                       int32_t exit_code) {
  CargoBuildHandler handler = CargoBuildHandler::with_label(label);
  std::vector<std::vector<std::string>> blocks;
  std::vector<std::string> current_block;
  bool in_block = false;

  for (sv line : rtk::str::lines(output)) {
    if (handler.should_skip(line)) {
      continue;
    }
    if (handler.is_block_start(line)) {
      if (in_block && !current_block.empty()) {
        blocks.push_back(std::move(current_block));
        current_block.clear();
      }
      in_block = true;
      current_block.push_back(std::string(line));
    } else if (in_block) {
      if (handler.is_block_continuation(line, current_block)) {
        current_block.push_back(std::string(line));
      } else {
        blocks.push_back(std::move(current_block));
        current_block.clear();
        in_block = false;
      }
    }
  }
  if (!current_block.empty()) {
    blocks.push_back(std::move(current_block));
  }

  const JsonDiagnostics json = extract_json_diagnostics(output);
  const std::pair<size_t, size_t> counts =
      merge_diag_counts(handler.error_count, handler.warnings, json);
  const size_t errors = counts.first;
  const size_t warnings = counts.second;

  if (errors == 0 && warnings == 0 && exit_code == 0) {
    const std::string summary = cargo_build_success_line(
        handler.compiled,
        handler.finished_line ? std::optional<sv>(sv(*handler.finished_line)) : std::nullopt,
        label);
    return std::string(guard::never_worse(output, summary));
  }

  std::string result =
      cargo_build_failure_summary(handler.compiled, errors, warnings, json, label, exit_code);
  constexpr size_t MAX_CHECK_BLOCKS = rtk::core::truncate::CAP_ERRORS;
  for (size_t i = 0; i < blocks.size() && i < MAX_CHECK_BLOCKS; i++) {
    result += rtk::str::join(blocks[i], "\n");
    result.push_back('\n');
    if (i < blocks.size() - 1) {
      result.push_back('\n');
    }
  }
  if (blocks.size() > MAX_CHECK_BLOCKS) {
    result += fmt::format("\n… +{} more issues\n", blocks.size() - MAX_CHECK_BLOCKS);
    std::vector<std::string> joined_blocks;
    joined_blocks.reserve(blocks.size());
    for (const std::vector<std::string>& b : blocks) joined_blocks.push_back(rtk::str::join(b, "\n"));
    const std::string all_blocks = rtk::str::join(joined_blocks, "\n\n");
    const std::optional<std::string> hint =
        rtk::core::tee::force_tee_hint(all_blocks, "cargo-check-issues");
    if (hint) {
      result += fmt::format("  {}\n", *hint);
    }
  }
  return std::string(rtk::str::trim(result));
}


/// Parse a test result summary line
/// Format: "test result: ok. 15 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out;
/// finished in 0.01s"
std::optional<AggregatedTestResult> AggregatedTestResult::parse_line(std::string_view line) {
  static const rtk::Regex RE(
      R"(test result: (\w+)\.\s+(\d+) passed;\s+(\d+) failed;\s+(\d+) ignored;\s+(\d+) measured;\s+(\d+) filtered out(?:;\s+finished in ([\d.]+)s)?)");

  const std::optional<rtk::Captures> caps = RE.captures(line);
  if (!caps) {
    return std::nullopt;
  }
  if (!caps->get(1)) {
    return std::nullopt;
  }
  const sv status = caps->get(1)->as_str();

  // Only aggregate if status is "ok" (all tests passed)
  if (status != "ok") {
    return std::nullopt;
  }

  if (!caps->get(2) || !caps->get(3) || !caps->get(4) || !caps->get(5) || !caps->get(6)) {
    return std::nullopt;
  }
  const std::optional<size_t> passed = rtk::str::parse<size_t>(caps->get(2)->as_str());
  const std::optional<size_t> failed = rtk::str::parse<size_t>(caps->get(3)->as_str());
  const std::optional<size_t> ignored = rtk::str::parse<size_t>(caps->get(4)->as_str());
  const std::optional<size_t> measured = rtk::str::parse<size_t>(caps->get(5)->as_str());
  const std::optional<size_t> filtered_out = rtk::str::parse<size_t>(caps->get(6)->as_str());
  if (!passed || !failed || !ignored || !measured || !filtered_out) {
    return std::nullopt;
  }

  double duration_secs = 0.0;
  bool has_duration = false;
  if (caps->get(7)) {
    duration_secs = rtk::str::parse<double>(caps->get(7)->as_str()).value_or(0.0);
    has_duration = true;
  }

  AggregatedTestResult self;
  self.passed = *passed;
  self.failed = *failed;
  self.ignored = *ignored;
  self.measured = *measured;
  self.filtered_out = *filtered_out;
  self.suites = 1;
  self.duration_secs = duration_secs;
  self.has_duration = has_duration;
  return self;
}

/// Merge another test result into this one
void AggregatedTestResult::merge(const AggregatedTestResult& other) {
  passed += other.passed;
  failed += other.failed;
  ignored += other.ignored;
  measured += other.measured;
  filtered_out += other.filtered_out;
  suites += other.suites;
  duration_secs += other.duration_secs;
  has_duration = has_duration && other.has_duration;
}

/// Format as compact single line
std::string AggregatedTestResult::format_compact() const {
  std::vector<std::string> parts{fmt::format("{} passed", passed)};

  if (ignored > 0) {
    parts.push_back(fmt::format("{} ignored", ignored));
  }
  if (filtered_out > 0) {
    parts.push_back(fmt::format("{} filtered out", filtered_out));
  }

  const std::string counts = rtk::str::join(parts, ", ");

  const std::string suite_text =
      suites == 1 ? std::string("1 suite") : fmt::format("{} suites", suites);

  if (has_duration) {
    return fmt::format("cargo test: {} ({}, {:.2f}s)", counts, suite_text, duration_secs);
  }
  return fmt::format("cargo test: {} ({})", counts, suite_text);
}

}  // namespace detail

std::string filter_cargo_test(std::string_view output) {
  std::vector<std::string> failures;
  std::vector<std::string> summary_lines;
  bool in_failure_section = false;
  std::vector<std::string> current_failure;

  for (sv line : rtk::str::lines(output)) {
    // Skip compilation lines
    if (rtk::str::starts_with(rtk::str::trim_start(line), "Compiling") ||
        rtk::str::starts_with(rtk::str::trim_start(line), "Downloading") ||
        rtk::str::starts_with(rtk::str::trim_start(line), "Downloaded") ||
        rtk::str::starts_with(rtk::str::trim_start(line), "Finished")) {
      continue;
    }

    // Skip "running N tests" and individual "test ... ok" lines
    if (rtk::str::starts_with(line, "running ") ||
        (rtk::str::starts_with(line, "test ") && rtk::str::ends_with(line, "... ok"))) {
      continue;
    }

    // Detect failures section
    if (line == "failures:") {
      in_failure_section = true;
      continue;
    }

    if (in_failure_section) {
      if (rtk::str::starts_with(line, "test result:")) {
        in_failure_section = false;
        summary_lines.push_back(std::string(line));
      } else if (rtk::str::starts_with(line, "    ") || rtk::str::starts_with(line, "---- ")) {
        current_failure.push_back(std::string(line));
      } else if (rtk::str::trim(line).empty() && !current_failure.empty()) {
        failures.push_back(rtk::str::join(current_failure, "\n"));
        current_failure.clear();
      } else if (!rtk::str::trim(line).empty()) {
        current_failure.push_back(std::string(line));
      }
    }

    // Capture test result summary
    if (!in_failure_section && rtk::str::starts_with(line, "test result:")) {
      summary_lines.push_back(std::string(line));
    }
  }

  if (!current_failure.empty()) {
    failures.push_back(rtk::str::join(current_failure, "\n"));
  }

  std::string result;

  if (failures.empty() && !summary_lines.empty()) {
    // All passed - try to aggregate
    std::optional<detail::AggregatedTestResult> aggregated;
    bool all_parsed = true;

    for (const std::string& line : summary_lines) {
      std::optional<detail::AggregatedTestResult> parsed =
          detail::AggregatedTestResult::parse_line(line);
      if (parsed) {
        if (aggregated) {
          aggregated->merge(*parsed);
        } else {
          aggregated = std::move(parsed);
        }
      } else {
        all_parsed = false;
        break;
      }
    }

    // If all lines parsed successfully and we have at least one suite, return compact format
    if (all_parsed && aggregated && aggregated->suites > 0) {
      return aggregated->format_compact();
    }

    // Fallback: use original behavior if regex failed
    for (const std::string& line : summary_lines) {
      result += fmt::format("{}\n", line);
    }
    return std::string(rtk::str::trim(result));
  }

  if (!failures.empty()) {
    result += fmt::format("FAILURES ({}):\n", failures.size());
    constexpr size_t MAX_FAILURES = rtk::core::truncate::CAP_WARNINGS;
    for (size_t i = 0; i < failures.size() && i < MAX_FAILURES; i++) {
      result += fmt::format("{}. {}\n", i + 1, rtk::core::utils::truncate(failures[i], 200));
    }
    if (failures.size() > MAX_FAILURES) {
      result += fmt::format("\n… +{} more failures\n", failures.size() - MAX_FAILURES);
      const std::string all_failures = rtk::str::join(failures, "\n\n");
      const std::optional<std::string> hint =
          rtk::core::tee::force_tee_hint(all_failures, "cargo-test-failures");
      if (hint) {
        result += fmt::format("  {}\n", *hint);
      }
    }
    result.push_back('\n');
  }

  for (const std::string& line : summary_lines) {
    result += fmt::format("{}\n", line);
  }

  if (rtk::str::trim(result).empty()) {
    const detail::JsonDiagnostics json = detail::extract_json_diagnostics(output);
    bool has_compile_errors = !json.errors.empty();
    if (!has_compile_errors) {
      for (sv line : rtk::str::lines(output)) {
        const sv trimmed = rtk::str::trim_start(line);
        if (rtk::str::starts_with(trimmed, "error[") || rtk::str::starts_with(trimmed, "error:")) {
          has_compile_errors = true;
          break;
        }
      }
    }

    if (has_compile_errors) {
      const std::string build_filtered =
          detail::filter_cargo_build_labeled(output, "test", 0);
      if (rtk::str::contains(build_filtered, "cargo test:")) {
        return build_filtered;
      }
    }

    // Fallback: show last meaningful lines
    std::vector<sv> meaningful;
    for (sv l : rtk::str::lines(output)) {
      if (!rtk::str::trim(l).empty() && !rtk::str::starts_with(rtk::str::trim_start(l), "Compiling")) {
        meaningful.push_back(l);
      }
    }
    std::vector<sv> last5;
    for (auto it = meaningful.rbegin(); it != meaningful.rend() && last5.size() < 5; ++it) {
      last5.push_back(*it);
    }
    std::reverse(last5.begin(), last5.end());
    for (sv line : last5) {
      result += fmt::format("{}\n", line);
    }
  }

  return std::string(rtk::str::trim(result));
}


namespace detail {

/// Filter cargo clippy output - show full error blocks, group warnings by lint rule
std::string filter_cargo_clippy(std::string_view output) {
  std::unordered_map<std::string, std::vector<std::string>> by_rule;
  size_t error_count = 0;
  size_t warning_count = 0;
  // Each entry is a full multi-line error block (headline + location + code context)
  std::vector<std::vector<std::string>> error_blocks;

  std::string current_rule;
  bool in_error = false;
  std::vector<std::string> current_block;

  for (sv line : rtk::str::lines(output)) {
    // Skip compilation progress lines
    if (rtk::str::starts_with(rtk::str::trim_start(line), "Compiling") ||
        rtk::str::starts_with(rtk::str::trim_start(line), "Checking") ||
        rtk::str::starts_with(rtk::str::trim_start(line), "Downloading") ||
        rtk::str::starts_with(rtk::str::trim_start(line), "Downloaded") ||
        rtk::str::starts_with(rtk::str::trim_start(line), "Finished")) {
      if (in_error && !current_block.empty()) {
        error_blocks.push_back(current_block);
        current_block.clear();
        in_error = false;
      }
      continue;
    }

    // Skip noise: summary counts and abort lines
    if ((rtk::str::contains(line, "generated") && rtk::str::contains(line, "warning")) ||
        rtk::str::contains(line, "aborting due to") ||
        rtk::str::contains(line, "could not compile")) {
      continue;
    }

    const bool is_error_line =
        rtk::str::starts_with(line, "error:") || rtk::str::starts_with(line, "error[");
    const bool is_warning_line =
        rtk::str::starts_with(line, "warning:") || rtk::str::starts_with(line, "warning[");

    if (is_error_line || is_warning_line) {
      // Flush any in-progress error block before starting a new diagnostic
      if (in_error && !current_block.empty()) {
        error_blocks.push_back(current_block);
        current_block.clear();
      }
      in_error = false;

      if (is_error_line) {
        error_count += 1;
        in_error = true;
        current_block.push_back(std::string(line));
      } else {
        warning_count += 1;
      }

      // Extract rule/error-code from brackets for warning grouping
      const std::optional<size_t> bracket_start = rtk::str::rfind(line, U'[');
      if (bracket_start) {
        const std::optional<size_t> bracket_end = rtk::str::rfind(line, U']');
        if (bracket_end) {
          current_rule = std::string(rtk::str::slice(line, *bracket_start + 1, *bracket_end));
        } else {
          current_rule = std::string(line);
        }
      } else {
        const sv prefix = is_error_line ? sv("error: ") : sv("warning: ");
        current_rule = std::string(rtk::str::strip_prefix(line, prefix).value_or(line));
      }
    } else if (rtk::str::starts_with(rtk::str::trim_start(line), "--> ")) {
      const std::string location(
          rtk::str::trim_start_matches(rtk::str::trim_start(line), "--> "));
      if (!current_rule.empty()) {
        by_rule[current_rule].push_back(location);
      }
      if (in_error) {
        current_block.push_back(std::string(line));
      }
    } else if (in_error) {
      if (rtk::str::trim(line).empty()) {
        // Blank line terminates the error block
        if (!current_block.empty()) {
          error_blocks.push_back(current_block);
          current_block.clear();
        }
        in_error = false;
      } else if (current_block.size() < 15) {
        // Collect code-context lines (|, ^, = note:, help:, etc.)
        current_block.push_back(std::string(line));
      }
    }
  }

  // Flush final error block
  if (in_error && !current_block.empty()) {
    error_blocks.push_back(current_block);
  }

  if (error_count == 0 && warning_count == 0) {
    return "cargo clippy: No issues found";
  }

  std::string result;
  result += fmt::format("cargo clippy: {} errors, {} warnings\n", error_count, warning_count);

  // Show full error blocks so developers can see what needs fixing
  if (!error_blocks.empty()) {
    constexpr size_t MAX_CLIPPY_ERRORS = rtk::core::truncate::CAP_WARNINGS;
    result += "\nErrors:\n";
    for (size_t i = 0; i < error_blocks.size() && i < MAX_CLIPPY_ERRORS; i++) {
      for (const std::string& block_line : error_blocks[i]) {
        result += fmt::format("  {}\n", rtk::core::utils::truncate(block_line, 160));
      }
      result.push_back('\n');
    }
    if (error_blocks.size() > MAX_CLIPPY_ERRORS) {
      result += fmt::format("  … +{} more errors\n", error_blocks.size() - MAX_CLIPPY_ERRORS);
      std::vector<std::string> joined_blocks;
      joined_blocks.reserve(error_blocks.size());
      for (const std::vector<std::string>& b : error_blocks) {
        joined_blocks.push_back(rtk::str::join(b, "\n"));
      }
      const std::string all_blocks = rtk::str::join(joined_blocks, "\n\n");
      const std::optional<std::string> hint =
          rtk::core::tee::force_tee_hint(all_blocks, "cargo-clippy-errors");
      if (hint) {
        result += fmt::format("  {}\n", *hint);
      }
    }
  }

  // Sort warning rules by frequency. Rust's `sort_by_key` is stable, and its input order is a
  // `HashMap`'s (randomised), so ties have no fixed order there either; `std::stable_sort` over
  // the same key keeps every non-tied pair in Rust's order and fixes the ties to a single one.
  std::vector<std::pair<const std::string*, const std::vector<std::string>*>> rule_counts;
  rule_counts.reserve(by_rule.size());
  for (const auto& entry : by_rule) {
    rule_counts.emplace_back(&entry.first, &entry.second);
  }
  std::stable_sort(rule_counts.begin(), rule_counts.end(), [](const auto& a, const auto& b) {
    return a.second->size() > b.second->size();
  });

  constexpr size_t MAX_RULES = rtk::core::truncate::CAP_LIST;
  for (size_t i = 0; i < rule_counts.size() && i < MAX_RULES; i++) {
    const std::string& rule = *rule_counts[i].first;
    const std::vector<std::string>& locations = *rule_counts[i].second;
    result += fmt::format("  {} ({}x)\n", rule, locations.size());
    for (size_t j = 0; j < locations.size() && j < 3; j++) {
      result += fmt::format("    {}\n", locations[j]);
    }
    if (locations.size() > 3) {
      result += fmt::format("    … +{} more\n", locations.size() - 3);
    }
  }

  if (by_rule.size() > MAX_RULES) {
    result += fmt::format("\n… +{} more rules\n", by_rule.size() - MAX_RULES);
    std::vector<std::string> all_rule_lines;
    all_rule_lines.reserve(rule_counts.size());
    for (const auto& entry : rule_counts) {
      all_rule_lines.push_back(fmt::format("{} ({}x)", *entry.first, entry.second->size()));
    }
    const std::string all_rules = rtk::str::join(all_rule_lines, "\n");
    const std::optional<std::string> hint =
        rtk::core::tee::force_tee_tail_hint(all_rules, "cargo-clippy-rules", MAX_RULES + 1);
    if (hint) {
      result += fmt::format("  {}\n", *hint);
    }
  }

  return std::string(rtk::str::trim(result));
}

std::string filter_cargo_clippy_json(std::string_view output, int32_t exit_code) {
  const JsonDiagnostics json = extract_json_diagnostics(output);
  if (json.errors.empty() && json.warnings.empty() && exit_code == 0) {
    return "cargo clippy: No issues found";
  }
  return filter_cargo_build_labeled(output, "clippy", exit_code);
}

}  // namespace detail

}  // namespace rtk::cmds::rust::cargo_cmd
