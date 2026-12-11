//! Reads user settings from config.toml.

#include "core/config.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::core::config {
namespace {

// ── serde's error text ───────────────────────────────────────────────────────
//
// Rust's `toml::from_str` reports a deserialisation failure as serde's message
// ("invalid type: integer `5`, expected a boolean") followed by the path of the
// key it was reading ("in `display.colors`"). The path lives in a `String` the
// caller assembles, so every reader below takes it.

/// serde's `Unexpected` for a TOML node, as its `Display` prints it.
std::string unexpected(const toml::node& node) {
  if (const auto* b = node.as_boolean()) return fmt::format("boolean `{}`", b->get());
  if (const auto* i = node.as_integer()) return fmt::format("integer `{}`", i->get());
  if (const auto* f = node.as_floating_point()) {
    return fmt::format("floating point `{}`", rtk::str::display_f64(f->get()));
  }
  if (const auto* s = node.as_string()) return fmt::format("string {:?}", s->get());
  if (node.is_array()) return "sequence";
  if (node.is_table()) return "map";
  return "datetime";
}

/// `in `a.b`` — the trailer serde appends when it knows which key failed.
std::string with_path(std::string message, std::string_view path) {
  if (path.empty()) return message;
  return message + "\nin `" + std::string(path) + "`";
}

rtk::Error type_error(std::string_view path, const toml::node& node, std::string_view expected) {
  return rtk::Error::msg(
      with_path(fmt::format("invalid type: {}, expected {}", unexpected(node), expected), path));
}

rtk::Error missing_field(std::string_view path, std::string_view key) {
  return rtk::Error::msg(with_path(fmt::format("missing field `{}`", key), path));
}

rtk::Error value_error(std::string_view path, std::string_view message) {
  return rtk::Error::msg(with_path(std::string(message), path));
}

/// The key of a table, or nullptr when it is absent. serde reads a struct's
/// fields by name from the table that represents it.
const toml::node* field(const toml::table& table, std::string_view key) {
  return table.get(key);
}

/// A field of a struct (`colors: bool`): present and of the right type, or an
/// error naming it.
rtk::Result<bool> read_bool(const toml::table& table, std::string_view key, std::string_view path) {
  const toml::node* node = field(table, key);
  if (!node) return rtk::Err(missing_field(path, key));
  if (const auto* b = node->as_boolean()) return b->get();
  return rtk::Err(type_error(path.empty() ? key : fmt::format("{}.{}", path, key), *node,
                             "a boolean"));
}

/// serde's `deserialize_u64` for a Rust `usize`: a TOML integer in range, and a
/// negative one is `invalid value` rather than `invalid type`.
rtk::Result<size_t> as_usize(const toml::node& node, std::string_view path) {
  const auto* i = node.as_integer();
  if (!i) return rtk::Err(type_error(path, node, "usize"));
  const int64_t n = i->get();
  if (n < 0) {
    return rtk::Err(value_error(path, fmt::format("invalid value: integer `{}`, expected usize", n)));
  }
  return static_cast<size_t>(n);
}

rtk::Result<size_t> read_usize(const toml::table& table, std::string_view key,
                               std::string_view path) {
  const toml::node* node = field(table, key);
  if (!node) return rtk::Err(missing_field(path, key));
  return as_usize(*node, fmt::format("{}.{}", path, key));
}

rtk::Result<uint32_t> read_u32(const toml::table& table, std::string_view key,
                               std::string_view path) {
  const toml::node* node = field(table, key);
  if (!node) return rtk::Err(missing_field(path, key));
  const std::string at = fmt::format("{}.{}", path, key);
  const auto* i = node->as_integer();
  if (!i) return rtk::Err(type_error(at, *node, "u32"));
  const int64_t n = i->get();
  if (n < 0 || n > 0xFFFFFFFFLL) {
    return rtk::Err(value_error(at, fmt::format("invalid value: integer `{}`, expected u32", n)));
  }
  return static_cast<uint32_t>(n);
}

/// `Vec<String>`: a TOML array whose elements are all strings.
rtk::Result<std::vector<std::string>> read_string_vec(const toml::table& table,
                                                      std::string_view key,
                                                      std::string_view path) {
  const toml::node* node = field(table, key);
  if (!node) return rtk::Err(missing_field(path, key));
  const std::string at = fmt::format("{}.{}", path, key);
  const toml::array* array = node->as_array();
  if (!array) return rtk::Err(type_error(at, *node, "a sequence"));
  std::vector<std::string> out;
  out.reserve(array->size());
  for (const toml::node& element : *array) {
    const auto* s = element.as_string();
    if (!s) return rtk::Err(type_error(at, element, "a string"));
    out.push_back(s->get());
  }
  return out;
}

/// `PathBuf`: serde's `expected path string`.
rtk::Result<rtk::PathBuf> as_path(const toml::node& node, std::string_view path) {
  const auto* s = node.as_string();
  if (!s) return rtk::Err(type_error(path, node, "path string"));
  return rtk::PathBuf(s->get());
}

/// A value that is not the table serde needs to read a struct's fields from.
/// serde's derived `Deserialize` also accepts a sequence of the fields in
/// declaration order (`tracking = [true, 90]`); that arm is not translated, so a
/// sequence is reported as the wrong length, as serde would for a short one.
rtk::Error struct_type_error(std::string_view path, const toml::node& node,
                             std::string_view name, size_t field_count) {
  if (const toml::array* array = node.as_array()) {
    // A struct also deserialises from a sequence of its fields taken in
    // declaration order, so serde reads the elements as those fields, in turn,
    // and complains about whichever does not fit: an element that is not a
    // sequence where one belongs (`hooks = ["curl"]`) is a type error naming
    // the element, and anything else is the sequence's own length.
    for (const toml::node& element : *array) {
      if (element.is_array() || element.is_table()) continue;
      return type_error(path, element, "a sequence");
    }
    return rtk::Error::msg(with_path(
        fmt::format("invalid length {}, expected struct {} with {} elements", array->size(), name,
                    field_count),
        path));
  }
  return type_error(path, node, fmt::format("struct {}", name));
}


}  // namespace

// #[derive(Debug, Default, Serialize, Deserialize)]
rtk::Result<HooksConfig> HooksConfig::from_toml(const toml::table& value) {
  // `#[serde(default)]` on both fields: a missing key means the default.
  HooksConfig out;
  if (const toml::node* node = field(value, "exclude_commands")) {
    const toml::array* array = node->as_array();
    if (!array) return rtk::Err(type_error("hooks.exclude_commands", *node, "a sequence"));
    out.exclude_commands.clear();
    for (const toml::node& element : *array) {
      const auto* s = element.as_string();
      if (!s) return rtk::Err(type_error("hooks.exclude_commands", element, "a string"));
      out.exclude_commands.push_back(s->get());
    }
  }
  if (const toml::node* node = field(value, "transparent_prefixes")) {
    const toml::array* array = node->as_array();
    if (!array) return rtk::Err(type_error("hooks.transparent_prefixes", *node, "a sequence"));
    out.transparent_prefixes.clear();
    for (const toml::node& element : *array) {
      const auto* s = element.as_string();
      if (!s) return rtk::Err(type_error("hooks.transparent_prefixes", element, "a string"));
      out.transparent_prefixes.push_back(s->get());
    }
  }
  return out;
}

