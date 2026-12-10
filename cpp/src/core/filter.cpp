// Strips comments and boilerplate from source code to save tokens.

#include "core/filter.hpp"

#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "text/lib.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace rtk::core::filter {

rtk::Result<FilterLevel> from_str(std::string_view s) {
  const std::string lowered = rtk::str::to_lowercase(s);
  if (lowered == "none") return FilterLevel::None;
  if (lowered == "minimal") return FilterLevel::Minimal;
  if (lowered == "aggressive") return FilterLevel::Aggressive;
  return rtk::Err(rtk::Error::msg(fmt::format("Unknown filter level: {}", s)));
}

std::string to_string(FilterLevel level) {
  switch (level) {
    case FilterLevel::None:
      return "none";
    case FilterLevel::Minimal:
      return "minimal";
    case FilterLevel::Aggressive:
      return "aggressive";
  }
  // Rust's `match` here is exhaustive; C++ wants a value after the switch.
  rtk::panic("internal error: entered unreachable code");
}

Language from_extension(std::string_view ext) {
  const std::string e = rtk::str::to_lowercase(ext);
  if (e == "rs") return Language::Rust;
  if (e == "py" || e == "pyw") return Language::Python;
  if (e == "js" || e == "mjs" || e == "cjs") return Language::JavaScript;
  if (e == "ts" || e == "tsx") return Language::TypeScript;
  if (e == "go") return Language::Go;
  if (e == "c" || e == "h") return Language::C;
  if (e == "cpp" || e == "cc" || e == "cxx" || e == "hpp" || e == "hh") return Language::Cpp;
  if (e == "java") return Language::Java;
  if (e == "rb") return Language::Ruby;
  if (e == "sh" || e == "bash" || e == "zsh") return Language::Shell;
  if (e == "json" || e == "jsonc" || e == "json5" || e == "yaml" || e == "yml" || e == "toml" ||
      e == "xml" || e == "csv" || e == "tsv" || e == "graphql" || e == "gql" || e == "sql" ||
      e == "md" || e == "markdown" || e == "txt" || e == "env" || e == "lock") {
    return Language::Data;
  }
  return Language::Unknown;
}

CommentPatterns comment_patterns(Language lang) {
  switch (lang) {
    case Language::Rust:
      return CommentPatterns{
          .line = "//",
          .block_start = "/*",
          .block_end = "*/",
          .doc_line = "///",
          .doc_block_start = "/**",
      };
    case Language::Python:
      return CommentPatterns{
          .line = "#",
          .block_start = "\"\"\"",
          .block_end = "\"\"\"",
          .doc_line = std::nullopt,
          .doc_block_start = "\"\"\"",
      };
    case Language::JavaScript:
    case Language::TypeScript:
    case Language::Go:
    case Language::C:
    case Language::Cpp:
    case Language::Java:
      return CommentPatterns{
          .line = "//",
          .block_start = "/*",
          .block_end = "*/",
          .doc_line = std::nullopt,
          .doc_block_start = "/**",
      };
    case Language::Ruby:
      return CommentPatterns{
          .line = "#",
          .block_start = "=begin",
          .block_end = "=end",
          .doc_line = std::nullopt,
          .doc_block_start = std::nullopt,
      };
    case Language::Shell:
      return CommentPatterns{
          .line = "#",
          .block_start = std::nullopt,
          .block_end = std::nullopt,
          .doc_line = std::nullopt,
          .doc_block_start = std::nullopt,
      };
    case Language::Data:
      return CommentPatterns{
          .line = std::nullopt,
          .block_start = std::nullopt,
          .block_end = std::nullopt,
          .doc_line = std::nullopt,
          .doc_block_start = std::nullopt,
      };
    case Language::Unknown:
      return CommentPatterns{
          .line = "//",
          .block_start = "/*",
          .block_end = "*/",
          .doc_line = std::nullopt,
          .doc_block_start = std::nullopt,
      };
  }
  // Rust's `match` here is exhaustive; C++ wants a value after the switch.
  rtk::panic("internal error: entered unreachable code");
}

std::string NoFilter::filter(std::string_view content, const Language& _lang) const {
  return std::string(content);
}

