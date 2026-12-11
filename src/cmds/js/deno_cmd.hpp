// Filters deno output — lint, check, and task command output.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::js::deno_cmd {

/// Filter deno output: strip ANSI codes, download lines, and empty lines.
std::string filter_deno_output(std::string_view output);

rtk::Result<int32_t> run_lint(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_check(const std::vector<std::string>& args, uint8_t verbose);

/// Run `deno compile` with error-only filtering. Args are passed as a vector, never via a shell.
rtk::Result<int32_t> run_compile(const std::vector<std::string>& args, uint8_t verbose);

/// Run `deno test` showing only failures. Args are passed as a vector, never via a shell.
rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose);

/// Passthrough for `deno run`, `deno task`, and other unfiltered subcommands.
rtk::Result<int32_t> run_passthrough(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// Whether the user asked deno for a specific output format. `--reporter=junit`
/// and `--junit-path -` write machine-readable output to stdout, so filtering it
/// would replace the report with a summary; a format the user named is the one
/// they want, so the run goes through unfiltered.
bool chose_output_format(const std::vector<std::string>& args);

}  // namespace detail

}  // namespace rtk::cmds::js::deno_cmd
