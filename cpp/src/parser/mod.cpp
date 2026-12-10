// Parser infrastructure for tool output transformation
//
// Truncation and the JSON extraction below work in bytes: `chars[..max_chars]`
// is `rtk::str::take_chars` (code points, as Rust's `Vec<char>` slicing), and
// the brace balance walks `char_indices` so multi-byte values cannot shift it.
#include "parser/mod.hpp"

#include <fmt/format.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/config.hpp"

namespace rtk::parser {

std::string truncate_passthrough(std::string_view output) {
  size_t max_chars = rtk::core::config::limits().passthrough_max_chars;
  return truncate_output(output, max_chars);
}

std::string truncate_output(std::string_view output, size_t max_chars) {
  size_t len = rtk::str::char_count(output);
  if (len <= max_chars) {
    return std::string(output);
  }

  std::string truncated = rtk::str::take_chars(output, max_chars);
  return fmt::format("{}\n\n[RTK:PASSTHROUGH] Output truncated ({} chars → {} chars)", truncated,
                     len, max_chars);
}

void emit_degradation_warning(std::string_view tool, std::string_view reason) {
  rtk::io::eprintln("[RTK:DEGRADED] {} parser: {}", tool, reason);
}

void emit_passthrough_warning(std::string_view tool, std::string_view reason) {
  rtk::io::eprintln("[RTK:PASSTHROUGH] {} parser: {}", tool, reason);
}

std::optional<std::string_view> extract_json_object(std::string_view input) {
  size_t start_pos;
  // Try vitest-specific marker first (most reliable)
  if (std::optional<size_t> pos = rtk::str::find(input, "\"numTotalTests\"")) {
    // Walk backward to find opening brace of this object
    start_pos = rtk::str::rfind(input.substr(0, *pos), '{').value_or(0);
  } else {
    // Fallback: find first `{` on its own line or after whitespace
    std::optional<size_t> found_start;
    size_t line_start = 0;
    // Keep line terminators so offsets remain exact for LF, CRLF, or a mix.
    for (std::string_view line : rtk::str::split_inclusive(input, U'\n')) {
      std::string_view trimmed = rtk::str::trim_start(line);
      if (rtk::str::starts_with(trimmed, U'{')) {
        found_start = line_start + line.size() - trimmed.size();
        break;
      }
      line_start += line.size();
    }
    if (!found_start) return std::nullopt;
    start_pos = *found_start;
  }

  // Brace-balance forward from start_pos using byte offsets (not char indices)
  int64_t depth = 0;
  bool in_string = false;
  bool escape_next = false;

  for (const auto& [byte_offset, ch] : rtk::str::char_indices(input.substr(start_pos))) {
    if (escape_next) {
      escape_next = false;
      continue;
    }

    if (ch == U'\\' && in_string) {
      escape_next = true;
    } else if (ch == U'"') {
      in_string = !in_string;
    } else if (ch == U'{' && !in_string) {
      depth += 1;
    } else if (ch == U'}' && !in_string) {
      depth -= 1;
      if (depth == 0) {
        size_t end_pos = start_pos + byte_offset + rtk::str::len_utf8(ch);
        return input.substr(start_pos, end_pos - start_pos);
      }
    }
  }

  return std::nullopt;
}

}  // namespace rtk::parser