namespace {

// static MULTIPLE_BLANK_LINES: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"\n{3,}").unwrap());
const rtk::Regex& MULTIPLE_BLANK_LINES() {
  static const rtk::Regex re(R"(\n{3,})");
  return re;
}

// Declared here, defined below: `advance_triple_quote` calls it, and C++ needs
// the declaration before the use (the Rust file's own order is kept).
bool has_interpolation_prefix(std::string_view before);

/// Advances triple-quoted string state across one line, returning the delimiter
/// still open at end of line. The two quote kinds are tracked separately so a
/// `'''` inside a `"""` string is text rather than a close. Outside a string, a
/// one-line string literal is skipped whole and a `#` ends the scan, so a `"""`
/// written inside `'"""'` or after a trailing comment opens nothing. A backslash
/// escapes the next byte in every kind of string, raw ones included.
std::optional<std::string_view> advance_triple_quote(std::string_view line,
                                                     std::optional<std::string_view> open) {
  const std::string_view bytes = line;
  std::optional<std::string_view> state = open;
  size_t i = 0;

  while (i < bytes.size()) {
    // `rest` is non-empty here by the loop condition, so `rest[0]` matches
    // Rust's `rest[0]` on a non-empty slice.
    const std::string_view rest = bytes.substr(i);
    if (state.has_value()) {
      if (rest[0] == '\\') {
        i += 2;
      } else if (rest.starts_with(*state)) {
        state.reset();
        i += 3;
      } else {
        i += 1;
      }
      continue;
    }

    if (rest[0] == '#') {
      break;
    } else if (rest[0] == '"' && rest.starts_with("\"\"\"")) {
      state = std::string_view("\"\"\"");
      i += 3;
    } else if (rest[0] == '\'' && rest.starts_with("'''")) {
      state = std::string_view("'''");
      i += 3;
    } else if (rest[0] == '"' || rest[0] == '\'') {
      const char quote = rest[0];
      const bool interpolated = has_interpolation_prefix(bytes.substr(0, i));
      size_t depth = 0;
      i += 1;
      while (i < bytes.size()) {
        if (bytes[i] == '\\') {
          i += 1;
        } else if (bytes[i] == '{' && interpolated) {
          if (depth == 0 && i + 1 < bytes.size() && bytes[i + 1] == '{') {
            i += 1;
          } else {
            depth += 1;
          }
        } else if (bytes[i] == '}' && interpolated && depth > 0) {
          depth -= 1;
        } else if (bytes[i] == quote && depth == 0) {
          break;
        }
        i += 1;
      }
      i += 1;
    } else {
      i += 1;
    }
  }
  return state;
}

/// True when the identifier ending at `before` is an f-string or t-string prefix.
/// A replacement field in those may reuse the outer quote (PEP 701), so the
/// quote only ends the string outside `{...}`.
bool has_interpolation_prefix(std::string_view before) {
  size_t start = 0;
  // .rposition(|b| !(b.is_ascii_alphanumeric() || *b == b'_')).map_or(0, |p| p + 1)
  for (size_t p = before.size(); p > 0; --p) {
    const unsigned char b = static_cast<unsigned char>(before[p - 1]);
    if (!(rtk::str::is_ascii_alphanumeric(b) || b == '_')) {
      start = p;
      break;
    }
  }
  const std::string tail = rtk::str::to_ascii_lowercase(before.substr(start));
  return tail == "f" || tail == "fr" || tail == "rf" || tail == "t" || tail == "tr" ||
         tail == "rt";
}

/// Python has no block comments. `"""` opens a *string*, which may be a
/// docstring or an ordinary value, so it cannot be matched with the
/// line-oriented block-comment rules the other languages use: a line such as
/// `QUERY = """` both contains and "closes" the delimiter, and a single-line
/// docstring toggles the state once and never back.
///
/// Minimal keeps docstrings, so the only thing to remove here is `#` comments,
/// and the only state needed is whether we are inside a triple-quoted string.
std::string filter_python_minimal(std::string_view content) {
  std::string result;
  result.reserve(content.size());
  std::optional<std::string_view> open_string = std::nullopt;

  for (std::string_view line : rtk::str::lines(content)) {
    const std::string_view trimmed = rtk::str::trim(line);

    // Inside a string every line is literal text, including one that starts
    // with `#`.
    if (open_string.has_value()) {
      result.append(line);
      result.push_back('\n');
      open_string = advance_triple_quote(line, open_string);
      continue;
    }

    // A comment's contents are not code, so any delimiter in it is not real.
    if (rtk::str::starts_with(trimmed, '#')) {
      continue;
    }

    if (trimmed.empty()) {
      result.push_back('\n');
      continue;
    }

    result.append(line);
    result.push_back('\n');
    open_string = advance_triple_quote(line, std::nullopt);
  }

  const std::string replaced = MULTIPLE_BLANK_LINES().replace_all(result, "\n\n");
  return std::string(rtk::str::trim(replaced));
}

}  // namespace

