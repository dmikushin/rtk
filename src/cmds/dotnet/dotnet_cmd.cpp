// Filters dotnet CLI output — build, test, and format results.

#include "cmds/dotnet/dotnet_cmd.hpp"

#include "compat/args.hpp"
#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/args_utils.hpp"
#include "core/guard.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/user_env.hpp"
#include "core/tracking.hpp"
#include "core/user_dirs.hpp"
#include "core/utils.hpp"

#include "cmds/dotnet/binlog.hpp"
#include "cmds/dotnet/dotnet_format_report.hpp"
#include "cmds/dotnet/dotnet_trx.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::dotnet::dotnet_cmd {

using detail::ARCH;
using detail::CONFIGURATION;
using detail::DOTNET_GRAMMAR;
using detail::FILTER;
using detail::FRAMEWORK;
using detail::LOGGER;
using detail::MtpProjectKind;
using detail::OS;
using detail::REPORT;
using detail::RESULTS_DIRECTORY;
using detail::RUNTIME;
using detail::TestRunnerMode;

namespace detail {

rtk::Result<int32_t> run_dotnet_with_binlog_impl(std::string_view subcommand,
                                                 const std::vector<std::string>& args_in,
                                                 uint8_t verbose);
rtk::PathBuf temp_dir();
rtk::Result<int32_t> run_dotnet_with_binlog(std::string_view subcommand,
                                            const std::vector<std::string>& args,
                                            uint8_t verbose) {
  return run_dotnet_with_binlog_impl(subcommand, args, verbose);
}

}  // namespace detail

namespace {

rtk::Result<int32_t> run_dotnet_with_binlog(std::string_view subcommand,
                                            const std::vector<std::string>& args,
                                            uint8_t verbose) {
  return detail::run_dotnet_with_binlog_impl(subcommand, args, verbose);
}

}  // namespace

rtk::Result<int32_t> run_build(const std::vector<std::string>& args, uint8_t verbose) {
  return run_dotnet_with_binlog("build", args, verbose);
}

rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose) {
  return run_dotnet_with_binlog("test", args, verbose);
}

rtk::Result<int32_t> run_restore(const std::vector<std::string>& args, uint8_t verbose) {
  return run_dotnet_with_binlog("restore", args, verbose);
}

rtk::Result<int32_t> run_format(const std::vector<std::string>& args_in, uint8_t verbose) {
  const std::vector<std::string> args = rtk::core::args_utils::restore_double_dash(args_in);
  if (std::optional<std::vector<std::string>> forwarded = detail::help_forward("format", args)) {
    return run_passthrough(*forwarded, verbose);
  }
  const std::vector<Token> tokens = detail::tokenize_dotnet_args(args);
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  const auto [report_path, cleanup_report_path] = detail::resolve_format_report_path(tokens);
  rtk::Command cmd = rtk::core::utils::resolved_command("dotnet");
  cmd.env(std::string(detail::DOTNET_CLI_UI_LANGUAGE),
          std::string(detail::DOTNET_CLI_UI_LANGUAGE_VALUE));
  cmd.arg("format");

  for (const std::string& arg :
       detail::build_effective_dotnet_format_args(args, tokens, report_path ? &*report_path : nullptr)) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: dotnet format {}", rtk::str::join(args, " "));
  }

  const rtk::SystemTime command_started_at = rtk::SystemTime::now();
  const rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run dotnet format"));
  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

  const bool check_mode = !detail::has_write_mode_override(tokens);
  const std::string filtered = detail::format_report_summary_or_raw(
      report_path ? &*report_path : nullptr, check_mode, raw, command_started_at);
  const std::string_view shown = rtk::core::guard::never_worse(raw, filtered);
  rtk::io::println("{}", shown);

  const std::string tracked = rtk::core::shell::with_args("dotnet format", rtk::core::shell::display_args(args));
  timer.track(tracked, fmt::format("rtk {}", tracked), raw, shown);

  if (cleanup_report_path && report_path) {
    detail::cleanup_temp_file(*report_path);
  }

  return result.exit_code;
}

rtk::Result<int32_t> run_passthrough(const std::vector<std::string>& args, uint8_t verbose) {
  if (args.empty()) {
    RTK_BAIL("dotnet: no subcommand specified");
  }

  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  const std::string subcommand = args[0];

  rtk::Command cmd = rtk::core::utils::resolved_command("dotnet");
  cmd.env(std::string(detail::DOTNET_CLI_UI_LANGUAGE),
          std::string(detail::DOTNET_CLI_UI_LANGUAGE_VALUE));
  cmd.arg(subcommand);
  for (size_t index = 1; index < args.size(); index++) {
    cmd.arg(args[index]);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: dotnet {} ...", subcommand);
  }

  const rtk::core::stream::CaptureResult result = RTK_TRY(
      rtk::core::stream::exec_capture(cmd).with_context(
          [&] { return fmt::format("Failed to run dotnet {}", subcommand); }));

  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

  rtk::io::print("{}", result.stdout);
  rtk::io::eprint("{}", result.stderr);

  const std::string label = fmt::format("dotnet {}", rtk::core::shell::quote_word(subcommand));
  timer.track(label, fmt::format("rtk {}", label), raw, raw);

  return result.exit_code;
}

namespace detail {

std::optional<std::vector<std::string>> help_forward(std::string_view subcommand,
                                                     const std::vector<std::string>& args) {
  if (!rtk::core::runner::requests_help_args("dotnet", args)) return std::nullopt;
  return forwarded_dotnet_args(subcommand, args);
}

std::vector<std::string> forwarded_dotnet_args(std::string_view subcommand,
                                               const std::vector<std::string>& args) {
  std::vector<std::string> out;
  out.emplace_back(subcommand);
  out.insert(out.end(), args.begin(), args.end());
  return out;
}

}  // namespace detail

namespace detail {

rtk::Result<int32_t> run_dotnet_with_binlog_impl(std::string_view subcommand,
                                                 const std::vector<std::string>& args_in,
                                                 uint8_t verbose) {
  const std::vector<std::string> args = rtk::core::args_utils::restore_double_dash(args_in);
  // Forwarded clean rather than left to the guard in stream::capture: by then RTK has
  // injected `-bl:<tmp>.binlog`, and an injected flag can change what a tool prints for
  // help -- git's `--no-pager` turns its man page into a one-screen usage (#4198).
  if (std::optional<std::vector<std::string>> forwarded = help_forward(subcommand, args)) {
    return run_passthrough(*forwarded, verbose);
  }
  const std::vector<Token> tokens = tokenize_dotnet_args(args);
  if (subcommand == "test" && has_test_discovery_arg(tokens)) {
    return run_passthrough(forwarded_dotnet_args(subcommand, args), verbose);
  }
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  const rtk::PathBuf binlog_path = build_binlog_path(subcommand);
  const bool should_expect_binlog = subcommand != "test" || has_binlog_arg(tokens);

  // Once, not once per consumer: it walks the filesystem, and both the results-directory
  // lookup and the injection below have to agree on the answer.
  const TestRunnerMode runner_mode =
      subcommand == "test" ? detect_test_runner_mode(tokens) : TestRunnerMode::Classic;

  // For test commands, prefer user-provided results directory; otherwise create isolated one.
  const auto [trx_results_dir, cleanup_trx_results_dir] =
      resolve_trx_results_dir(subcommand, tokens, runner_mode);

  rtk::Command cmd = rtk::core::utils::resolved_command("dotnet");
  cmd.env(std::string(DOTNET_CLI_UI_LANGUAGE), std::string(DOTNET_CLI_UI_LANGUAGE_VALUE));
  cmd.arg(std::string(subcommand));

  for (const std::string& arg : build_effective_dotnet_args(subcommand, args, tokens, binlog_path,
                                                            trx_results_dir ? &*trx_results_dir
                                                                            : nullptr,
                                                            runner_mode)) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: dotnet {} {}", subcommand, rtk::str::join(args, " "));
  }

