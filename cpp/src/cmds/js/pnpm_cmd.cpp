// Port of src/cmds/js/pnpm_cmd.rs.
#include "cmds/js/pnpm_cmd.hpp"

#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/runner.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"
#include "parser/mod.hpp"

#include <fmt/format.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rtk::cmds::js::pnpm_cmd {

namespace {

/// serde's `HashMap<String, T>` from a JSON object: every member decoded, and a
/// duplicate key is an error. Rust's iteration order never reaches the output of
/// either `Pnpm*Parser` (`format_dependency_listing` keeps the order the tree
/// walk or the JSON document gave, and `TokenFormatter` walks the dependency
/// vector), so an unordered map is the faithful container.
template <typename T>
rtk::Result<std::unordered_map<std::string, T>> string_map(const rtk::json::Value& v);

struct PackageJsonListItem {
  std::optional<std::string> version;
  // `#[serde(rename = "dependencies", default)]`
  std::unordered_map<std::string, PackageJsonListItem> dependencies;
  // `#[serde(rename = "devDependencies", default)]`
  std::unordered_map<std::string, PackageJsonListItem> dev_dependencies;

  static rtk::Result<PackageJsonListItem> from_json(const rtk::json::Value& v) {
    PackageJsonListItem out;
    out.version = RTK_TRY(rtk::json::field_opt<std::string>(v, "version"));
    out.dependencies = RTK_TRY(string_map<PackageJsonListItem>(
        RTK_TRY(rtk::json::field_or_default(v, "dependencies", rtk::json::Value::object()))));
    out.dev_dependencies = RTK_TRY(string_map<PackageJsonListItem>(
        RTK_TRY(rtk::json::field_or_default(v, "devDependencies", rtk::json::Value::object()))));
    return out;
  }
};

/// pnpm list JSON output structure
struct PnpmListOutput {
  std::string name;
  PackageJsonListItem package;  // `#[serde(flatten)]`

  // `#[serde(flatten)]` hands the whole object to the flattened struct's own
  // visitors: serde's FlatMapDeserializer forwards every key, and the keys the
  // inner struct does not name are ignored by it, as they are here.
  static rtk::Result<PnpmListOutput> from_json(const rtk::json::Value& v) {
    PnpmListOutput out;
    out.name = RTK_TRY(rtk::json::field<std::string>(v, "name"));
    out.package = RTK_TRY(PackageJsonListItem::from_json(v));
    return out;
  }
};

struct PnpmOutdatedPackage {
  std::string current;
  std::string latest;
  std::optional<std::string> wanted;
  // `#[serde(rename = "dependencyType", default)]`
  std::string dependency_type;

  static rtk::Result<PnpmOutdatedPackage> from_json(const rtk::json::Value& v) {
    PnpmOutdatedPackage out;
    out.current = RTK_TRY(rtk::json::field<std::string>(v, "current"));
    out.latest = RTK_TRY(rtk::json::field<std::string>(v, "latest"));
    out.wanted = RTK_TRY(rtk::json::field_opt<std::string>(v, "wanted"));
    out.dependency_type = RTK_TRY(rtk::json::field_or_default<std::string>(v, "dependencyType"));
    return out;
  }
};

/// pnpm outdated JSON output structure
struct PnpmOutdatedOutput {
  std::unordered_map<std::string, PnpmOutdatedPackage> packages;  // `#[serde(flatten)]`