std::string MinimalFilter::filter(std::string_view content, const Language& lang) const {
  if (lang == Language::Python) {
    return filter_python_minimal(content);
  }

  const CommentPatterns patterns = comment_patterns(lang);
  std::string result;
  result.reserve(content.size());
  bool in_block_comment = false;
  bool in_docstring = false;

  for (std::string_view line : rtk::str::lines(content)) {
    const std::string_view trimmed = rtk::str::trim(line);

    // Handle block comments
    if (patterns.block_start.has_value() && patterns.block_end.has_value()) {
      const std::string_view start = *patterns.block_start;
      const std::string_view end = *patterns.block_end;
      // starts_with, not contains: `/*` inside a string literal or
      // glob (e.g. "src/*.rs") must not open a comment block (#2385)
      if (!in_docstring && rtk::str::starts_with(trimmed, start) &&
          !rtk::str::starts_with(trimmed, patterns.doc_block_start.value_or("###"))) {
        in_block_comment = true;
      }
      if (in_block_comment) {
        if (rtk::str::contains(trimmed, end)) {
          in_block_comment = false;
        }
        continue;
      }
    }

    // Handle Python docstrings (keep them in minimal mode)
    if (lang == Language::Python && rtk::str::starts_with(trimmed, "\"\"\"")) {
      in_docstring = !in_docstring;
      result.append(line);
      result.push_back('\n');
      continue;
    }

    if (in_docstring) {
      result.append(line);
      result.push_back('\n');
      continue;
    }

    // Skip single-line comments (but keep doc comments)
    if (patterns.line.has_value() && rtk::str::starts_with(trimmed, *patterns.line)) {
      // Keep doc comments
      if (patterns.doc_line.has_value() && rtk::str::starts_with(trimmed, *patterns.doc_line)) {
        result.append(line);
        result.push_back('\n');
      }
      continue;
    }

    // Skip empty lines at this point, we'll normalize later
    if (trimmed.empty()) {
      result.push_back('\n');
      continue;
    }

    result.append(line);
    result.push_back('\n');
  }

  // Normalize multiple blank lines to max 2
  const std::string replaced = MULTIPLE_BLANK_LINES().replace_all(result, "\n\n");
  return std::string(rtk::str::trim(replaced));
}

std::string AggressiveFilter::filter(std::string_view content, const Language& lang) const {
  // Data formats (JSON, YAML, etc.) must never be code-filtered
  if (lang == Language::Data) {
    return MinimalFilter{}.filter(content, lang);
  }

  const std::string minimal = MinimalFilter{}.filter(content, lang);
  std::string result;
  result.reserve(minimal.size() / 2);
  int32_t brace_depth = 0;
  bool in_impl_body = false;

  for (std::string_view line : rtk::str::lines(minimal)) {
    const std::string_view trimmed = rtk::str::trim(line);

    // Always keep imports
    if (rtk::text::is_import_line(trimmed)) {
      result.append(line);
      result.push_back('\n');
      continue;
    }

    // Always keep function/struct/class signatures
    if (rtk::text::is_func_signature(trimmed)) {
      result.append(line);
      result.push_back('\n');
      in_impl_body = true;
      brace_depth = 0;
      continue;
    }

    // Track brace depth for implementation bodies
    const size_t open_braces = rtk::str::matches_count(trimmed, "{");
    const size_t close_braces = rtk::str::matches_count(trimmed, "}");

    if (in_impl_body) {
      brace_depth += static_cast<int32_t>(open_braces);
      brace_depth -= static_cast<int32_t>(close_braces);

      // Only keep the opening and closing braces
      if (brace_depth <= 1 &&
          (trimmed == "{" || trimmed == "}" || rtk::str::ends_with(trimmed, '{'))) {
        result.append(line);
        result.push_back('\n');
      }

      if (brace_depth <= 0) {
        in_impl_body = false;
        if (!trimmed.empty() && trimmed != "}") {
          result.append("    // ... implementation\n");
        }
      }
      continue;
    }

    // Keep type definitions, constants, etc.
    if (rtk::str::starts_with(trimmed, "const ") || rtk::str::starts_with(trimmed, "static ") ||
        rtk::str::starts_with(trimmed, "let ") || rtk::str::starts_with(trimmed, "pub const ") ||
        rtk::str::starts_with(trimmed, "pub static ")) {
      result.append(line);
      result.push_back('\n');
    }
  }

  return std::string(rtk::str::trim(result));
}

std::unique_ptr<FilterStrategy> get_filter(FilterLevel level) {
  switch (level) {
    case FilterLevel::None:
      return std::make_unique<NoFilter>();
    case FilterLevel::Minimal:
      return std::make_unique<MinimalFilter>();
    case FilterLevel::Aggressive:
      return std::make_unique<AggressiveFilter>();
  }
  // Rust's `match` here is exhaustive; C++ wants a value after the switch.
  rtk::panic("internal error: entered unreachable code");
}

}  // namespace rtk::core::filter
