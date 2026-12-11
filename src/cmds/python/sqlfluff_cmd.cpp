//! Filters SQLFluff SQL linter output.
//!
//! `plan` is the single statement of how rtk invokes sqlfluff and how it
//! reads the result back; both `rtk sqlfluff ...` and `rtk lint sqlfluff ...`
//! go through it so the two entry points cannot drift apart.
#include "cmds/python/sqlfluff_cmd.hpp"

#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/config.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"
#include "text/lib.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rtk::cmds::python::sqlfluff_cmd {

namespace {

struct SqlfluffViolation {
  std::string code;
  // #[serde(default)]
  std::string description;
  /// Absent in sqlfluff 2.x, which reports no fix information at all - so
  /// `None` means "unknown", not "nothing is fixable".
  // #[serde(default)]
  std::optional<std::vector<rtk::json::Value>> fixes;
  // #[serde(default)]
  std::optional<uint64_t> start_line_no;
  // #[serde(default)]
  std::optional<uint64_t> line_no;
  // #[serde(default)]
  std::optional<uint64_t> start_line_pos;
  // #[serde(default)]
  std::optional<uint64_t> line_pos;

  static rtk::Result<SqlfluffViolation> from_json(const rtk::json::Value& value) {
    SqlfluffViolation out;
    out.code = RTK_TRY(rtk::json::field<std::string>(value, "code"));
    out.description = RTK_TRY(rtk::json::field_or_default<std::string>(value, "description"));
    out.fixes =
        RTK_TRY(rtk::json::field_opt<std::vector<rtk::json::Value>>(value, "fixes"));
    out.start_line_no = RTK_TRY(rtk::json::field_opt<uint64_t>(value, "start_line_no"));
    out.line_no = RTK_TRY(rtk::json::field_opt<uint64_t>(value, "line_no"));
    out.start_line_pos = RTK_TRY(rtk::json::field_opt<uint64_t>(value, "start_line_pos"));
    out.line_pos = RTK_TRY(rtk::json::field_opt<uint64_t>(value, "line_pos"));
    return out;
  }

  /// v3+ `start_line_no` wins; falls back to legacy `line_no`.
  std::optional<uint64_t> line() const { return start_line_no.has_value() ? start_line_no : line_no; }

  /// v3+ `start_line_pos` wins; falls back to legacy `line_pos`.
  std::optional<uint64_t> col() const {
    return start_line_pos.has_value() ? start_line_pos : line_pos;
  }
};

struct SqlfluffFile {
  std::string filepath;
  std::vector<SqlfluffViolation> violations;

