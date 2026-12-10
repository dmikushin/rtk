// Filters golangci-lint output, grouping issues by rule.
//
// The grammar constants live in the header (a `constexpr` grammar cannot be named across
// translation units). Everything the Rust file keeps private and no test reaches —
// `run_filtered`, `run_passthrough`, `format_command`, and here the three serde structs — is in
// the anonymous namespace below, in the Rust file's order.
//
// `#[derive(Deserialize)]` structs are written as `from_json` by hand, reproducing serde's rules:
// a missing field is an error unless the Rust field is `Option<T>` or has `#[serde(default)]`.

#include "cmds/go/golangci_cmd.hpp"

#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"
#include "core/args_utils.hpp"
#include "core/config.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rtk::cmds::go::golangci_cmd {

namespace {

using rtk::core::arg_tokenizer::Grammar;
using rtk::core::arg_tokenizer::Token;
using rtk::core::arg_tokenizer::TokenKind;
using rtk::core::utils::truncate;

// #[derive(Debug, Deserialize)]
struct Position {
  std::string filename;  // "Filename"
  size_t line = 0;       // "Line"
  size_t column = 0;     // "Column"
  size_t offset = 0;     // "Offset", #[serde(default)]

  static rtk::Result<Position> from_json(const rtk::json::Value& v);
};

// #[derive(Debug, Deserialize)]
struct Issue {
  std::string from_linter;  // "FromLinter"
  std::string text;         // "Text"
  Position pos;             // "Pos"
  std::vector<std::string> source_lines;  // "SourceLines", #[serde(default)]
  std::string severity;                   // "Severity", #[serde(default)]

  static rtk::Result<Issue> from_json(const rtk::json::Value& v);
};

// #[derive(Debug, Deserialize)]
struct GolangciOutput {
  std::vector<Issue> issues;  // "Issues"

  static rtk::Result<GolangciOutput> from_json(const rtk::json::Value& v);
};

rtk::Result<Position> Position::from_json(const rtk::json::Value& v) {
  RTK_TRY_VOID(rtk::json::expect_object(v));
  Position out;
  out.filename = RTK_TRY(rtk::json::field<std::string>(v, "Filename"));
  out.line = RTK_TRY(rtk::json::field<size_t>(v, "Line"));
  out.column = RTK_TRY(rtk::json::field<size_t>(v, "Column"));
  out.offset = RTK_TRY(rtk::json::field_or_default<size_t>(v, "Offset", 0));
  return out;
}

rtk::Result<Issue> Issue::from_json(const rtk::json::Value& v) {
  RTK_TRY_VOID(rtk::json::expect_object(v));
  Issue out;
  out.from_linter = RTK_TRY(rtk::json::field<std::string>(v, "FromLinter"));
  out.text = RTK_TRY(rtk::json::field<std::string>(v, "Text"));
  out.pos = RTK_TRY(rtk::json::field<Position>(v, "Pos"));
  out.source_lines = RTK_TRY(rtk::json::field_or_default<std::vector<std::string>>(
      v, "SourceLines", std::vector<std::string>()));
  out.severity = RTK_TRY(rtk::json::field_or_default<std::string>(v, "Severity", std::string()));
  return out;
}

rtk::Result<GolangciOutput> GolangciOutput::from_json(const rtk::json::Value& v) {
  RTK_TRY_VOID(rtk::json::expect_object(v));
  GolangciOutput out;
  out.issues = RTK_TRY(rtk::json::field<std::vector<Issue>>(v, "Issues"));
  return out;
}

std::string format_command(std::string_view base, const std::vector<std::string>& args) {
  if (args.empty()) {
    return std::string(base);
  } else {
    return fmt::format("{} {}", base, rtk::str::join(args, " "));
  }
}

rtk::Result<int32_t> run_filtered(const std::vector<std::string>& original_args,
                                  const detail::RunInvocation& invocation, uint8_t verbose) {
  const uint32_t version = detect_major_version();

  const std::vector<std::string> filtered_args = detail::build_filtered_args(invocation, version);
  rtk::Command cmd = rtk::core::utils::resolved_command("golangci-lint");
  for (const std::string& arg : filtered_args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: {}", format_command("golangci-lint", filtered_args));
  }

  const int32_t exit_code = RTK_TRY(rtk::core::runner::run_filtered(
      cmd, "golangci-lint", rtk::core::shell::display_args(original_args),
      [version](std::string_view stdout_) {
        // v2 outputs JSON on first line + trailing text; v1 outputs just JSON
        const std::string json_output = [&]() -> std::string {
          if (version >= 2) {
            const std::vector<std::string_view> lines = rtk::str::lines(stdout_);
            return std::string(lines.empty() ? std::string_view("") : lines[0]);
          } else {
            return std::string(stdout_);
          }
        }();
        return filter_golangci_json(json_output, version);
      },
      rtk::core::runner::RunOptions::stdout_only()));

  // golangci-lint: exit 0 = clean, exit 1 = lint issues found (not an error),
  // exit 2+ = config/build error, None = killed by signal (OOM, SIGKILL)
  return exit_code == 1 ? 0 : exit_code;
}

rtk::Result<int32_t> run_passthrough(const std::vector<std::string>& args, uint8_t verbose) {
  return rtk::core::runner::run_passthrough("golangci-lint", args, verbose);
}

}  // namespace