toml::table HooksConfig::to_toml() const {
  toml::table out;
  toml::array commands;
  for (const std::string& command : exclude_commands) commands.push_back(command);
  out.insert("exclude_commands", std::move(commands));
  toml::array prefixes;
  for (const std::string& prefix : transparent_prefixes) prefixes.push_back(prefix);
  out.insert("transparent_prefixes", std::move(prefixes));
  return out;
}

// #[derive(Debug, Serialize, Deserialize)]
rtk::Result<TrackingConfig> TrackingConfig::from_toml(const toml::table& value) {
  TrackingConfig out;
  out.enabled = RTK_TRY(read_bool(value, "enabled", "tracking"));
  out.history_days = RTK_TRY(read_u32(value, "history_days", "tracking"));
  if (const toml::node* node = field(value, "database_path")) {
    out.database_path = RTK_TRY(as_path(*node, "tracking.database_path"));
  }
  return out;
}

toml::table TrackingConfig::to_toml() const {
  toml::table out;
  out.insert("enabled", enabled);
  out.insert("history_days", static_cast<int64_t>(history_days));
  // #[serde(skip_serializing_if = "Option::is_none")]
  if (database_path) out.insert("database_path", database_path->to_string_lossy());
  return out;
}

// #[derive(Debug, Serialize, Deserialize)]
rtk::Result<DisplayConfig> DisplayConfig::from_toml(const toml::table& value) {
  DisplayConfig out;
  out.colors = RTK_TRY(read_bool(value, "colors", "display"));
  out.emoji = RTK_TRY(read_bool(value, "emoji", "display"));
  out.max_width = RTK_TRY(read_usize(value, "max_width", "display"));
  return out;
}

toml::table DisplayConfig::to_toml() const {
  toml::table out;
  out.insert("colors", colors);
  out.insert("emoji", emoji);
  out.insert("max_width", static_cast<int64_t>(max_width));
  return out;
}

// #[derive(Debug, Serialize, Deserialize)]
rtk::Result<FilterConfig> FilterConfig::from_toml(const toml::table& value) {
  FilterConfig out;
  out.ignore_dirs = RTK_TRY(read_string_vec(value, "ignore_dirs", "filters"));
  out.ignore_files = RTK_TRY(read_string_vec(value, "ignore_files", "filters"));
  return out;
}

toml::table FilterConfig::to_toml() const {
  toml::table out;
  toml::array dirs;
  for (const std::string& dir : ignore_dirs) dirs.push_back(dir);
  out.insert("ignore_dirs", std::move(dirs));
  toml::array files;
  for (const std::string& file : ignore_files) files.push_back(file);
  out.insert("ignore_files", std::move(files));
  return out;
}

// #[derive(Debug, Serialize, Deserialize)]
rtk::Result<LimitsConfig> LimitsConfig::from_toml(const toml::table& value) {
  LimitsConfig out;
  out.grep_max_results = RTK_TRY(read_usize(value, "grep_max_results", "limits"));
  out.grep_max_per_file = RTK_TRY(read_usize(value, "grep_max_per_file", "limits"));
  out.status_max_files = RTK_TRY(read_usize(value, "status_max_files", "limits"));
  out.status_max_untracked = RTK_TRY(read_usize(value, "status_max_untracked", "limits"));
  out.passthrough_max_chars = RTK_TRY(read_usize(value, "passthrough_max_chars", "limits"));
  return out;
}

toml::table LimitsConfig::to_toml() const {
  toml::table out;
  out.insert("grep_max_results", static_cast<int64_t>(grep_max_results));
  out.insert("grep_max_per_file", static_cast<int64_t>(grep_max_per_file));
  out.insert("status_max_files", static_cast<int64_t>(status_max_files));
  out.insert("status_max_untracked", static_cast<int64_t>(status_max_untracked));
  out.insert("passthrough_max_chars", static_cast<int64_t>(passthrough_max_chars));
  return out;
}

// #[derive(Debug, Serialize, Deserialize, Default)]
// #[serde(default)]
rtk::Result<LegacyTeeConfig> LegacyTeeConfig::from_toml(const toml::table& value) {
  LegacyTeeConfig out;
  if (const toml::node* node = field(value, "enabled")) {
    const auto* b = node->as_boolean();
    if (!b) return rtk::Err(type_error("tee.enabled", *node, "a boolean"));
    out.enabled = b->get();
  }
  if (const toml::node* node = field(value, "mode")) {
    const auto* s = node->as_string();
    if (!s) return rtk::Err(type_error("tee.mode", *node, "a string"));
    out.mode = s->get();
  }
  if (const toml::node* node = field(value, "max_files")) {
    out.max_files = RTK_TRY(as_usize(*node, "tee.max_files"));
  }
  if (const toml::node* node = field(value, "max_file_size")) {
    out.max_file_size = RTK_TRY(as_usize(*node, "tee.max_file_size"));
  }
  if (const toml::node* node = field(value, "directory")) {
    out.directory = RTK_TRY(as_path(*node, "tee.directory"));
  }
  return out;
}

toml::table LegacyTeeConfig::to_toml() const {
  toml::table out;
  if (enabled) out.insert("enabled", *enabled);
  if (mode) out.insert("mode", *mode);
  if (max_files) out.insert("max_files", static_cast<int64_t>(*max_files));
  if (max_file_size) out.insert("max_file_size", static_cast<int64_t>(*max_file_size));
  if (directory) out.insert("directory", directory->to_string_lossy());
  return out;
}

// ---------------------------------------------------------------------------
// The legacy `[tee]` migration
// ---------------------------------------------------------------------------

namespace {

struct LegacyMapping {
  std::optional<rtk::core::retriever::RecoveryMode> mode;
  std::optional<bool> tee_on_success;
  std::optional<size_t> tee_max_files;
  std::optional<size_t> tee_max_file_size;
  std::optional<rtk::PathBuf> tee_directory;
};

/// The single source of truth for mapping a legacy `[tee]` section onto
/// `[retriever]`, shared by `Config::load()` and `rtk config recall` so the
/// two paths can never disagree on the same input.
LegacyMapping map_legacy_tee(const LegacyTeeConfig& tee, bool has_retriever,
                             const std::vector<std::string>& explicit_retriever_keys) {
  using rtk::core::retriever::RecoveryMode;
  const auto explicit_key = [&](std::string_view key) {
    return std::any_of(explicit_retriever_keys.begin(), explicit_retriever_keys.end(),
                       [&](const std::string& k) { return k == key; });
  };
  std::optional<RecoveryMode> mode;
  if (has_retriever) {
    mode = std::nullopt;
  } else if (tee.enabled == std::optional<bool>(false) || tee.mode == std::optional<std::string>("never")) {
    mode = RecoveryMode::Disabled;
  } else {
    mode = RecoveryMode::Tee;
  }
  LegacyMapping mapping;
  mapping.mode = mode;
  mapping.tee_on_success = (tee.mode == std::optional<std::string>("always") &&
                            !explicit_key("tee_on_success"))
                               ? std::optional<bool>(true)
                               : std::nullopt;
  if (tee.max_files && !explicit_key("tee_max_files")) mapping.tee_max_files = tee.max_files;
  if (tee.max_file_size && !explicit_key("tee_max_file_size")) {
    mapping.tee_max_file_size = tee.max_file_size;
  }
  if (tee.directory && !explicit_key("tee_directory")) mapping.tee_directory = tee.directory;
  return mapping;
}

}  // namespace

