//! Filters Ruff linter and formatter output.
#include "cmds/python/ruff_cmd.hpp"

#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/args_utils.hpp"
#include "core/config.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/tee.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"
#include "text/lib.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rtk::cmds::python::ruff_cmd {

namespace {

struct RuffLocation {
  size_t row = 0;
  size_t column = 0;

  static rtk::Result<RuffLocation> from_json(const rtk::json::Value& value) {
    RuffLocation out;
    out.row = RTK_TRY(rtk::json::field<size_t>(value, "row"));
    out.column = RTK_TRY(rtk::json::field<size_t>(value, "column"));
    return out;
  }
};

struct RuffFix {
  // #[allow(dead_code)]
  std::optional<std::string> applicability;

  static rtk::Result<RuffFix> from_json(const rtk::json::Value& value) {
    RuffFix out;
    out.applicability = RTK_TRY(rtk::json::field_opt<std::string>(value, "applicability"));
    return out;
  }
};

struct RuffDiagnostic {
  std::string code;
  std::string message;
  RuffLocation location;
  // #[allow(dead_code)]
  std::optional<RuffLocation> end_location;
  std::string filename;
  std::optional<RuffFix> fix;

  static rtk::Result<RuffDiagnostic> from_json(const rtk::json::Value& value) {
    RuffDiagnostic out;
    out.code = RTK_TRY(rtk::json::field<std::string>(value, "code"));
    out.message = RTK_TRY(rtk::json::field<std::string>(value, "message"));
    out.location = RTK_TRY(rtk::json::field<RuffLocation>(value, "location"));
    out.end_location = RTK_TRY(rtk::json::field_opt<RuffLocation>(value, "end_location"));
    out.filename = RTK_TRY(rtk::json::field<std::string>(value, "filename"));
    out.fix = RTK_TRY(rtk::json::field_opt<RuffFix>(value, "fix"));
    return out;
  }
};

/// Whether `token` is ruff's `--help`/`--version`, in a cluster (`-qh`) or not.
bool requests_top_level(const rtk::core::arg_tokenizer::Token& token) {
  using rtk::core::arg_tokenizer::TokenKind;
  if (token.kind == TokenKind::Long) {
    return token.text == "help" || token.text == "version";
  }
  if (token.kind == TokenKind::Short) {
    return token.text == "h" || token.text == "V";
  }
  return false;
}

/// Help and version requests must keep their full stdout.
bool ruff_output_is_complete(const detail::RuffRoute& route,
                             const std::vector<std::string>& args) {
  if (route.check() != nullptr) {
    return false;
  }
  if (const detail::RuffRoute::Subcommand* sub = route.subcommand()) {
    const std::string_view at = args[sub->at];
    return at == "help" || at == "version" || detail::is_analyze_graph_invocation(args);
  }
  return true;  // RuffRoute::TopLevel
}

}  // namespace

