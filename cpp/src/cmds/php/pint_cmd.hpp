// Laravel Pint (PHP-CS-Fixer wrapper) output filter.
//
// Pint emits verbose per-rule progress and config chatter on its default
// text output. It also supports `--format=json`, which gives a structured
// list of files with their applied rules. We inject `--format=json` when
// the user hasn't picked a format, parse it, and emit a compact summary
// grouped by file and sorted by rule count.
#pragma once

#include "compat/result.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::php::pint_cmd {

constexpr size_t MAX_FILES_SHOWN = 15;
constexpr size_t MAX_RULES_PER_FILE = 5;

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// `pub(crate)` in Rust: `pipe_cmd` calls it directly.
std::string filter_pint_json(std::string_view output);

}  // namespace rtk::cmds::php::pint_cmd
