//! Filters Next.js build output down to route metrics and bundle sizes.
#include "cmds/js/next_cmd.hpp"

#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"
#include "text/lib.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rtk::cmds::js::next_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  // Try next directly first, fallback to npx if not found
  const bool next_exists = rtk::core::utils::tool_exists("next");

  rtk::Command cmd = [&] {
    if (next_exists) {
      return rtk::core::utils::resolved_command("next");
    } else {
      rtk::Command c = rtk::core::utils::resolved_command("npx");
      c.arg("next");
      return c;
    }
  }();

  cmd.arg("build");

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    const std::string_view tool = next_exists ? "next" : "npx next";
    rtk::io::eprintln("Running: {} build", tool);
  }

  return rtk::core::runner::run_filtered(std::move(cmd), "next build",
                                         rtk::core::shell::display_args(args),
                                         detail::filter_next_build,
                                         rtk::core::runner::RunOptions{});
}

namespace detail {

std::string filter_next_build(std::string_view output) {
  // Bundle size pattern
  // `static BUNDLE_PATTERN: LazyLock<Regex>` — a function-local static.
  static const rtk::Regex bundle_pattern(
      R"(^[○●◐λ✓]\s+([\w/\-\.]+)\s+(\d+(?:\.\d+)?)\s*(kB|B)\s+(\d+(?:\.\d+)?)\s*(kB|B))");

  int32_t routes_static = 0;
  int32_t routes_dynamic = 0;
  int32_t routes_total = 0;
  std::vector<std::tuple<std::string, double, std::optional<double>>> bundles;
  int32_t warnings = 0;
  int32_t errors = 0;
  std::string build_time;

  // Strip ANSI codes
  const std::string clean_output = rtk::core::utils::strip_ansi(output);

  for (std::string_view line : rtk::str::lines(clean_output)) {
    // Count route types by symbol
    if (rtk::str::starts_with(line, "○")) {
      routes_static += 1;
      routes_total += 1;
    } else if (rtk::str::starts_with(line, "●") || rtk::str::starts_with(line, "◐")) {
      routes_dynamic += 1;
      routes_total += 1;
    } else if (rtk::str::starts_with(line, "λ")) {
      routes_total += 1;
    }

    // Extract bundle information (route + size + total size)
    if (std::optional<rtk::Captures> caps = bundle_pattern.captures(line)) {
      const std::string route((*caps)[1]);
      const double size = rtk::str::parse<double>((*caps)[2]).value_or(0.0);
      const double total = rtk::str::parse<double>((*caps)[4]).value_or(0.0);

      // Calculate percentage increase if both sizes present
      std::optional<double> pct_change;
      if (total > 0.0) {
        pct_change = ((total - size) / size) * 100.0;
      } else {
        pct_change = std::nullopt;
      }

      bundles.emplace_back(route, total, pct_change);
    }

    // Count warnings and errors
    if (rtk::str::contains(rtk::str::to_lowercase(line), "warning")) {
      warnings += 1;
    }
    if (rtk::str::contains(rtk::str::to_lowercase(line), "error") &&
        !rtk::str::contains(line, "0 error")) {
      errors += 1;
    }

    // Extract build time
    if (rtk::str::contains(line, "Compiled") || rtk::str::contains(line, "in")) {
      if (std::optional<std::string> time_match = extract_time(line)) {
        build_time = *time_match;
      }
    }
  }

  // Detect if build was skipped (already built)
  const bool already_built =
      rtk::str::contains(clean_output, "already optimized") ||
      rtk::str::contains(clean_output, "Cache") ||
      (routes_total == 0 && rtk::str::contains(clean_output, "Ready"));

  // Build filtered output
  std::string result;
  result += "Next.js Build\n";

  if (already_built && routes_total == 0) {
    result += "Already built (using cache)\n\n";
  } else if (routes_total > 0) {
    result += fmt::format("{} routes ({} static, {} dynamic)\n\n", routes_total, routes_static,
                          routes_dynamic);
  }

  if (!bundles.empty()) {
    result += "Bundles:\n";

    // Sort by size (descending) and show top 10
    std::stable_sort(bundles.begin(), bundles.end(), [](const auto& a, const auto& b) {
      // `b.1.partial_cmp(&a.1).unwrap_or(Ordering::Equal)`
      const double x = std::get<1>(b);
      const double y = std::get<1>(a);
      return x < y;
    });

    const size_t MAX_BUNDLES = rtk::core::truncate::CAP_WARNINGS;
    for (size_t i = 0; i < bundles.size() && i < MAX_BUNDLES; ++i) {
      const std::string& route = std::get<0>(bundles[i]);
      const double size = std::get<1>(bundles[i]);
      const std::optional<double> pct_change = std::get<2>(bundles[i]);
      std::string warning_marker;
      if (pct_change) {
        const double pct = *pct_change;
        if (pct > 10.0) {
          warning_marker = fmt::format(" [warn] (+{:.0f}%)", pct);
        } else {
          warning_marker.clear();
        }
      } else {
        warning_marker.clear();
      }

      // `{:<30}` pads by characters in Rust and by display width in {fmt}, so
      // the padding is `rtk::str::pad_left_align`'s and the spec only lines up.
      result += fmt::format("  {} {:>6.0f} kB{}\n",
                            rtk::str::pad_left_align(rtk::text::truncate(route, 30), 30), size,
                            warning_marker);
    }

    if (bundles.size() > MAX_BUNDLES) {
      result += fmt::format("\n  ... +{} more routes\n", bundles.size() - MAX_BUNDLES);
    }

    result.push_back('\n');
  }

  // Show build time and status
  if (!build_time.empty()) {
    result += fmt::format("Time: {} | ", build_time);
  }

  result += fmt::format("Errors: {} | Warnings: {}\n", errors, warnings);

  return std::string(rtk::str::trim(result));
}

std::optional<std::string> extract_time(std::string_view line) {
  static const rtk::Regex time_re(R"((\d+(?:\.\d+)?)\s*(s|ms))");

  std::optional<rtk::Captures> caps = time_re.captures(line);
  if (caps) {
    return fmt::format("{}{}", (*caps)[1], (*caps)[2]);
  }
  return std::nullopt;
}

}  // namespace detail

}  // namespace rtk::cmds::js::next_cmd