  static rtk::Result<PnpmOutdatedOutput> from_json(const rtk::json::Value& v) {
    PnpmOutdatedOutput out;
    out.packages = RTK_TRY(string_map<PnpmOutdatedPackage>(v));
    return out;
  }
};

template <typename T>
rtk::Result<std::unordered_map<std::string, T>> string_map(const rtk::json::Value& v) {
  const rtk::json::Value::object_t* object = rtk::json::as_object(v);
  if (object == nullptr) {
    return rtk::Err(rtk::Error::msg("invalid type: expected a map"));
  }
  std::unordered_map<std::string, T> out;
  for (const auto& [key, member] : *object) {
    out.insert_or_assign(key, RTK_TRY(T::from_json(member)));
  }
  return out;
}

/// Recursively collect dependencies from pnpm package tree
void collect_dependencies(std::string_view name, const PackageJsonListItem& pkg, bool is_dev,
                          std::vector<rtk::parser::Dependency>& deps, size_t& count) {
  if (pkg.version) {
    deps.push_back(rtk::parser::Dependency{std::string(name), *pkg.version, std::nullopt,
                                           std::nullopt, is_dev});
    count += 1;
  }

  for (const auto& [dep_name, dep_pkg] : pkg.dependencies) {
    collect_dependencies(dep_name, dep_pkg, is_dev, deps, count);
  }

  for (const auto& [dep_name, dep_pkg] : pkg.dev_dependencies) {
    collect_dependencies(dep_name, dep_pkg, true, deps, count);
  }
}

/// Tier 2: Extract outdated info from text output
std::optional<rtk::parser::DependencyState> extract_outdated_text(std::string_view output) {
  std::vector<rtk::parser::Dependency> dependencies;
  size_t outdated_count = 0;

  for (std::string_view line : rtk::str::lines(output)) {
    // Skip box-drawing, headers, legend
    if (rtk::str::contains(line, U'│') || rtk::str::contains(line, U'├') ||
        rtk::str::contains(line, U'└') || rtk::str::contains(line, U'─') ||
        rtk::str::starts_with(line, "Legend:") || rtk::str::starts_with(line, "Package") ||
        rtk::str::trim(line).empty()) {
      continue;
    }

    // Parse lines: "package  current  wanted  latest"
    std::vector<std::string_view> parts = rtk::str::split_whitespace(line);
    if (parts.size() >= 4) {
      std::string_view name = parts[0];
      std::string_view current = parts[1];
      std::string_view latest = parts[3];

      if (current != latest) {
        outdated_count += 1;
      }

      dependencies.push_back(rtk::parser::Dependency{
          std::string(name), std::string(current),
          std::optional<std::string>(std::string(latest)),
          parts.size() > 2 ? std::optional<std::string>(std::string(parts[2])) : std::nullopt,
          false});
    }
  }

  if (!dependencies.empty()) {
    return rtk::parser::DependencyState{dependencies.size(), outdated_count,
                                        std::move(dependencies)};
  }
  return std::nullopt;
}

/// Filter pnpm install output - remove progress bars, keep summary
std::string filter_pnpm_install(std::string_view output) {
  std::vector<std::string> result;
  bool saw_progress = false;

  for (std::string_view line : rtk::str::lines(output)) {
    // Skip progress bars
    if (rtk::str::contains(line, "Progress") || rtk::str::contains(line, U'│') ||
        rtk::str::contains(line, U'%')) {
      saw_progress = true;
      continue;
    }

    if (saw_progress && rtk::str::trim(line).empty()) {
      continue;
    }

    // Keep error lines
    if (rtk::str::contains(line, "ERR") || rtk::str::contains(line, "error") ||
        rtk::str::contains(line, "ERROR")) {
      result.push_back(std::string(line));
      continue;
    }

    // Keep summary lines
    if (rtk::str::contains(line, "packages in") || rtk::str::contains(line, "dependencies") ||
        rtk::str::starts_with(line, '+') || rtk::str::starts_with(line, '-')) {
      result.push_back(std::string(rtk::str::trim(line)));
    }
  }

  if (result.empty()) {
    return "ok";
  }
  return rtk::str::join(result, "\n");
}

/// Print the output of a failed pnpm run.
///
/// stderr alone is enough when pnpm wrote there. When it is empty, the reason
/// is on stdout (pnpm 9/10 install errors, or a wrapper that refuses the
/// command), so show stdout, filtered when a filter is given. A filter that
/// keeps nothing must not hide the failure, so fall back to the raw stdout.
/// The filter only removes lines, so it cannot make the output longer.
void print_failure(const rtk::core::stream::CaptureResult& result,
                   std::optional<std::function<std::string(std::string_view)>> filter) {
  if (!rtk::str::trim(result.stderr).empty()) {
    rtk::io::eprint("{}", result.stderr);
    return;
  }
  std::string shown;
  if (filter) {
    std::string filtered = (*filter)(result.stdout);
    if (rtk::str::trim(filtered).empty()) {
      shown = result.stdout;
    } else {
      shown = std::move(filtered);
    }
  } else {
    shown = result.stdout;
  }
  rtk::io::print("{}", shown);
  if (!rtk::str::ends_with(shown, '\n') && !shown.empty()) {
    rtk::io::println();
  }
}

/// Push a kept line, collapsing the blank lines left around dropped ones.
void keep_line(std::vector<std::string_view>& result, std::string_view line) {
  if (rtk::str::trim(line).empty() &&
      (result.empty() || rtk::str::trim(result.back()).empty())) {
    return;
  }
  result.push_back(line);
}

rtk::Result<int32_t> run_list(size_t depth, const std::vector<std::string>& args,
                              uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::Command cmd = rtk::core::utils::resolved_command("pnpm");
  cmd.arg("list");
  cmd.arg(fmt::format("--depth={}", depth));
  cmd.arg("--json");

  for (const auto& arg : args) {
    cmd.arg(arg);
  }

  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run pnpm list"));

  if (!result.success()) {
    // pnpm itself reports list errors on stderr; stdout only carries the
    // reason when a wrapper in front of pnpm refuses the command (#4858).
    print_failure(result, std::nullopt);
    return result.exit_code;
  }

  std::string combined = result.combined();

  bool is_filtered = false;
  for (const auto& a : args) {
    if (a == "--prod" || a == "-P" || a == "--dev" || a == "-D") {
      is_filtered = true;
    }
  }

  rtk::parser::ParseResult<rtk::parser::DependencyState> parse_result =
      PnpmListParser::parse(result.stdout);
  uint8_t tier = parse_result.tier();

  std::string filtered;
  if (const auto* full = parse_result.full()) {
    if (verbose > 0) {
      rtk::io::eprintln("pnpm list (Tier 1: Full JSON parse)");
    }
    filtered = detail::format_dependency_listing(full->data, !is_filtered);
  } else if (const auto* degraded = parse_result.degraded()) {
    if (verbose > 0) {
      rtk::parser::emit_degradation_warning("pnpm list", rtk::str::join(degraded->warnings, ", "));
    }
    filtered = detail::format_dependency_listing(degraded->data, !is_filtered);
  } else {
    rtk::parser::emit_passthrough_warning("pnpm list", "All parsing tiers failed");
    // Build from the combined stdout+stderr, not the parser's
    // stdout-only truncated output — otherwise a stderr-only warning
    // (e.g. a registry notice) on an otherwise-empty stdout produces
    // no visible output at all.
    filtered = rtk::parser::truncate_passthrough(combined);
  }

  std::string cmd_label = fmt::format("pnpm list --depth={}", depth);
  if (tier == 3) {
    // Tier 3 is a genuine parse failure: guard/display against the
    // combined stdout+stderr this arm recovered from, and record it as
    // a failure — not token savings — instead of feeding it into the
    // savings timer.
    std::string shown = std::string(rtk::core::guard::never_worse(combined, filtered));
    rtk::io::println("{}", shown);
    rtk::core::tracking::record_parse_failure_silent(
        cmd_label, "All parsing tiers failed", !rtk::str::trim(shown).empty());
    timer.track_passthrough(cmd_label, rtk::core::tracking::passthrough_label(cmd_label));
  } else {
    // Tiers 1/2 are unaffected by the passthrough fix: keep guarding
    // and tracking against stdout alone, as before, so a stderr-only
    // warning alongside a successful parse doesn't inflate the
    // reported savings ratio.
    std::string shown = std::string(rtk::core::guard::never_worse(result.stdout, filtered));
    rtk::io::println("{}", shown);
    timer.track(cmd_label, fmt::format("rtk pnpm list --depth={}", depth), result.stdout, shown);
  }

  return 0;
}

rtk::Result<int32_t> run_outdated(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::Command cmd = rtk::core::utils::resolved_command("pnpm");
  cmd.arg("outdated");
  cmd.arg("--format");
  cmd.arg("json");

  for (const auto& arg : args) {
    cmd.arg(arg);
  }

  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run pnpm outdated"));
  std::string combined = result.combined();

  // Parse output using PnpmOutdatedParser
  rtk::parser::ParseResult<rtk::parser::DependencyState> parse_result =
      PnpmOutdatedParser::parse(result.stdout);
  uint8_t tier = parse_result.tier();
  rtk::parser::FormatMode mode = rtk::parser::from_verbosity(verbose);

  std::string filtered;
  if (const auto* full = parse_result.full()) {
    if (verbose > 0) {
      rtk::io::eprintln("pnpm outdated (Tier 1: Full JSON parse)");
    }
    filtered = full->data.format(mode);
  } else if (const auto* degraded = parse_result.degraded()) {
    if (verbose > 0) {
      rtk::parser::emit_degradation_warning("pnpm outdated",
                                            rtk::str::join(degraded->warnings, ", "));
    }
    filtered = degraded->data.format(mode);
  } else {
    rtk::parser::emit_passthrough_warning("pnpm outdated", "All parsing tiers failed");
    // Build from the combined stdout+stderr, not the parser's
    // stdout-only truncated output — otherwise a real error reported
    // only on stderr (with malformed/empty JSON on stdout) is lost.
    filtered = rtk::parser::truncate_passthrough(combined);
  }

  std::string display =
      rtk::str::trim(filtered).empty() ? std::string("All packages up-to-date") : filtered;
  std::string shown = std::string(rtk::core::guard::never_worse(combined, display));
  rtk::io::println("{}", shown);

  if (tier == 3) {
    // Tier 3 is a genuine parse failure, not token savings — record it
    // as such instead of feeding it into the savings timer.
    rtk::core::tracking::record_parse_failure_silent(
        "pnpm outdated", "All parsing tiers failed", !rtk::str::trim(shown).empty());
    timer.track_passthrough("pnpm outdated",
                            rtk::core::tracking::passthrough_label("pnpm outdated"));
  } else {
    timer.track("pnpm outdated", "rtk pnpm outdated", combined, shown);
  }

  return 0;
}

rtk::Result<int32_t> run_install(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::Command cmd = rtk::core::utils::resolved_command("pnpm");
  cmd.arg("install");

  for (const auto& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("pnpm install running...");
  }

  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run pnpm install"));

  if (!result.success()) {
    print_failure(result, detail::filter_pnpm_failure);
    return result.exit_code;
  }

  std::string combined = result.combined();
  std::string filtered = filter_pnpm_install(combined);

  std::string shown = std::string(rtk::core::guard::never_worse(combined, filtered));
  rtk::io::println("{}", shown);

  timer.track("pnpm install", "rtk pnpm install", combined, shown);

  return 0;
}

}  // namespace

