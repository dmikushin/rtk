// Token-efficient formatting trait for canonical types
//
// `join("\n")` on a `Vec<String>` is `rtk::str::join`, whose signature is
// `join(const Range&, sv)`; `lines()` is `rtk::str::lines` (Rust's rules: one
// trailing "\r" dropped per line, no final empty piece).
#include "parser/formatter.hpp"

#include <fmt/format.h>

#include <optional>
#include <string>
#include <vector>

#include "compat/str.hpp"
#include "core/truncate.hpp"
#include "parser/types.hpp"

namespace rtk::parser::formatter {

FormatMode from_verbosity(uint8_t verbosity) {
  switch (verbosity) {
    case 0:
      return FormatMode::Compact;
    case 1:
      return FormatMode::Verbose;
    default:
      return FormatMode::Ultra;
  }
}

}  // namespace rtk::parser::types

namespace rtk::parser::types {

namespace {

const size_t MAX_DEPS_LISTING = rtk::core::truncate::CAP_INVENTORY;

}  // namespace

// impl TokenFormatter for TestResult
std::string TestResult::format_compact() const {
  // Always surface skipped/pending tests — hiding them lets coverage gaps
  // (test.skip / it.skip / xfail) accumulate invisibly.
  std::string summary = fmt::format("PASS ({}) FAIL ({})", passed, failed);
  if (skipped > 0) {
    summary += fmt::format(" skipped ({})", skipped);
  }
  std::vector<std::string> lines = {summary};

  if (!failures.empty()) {
    lines.push_back(std::string());
    for (size_t idx = 0; idx < failures.size() && idx < 5; idx++) {
      const TestFailure& failure = failures[idx];
      lines.push_back(fmt::format("{}. {}", idx + 1, failure.test_name));
      for (std::string_view line : rtk::str::lines(failure.error_message)) {
        lines.push_back(fmt::format("   {}", line));
      }
    }

    if (failures.size() > 5) {
      lines.push_back(fmt::format("\n... +{} more failures", failures.size() - 5));
    }
  }

  if (duration_ms) {
    lines.push_back(fmt::format("\nTime: {}ms", *duration_ms));
  }

  return rtk::str::join(lines, "\n");
}

std::string TestResult::format_verbose() const {
  std::vector<std::string> lines = {fmt::format(
      "Tests: {} passed, {} failed, {} skipped (total: {})", passed, failed, skipped, total)};

  if (!failures.empty()) {
    lines.push_back("\nFailures:");
    for (size_t idx = 0; idx < failures.size(); idx++) {
      const TestFailure& failure = failures[idx];
      lines.push_back(fmt::format("\n{}. {} ({})", idx + 1, failure.test_name, failure.file_path));
      lines.push_back(fmt::format("   {}", failure.error_message));
      if (failure.stack_trace) {
        std::vector<std::string_view> stack_lines = rtk::str::lines(*failure.stack_trace);
        if (stack_lines.size() > 3) stack_lines.resize(3);
        std::string stack_preview = rtk::str::join(stack_lines, "\n   ");
        lines.push_back(fmt::format("   {}", stack_preview));
      }
    }
  }

  if (duration_ms) {
    lines.push_back(fmt::format("\nDuration: {}ms", *duration_ms));
  }

  return rtk::str::join(lines, "\n");
}

std::string TestResult::format_ultra() const {
  return fmt::format("[ok]{} [x]{} [skip]{} ({}ms)", passed, failed, skipped,
                     duration_ms.value_or(0));
}

// impl TokenFormatter for DependencyState
std::string DependencyState::format_compact() const {
  // A plain package listing (`pnpm list` / `npm ls`) carries no upgrade
  // info — every dep has `latest_version == None`. Reporting "All packages
  // up-to-date" there is a false positive that hides the entire list, so
  // we render the actual packages instead.
  bool is_listing = outdated_count == 0 && !dependencies.empty();
  for (const Dependency& d : dependencies) {
    if (d.latest_version) {
      is_listing = false;
      break;
    }
  }
  if (is_listing) {
    size_t total = total_packages > dependencies.size() ? total_packages : dependencies.size();
    std::vector<std::string> lines = {fmt::format("{} packages", total)};
    for (size_t i = 0; i < dependencies.size() && i < MAX_DEPS_LISTING; i++) {
      const Dependency& dep = dependencies[i];
      std::string_view dev = dep.dev_dependency ? " (dev)" : "";
      lines.push_back(fmt::format("  {} {}{}", dep.name, dep.current_version, dev));
    }
    if (dependencies.size() > MAX_DEPS_LISTING) {
      lines.push_back(fmt::format("  ... +{} more", dependencies.size() - MAX_DEPS_LISTING));
    }
    return rtk::str::join(lines, "\n");
  }

  if (outdated_count == 0) {
    return "All packages up-to-date";
  }

  std::vector<std::string> lines = {
      fmt::format("{} outdated packages (of {})", outdated_count, total_packages)};

  for (size_t i = 0; i < dependencies.size() && i < 10; i++) {
    const Dependency& dep = dependencies[i];
    if (dep.latest_version && dep.current_version != *dep.latest_version) {
      lines.push_back(fmt::format("{}: {} → {}", dep.name, dep.current_version, *dep.latest_version));
    }
  }

  if (outdated_count > 10) {
    lines.push_back(fmt::format("\n... +{} more", outdated_count - 10));
  }

  return rtk::str::join(lines, "\n");
}

std::string DependencyState::format_verbose() const {
  std::vector<std::string> lines = {
      fmt::format("Total packages: {} ({} outdated)", total_packages, outdated_count)};

  if (outdated_count > 0) {
    lines.push_back("\nOutdated packages:");
    for (const Dependency& dep : dependencies) {
      if (dep.latest_version && dep.current_version != *dep.latest_version) {
        std::string_view dev_marker = dep.dev_dependency ? " (dev)" : "";
        lines.push_back(
            fmt::format("  {}: {} → {}{}", dep.name, dep.current_version, *dep.latest_version, dev_marker));
        if (dep.wanted_version && *dep.wanted_version != *dep.latest_version) {
          lines.push_back(fmt::format("    (wanted: {})", *dep.wanted_version));
        }
      }
    }
  }

  return rtk::str::join(lines, "\n");
}

std::string DependencyState::format_ultra() const {
  return fmt::format("pkg:{} ^{}", total_packages, outdated_count);
}

}  // namespace rtk::parser::types
