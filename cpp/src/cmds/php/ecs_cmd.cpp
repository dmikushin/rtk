// Port of src/cmds/php/ecs_cmd.rs.
#include "cmds/php/ecs_cmd.hpp"

#include "cmds/php/utils.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::php::ecs_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = utils::php_tool_command("ecs");
  cmd.args(args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: ecs {}", rtk::str::join(args, " "));
  }

  const std::string args_display = rtk::core::shell::display_args(args);
  return rtk::core::runner::run_filtered(std::move(cmd), "ecs", args_display, filter_ecs_output,
                                         rtk::core::runner::RunOptions{});
}

std::string filter_ecs_output(std::string_view output) {
  const std::string cleaned = utils::strip_ansi_and_controls(output);
  if (rtk::str::contains(cleaned, "No errors found")) {
    return "✓ ecs: no issues";
  }

  std::vector<std::string> lines;
  for (std::string_view line : rtk::str::lines(cleaned)) {
    const std::string_view trimmed = rtk::str::trim(line);
    if (trimmed.empty()) {
      continue;
    }

    if (rtk::str::contains(trimmed, ".php") || rtk::str::contains(trimmed, "ERROR") ||
        rtk::str::contains(trimmed, "FAIL") || rtk::str::contains(trimmed, "Fixed") ||
        rtk::str::contains(trimmed, "checked") || rtk::str::contains(trimmed, "files")) {
      lines.push_back(std::string(trimmed));
    }
  }

  if (lines.empty()) {
    const std::string_view fallback = rtk::str::trim(cleaned);
    if (fallback.empty()) {
      return "ok";
    } else {
      return std::string(fallback);
    }
  } else {
    return rtk::str::join(lines, "\n");
  }
}

}  // namespace rtk::cmds::php::ecs_cmd