rtk::Result<Config> Config::from_toml(std::string_view content) {
  toml::parse_result parsed = toml::parse(content);
  if (!parsed) {
    // Rust renders the parser's diagnostic with the offending line and a caret;
    // toml++ describes the same failure in its own words (see the report).
    return rtk::Err(rtk::Error::msg(
        fmt::format("TOML parse error: {}", parsed.error().description())));
  }
  const toml::table& value = parsed.table();

  // `value.get("retriever").and_then(|r| r.as_table()).map(|t| t.keys()...)`
  std::vector<std::string> explicit_keys;
  const toml::node* retriever_node = value.get("retriever");
  if (retriever_node) {
    if (const toml::table* retriever_table = retriever_node->as_table()) {
      // `t.keys().cloned().collect()`: the key names, not their values.
      for (const auto& [key, node] : *retriever_table) {
        (void)node;
        explicit_keys.emplace_back(key.str());
      }
    }
  }
  const bool has_retriever = retriever_node != nullptr;
  Config config = RTK_TRY(Config::from_toml(value));
  config.migrate_legacy_tee(has_retriever, explicit_keys);
  return config;
}

rtk::Result<Config> Config::from_toml(const toml::table& value) {
  // Every field carries `#[serde(default)]`: an absent key is the default, a
  // present one must be the field's own type.
  Config out;
  if (const toml::node* node = value.get("tracking")) {
    const toml::table* inner = node->as_table();
    if (!inner) return rtk::Err(struct_type_error("tracking", *node, "TrackingConfig", 3));
    out.tracking = RTK_TRY(TrackingConfig::from_toml(*inner));
  }
  if (const toml::node* node = value.get("display")) {
    const toml::table* inner = node->as_table();
    if (!inner) return rtk::Err(struct_type_error("display", *node, "DisplayConfig", 3));
    out.display = RTK_TRY(DisplayConfig::from_toml(*inner));
  }
  if (const toml::node* node = value.get("filters")) {
    const toml::table* inner = node->as_table();
    if (!inner) return rtk::Err(struct_type_error("filters", *node, "FilterConfig", 2));
    out.filters = RTK_TRY(FilterConfig::from_toml(*inner));
  }
  if (const toml::node* node = value.get("retriever")) {
    const toml::table* inner = node->as_table();
    if (!inner) return rtk::Err(struct_type_error("retriever", *node, "RetrieverConfig", 10));
    out.retriever = RTK_TRY(rtk::core::retriever::RetrieverConfig::from_toml(*inner));
  }
  if (const toml::node* node = value.get("tee")) {
    const toml::table* inner = node->as_table();
    if (!inner) return rtk::Err(struct_type_error("tee", *node, "LegacyTeeConfig", 5));
    out.tee = RTK_TRY(LegacyTeeConfig::from_toml(*inner));
  }
  // `#[serde(skip)]`: never read from the file.
  out.migrated_from_legacy_tee = false;
  out.legacy_tee_fields_merged = false;
  if (const toml::node* node = value.get("hooks")) {
    const toml::table* inner = node->as_table();
    if (!inner) return rtk::Err(struct_type_error("hooks", *node, "HooksConfig", 2));
    out.hooks = RTK_TRY(HooksConfig::from_toml(*inner));
  }
  if (const toml::node* node = value.get("limits")) {
    const toml::table* inner = node->as_table();
    if (!inner) return rtk::Err(struct_type_error("limits", *node, "LimitsConfig", 5));
    out.limits = RTK_TRY(LimitsConfig::from_toml(*inner));
  }
  return out;
}

toml::table Config::to_toml() const {
  // `#[serde(skip)]` on both migration flags, and `skip_serializing_if` on the
  // legacy `tee`: neither reaches the file.
  toml::table out;
  out.insert("tracking", tracking.to_toml());
  out.insert("display", display.to_toml());
  out.insert("filters", filters.to_toml());
  out.insert("retriever", retriever.to_toml());
  out.insert("hooks", hooks.to_toml());
  out.insert("limits", limits.to_toml());
  return out;
}

void Config::migrate_legacy_tee(bool has_retriever,
                                const std::vector<std::string>& explicit_retriever_keys) {
  using rtk::core::retriever::RecoveryMode;
  if (!tee) return;
  LegacyTeeConfig legacy = std::move(*tee);
  tee.reset();
  const LegacyMapping mapping = map_legacy_tee(legacy, has_retriever, explicit_retriever_keys);
  rtk::core::retriever::RetrieverConfig& r = retriever;
  if (mapping.mode) {
    r.mode = *mapping.mode;
    if (*mapping.mode == RecoveryMode::Tee) migrated_from_legacy_tee = true;
  }
  if (mapping.tee_on_success) r.tee_on_success = *mapping.tee_on_success;
  const bool merged = mapping.tee_max_files.has_value() ||
                      mapping.tee_max_file_size.has_value() || mapping.tee_directory.has_value();
  if (mapping.tee_max_files) r.tee_max_files = *mapping.tee_max_files;
  if (mapping.tee_max_file_size) r.tee_max_file_size = *mapping.tee_max_file_size;
  if (mapping.tee_directory) r.tee_directory = *mapping.tee_directory;
  if (has_retriever && merged) legacy_tee_fields_merged = true;
}

// ---------------------------------------------------------------------------
// Config::load / save / create_default
// ---------------------------------------------------------------------------

rtk::Result<Config> Config::load() {
  rtk::PathBuf path = RTK_TRY(get_config_path());

  if (path.exists()) {
    std::string content = RTK_TRY(rtk::fs::read_to_string(path));
    return Config::from_toml(content);
  }
  return Config{};
}

rtk::Result<rtk::Unit> Config::save() const {
  rtk::PathBuf path = RTK_TRY(get_config_path());

  if (std::optional<rtk::Path> parent = path.parent()) {
    RTK_TRY_VOID(rtk::fs::create_dir_all(*parent));
  }

  std::string content = pretty_document(*this);
  RTK_TRY_VOID(rtk::fs::write(path, content));
  return rtk::Ok();
}

rtk::Result<rtk::PathBuf> Config::create_default() {
  Config config = Config{};
  RTK_TRY_VOID(config.save());
  return RTK_TRY(get_config_path());
}


// ---------------------------------------------------------------------------
// `toml::to_string_pretty`
// ---------------------------------------------------------------------------
//
// A port of the `toml` crate's pretty document serializer (ser/document's
// `Buffer` and `Serializer`, plus toml_writer). The crate keeps two strings:
// the root table's key/value pairs, and — for every nested table — the block
// starting with its `[header]`, which it splices in at the point where the
// table's first child began. A root key's value is written in place; a nested
// table's block is written where its parent's body started, so a table always
// follows its parent's own keys and comes before the parent's later ones.
//
// `Config` is a root with six nested tables, each holding only scalars and
// arrays, so the port keeps the same shape: a root body (empty here) and one
// block per table, each block prefixed with a newline when it is not at the
// very start of the output.

