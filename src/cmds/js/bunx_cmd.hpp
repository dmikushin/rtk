// Routing for `rtk bunx`.
//
// Rust has no `src/cmds/js/bunx_cmd.rs`: `run_bunx_tool` lives in `src/lib.rs`,
// next to the dispatch that calls it, and both `BunCommands::X` and
// `Commands::Bunx` go through it. This file is that function, translated on its
// own. `tsc` and `eslint` go to their own filters with `"bunx"` named as the
// runner; everything else falls through to `bun_cmd::run_bunx`, which runs the
// real `bunx` under the npm output filter.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace rtk::cmds::js::bunx_cmd {

/// `run_bunx_tool`: dispatch `bunx <tool>` to a specialized filter where one
/// exists.
///
/// Fails with `bunx requires a command argument` when `args` is empty, the
/// `anyhow::bail!` at the top of the function.
rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose, bool skip_env);

}  // namespace rtk::cmds::js::bunx_cmd