  static rtk::Result<SqlfluffFile> from_json(const rtk::json::Value& value) {
    SqlfluffFile out;
    out.filepath = RTK_TRY(rtk::json::field<std::string>(value, "filepath"));
    out.violations =
        RTK_TRY(rtk::json::field<std::vector<SqlfluffViolation>>(value, "violations"));
    return out;
  }
};

struct RuleSummary {
  size_t count = 0;
  std::string_view path;
  std::optional<uint64_t> line;
  std::optional<std::string_view> description;
};

inline constexpr std::string_view SQLFLUFF_SUBCOMMANDS[] = {
    "dialects", "fix", "format", "lint", "parse", "render", "rules", "version",
};

std::optional<std::string_view> first_sqlfluff_subcommand(
    const std::vector<std::string>& args) {
  using rtk::core::arg_tokenizer::TokenKind;
  const std::vector<rtk::core::arg_tokenizer::Token> tokens =
      rtk::core::arg_tokenizer::tokenize(args);
  const std::span<const rtk::core::arg_tokenizer::Token> before =
      rtk::core::arg_tokenizer::before_dashdash(tokens);
  if (before.empty() || before.front().kind != TokenKind::Positional) {
    return std::nullopt;
  }
  for (std::string_view command : SQLFLUFF_SUBCOMMANDS) {
    if (command == before.front().text) {
      return command;
    }
  }
  return std::nullopt;
}

bool is_top_level_control(const std::vector<std::string>& args) {
  using rtk::core::arg_tokenizer::TokenKind;
  const std::vector<rtk::core::arg_tokenizer::Token> tokens =
      rtk::core::arg_tokenizer::tokenize(args);
  const std::span<const rtk::core::arg_tokenizer::Token> before =
      rtk::core::arg_tokenizer::before_dashdash(tokens);
  if (before.empty()) {
    return false;
  }
  const rtk::core::arg_tokenizer::Token& token = before.front();
  return (token.kind == TokenKind::Long && (token.text == "help" || token.text == "version")) ||
         (token.kind == TokenKind::Short && token.text == "h");
}

Invocation plan_inner(const std::vector<std::string>& args, bool generic_lint) {
  const std::optional<std::string_view> subcommand = first_sqlfluff_subcommand(args);
  const bool is_lint = args.empty() || subcommand == std::optional<std::string_view>("lint") ||
                       (generic_lint && !subcommand.has_value() && !is_top_level_control(args));

  // Both spellings: injecting a second --format makes sqlfluff reject the call.
  const bool user_set_format = std::any_of(args.begin(), args.end(), [](const std::string& a) {
    return a == "--format" || a == "-f" || rtk::str::starts_with(a, "--format=") ||
           rtk::str::starts_with(a, "-f=");
  });
  bool user_json_format = false;
  for (size_t i = 0; i < args.size(); i++) {
    const std::string& a = args[i];
    if (a == "--format=json" || a == "-f=json" ||
        ((a == "--format" || a == "-f") && i + 1 < args.size() && args[i + 1] == "json")) {
      user_json_format = true;
    }
  }

  // Known limitation: joined short-flag forms such as `-fhuman` are not
  // recognized above, so rtk would still append `--format json`; sqlfluff's
  // last-value-wins then runs in the user's format while rtk still tries to
  // JSON-parse it and reports a parse failure. Proper flag-value parsing
  // belongs to the arg-tokenizer migration (#3681) - fix it there.

  std::vector<std::string> out;
  out.reserve(args.size() + 3);
  if (is_lint) {
    out.push_back("lint");
    if (!user_set_format) {
      out.push_back("--format");
      out.push_back("json");
    }
    // Skip "lint" if the user spelled it out; we already pushed it.
    const size_t start = subcommand == std::optional<std::string_view>("lint") ? 1 : 0;
    out.insert(out.end(), args.begin() + static_cast<std::ptrdiff_t>(start), args.end());
    // No path default: sqlfluff lints the current directory when given no
    // paths, and guessing whether a bareword is a path or a flag value
    // misreads things like `--dialect postgres`.
  } else {
    out.insert(out.end(), args.begin(), args.end());
  }

  Invocation invocation;
  invocation.args = std::move(out);
  invocation.expect_json = is_lint && (!user_set_format || user_json_format);
  return invocation;
}

/// `path:line` sample location for a violation group, e.g. `models/x.sql:12`.
std::string sample_location(std::string_view path, std::optional<uint64_t> line);

/// `path`, `path:line` or `path:line:col`.
///
/// `line()`/`col()` are optional because sqlfluff can omit a position, and a
/// fabricated `:0:0` is a location an agent would try to open. Omit instead.
std::string location(std::string_view path, std::optional<uint64_t> line,
                     std::optional<uint64_t> col);

std::string render_lint_json(std::string_view output, int32_t exit_code) {
  rtk::Result<rtk::json::Value> parsed_json = rtk::json::from_str(output);
  std::optional<std::vector<SqlfluffFile>> parsed;
  std::string parse_error;
  if (parsed_json.is_err()) {
    parse_error = std::move(parsed_json).error().to_string();
  } else {
    rtk::Result<std::vector<SqlfluffFile>> converted =
        rtk::json::convert<std::vector<SqlfluffFile>>(parsed_json.value());
    if (converted.is_err()) {
      parse_error = std::move(converted).error().to_string();
    } else {
      parsed = std::make_optional(std::move(converted).value());
    }
  }
  if (!parsed.has_value()) {
    // Nothing parseable on a failed run means sqlfluff never linted: it hit
    // a fatal error, which it writes to stdout with an empty stderr (`Error:
    // Unknown dialect 'NOPE'`, exit 2 - verified on 2.3.5 and 4.3.0). Pass
    // its own message through rather than reporting a filter failure.
    if (exit_code != 0) {
      return std::string(rtk::str::trim(output));
    }
    // Non-negotiable fallback rule (rust-patterns.md): if the filter
    // fails, pass the raw command output through unchanged and warn
    // on stderr - never block the user with a mangled summary.
    rtk::io::eprintln(
        "rtk: filter warning: sqlfluff JSON filter failed to parse output: {}", parse_error);
    return std::string(output);
  }

  // One sort feeds the whole report: files, worst first.
  std::vector<const SqlfluffFile*> files;
  for (const SqlfluffFile& file : *parsed) {
    if (!file.violations.empty()) {
      files.push_back(&file);
    }
  }

  size_t total_violations = 0;
  for (const SqlfluffFile* file : files) {
    total_violations += file->violations.size();
  }
  if (total_violations == 0) {
    return "✓ SQLFluff: No violations found";
  }
  // Worst file first; ties break alphabetically by path so identical input
  // always yields an identical report regardless of HashMap iteration order.
  std::sort(files.begin(), files.end(), [](const SqlfluffFile* a, const SqlfluffFile* b) {
    if (a->violations.size() != b->violations.size()) {
      return a->violations.size() > b->violations.size();
    }
    return a->filepath < b->filepath;
  });

  const size_t total_files = files.size();
  // sqlfluff 2.x reports no fix information, so a zero count there would mean
  // "unknown" rather than "nothing is fixable". Only claim a number when the
  // payload substantiates one.
  bool fixes_reported = false;
  size_t fixable_count = 0;
  for (const SqlfluffFile* file : files) {
    for (const SqlfluffViolation& v : file->violations) {
      if (v.fixes.has_value()) {
        fixes_reported = true;
        if (!v.fixes->empty()) {
          fixable_count += 1;
        }
      }
    }
  }

  // Group by rule over the raw sqlfluff JSON order (`parsed`, pre-sort), so
  // "first at" is the earliest occurrence in the original output - not the
  // first after the worst-first file sort above.
  std::unordered_map<std::string_view, RuleSummary> by_rule;
  for (const SqlfluffFile& file : *parsed) {
    for (const SqlfluffViolation& v : file.violations) {
      const std::string_view description = rtk::str::trim(v.description);
      auto [it, inserted] =
          by_rule.try_emplace(std::string_view(v.code),
                              RuleSummary{0, file.filepath, v.line(), std::make_optional(description)});
      (void)inserted;
      it->second.count += 1;
      if (!it->second.line.has_value() && v.line().has_value()) {
        it->second.path = file.filepath;
        it->second.line = v.line();
      }
      // One code may name several diagnostics (for example RF01 embeds
      // a column name). Only identical descriptions can move to the key.
      if (it->second.description != std::make_optional(description)) {
        it->second.description = std::nullopt;
      }
    }
  }
  std::vector<std::pair<std::string_view, const RuleSummary*>> rule_counts;
  for (const auto& [code, summary] : by_rule) {
    rule_counts.emplace_back(code, &summary);
  }
  // Most frequent rule first; ties break alphabetically by rule code so
  // identical input always yields an identical report.
  std::sort(rule_counts.begin(), rule_counts.end(), [](const auto& a, const auto& b) {
    if (a.second->count != b.second->count) {
      return a.second->count > b.second->count;
    }
    return a.first < b.first;
  });

  // Build compact output
  std::string result;
  result += fmt::format("SQLFluff: {} violations in {} files", total_violations, total_files);
  if (fixes_reported && fixable_count > 0) {
    result += fmt::format(" ({} fixable)", fixable_count);
  }
  result += '\n';
  result += "═══════════════════════════════════════\n";

  // Top rules
  result += "Top rules:\n";
  std::unordered_set<std::string> described_rules;
  for (size_t at = 0; at < rule_counts.size() && at < detail::MAX_REPORTED_RULES; at++) {
    const auto& [rule, summary] = rule_counts[at];
    result += fmt::format("  {} ({}x, first at {})", rule, summary->count,
                          sample_location(summary->path, summary->line));
    if (summary->description.has_value() && !summary->description->empty()) {
      result += fmt::format(": {}", rtk::core::utils::truncate(*summary->description, 100));
      described_rules.insert(std::string(rule));
    }
    result += '\n';
  }
  if (rule_counts.size() > detail::MAX_REPORTED_RULES) {
    result += fmt::format("  ... +{} more rules\n",
                          rule_counts.size() - detail::MAX_REPORTED_RULES);
  }
  result += '\n';

  // Top files with per-file rule breakdown
  result += "Top files:\n";
  for (size_t at = 0; at < files.size() && at < detail::MAX_REPORTED_FILES; at++) {
    const SqlfluffFile* file = files[at];
    result += fmt::format("  {} ({} violations)\n", detail::compact_path(file->filepath),
                          file->violations.size());

    std::unordered_map<std::string_view, std::pair<size_t, std::optional<uint64_t>>> file_rules;
    for (const SqlfluffViolation& v : file->violations) {
      auto [it, inserted] =
          file_rules.try_emplace(std::string_view(v.code),
                                 std::make_pair(size_t{0}, v.line()));
      (void)inserted;
      it->second.first += 1;
      if (!it->second.second.has_value() && v.line().has_value()) {
        it->second.second = v.line();
      }
    }
    std::vector<std::tuple<std::string_view, size_t, std::optional<uint64_t>>> file_rule_counts;
    for (const auto& [code, entry] : file_rules) {
      file_rule_counts.emplace_back(code, entry.first, entry.second);
    }
    // Most frequent rule first; ties break alphabetically by rule code
    // for deterministic output.
    std::sort(file_rule_counts.begin(), file_rule_counts.end(), [](const auto& a, const auto& b) {
      if (std::get<1>(a) != std::get<1>(b)) return std::get<1>(a) > std::get<1>(b);
      return std::get<0>(a) < std::get<0>(b);
    });

    constexpr size_t MAX_RULES_PER_FILE = 3;
    for (size_t n = 0; n < file_rule_counts.size() && n < MAX_RULES_PER_FILE; n++) {
      const std::string_view rule = std::get<0>(file_rule_counts[n]);
      const size_t count = std::get<1>(file_rule_counts[n]);
      const std::optional<uint64_t>& line = std::get<2>(file_rule_counts[n]);
      if (count == 1 && line.has_value()) {
        result += fmt::format("    {} (1, line {})\n", rule, *line);
      } else if (line.has_value()) {
        result += fmt::format("    {} ({}, first at line {})\n", rule, count, *line);
      } else {
        result += fmt::format("    {} ({})\n", rule, count);
      }
    }
    if (file_rule_counts.size() > MAX_RULES_PER_FILE) {
      result += fmt::format("    ... +{} more rules\n",
                            file_rule_counts.size() - MAX_RULES_PER_FILE);
    }
  }

  if (files.size() > detail::MAX_REPORTED_FILES) {
    result += fmt::format("\n... +{} more files\n", files.size() - detail::MAX_REPORTED_FILES);
  }

  // Per-violation detail, ranked worst-file-first like every section above.
  // Iterating sqlfluff's raw emission order instead would let truncation drop
  // exactly the file the summary just told the reader to open. Lines are
  // built only up to the cap, so a large run does not materialize tens of
  // thousands of strings to print fifty.
  constexpr size_t MAX_VIOLATIONS = 50;
  std::string detail_text;
  size_t rendered = 0;
  bool done = false;
  for (const SqlfluffFile* file : files) {
    if (done) break;
    const std::string path = detail::compact_path(file->filepath);
    for (const SqlfluffViolation& v : file->violations) {
      if (rendered == MAX_VIOLATIONS) {
        done = true;
        break;
      }
      detail_text += fmt::format("  {} {}", location(path, v.line(), v.col()), v.code);
      // A description outside the visible Top rules cap is not a key
      // the reader has seen; keep it next to every affected location.
      if (!described_rules.contains(v.code)) {
        detail_text +=
            fmt::format(" {}", rtk::core::utils::truncate(rtk::str::trim(v.description), 100));
      }
      detail_text += '\n';
      rendered += 1;
    }
  }

  if (rendered > 0) {
    result += "\nViolations:\n";
    result += detail_text;
    if (total_violations > rendered) {
      result += fmt::format("  … +{} more\n", total_violations - rendered);
    }
  }

  if (!fixes_reported) {
    // No fix information in the payload (sqlfluff 2.x): the capability is
    // still there, only the count is unknowable.
    result += "\n💡 Run `sqlfluff fix` to auto-fix the violations that support it\n";
  } else if (fixable_count > 0) {
    result += fmt::format("\n💡 Run `sqlfluff fix` to auto-fix {} violations\n", fixable_count);
  }

  return std::string(rtk::str::trim(result));
}

std::string sample_location(std::string_view path, std::optional<uint64_t> line) {
  return location(detail::compact_path(path), line, std::nullopt);
}

std::string location(std::string_view path, std::optional<uint64_t> line,
                     std::optional<uint64_t> col) {
  if (line.has_value() && col.has_value()) {
    return fmt::format("{}:{}:{}", path, *line, *col);
  }
  if (line.has_value()) {
    return fmt::format("{}:{}", path, *line);
  }
  return std::string(path);
}

}  // namespace

