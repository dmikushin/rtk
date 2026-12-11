// Text primitives with no domain knowledge, shared by the `rtk` CLI and
// `rtk-engine`. Apache-2.0 so the CLI stays installable without the engine.

#include "text/lib.hpp"

#include "compat/regex.hpp"
#include "compat/str.hpp"

#include <fmt/format.h>

#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::text {

std::string truncate(std::string_view s, size_t max_len) {
  const size_t char_count = rtk::str::char_count(s);
  if (char_count <= max_len) {
    return std::string(s);
  } else if (max_len < 3) {
    return "...";
  } else {
    return fmt::format("{}...", rtk::str::take_chars(s, max_len - 3));
  }
}

std::string strip_ansi(std::string_view text) {
  // `static ANSI_RE: LazyLock<Regex>`: a function-local static, as
  // compat/regex.hpp maps `LazyLock<Regex>`.
  static const rtk::Regex ANSI_RE(R"(\x1b\[[0-9;]*[a-zA-Z])");

  return ANSI_RE.replace_all(text, "");
}

namespace {

const rtk::Regex& IMPORT_PATTERN() {
  static const rtk::Regex re(R"(^(use |import |from |require\(|#include))");
  return re;
}
const rtk::Regex& FUNC_SIGNATURE() {
  static const rtk::Regex re(
      R"(^(pub\s+)?(async\s+)?(fn|def|function|func|class|struct|enum|trait|interface|type)\s+\w+)");
  return re;
}

}  // namespace

bool is_import_line(std::string_view trimmed) { return IMPORT_PATTERN().is_match(trimmed); }

bool is_func_signature(std::string_view trimmed) { return FUNC_SIGNATURE().is_match(trimmed); }

std::string smart_truncate(std::string_view content, size_t max_lines) {
  if (max_lines == 0) {
    return std::string();
  }
  const std::vector<std::string_view> lines = rtk::str::lines(content);
  if (lines.size() <= max_lines) {
    return std::string(content);
  }

  std::vector<std::string> result;
  result.reserve(max_lines + 1);
  size_t kept_lines = 0;

  for (const std::string_view line : lines) {
    const std::string_view trimmed = rtk::str::trim(line);

    const bool is_important = is_func_signature(trimmed) || is_import_line(trimmed) ||
                              rtk::str::starts_with(trimmed, "pub ") ||
                              rtk::str::starts_with(trimmed, "export ") || trimmed == "}" ||
                              trimmed == "{";

    if (is_important || kept_lines < max_lines / 2) {
      result.push_back(std::string(line));
      kept_lines += 1;
    }

    if (kept_lines >= max_lines - 1) {
      break;
    }
  }

  result.push_back(fmt::format("[{} more lines]", lines.size() - kept_lines));

  return rtk::str::join(result, "\n");
}

size_t estimate_tokens(std::string_view text) { return estimate_tokens_from_len(text.size()); }

size_t estimate_tokens_from_len(size_t len) {
  return static_cast<size_t>(std::ceil(static_cast<double>(len) / 4.0));
}

}  // namespace rtk::text