  const rtk::SystemTime command_started_at = rtk::SystemTime::now();
  const rtk::core::stream::CaptureResult result = RTK_TRY(
      rtk::core::stream::exec_capture(cmd).with_context(
          [&] { return fmt::format("Failed to run dotnet {}", subcommand); }));

  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);
  const bool command_success = result.success();

  std::string filtered;
  bool needs_raw_fallback = true;
  if (subcommand == "build") {
    const binlog::BuildSummary binlog_summary =
        should_expect_binlog && binlog_path.exists()
            ? normalize_build_summary(binlog::parse_build(binlog_path).unwrap_or_default(),
                                      command_success)
            : binlog::BuildSummary{};
    const binlog::BuildSummary raw_summary =
        normalize_build_summary(binlog::parse_build_from_text(raw), command_success);
    const binlog::BuildSummary summary = merge_build_summaries(binlog_summary, raw_summary);
    filtered = format_build_output(summary, binlog_path);
    needs_raw_fallback = true;
  } else if (subcommand == "test") {
    // First try to parse from binlog/console output
    const binlog::TestSummary parsed_summary =
        should_expect_binlog && binlog_path.exists()
            ? binlog::parse_test(binlog_path).unwrap_or_default()
            : binlog::TestSummary{};
    const binlog::TestSummary raw_summary = binlog::parse_test_from_text(raw);
    const binlog::TestSummary merged_summary = merge_test_summaries(parsed_summary, raw_summary);
    const std::vector<rtk::PathBuf> reported_trx_paths = find_reported_trx_paths(raw);
    const binlog::TestSummary summary = merge_test_summary_from_trx(
        merged_summary, trx_results_dir ? &*trx_results_dir : nullptr,
        dotnet_trx::find_recent_trx_in_testresults(), reported_trx_paths, command_started_at);

    const binlog::TestSummary normalized = normalize_test_summary(summary, command_success);
    const binlog::BuildSummary binlog_diagnostics =
        should_expect_binlog && binlog_path.exists()
            ? normalize_build_summary(binlog::parse_build(binlog_path).unwrap_or_default(),
                                      command_success)
            : binlog::BuildSummary{};
    const binlog::BuildSummary raw_diagnostics =
        normalize_build_summary(binlog::parse_build_from_text(raw), command_success);
    const binlog::BuildSummary test_build_summary =
        merge_build_summaries(binlog_diagnostics, raw_diagnostics);
    // The `Failed Tests:` section already carries failure detail parsed from
    // TRX/console; skip the raw-stdout prepend when it would only duplicate it.
    // See issue #2501.
    needs_raw_fallback = test_needs_raw_fallback(normalized);
    filtered = format_test_output(normalized, test_build_summary.errors,
                                 test_build_summary.warnings, binlog_path);
  } else if (subcommand == "restore") {
    const binlog::RestoreSummary binlog_summary =
        should_expect_binlog && binlog_path.exists()
            ? normalize_restore_summary(binlog::parse_restore(binlog_path).unwrap_or_default(),
                                        command_success)
            : binlog::RestoreSummary{};
    const binlog::RestoreSummary raw_summary =
        normalize_restore_summary(binlog::parse_restore_from_text(raw), command_success);
    const binlog::RestoreSummary summary = merge_restore_summaries(binlog_summary, raw_summary);

    const auto [raw_errors, raw_warnings] = binlog::parse_restore_issues_from_text(raw);

    filtered = format_restore_output(summary, raw_errors, raw_warnings, binlog_path);
    needs_raw_fallback = true;
  } else {
    filtered = raw;
    needs_raw_fallback = true;
  }

  const std::string output_to_print =
      compose_failure_output(command_success, needs_raw_fallback, result.stdout, result.stderr,
                             filtered);

  const std::string_view shown = rtk::core::guard::never_worse(raw, output_to_print);
  rtk::io::println("{}", shown);

  const std::string tracked =
      fmt::format("dotnet {} {}", subcommand, rtk::core::shell::display_args(args));
  timer.track(tracked, fmt::format("rtk {}", tracked), raw, shown);

  cleanup_temp_file(binlog_path);
  if (cleanup_trx_results_dir && trx_results_dir) {
    cleanup_temp_dir(*trx_results_dir);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Binlog cleaned up: {}", binlog_path.display());
  }

  return result.exit_code;
}

rtk::PathBuf build_binlog_path(std::string_view subcommand) {
  return temp_dir().join(rtk::Path(fmt::format(
      "rtk_dotnet_{}_{}.binlog", std::string(subcommand), unique_temp_suffix())));
}

rtk::PathBuf build_trx_results_dir() {
  return temp_dir().join(
      rtk::Path(fmt::format("rtk_dotnet_testresults_{}", unique_temp_suffix())));
}

/// `std::env::temp_dir()`: `TMPDIR` when it is set and not empty, else `/tmp`. Read
/// through `user_env`, which is the environment accessor the isolation scan allows (a
/// test build sees only what the test set, as the Rust redirect does).
rtk::PathBuf temp_dir() {
  if (std::optional<std::string> tmpdir = rtk::core::user_env::var_os("TMPDIR")) {
    if (!tmpdir->empty()) return rtk::PathBuf(*tmpdir);
  }
  return rtk::PathBuf("/tmp");
}

std::string unique_temp_suffix() {
  const rtk::Result<rtk::Duration> elapsed =
      rtk::SystemTime::now().duration_since(rtk::SystemTime::unix_epoch());
  const uint64_t ts = elapsed.is_ok() ? elapsed.value().as_millis() : 0;
  const uint32_t pid = rtk::process_id();
  const uint64_t seq = TEMP_PATH_COUNTER.fetch_add(1, std::memory_order_relaxed);

  // Keep suffix compact to avoid long temp paths while preserving practical uniqueness.
  return fmt::format("{:x}{:x}{:x}", ts, pid, seq);
}

std::pair<std::optional<rtk::PathBuf>, bool> resolve_trx_results_dir(
    std::string_view subcommand, std::span<const Token> tokens, TestRunnerMode runner_mode) {
  if (subcommand != "test") {
    return {std::nullopt, false};
  }

  if (std::optional<rtk::PathBuf> user_dir = extract_results_directory_arg(tokens, runner_mode)) {
    return {user_dir, false};
  }

  if (runner_mode == TestRunnerMode::Classic && has_trx_logger_arg(tokens)) {
    return {std::nullopt, false};
  }

  return {build_trx_results_dir(), true};
}

rtk::PathBuf build_format_report_path() {
  return temp_dir().join(
      rtk::Path(fmt::format("rtk_dotnet_format_{}.json", unique_temp_suffix())));
}

std::pair<std::optional<rtk::PathBuf>, bool> resolve_format_report_path(
    std::span<const Token> tokens) {
  if (std::optional<rtk::PathBuf> user_report_path = extract_report_arg(tokens)) {
    return {user_report_path, false};
  }

  return {build_format_report_path(), true};
}

