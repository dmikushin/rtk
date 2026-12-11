// Filters bun output — install logs, package lists, and pm commands.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rtk::cmds::js::bun_cmd {

/// Filter bun install/add/remove output — strip progress lines, version headers, empty lines.
std::string filter_bun_pkg(std::string_view output);

/// Parse JSON output from `bun pm ls --json`.
///
/// The Rust map is a `HashMap<String, BunPmPackage>`; its randomised iteration
/// order never reaches the output, because the formatted entries are collected
/// and then sorted as whole strings (`entries.sort()`) before they are joined.
std::optional<std::string> filter_bun_pm_ls_json(std::string_view raw);

/// Text fallback for `bun pm ls`.
std::string filter_bun_pm_ls_text(std::string_view raw);

/// Run `bun install`, `bun add`, or `bun remove` with filtered output.
///
/// Goes through the shared core runner so stdout and stderr stay interleaved
/// in the order bun wrote them (bun puts progress on stderr), and so tracking
/// records the output that was actually shown rather than the pre-guard filter
/// result.
rtk::Result<int32_t> run_pkg(std::string_view subcmd, const std::vector<std::string>& args,
                             uint8_t verbose);

rtk::Result<int32_t> run_pm_ls(const std::vector<std::string>& args, uint8_t verbose);

/// Run `bun build`. Args are passed as a vector, never via a shell.
///
/// With no output flag bun writes the bundled JS to stdout, so the command is
/// a plain passthrough: filtering it would replace a user's bundle with a
/// status line, and `bun build ./index.ts > bundle.js` would silently write
/// that line to the file. Only the write-to-disk forms print a summary that is
/// safe to filter.
rtk::Result<int32_t> run_build(const std::vector<std::string>& args, uint8_t verbose);

/// Run `bun test` showing only failures. Args are passed as a vector, never via a shell.
rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose);

/// Run `bunx <tool>`. Args are passed as a vector, never via a shell.
///
/// Uses the same light filter as the npx path rather than an errors-only one:
/// bunx hosts arbitrary tools, and for many of them stdout is the whole point.
rtk::Result<int32_t> run_bunx(const std::vector<std::string>& args, uint8_t verbose,
                              bool skip_env);

/// Passthrough for `bun run` and other unfiltered subcommands.
rtk::Result<int32_t> run_passthrough(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// Build the argv for `bun <subcmd> <args>`. Specs pass through verbatim:
/// args reach bun as an argv vector (never a shell), so there is nothing to
/// escape or validate, and bun enforces its own spec syntax.
std::vector<std::string> pkg_argv(std::string_view subcmd, const std::vector<std::string>& args);

// test-visible: private in Rust
/// Parse the tree form of `bun pm ls` output (`├── name@version` rows).
/// This is what real bun 1.x prints even when --json is passed (the flag is
/// silently ignored), so this is the path real runs take.
std::optional<std::string> filter_bun_pm_ls_tree(std::string_view raw);

// test-visible: private in Rust
/// Pick the pm ls parser by what bun actually printed, not by the flags we
/// passed: JSON if the output is JSON, tree if it is a tree, raw text otherwise.
std::string filter_bun_pm_ls(std::string_view raw);

}  // namespace detail

}  // namespace rtk::cmds::js::bun_cmd
