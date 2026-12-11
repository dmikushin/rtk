// Filters npm output and auto-injects the "run" subcommand when appropriate.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::npm_cmd {

namespace detail {

/// Known npm subcommands that should NOT get "run" injected.
/// Shared between production code and tests to avoid drift.
///
/// Rust: `const NPM_SUBCOMMANDS: &[&str] = &[..]`; the table lives here so the
/// test module and the header's own users read the very same bytes.
// test-visible: private in Rust
inline constexpr const char* const NPM_SUBCOMMANDS[] = {
    "install",
    "i",
    "ci",
    "uninstall",
    "remove",
    "rm",
    "update",
    "up",
    "list",
    "ls",
    "outdated",
    "init",
    "create",
    "publish",
    "pack",
    "link",
    "audit",
    "fund",
    "exec",
    "explain",
    "why",
    "search",
    "view",
    "info",
    "show",
    "config",
    "set",
    "get",
    "cache",
    "prune",
    "dedupe",
    "doctor",
    "help",
    "version",
    "prefix",
    "root",
    "bin",
    "bugs",
    "docs",
    "home",
    "repo",
    "ping",
    "whoami",
    "token",
    "profile",
    "team",
    "access",
    "owner",
    "deprecate",
    "dist-tag",
    "star",
    "stars",
    "login",
    "logout",
    "adduser",
    "unpublish",
    "pkg",
    "diff",
    "rebuild",
    "test",
    "t",
    "start",
    "stop",
    "restart",
    "completion",
    "edit",
    "explore",
    "find-dupes",
    "help-search",
    "hook",
    "install-ci-test",
    "install-test",
    "ll",
    "org",
    "query",
    "run-script",
    "sbom",
    "shrinkwrap",
    "unstar",
};

}  // namespace detail

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose, bool skip_env);

/// Run an npx tool through the same filtered pipeline as `npm`.
///
/// Used for unrouted tools in the `Commands::Npx` fallback so that
/// `rtk npx cowsay hello` dispatches to `npx`, not `npm`. Honors `--skip-env`
/// the same way `run` does.
rtk::Result<int32_t> exec(const std::vector<std::string>& args, uint8_t verbose, bool skip_env);

/// Run an arbitrary package runner (`npx`, `bunx`) under the npm output filter.
///
/// This is the light line filter, not the errors-only one: these runners host
/// tools whose entire value is their stdout, so dropping non-error lines would
/// return nothing.
rtk::Result<int32_t> exec_with(std::string_view runner, const std::vector<std::string>& args,
                               uint8_t verbose, bool skip_env);

namespace detail {

// test-visible: private in Rust
/// Filter npm run output - strip boilerplate, progress bars, npm WARN
std::string filter_npm_output(std::string_view output);

}  // namespace detail

}  // namespace rtk::cmds::js::npm_cmd