namespace detail {

bool is_subcommand(std::string_view name) {
  return name == "cache" || name == "completion" || name == "config" || name == "custom" ||
         name == "fmt" || name == "formatters" || name == "help" || name == "linters" ||
         name == "migrate" || name == "run" || name == "version";
}

Invocation classify_invocation(const std::vector<std::string>& args) {
  const std::optional<size_t> idx = find_subcommand_index(args);
  if (idx.has_value() && args[*idx] == "run") {
    RunInvocation invocation;
    invocation.global_args.assign(args.begin(), args.begin() + static_cast<std::ptrdiff_t>(*idx));
    invocation.run_args.assign(args.begin() + static_cast<std::ptrdiff_t>(*idx) + 1, args.end());
    return Invocation::FilteredRun{std::move(invocation)};
  }
  return Invocation::Passthrough{};
}

std::optional<size_t> find_subcommand_index(const std::vector<std::string>& args) {
  const std::vector<Token> tokens = rtk::core::arg_tokenizer::tokenize_grammar(args, GLOBAL_GRAMMAR);

  for (const Token& token : tokens) {
    switch (token.kind) {
      case TokenKind::DashDash:
        return std::nullopt;
      // A bare "-" (e.g. a stdin placeholder) is unrecognized-flag-like, not a stopping
      // condition -- keep scanning past it, same as any other unrecognized `-`-prefixed
      // token, instead of treating it as "no subcommand found."
      case TokenKind::Positional:
        if (token.is_free_positional() && token.text != "-") {
          if (is_subcommand(token.text)) return token.source_index;
          return std::nullopt;
        }
        break;
      default:
        break;
    }
  }

  return std::nullopt;
}

std::vector<std::string> build_filtered_args(const RunInvocation& invocation, uint32_t version) {
  std::vector<std::string> args = invocation.global_args;
  args.push_back("run");

  if (!has_output_flag(invocation.run_args)) {
    if (version >= 2) {
      args.push_back("--output.json.path");
      args.push_back("stdout");
    } else {
      args.push_back("--out-format=json");
    }
  }

  args.insert(args.end(), invocation.run_args.begin(), invocation.run_args.end());
  return args;
}

bool has_output_flag(const std::vector<std::string>& args) {
  const std::vector<Token> tokens = rtk::core::arg_tokenizer::tokenize_grammar(args, RUN_GRAMMAR);
  for (const Token& t : tokens) {
    // Rust: `match t.flag() { Some(&OUT_FORMAT | &OUTPUT_JSON_PATH) => true, _ => .. }`. The
    // pattern matches the whole `Flag`, which `Token::is` compares by spelling — the two tables
    // declare these spellings exactly once, so the two readings agree.
    if (t.is(OUT_FORMAT) || t.is(OUTPUT_JSON_PATH)) {
      return true;
    }
    if (t.is_one_of(OUTPUT_PATH_FLAGS)) {
      const std::optional<std::string_view> dest = t.value(tokens);
      if (!dest.has_value() || *dest == "stdout") {
        return true;
      }
    }
  }
  return false;
}

std::string compact_path(std::string_view path_view) {
  const std::string path = rtk::str::replace(path_view, '\\', "/");

  if (const std::optional<size_t> pos = rtk::str::rfind(path, "/pkg/")) {
    return fmt::format("pkg/{}", std::string_view(path).substr(*pos + 5));
  } else if (const std::optional<size_t> cmd_pos = rtk::str::rfind(path, "/cmd/")) {
    return fmt::format("cmd/{}", std::string_view(path).substr(*cmd_pos + 5));
  } else if (const std::optional<size_t> internal_pos = rtk::str::rfind(path, "/internal/")) {
    return fmt::format("internal/{}", std::string_view(path).substr(*internal_pos + 10));
  } else if (const std::optional<size_t> slash = rtk::str::rfind(path, '/')) {
    return std::string(std::string_view(path).substr(*slash + 1));
  } else {
    return path;
  }
}

}  // namespace detail