std::vector<std::string> build_effective_dotnet_format_args(const std::vector<std::string>& args,
                                                            std::span<const Token> tokens,
                                                            const rtk::Path* report_path) {
  const bool force_write_mode = has_write_mode_override(tokens);
  std::vector<std::string> injected;
  if (!force_write_mode && !has_verify_no_changes_arg(tokens)) {
    injected.emplace_back("--verify-no-changes");
  }
  if (!has_report_arg(tokens) && report_path != nullptr) {
    injected.emplace_back("--report");
    injected.emplace_back(report_path->display());
  }

  // Injected flags go before the user's own `--`: dotnet parks everything past it in
  // UnparsedTokens, so a `--verify-no-changes` after the boundary never applies and format
  // rewrites the tree while RTK still reports check mode.
  const size_t boundary = rtk::core::arg_tokenizer::injection_point(tokens, args.size());
  std::vector<size_t> write_args;
  for (const Token* token : write_override_tokens(tokens)) {
    write_args.push_back(token->source_index);
  }
  std::vector<std::string> effective;
  effective.reserve(args.size() + injected.size());
  for (size_t index = 0; index < args.size(); index++) {
    if (index == boundary) {
      effective.insert(effective.end(), injected.begin(), injected.end());
      injected.clear();
    }
    if (std::find(write_args.begin(), write_args.end(), index) == write_args.end()) {
      effective.push_back(args[index]);
    }
  }
  effective.insert(effective.end(), injected.begin(), injected.end());

  return effective;
}

/// A report older than the command that was supposed to write it is a leftover from a
/// previous run, and printing it would answer the wrong question.
bool is_fresh_report(const rtk::Path& path, rtk::SystemTime command_started_at) {
  const rtk::Result<rtk::fs::Metadata> metadata = rtk::fs::metadata(path);
  if (metadata.is_err()) {
    return false;
  }

  const rtk::SystemTime modified_at = metadata.value().modified;

  return modified_at.duration_since(command_started_at).is_ok();
}

std::string format_report_summary_or_raw(const rtk::Path* report_path, bool check_mode,
                                         std::string_view raw, rtk::SystemTime command_started_at) {
  if (report_path == nullptr) {
    return std::string(raw);
  }

  if (!is_fresh_report(*report_path, command_started_at)) {
    return std::string(raw);
  }

  rtk::Result<dotnet_format_report::FormatSummary> summary =
      dotnet_format_report::parse_format_report(*report_path);
  if (summary.is_err()) return std::string(raw);
  return format_dotnet_format_output(summary.value(), check_mode);
}

std::string format_dotnet_format_output(const dotnet_format_report::FormatSummary& summary,
                                        bool check_mode) {
  const size_t changed_count = summary.files_with_changes.size();

  if (changed_count == 0) {
    return fmt::format("ok dotnet format: {} files formatted correctly", summary.total_files);
  }

  if (!check_mode) {
    return fmt::format("ok dotnet format: formatted {} files ({} already formatted)", changed_count,
                       summary.files_unchanged);
  }

  std::string output = fmt::format("Format: {} files need formatting", changed_count);

  const size_t MAX_FORMAT_FILES = rtk::core::truncate::CAP_LIST;
  for (size_t index = 0; index < summary.files_with_changes.size() && index < MAX_FORMAT_FILES;
       index++) {
    const dotnet_format_report::FileWithChanges& file = summary.files_with_changes[index];
    const dotnet_format_report::ChangeDetail& first_change = file.changes[0];
    const std::string_view rule = first_change.diagnostic_id.empty()
                                      ? std::string_view(first_change.format_description)
                                      : std::string_view(first_change.diagnostic_id);
    output += fmt::format("\n{}. {} (line {}, col {}, {})", index + 1, file.path,
                          first_change.line_number, first_change.char_number, rule);
  }

  if (changed_count > MAX_FORMAT_FILES) {
    output += fmt::format("\n… +{} more files", changed_count - MAX_FORMAT_FILES);
    std::vector<std::string> all_files;
    for (const dotnet_format_report::FileWithChanges& file : summary.files_with_changes) {
      all_files.push_back(file.path);
    }
    if (std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
            rtk::str::join(all_files, "\n"), "dotnet-format-files", MAX_FORMAT_FILES + 1)) {
      output += fmt::format(" {}", *hint);
    }
  }

  output += fmt::format("\n\nok {} files already formatted\nRun `dotnet format` to apply fixes",
                        summary.files_unchanged);
  return output;
}

void cleanup_temp_file(const rtk::Path& path) {
  if (path.exists()) {
    (void)rtk::fs::remove_file(path);
  }
}

void cleanup_temp_dir(const rtk::Path& path) {
  if (path.exists()) {
    (void)rtk::fs::remove_dir_all(path);
  }
}

binlog::TestSummary merge_test_summary_from_trx(binlog::TestSummary summary,
                                                const rtk::Path* trx_results_dir,
                                                std::optional<rtk::PathBuf> fallback_trx_path,
                                                const std::vector<rtk::PathBuf>& reported_trx_paths,
                                                rtk::SystemTime command_started_at) {
  std::optional<binlog::TestSummary> trx_summary;

  if (trx_results_dir != nullptr && trx_results_dir->exists()) {
    trx_summary =
        dotnet_trx::parse_trx_files_in_dir_since(*trx_results_dir, command_started_at);

    if (!trx_summary) {
      trx_summary = dotnet_trx::parse_trx_files_in_dir(*trx_results_dir);
    }
  }

  if (!trx_summary) {
    trx_summary = parse_reported_trx_files(reported_trx_paths, command_started_at);
  }

  if (!trx_summary && fallback_trx_path) {
    trx_summary = dotnet_trx::parse_trx_file_since(*fallback_trx_path, command_started_at);
  }

  if (!trx_summary) {
    return summary;
  }

  if (trx_summary->total > 0 && (summary.total == 0 || trx_summary->total >= summary.total)) {
    summary.passed = trx_summary->passed;
    summary.failed = trx_summary->failed;
    summary.skipped = trx_summary->skipped;
    summary.total = trx_summary->total;
  }

  if (summary.failed_tests.empty() && !trx_summary->failed_tests.empty()) {
    summary.failed_tests = std::move(trx_summary->failed_tests);
  }

  if (trx_summary->duration_text) {
    summary.duration_text = std::move(trx_summary->duration_text);
  }

  if (trx_summary->project_count > summary.project_count) {
    summary.project_count = trx_summary->project_count;
  }

  return summary;
}

std::vector<rtk::PathBuf> find_reported_trx_paths(std::string_view raw) {
  std::vector<rtk::PathBuf> paths;
  const std::vector<std::string_view> fragments = rtk::str::split(raw, "Results File:");
  for (size_t index = 1; index < fragments.size(); index++) {
    const std::vector<std::string_view> fragment_lines = rtk::str::lines(fragments[index]);
    if (fragment_lines.empty()) continue;
    rtk::PathBuf path(rtk::str::trim(fragment_lines[0]));
    const std::optional<std::string> extension = path.extension();
    if (!extension || !rtk::str::eq_ignore_ascii_case(*extension, "trx") ||
        std::find(paths.begin(), paths.end(), path) != paths.end()) {
      continue;
    }
    paths.push_back(path);
  }
  return paths;
}

std::optional<binlog::TestSummary> parse_reported_trx_files(
    const std::vector<rtk::PathBuf>& paths, rtk::SystemTime command_started_at) {
  binlog::TestSummary merged;
  bool parsed_any = false;

  for (const rtk::PathBuf& path : paths) {
    std::optional<binlog::TestSummary> parsed =
        dotnet_trx::parse_trx_file_since(path, command_started_at);
    if (!parsed) {
      continue;
    }

    parsed_any = true;
    merged.passed += parsed->passed;
    merged.failed += parsed->failed;
    merged.skipped += parsed->skipped;
    merged.total += parsed->total;
    merged.project_count += std::max<size_t>(parsed->project_count, 1);
    merged.failed_tests.insert(merged.failed_tests.end(),
                               std::make_move_iterator(parsed->failed_tests.begin()),
                               std::make_move_iterator(parsed->failed_tests.end()));
    if (!merged.duration_text) {
      merged.duration_text = std::move(parsed->duration_text);
    }
  }

  if (!parsed_any) return std::nullopt;
  return merged;
}