rtk::parser::ParseResult<PnpmListParser::Output> PnpmListParser::parse(std::string_view input) {
  // Tier 1: Try JSON parsing
  rtk::Result<std::vector<PnpmListOutput>> json_result =
      rtk::json::from_str(input).and_then([](const rtk::json::Value& document)
                                              -> rtk::Result<std::vector<PnpmListOutput>> {
        return rtk::json::convert<std::vector<PnpmListOutput>>(document);
      });
  if (json_result.is_ok()) {
    std::vector<PnpmListOutput> json = std::move(json_result).unwrap();
    std::vector<rtk::parser::Dependency> dependencies;
    size_t total_count = 0;

    for (const auto& pkg : json) {
      collect_dependencies(pkg.name, pkg.package, false, dependencies, total_count);
    }

    rtk::parser::DependencyState result{
        total_count,
        0,  // list doesn't provide outdated info
        std::move(dependencies)};

    return rtk::parser::Full<rtk::parser::DependencyState>{std::move(result)};
  }

  // Tier 2: Try text extraction
  if (std::optional<rtk::parser::DependencyState> result = detail::extract_list_text(input)) {
    return rtk::parser::Degraded<rtk::parser::DependencyState>{
        std::move(*result),
        {fmt::format("JSON parse failed: {}", std::move(json_result).error().to_string())}};
  }

  // Tier 3: Passthrough
  return rtk::parser::Passthrough{rtk::parser::truncate_passthrough(input)};
}