namespace {

/// toml_writer's `TomlStringBuilder::as_default()`: the shortest of the forms
/// that can represent the string, preferring the basic `"..."` one. These
/// fields hold paths, globs and command names, none of which carry a newline,
/// a `'`, a `"`, a control character or a backslash, so all of them take the
/// basic form; the escape table below is the crate's.
std::string toml_string(std::string_view s) {
  // A value that is a subset of every encoding (`[A-Za-z0-9_-./: ]`) could be
  // a literal `'...'`, but the crate asks for a basic string first when nothing
  // needs escaping, so the order only matters for the strings that do.
  bool needs_escape = false;
  bool has_single_quote = false;
  bool has_double_quote = false;
  for (const char c : s) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (c == '\\' || u <= 0x1f || u == 0x7f) needs_escape = true;
    if (c == '\'') has_single_quote = true;
    if (c == '"') has_double_quote = true;
  }
  if (!needs_escape && !has_double_quote) return "\"" + std::string(s) + "\"";
  if (!needs_escape && has_single_quote) return "'" + std::string(s) + "'";

  std::string out;
  out.push_back('"');
  for (const char c : s) {
    const unsigned char u = static_cast<unsigned char>(c);
    switch (c) {
      case '\x08': out += "\\b"; break;
      case '\t': out += "\\t"; break;
      case '\n': out += "\\n"; break;
      case '\x0c': out += "\\f"; break;
      case '\r': out += "\\r"; break;
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      default:
        if (u <= 0x1f || u == 0x7f) {
          out += fmt::format("\\u{:04X}", static_cast<unsigned int>(u));
        } else {
          out.push_back(c);
        }
    }
  }
  out.push_back('"');
  return out;
}

/// toml_writer's key encoding: bare when every byte is `A-Za-z0-9_-` (and the
/// key is not empty), otherwise a basic-quoted string.
std::string toml_key(std::string_view key) {
  const bool bare = !key.empty() && std::all_of(key.begin(), key.end(), [](char c) {
                      return rtk::str::is_ascii_alphanumeric(c) || c == '-' || c == '_';
                    });
  if (bare) return std::string(key);
  return toml_string(key);
}

/// A scalar (or inline) value as toml_writer's `WriteTomlValue` prints it.
std::string toml_value(const toml::node& node) {
  if (const auto* b = node.as_boolean()) return b->get() ? "true" : "false";
  if (const auto* i = node.as_integer()) return fmt::format("{}", i->get());
  if (const auto* f = node.as_floating_point()) {
    const double v = f->get();
    if (std::isnan(v)) return v < 0 ? "-nan" : "nan";
    if (v == 0.0) return std::signbit(v) ? "-0.0" : "0.0";
    const std::string digits = rtk::str::display_f64(v);
    if (digits.find('.') == std::string::npos && digits.find('e') == std::string::npos &&
        digits.find("inf") == std::string::npos) {
      return digits + ".0";
    }
    return digits;
  }
  if (const auto* s = node.as_string()) return toml_string(s->get());
  return "";
}

/// `SerializeValueArray`: `[]`, `["x"]`, or — pretty, with two or more elements
/// — one element per line, four spaces in, a comma after each, `]` on its own
/// line. A single element is inline (`["x"]`), the crate requiring `2 <= len`.
std::string pretty_value(const toml::node& node) {
  const toml::array* array = node.as_array();
  if (!array) return toml_value(node);
  const bool multiline = array->size() >= 2;
  std::string out = "[";
  if (multiline) {
    for (const toml::node& element : *array) {
      out += "\n    ";
      out += toml_value(element);
      out += ",";
    }
    out += "\n]";
    return out;
  }
  bool first = true;
  for (const toml::node& element : *array) {
    if (!first) out += ", ";
    out += toml_value(element);
    first = false;
  }
  out += "]";
  return out;
}

/// `Buffer::ensure_body`'s table header: a nested table's block opens with a
/// newline unless it is at the very start of the output, then `[header]` and a
/// newline, then its keys **in the order the Rust struct declares them** — a
/// `toml::table` iterates its keys sorted, which is why the caller names them.
void write_table(std::string& out, const toml::table& table, std::string_view header,
                 const std::vector<std::string_view>& keys, bool& started) {
  if (started) out += "\n";
  started = true;
  out += "[";
  out += header;
  out += "]\n";
  for (const std::string_view key : keys) {
    const toml::node* node = table.get(key);
    // `to_toml` omits a `skip_serializing_if` field that is None.
    if (!node) continue;
    out += toml_key(key);
    out += " = ";
    out += pretty_value(*node);
    out += "\n";
  }
}

}  // namespace

std::string pretty_document(const Config& config) {
  // The order is `Config`'s declaration order, which is what serde emits: the
  // legacy `tee` and the two migration flags carry `#[serde(skip)]` /
  // `skip_serializing_if` and never appear.
  std::string out;
  bool started = false;
  write_table(out, config.tracking.to_toml(), "tracking",
              {"enabled", "history_days", "database_path"}, started);
  write_table(out, config.display.to_toml(), "display", {"colors", "emoji", "max_width"}, started);
  write_table(out, config.filters.to_toml(), "filters", {"ignore_dirs", "ignore_files"}, started);
  write_table(out, config.retriever.to_toml(), "retriever",
              {"mode", "max_entry_bytes", "max_entries", "retention_days", "compression",
               "database_path", "tee_max_files", "tee_max_file_size", "tee_directory",
               "tee_on_success"},
              started);
  write_table(out, config.hooks.to_toml(), "hooks",
              {"exclude_commands", "transparent_prefixes"}, started);
  write_table(out, config.limits.to_toml(), "limits",
              {"grep_max_results", "grep_max_per_file", "status_max_files",
               "status_max_untracked", "passthrough_max_chars"},
              started);
  return out;
}

rtk::Result<rtk::PathBuf> get_config_path() {
  std::optional<rtk::PathBuf> rtk_dir = rtk::core::user_dirs::config();
  if (!rtk_dir) rtk_dir = rtk::PathBuf(".").join(std::string(rtk::core::constants::RTK_DATA_DIR));
  return rtk_dir->join(std::string(rtk::core::constants::CONFIG_TOML));
}

// ---------------------------------------------------------------------------
// `apply_recall_mode`: the toml_edit rewrite behind `rtk config recall`
// ---------------------------------------------------------------------------
//
// Rust parses config.toml into a toml_edit document, removes the `tee` table,
// makes `retriever` a table, writes `mode` into it, copies the legacy `[tee]`
// fields across, and prints the document back. toml_edit keeps every byte it was
// not asked to change — comments, spacing, key order — which the Rust tests
// assert. The rules below were established by running the crate on each shape
// the tests use, and reproduce its output on all of them:
//
//  * The document prints its top-level key/values first, in source order, then
//    its `[tables]`, each as `[header]`, its keys, a newline.
//  * A table's blank and comment lines are its prefix and print verbatim; a
//    table without one prints "\n" before its header instead, unless it is the
//    first thing in the output (no top-level keys ahead of it, no earlier
//    table).
//  * Removing a table takes its prefix with it, so a comment above `[tee]`
//    disappears while one above a surviving table stays.
//  * Rewriting a value keeps the key's spacing: `mode   =   "sqlite"` prints
//    `mode   = "tee"` — the whitespace before `=` stays, the one after becomes a
//    single space, and a trailing comment is dropped.
//  * Replacing a non-table `retriever` keeps the key's decor, which for a header
//    is the space before `=`: `retriever = "sqlite"` becomes `[retriever ]`.
//  * A dotted key (`retriever.mode = ..`) is a table to the edit: the same path
//    is rewritten, or a new dotted key joins it.
//  * An inline table (`retriever = { .. }`) takes the key before its closing
//    brace.
//  * Blank and comment lines after the last table print at the very end.