namespace detail {

bool is_analyze_graph_invocation(const std::vector<std::string>& args) {
  return args.size() >= 2 && args[0] == "analyze" && args[1] == "graph";
}

/// Choose the output treatment for a routed invocation: check runs get the
/// JSON summary, format runs the format summary, help and version requests
/// stay complete, and everything else is a bounded passthrough.
std::string filter_ruff_output(const std::vector<std::string>& args, std::string_view stdout_) {
  const RuffRoute route = route_ruff_args(args);
  const bool is_check = route.check() != nullptr;
  bool is_format = false;
  if (const RuffRoute::Subcommand* sub = route.subcommand()) {
    is_format = args[sub->at] == "format";
  }
  const std::string trimmed(rtk::str::trim(stdout_));

  const bool user_set_output_format = std::any_of(
      args.begin(), args.end(),
      [](const std::string& a) {
        return a == "--output-format" || rtk::str::starts_with(a, "--output-format=");
      });
  bool user_json_format = false;
  for (size_t i = 0; i < args.size(); i++) {
    const std::string& a = args[i];
    if (a == "--output-format=json" ||
        (a == "--output-format" && i + 1 < args.size() && args[i + 1] == "json")) {
      user_json_format = true;
    }
  }
  const bool use_json_filter = !user_set_output_format || user_json_format;

  if (is_check && use_json_filter && !trimmed.empty()) {
    return filter_ruff_check_json(stdout_);
  } else if (is_format) {
    return filter_ruff_format(stdout_);
  } else if (ruff_output_is_complete(route, args)) {
    // Help and version output are complete documentation: raw Ruff
    // returns every byte, and so does rtk.
    return trimmed;
  } else {
    return rtk::core::utils::truncate(trimmed, rtk::core::config::limits().passthrough_max_chars);
  }
}

RuffRoute route_ruff_args(const std::vector<std::string>& args) {
  using rtk::core::arg_tokenizer::Token;
  using rtk::core::arg_tokenizer::TokenKind;
  const std::vector<Token> tokens = rtk::core::arg_tokenizer::tokenize_grammar(args, RUFF_GLOBAL_GRAMMAR);
  for (const Token& token : rtk::core::arg_tokenizer::before_dashdash(tokens)) {
    if (token.kind == TokenKind::Positional) {
      // The separate value of a global option is not the subcommand.
      if (!token.is_free_positional()) {
        continue;
      }
      // The first free positional decides: a known subcommand routes,
      // anything else is a path and the invocation is an implicit check.
      bool known = false;
      for (std::string_view subcommand : RUFF_SUBCOMMANDS) {
        if (subcommand == token.text) {
          known = true;
          break;
        }
      }
      if (known) {
        if (token.text == "check") {
          return RuffRoute::Check{std::make_optional(token.source_index)};
        }
        return RuffRoute::Subcommand{token.source_index};
      }
      return RuffRoute::Check{std::nullopt};
    }
    // ruff answers a help or version flag as soon as it reads one, before
    // a subcommand or a check option (`ruff -qh check`, `ruff -Vn`).
    if (requests_top_level(token)) {
      return RuffRoute::TopLevel{};
    }
    // A check-only option's value looks like a free positional to the
    // tokenizer. Treat the whole invocation as the implicit-check form:
    // nothing is removed and no later word is the subcommand.
    if (!token.is_one_of(RUFF_GLOBAL_FLAGS)) {
      return RuffRoute::Check{std::nullopt};
    }
  }
  // Only global options come before this `--`. ruff answers `ruff -- check`
  // with its usage error, and rtk forwards the call unchanged rather than
  // linting a file named `check`.
  if (rtk::core::arg_tokenizer::dashdash_index(tokens).has_value()) {
    return RuffRoute::TopLevel{};
  }
  // Every other flags-only call (for example `--statistics`) is an implicit check.
  return RuffRoute::Check{std::nullopt};
}

std::vector<std::string> plan_ruff_command(const std::vector<std::string>& args) {
  const bool user_set_output_format = std::any_of(
      args.begin(), args.end(),
      [](const std::string& a) {
        return a == "--output-format" || rtk::str::starts_with(a, "--output-format=");
      });
  const RuffRoute routed = route_ruff_args(args);
  if (const RuffRoute::Check* route = routed.check()) {
    std::vector<std::string> forwarded;
    for (size_t i = 0; i < args.size(); i++) {
      if (!(std::optional<size_t>(i) == route->explicit_at)) {
        forwarded.push_back(args[i]);
      }
    }
    std::vector<std::string> plan;
    plan.push_back("check");
    if (!user_set_output_format) {
      plan.push_back("--output-format=json");
    }
    for (const std::string& arg : forwarded) {
      plan.push_back(arg);
    }
    if (std::all_of(forwarded.begin(), forwarded.end(), [](const std::string& arg) {
          return rtk::str::starts_with(arg, '-') || rtk::str::contains(arg, '=');
        })) {
      plan.push_back(".");
    }
    return plan;
  }
  return args;
}

/// Compact file path (remove common prefixes)
std::string compact_path(std::string_view path) {
  const std::string path_owned = rtk::str::replace(path, '\\', "/");

  if (std::optional<size_t> pos = rtk::str::rfind(path_owned, "/src/")) {
    return fmt::format("src/{}", rtk::str::slice(path_owned, *pos + 5));
  } else if (std::optional<size_t> pos = rtk::str::rfind(path_owned, "/lib/")) {
    return fmt::format("lib/{}", rtk::str::slice(path_owned, *pos + 5));
  } else if (std::optional<size_t> pos = rtk::str::rfind(path_owned, "/tests/")) {
    return fmt::format("tests/{}", rtk::str::slice(path_owned, *pos + 7));
  } else if (std::optional<size_t> pos = rtk::str::rfind(path_owned, '/')) {
    return std::string(rtk::str::slice(path_owned, *pos + 1));
  } else {
    return path_owned;
  }
}

}  // namespace detail

