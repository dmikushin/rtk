// Port of src/cmds/js/lint_cmd.rs.
//
// Ordering notes (the Rust code sorts HashMap iteration order and prints it):
//  * `rule_counts.sort_by(|a, b| b.1.cmp(a.1))`, `file_rule_counts`,
//    `symbol_counts`, `file_symbols` and `file_counts` are all `sort_by` over a
//    `HashMap`'s `iter()`, which is *stable* but whose input order is
//    randomised — so ties have no fixed order on either side. They are
//    `std::stable_sort`ed here with the same key, as cmds/rust/cargo_cmd.cpp
//    does for the same shape.
//  * `by_file` in `filter_eslint_json` is a `Vec` built from the JSON array
//    (not a map), so `sort_by_key(Reverse(..))` ties keep the array's order;
//    `std::stable_sort` keeps exactly that.
#include "cmds/js/lint_cmd.hpp"

#include "cmds/python/mypy_cmd.hpp"
#include "cmds/python/ruff_cmd.hpp"
#include "cmds/python/sqlfluff_cmd.hpp"
#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"
#include "core/config.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rtk::cmds::js::lint_cmd {

// ---- serde ----------------------------------------------------------------------

rtk::Result<EslintMessage> EslintMessage::from_json(const json::Value& v) {
  EslintMessage out;
  out.rule_id = RTK_TRY(json::field_opt<std::string>(v, "ruleId"));
  out.severity = RTK_TRY(json::field<uint8_t>(v, "severity"));
  out.message = RTK_TRY(json::field<std::string>(v, "message"));
  out.line = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "line")));
  out.column = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "column")));
  return out;
}

json::Value EslintMessage::to_json() const {
  json::Value v = json::Value::object();
  v["ruleId"] = rule_id ? json::Value(*rule_id) : json::Value(nullptr);
  v["severity"] = severity;
  v["message"] = message;
  v["line"] = line;
  v["column"] = column;
  return v;
}

rtk::Result<EslintResult> EslintResult::from_json(const json::Value& v) {
  EslintResult out;
  out.file_path = RTK_TRY(json::field<std::string>(v, "filePath"));
  out.messages = RTK_TRY(json::field<std::vector<EslintMessage>>(v, "messages"));
  out.error_count = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "errorCount")));
  out.warning_count = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "warningCount")));
  return out;
}

json::Value EslintResult::to_json() const {
  json::Value v = json::Value::object();
  v["filePath"] = file_path;
  json::Value messages_arr = json::Value::array();
  for (const EslintMessage& message : messages) messages_arr.push_back(message.to_json());
  v["messages"] = std::move(messages_arr);
  v["errorCount"] = error_count;
  v["warningCount"] = warning_count;
  return v;
}

rtk::Result<PylintDiagnostic> PylintDiagnostic::from_json(const json::Value& v) {
  PylintDiagnostic out;
  out.msg_type = RTK_TRY(json::field<std::string>(v, "type"));
  out.module = RTK_TRY(json::field<std::string>(v, "module"));
  out.obj = RTK_TRY(json::field<std::string>(v, "obj"));
  out.line = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "line")));
  out.column = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "column")));
  out.path = RTK_TRY(json::field<std::string>(v, "path"));
  out.symbol = RTK_TRY(json::field<std::string>(v, "symbol"));
  out.message = RTK_TRY(json::field<std::string>(v, "message"));
  out.message_id = RTK_TRY(json::field<std::string>(v, "message-id"));
  return out;
}

// ---- helpers --------------------------------------------------------------------

