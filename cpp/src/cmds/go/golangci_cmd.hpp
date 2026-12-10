// Filters golangci-lint output, grouping issues by rule.
//
// `src/cmds/go/golangci_cmd.rs` is a command filter and has not been translated yet. This
// header holds ONLY the one table another translated file needs from it —
// `GLOBAL_FLAGS_CLAIMING_DASH_DASH`, which `discover/registry.cpp` builds its
// `GOLANGCI_GLOBAL_GRAMMAR` from — translated verbatim from the Rust file (its `VALUE`,
// `SOLO`, `global_flags` and the table itself, and nothing else: no `GLOBAL_FLAGS`, no
// `RUN_FLAGS`, no grammar, no `is_subcommand`, no `run`). When `golangci_cmd.cpp` is
// translated, the rest of the module joins this file; the items below then keep their
// spelling and nothing else has to change.
#pragma once

#include "core/arg_tokenizer.hpp"

#include <array>
#include <cstddef>
#include <span>

namespace rtk::cmds::go::golangci_cmd {

using rtk::core::arg_tokenizer::Flag;
using rtk::core::arg_tokenizer::ValueSpec;

/// `--flag=v` or `--flag v`: every long flag below.
inline constexpr ValueSpec VALUE = ValueSpec::value();

/// Like [`VALUE`], but the short spelling takes a separate value only when it is the whole
/// argument: every short flag below.
inline constexpr ValueSpec SOLO = ValueSpec::solo_only();

/// Rust: `const fn global_flags(value: ValueSpec, solo: ValueSpec) -> [Flag; 5]` — the names
/// of golangci-lint's global flags, given how their values are read.
///
/// A `const fn` returning an array is an ordinary `constexpr` function here; its result is
/// held by the two tables below rather than being spelled out twice.
constexpr std::array<Flag, 5> global_flags(ValueSpec value, ValueSpec solo) {
  return {
      Flag::long_("color").takes(value),
      Flag::pair("c", "config").takes(solo),
      Flag::long_("cpu-profile-path").takes(value),
      Flag::long_("mem-profile-path").takes(value),
      Flag::long_("trace-path").takes(value),
  };
}

/// [`GLOBAL_FLAGS`] with every value also able to be a literal `--`: cobra reads `--config --` as
/// the config path `--`, not as the end of options (2.13.1: "can't read viper config: open --").
/// `discover` reads a command line this way; the names stay in [`global_flags`].
///
/// Rust writes `&global_flags(..)`, a borrow of a constant-promoted temporary; C++ needs the
/// array to have a name, so it is `GLOBAL_FLAGS_CLAIMING_DASH_DASH_STORAGE` and the table is the
/// span over it, as every `&[Flag]` in `arg_tokenizer` is.
inline constexpr auto GLOBAL_FLAGS_CLAIMING_DASH_DASH_STORAGE =
    global_flags(VALUE.claiming_dash_dash(), SOLO.claiming_dash_dash());
inline constexpr std::span<const Flag> GLOBAL_FLAGS_CLAIMING_DASH_DASH =
    GLOBAL_FLAGS_CLAIMING_DASH_DASH_STORAGE;

}  // namespace rtk::cmds::go::golangci_cmd