rtk::Result<int32_t> run(const std::vector<std::string>& args_in, uint8_t verbose) {
  using detail::plan_ruff_command;
  using detail::route_ruff_args;
  using detail::RuffRoute;

  const std::vector<std::string> args = rtk::core::args_utils::restore_double_dash(args_in);
  const RuffRoute route = route_ruff_args(args);
  const bool is_check = route.check() != nullptr;

  rtk::Command cmd = rtk::core::utils::resolved_command("ruff");

  // Both spellings: injecting a second --output-format makes ruff reject the call.
  const bool user_set_output_format = std::any_of(
      args.begin(), args.end(), [](const std::string& a) {
        return a == "--output-format" || rtk::str::starts_with(a, "--output-format=");
      });

  const std::vector<std::string_view> clean_outputs =
      (is_check && !user_set_output_format) ? std::vector<std::string_view>{"[]"}
                                            : std::vector<std::string_view>{};

  for (const std::string& arg : plan_ruff_command(args)) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: ruff {}", rtk::str::join(args, " "));
  }

  const std::vector<std::string> owned_args = args;
  return rtk::core::runner::run_filtered(
      std::move(cmd), "ruff", rtk::core::shell::display_args(args),
      [owned_args](std::string_view stdout_) {
        return detail::filter_ruff_output(owned_args, stdout_);
      },
      rtk::core::runner::RunOptions::stdout_only().clean_outputs(clean_outputs));
}

