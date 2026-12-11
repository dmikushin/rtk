// tree command - proxy to native tree with token-optimized output
//
// This module proxies to the native `tree` command and filters the output
// to reduce token usage while preserving structure visibility.
//
// Token optimization: automatically excludes noise directories via -I pattern
// unless -a flag is present (respecting user intent).
#include "cmds/system/tree.hpp"

#include "cmds/system/constants.hpp"
#include "compat/io.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::system::tree {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  if (!rtk::core::utils::tool_exists("tree")) {
    // Rust's `\` at end of line strips the next line's leading whitespace
    // entirely, so these continuations carry no indentation at all.
    RTK_BAIL(
        "tree command not found. Install it first:\n"
        "- macOS: brew install tree\n"
        "- Ubuntu/Debian: sudo apt install tree\n"
        "- Fedora/RHEL: sudo dnf install tree\n"
        "- Arch: sudo pacman -S tree");
  }

  rtk::Command cmd = rtk::core::utils::resolved_command("tree");

  const bool show_all =
      std::any_of(args.begin(), args.end(), [](const std::string& a) {
        return a == "-a" || a == "--all";
      });
  const bool has_ignore =
      std::any_of(args.begin(), args.end(), [](const std::string& a) {
        return a == "-I" || rtk::str::starts_with(a, "--ignore=");
      });

  if (!show_all && !has_ignore) {
    const std::string ignore_pattern = rtk::str::join(constants::NOISE_DIRS, "|");
    cmd.arg("-I").arg(ignore_pattern);
  }

  rtk::core::utils::child_args(cmd, args);

  return rtk::core::runner::run_filtered(
      std::move(cmd), "tree", rtk::core::shell::display_args(args),
      [verbose](std::string_view raw) {
        const std::string filtered = detail::filter_tree_output(raw);
        if (verbose > 0) {
          rtk::io::eprintln(
              "Lines: {} → {} ({}% reduction)", rtk::str::lines(raw).size(),
              rtk::str::lines(filtered).size(),
              rtk::str::lines(raw).size() > 0
                  ? size_t{100} - (rtk::str::lines(filtered).size() * 100 /
                                   rtk::str::lines(raw).size())
                  : size_t{0});
        }
        return filtered;
      },
      rtk::core::runner::RunOptions::stdout_only()
          .early_exit_on_failure()
          .no_trailing_newline());
}

namespace detail {

std::string filter_tree_output(std::string_view raw) {
  const std::vector<std::string_view> lines = rtk::str::lines(raw);

  if (lines.empty()) {
    return "\n";
  }

  std::vector<std::string_view> filtered_lines;

  for (std::string_view line : lines) {
    // Skip the final summary line (e.g., "5 directories, 23 files")
    if (rtk::str::contains(line, "director") && rtk::str::contains(line, "file")) {
      continue;
    }

    // Skip empty lines at the end
    if (rtk::str::trim(line).empty() && filtered_lines.empty()) {
      continue;
    }

    filtered_lines.push_back(line);
  }

  // Remove trailing empty lines
  while (!filtered_lines.empty() && rtk::str::trim(filtered_lines.back()).empty()) {
    filtered_lines.pop_back();
  }

  return rtk::str::join(filtered_lines, "\n") + "\n";
}

}  // namespace detail

}  // namespace rtk::cmds::system::tree