namespace detail {

/// Check if a linter is Python-based (uses pip/pipx, not npm/pnpm)
bool is_python_linter(std::string_view linter) {
  return linter == "ruff" || linter == "pylint" || linter == "mypy" || linter == "flake8" ||
         linter == "sqlfluff";
}

/// Strip package manager prefixes (npx, bunx, pnpm, pnpm exec, yarn) from args.
/// Returns the number of args to skip.
size_t strip_pm_prefix(const std::vector<std::string>& args) {
  static const std::vector<std::string_view> pm_names{"npx", "bunx", "pnpm", "yarn"};
  size_t skip = 0;
  for (const std::string& arg : args) {
    const bool is_pm = std::find(pm_names.begin(), pm_names.end(), std::string_view(arg)) !=
                       pm_names.end();
    if (is_pm || arg == "exec") {
      skip += 1;
    } else {
      break;
    }
  }
  return skip;
}

/// The package runner named at the front of the args, if any. `bunx eslint`
/// and `pnpm exec eslint` both name one; a bare `exec` does not.
std::optional<std::string_view> named_runner(const std::vector<std::string>& args, size_t skip) {
  for (size_t i = 0; i < skip; i++) {
    if (args[i] != "exec") return std::string_view(args[i]);
  }
  return std::nullopt;
}

/// Detect the linter name from args (after stripping PM prefixes).
/// Returns the linter name and whether it was explicitly specified.
std::pair<std::string_view, bool> detect_linter(const std::vector<std::string>& args) {
  const bool is_path_or_flag = args.empty() || rtk::str::starts_with(args[0], U'-') ||
                               rtk::str::contains(args[0], U'/') ||
                               rtk::str::contains(args[0], U'.');

  if (is_path_or_flag) {
    return {"eslint", false};
  } else {
    return {std::string_view(args[0]), true};
  }
}

/// `[km, count]` sorted by count, descending — the shape every `sort_by(|a, b|
/// b.1.cmp(a.1))` in this file has.
void sort_counts_desc(std::vector<std::pair<std::string, size_t>>& counts) {
  std::stable_sort(counts.begin(), counts.end(),
                   [](const auto& a, const auto& b) { return b.second < a.second; });
}

}  // namespace detail

// ---- entry point ----------------------------------------------------------------