std::string filter_ruff_check_json(std::string_view output) {
  using detail::compact_path;

  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(output);
  if (parsed.is_err()) {
    // Fallback if JSON parsing fails
    return fmt::format("Ruff check (JSON parse failed: {})\n{}", parsed.error().to_string(),
                       rtk::core::utils::truncate(
                           output, rtk::core::config::limits().passthrough_max_chars));
  }
  rtk::Result<std::vector<RuffDiagnostic>> converted =
      rtk::json::convert<std::vector<RuffDiagnostic>>(parsed.value());
  if (converted.is_err()) {
    return fmt::format("Ruff check (JSON parse failed: {})\n{}", converted.error().to_string(),
                       rtk::core::utils::truncate(
                           output, rtk::core::config::limits().passthrough_max_chars));
  }
  const std::vector<RuffDiagnostic>& diagnostics = converted.value();

  if (diagnostics.empty()) {
    return "Ruff: No issues found";
  }

  const size_t total_issues = diagnostics.size();
  size_t fixable_count = 0;
  for (const RuffDiagnostic& d : diagnostics) {
    if (d.fix.has_value()) fixable_count++;
  }

  // Count unique files
  std::unordered_set<std::string_view> unique_files;
  for (const RuffDiagnostic& d : diagnostics) {
    unique_files.insert(d.filename);
  }
  const size_t total_files = unique_files.size();

  // Group by rule code
  std::unordered_map<std::string_view, std::pair<size_t, std::optional<std::string_view>>> by_rule;
  for (const RuffDiagnostic& diag : diagnostics) {
    const std::string_view message = rtk::str::trim(diag.message);
    auto [it, inserted] =
        by_rule.try_emplace(std::string_view(diag.code),
                            std::make_pair(size_t{0}, std::make_optional(message)));
    (void)inserted;
    it->second.first += 1;
    // F401, for example, includes the imported name. Never replace
    // different messages with the first message seen for that code.
    if (it->second.second != std::make_optional(message)) {
      it->second.second = std::nullopt;
    }
  }

  // Group by file
  std::unordered_map<std::string_view, size_t> by_file;
  for (const RuffDiagnostic& diag : diagnostics) {
    by_file[diag.filename] += 1;
  }

  std::vector<std::pair<std::string_view, size_t>> file_counts(by_file.begin(), by_file.end());
  std::sort(file_counts.begin(), file_counts.end(), [](const auto& a, const auto& b) {
    if (a.second != b.second) return a.second > b.second;
    return a.first < b.first;
  });

  // Build output
  std::string result;
  result += fmt::format("Ruff: {} issues in {} files", total_issues, total_files);

  if (fixable_count > 0) {
    result += fmt::format(" ({} fixable)", fixable_count);
  }
  result += '\n';

  // Show top rules
  std::vector<std::tuple<std::string_view, size_t, std::optional<std::string_view>>> rule_counts;
  for (const auto& [code, entry] : by_rule) {
    rule_counts.emplace_back(code, entry.first, entry.second);
  }
  std::sort(rule_counts.begin(), rule_counts.end(), [](const auto& a, const auto& b) {
    if (std::get<1>(a) != std::get<1>(b)) return std::get<1>(a) > std::get<1>(b);
    return std::get<0>(a) < std::get<0>(b);
  });

  constexpr size_t MAX_RUFF_RULES = rtk::core::truncate::CAP_WARNINGS;
  constexpr size_t MAX_RUFF_FILES = rtk::core::truncate::CAP_WARNINGS;
  std::unordered_set<std::string> described_rules;
  if (!rule_counts.empty()) {
    result += "Top rules:\n";
    for (size_t at = 0; at < rule_counts.size() && at < MAX_RUFF_RULES; at++) {
      const auto& [rule, count, message] = rule_counts[at];
      result += fmt::format("  {} ({}x)", rule, count);
      if (message.has_value() && !message->empty()) {
        result += fmt::format(": {}", rtk::core::utils::truncate(*message, 100));
        described_rules.insert(std::string(rule));
      }
      result += '\n';
    }
    result += '\n';
  }

  // Show top files
  result += "Top files:\n";
  for (size_t at = 0; at < file_counts.size() && at < MAX_RUFF_FILES; at++) {
    const auto& [file, count] = file_counts[at];
    const std::string short_path = compact_path(file);
    result += fmt::format("  {} ({} issues)\n", short_path, count);

    // Show top 3 rules in this file
    std::unordered_map<std::string, size_t> file_rules;
    for (const RuffDiagnostic& diag : diagnostics) {
      if (diag.filename == file) {
        file_rules[diag.code] += 1;
      }
    }

    std::vector<std::pair<const std::string*, const size_t*>> file_rule_counts;
    for (const auto& [rule, rule_count] : file_rules) {
      file_rule_counts.emplace_back(&rule, &rule_count);
    }
    std::sort(file_rule_counts.begin(), file_rule_counts.end(), [](const auto& a, const auto& b) {
      if (*a.second != *b.second) return *a.second > *b.second;
      return *a.first < *b.first;
    });

    for (size_t n = 0; n < file_rule_counts.size() && n < 3; n++) {
      result += fmt::format("    {} ({})\n", *file_rule_counts[n].first,
                            *file_rule_counts[n].second);
    }
  }

  if (file_counts.size() > MAX_RUFF_FILES) {
    result += fmt::format("\n... +{} more files\n", file_counts.size() - MAX_RUFF_FILES);
  }

  constexpr size_t MAX_VIOLATIONS = 50;
  std::vector<std::string> violation_lines;
  violation_lines.reserve(diagnostics.size());
  for (const RuffDiagnostic& diag : diagnostics) {
    violation_lines.push_back(fmt::format("  {}:{}:{} {} {}\n", compact_path(diag.filename),
                                          diag.location.row, diag.location.column, diag.code,
                                          rtk::core::utils::truncate(
                                              rtk::str::trim(diag.message), 100)));
  }

  result += "\nViolations:\n";
  for (size_t at = 0; at < diagnostics.size() && at < MAX_VIOLATIONS; at++) {
    const RuffDiagnostic& diag = diagnostics[at];
    if (described_rules.contains(diag.code)) {
      result += fmt::format("  {}:{}:{} {}\n", compact_path(diag.filename), diag.location.row,
                            diag.location.column, diag.code);
    } else {
      result += violation_lines[at];
    }
  }
  if (violation_lines.size() > MAX_VIOLATIONS) {
    result += fmt::format("  … +{} more\n", violation_lines.size() - MAX_VIOLATIONS);
    std::string full;
    for (const std::string& line : violation_lines) full += line;
    if (std::optional<std::string> hint =
            rtk::core::tee::force_tee_tail_hint(full, "ruff-check", MAX_VIOLATIONS + 1)) {
      result += fmt::format("  {}\n", *hint);
    }
  }

  if (fixable_count > 0) {
    result += fmt::format(
        "\n[hint] Run `ruff check --fix` to auto-fix {} issues\n", fixable_count);
  }

  return std::string(rtk::str::trim(result));
}