namespace detail {

std::string compact_path(std::string_view path) {
  const std::string path_owned = rtk::str::replace(path, '\\', "/");

  // Absolute paths: extract from known dbt directory roots
  for (std::string_view prefix : {"models", "tests", "macros", "seeds", "snapshots", "analyses"}) {
    const std::string needle = fmt::format("/{}/", prefix);
    if (std::optional<size_t> pos = rtk::str::rfind(path_owned, needle)) {
      return fmt::format("{}/{}", prefix, rtk::str::slice(path_owned, *pos + needle.size()));
    }
  }

  // Relative paths already starting with a known dbt root - keep as-is
  for (std::string_view prefix :
       {"models/", "tests/", "macros/", "seeds/", "snapshots/", "analyses/"}) {
    if (rtk::str::starts_with(path_owned, prefix)) {
      return path_owned;
    }
  }

  // Fall back to the last two segments. A bare filename collapses different
  // files to the same string on ordinary non-dbt layouts (migrations/,
  // reports/, src/sql/ all holding an orders.sql), and the detail section
  // exists to be opened.
  if (std::optional<size_t> last = rtk::str::rfind(path_owned, '/')) {
    const std::optional<size_t> prev = rtk::str::rfind(rtk::str::slice(path_owned, 0, *last), '/');
    const size_t start = prev.has_value() ? *prev + 1 : 0;
    return std::string(rtk::str::slice(path_owned, start));
  }
  return path_owned;
}

}  // namespace detail

std::string Invocation::render(std::string_view stdout_, int32_t exit_code) const {
  if (expect_json) {
    return render_lint_json(stdout_, exit_code);
  }
  return rtk::core::utils::truncate(rtk::str::trim(stdout_),
                                    rtk::core::config::limits().passthrough_max_chars);
}

Invocation plan(const std::vector<std::string>& args) { return plan_inner(args, false); }

Invocation plan_for_lint(const std::vector<std::string>& args) {
  return plan_inner(args, true);
}

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  const Invocation plan_ = plan(args);

  rtk::Command cmd = rtk::core::utils::resolved_command("sqlfluff");
  cmd.args(plan_.args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: sqlfluff {}", rtk::str::join(plan_.args, " "));
  }

  return rtk::core::runner::run_filtered_with_exit(
      std::move(cmd), "sqlfluff", rtk::core::shell::display_args(args),
      [plan_](std::string_view stdout_, int32_t exit_code) {
        return plan_.render(stdout_, exit_code);
      },
      rtk::core::runner::RunOptions::stdout_only().tee("sqlfluff"));
}

std::string filter_sqlfluff_lint_json(std::string_view output) {
  return render_lint_json(output, 0);
}

}  // namespace rtk::cmds::python::sqlfluff_cmd