uint32_t parse_major_version(std::string_view version_output) {
  // Handles:
  //   "golangci-lint version 1.59.1"
  //   "golangci-lint has version 2.10.0 built with ..."
  //   "golangci-lint has version v1.64.8 built with ..."
  //
  // The `v` prefix varies with how the binary was built, and reading a v2 as a v1
  // would send it `--out-format=json`, a flag v2 removed.
  for (const std::string_view word : rtk::str::split_whitespace(version_output)) {
    const std::string_view version = rtk::str::strip_prefix(word, 'v').value_or(word);
    const std::vector<std::string_view> parts = rtk::str::split(version, '.');
    const std::optional<uint32_t> major =
        parts.empty() ? std::nullopt : rtk::str::parse<uint32_t>(parts[0]);
    if (major.has_value() && rtk::str::contains(version, '.')) {
      return *major;
    }
  }
  return 1;
}

uint32_t detect_major_version() {
  rtk::Command cmd = rtk::core::utils::resolved_command("golangci-lint");
  cmd.arg("--version");

  rtk::Result<rtk::core::stream::CaptureResult> captured =
      rtk::core::stream::exec_capture_unguarded(cmd);
  if (captured.is_err()) return 1;
  const rtk::core::stream::CaptureResult& r = captured.value();
  const std::string_view version_text =
      rtk::str::trim(r.stdout).empty() ? std::string_view(r.stderr) : std::string_view(r.stdout);
  return parse_major_version(version_text);
}

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  const std::vector<std::string> restored = rtk::core::args_utils::restore_double_dash(args);
  detail::Invocation invocation = detail::classify_invocation(restored);
  if (const detail::Invocation::FilteredRun* filtered = invocation.filtered_run()) {
    return run_filtered(restored, filtered->invocation, verbose);
  }
  return run_passthrough(restored, verbose);
}

