// Port of src/cmds/js/deno_cmd.rs.
#include "cmds/js/deno_cmd.hpp"

#include "compat/io.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::deno_cmd {

std::string filter_deno_output(std::string_view output) {
  std::string cleaned = rtk::core::utils::strip_ansi(output);
  std::vector<std::string_view> filtered;
  for (std::string_view line : rtk::str::lines(cleaned)) {
    std::string_view trimmed = rtk::str::trim(line);
    if (!trimmed.empty() && !rtk::str::starts_with(trimmed, "Download ")) filtered.push_back(line);
  }

  return rtk::core::utils::join_or_ok(filtered);
}

namespace {

/// Run a subcommand unfiltered, keeping the argv rtk would have run.
rtk::Result<int32_t> passthrough_subcmd(std::string_view subcmd,
                                        const std::vector<std::string>& args, uint8_t verbose) {
  std::vector<std::string> passthrough;
  passthrough.reserve(args.size() + 1);
  passthrough.push_back(std::string(subcmd));
  for (const auto& arg : args) passthrough.push_back(arg);
  return rtk::core::runner::run_passthrough("deno", passthrough, verbose);
}

/// Run a deno subcommand through the shared core runner, which applies the
/// filter, tee recovery, tracking, and the never_worse output guard.
rtk::Result<int32_t> run_filtered_subcmd(std::string_view subcmd,
                                         const std::vector<std::string>& args, uint8_t verbose) {
  if (rtk::core::runner::is_watch_mode(args)) {
    return passthrough_subcmd(subcmd, args, verbose);
  }

  rtk::Command cmd = rtk::core::utils::resolved_command("deno");
  cmd.arg(std::string(subcmd));
  cmd.args(args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: deno {} {}", subcmd, rtk::str::join(args, " "));
  }

  std::string display = fmt::format("{} {}", subcmd, rtk::core::shell::display_args(args));
  std::string tee_label = fmt::format("deno_{}", subcmd);
  return rtk::core::runner::run_filtered(cmd, "deno", rtk::str::trim_end(display),
                                         filter_deno_output,
                                         rtk::core::runner::RunOptions::with_tee(tee_label));
}

}  // namespace

namespace detail {

bool chose_output_format(const std::vector<std::string>& args) {
  for (const auto& a : args) {
    if (a == "--reporter" || rtk::str::starts_with(a, "--reporter=") ||
        rtk::str::starts_with(a, "--junit-path")) {
      return true;
    }
  }
  return false;
}

}  // namespace detail

rtk::Result<int32_t> run_lint(const std::vector<std::string>& args, uint8_t verbose) {
  return run_filtered_subcmd("lint", args, verbose);
}

rtk::Result<int32_t> run_check(const std::vector<std::string>& args, uint8_t verbose) {
  return run_filtered_subcmd("check", args, verbose);
}

rtk::Result<int32_t> run_compile(const std::vector<std::string>& args, uint8_t verbose) {
  // Unfiltered: the emitted binary's path and size are what the run is for,
  // and on failure the type-check diagnostics are the payload. The errors-only
  // filter dropped both, since deno colorizes even when piped.
  return passthrough_subcmd("compile", args, verbose);
}

rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose) {
  if (rtk::core::runner::is_watch_mode(args) || detail::chose_output_format(args)) {
    return passthrough_subcmd("test", args, verbose);
  }

  rtk::Command cmd = rtk::core::utils::resolved_command("deno");
  cmd.arg("test").args(args);
  std::string display = fmt::format("test {}", rtk::core::shell::display_args(args));
  return rtk::core::runner::run_test_cmd(cmd, "deno", rtk::str::trim_end(display), "deno_test",
                                         rtk::core::runner::TestEcosystem::Deno, verbose, false);
}

rtk::Result<int32_t> run_passthrough(const std::vector<std::string>& args, uint8_t verbose) {
  return rtk::core::runner::run_passthrough("deno", args, verbose);
}

}  // namespace rtk::cmds::js::deno_cmd