std::vector<std::string> build_effective_dotnet_args(std::string_view subcommand,
                                                     const std::vector<std::string>& args,
                                                     std::span<const Token> tokens,
                                                     const rtk::Path& binlog_path,
                                                     const rtk::Path* trx_results_dir,
                                                     TestRunnerMode runner_mode) {
  std::vector<std::string> effective;

  if (subcommand != "test" && !has_binlog_arg(tokens)) {
    effective.push_back(fmt::format("-bl:{}", binlog_path.display()));
  }

  if (subcommand != "test" && !has_verbosity_arg(tokens)) {
    effective.emplace_back("-v:minimal");
  }

  // --nologo: skip for MtpNative — args pass directly to the MTP runtime which
  // does not understand MSBuild/VSTest flags.
  if (runner_mode != TestRunnerMode::MtpNative && !has_nologo_arg(tokens)) {
    effective.emplace_back("-nologo");
  }

  if (subcommand == "test") {
    if (runner_mode == TestRunnerMode::Classic) {
      if (!has_trx_logger_arg(tokens)) {
        effective.emplace_back("--logger");
        effective.emplace_back("trx");
      }
      if (!has_results_directory_arg(tokens, runner_mode) && trx_results_dir != nullptr) {
        effective.emplace_back("--results-directory");
        effective.push_back(trx_results_dir->display());
      }
      effective.insert(effective.end(), args.begin(), args.end());
    } else if (runner_mode == TestRunnerMode::MtpNative) {
      // In .NET 10 native MTP mode, --report-trx is a direct dotnet test flag.
      // Modern MTP frameworks (TUnit 1.19.74+, MSTest, xUnit with MTP runner)
      // include Microsoft.Testing.Extensions.TrxReport natively.
      if (!has_report_trx_arg(tokens)) {
        effective.emplace_back("--report-trx");
      }
      effective.insert(effective.end(), args.begin(), args.end());
    } else {
      // In VsTestBridge mode (supported on .NET 9 SDK and earlier), --report-trx
      // goes after the -- separator so it reaches the MTP runtime.
      if (!has_report_trx_arg(tokens)) {
        const std::vector<std::string> injected = inject_report_trx_into_args(args, tokens);
        effective.insert(effective.end(), injected.begin(), injected.end());
      } else {
        effective.insert(effective.end(), args.begin(), args.end());
      }
    }
  } else {
    effective.insert(effective.end(), args.begin(), args.end());
  }

  return effective;
}

bool has_binlog_arg(std::span<const Token> tokens) {
  // Unscoped: wherever the user put `-bl`, that is the binlog that gets written, and RTK
  // adding its own would give MSBuild two binary loggers and parse the wrong one.
  return rtk::core::arg_tokenizer::has_flag(tokens, DOTNET_GRAMMAR, "bl");
}

bool has_verbosity_arg(std::span<const Token> tokens) {
  return dotnet_has_loose_flag(tokens, "v") || dotnet_has_loose_flag(tokens, "verbosity");
}

bool has_test_discovery_arg(std::span<const Token> tokens) {
  for (const Token& token : dotnet_own_tokens(tokens)) {
    if (token.kind == rtk::core::arg_tokenizer::TokenKind::Long && token.double_dash &&
        !token.attached && rtk::str::eq_ignore_ascii_case(token.text, "list-tests")) {
      return true;
    }
    if (token.kind == rtk::core::arg_tokenizer::TokenKind::Long && !token.double_dash &&
        !token.slash && !token.attached && rtk::str::eq_ignore_ascii_case(token.text, "t")) {
      return true;
    }
  }
  return false;
}

MtpProjectKind scan_mtp_kind_in_file(const rtk::Path& path) {
  const rtk::Result<std::string> read = rtk::fs::read_to_string(path);
  if (read.is_err()) return MtpProjectKind::None;
  const std::string& content_ref = read.value();
  const dotnet_trx::XmlReader reader = dotnet_trx::xml_reader(content_ref);

  // The text of the MTP property being read, if inside one.
  std::optional<std::string> value;
  const auto is_true = [](const std::optional<std::string>& value) {
    return value.has_value() && rtk::str::eq_ignore_ascii_case(rtk::str::trim(*value), "true");
  };

  // Decided after the loop: a malformed end tag or a truncated file still ends a
  // value read in full.
  (void)dotnet_trx::for_each_xml_event(reader, [&](const dotnet_trx::XmlEvent& event) {
    if (event.kind == dotnet_trx::XmlEvent::Kind::Start) {
      const std::string name_lower = rtk::str::to_lowercase(event.name);
      // All project-file MTP properties run in VSTest bridge mode and require
      // MTP-specific args to come after `--`. Only global.json MTP mode is native.
      const bool is_mtp_element = name_lower == "usemicrosofttestingplatformrunner" ||
                                  name_lower == "usetestingplatformrunner" ||
                                  name_lower == "testingplatformdotnettestsupport";
      // `value = is_mtp_element.then(String::new)`: assigned either way, so a child
      // element that is not an MTP property ends whatever value was being read. MSBuild
      // reads a property as its inner XML, which a child element makes something other
      // than `true`.
      value = is_mtp_element ? std::optional<std::string>(std::string()) : std::nullopt;
    } else if (event.kind == dotnet_trx::XmlEvent::Kind::Text ||
               event.kind == dotnet_trx::XmlEvent::Kind::CData ||
               event.kind == dotnet_trx::XmlEvent::Kind::GeneralRef) {
      if (value) {
        dotnet_trx::push_content(event, *value);
      }
    } else if (event.kind == dotnet_trx::XmlEvent::Kind::Empty) {
      // MSBuild reads a property as its inner XML, which a child element makes
      // something other than `true`.
      value = std::nullopt;
    } else if (event.kind == dotnet_trx::XmlEvent::Kind::End) {
      if (is_true(value)) {
        return false;
      }
      value = std::nullopt;
    }
    return true;
  });

  if (is_true(value)) {
    return MtpProjectKind::VsTestBridge;
  }
  return MtpProjectKind::None;
}

bool parse_global_json_mtp_mode(const rtk::Path& path) {
  const rtk::Result<std::string> read = rtk::fs::read_to_string(path);
  if (read.is_err()) return false;
  rtk::Result<rtk::json::Value> json = rtk::core::utils::from_json_str<rtk::json::Value>(read.value());
  if (json.is_err()) return false;
  const rtk::json::Value& value = json.value();
  const rtk::json::Value* test = rtk::json::get(value, "test");
  if (test == nullptr) return false;
  const rtk::json::Value* runner = rtk::json::get(*test, "runner");
  if (runner == nullptr) return false;
  const std::optional<std::string_view> name = rtk::json::as_str(*runner);
  if (!name) return false;
  return rtk::str::eq_ignore_ascii_case(*name, "Microsoft.Testing.Platform");
}

/// Checks whether the `global.json` closest to the current directory enables the .NET 10
/// native MTP mode (`"test": { "runner": "Microsoft.Testing.Platform" }`).
bool is_global_json_mtp_mode(const rtk::Path& start_dir) {
  const rtk::Result<rtk::Path> canonical = rtk::fs::canonicalize(start_dir);
  if (canonical.is_err()) return false;
  const rtk::Path& start = canonical.value();
  // Stop at the first global.json found, regardless of its result.
  for (const rtk::Path& dir : rtk::core::user_dirs::ancestors(start)) {
    const rtk::Path path = dir.join(rtk::Path("global.json"));
    if (path.exists()) {
      return parse_global_json_mtp_mode(path);
    }
  }
  return false;
}