std::string filter_ruff_format(std::string_view output) {
  using detail::compact_path;

  std::vector<std::string> files_to_format;
  size_t files_checked = 0;

  for (std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);
    const std::string lower = rtk::str::to_lowercase(trimmed);

    // Count "would reformat" lines (check mode) - case insensitive
    if (rtk::str::contains(lower, "would reformat:")) {
      // Extract filename from "Would reformat: path/to/file.py"
      const std::vector<std::string_view> pieces = rtk::str::split(trimmed, ':');
      if (pieces.size() > 1) {
        files_to_format.push_back(std::string(rtk::str::trim(pieces[1])));
      }
    }

    // Count total checked files - look for patterns like "3 files left unchanged"
    if (rtk::str::contains(lower, "left unchanged")) {
      // Find "X file(s) left unchanged" pattern specifically
      // Split by comma to handle "2 files would be reformatted, 3 files left unchanged"
      const std::vector<std::string_view> parts = rtk::str::split(trimmed, ',');
      for (std::string_view part : parts) {
        const std::string part_lower = rtk::str::to_lowercase(part);
        if (rtk::str::contains(part_lower, "left unchanged")) {
          const std::vector<std::string_view> words = rtk::str::split_whitespace(part);
          // Look for number before "file" or "files"
          for (size_t i = 0; i < words.size(); i++) {
            if ((words[i] == "file" || words[i] == "files") && i > 0) {
              if (std::optional<size_t> count = rtk::str::parse<size_t>(words[i - 1])) {
                files_checked = *count;
                break;
              }
            }
          }
          break;
        }
      }
    }
  }

  const std::string output_lower = rtk::str::to_lowercase(output);

  // Check if all files are formatted
  if (files_to_format.empty() && rtk::str::contains(output_lower, "left unchanged")) {
    return "Ruff format: All files formatted correctly";
  }

  std::string result;

  if (rtk::str::contains(output_lower, "would reformat")) {
    // Check mode: show files that need formatting
    if (files_to_format.empty()) {
      result += "Ruff format: All files formatted correctly\n";
    } else {
      result += fmt::format("Ruff format: {} files need formatting\n", files_to_format.size());

      constexpr size_t MAX_RUFF_FORMAT_FILES = rtk::core::truncate::CAP_WARNINGS;
      for (size_t i = 0; i < files_to_format.size() && i < MAX_RUFF_FORMAT_FILES; i++) {
        result += fmt::format("{}. {}\n", i + 1, compact_path(files_to_format[i]));
      }

      if (files_to_format.size() > MAX_RUFF_FORMAT_FILES) {
        result += fmt::format("\n... +{} more files\n",
                              files_to_format.size() - MAX_RUFF_FORMAT_FILES);
      }

      if (files_checked > 0) {
        result += fmt::format("\n{} files already formatted\n", files_checked);
      }

      result += "\n[hint] Run `ruff format` to format these files\n";
    }
  } else {
    // Write mode or other output - show summary
    result += rtk::str::trim(output);
  }

  return std::string(rtk::str::trim(result));
}

}  // namespace rtk::cmds::python::ruff_cmd
