// Text primitives with no domain knowledge, shared by the `rtk` CLI and
// `rtk-engine`. Apache-2.0 so the CLI stays installable without the engine.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace rtk::text {

std::string truncate(std::string_view s, size_t max_len);

std::string strip_ansi(std::string_view text);

bool is_import_line(std::string_view trimmed);

bool is_func_signature(std::string_view trimmed);

std::string smart_truncate(std::string_view content, size_t max_lines);

size_t estimate_tokens(std::string_view text);

size_t estimate_tokens_from_len(size_t len);

}  // namespace rtk::text