/// Detects which test runner mode the targeted project(s) use. Priority: global.json
/// (MtpNative, overrides project-level properties) > project-file/Directory.Build.props
/// (MtpVsTestBridge) > Classic.
///
/// `explicit_projects` below relies on [`DOTNET_GRAMMAR`]'s allowlist being exhaustive; a
/// missing value-taking flag whose value ends in `.csproj`/`.fsproj`/`.vbproj` would be
/// misread as an explicit project path.
TestRunnerMode detect_test_runner_mode(std::span<const Token> tokens) {
  return detect_test_runner_mode_in_dir(tokens, rtk::core::user_dirs::in_working_dir("."));
}

/// `scan_dir` is where every filesystem probe starts: the project-file scan when no
/// project is named, and the upward walks for `global.json` and `Directory.Build.props`. A
/// parameter rather than a hardcoded "." so tests point it at an isolated tempdir instead
/// of racing on the real process cwd -- all three probes have to honour it, or a developer
/// working beneath a `global.json` decides the result and the tempdir assertions become
/// decorative.
TestRunnerMode detect_test_runner_mode_in_dir(std::span<const Token> tokens,
                                              const rtk::Path& scan_dir) {
  // global.json MTP mode takes overall precedence — when set, dotnet test runs MTP
  // natively regardless of project file properties.
  if (is_global_json_mtp_mode(scan_dir)) {
    return TestRunnerMode::MtpNative;
  }

  static const std::vector<std::string_view> project_extensions = {"csproj", "fsproj", "vbproj"};

  // Candidate project paths: unconsumed positionals before the user's own `--` (tokens
  // past it are forwarded to the test runner, not to dotnet) ending in one of these
  // extensions. A single-segment absolute path (`/Other.csproj`) tokenizes as a slash
  // *flag* -- structure alone can't tell it from a switch, and this tokenizer does no
  // I/O -- so the extension is what settles it: no MSBuild switch is named `.csproj`.
  const std::optional<size_t> dashdash = rtk::core::arg_tokenizer::dashdash_index(tokens);
  const std::optional<size_t> boundary =
      dashdash ? std::optional<size_t>(tokens[*dashdash].source_index) : std::nullopt;
  const auto is_project = [](std::string_view name) {
    const std::string lower = rtk::str::to_ascii_lowercase(name);
    for (std::string_view ext : project_extensions) {
      if (rtk::str::ends_with(lower, fmt::format(".{}", ext))) return true;
    }
    return false;
  };
  std::vector<std::string> explicit_projects;
  for (const Token& token : tokens) {
    if (boundary && !(token.source_index < *boundary)) continue;
    if (token.is_free_positional() && is_project(token.text)) {
      explicit_projects.emplace_back(token.text);
    } else if (token.slash && is_project(token.text)) {
      explicit_projects.push_back(fmt::format("/{}", token.text));
    }
  }

  MtpProjectKind found = MtpProjectKind::None;

  if (!explicit_projects.empty()) {
    for (const std::string& p : explicit_projects) {
      if (scan_mtp_kind_in_file(scan_dir.join(rtk::Path(p))) == MtpProjectKind::VsTestBridge) {
        found = MtpProjectKind::VsTestBridge;
      }
    }
  } else {
    // No explicit project — scan scan_dir.
    const rtk::Result<std::vector<rtk::fs::DirEntry>> entries = rtk::fs::read_dir(scan_dir);
    if (entries.is_ok()) {
      for (const rtk::fs::DirEntry& entry : entries.value()) {
        const std::string name_str = rtk::str::to_ascii_lowercase(entry.file_name);
        bool matches = false;
        for (std::string_view ext : project_extensions) {
          if (rtk::str::ends_with(name_str, fmt::format(".{}", ext))) matches = true;
        }
        if (matches && scan_mtp_kind_in_file(entry.path) == MtpProjectKind::VsTestBridge) {
          found = MtpProjectKind::VsTestBridge;
        }
      }
    }
  }

  if (found == MtpProjectKind::VsTestBridge) {
    return TestRunnerMode::MtpVsTestBridge;
  }

  // Walk up from the scanned directory looking for Directory.Build.props.
  // Only the first (closest) Directory.Build.props is read.
  const rtk::Result<rtk::Path> canonical = rtk::fs::canonicalize(scan_dir);
  if (canonical.is_ok()) {
    const rtk::Path& start = canonical.value();
    for (const rtk::Path& dir : rtk::core::user_dirs::ancestors(start)) {
      const rtk::Path props = dir.join(rtk::Path("Directory.Build.props"));
      if (props.exists() && scan_mtp_kind_in_file(props) == MtpProjectKind::VsTestBridge) {
        return TestRunnerMode::MtpVsTestBridge;
      }
    }
  }

  return TestRunnerMode::Classic;
}

std::vector<Token> tokenize_dotnet_args(const std::vector<std::string>& args) {
  return rtk::core::arg_tokenizer::tokenize_grammar(args, DOTNET_GRAMMAR);
}

/// The tokens dotnet itself parses: everything the user put after `--` is forwarded to the
/// test runner, so a lookup for dotnet's own flags must not see it. The Msbuild dialect
/// keeps classifying past the boundary, which is what makes this slice necessary.
std::span<const Token> dotnet_own_tokens(std::span<const Token> tokens) {
  return rtk::core::arg_tokenizer::before_dashdash(tokens);
}

/// Strict lookup (prefer this): only a literal `--flag` matches. A single-dash or slash
/// spelling of a modern option doesn't get rejected, it gets silently misparsed as an
/// unrelated MSBuild switch (`MSB100x` errors) -- except the legacy passthrough switches in
/// `dotnet_has_loose_flag`.
std::optional<std::string_view> dotnet_double_dash_flag_value(std::span<const Token> tokens,
                                                              std::string_view name) {
  return rtk::core::arg_tokenizer::double_dash_flag_value(dotnet_own_tokens(tokens),
                                                          DOTNET_GRAMMAR, name);
}

bool dotnet_has_flag(std::span<const Token> tokens, std::string_view name) {
  return rtk::core::arg_tokenizer::has_double_dash_flag(dotnet_own_tokens(tokens),
                                                        DOTNET_GRAMMAR, name);
}

/// Loose lookup: `-flag`/`--flag`/`/flag` all match. Only correct for genuine legacy
/// MSBuild.exe passthrough switches (`nologo`, `bl`, `v`/`verbosity`) -- see
/// [`dotnet_double_dash_flag_value`].
bool dotnet_has_loose_flag(std::span<const Token> tokens, std::string_view name) {
  return rtk::core::arg_tokenizer::has_flag(dotnet_own_tokens(tokens), DOTNET_GRAMMAR, name);
}

/// Loose match, but only when the flag is bare (no attached value) -- a boolean switch's
/// broken attached-value spelling (e.g. `-nologo:true`) would otherwise be misread as
/// "already present".
bool dotnet_has_bare_loose_flag(std::span<const Token> tokens, std::string_view name) {
  for (const Token& token : dotnet_own_tokens(tokens)) {
    if (token.kind == rtk::core::arg_tokenizer::TokenKind::Long && !token.attached &&
        rtk::str::eq_ignore_ascii_case(token.text, name)) {
      return true;
    }
  }
  return false;
}

bool dotnet_has_bare_double_dash_flag(std::span<const Token> tokens, std::string_view name) {
  for (const Token& token : tokens) {
    if (token.kind == rtk::core::arg_tokenizer::TokenKind::Long && token.double_dash &&
        !token.attached && rtk::str::eq_ignore_ascii_case(token.text, name)) {
      return true;
    }
  }
  return false;
}

bool has_nologo_arg(std::span<const Token> tokens) {
  // -nologo is a pure boolean switch; an attached-value spelling must not count as present.
  return dotnet_has_bare_loose_flag(tokens, "nologo");
}