rtk::parser::ParseResult<PnpmOutdatedParser::Output> PnpmOutdatedParser::parse(
    std::string_view input) {
  // Tier 1: Try JSON parsing
  rtk::Result<PnpmOutdatedOutput> json_result =
      rtk::json::from_str(input).and_then(PnpmOutdatedOutput::from_json);
  if (json_result.is_ok()) {
    PnpmOutdatedOutput json = std::move(json_result).unwrap();
    std::vector<rtk::parser::Dependency> dependencies;
    size_t outdated_count = 0;

    for (const auto& [name, pkg] : json.packages) {
      if (pkg.current != pkg.latest) {
        outdated_count += 1;
      }

      dependencies.push_back(rtk::parser::Dependency{
          name, pkg.current, std::optional<std::string>(pkg.latest), pkg.wanted,
          pkg.dependency_type == "devDependencies"});
    }

    rtk::parser::DependencyState result{dependencies.size(), outdated_count,
                                        std::move(dependencies)};

    return rtk::parser::Full<rtk::parser::DependencyState>{std::move(result)};
  }

  // Tier 2: Try text extraction
  if (std::optional<rtk::parser::DependencyState> result = extract_outdated_text(input)) {
    return rtk::parser::Degraded<rtk::parser::DependencyState>{
        std::move(*result),
        {fmt::format("JSON parse failed: {}", std::move(json_result).error().to_string())}};
  }

  // Tier 3: Passthrough
  return rtk::parser::Passthrough{rtk::parser::truncate_passthrough(input)};
}