rtk::Result<int32_t> run(std::optional<std::string_view> runner,
                         const std::vector<std::string>& args, uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  const size_t skip = detail::strip_pm_prefix(args);
  // `&args[skip..]` — a view of the tail, not a copy.
  const std::vector<std::string> effective_storage(
      args.begin() + static_cast<std::ptrdiff_t>(skip), args.end());
  const std::vector<std::string>& effective_args = effective_storage;
  // A runner stripped from the args was still named by the user, so it wins
  // over lockfile detection just as an explicitly threaded one does.
  const std::optional<std::string_view> runner_effective =
      runner ? runner : detail::named_runner(args, skip);

  const std::pair<std::string_view, bool> detected = detail::detect_linter(effective_args);
  const std::string_view linter = detected.first;
  const bool explicit_ = detected.second;

  // sqlfluff owns its own argv and its own rendering: routing, format-flag
  // detection and failure handling live in `sqlfluff_cmd::plan` so this entry
  // point and `rtk sqlfluff ...` cannot drift apart.
  // `&effective_args[1..]`: linter == "sqlfluff" implies a non-empty argv (the
  // name came from `effective_args[0]`), which is what makes that slice legal.
  const std::vector<std::string> sqlfluff_args(effective_args.begin() + 1,
                                               effective_args.end());
  const std::optional<python::sqlfluff_cmd::Invocation> sqlfluff =
      linter == "sqlfluff"
          ? std::optional<python::sqlfluff_cmd::Invocation>(
                python::sqlfluff_cmd::plan_for_lint(sqlfluff_args))
          : std::nullopt;

  // Python linter use resolved_command() directly (they're on PATH via pip/pipx)
  // JS linters use package_manager_exec (npx/pnpm exec)
  rtk::Command cmd = detail::is_python_linter(linter)
                         ? rtk::core::utils::resolved_command(linter)
                         : rtk::core::utils::tool_exec(runner_effective, linter,
                                                       rtk::core::utils::MissingTool::Fail);

  // Add format flags based on linter
  if (linter == "eslint") {
    cmd.arg("-f").arg("json");
  } else if (linter == "ruff" &&
             std::find(effective_args.begin(), effective_args.end(),
                       std::string("--output-format")) == effective_args.end()) {
    // Force JSON output for ruff check
    cmd.arg("check").arg("--output-format=json");
  } else if (linter == "pylint" &&
             std::find(effective_args.begin(), effective_args.end(),
                       std::string("--output-format")) == effective_args.end()) {
    // Force JSON2 output for pylint
    cmd.arg("--output-format=json2");
  } else if (linter == "sqlfluff") {
    // sqlfluff's full argv comes from the plan below, flags included.
  } else if (linter == "mypy") {
    // mypy uses default text output (no special flags)
  } else {
    // Other linters: no special formatting
  }

  // Add user arguments (skip first if it was the linter name, and skip "check" for ruff if we added it)
  size_t start_idx;
  if (!explicit_) {
    start_idx = 0;
  } else if (linter == "ruff" && !effective_args.empty() && effective_args[0] == "ruff") {
    // Skip "ruff" and "check" if we already added "check"
    if (effective_args.size() > 1 && effective_args[1] == "check") {
      start_idx = 2;
    } else {
      start_idx = 1;
    }
  } else {
    start_idx = 1;
  }

  if (sqlfluff) {
    // sqlfluff's argv is planned whole, subcommand and format flags included.
    cmd.args(sqlfluff->args);
  } else {
    for (size_t i = start_idx; i < effective_args.size(); i++) {
      const std::string& arg = effective_args[i];
      // Skip --output-format if we already added it
      if (linter == "ruff" && rtk::str::starts_with(arg, "--output-format")) {
        continue;
      }
      if (linter == "pylint" && rtk::str::starts_with(arg, "--output-format")) {
        continue;
      }
      cmd.arg(arg);
    }
  }

  // Default to current directory if no path specified (for ruff/pylint/mypy/eslint)
  if (linter == "ruff" || linter == "pylint" || linter == "mypy" || linter == "eslint") {
    bool has_path = false;
    for (size_t i = start_idx; i < effective_args.size(); i++) {
      const std::string& a = effective_args[i];
      if (!rtk::str::starts_with(a, U'-') && !rtk::str::contains(a, U'=')) {
        has_path = true;
        break;
      }
    }
    if (!has_path) {
      cmd.arg(".");
    }
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: {} with structured output", linter);
  }

  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context(fmt::format(
          "Failed to run {}. Is it installed? Try: pip install {} (or npm/pnpm for JS linters)",
          linter, linter)));

  // Check if process was killed by signal (SIGABRT, SIGKILL, etc.)
  if (!result.success() && result.exit_code > 128) {
    rtk::io::eprintln("[warn] Linter process terminated abnormally (possibly out of memory)");
    if (!result.stderr.empty()) {
      const std::vector<std::string_view> stderr_lines = rtk::str::lines(result.stderr);
      const size_t take = std::min<size_t>(stderr_lines.size(), 5);
      std::vector<std::string_view> head(stderr_lines.begin(),
                                         stderr_lines.begin() + static_cast<std::ptrdiff_t>(take));
      rtk::io::eprintln("stderr: {}", rtk::str::join(head, "\n"));
    }
    return result.exit_code;
  }

  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

  // Dispatch to appropriate filter based on linter
  std::string filtered;
  if (sqlfluff) {
    filtered = sqlfluff->render(result.stdout, result.exit_code);
  } else if (linter == "eslint") {
    filtered = detail::filter_eslint_json(result.stdout);
  } else if (linter == "ruff") {
    // Reuse ruff_cmd's JSON parser
    if (!rtk::str::trim(result.stdout).empty()) {
      filtered = python::ruff_cmd::filter_ruff_check_json(result.stdout);
    } else {
      filtered = "Ruff: No issues found";
    }
  } else if (linter == "pylint") {
    filtered = detail::filter_pylint_json(result.stdout);
  } else if (linter == "mypy") {
    filtered = python::mypy_cmd::filter_mypy_output(raw);
  } else {
    filtered = detail::filter_generic_lint(raw);
  }

  const std::optional<std::string> hint =
      rtk::core::tee::tee_and_hint(raw, "lint", result.exit_code);
  const std::string shown = rtk::core::runner::emit_guarded(
      filtered, hint ? std::optional<std::string_view>(*hint) : std::nullopt, raw);

  std::vector<std::string_view> tracked_args;
  tracked_args.reserve(effective_args.size() - start_idx);
  for (size_t i = start_idx; i < effective_args.size(); i++) {
    tracked_args.push_back(effective_args[i]);
  }
  const std::string tracked =
      rtk::core::shell::with_args(rtk::core::shell::quote_program(linter),
                                  rtk::core::shell::display_args(tracked_args));
  timer.track(tracked, fmt::format("rtk lint {}", tracked), raw, shown);

  if (!result.success()) {
    return result.exit_code;
  }

  return 0;
}

