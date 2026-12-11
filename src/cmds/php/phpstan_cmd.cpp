// Port of src/cmds/php/phpstan_cmd.rs.
#include "cmds/php/phpstan_cmd.hpp"

#include "cmds/php/utils.hpp"
#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rtk::cmds::php::phpstan_cmd {

namespace {

// ── JSON structures matching PHPStan's --error-format=json output ───────────

struct PhpstanOutput;
struct PhpstanTotals;
struct PhpstanFile;
struct PhpstanMessage;

struct PhpstanMessage {
  std::string message;
  size_t line = 0;
  // `#[serde(default)] #[allow(dead_code)] ignorable: bool` — deserialised, never read.
  bool ignorable = false;

  static rtk::Result<PhpstanMessage> from_json(const rtk::json::Value& v);
};

struct PhpstanFile {
  size_t errors = 0;
  std::vector<PhpstanMessage> messages;

  static rtk::Result<PhpstanFile> from_json(const rtk::json::Value& v);
};

struct PhpstanTotals {
  // `errors` counts only non-file-specific (global/config) errors; per-file
  // errors live in `file_errors`. Gating "ok" on `errors` alone hides real
  // failures, since a normal failing run reports errors=0, file_errors=N.
  size_t errors = 0;
  size_t file_errors = 0;

  static rtk::Result<PhpstanTotals> from_json(const rtk::json::Value& v);
};

struct PhpstanOutput {
  PhpstanTotals totals;
  std::unordered_map<std::string, PhpstanFile> files;
  std::vector<std::string> errors;

  static rtk::Result<PhpstanOutput> from_json(const rtk::json::Value& v);
};

rtk::Result<PhpstanMessage> PhpstanMessage::from_json(const rtk::json::Value& v) {
  PhpstanMessage out;
  out.message = RTK_TRY(rtk::json::field<std::string>(v, "message"));
  out.line = RTK_TRY(rtk::json::field<size_t>(v, "line"));
  out.ignorable = RTK_TRY(rtk::json::field_or_default<bool>(v, "ignorable"));
  return out;
}

rtk::Result<PhpstanFile> PhpstanFile::from_json(const rtk::json::Value& v) {
  PhpstanFile out;
  out.errors = RTK_TRY(rtk::json::field<size_t>(v, "errors"));
  out.messages = RTK_TRY(rtk::json::field<std::vector<PhpstanMessage>>(v, "messages"));
  return out;
}

rtk::Result<PhpstanTotals> PhpstanTotals::from_json(const rtk::json::Value& v) {
  PhpstanTotals out;
  out.errors = RTK_TRY(rtk::json::field<size_t>(v, "errors"));
  out.file_errors = RTK_TRY(rtk::json::field<size_t>(v, "file_errors"));
  return out;
}

rtk::Result<PhpstanOutput> PhpstanOutput::from_json(const rtk::json::Value& v) {
  PhpstanOutput out;
  out.totals = RTK_TRY(rtk::json::field<PhpstanTotals>(v, "totals"));
  // serde reads `files: HashMap<String, PhpstanFile>` as an object of
  // arbitrary shape — every key is a file path, every value a PhpstanFile.
  const rtk::json::Value* files = rtk::json::get(v, "files");
  if (files == nullptr) return rtk::Err(rtk::Error::msg("missing field `files`"));
  const rtk::json::Value::object_t* obj = rtk::json::as_object(*files);
  if (obj == nullptr) {
    return rtk::Err(rtk::Error::msg("invalid type: expected a map"));
  }
  for (const auto& [key, value] : *obj) {
    out.files.emplace(key, RTK_TRY(PhpstanFile::from_json(value)));
  }
  out.errors = RTK_TRY(rtk::json::field_or_default<std::vector<std::string>>(v, "errors"));
  return out;
}

}  // namespace

