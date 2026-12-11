//! Filters pip and uv package manager output.
#include "cmds/python/pip_cmd.hpp"

#include "compat/io.hpp"
#include "compat/json.hpp"
#include "core/guard.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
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
#include <vector>

namespace rtk::cmds::python::pip_cmd {

namespace {

struct Package {
  std::string name;
  std::string version;
  // #[serde(default)]
  std::optional<std::string> latest_version;

  static rtk::Result<Package> from_json(const rtk::json::Value& value) {
    Package out;
    out.name = RTK_TRY(rtk::json::field<std::string>(value, "name"));
    out.version = RTK_TRY(rtk::json::field<std::string>(value, "version"));
    out.latest_version = RTK_TRY(rtk::json::field_opt<std::string>(value, "latest_version"));
    return out;
  }
};

rtk::Result<std::tuple<std::string, std::string, int32_t>> run_list(std::string_view base_cmd,
                                                                   const std::vector<std::string>& args,
                                                                   uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command(base_cmd);

  if (base_cmd == "uv") {
    cmd.arg("pip");
  }

  cmd.arg("list").arg("--format=json");

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: {} list --format=json", detail::prog_label(base_cmd));
  }

  rtk::core::stream::CaptureResult result = RTK_TRY(
      rtk::core::stream::exec_capture(cmd).with_context(
          [&] { return fmt::format("Failed to run {} list", detail::prog_label(base_cmd)); }));

  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

  const std::string filtered =
      std::string(rtk::core::guard::never_worse(raw, detail::filter_pip_list(result.stdout)));
  rtk::io::println("{}", filtered);

  return std::make_tuple(raw, filtered, result.exit_code);
}

rtk::Result<std::tuple<std::string, std::string, int32_t>> run_outdated(
    std::string_view base_cmd, const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command(base_cmd);

  if (base_cmd == "uv") {
    cmd.arg("pip");
  }

  cmd.arg("list").arg("--outdated").arg("--format=json");

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: {} list --outdated --format=json", detail::prog_label(base_cmd));
  }

  rtk::core::stream::CaptureResult result = RTK_TRY(
      rtk::core::stream::exec_capture(cmd).with_context([&] {
        return fmt::format("Failed to run {} list --outdated", detail::prog_label(base_cmd));
      }));

  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

  const std::string filtered =
      std::string(rtk::core::guard::never_worse(raw, detail::filter_pip_outdated(result.stdout)));
  rtk::io::println("{}", filtered);

  return std::make_tuple(raw, filtered, result.exit_code);
}

rtk::Result<std::tuple<std::string, std::string, int32_t>> run_passthrough(
    std::string_view base_cmd, const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command(base_cmd);

  if (base_cmd == "uv") {
    cmd.arg("pip");
  }

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: {} {}", detail::prog_label(base_cmd), rtk::str::join(args, " "));
  }

  rtk::core::stream::CaptureResult result = RTK_TRY(
      rtk::core::stream::exec_capture(cmd).with_context([&] {
        return fmt::format("Failed to run {} {}", detail::prog_label(base_cmd),
                           rtk::str::join(args, " "));
      }));

  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

  rtk::io::print("{}", result.stdout);
  rtk::io::eprint("{}", result.stderr);

  return std::make_tuple(raw, raw, result.exit_code);
}

/// Parse `output` as pip's JSON package array.
///
/// Rust: `serde_json::from_str::<Vec<Package>>(output)`, whose error is the
/// second element of the tuple returned here.
std::pair<std::optional<std::vector<Package>>, std::string> parse_packages(
    std::string_view output) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(output);
  if (parsed.is_err()) {
    return {std::nullopt, std::move(parsed).error().to_string()};
  }
  rtk::Result<std::vector<Package>> packages =
      rtk::json::convert<std::vector<Package>>(parsed.value());
  if (packages.is_err()) {
    return {std::nullopt, std::move(packages).error().to_string()};
  }
  return {std::make_optional(std::move(packages).value()), std::string()};
}

}  // namespace

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  // The user ran `pip` — run `pip` so RTK stays transparent and reports the
  // *same* environment the bare command would. Only fall back to `uv pip` when
  // `pip` genuinely isn't on PATH (uv-only environments). Auto-substituting
  // `uv pip` unconditionally made `pip list` show uv's discovered env instead
  // of the active one — often just the 2-package base interpreter.
  const bool use_uv = !rtk::core::utils::tool_exists("pip") && rtk::core::utils::tool_exists("uv");
  const std::string_view base_cmd = use_uv ? std::string_view("uv") : std::string_view("pip");

  if (verbose > 0 && use_uv) {
    rtk::io::eprintln("pip not found — falling back to `uv pip`");
  }

  // Detect subcommand
  const std::string_view subcommand = args.empty() ? std::string_view() : args.front();

  const std::vector<std::string> rest(args.size() > 1 ? args.begin() + 1 : args.end(),
                                      args.end());

  std::tuple<std::string, std::string, int32_t> outcome;
  if (subcommand == "list") {
    outcome = RTK_TRY(run_list(base_cmd, rest, verbose));
  } else if (subcommand == "outdated") {
    outcome = RTK_TRY(run_outdated(base_cmd, rest, verbose));
  } else if (subcommand == "install" || subcommand == "uninstall" || subcommand == "show") {
    // Passthrough for write operations
    outcome = RTK_TRY(run_passthrough(base_cmd, args, verbose));
  } else {
    // Unknown subcommand: passthrough to pip/uv
    outcome = RTK_TRY(run_passthrough(base_cmd, args, verbose));
  }

  const std::string words = rtk::core::shell::display_args(args);
  timer.track(rtk::core::shell::with_args(detail::prog_label(base_cmd), words),
              rtk::core::shell::with_args("rtk pip", words), std::get<0>(outcome),
              std::get<1>(outcome));

  return std::get<2>(outcome);
}

