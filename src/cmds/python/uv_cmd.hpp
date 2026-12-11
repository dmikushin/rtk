//! Filters `uv run` output while preserving uv-managed environment semantics.
//!
//! `uv run` executes arbitrary programs, so on success its stdout and stderr are
//! the signal the caller asked for and are passed through unchanged. Collapsing a
//! successful run to a summary would discard the program's result with no way to
//! recover it. uv is silent unless it resolves or installs, so its own chatter is
//! left alone rather than stripped: suppressing it would also erase it from the
//! tee file, breaking recovery.
#pragma once

#include "compat/result.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::python::uv_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
bool runs_unfiltered(const std::vector<std::string>& args);

// test-visible: private in Rust
std::string filter_uv_run_output(std::string_view output, std::string_view stdout_,
                                 std::string_view stderr_, int32_t exit_code);

// test-visible: private in Rust
std::string program_output(std::string_view text, std::string_view tee_slug);

// test-visible: private in Rust
/// Only `TEE_SLUG_STDOUT`/`TEE_SLUG_STDERR` and `MAX_TRACEBACK_FRAMES` are read by the test
/// module, so the rest of the module's private constants stay in the `.cpp`.
inline constexpr std::string_view TEE_SLUG_STDOUT = "uv-run-stdout";
// test-visible: private in Rust
inline constexpr std::string_view TEE_SLUG_STDERR = "uv-run-stderr";
// test-visible: private in Rust
inline constexpr size_t MAX_TRACEBACK_FRAMES = rtk::core::truncate::CAP_WARNINGS;

}  // namespace detail

}  // namespace rtk::cmds::python::uv_cmd