namespace {

/// A line that carries no TOML data: blank, or a comment.
bool is_blank_or_comment(std::string_view line) {
  const std::string_view trimmed = rtk::str::trim_start(line);
  return trimmed.empty() || trimmed.front() == '#';
}

/// The parts of a dotted key or header path (`a.b."c d"`), unquoted.
std::vector<std::string> path_parts(std::string_view inner) {
  std::vector<std::string> parts;
  std::string current;
  bool quoted = false;
  char quote = 0;
  for (const char c : inner) {
    if (quoted) {
      if (c == quote) {
        quoted = false;
      } else {
        current.push_back(c);
      }
      continue;
    }
    if (c == '"' || c == '\'') {
      quoted = true;
      quote = c;
      continue;
    }
    if (c == '.') {
      parts.push_back(std::string(rtk::str::trim(current)));
      current.clear();
      continue;
    }
    current.push_back(c);
  }
  parts.push_back(std::string(rtk::str::trim(current)));
  return parts;
}

/// The bracket depth a line adds, outside quotes and past a trailing comment: a
/// table header can only start where the running total is zero.
int bracket_delta(std::string_view line) {
  int delta = 0;
  bool quoted = false;
  char quote = 0;
  for (const char c : line) {
    if (quoted) {
      if (c == quote) quoted = false;
      continue;
    }
    if (c == '"' || c == '\'') {
      quoted = true;
      quote = c;
      continue;
    }
    if (c == '#') break;
    if (c == '[' || c == '{') ++delta;
    if (c == ']' || c == '}') --delta;
  }
  return delta;
}

/// A `[a.b]` header at the start of a line.
struct Header {
  std::vector<std::string> parts;
  std::string leading;  // the whitespace before `[`, kept as it came
  std::string inner;    // the path as written, inside the brackets
  std::string suffix;   // everything after `]`, e.g. ` # comment`
};

std::optional<Header> table_header(std::string_view line) {
  const std::string_view trimmed = rtk::str::trim_start(line);
  if (trimmed.size() < 2 || trimmed.front() != '[') return std::nullopt;
  const size_t open = trimmed[1] == '[' ? 2 : 1;
  size_t close = std::string_view::npos;
  bool quoted = false;
  char quote = 0;
  for (size_t i = open; i < trimmed.size(); ++i) {
    const char c = trimmed[i];
    if (quoted) {
      if (c == quote) quoted = false;
      continue;
    }
    if (c == '"' || c == '\'') {
      quoted = true;
      quote = c;
      continue;
    }
    if (c == ']') {
      close = i;
      break;
    }
  }
  if (close == std::string_view::npos) return std::nullopt;
  const std::string_view rest = rtk::str::trim_start(trimmed.substr(close + 1));
  if (!rest.empty() && rest.front() != '#') return std::nullopt;
  Header out;
  out.leading = std::string(line.substr(0, line.size() - trimmed.size()));
  out.inner = std::string(rtk::str::trim(trimmed.substr(open, close - open)));
  if (out.inner.empty()) return std::nullopt;
  out.parts = path_parts(out.inner);
  out.suffix = std::string(trimmed.substr(close + 1));
  return out;
}

/// A `key = value` line: its path, the key as written, the whitespace that
/// follows the key, and where the `=` sits.
struct Keyval {
  std::vector<std::string> parts;
  std::string key_text;
  std::string spacing;
  size_t sep = 0;
};

std::optional<Keyval> keyval_line(std::string_view line) {
  const std::string_view trimmed = rtk::str::trim_start(line);
  if (trimmed.empty() || trimmed.front() == '#' || trimmed.front() == '[') return std::nullopt;
  bool quoted = false;
  char quote = 0;
  size_t sep = std::string_view::npos;
  for (size_t i = 0; i < trimmed.size(); ++i) {
    const char c = trimmed[i];
    if (quoted) {
      if (c == quote) quoted = false;
      continue;
    }
    if (c == '"' || c == '\'') {
      quoted = true;
      quote = c;
      continue;
    }
    if (c == '#') return std::nullopt;
    if (c == '=') {
      sep = i;
      break;
    }
  }
  if (sep == std::string_view::npos) return std::nullopt;
  Keyval out;
  const std::string_view before = trimmed.substr(0, sep);
  const std::string_view key = rtk::str::trim_end(before);
  out.key_text = std::string(key);
  out.spacing = std::string(before.substr(key.size()));
  out.parts = path_parts(key);
  out.sep = static_cast<size_t>(trimmed.data() - line.data()) + sep;
  return out;
}

/// A value's source text with any trailing comment removed.
std::string scalar_text(std::string_view value) {
  const std::string_view v = rtk::str::trim(value);
  bool quoted = false;
  char quote = 0;
  for (size_t i = 0; i < v.size(); ++i) {
    const char c = v[i];
    if (quoted) {
      if (c == quote) quoted = false;
      continue;
    }
    if (c == '"' || c == '\'') {
      quoted = true;
      quote = c;
      continue;
    }
    if (c == '#') return std::string(rtk::str::trim_end(v.substr(0, i)));
  }
  return std::string(v);
}

/// A key/value at the top level of the document.
struct Value {
  std::vector<std::string> prefix;
  std::vector<std::string> lines;  // a value can span several lines
  std::vector<std::string> parts;  // the key path
  std::string key_text;            // the key as written
};

/// A `[table]` block.
struct Block {
  std::vector<std::string> prefix;
  std::vector<std::string> parts;
  std::string leading;
  std::string inner;
  std::string suffix;
  std::vector<std::string> body;
  /// Set for a block the edit made: it has no decor of its own, so its header
  /// prints the default newline. A parsed block's prefix is always set, even
  /// when it is empty, and prints nothing extra.
  bool created = false;
};

/// Whether a block's header is `name` itself or a table nested under it, and
/// how many path parts it spells (`[retriever]` is 1, `[retriever.sub]` is 2).
size_t depth_under(const std::vector<std::string>& path, std::string_view name) {
  if (path.empty() || path.front() != name) return 0;
  return path.size();
}

struct Document {
  std::vector<Value> values;
  std::vector<Block> blocks;
  std::vector<std::string> trailing;
};

Document split_document(std::string_view content) {
  const std::vector<std::string_view> views = rtk::str::lines(content);
  std::vector<std::string> lines(views.begin(), views.end());

  Document doc;
  std::vector<std::string> pending;
  size_t i = 0;
  while (i < lines.size()) {
    if (is_blank_or_comment(lines[i])) {
      pending.push_back(lines[i]);
      ++i;
      continue;
    }
    if (std::optional<Header> header = table_header(lines[i])) {
      Block block;
      block.prefix = std::move(pending);
      pending.clear();
      block.parts = header->parts;
      block.leading = header->leading;
      block.inner = header->inner;
      block.suffix = header->suffix;
      ++i;
      int depth = 0;
      while (i < lines.size()) {
        if (depth == 0 && table_header(lines[i]).has_value()) break;
        depth += bracket_delta(lines[i]);
        block.body.push_back(lines[i]);
        ++i;
      }
      // Blank and comment lines after the last key belong to what follows.
      while (!block.body.empty() && is_blank_or_comment(block.body.back())) {
        pending.insert(pending.begin(), block.body.back());
        block.body.pop_back();
      }
      doc.blocks.push_back(std::move(block));
      continue;
    }
    Value value;
    value.prefix = std::move(pending);
    pending.clear();
    int depth = 0;
    do {
      depth += bracket_delta(lines[i]);
      value.lines.push_back(lines[i]);
      ++i;
    } while (depth > 0 && i < lines.size());
    if (std::optional<Keyval> assignment = keyval_line(value.lines.front())) {
      value.parts = assignment->parts;
      value.key_text = assignment->key_text;
    }
    doc.values.push_back(std::move(value));
  }
  doc.trailing = std::move(pending);
  return doc;
}

/// Whether a path names `name` or something nested under it.
bool under(const std::vector<std::string>& path, std::string_view name) {
  return !path.empty() && path.front() == name;
}

/// The legacy `[tee]` counts: a TOML integer, or nothing. A negative one is an
/// error, as loading the same file would be.
rtk::Result<std::optional<size_t>> legacy_count(const std::vector<std::string>& body,
                                                std::string_view key) {
  for (const std::string& line : body) {
    std::optional<Keyval> assignment = keyval_line(line);
    if (!assignment || assignment->parts.size() != 1) continue;
    if (assignment->parts.front() != key) continue;
    const std::string value = scalar_text(std::string_view(line).substr(assignment->sep + 1));
    std::optional<int64_t> n = rtk::str::parse<int64_t>(value);
    if (!n) return std::optional<size_t>{};
    if (*n < 0) {
      RTK_BAIL("[tee].{} must be a non-negative integer, got {}: out of range integral type "
               "conversion attempted",
               key, *n);
    }
    return std::optional<size_t>{static_cast<size_t>(*n)};
  }
  return std::optional<size_t>{};
}

/// A quoted string's contents, when `text` is one (`"x"` or `'x'`).
std::optional<std::string> unquote(std::string_view text) {
  const std::string_view t = rtk::str::trim(text);
  if (t.size() < 2) return std::nullopt;
  if (t.front() != '"' && t.front() != '\'') return std::nullopt;
  if (t.back() != t.front()) return std::nullopt;
  return std::string(t.substr(1, t.size() - 2));
}

/// The value a `key = value` line assigns, without its trailing comment.
std::string assignment_value(std::string_view line) {
  std::optional<Keyval> assignment = keyval_line(line);
  if (!assignment) return "";
  return scalar_text(line.substr(assignment->sep + 1));
}

/// `line` with its value replaced: the key and the spacing before `=` stay, the
/// value follows a single space, and a trailing comment goes.
std::string replace_value(std::string_view line, std::string_view value) {
  std::optional<Keyval> assignment = keyval_line(line);
  if (!assignment) return std::string(line);
  return std::string(line.substr(0, assignment->sep + 1)) + " " + std::string(value);
}

/// Sets `key` in a block's body: an existing key keeps its spelling and the
/// spacing before its `=`, a missing one is appended after the last key.
void set_in_body(Block& block, std::string_view key, std::string_view value) {
  for (std::string& line : block.body) {
    std::optional<Keyval> assignment = keyval_line(line);
    if (!assignment || assignment->parts.size() != 1) continue;
    if (assignment->parts.front() != key) continue;
    line = replace_value(line, value);
    return;
  }
  block.body.push_back(std::string(key) + " = " + std::string(value));
}

/// The keys a block's body sets.
std::vector<std::string> body_keys(const Block& block) {
  std::vector<std::string> keys;
  for (const std::string& line : block.body) {
    std::optional<Keyval> assignment = keyval_line(line);
    if (!assignment || assignment->parts.size() != 1) continue;
    keys.push_back(assignment->parts.front());
  }
  return keys;
}

/// Sets `key` inside an inline table's braces (`retriever = { a = 1 }`).
///
/// A member of that name keeps everything but its value. A new one is appended
/// the way toml_edit's `InlineTable::insert` does it: `,` then the new
/// member printed with default decor (` mode = "tee" `), after whatever the
/// table already held — which still carries its own spacing, so `{ a = 1 }`
/// becomes `{ a = 1 , mode = "tee" }` and `{a=1}` becomes `{a=1, mode = "tee" }`.
/// An empty table has no separator to print.
void set_in_inline(Value& entry, std::string_view key, std::string_view value) {
  const std::string assigned = assignment_value(entry.lines.front());
  if (assigned.size() < 2 || assigned.front() != '{' || assigned.back() != '}') return;
  const std::string inner = assigned.substr(1, assigned.size() - 2);
  bool any_member = false;
  bool replaced = false;
  std::string rebuilt;
  size_t at = 0;
  while (at <= inner.size()) {
    // Split on top-level commas, so a nested table or array stays whole.
    int depth = 0;
    bool quoted = false;
    char quote = 0;
    size_t end = at;
    for (; end < inner.size(); ++end) {
      const char c = inner[end];
      if (quoted) {
        if (c == quote) quoted = false;
        continue;
      }
      if (c == '"' || c == '\'') {
        quoted = true;
        quote = c;
        continue;
      }
      if (c == '[' || c == '{') ++depth;
      if (c == ']' || c == '}') --depth;
      if (c == ',' && depth == 0) break;
    }
    const std::string_view piece = std::string_view(inner).substr(at, end - at);
    if (!rtk::str::trim(piece).empty()) {
      any_member = true;
      std::optional<Keyval> kv = keyval_line(piece);
      if (!replaced && kv && kv->parts.size() == 1 && kv->parts.front() == key) {
        rebuilt += replace_value(piece, value);
        replaced = true;
      } else {
        rebuilt += std::string(piece);
      }
    } else if (end > at) {
      rebuilt += std::string(piece);
    }
    if (end < inner.size()) {
      rebuilt += ",";
      at = end + 1;
    } else {
      break;
    }
  }
  if (!replaced) {
    if (any_member) rebuilt += ",";
    rebuilt += " " + std::string(key) + " = " + std::string(value) + " ";
  }
  // Only the braces' contents change: the spacing before `{`, after `{` and
  // after `}` stays exactly as the file had it (`retriever={a=1}` prints
  // `retriever={a=1, mode = "tee" }`, `retriever = { a = 1 }` prints
  // `retriever = { a = 1 , mode = "tee" }`).
  std::string& line = entry.lines.front();
  const size_t open = line.find('{');
  const size_t close = line.rfind('}');
  if (open == std::string::npos || close == std::string::npos || close < open) return;
  line = line.substr(0, open + 1) + rebuilt + line.substr(close);
}

/// The keys an inline table holds.
std::vector<std::string> inline_keys(const Value& entry) {
  std::vector<std::string> keys;
  const std::string assigned = assignment_value(entry.lines.front());
  if (assigned.size() < 2 || assigned.front() != '{' || assigned.back() != '}') return keys;
  const std::string inner = assigned.substr(1, assigned.size() - 2);
  for (const std::string_view member : rtk::str::split(inner, ',')) {
    if (std::optional<Keyval> kv = keyval_line(member); kv && kv->parts.size() == 1) {
      keys.push_back(kv->parts.front());
    }
  }
  return keys;
}

/// Where the edit writes its keys: `doc["retriever"]["<key>"] = value(..)`.
///
/// toml_edit has a table under the name `retriever` in four shapes — a
/// `[retriever]` block, an inline table, a dotted key, or nothing, in which case
/// `doc["retriever"] = Table::new()` makes one. Anything else (`retriever = 5`)
/// is replaced by a table, whose header keeps the replaced key's spacing.
class RetrieverTarget {
 public:
  /// Resolves the destination against `doc`. `fresh` records that no
  /// `retriever` was found and a block had to be made.
  static RetrieverTarget open(Document& doc) {
    RetrieverTarget target;
    target.doc_ = &doc;
    for (Block& block : doc.blocks) {
      if (block.parts == std::vector<std::string>{"retriever"}) {
        target.block_ = &block;
        return target;
      }
    }
    for (size_t i = 0; i < doc.values.size(); ++i) {
      Value& entry = doc.values[i];
      if (entry.parts.empty() || entry.parts.front() != "retriever") continue;
      const std::string assigned = assignment_value(entry.lines.front());
      if (assigned.size() >= 2 && assigned.front() == '{' && assigned.back() == '}') {
        target.inline_ = &entry;
        return target;
      }
      if (entry.parts.size() > 1) {
        if (!target.dotted_) {
          target.dotted_ = &entry;
          target.dotted_index_ = i;
        }
        continue;
      }
      // A non-table value becomes a `[retriever]` table in its place. The
      // header keeps the space that was between the key and its `=`.
      std::string spacing;
      if (std::optional<Keyval> assignment = keyval_line(entry.lines.front())) {
        spacing = assignment->spacing;
      }
      Block block;
      // The table that replaces a top-level key is a new table, so its header
      // carries the default decor — the blank line — rather than the key's own
      // prefix, which is dropped with the key.
      block.created = true;
      block.parts = {"retriever"};
      block.inner = "retriever" + spacing;
      doc.blocks.insert(doc.blocks.begin(), std::move(block));
      doc.values.erase(doc.values.begin() + static_cast<std::ptrdiff_t>(i));
      // The erasure moved nothing the block list knows about; point at it.
      target.block_ = &doc.blocks.front();
      return target;
    }
    if (target.dotted_) return target;
    // Only sub-tables spell the path (`[retriever.sub]`): the parent is
    // implicit. toml_edit prints a new table inserted there at the position the
    // first sub-table has, which is directly before it.
    for (size_t i = 0; i < doc.blocks.size(); ++i) {
      if (depth_under(doc.blocks[i].parts, "retriever") < 2) continue;
      Block block;
      block.created = true;
      block.parts = {"retriever"};
      block.inner = "retriever";
      target.block_ = &*doc.blocks.insert(doc.blocks.begin() + static_cast<std::ptrdiff_t>(i),
                                          std::move(block));
      return target;
    }
    // Nothing at all: a fresh block, printed after every table.
    target.fresh_ = true;
    target.fresh_block_.parts = {"retriever"};
    target.fresh_block_.inner = "retriever";
    target.fresh_block_.created = true;
    return target;
  }