namespace detail {

std::string_view prog_label(std::string_view base_cmd) {
  return base_cmd == "uv" ? std::string_view("uv pip") : std::string_view("pip");
}

std::string filter_pip_list(std::string_view output) {
  std::pair<std::optional<std::vector<Package>>, std::string> parsed = parse_packages(output);
  if (!parsed.first.has_value()) {
    return fmt::format("pip list (JSON parse failed: {})", parsed.second);
  }
  const std::vector<Package>& packages = *parsed.first;

  if (packages.empty()) {
    return "pip list: No packages installed";
  }

  std::string result;
  result += fmt::format("pip list: {} packages\n", packages.size());

  // Group by first letter for easier scanning
  std::map<char32_t, std::vector<const Package*>> by_letter;

  for (const Package& pkg : packages) {
    // `pkg.name.chars().next().unwrap_or('?').to_ascii_lowercase()`
    char32_t first_char = U'?';
    if (std::optional<char32_t> first = rtk::str::first_char(pkg.name)) {
      first_char = (*first >= U'A' && *first <= U'Z')
                       ? static_cast<char32_t>(*first - U'A' + U'a')
                       : *first;
    }
    by_letter[first_char].push_back(&pkg);
  }

  std::vector<char32_t> letters;
  for (const auto& [letter, pkgs] : by_letter) {
    letters.push_back(letter);
  }
  std::sort(letters.begin(), letters.end());

  // `pip list` is an inventory query — dependency audits need every package
  // visible. The compression here is structural (drop the alignment padding,
  // group by initial); the per-group cap is just a safety bound for
  // pathological environments, not a normal-case truncation.
  constexpr size_t MAX_PER_LETTER = rtk::core::truncate::CAP_INVENTORY;
  for (char32_t letter : letters) {
    const std::vector<const Package*>& pkgs = by_letter[letter];
    result += fmt::format("\n[{}]\n", rtk::str::to_uppercase(rtk::str::from_char(letter)));

    for (size_t at = 0; at < pkgs.size() && at < MAX_PER_LETTER; at++) {
      result += fmt::format("  {} ({})\n", pkgs[at]->name, pkgs[at]->version);
    }

    if (pkgs.size() > MAX_PER_LETTER) {
      result += fmt::format("  ... +{} more\n", pkgs.size() - MAX_PER_LETTER);
    }
  }

  return std::string(rtk::str::trim(result));
}

std::string filter_pip_outdated(std::string_view output) {
  std::pair<std::optional<std::vector<Package>>, std::string> parsed = parse_packages(output);
  if (!parsed.first.has_value()) {
    return fmt::format("pip outdated (JSON parse failed: {})", parsed.second);
  }
  const std::vector<Package>& packages = *parsed.first;

  if (packages.empty()) {
    return "pip outdated: All packages up to date";
  }

  std::string result;
  result += fmt::format("pip outdated: {} packages\n", packages.size());

  constexpr size_t MAX_PIP_PACKAGES = rtk::core::truncate::CAP_LIST;
  for (size_t i = 0; i < packages.size() && i < MAX_PIP_PACKAGES; i++) {
    const Package& pkg = packages[i];
    const std::string_view latest =
        pkg.latest_version.has_value() ? std::string_view(*pkg.latest_version)
                                       : std::string_view("unknown");
    result += fmt::format("{}. {} ({} → {})\n", i + 1, pkg.name, pkg.version, latest);
  }

  if (packages.size() > MAX_PIP_PACKAGES) {
    result += fmt::format("\n... +{} more packages\n", packages.size() - MAX_PIP_PACKAGES);
  }

  result += "\n[hint] Run `pip install --upgrade <package>` to update\n";

  return std::string(rtk::str::trim(result));
}

}  // namespace detail

}  // namespace rtk::cmds::python::pip_cmd
