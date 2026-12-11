//! Inspects JSON structure without showing values, saving tokens on large payloads.

#include "cmds/system/json_cmd.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/shell.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// `super::read::cat_label` is `cmds/system/read.rs`. The fallback below is Rust's one-line
// body for a build of this file before that module's header lands.
#if __has_include("cmds/system/read.hpp")
#include "cmds/system/read.hpp"
#define RTK_JSON_HAVE_READ 1
#endif

namespace rtk::cmds::system::json_cmd {

namespace {

#ifdef RTK_JSON_HAVE_READ
using rtk::cmds::system::read::cat_label;
#else
std::string cat_label(const rtk::Path& file) {
  return fmt::format("cat {}", rtk::core::shell::quote_word(file.to_string_lossy()));
}
#endif

/// serde_json's `Number` Display: the number's own JSON text.
std::string number_display(const rtk::json::Value& n) { return rtk::json::to_string(n); }

/// serde_json's `Number::is_i64`: a `PosInt` that fits an `i64`, or a `NegInt`.
bool number_is_i64(const rtk::json::Value& n) {
  if (n.is_number_unsigned()) return n.get<uint64_t>() <= static_cast<uint64_t>(INT64_MAX);
  if (n.is_number_integer()) return true;
  return false;
}

}  // namespace

/// Reject non-JSON files with a clear error before doing any I/O.
rtk::Result<rtk::Unit> detail::validate_json_extension(const rtk::Path& file) {
  const std::optional<std::string> ext_opt = file.extension();
  if (ext_opt.has_value()) {
    const std::string& ext = *ext_opt;
    std::optional<std::string_view> format_name;
    if (ext == "toml") {
      format_name = "TOML";
    } else if (ext == "yaml" || ext == "yml") {
      format_name = "YAML";
    } else if (ext == "xml") {
      format_name = "XML";
    } else if (ext == "csv") {
      format_name = "CSV";
    } else if (ext == "ini") {
      format_name = "INI";
    } else if (ext == "env") {
      format_name = "env";
    } else if (ext == "txt") {
      format_name = "plain text";
    } else {
      format_name = std::nullopt;
    }
    if (format_name.has_value()) {
      std::string msg = fmt::format(
          "{} is not a JSON file (detected {}). Use `rtk read` for non-JSON files.",
          file.display(), *format_name);
      const std::optional<std::string> file_name = file.file_name();
      if (ext == "toml" && file_name.has_value() && *file_name == "Cargo.toml") {
        msg.append(" Tip: use `rtk deps` for Cargo.toml.");
      }
      RTK_BAIL("{}", msg);
    }
  }
  return rtk::Ok();
}

/// Show JSON (compact with values by default, or keys-only with --keys-only)
rtk::Result<rtk::Unit> run(const rtk::Path& file, size_t max_depth, bool schema_only,
                           uint8_t verbose) {
  RTK_TRY_VOID(detail::validate_json_extension(file));
  core::tracking::TimedExecution timer = core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("Analyzing JSON: {}", file.display());
  }

  const std::string content = RTK_TRY(
      rtk::fs::read_to_string(file).with_context([&] {
        return fmt::format("Failed to read file: {}", file.display());
      }));

  const detail::Rendered rendered = RTK_TRY(detail::render_json(content, max_depth, schema_only));
  rtk::io::println("{}", rendered.text);
  timer.track(cat_label(file), "rtk json", content, rendered.text);
  return rtk::Ok();
}

/// Show JSON from stdin
rtk::Result<rtk::Unit> run_stdin(size_t max_depth, bool schema_only, uint8_t verbose) {
  core::tracking::TimedExecution timer = core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("Analyzing JSON from stdin");
  }

  const std::string content =
      RTK_TRY(rtk::io::stdin_read_to_string().context("Failed to read from stdin"));

  const detail::Rendered rendered = RTK_TRY(detail::render_json(content, max_depth, schema_only));
  rtk::io::println("{}", rendered.text);
  timer.track("cat - (stdin)", "rtk json -", content, rendered.text);
  return rtk::Ok();
}

namespace detail {

rtk::Result<Rendered> render_json(std::string_view content, size_t max_depth, bool schema_only) {
  content = rtk::core::utils::strip_leading_bom(content);
  if (schema_only) {
    // `--keys-only` asks for the structure without the values, so the raw
    // fallback prints every value back. Raw JSON is not a rendering of the
    // answer, so there is no pair for never_worse to compare: the schema
    // is the answer, and in compact form it is also smaller than the input
    // in practice. Bypassing the guard is therefore the only correct path.
    return Rendered{RTK_TRY(filter_json_string(content, max_depth)), false};
  }
  const std::string output = RTK_TRY(filter_json_compact(content, max_depth));
  const std::string_view shown = rtk::core::guard::never_worse(content, output);
  // never_worse hands back one of its two inputs (no allocation); compare
  // the pointers to tell which, instead of re-deriving the decision. Rust's
  // `std::ptr::eq` on two `&str` compares both the data pointer and the len,
  // which is what the two comparisons below spell.
  const bool borrowed = shown.data() == content.data() && shown.size() == content.size();
  if (borrowed) {
    return Rendered{std::string(content), true};
  }
  return Rendered{output, false};
}

}  // namespace detail