namespace detail {

std::optional<rtk::parser::DependencyState> extract_list_text(std::string_view output) {
  std::vector<rtk::parser::Dependency> dependencies;
  size_t count = 0;
  bool is_dev = false;

  for (std::string_view line : rtk::str::lines(output)) {
    std::string_view trimmed = rtk::str::trim(line);

    if (trimmed == "devDependencies:") {
      is_dev = true;
      continue;
    }
    if (trimmed == "dependencies:") {
      is_dev = false;
      continue;
    }

    // Skip box-drawing and metadata
    if (rtk::str::contains(line, U'│') || rtk::str::contains(line, U'├') ||
        rtk::str::contains(line, U'└') || rtk::str::contains(line, "Legend:") || trimmed.empty()) {
      continue;
    }

    // Parse lines like: "package@1.2.3"
    std::vector<std::string_view> parts = rtk::str::split_whitespace(trimmed);
    if (!parts.empty()) {
      std::string_view pkg_str = parts[0];
      if (std::optional<size_t> at_pos = rtk::str::rfind(pkg_str, U'@')) {
        std::string_view name = rtk::str::slice(pkg_str, 0, *at_pos);
        std::string_view version = rtk::str::slice(pkg_str, *at_pos + 1);
        if (!name.empty() && !version.empty()) {
          dependencies.push_back(rtk::parser::Dependency{std::string(name), std::string(version),
                                                        std::nullopt, std::nullopt, is_dev});
          count += 1;
        }
      }
    }
  }

  if (count > 0) {
    return rtk::parser::DependencyState{count, 0, std::move(dependencies)};
  }
  return std::nullopt;
}

std::string format_dependency_listing(const rtk::parser::DependencyState& state, bool cap) {
  std::vector<const rtk::parser::Dependency*> prod;
  std::vector<const rtk::parser::Dependency*> dev;
  for (const auto& d : state.dependencies) {
    if (!d.dev_dependency) {
      prod.push_back(&d);
    } else {
      dev.push_back(&d);
    }
  }
  size_t total = state.total_packages > state.dependencies.size() ? state.total_packages
                                                                 : state.dependencies.size();

  std::vector<std::string> lines;
  lines.push_back(fmt::format("{} packages ({} prod / {} dev)", total, prod.size(), dev.size()));

  if (!prod.empty()) {
    lines.push_back("[prod]");
    size_t shown = cap ? (prod.size() < MAX_LISTING ? prod.size() : MAX_LISTING) : prod.size();
    for (size_t i = 0; i < shown; ++i) {
      lines.push_back(fmt::format("  {} {}", prod[i]->name, prod[i]->current_version));
    }
    if (cap && prod.size() > MAX_LISTING) {
      lines.push_back(fmt::format("  … +{} more", prod.size() - MAX_LISTING));
      std::vector<std::string> all_prod;
      all_prod.reserve(prod.size());
      for (const auto* dep : prod) {
        all_prod.push_back(fmt::format("  {} {}", dep->name, dep->current_version));
      }
      if (std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
              rtk::str::join(all_prod, "\n"), "pnpm-prod", MAX_LISTING + 1)) {
        lines.push_back(fmt::format("  {}", *hint));
      }
    }
  }

