// Port of src/cmds/php/pint_cmd.rs.
#include "cmds/php/pint_cmd.hpp"

#include "cmds/php/utils.hpp"
#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/user_dirs.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::php::pint_cmd {

namespace {

struct PintOutput;
struct PintFile;

struct PintFile {
  // Pint ≥ ~1.14 renamed the JSON keys: name→path, appliedFixers→fixers.
  // Aliases keep both schemas parsing so output stays compressed across versions.
  std::string name;
  // PHP-CS-Fixer omits the fixers key entirely in dry-run/diff modes, so it
  // must default rather than fail the whole parse.
  std::vector<std::string> applied_fixers;

  static rtk::Result<PintFile> from_json(const rtk::json::Value& v);
};

struct PintOutput {
  std::vector<PintFile> files;

  static rtk::Result<PintOutput> from_json(const rtk::json::Value& v);
};

// serde's `alias = "path"`: the field is read from "name", or from "path" when
// "name" is absent. `field_or_default` gives the `default` half; this picks the
// key, and falls back to an empty string when neither is present.
rtk::Result<std::string> req_string_aliased(const rtk::json::Value& v, std::string_view key,
                                           std::string_view alias) {
  if (rtk::json::get(v, key) != nullptr) return rtk::json::field<std::string>(v, key);
  return rtk::json::field<std::string>(v, alias);
}

rtk::Result<std::vector<std::string>> default_vec_aliased(const rtk::json::Value& v,
                                                          std::string_view key,
                                                          std::string_view alias) {
  if (rtk::json::get(v, key) != nullptr) {
    return rtk::json::field_or_default<std::vector<std::string>>(v, key);
  }
  return rtk::json::field_or_default<std::vector<std::string>>(v, alias);
}

rtk::Result<PintFile> PintFile::from_json(const rtk::json::Value& v) {
  PintFile out;
  out.name = RTK_TRY(req_string_aliased(v, "name", "path"));
  out.applied_fixers = RTK_TRY(default_vec_aliased(v, "appliedFixers", "fixers"));
  return out;
}

rtk::Result<PintOutput> PintOutput::from_json(const rtk::json::Value& v) {
  PintOutput out;
  out.files = RTK_TRY(rtk::json::field_or_default<std::vector<PintFile>>(v, "files"));
  return out;
}

}  // namespace

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = utils::php_tool_command("pint");

  const bool has_format = [&args] {
    for (const std::string& a : args) {
      if (a == "--format" || rtk::str::starts_with(a, "--format=")) return true;
    }
    return false;
  }();
  const bool is_utility_cmd = !args.empty() && (args.front() == "--version" ||
                                               args.front() == "-V" || args.front() == "--help" ||
                                               args.front() == "-h");

  if (!has_format && !is_utility_cmd) {
    cmd.arg("--format=json");
  }

  cmd.args(args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: pint {}", rtk::str::join(args, " "));
  }

  const std::string args_display = rtk::core::shell::display_args(args);
  return rtk::core::runner::run_filtered(
      std::move(cmd), "pint", args_display,
      [has_format, is_utility_cmd](std::string_view stdout_) -> std::string {
        if (has_format || is_utility_cmd) {
          return rtk::core::utils::fallback_tail(stdout_, "pint", 60);
        } else {
          return filter_pint_json(stdout_);
        }
      },
      rtk::core::runner::RunOptions::stdout_only().tee("pint"));
}

std::string filter_pint_json(std::string_view output) {
  const std::string_view trimmed = rtk::str::trim(output);
  if (trimmed.empty()) {
    return "pint: ok";
  }

  // serde_json::from_str::<PintOutput>
  rtk::Result<PintOutput> parsed =
      rtk::core::utils::from_json_str<PintOutput>(trimmed);
  if (parsed.is_err()) {
    return rtk::core::utils::fallback_tail(output, "pint (JSON parse error)", 20);
  }
  PintOutput pint = std::move(parsed).value();

  if (pint.files.empty()) {
    return "pint: ok";
  }

  const size_t total_files = pint.files.size();
  size_t total_rules = 0;
  for (const PintFile& f : pint.files) total_rules += f.applied_fixers.size();

  std::vector<PintFile> files = std::move(pint.files);
  std::stable_sort(files.begin(), files.end(), [](const PintFile& a, const PintFile& b) {
    if (b.applied_fixers.size() != a.applied_fixers.size()) {
      return b.applied_fixers.size() < a.applied_fixers.size();
    }
    return a.name < b.name;
  });

  std::string result = fmt::format("pint: {} changes in {} files\n", total_rules, total_files);

  // Resolve cwd once; short_path() used to re-syscall current_dir() per file.
  const std::optional<std::string> cwd_prefix = []() -> std::optional<std::string> {
    rtk::Result<rtk::PathBuf> dir = rtk::core::user_dirs::current_dir();
    if (dir.is_err()) return std::nullopt;
    std::optional<std::string> s = dir.value().to_str();
    if (!s) return std::nullopt;
    return fmt::format("{}/", *s);
  }();

  for (size_t i = 0; i < files.size() && i < MAX_FILES_SHOWN; ++i) {
    const PintFile& file = files[i];
    std::string_view name = file.name;
    if (cwd_prefix) {
      if (std::optional<std::string_view> stripped = rtk::str::strip_prefix(name, *cwd_prefix)) {
        name = *stripped;
      }
    }
    result += fmt::format("\n{} ({})\n", name, file.applied_fixers.size());
    for (size_t r = 0; r < file.applied_fixers.size() && r < MAX_RULES_PER_FILE; ++r) {
      result += fmt::format("  - {}\n", file.applied_fixers[r]);
    }
    if (file.applied_fixers.size() > MAX_RULES_PER_FILE) {
      result +=
          fmt::format("  ... +{} more rules\n", file.applied_fixers.size() - MAX_RULES_PER_FILE);
    }
  }

  if (files.size() > MAX_FILES_SHOWN) {
    result += fmt::format("\n... +{} more files\n", files.size() - MAX_FILES_SHOWN);
  }

  return std::string(rtk::str::trim(result));
}

}  // namespace rtk::cmds::php::pint_cmd