  /// `doc["retriever"]["key"] = value`.
  void set(std::string_view key, std::string_view value) {
    if (fresh_) {
      set_in_body(fresh_block_, key, value);
      return;
    }
    if (block_) return set_in_body(*block_, key, value);
    if (inline_) return set_in_inline(*inline_, key, value);
    if (dotted_) {
      if (dotted_->parts.size() == 2 && dotted_->parts[1] == key) {
        dotted_->lines.front() = replace_value(dotted_->lines.front(), value);
        return;
      }
      // A dotted key of another name: a new one joins the retriever's.
      Value added;
      added.parts = {"retriever", std::string(key)};
      added.key_text = "retriever." + std::string(key);
      added.lines.push_back(added.key_text + " = " + std::string(value));
      const auto at = static_cast<std::ptrdiff_t>(dotted_index_ + 1);
      doc_->values.insert(doc_->values.begin() + at, std::move(added));
      dotted_ = &doc_->values[static_cast<size_t>(at)];
    }
  }

  /// The keys already set in the destination, so a legacy value does not
  /// replace one the user chose.
  std::vector<std::string> keys() const {
    std::vector<std::string> out;
    if (block_) return body_keys(*block_);
    if (inline_) return inline_keys(*inline_);
    if (dotted_) {
      for (const Value& entry : doc_->values) {
        if (entry.parts.size() == 2 && entry.parts.front() == "retriever") {
          out.push_back(entry.parts[1]);
        }
      }
      return out;
    }
    return body_keys(fresh_block_);
  }

