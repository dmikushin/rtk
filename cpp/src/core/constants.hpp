#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace rtk::core::constants {

inline constexpr std::string_view RTK_DATA_DIR = "rtk";
inline constexpr std::string_view HISTORY_DB = "history.db";
inline constexpr std::string_view RECALL_DB = "recall.db";
inline constexpr std::string_view CONFIG_TOML = "config.toml";
inline constexpr std::string_view FILTERS_TOML = "filters.toml";
inline constexpr std::string_view TRUSTED_FILTERS_JSON = "trusted_filters.json";
inline constexpr int64_t DEFAULT_HISTORY_DAYS = 90;

/// RTK-only subcommands that should never fall back to raw execution.
/// When adding a new RTK-only subcommand to `Commands`, add its clap name here.
inline constexpr std::array<std::string_view, 18> RTK_META_COMMANDS = {
    "gain", "config", "bypass", "proxy", "recall", "run", "pipe", "verify", "trust", "untrust",
    "rewrite", "smart", "deps", "json",
    // `test` also passes through to the POSIX binary, but a flag clap rejects on
    // it is RTK's own: `rtk test --shell` reports the error instead of running `test`.
    "test", "format",
    // `err` and `summary` name no real binary, and since they grew `--shell`
    // they have a flag to get wrong. Falling through would try to exec a
    // program called `err` instead of reporting the flag error (#4125 review).
    "err", "summary",
};

}  // namespace rtk::core::constants