std::string filter_golangci_json(std::string_view output, uint32_t version) {
  rtk::Result<GolangciOutput> result = rtk::json::from_str(output).and_then(
      [](rtk::json::Value&& value) { return GolangciOutput::from_json(value); });

  GolangciOutput golangci_output;
  if (result.is_ok()) {
    golangci_output = std::move(result).value();
  } else {
    return fmt::format("golangci-lint (JSON parse failed: {})\n{}", std::move(result).error().to_string(),
                       truncate(output, rtk::core::config::limits().passthrough_max_chars));
  }

  const std::vector<Issue>& issues = golangci_output.issues;

  if (issues.empty()) {
    return std::string("golangci-lint: No issues found");
  }

  const size_t total_issues = issues.size();

  // Count unique files
  std::unordered_set<std::string_view> unique_files;
  for (const Issue& issue : issues) unique_files.insert(issue.pos.filename);
  const size_t total_files = unique_files.size();

  // Group by linter
  std::unordered_map<std::string, size_t> by_linter;
  for (const Issue& issue : issues) {
    by_linter[issue.from_linter] += 1;
  }

  // Group by file
  std::unordered_map<std::string_view, size_t> by_file;
  for (const Issue& issue : issues) {
    by_file[issue.pos.filename] += 1;
  }

  std::vector<std::pair<std::string_view, size_t>> file_counts(by_file.begin(), by_file.end());
  std::stable_sort(file_counts.begin(), file_counts.end(),
                   [](const auto& a, const auto& b) { return b.second < a.second; });

  // Build output
  std::string result_text;
  result_text.append(
      fmt::format("golangci-lint: {} issues in {} files\n", total_issues, total_files));

  // Show top linters
  std::vector<std::pair<const std::string*, size_t>> linter_counts;
  linter_counts.reserve(by_linter.size());
  for (const auto& [linter, count] : by_linter) linter_counts.emplace_back(&linter, count);
  std::stable_sort(linter_counts.begin(), linter_counts.end(),
                   [](const auto& a, const auto& b) { return b.second < a.second; });

  if (!linter_counts.empty()) {
    result_text.append("Top linters:\n");
    for (size_t i = 0; i < linter_counts.size() && i < 10; ++i) {
      result_text.append(
          fmt::format("  {} ({}x)\n", *linter_counts[i].first, linter_counts[i].second));
    }
    result_text.push_back('\n');
  }

  // Show top files
  constexpr size_t MAX_GOLANGCI_FILES = rtk::core::truncate::CAP_WARNINGS;
  result_text.append("Top files:\n");
  for (size_t file_index = 0; file_index < file_counts.size() && file_index < MAX_GOLANGCI_FILES;
       ++file_index) {
    const std::string_view file = file_counts[file_index].first;
    const size_t count = file_counts[file_index].second;
    const std::string short_path = detail::compact_path(file);
    result_text.append(fmt::format("  {} ({} issues)\n", short_path, count));

    // Show top 3 linters in this file
    std::unordered_map<std::string, std::vector<const Issue*>> file_linters;
    for (const Issue& issue : issues) {
      if (issue.pos.filename == file) {
        file_linters[issue.from_linter].push_back(&issue);
      }
    }

    std::vector<std::pair<const std::string*, const std::vector<const Issue*>*>> file_linter_counts;
    file_linter_counts.reserve(file_linters.size());
    for (const auto& [linter, linter_issues] : file_linters) {
      file_linter_counts.emplace_back(&linter, &linter_issues);
    }
    std::stable_sort(file_linter_counts.begin(), file_linter_counts.end(),
                     [](const auto& a, const auto& b) {
                       return b.second->size() < a.second->size();
                     });

    for (size_t i = 0; i < file_linter_counts.size() && i < 3; ++i) {
      const std::string& linter = *file_linter_counts[i].first;
      const std::vector<const Issue*>& linter_issues = *file_linter_counts[i].second;
      result_text.append(fmt::format("    {} ({})\n", linter, linter_issues.size()));

      // v2 only: show first source line for this linter-file group
      if (version >= 2 && !linter_issues.empty() && !linter_issues.front()->source_lines.empty()) {
        const std::string_view source_line = linter_issues.front()->source_lines.front();
        const std::string_view trimmed = rtk::str::trim(source_line);
        // `trimmed.char_indices().nth(80)` → the first 80 chars; a short line stays whole.
        const std::string display = rtk::str::take_chars(trimmed, 80);
        result_text.append(fmt::format("      → {}\n", display));
      }
    }
  }

  if (file_counts.size() > MAX_GOLANGCI_FILES) {
    result_text.append(fmt::format("\n... +{} more files\n", file_counts.size() - MAX_GOLANGCI_FILES));
  }

  return std::string(rtk::str::trim(result_text));
}

}  // namespace rtk::cmds::go::golangci_cmd