namespace detail {

bool is_analyse_command(const std::vector<std::string>& args) {
  for (const std::string& a : args) {
    if (a == "analyse" || a == "analyze") return true;
  }
  return false;
}

ErrorFormat detect_error_format(const std::vector<std::string>& args) {
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a == "--error-format") {
      // `it.peek()` — the next argument, whatever it is.
      const std::string_view next = i + 1 < args.size() ? std::string_view(args[i + 1])
                                                        : std::string_view();
      if (i + 1 < args.size() && next == "json") return ErrorFormat::Json;
      return ErrorFormat::Custom;
    }
    if (std::optional<std::string_view> val = rtk::str::strip_prefix(a, "--error-format=")) {
      return *val == "json" ? ErrorFormat::Json : ErrorFormat::Custom;
    }
  }
  return ErrorFormat::Unspecified;
}

std::string compact_php_path(std::string_view path) {
  const std::string owned = rtk::str::replace(path, '\\', "/");
  const std::string_view path_v = owned;

  if (std::optional<size_t> pos = rtk::str::rfind(path_v, '/')) {
    if (std::optional<size_t> prev = rtk::str::rfind(rtk::str::slice(path_v, 0, *pos), '/')) {
      return std::string(rtk::str::slice(path_v, *prev + 1));
    }
    return std::string(rtk::str::slice(path_v, *pos + 1));
  }
  return owned;
}

}  // namespace detail

// ── Public entry point ───────────────────────────────────────────────────────

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  // Composer-aware resolution (COMPOSER_BIN_DIR / config.bin-dir), matching
  // the other php tools, with PATH fallback for a global install.
  rtk::Command cmd = utils::php_tool_command("phpstan");

  // Utility commands (--version, list, clear-result-cache, worker, …): real passthrough.
  // Only analyse/analyze subcommands get filtered and token-tracked.
  const bool is_analyse = detail::is_analyse_command(args);

  if (!is_analyse) {
    if (verbose > 0) {
      rtk::io::eprintln("Running: phpstan {} (passthrough)", rtk::str::join(args, " "));
    }
    cmd.args(args);
    rtk::ExitStatus status = RTK_TRY(cmd.status().context("Failed to run phpstan"));
    return rtk::core::utils::exit_code_from_status(status, "phpstan");
  }

  // Detect whether the user already chose an output format. When they passed
  // `--error-format=json` we must NOT append a second one; only inject json
  // when no format is present.
  const detail::ErrorFormat fmt = detail::detect_error_format(args);

  cmd.args(args);
  if (fmt == detail::ErrorFormat::Unspecified) {
    cmd.arg("--error-format").arg("json");
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: phpstan {}", rtk::str::join(args, " "));
  }

  const bool use_text = fmt == detail::ErrorFormat::Custom;
  const std::string args_display = rtk::core::shell::display_args(args);
  return rtk::core::runner::run_filtered(
      std::move(cmd), "phpstan", args_display,
      [use_text](std::string_view stdout_) {
        if (use_text) {
          return filter_phpstan_text(stdout_);
        } else {
          return filter_phpstan_json(stdout_);
        }
      },
      rtk::core::runner::RunOptions::stdout_only().tee("phpstan"));
}

// ── JSON filtering ───────────────────────────────────────────────────────────

