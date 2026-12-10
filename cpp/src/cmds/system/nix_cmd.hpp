// Compact `nix search` output. Every other nix command, and a search with
// `--json`, `-v`/`--verbose`, `--debug`, `--debugger`, `--log-format` or
// `--trace-function-calls`, is passed through.
//
// A broad `nix search` lists tens of thousands of packages over three lines
// each. The filter reads nix's stdout only and keeps one line per package:
// the first 20, with a count of the rest (a lower bound when nix failed or
// its stdout came within 64 KiB of the runner's 10 MiB capture) and a recall
// hint (which brings back as many as the recovery store's size limit holds).
// stderr (errors, warnings, traces, nix 2.35's per-attribute progress) is
// left to the runner, which forwards it on stderr: whole when the search
// fails or stderr is short, its last lines and a recall hint otherwise.
#pragma once

#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::system::nix_cmd {

inline constexpr size_t MAX_SEARCH_RESULTS = rtk::core::truncate::CAP_LIST;
/// stdout this close to the runner's capture cap may have lost its tail, so
/// the result count is reported as a lower bound. A line longer than this (a
/// flake description over 64 KiB) skipped at the cap can still go unnoticed.
inline constexpr size_t CAPTURE_MARGIN = 64 * 1024;

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// `--flag=v` or `--flag v`.
inline constexpr rtk::core::arg_tokenizer::ValueSpec VALUE =
    rtk::core::arg_tokenizer::ValueSpec::value();

// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Flag DEBUG =
    rtk::core::arg_tokenizer::Flag::long_("debug");
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Flag DEBUGGER =
    rtk::core::arg_tokenizer::Flag::long_("debugger");
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Flag JSON =
    rtk::core::arg_tokenizer::Flag::long_("json");
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Flag LOG_FORMAT =
    rtk::core::arg_tokenizer::Flag::long_("log-format").takes(VALUE);
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Flag TRACE_FUNCTION_CALLS =
    rtk::core::arg_tokenizer::Flag::long_("trace-function-calls");
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Flag VERBOSE =
    rtk::core::arg_tokenizer::Flag::pair("v", "verbose");

/// The flags that make a search pass through, and the options of
/// `nix search --help` (nix 2.36) that take a value. The ones taking two
/// (`--arg`, `--option`, …) are given their first only: the second reads as a
/// positional, which costs nothing unless it is one of these flags.
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Flag SEARCH_FLAGS_ARR[] = {
    rtk::core::arg_tokenizer::Flag::long_("arg").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("arg-from-file").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("arg-from-stdin").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("argstr").takes(VALUE),
    DEBUG,
    DEBUGGER,
    rtk::core::arg_tokenizer::Flag::long_("eval-store").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::pair("e", "exclude").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("expr").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::pair("f", "file").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::pair("I", "include").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("inputs-from").takes(VALUE),
    JSON,
    LOG_FORMAT,
    rtk::core::arg_tokenizer::Flag::long_("option").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("output-lock-file").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("override-flake").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("override-input").takes(VALUE),
    rtk::core::arg_tokenizer::Flag::long_("reference-lock-file").takes(VALUE),
    TRACE_FUNCTION_CALLS,
    rtk::core::arg_tokenizer::Flag::long_("update-input").takes(VALUE),
    VERBOSE,
};
// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::FlagTable SEARCH_FLAGS[] = {SEARCH_FLAGS_ARR};

// test-visible: private in Rust
inline constexpr rtk::core::arg_tokenizer::Grammar SEARCH_GRAMMAR =
    rtk::core::arg_tokenizer::Grammar::new_(rtk::core::arg_tokenizer::Dialect::Posix,
                                            SEARCH_FLAGS);

// test-visible: private in Rust
std::optional<std::string_view> nix_operation(const std::vector<std::string>& args);
// test-visible: private in Rust
size_t flag_values(std::string_view name);
// test-visible: private in Rust
/// Whether the search is left as nix prints it. `--json` is output for a
/// program; `--debugger` is interactive. `-v`, `--debug` and
/// `--log-format internal-json` print a record per attribute on stderr (14 to
/// 24 MB on nixpkgs, nix 2.36), `--trace-function-calls` one per function
/// call: past the runner's 10 MiB capture, which skips lines once full, the
/// error nix prints last can be lost. Any `--log-format` is left alone. Read
/// from tokens, so that a flag's value (`-e --json`) or an argument past `--`
/// is not mistaken for them.
bool passes_through(const std::vector<std::string>& args);
// test-visible: private in Rust
std::string filter_nix_search(std::string_view stdout_, int32_t exit_code);

/// Renders the stdout of `nix search`: per result, `* name (version)` at
/// column 0 and its description indented on the next line, with a blank line
/// before each later result.
/// `failed`: nix exited non-zero. `recovery` stores every entry line and
/// returns the hint that recalls the ones past the cap (1-based first hidden
/// line).
// test-visible: private in Rust
std::string render_search(
    std::string_view stdout_, bool failed,
    const std::function<std::optional<std::string>(std::string_view, size_t)>& recovery);

// test-visible: private in Rust
std::string normalize_entry_name(std::string_view entry);

}  // namespace detail

}  // namespace rtk::cmds::system::nix_cmd