/// Parse a JSON string and return compact representation with values preserved.
/// Long strings are truncated, arrays are summarized.
rtk::Result<std::string> filter_json_compact(std::string_view json_str, size_t max_depth) {
  const rtk::json::Value value = RTK_TRY(
      rtk::core::utils::from_json_str<rtk::json::Value>(json_str).context("Failed to parse JSON"));
  return detail::compact_json(value, 0, max_depth);
}

namespace detail {

std::string compact_json(const rtk::json::Value& value, size_t depth, size_t max_depth) {
  const std::string indent = rtk::str::repeat("  ", depth);

  if (depth > max_depth) {
    return fmt::format("{}...", indent);
  }

  switch (value.type()) {
    case rtk::json::Value::value_t::null:
      return fmt::format("{}null", indent);
    case rtk::json::Value::value_t::boolean:
      return fmt::format("{}{}", indent, value.get<bool>());
    case rtk::json::Value::value_t::number_integer:
    case rtk::json::Value::value_t::number_unsigned:
    case rtk::json::Value::value_t::number_float:
      return fmt::format("{}{}", indent, number_display(value));
    case rtk::json::Value::value_t::string: {
      const std::string& s = value.get_ref<const std::string&>();
      if (s.size() > 80) {
        const size_t end = rtk::str::floor_char_boundary(s, 77);
        return fmt::format("{}\"{}\"...", indent, rtk::str::slice(s, 0, end));
      }
      return fmt::format("{}\"{}\"", indent, s);
    }
    case rtk::json::Value::value_t::array: {
      const rtk::json::Value::array_t& arr = value.get_ref<const rtk::json::Value::array_t&>();
      if (arr.empty()) {
        return fmt::format("{}[]", indent);
      } else if (arr.size() > 5) {
        const std::string first = compact_json(arr.at(0), depth + 1, max_depth);
        return fmt::format("{}[{}, ... +{} more]", indent, rtk::str::trim(first), arr.size() - 1);
      } else {
        std::vector<std::string> items;
        items.reserve(arr.size());
        for (const rtk::json::Value& v : arr) {
          items.push_back(compact_json(v, depth + 1, max_depth));
        }
        bool all_simple = true;
        for (const rtk::json::Value& v : arr) {
          const rtk::json::Value::value_t t = v.type();
          const bool simple = t == rtk::json::Value::value_t::null ||
                              t == rtk::json::Value::value_t::boolean ||
                              t == rtk::json::Value::value_t::number_integer ||
                              t == rtk::json::Value::value_t::number_unsigned ||
                              t == rtk::json::Value::value_t::number_float ||
                              t == rtk::json::Value::value_t::string;
          if (!simple) {
            all_simple = false;
            break;
          }
        }
        if (all_simple) {
          std::vector<std::string_view> inline_items;
          inline_items.reserve(items.size());
          for (const std::string& s : items) inline_items.push_back(rtk::str::trim(s));
          return fmt::format("{}[{}]", indent, rtk::str::join(inline_items, ", "));
        } else {
          std::vector<std::string> lines;
          lines.push_back(fmt::format("{}[", indent));
          for (const std::string& item : items) {
            lines.push_back(fmt::format("{},", item));
          }
          lines.push_back(fmt::format("{}]", indent));
          return rtk::str::join(lines, "\n");
        }
      }
    }
    case rtk::json::Value::value_t::object: {
      const rtk::json::Value::object_t& map = value.get_ref<const rtk::json::Value::object_t&>();
      if (map.empty()) {
        return fmt::format("{}{{}}", indent);
      } else {
        std::vector<std::string> lines;
        lines.push_back(fmt::format("{}{{", indent));
        std::vector<std::string> keys;
        keys.reserve(map.size());
        for (const auto& [key, _] : map) keys.push_back(key);
        std::sort(keys.begin(), keys.end());

        for (size_t i = 0; i < keys.size(); ++i) {
          const std::string& key = keys[i];
          const rtk::json::Value& val = map.at(key);
          const rtk::json::Value::value_t t = val.type();
          const bool is_simple = t == rtk::json::Value::value_t::null ||
                                 t == rtk::json::Value::value_t::boolean ||
                                 t == rtk::json::Value::value_t::number_integer ||
                                 t == rtk::json::Value::value_t::number_unsigned ||
                                 t == rtk::json::Value::value_t::number_float ||
                                 t == rtk::json::Value::value_t::string;

          if (is_simple) {
            const std::string val_str = compact_json(val, 0, max_depth);
            lines.push_back(fmt::format("{}  {}: {}", indent, key, rtk::str::trim(val_str)));
          } else {
            lines.push_back(fmt::format("{}  {}:", indent, key));
            lines.push_back(compact_json(val, depth + 1, max_depth));
          }

          if (i >= 20) {
            lines.push_back(fmt::format("{}  ... +{} more keys", indent, keys.size() - i - 1));
            break;
          }
        }
        lines.push_back(fmt::format("{}}}", indent));
        return rtk::str::join(lines, "\n");
      }
    }
    default:
      // serde_json's Value has no binary/discarded type; a Value built here never is one.
      rtk::panic("unreachable: compact_json value type");
  }
}

}  // namespace detail

