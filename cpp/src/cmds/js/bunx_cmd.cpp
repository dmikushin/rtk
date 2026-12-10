// Port of `run_bunx_tool` from src/lib.rs.
#include "cmds/js/bunx_cmd.hpp"

#include "cmds/js/bun_cmd.hpp"
#include "cmds/js/lint_cmd.hpp"
#include "cmds/js/tsc_cmd.hpp"
#include "compat/result.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::bunx_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose, bool skip_env) {
  if (args.empty()) {
    RTK_BAIL("bunx requires a command argument");
  }
  std::string_view command = args[0];
  if (command == "tsc" || command == "typescript") {
    std::vector<std::string> rest(args.begin() + 1, args.end());
    return rtk::cmds::js::tsc_cmd::run(std::optional<std::string_view>("bunx"), rest, verbose);
  }
  if (command == "eslint") {
    return rtk::cmds::js::lint_cmd::run(std::optional<std::string_view>("bunx"), args, verbose);
  }
  return rtk::cmds::js::bun_cmd::run_bunx(args, verbose, skip_env);
}

}  // namespace rtk::cmds::js::bunx_cmd