  if (!dev.empty()) {
    lines.push_back("[dev]");
    size_t shown = cap ? (dev.size() < MAX_LISTING ? dev.size() : MAX_LISTING) : dev.size();
    for (size_t i = 0; i < shown; ++i) {
      lines.push_back(fmt::format("  {} {}", dev[i]->name, dev[i]->current_version));
    }
    if (cap && dev.size() > MAX_LISTING) {
      lines.push_back(fmt::format("  … +{} more", dev.size() - MAX_LISTING));
      std::vector<std::string> all_dev;
      all_dev.reserve(dev.size());
      for (const auto* dep : dev) {
        all_dev.push_back(fmt::format("  {} {}", dep->name, dep->current_version));
      }
      if (std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
              rtk::str::join(all_dev, "\n"), "pnpm-dev", MAX_LISTING + 1)) {
        lines.push_back(fmt::format("  {}", *hint));
      }
    }
  }

  return rtk::str::join(lines, "\n");
}

std::string filter_pnpm_failure(std::string_view output) {
  std::vector<std::string_view> result;
  // A `╭ … ╰` frame is held until it closes: it is dropped only when it is
  // pnpm's update notifier, any other frame is kept as is.
  std::optional<std::vector<std::string_view>> frame;

  for (std::string_view line : rtk::str::lines(output)) {
    std::string_view trimmed = rtk::str::trim(line);
    if (frame) {
      frame->push_back(line);
      if (rtk::str::starts_with(trimmed, U'╰')) {
        std::vector<std::string_view> rows = std::move(*frame);
        frame.reset();
        bool is_notifier = false;
        for (std::string_view row : rows) {
          if (rtk::str::contains(row, "Update available")) is_notifier = true;
        }
        if (!is_notifier) {
          for (std::string_view row : rows) keep_line(result, row);
        }
      }
      continue;
    }
    if (rtk::str::starts_with(trimmed, U'╭')) {
      frame = std::vector<std::string_view>{line};
      continue;
    }
    // "Progress: …", or "../.. | Progress: …" in a workspace
    bool is_progress =
        rtk::str::starts_with(trimmed, "Progress:") || rtk::str::contains(trimmed, "| Progress:");
    bool is_bar = !trimmed.empty();
    for (char32_t c : rtk::str::chars(trimmed)) {
      if (c != U'+' && c != U'-') {
        is_bar = false;
        break;
      }
    }
    if (is_progress || is_bar) {
      continue;
    }
    keep_line(result, line);
  }
  // A frame that never closed is not a notifier we recognise: keep it.
  if (frame) {
    for (std::string_view row : *frame) keep_line(result, row);
  }

  while (!result.empty() && rtk::str::trim(result.back()).empty()) {
    result.pop_back();
  }
  return rtk::str::join(result, "\n");
}

}  // namespace detail

rtk::Result<int32_t> run(const PnpmCommand& cmd, const std::vector<std::string>& args,
                         uint8_t verbose) {
  if (const auto* list = std::get_if<PnpmCommand::List>(&cmd.value())) {
    return run_list(list->depth, args, verbose);
  }
  if (std::get_if<PnpmCommand::Outdated>(&cmd.value()) != nullptr) {
    return run_outdated(args, verbose);
  }
  // PnpmCommand::Install
  return run_install(args, verbose);
}

rtk::Result<int32_t> run_passthrough(const std::vector<std::string>& args, uint8_t verbose) {
  return rtk::core::runner::run_passthrough("pnpm", args, verbose);
}

}  // namespace rtk::cmds::js::pnpm_cmd