bool has_trx_logger_arg(std::span<const Token> tokens) {
  // --logger can legitimately repeat (e.g. `--logger "console;verbosity=normal" --logger
  // trx`), so every occurrence must be checked, not just the first. `-l` is dotnet's own
  // alias for it, single-dash only: MSBuild's `/l:` is an unrelated logger-assembly switch,
  // and `--l` is not a dotnet spelling at all (System.CommandLine does no abbreviation).
  //
  // Scoped to dotnet's own region, unlike the results-directory lookups below: `dotnet test
  // --help` says the arguments after `--` go "to the application that is being run", so a
  // `--logger` there is the test app's, not VSTest's, and RTK still owes it a trx logger.
  const std::span<const Token> own = dotnet_own_tokens(tokens);
  std::vector<std::string_view> values = rtk::core::arg_tokenizer::double_dash_flag_values(
      own, DOTNET_GRAMMAR, "logger");
  for (const Token& token : own) {
    if (token.kind != rtk::core::arg_tokenizer::TokenKind::Long || token.slash ||
        token.double_dash) {
      continue;
    }
    if (!rtk::str::eq_ignore_ascii_case(token.text, "l")) continue;
    // `own`, not `tokens`: Token::value resolves `linked` as an index into the slice it is
    // handed, so mixing the two reads a different token's text.
    if (std::optional<std::string_view> value = token.value(own)) {
      values.push_back(*value);
    }
  }
  for (std::string_view value : values) {
    const std::string lower = rtk::str::to_ascii_lowercase(value);
    if (lower == "trx" || rtk::str::starts_with(lower, "trx;")) return true;
  }
  return false;
}

/// Where a `--results-directory` counts, which is not the same region in both runner modes.
///
/// In MTP bridge mode the runner reads its own copy from past the `--`, and that is where
/// the TRX lands. In Classic/VSTest the flag is dotnet's own and must precede the `--`; one
/// past it belongs to the test app, and dotnet writes to ./TestResults regardless --
/// verified against the real SDK 9. Both lookups below share this so they cannot disagree:
/// reading the app's path as dotnet's would splice it into dotnet's own arguments.
std::span<const Token> results_directory_scope(std::span<const Token> tokens,
                                               TestRunnerMode runner_mode) {
  if (runner_mode == TestRunnerMode::MtpVsTestBridge) return tokens;
  return dotnet_own_tokens(tokens);
}

bool has_results_directory_arg(std::span<const Token> tokens, TestRunnerMode runner_mode) {
  return rtk::core::arg_tokenizer::has_double_dash_flag(
      results_directory_scope(tokens, runner_mode), DOTNET_GRAMMAR, "results-directory");
}

bool has_report_arg(std::span<const Token> tokens) { return dotnet_has_flag(tokens, "report"); }

bool has_report_trx_arg(std::span<const Token> tokens) {
  // Deliberately unscoped, unlike dotnet's own flags: --report-trx is a direct dotnet flag
  // in MTP-native mode and the runner's flag past `--` in the VSTest bridge, so either
  // region is a legitimate place for the user to have written it. Bare-only, so an attached
  // spelling like "--report-trx:true" doesn't count as present.
  return dotnet_has_bare_double_dash_flag(tokens, "report-trx");
}

/// Injects `--report-trx` after the `--` separator in `args`.
/// If no `--` separator exists, appends `-- --report-trx` at the end.
std::vector<std::string> inject_report_trx_into_args(const std::vector<std::string>& args,
                                                     std::span<const Token> tokens) {
  const std::optional<size_t> index = rtk::core::arg_tokenizer::dashdash_index(tokens);
  const std::optional<size_t> sep =
      index ? std::optional<size_t>(tokens[*index].source_index) : std::nullopt;
  if (sep) {
    std::vector<std::string> result = args;
    result.insert(result.begin() + static_cast<ptrdiff_t>(*sep + 1), "--report-trx");
    return result;
  }
  std::vector<std::string> result = args;
  result.emplace_back("--");
  result.emplace_back("--report-trx");
  return result;
}

std::optional<rtk::PathBuf> extract_report_arg(std::span<const Token> tokens) {
  const std::optional<std::string_view> value = dotnet_double_dash_flag_value(tokens, "report");
  if (!value) return std::nullopt;
  return rtk::PathBuf(*value);
}

bool has_verify_no_changes_arg(std::span<const Token> tokens) {
  return dotnet_has_flag(tokens, "verify-no-changes");
}

/// The `--write` tokens RTK owns: its own pseudo-flag, stripped before forwarding to real
/// dotnet (which has no `--write`). Detection and stripping both go through here so they
/// cannot drift -- an attached `--write=true` is not RTK's flag and must pass through, while
/// one past `--` is still RTK's, since no dotnet option of that name exists for the boundary
/// to be forwarding it to.
std::vector<const Token*> write_override_tokens(std::span<const Token> tokens) {
  // Unscoped: `--write` is RTK's own pseudo-flag, so it has no dotnet counterpart that the
  // `--` boundary could be forwarding it to -- past the boundary it would be neither
  // honored nor stripped, and real dotnet would choke on it.
  std::vector<const Token*> out;
  for (const Token& token : tokens) {
    if (token.kind == rtk::core::arg_tokenizer::TokenKind::Long && token.double_dash &&
        !token.attached && rtk::str::eq_ignore_ascii_case(token.text, "write")) {
      out.push_back(&token);
    }
  }
  return out;
}

bool has_write_mode_override(std::span<const Token> tokens) {
  return !write_override_tokens(tokens).empty();
}

std::optional<rtk::PathBuf> extract_results_directory_arg(std::span<const Token> tokens,
                                                          TestRunnerMode runner_mode) {
  const std::optional<std::string_view> value = rtk::core::arg_tokenizer::double_dash_flag_value(
      results_directory_scope(tokens, runner_mode), DOTNET_GRAMMAR, "results-directory");
  if (!value) return std::nullopt;
  return rtk::PathBuf(*value);
}

binlog::BuildSummary normalize_build_summary(binlog::BuildSummary summary, bool command_success) {
  if (command_success) {
    summary.succeeded = true;
    if (summary.project_count == 0) {
      summary.project_count = 1;
    }
  }

  return summary;
}

binlog::BuildSummary merge_build_summaries(binlog::BuildSummary binlog_summary,
                                           binlog::BuildSummary raw_summary) {
  if (binlog_summary.errors.empty()) {
    binlog_summary.errors = std::move(raw_summary.errors);
  }
  if (binlog_summary.warnings.empty()) {
    binlog_summary.warnings = std::move(raw_summary.warnings);
  }

  if (binlog_summary.project_count == 0) {
    binlog_summary.project_count = raw_summary.project_count;
  }
  if (!binlog_summary.duration_text) {
    binlog_summary.duration_text = std::move(raw_summary.duration_text);
  }

  return binlog_summary;
}

binlog::TestSummary normalize_test_summary(binlog::TestSummary summary, bool command_success) {
  if (!command_success && summary.failed == 0 && summary.failed_tests.empty()) {
    summary.failed = 1;
    if (summary.total == 0) {
      summary.total = 1;
    }
  }

  if (command_success && summary.total == 0 && summary.passed == 0) {
    summary.project_count = std::max<size_t>(summary.project_count, 1);
  }

  return summary;
}

binlog::TestSummary merge_test_summaries(binlog::TestSummary binlog_summary,
                                         binlog::TestSummary raw_summary) {
  if (binlog_summary.total == 0 && raw_summary.total > 0) {
    binlog_summary.passed = raw_summary.passed;
    binlog_summary.failed = raw_summary.failed;
    binlog_summary.skipped = raw_summary.skipped;
    binlog_summary.total = raw_summary.total;
  }

  if (!raw_summary.failed_tests.empty()) {
    binlog_summary.failed_tests = std::move(raw_summary.failed_tests);
  }

  if (binlog_summary.project_count == 0) {
    binlog_summary.project_count = raw_summary.project_count;
  }

  if (!binlog_summary.duration_text) {
    binlog_summary.duration_text = std::move(raw_summary.duration_text);
  }

  return binlog_summary;
}