  /// The block the destination had to be made as, for the caller to append to
  /// the document; `parts` is empty when nothing had to be made.
  Block& fresh_block() { return fresh_block_; }

 private:
  RetrieverTarget() = default;

  Document* doc_ = nullptr;
  Block* block_ = nullptr;
  Value* inline_ = nullptr;
  Value* dotted_ = nullptr;
  size_t dotted_index_ = 0;
  bool fresh_ = false;
  Block fresh_block_;
};

/// The document as toml_edit prints it.
std::string render(const Document& doc) {
  std::string out;
  bool saw_content = false;
  for (const Value& value : doc.values) {
    for (const std::string& line : value.prefix) {
      out += line;
      out += "\n";
    }
    for (const std::string& line : value.lines) {
      out += line;
      out += "\n";
    }
    saw_content = true;
  }
  for (const Block& block : doc.blocks) {
    // A table prints its decor prefix, then its header. A parsed table's prefix
    // is whatever blank and comment lines preceded it (possibly none), and
    // prints exactly that. A table the edit made has no decor, so its header
    // falls back to the default "\n" — the blank line before it — unless it is
    // the first thing in the document.
    if (block.created) {
      if (saw_content) out += "\n";
    } else {
      for (const std::string& line : block.prefix) {
        out += line;
        out += "\n";
      }
    }
    out += block.leading;
    out += "[";
    out += block.inner;
    out += "]";
    out += block.suffix;
    out += "\n";
    for (const std::string& line : block.body) {
      out += line;
      out += "\n";
    }
    saw_content = true;
  }
  for (const std::string& line : doc.trailing) {
    out += line;
    out += "\n";
  }
  return out;
}

}  // namespace

