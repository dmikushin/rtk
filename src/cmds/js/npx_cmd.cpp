// Port of the `Commands::Npx` arm of src/lib.rs.
#include "cmds/js/npx_cmd.hpp"

#include "cmds/js/lint_cmd.hpp"
#include "cmds/js/next_cmd.hpp"
#include "cmds/js/npm_cmd.hpp"
#include "cmds/js/playwright_cmd.hpp"
#include "cmds/js/prettier_cmd.hpp"
#include "cmds/js/prisma_cmd.hpp"
#include "cmds/js/tsc_cmd.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/shell.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::npx_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose, bool skip_env) {
  if (args.empty()) {
    RTK_BAIL("npx requires a command argument");
  }

  // Intelligent routing: delegate to specialized filters
  std::string_view command = args[0];
  if (command == "tsc" || command == "typescript") {
    std::vector<std::string> rest(args.begin() + 1, args.end());
    return rtk::cmds::js::tsc_cmd::run(std::optional<std::string_view>("npx"), rest, verbose);
  }
  if (command == "eslint") {
    return rtk::cmds::js::lint_cmd::run(std::optional<std::string_view>("npx"), args, verbose);
  }
  if (command == "prisma") {
    // Route to prisma_cmd based on subcommand
    if (args.size() > 1) {
      std::vector<std::string> prisma_args(args.begin() + 2, args.end());
      std::string_view subcommand = args[1];
      if (subcommand == "generate") {
        return rtk::cmds::js::prisma_cmd::run(rtk::cmds::js::prisma_cmd::PrismaCommand::Generate{},
                                              prisma_args, verbose);
      }
      if (subcommand == "db" && args.size() > 2 && args[2] == "push") {
        std::vector<std::string> db_push_args(args.begin() + 3, args.end());
        return rtk::cmds::js::prisma_cmd::run(rtk::cmds::js::prisma_cmd::PrismaCommand::DbPush{},
                                              db_push_args, verbose);
      }
      // Passthrough other prisma subcommands
      rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
      rtk::Command cmd = rtk::core::utils::resolved_command("npx");
      for (const auto& arg : args) {
        cmd.arg(arg);
      }
      rtk::ExitStatus status = RTK_TRY(cmd.status().context("Failed to run npx prisma"));
      std::string tracked = rtk::core::shell::with_args("npx", rtk::core::shell::display_args(args));
      timer.track_passthrough(tracked, rtk::core::tracking::passthrough_label(tracked));
      return rtk::core::utils::exit_code_from_status(status, "npx prisma");
    } else {
      rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
      rtk::Command cmd = rtk::core::utils::resolved_command("npx");
      cmd.arg("prisma");
      rtk::ExitStatus status = RTK_TRY(cmd.status().context("Failed to run npx prisma"));
      timer.track_passthrough("npx prisma", rtk::core::tracking::passthrough_label("npx prisma"));
      return rtk::core::utils::exit_code_from_status(status, "npx prisma");
    }
  }
  if (command == "next") {
    std::vector<std::string> rest(args.begin() + 1, args.end());
    return rtk::cmds::js::next_cmd::run(rest, verbose);
  }
  if (command == "prettier") {
    std::vector<std::string> rest(args.begin() + 1, args.end());
    return rtk::cmds::js::prettier_cmd::run(rest, verbose);
  }
  if (command == "playwright") {
    std::vector<std::string> rest(args.begin() + 1, args.end());
    return rtk::cmds::js::playwright_cmd::run(rest, verbose);
  }
  return rtk::cmds::js::npm_cmd::exec(args, verbose, skip_env);
}

}  // namespace rtk::cmds::js::npx_cmd