binlog::RestoreSummary normalize_restore_summary(binlog::RestoreSummary summary,
                                                 bool command_success) {
  if (!command_success && summary.errors == 0) {
    summary.errors = 1;
  }

  return summary;
}

binlog::RestoreSummary merge_restore_summaries(binlog::RestoreSummary binlog_summary,
                                               binlog::RestoreSummary raw_summary) {
  if (binlog_summary.restored_projects == 0) {
    binlog_summary.restored_projects = raw_summary.restored_projects;
  }
  if (binlog_summary.errors == 0) {
    binlog_summary.errors = raw_summary.errors;
  }
  if (binlog_summary.warnings == 0) {
    binlog_summary.warnings = raw_summary.warnings;
  }
  if (!binlog_summary.duration_text) {
    binlog_summary.duration_text = std::move(raw_summary.duration_text);
  }

  return binlog_summary;
}

std::string format_issue(const binlog::BinlogIssue& issue, std::string_view kind) {
  if (issue.file.empty()) {
    return fmt::format("  {} {}", kind, rtk::text::truncate(issue.message, 180));
  }
  if (issue.code.empty()) {
    return fmt::format("  {}({},{}) {}: {}", issue.file, issue.line, issue.column, kind,
                       rtk::text::truncate(issue.message, 180));
  }
  return fmt::format("  {}({},{}) {} {}: {}", issue.file, issue.line, issue.column, kind,
                     issue.code, rtk::text::truncate(issue.message, 180));
}

/// Format the build summary for stdout.
///
/// `_binlog_path` is intentionally unused — the binlog is a temporary file
/// that has already been cleaned up by the time this runs.
std::string format_build_output(const binlog::BuildSummary& summary, const rtk::Path& _binlog_path) {
  const std::string_view status_icon = summary.succeeded ? "ok" : "fail";
  const std::string_view duration = summary.duration_text ? *summary.duration_text : "unknown";

  const size_t MAX_BUILD_ERRORS = rtk::core::truncate::CAP_ERRORS;
  const size_t MAX_BUILD_WARNINGS = rtk::core::truncate::CAP_WARNINGS;

  std::string errors;
  if (!summary.errors.empty()) {
    errors += "Errors:\n";
    for (size_t index = 0; index < summary.errors.size() && index < MAX_BUILD_ERRORS; index++) {
      errors += fmt::format("{}\n", format_issue(summary.errors[index], "error"));
    }
    if (summary.errors.size() > MAX_BUILD_ERRORS) {
      errors += fmt::format("  … +{} more errors\n", summary.errors.size() - MAX_BUILD_ERRORS);
      std::vector<std::string> all_errors;
      for (const binlog::BinlogIssue& e : summary.errors) {
        all_errors.push_back(format_issue(e, "error"));
      }
      if (std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
              rtk::str::join(all_errors, "\n"), "dotnet-build-errors", MAX_BUILD_ERRORS + 1)) {
        errors += fmt::format("  {}\n", *hint);
      }
    }
  }

  std::string warnings;
  if (!summary.warnings.empty()) {
    warnings += "Warnings:\n";
    for (size_t index = 0; index < summary.warnings.size() && index < MAX_BUILD_WARNINGS;
         index++) {
      warnings += fmt::format("{}\n", format_issue(summary.warnings[index], "warning"));
    }
    if (summary.warnings.size() > MAX_BUILD_WARNINGS) {
      warnings +=
          fmt::format("  … +{} more warnings\n", summary.warnings.size() - MAX_BUILD_WARNINGS);
      std::vector<std::string> all_warnings;
      for (const binlog::BinlogIssue& w : summary.warnings) {
        all_warnings.push_back(format_issue(w, "warning"));
      }
      if (std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
              rtk::str::join(all_warnings, "\n"), "dotnet-build-warnings", MAX_BUILD_WARNINGS + 1)) {
        warnings += fmt::format("  {}\n", *hint);
      }
    }
  }

  const std::string verdict =
      fmt::format("{} dotnet build: {} projects, {} errors, {} warnings ({})", status_icon,
                  summary.project_count, summary.errors.size(), summary.warnings.size(), duration);

  // Status line is emitted last so consumers that read the tail of the stream
  // (`| tail -N`, agent watch/monitor modes, bounded context windows) get a
  // definitive verdict. Mirrors native `dotnet build`, which ends with
  // `Build succeeded.` / `Build FAILED.`. See issue #1574.
  // Warnings before errors: errors survive `| tail -N` immediately above the verdict.
  std::vector<std::string> sections = {std::move(warnings), std::move(errors), verdict};
  std::vector<std::string> shown;
  for (std::string& section : sections) {
    if (section.empty()) continue;
    shown.push_back(std::move(section));
  }
  return rtk::str::join(shown, "\n");
}

/// True only when the filtered `Failed Tests:` section can't stand on its own: no failures
/// were parsed, fewer were parsed than `summary.failed`, or some parsed failure has no
/// detail. Prepend the raw output otherwise duplicates every failure block already in the
/// filtered section.
bool test_needs_raw_fallback(const binlog::TestSummary& summary) {
  if (summary.failed_tests.empty()) return true;
  if (summary.failed_tests.size() < summary.failed) return true;
  for (const binlog::FailedTest& test : summary.failed_tests) {
    if (test.details.empty()) return true;
  }
  return false;
}

/// On success, or when `needs_raw_fallback` is false, only the filtered summary is emitted;
/// otherwise raw stdout (or stderr if stdout is empty) is prepended.
std::string compose_failure_output(bool command_success, bool needs_raw_fallback,
                                   std::string_view stdout_, std::string_view stderr,
                                   std::string_view filtered) {
  if (command_success || !needs_raw_fallback) {
    return std::string(filtered);
  }

  const std::string_view stdout_trimmed = rtk::str::trim(stdout_);
  const std::string_view stderr_trimmed = rtk::str::trim(stderr);
  if (!stdout_trimmed.empty()) {
    return fmt::format("{}\n\n{}", stdout_trimmed, filtered);
  } else if (!stderr_trimmed.empty()) {
    return fmt::format("{}\n\n{}", stderr_trimmed, filtered);
  } else {
    return std::string(filtered);
  }
}