std::string filter_phpstan_json(std::string_view output) {
  if (rtk::str::trim(output).empty()) {
    return "PHPStan: No output";
  }

  rtk::Result<PhpstanOutput> parsed = rtk::core::utils::from_json_str<PhpstanOutput>(output);
  if (parsed.is_err()) {
    rtk::io::eprintln("[rtk] phpstan: JSON parse failed ({})", parsed.error().to_string());
    return rtk::core::utils::fallback_tail(output, "phpstan (JSON parse error)", 5);
  }
  const PhpstanOutput phpstan = std::move(parsed).value();

  // No errors case: both file-specific and global error counts must be zero.
  if (phpstan.totals.file_errors == 0 && phpstan.totals.errors == 0) {
    return "phpstan: ok";
  }

  std::string result = fmt::format("phpstan: {} errors in {} files\n",
                                   phpstan.totals.file_errors, phpstan.files.size());

  // Add global errors first if any
  if (!phpstan.errors.empty()) {
    result += "\nGlobal errors:\n";
    for (const std::string& error : phpstan.errors) {
      result += fmt::format("  {}\n", error);
    }
    result.push_back('\n');
  }

  // Build list of files with errors, sorted by error count descending
  std::vector<std::pair<const std::string*, const PhpstanFile*>> files_vec;
  files_vec.reserve(phpstan.files.size());
  for (const auto& [path, file] : phpstan.files) files_vec.emplace_back(&path, &file);
  std::sort(files_vec.begin(), files_vec.end(), [](const auto& a, const auto& b) {
    if (b.second->errors != a.second->errors) return b.second->errors < a.second->errors;
    return *a.first < *b.first;
  });

  const size_t max_files = 10;
  const size_t max_messages_per_file = 5;

  for (size_t i = 0; i < files_vec.size() && i < max_files; ++i) {
    const std::string& path = *files_vec[i].first;
    const PhpstanFile& file = *files_vec[i].second;
    const std::string short_ = detail::compact_php_path(path);
    result += fmt::format("\n{} ({} errors)\n", short_, file.errors);

    for (size_t j = 0; j < file.messages.size() && j < max_messages_per_file; ++j) {
      const PhpstanMessage& message = file.messages[j];
      const std::vector<std::string_view> msg_lines = rtk::str::lines(message.message);
      const std::string_view first_line = msg_lines.empty() ? std::string_view("") : msg_lines[0];
      result += fmt::format("  :{} {}\n", message.line, first_line);
    }

    if (file.messages.size() > max_messages_per_file) {
      result += fmt::format("  ... +{} more\n", file.messages.size() - max_messages_per_file);
    }
  }

  if (files_vec.size() > max_files) {
    result += fmt::format("\n... +{} more files\n", files_vec.size() - max_files);
  }

  return std::string(rtk::str::trim(result));
}

// ── Text fallback ────────────────────────────────────────────────────────────

std::string filter_phpstan_text(std::string_view output) {
  // The text path matches on substrings ("[OK]", "Found N errors"); strip
  // ANSI first so `--ansi` colorized output still matches.
  const std::string cleaned = utils::strip_ansi_and_controls(output);
  output = cleaned;

  // Check for errors first
  for (std::string_view line : rtk::str::lines(output)) {
    const std::string_view t = rtk::str::trim(line);
    // Shell-level "binary missing" lines only. A substring match on
    // "not found" would swallow real analysis output ("Class X not found").
    if (rtk::str::starts_with(t, "phpstan: command not found") ||
        rtk::str::starts_with(t, "phpstan: No such file") || rtk::str::starts_with(t, "sh: ") ||
        rtk::str::starts_with(t, "bash: ")) {
      const std::vector<std::string_view> all = rtk::str::lines(rtk::str::trim(output));
      const size_t take = all.size() < 20 ? all.size() : 20;
      const std::string truncated =
          rtk::str::join(std::vector<std::string_view>(all.begin(),
                                                       all.begin() + static_cast<std::ptrdiff_t>(take)),
                         "\n");
      const size_t total_lines = all.size();
      if (total_lines > 20) {
        return fmt::format("PHPStan error:\n{}\n... ({} more lines)", truncated, total_lines - 20);
      }
      return fmt::format("PHPStan error:\n{}", truncated);
    }
  }

  // Extract summary if present. Match case-insensitively: phpstan prints
  // "[ERROR] Found N errors" / "[OK] No errors" with varying capitalization.
  {
    const std::vector<std::string_view> all = rtk::str::lines(output);
    for (auto it = all.rbegin(); it != all.rend(); ++it) {
      const std::string_view t = rtk::str::trim(*it);
      const std::string lower = rtk::str::to_lowercase(t);
      if (rtk::str::contains(lower, "[ok]") || rtk::str::contains(lower, "no errors")) {
        return "phpstan: ok";
      }
      if (rtk::str::contains(lower, "error") &&
          (rtk::str::contains(lower, "found") || rtk::str::contains(lower, "in"))) {
        return fmt::format("PHPStan: {}", t);
      }
    }
  }

  // Last resort: last 20 lines
  return rtk::core::utils::fallback_tail(output, "phpstan", 20);
}

}  // namespace rtk::cmds::php::phpstan_cmd
