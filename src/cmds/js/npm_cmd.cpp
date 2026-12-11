// Port of src/cmds/js/npm_cmd.rs.
#include "cmds/js/npm_cmd.hpp"

#include "compat/io.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::npm_cmd {

namespace {

/// Rust's `NPM_SUBCOMMANDS.contains(&a)`.
bool is_known_subcommand(std::string_view a) {
  for (const char* subcommand : detail::NPM_SUBCOMMANDS) {
    if (a == subcommand) return true;
  }
  return false;
}

/// Shared command-execution path for `run` (npm) and `exec` (npx).
///
/// Builds the resolved command, appends args, applies `SKIP_ENV_VALIDATION`,
/// emits the verbose log line, and routes through `runner::run_filtered` with
/// the npm output filter.
/// `forward_piped_stdin` sends the caller's stdin to the child when it is a
/// pipe rather than a terminal. The filtered path buffers output until exit, so
/// inheriting a terminal would let an interactive tool prompt invisibly and wait
/// forever; a pipe already holds its data and cannot do that.
///
/// `bunx` opts in, `npx` does not: npx's behaviour here predates this path and
/// is tracked on its own as rtk-ai/rtk#2431, which covers every filtered entry
/// point rather than this one.
rtk::Result<int32_t> run_filtered(std::string_view name, const std::vector<std::string>& args,
                                  uint8_t verbose, bool skip_env, bool forward_piped_stdin) {
  rtk::Command cmd = rtk::core::utils::resolved_command(name);
  for (const auto& arg : args) {
    cmd.arg(arg);
  }

  if (skip_env) {
    cmd.env("SKIP_ENV_VALIDATION", "1");
  }

  std::string args_display = rtk::core::shell::display_args(args);
  if (verbose > 0) {
    rtk::io::eprintln("Running: {} {}", name, args_display);
  }

  rtk::core::runner::RunOptions opts = rtk::core::runner::RunOptions{};
  if (forward_piped_stdin && !rtk::io::stdin_is_terminal()) {
    opts = opts.inherit_stdin();
  }

  return rtk::core::runner::run_filtered(cmd, name, args_display, detail::filter_npm_output, opts);
}

}  // namespace

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose, bool skip_env) {
  // Determine if this is "npm run <script>" or another npm subcommand (install, list, etc.)
  // Only inject "run" when args look like a script name, not a known npm subcommand.
  std::optional<std::string_view> first_arg;
  if (!args.empty()) first_arg = std::string_view(args.front());
  const bool is_run_explicit = first_arg == std::optional<std::string_view>("run");
  const bool is_npm_subcommand =
      first_arg ? (is_known_subcommand(*first_arg) || rtk::str::starts_with(*first_arg, '-'))
                : false;

  std::vector<std::string> effective_args;
  effective_args.reserve(args.size() + 1);
  if (is_run_explicit || is_npm_subcommand) {
    effective_args.insert(effective_args.end(), args.begin(), args.end());
  } else {
    // "rtk npm build" → "npm run build" (assume script name)
    effective_args.push_back("run");
    effective_args.insert(effective_args.end(), args.begin(), args.end());
  }

  return run_filtered("npm", effective_args, verbose, skip_env, false);
}

rtk::Result<int32_t> exec(const std::vector<std::string>& args, uint8_t verbose, bool skip_env) {
  return run_filtered("npx", args, verbose, skip_env, false);
}

rtk::Result<int32_t> exec_with(std::string_view runner, const std::vector<std::string>& args,
                               uint8_t verbose, bool skip_env) {
  return run_filtered(runner, args, verbose, skip_env, true);
}

namespace detail {

std::string filter_npm_output(std::string_view output) {
  std::vector<std::string_view> result;

  for (std::string_view line : rtk::str::lines(output)) {
    // Skip npm boilerplate
    if (rtk::str::starts_with(line, '>') && rtk::str::contains(line, '@')) {
      continue;
    }
    // Skip npm lifecycle scripts
    if (rtk::str::starts_with(rtk::str::trim_start(line), "npm WARN")) {
      continue;
    }
    if (rtk::str::starts_with(rtk::str::trim_start(line), "npm notice")) {
      continue;
    }
    // Skip progress indicators
    if (rtk::str::contains(line, U'⸩') || rtk::str::contains(line, U'⸨') ||
        (rtk::str::contains(line, "...") && line.size() < 10)) {
      continue;
    }
    // Skip empty lines
    if (rtk::str::trim(line).empty()) {
      continue;
    }

    result.push_back(line);
  }

  if (result.empty()) {
    return "ok";
  } else {
    return rtk::str::join(result, "\n");
  }
}

}  // namespace detail

}  // namespace rtk::cmds::js::npm_cmd