/// Format the test summary for stdout.
///
/// `_binlog_path` is intentionally unused — the binlog is a temporary file
/// that has already been cleaned up by the time this runs.
std::string format_test_output(const binlog::TestSummary& summary,
                               const std::vector<binlog::BinlogIssue>& errors,
                               const std::vector<binlog::BinlogIssue>& warnings,
                               const rtk::Path& _binlog_path) {
  const bool has_failures = summary.failed > 0 || !summary.failed_tests.empty();
  const std::string_view status_icon = has_failures ? "fail" : "ok";
  const std::string_view duration = summary.duration_text ? *summary.duration_text : "unknown";
  const size_t warning_count = warnings.size();
  const bool counts_unavailable = summary.passed == 0 && summary.failed == 0 &&
                                  summary.skipped == 0 && summary.total == 0 &&
                                  summary.failed_tests.empty();

  std::string header;
  if (counts_unavailable) {
    header = fmt::format(
        "{} dotnet test: completed (binlog-only mode, counts unavailable, {} warnings) ({})",
        status_icon, warning_count, duration);
  } else if (has_failures) {
    header = fmt::format(
        "{} dotnet test: {} passed, {} failed, {} skipped, {} warnings in {} projects ({})",
        status_icon, summary.passed, summary.failed, summary.skipped, warning_count,
        summary.project_count, duration);
  } else {
    header = fmt::format("{} dotnet test: {} tests passed, {} warnings in {} projects ({})",
                         status_icon, summary.passed, warning_count, summary.project_count,
                         duration);
  }

  const size_t MAX_DOTNET_FAILURES = rtk::core::truncate::CAP_WARNINGS;
  std::string failed_tests_section;
  if (has_failures && !summary.failed_tests.empty()) {
    failed_tests_section += "Failed Tests:\n";
    for (size_t index = 0;
         index < summary.failed_tests.size() && index < MAX_DOTNET_FAILURES; index++) {
      const binlog::FailedTest& failed = summary.failed_tests[index];
      failed_tests_section += fmt::format("  {}\n", failed.name);
      for (const std::string& detail : failed.details) {
        failed_tests_section += fmt::format("    {}\n", rtk::text::truncate(detail, 320));
      }
      failed_tests_section.push_back('\n');
    }
    if (summary.failed_tests.size() > MAX_DOTNET_FAILURES) {
      failed_tests_section += fmt::format("… +{} more failed tests\n",
                                          summary.failed_tests.size() - MAX_DOTNET_FAILURES);
      std::vector<std::string> all_failed;
      for (size_t index = MAX_DOTNET_FAILURES; index < summary.failed_tests.size(); index++) {
        const binlog::FailedTest& test = summary.failed_tests[index];
        std::string s = test.name;
        for (const std::string& detail : test.details) {
          s += fmt::format("\n  {}", rtk::text::truncate(detail, 320));
        }
        all_failed.push_back(std::move(s));
      }
      if (std::optional<std::string> hint = rtk::core::tee::force_tee_hint(
              rtk::str::join(all_failed, "\n\n"), "dotnet-test-failures")) {
        failed_tests_section += fmt::format("  {}\n", *hint);
      }
    }
  }

  const size_t MAX_TEST_ERRORS = rtk::core::truncate::CAP_WARNINGS;
  const size_t MAX_TEST_WARNINGS = rtk::core::truncate::CAP_WARNINGS;

  std::string errors_section;
  if (!errors.empty()) {
    errors_section += "Errors:\n";
    for (size_t index = 0; index < errors.size() && index < MAX_TEST_ERRORS; index++) {
      errors_section += fmt::format("{}\n", format_issue(errors[index], "error"));
    }
    if (errors.size() > MAX_TEST_ERRORS) {
      errors_section += fmt::format("  … +{} more errors\n", errors.size() - MAX_TEST_ERRORS);
      std::vector<std::string> all_errors;
      for (const binlog::BinlogIssue& e : errors) {
        all_errors.push_back(format_issue(e, "error"));
      }
      if (std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
              rtk::str::join(all_errors, "\n"), "dotnet-test-errors", MAX_TEST_ERRORS + 1)) {
        errors_section += fmt::format("  {}\n", *hint);
      }
    }
  }

  std::string warnings_section;
  if (!warnings.empty()) {
    warnings_section += "Warnings:\n";
    for (size_t index = 0; index < warnings.size() && index < MAX_TEST_WARNINGS; index++) {
      warnings_section += fmt::format("{}\n", format_issue(warnings[index], "warning"));
    }
    if (warnings.size() > MAX_TEST_WARNINGS) {
      warnings_section +=
          fmt::format("  … +{} more warnings\n", warnings.size() - MAX_TEST_WARNINGS);
      std::vector<std::string> all_warnings;
      for (const binlog::BinlogIssue& w : warnings) {
        all_warnings.push_back(format_issue(w, "warning"));
      }
      if (std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
              rtk::str::join(all_warnings, "\n"), "dotnet-test-warnings", MAX_TEST_WARNINGS + 1)) {
        warnings_section += fmt::format("  {}\n", *hint);
      }
    }
  }

  // Status line emitted last; see format_build_output (issue #1574).
  // Warnings before errors: errors survive `| tail -N` immediately above the verdict.
  std::vector<std::string> sections = {std::move(failed_tests_section), std::move(warnings_section),
                                       std::move(errors_section), header};
  std::vector<std::string> shown;
  for (std::string& section : sections) {
    if (section.empty()) continue;
    shown.push_back(std::move(section));
  }
  return rtk::str::join(shown, "\n");
}

/// Format the restore summary for stdout.
///
/// `_binlog_path` is intentionally unused — the binlog is a temporary file
/// that has already been cleaned up by the time this runs.
std::string format_restore_output(const binlog::RestoreSummary& summary,
                                  const std::vector<binlog::BinlogIssue>& errors,
                                  const std::vector<binlog::BinlogIssue>& warnings,
                                  const rtk::Path& _binlog_path) {
  const bool has_errors = summary.errors > 0;
  const std::string_view status_icon = has_errors ? "fail" : "ok";
  const std::string_view duration = summary.duration_text ? *summary.duration_text : "unknown";

  const size_t MAX_FORMAT_ERRORS = rtk::core::truncate::CAP_ERRORS;
  const size_t MAX_FORMAT_WARNINGS = rtk::core::truncate::CAP_WARNINGS;

  std::string errors_section;
  if (!errors.empty()) {
    errors_section += "Errors:\n";
    for (size_t index = 0; index < errors.size() && index < MAX_FORMAT_ERRORS; index++) {
      errors_section += fmt::format("{}\n", format_issue(errors[index], "error"));
    }
    if (errors.size() > MAX_FORMAT_ERRORS) {
      errors_section += fmt::format("  … +{} more errors\n", errors.size() - MAX_FORMAT_ERRORS);
      std::vector<std::string> all_errors;
      for (const binlog::BinlogIssue& e : errors) {
        all_errors.push_back(format_issue(e, "error"));
      }
      if (std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
              rtk::str::join(all_errors, "\n"), "dotnet-format-errors", MAX_FORMAT_ERRORS + 1)) {
        errors_section += fmt::format("  {}\n", *hint);
      }
    }
  }

  std::string warnings_section;
  if (!warnings.empty()) {
    warnings_section += "Warnings:\n";
    for (size_t index = 0; index < warnings.size() && index < MAX_FORMAT_WARNINGS; index++) {
      warnings_section += fmt::format("{}\n", format_issue(warnings[index], "warning"));
    }
    if (warnings.size() > MAX_FORMAT_WARNINGS) {
      warnings_section +=
          fmt::format("  … +{} more warnings\n", warnings.size() - MAX_FORMAT_WARNINGS);
      std::vector<std::string> all_warnings;
      for (const binlog::BinlogIssue& w : warnings) {
        all_warnings.push_back(format_issue(w, "warning"));
      }
      if (std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
              rtk::str::join(all_warnings, "\n"), "dotnet-format-warnings",
              MAX_FORMAT_WARNINGS + 1)) {
        warnings_section += fmt::format("  {}\n", *hint);
      }
    }
  }

  const std::string verdict = fmt::format("{} dotnet restore: {} projects, {} errors, {} warnings ({})",
                                          status_icon, summary.restored_projects, summary.errors,
                                          summary.warnings, duration);

  // Status line emitted last; see format_build_output (issue #1574).
  // Warnings before errors: errors survive `| tail -N` immediately above the verdict.
  std::vector<std::string> sections = {std::move(warnings_section), std::move(errors_section),
                                       verdict};
  std::vector<std::string> shown;
  for (std::string& section : sections) {
    if (section.empty()) continue;
    shown.push_back(std::move(section));
  }
  return rtk::str::join(shown, "\n");
}

}  // namespace detail

}  // namespace rtk::cmds::dotnet::dotnet_cmd
