// Port of src/cmds/php/paratest_cmd.rs.
#include "cmds/php/paratest_cmd.hpp"

#include "cmds/php/test_output.hpp"
#include "cmds/php/utils.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace rtk::cmds::php::paratest_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = utils::php_tool_command("paratest");

  const bool has_no_progress = [&args] {
    for (const std::string& a : args) {
      if (a == "--no-progress") return true;
    }
    return false;
  }();
  if (!has_no_progress) {
    cmd.arg("--no-progress");
  }

  cmd.args(args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: paratest {}", rtk::str::join(args, " "));
  }

  const std::string args_display = rtk::core::shell::display_args(args);
  return rtk::core::runner::run_filtered(std::move(cmd), "paratest", args_display,
                                         test_output::filter_test_runner_output,
                                         rtk::core::runner::RunOptions{});
}

}  // namespace rtk::cmds::php::paratest_cmd