namespace detail {

rtk::Result<std::string> apply_recall_mode(std::string_view content,
                                           rtk::core::retriever::RecoveryMode mode) {
  using rtk::core::retriever::RecoveryMode;
  // The parse is a validity check; the edit itself is textual.
  toml::parse_result parsed = toml::parse(content);
  if (!parsed) {
    return rtk::Err(rtk::Error::msg(
        fmt::format("config.toml is not valid TOML: {}", parsed.error().description())));
  }

  Document doc = split_document(content);

  // `doc.remove("tee")`: whatever the document holds under that name goes —
  // a `[tee]` table with everything nested under it, and a top-level `tee` key
  // (a scalar, an inline table or an array) as well.
  std::optional<Block> legacy;
  std::vector<Block> kept_blocks;
  for (Block& block : doc.blocks) {
    if (!under(block.parts, "tee")) {
      kept_blocks.push_back(std::move(block));
      continue;
    }
    if (block.parts == std::vector<std::string>{"tee"}) legacy = std::move(block);
  }
  doc.blocks = std::move(kept_blocks);
  // A top-level `tee` — an inline table, a dotted key or a scalar — is the
  // legacy section too when toml_edit reads it as a table-like, and its fields
  // are what the migration copies; its lines say which.
  std::vector<Value> kept_values;
  std::vector<std::string> legacy_lines;
  for (Value& entry : doc.values) {
    if (entry.parts.empty() || entry.parts.front() != "tee") {
      kept_values.push_back(std::move(entry));
      continue;
    }
    if (!legacy) {
      // `tee = { max_files = 7 }` and `tee.max_files = 7` are read as the
      // section's keys; a scalar or an array is nothing to copy.
      const std::string assigned = assignment_value(entry.lines.front());
      const bool inline_table =
          assigned.size() >= 2 && assigned.front() == '{' && assigned.back() == '}';
      if (inline_table) {
        const std::string inner = assigned.substr(1, assigned.size() - 2);
        for (const std::string_view member : rtk::str::split(inner, ',')) {
          if (!rtk::str::trim(member).empty()) legacy_lines.emplace_back(rtk::str::trim(member));
        }
      } else if (entry.parts.size() == 2) {
        // `tee.<key> = ..`: the second path part names the section's key, and
        // the line's value is what it holds.
        legacy_lines.push_back(entry.parts[1] + " = " +
                               assignment_value(entry.lines.front()));
      }
      legacy = Block{};
    }
  }
  doc.values = std::move(kept_values);
  if (legacy && legacy->body.empty()) legacy->body = std::move(legacy_lines);

  RetrieverTarget target = RetrieverTarget::open(doc);

  // `doc["retriever"]["mode"] = toml_edit::value(mode_str)`.
  const std::string mode_value = "\"" + std::string(rtk::core::retriever::name(mode)) + "\"";
  target.set("mode", mode_value);

  if (legacy) {
    const std::vector<std::string> explicit_keys = target.keys();
    const auto explicit_key = [&](std::string_view key) {
      return std::any_of(explicit_keys.begin(), explicit_keys.end(),
                         [&](const std::string& k) { return k == key; });
    };
    const auto value_of = [&](std::string_view key) -> std::optional<std::string> {
      for (const std::string& line : legacy->body) {
        std::optional<Keyval> assignment = keyval_line(line);
        if (!assignment || assignment->parts.size() != 1) continue;
        if (assignment->parts.front() != key) continue;
        return assignment_value(line);
      }
      return std::nullopt;
    };

    if (!explicit_key("tee_max_files")) {
      std::optional<size_t> v = RTK_TRY(legacy_count(legacy->body, "max_files"));
      if (v) target.set("tee_max_files", fmt::format("{}", *v));
    }
    if (!explicit_key("tee_max_file_size")) {
      std::optional<size_t> v = RTK_TRY(legacy_count(legacy->body, "max_file_size"));
      if (v) target.set("tee_max_file_size", fmt::format("{}", *v));
    }
    if (!explicit_key("tee_directory")) {
      if (std::optional<std::string> raw = value_of("directory")) {
        if (std::optional<std::string> path = unquote(*raw)) {
          target.set("tee_directory", "\"" + *path + "\"");
        }
      }
    }
    // `map_legacy_tee`'s `tee_on_success`: the legacy `mode = "always"` intent,
    // carried over only when the new mode is tee.
    if (mode == RecoveryMode::Tee && !explicit_key("tee_on_success")) {
      if (std::optional<std::string> raw = value_of("mode")) {
        if (std::optional<std::string> text = unquote(*raw); text && *text == "always") {
          target.set("tee_on_success", "true");
        }
      }
    }
  }

  // A block the edit had to make joins the others.
  if (!target.fresh_block().parts.empty()) {
    doc.blocks.push_back(std::move(target.fresh_block()));
  }

  return render(doc);
}

}  // namespace detail

// ---------------------------------------------------------------------------
// Accessors over the loaded configuration
// ---------------------------------------------------------------------------

/// Get limits config. Falls back to defaults if config can't be loaded.
LimitsConfig limits() {
  rtk::Result<Config> loaded = Config::load();
  if (loaded.is_err()) return LimitsConfig{};
  return std::move(loaded).value().limits;
}

/// Get `(exclude_commands, transparent_prefixes)` for hook-rewrite decisions.
/// Falls back to empty (no exclusions/prefixes) if config can't be loaded.
std::pair<std::vector<std::string>, std::vector<std::string>> hook_rewrite_params() {
  std::shared_ptr<Config> c = cached_config();
  return {c->hooks.exclude_commands, c->hooks.transparent_prefixes};
}

/// Process-wide cached `Config::load()` result, populated on first use.
std::shared_ptr<Config> cached_config() {
#ifdef RTK_TEST
  // In a test build every call loads afresh from the calling test's own
  // `user_dirs::config`: a process-wide cache would hold whichever test's
  // configuration was read first, and hand it to all the others.
  rtk::Result<Config> loaded = Config::load();
  return std::make_shared<Config>(std::move(loaded).unwrap_or_default());
#else
  static const std::shared_ptr<Config> CACHE = [] {
    rtk::Result<Config> loaded = Config::load();
    return std::make_shared<Config>(std::move(loaded).unwrap_or_default());
  }();
  return CACHE;
#endif
}

// ---------------------------------------------------------------------------
// `rtk config` subcommands
// ---------------------------------------------------------------------------

rtk::Result<rtk::PathBuf> set_recall_mode(rtk::core::retriever::RecoveryMode mode) {
  rtk::PathBuf path = RTK_TRY(get_config_path());
  std::string content;
  if (path.exists()) {
    content = RTK_TRY(rtk::fs::read_to_string(path));
  }
  std::string updated = RTK_TRY(detail::apply_recall_mode(content, mode));
  if (std::optional<rtk::Path> parent = path.parent()) {
    RTK_TRY_VOID(rtk::fs::create_dir_all(*parent));
  }
  RTK_TRY_VOID(rtk::fs::write(path, updated));
  return path;
}

rtk::Result<rtk::Unit> show_recall_mode() {
  rtk::Result<Config> loaded = Config::load();
  Config config = std::move(loaded).unwrap_or_default();
  rtk::io::println("recall mode: {}", rtk::core::retriever::name(config.retriever.mode));
  if (config.migrated_from_legacy_tee) {
    rtk::io::println("source: legacy [tee] section (auto-migrated at load)");
  }
  if (rtk::core::user_env::var("RTK_RECALL") == std::optional<std::string>("0") ||
      rtk::core::user_env::var("RTK_TEE") == std::optional<std::string>("0")) {
    rtk::io::println(
        "note: RTK_RECALL=0/RTK_TEE=0 is set — recovery disabled for this environment");
  }
  rtk::io::println("change with: rtk config recall <sqlite|tee|disabled>");
  return rtk::Ok();
}

rtk::Result<rtk::Unit> show_config() {
  rtk::PathBuf path = RTK_TRY(get_config_path());
  rtk::io::println("Config: {}", path.display());
  rtk::io::println();

  if (path.exists()) {
    Config config = RTK_TRY(Config::load());
    rtk::io::println("{}", pretty_document(config));
  } else {
    rtk::io::println("(default config, file not created)");
    rtk::io::println();
    Config config{};
    rtk::io::println("{}", pretty_document(config));
  }

  return rtk::Ok();
}

}  // namespace rtk::core::config