/// Parse a JSON string and return its schema representation (types only, no values).
/// Useful for piping JSON from other commands (e.g., `gh api`, `curl`).
rtk::Result<std::string> filter_json_string(std::string_view json_str, size_t max_depth) {
  const rtk::json::Value value = RTK_TRY(
      rtk::core::utils::from_json_str<rtk::json::Value>(json_str).context("Failed to parse JSON"));
  return detail::extract_schema(value, 0, max_depth);
}

namespace detail {

std::string extract_schema(const rtk::json::Value& value, size_t depth, size_t max_depth) {
  if (depth > max_depth) {
    return "...";
  }

  switch (value.type()) {
    case rtk::json::Value::value_t::null:
      return "null";
    case rtk::json::Value::value_t::boolean:
      return "bool";
    case rtk::json::Value::value_t::number_integer:
    case rtk::json::Value::value_t::number_unsigned:
    case rtk::json::Value::value_t::number_float:
      return number_is_i64(value) ? "int" : "float";
    case rtk::json::Value::value_t::string: {
      const std::string& s = value.get_ref<const std::string&>();
      if (s.size() > 50) {
        return fmt::format("string[{}]", s.size());
      } else if (s.empty()) {
        return "string";
      } else if (rtk::str::starts_with(s, "http")) {
        return "url";
      } else if (rtk::str::contains(s, '-') && s.size() == 10) {
        return "date?";
      } else {
        return "string";
      }
    }
    case rtk::json::Value::value_t::array: {
      const rtk::json::Value::array_t& arr = value.get_ref<const rtk::json::Value::array_t&>();
      if (arr.empty()) {
        return "[]";
      } else {
        const std::string first_schema = extract_schema(arr.at(0), depth + 1, max_depth);
        if (arr.size() == 1) {
          return fmt::format("[{}]", first_schema);
        } else {
          return fmt::format("[{}] ({})", first_schema, arr.size());
        }
      }
    }
    case rtk::json::Value::value_t::object: {
      const rtk::json::Value::object_t& map = value.get_ref<const rtk::json::Value::object_t&>();
      if (map.empty()) {
        return "{}";
      } else {
        std::vector<std::string> keys;
        keys.reserve(map.size());
        for (const auto& [key, _] : map) keys.push_back(key);
        std::sort(keys.begin(), keys.end());

        std::vector<std::string> parts;
        for (size_t i = 0; i < keys.size(); ++i) {
          if (i >= MAX_SCHEMA_KEYS) {
            parts.push_back(fmt::format("...+{}", keys.size() - i));
            break;
          }
          const std::string& key = keys[i];
          const std::string val_schema = extract_schema(map.at(key), depth + 1, max_depth);
          parts.push_back(fmt::format("{}:{}", schema_key(key), val_schema));
        }
        return fmt::format("{{{}}}", rtk::str::join(parts, ","));
      }
    }
    default:
      rtk::panic("unreachable: extract_schema value type");
  }
}

/// A key that could be read as schema syntax (empty, a delimiter, a `...`
/// marker, whitespace or a control character) is printed JSON-quoted; any
/// other key stays bare.
std::string schema_key(std::string_view key) {
  const bool bare = !key.empty() && !rtk::str::starts_with(key, "...") &&
                    !rtk::str::contains_if(key, [](char32_t c) {
                      return rtk::str::is_whitespace(c) || rtk::str::is_control(c) || c == U',' ||
                             c == U':' || c == U'{' || c == U'}' || c == U'[' || c == U']' ||
                             c == U'"' || c == U'\\';
                    });
  if (bare) {
    return std::string(key);
  }
  return rtk::json::to_string(rtk::json::Value(std::string(key)));
}

}  // namespace detail

}  // namespace rtk::cmds::system::json_cmd
