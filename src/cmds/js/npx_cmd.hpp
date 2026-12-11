// Routing for `rtk npx`.
//
// Rust has no `src/cmds/js/npx_cmd.rs`: the whole of `rtk npx` is the
// `Commands::Npx` arm of `src/lib.rs`'s dispatch (and its three passthrough
// blocks under `prisma`). This file is that arm, translated on its own so the
// dispatch that calls it stays a call. The routing is mechanical: `tsc`,
// `eslint`, `prisma`, `next`, `prettier` and `playwright` go to their own
// filters, and everything else falls through to `npm_cmd::exec`, which runs the
// real `npx` under the npm output filter.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace rtk::cmds::js::npx_cmd {

/// `Commands::Npx { args }`: npx with intelligent routing (tsc, eslint, prisma
/// -> specialized filters).
///
/// Fails with `npx requires a command argument` when `args` is empty, the
/// `anyhow::bail!` at the top of the arm.
rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose, bool skip_env);

}  // namespace rtk::cmds::js::npx_cmd