namespace detail {

/// Filter ESLint JSON output - group by rule and file
std::string filter_eslint_json(std::string_view output) {
  rtk::Result<std::vector<EslintResult>> parsed =
      rtk::json::from_str(output).and_then([](const json::Value& value) {
        return json::convert<std::vector<EslintResult>>(value);
      });

  if (parsed.is_err()) {
    // Fallback if JSON parsing fails
    return fmt::format("ESLint output (JSON parse failed: {})\n{}", parsed.error().to_string(),
                       rtk::core::utils::truncate(
                           output, rtk::core::config::limits().passthrough_max_chars));
  }
  const std::vector<EslintResult>& results = parsed.value();

  // Count total issues
  size_t total_errors = 0;
  size_t total_warnings = 0;
  size_t total_files = 0;
  for (const EslintResult& r : results) {
    total_errors += r.error_count;
    total_warnings += r.warning_count;
    if (!r.messages.empty()) total_files += 1;
  }

  if (total_errors == 0 && total_warnings == 0) {
    return "ESLint: No issues found";
  }

  // Group messages by rule
  std::unordered_map<std::string, size_t> by_rule;
  for (const EslintResult& result : results) {
    for (const EslintMessage& msg : result.messages) {
      if (msg.rule_id) {
        by_rule[*msg.rule_id] += 1;
      }
    }
  }

  // Group by file
  std::vector<std::pair<const EslintResult*, size_t>> by_file;
  for (const EslintResult& r : results) {
    if (!r.messages.empty()) {
      by_file.emplace_back(&r, r.messages.size());
    }
  }
  // `sort_by_key(|b| Reverse(b.1))` — stable, over a Vec, so ties keep the array order.
  std::stable_sort(by_file.begin(), by_file.end(),
                   [](const auto& a, const auto& b) { return b.second < a.second; });

  // Build output
  std::string result;
  result += fmt::format("ESLint: {} errors, {} warnings in {} files\n", total_errors, total_warnings,
                        total_files);

  // Show top rules
  std::vector<std::pair<std::string, size_t>> rule_counts(by_rule.begin(), by_rule.end());
  sort_counts_desc(rule_counts);

  if (!rule_counts.empty()) {
    result += "Top rules:\n";
    const size_t take = std::min<size_t>(rule_counts.size(), 10);
    for (size_t i = 0; i < take; i++) {
      result += fmt::format("  {} ({}x)\n", rule_counts[i].first, rule_counts[i].second);
    }
    result += '\n';
  }

  // Show top files with most issues, plus the top rules in each
  constexpr size_t MAX_FILES = rtk::core::truncate::CAP_WARNINGS;
  result += "Top files:\n";
  const size_t files_take = std::min<size_t>(by_file.size(), MAX_FILES);
  for (size_t i = 0; i < files_take; i++) {
    const EslintResult* file_result = by_file[i].first;
    const size_t count = by_file[i].second;
    const std::string short_path = compact_path(file_result->file_path);
    result += fmt::format("  {} ({} issues)\n", short_path, count);

    std::unordered_map<std::string, size_t> file_rules;
    for (const EslintMessage& msg : file_result->messages) {
      if (msg.rule_id) {
        file_rules[*msg.rule_id] += 1;
      }
    }
    std::vector<std::pair<std::string, size_t>> file_rule_counts(file_rules.begin(),
                                                                file_rules.end());
    sort_counts_desc(file_rule_counts);
    const size_t rule_take = std::min<size_t>(file_rule_counts.size(), 3);
    for (size_t k = 0; k < rule_take; k++) {
      result += fmt::format("    {} ({})\n", file_rule_counts[k].first, file_rule_counts[k].second);
    }
  }

  if (by_file.size() > MAX_FILES) {
    result += fmt::format("\n… +{} more files\n", by_file.size() - MAX_FILES);
    std::vector<std::string> all_file_lines;
    all_file_lines.reserve(by_file.size());
    for (const auto& [r, count] : by_file) {
      all_file_lines.push_back(fmt::format("{} ({} issues)", compact_path(r->file_path), count));
    }
    const std::string all_files = rtk::str::join(all_file_lines, "\n");
    if (std::optional<std::string> hint =
            rtk::core::tee::force_tee_tail_hint(all_files, "eslint-files", MAX_FILES + 1)) {
      result += fmt::format("  {}\n", *hint);
    }
  }

  return std::string(rtk::str::trim(result));
}

/// Filter pylint JSON2 output - group by symbol and file
std::string filter_pylint_json(std::string_view output) {
  rtk::Result<std::vector<PylintDiagnostic>> parsed =
      rtk::json::from_str(output).and_then([](const json::Value& value) {
        return json::convert<std::vector<PylintDiagnostic>>(value);
      });

  if (parsed.is_err()) {
    // Fallback if JSON parsing fails
    return fmt::format("Pylint output (JSON parse failed: {})\n{}", parsed.error().to_string(),
                       rtk::core::utils::truncate(
                           output, rtk::core::config::limits().passthrough_max_chars));
  }
  const std::vector<PylintDiagnostic>& diagnostics = parsed.value();

  if (diagnostics.empty()) {
    return "Pylint: No issues found";
  }

  // Count by type
  size_t errors = 0;
  size_t warnings = 0;
  size_t conventions = 0;
  size_t refactors = 0;

  for (const PylintDiagnostic& diag : diagnostics) {
    if (diag.msg_type == "error") {
      errors += 1;
    } else if (diag.msg_type == "warning") {
      warnings += 1;
    } else if (diag.msg_type == "convention") {
      conventions += 1;
    } else if (diag.msg_type == "refactor") {
      refactors += 1;
    }
  }

  // Count unique files
  std::unordered_set<std::string_view> unique_files;
  for (const PylintDiagnostic& d : diagnostics) unique_files.insert(d.path);
  const size_t total_files = unique_files.size();

  // Group by symbol (rule code)
  std::unordered_map<std::string, size_t> by_symbol;
  for (const PylintDiagnostic& diag : diagnostics) {
    const std::string key = fmt::format("{} ({})", diag.symbol, diag.message_id);
    by_symbol[key] += 1;
  }

  // Group by file
  std::unordered_map<std::string_view, size_t> by_file;
  for (const PylintDiagnostic& diag : diagnostics) {
    by_file[std::string_view(diag.path)] += 1;
  }

  std::vector<std::pair<std::string_view, size_t>> file_counts(by_file.begin(), by_file.end());
  std::stable_sort(file_counts.begin(), file_counts.end(),
                   [](const auto& a, const auto& b) { return b.second < a.second; });

  // Build output
  std::string result;
  result += fmt::format("Pylint: {} issues in {} files\n", diagnostics.size(), total_files);

  if (errors > 0 || warnings > 0) {
    result += fmt::format("  {} errors, {} warnings", errors, warnings);
    if (conventions > 0 || refactors > 0) {
      result += fmt::format(", {} conventions, {} refactors", conventions, refactors);
    }
    result += '\n';
  }

  // Show top symbols (rules)
  std::vector<std::pair<std::string, size_t>> symbol_counts(by_symbol.begin(), by_symbol.end());
  sort_counts_desc(symbol_counts);

  if (!symbol_counts.empty()) {
    result += "Top rules:\n";
    const size_t take = std::min<size_t>(symbol_counts.size(), 10);
    for (size_t i = 0; i < take; i++) {
      result += fmt::format("  {} ({}x)\n", symbol_counts[i].first, symbol_counts[i].second);
    }
    result += '\n';
  }

  // Show top files
  constexpr size_t MAX_FILES = rtk::core::truncate::CAP_WARNINGS;
  result += "Top files:\n";
  const size_t files_take = std::min<size_t>(file_counts.size(), MAX_FILES);
  for (size_t i = 0; i < files_take; i++) {
    const std::string_view file = file_counts[i].first;
    const size_t count = file_counts[i].second;
    const std::string short_path = compact_path(file);
    result += fmt::format("  {} ({} issues)\n", short_path, count);

    // Show top 3 rules in this file
    std::unordered_map<std::string, size_t> file_symbols;
    for (const PylintDiagnostic& diag : diagnostics) {
      if (std::string_view(diag.path) == file) {
        const std::string key = fmt::format("{} ({})", diag.symbol, diag.message_id);
        file_symbols[key] += 1;
      }
    }

    std::vector<std::pair<std::string, size_t>> file_symbol_counts(file_symbols.begin(),
                                                                  file_symbols.end());
    sort_counts_desc(file_symbol_counts);

    const size_t rule_take = std::min<size_t>(file_symbol_counts.size(), 3);
    for (size_t k = 0; k < rule_take; k++) {
      result += fmt::format("    {} ({})\n", file_symbol_counts[k].first,
                            file_symbol_counts[k].second);
    }
  }

  if (file_counts.size() > MAX_FILES) {
    result += fmt::format("\n… +{} more files\n", file_counts.size() - MAX_FILES);
    std::vector<std::string> all_file_lines;
    all_file_lines.reserve(file_counts.size());
    for (const auto& [file, count] : file_counts) {
      all_file_lines.push_back(fmt::format("{} ({} issues)", compact_path(file), count));
    }
    const std::string all_files = rtk::str::join(all_file_lines, "\n");
    if (std::optional<std::string> hint =
            rtk::core::tee::force_tee_tail_hint(all_files, "pylint-files", MAX_FILES + 1)) {
      result += fmt::format("  {}\n", *hint);
    }
  }

  return std::string(rtk::str::trim(result));
}

/// Filter generic linter output (fallback for non-ESLint linters)
std::string filter_generic_lint(std::string_view output) {
  size_t warnings = 0;
  size_t errors = 0;
  std::vector<std::string> issues;

  for (std::string_view line : rtk::str::lines(output)) {
    const std::string line_lower = rtk::str::to_lowercase(line);
    if (rtk::str::contains(line_lower, "warning")) {
      warnings += 1;
      issues.emplace_back(line);
    }
    if (rtk::str::contains(line_lower, "error") && !rtk::str::contains(line_lower, "0 error")) {
      errors += 1;
      issues.emplace_back(line);
    }
  }

  if (errors == 0 && warnings == 0) {
    return "Lint: No issues found";
  }

  std::string result;
  result += fmt::format("Lint: {} errors, {} warnings\n", errors, warnings);

  constexpr size_t MAX_ISSUES = rtk::core::truncate::CAP_ERRORS;
  const size_t take = std::min<size_t>(issues.size(), MAX_ISSUES);
  for (size_t i = 0; i < take; i++) {
    result += fmt::format("{}\n", rtk::core::utils::truncate(issues[i], 100));
  }

  if (issues.size() > MAX_ISSUES) {
    result += fmt::format("\n… +{} more issues\n", issues.size() - MAX_ISSUES);
    const std::string all_issues = rtk::str::join(issues, "\n");
    if (std::optional<std::string> hint =
            rtk::core::tee::force_tee_tail_hint(all_issues, "lint-issues", MAX_ISSUES + 1)) {
      result += fmt::format("  {}\n", *hint);
    }
  }

  return std::string(rtk::str::trim(result));
}

/// Compact file path (remove common prefixes)
std::string compact_path(std::string_view path) {
  // Remove common prefixes like /Users/..., /home/..., C:\  (the trailing
  // backslash is Rust's; a C++ `//` comment may not end in one — it splices)
  const std::string path_owned = rtk::str::replace(path, U'\\', "/");

  if (std::optional<size_t> pos = rtk::str::rfind(path_owned, "/src/")) {
    return fmt::format("src/{}", std::string_view(path_owned).substr(*pos + 5));
  } else if (std::optional<size_t> lib_pos = rtk::str::rfind(path_owned, "/lib/")) {
    return fmt::format("lib/{}", std::string_view(path_owned).substr(*lib_pos + 5));
  } else if (std::optional<size_t> slash = rtk::str::rfind(path_owned, U'/')) {
    return std::string(std::string_view(path_owned).substr(*slash + 1));
  } else {
    return path_owned;
  }
}

}  // namespace detail

}  // namespace rtk::cmds::js::lint_cmd
