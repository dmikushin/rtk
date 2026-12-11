// Applies TOML-defined filter rules to command output.
//
// Translates src/core/toml_filter.rs. The file's own header comment, and the
// mapping notes for the serde structs and the two data-carrying enums, are in
// core/toml_filter.hpp.
#include "core/toml_filter.hpp"

#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/constants.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"
#include "core/utils.hpp"
#include "hooks/trust.hpp"

#include <fmt/format.h>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rtk::core::toml_filter {

namespace {

using rtk::Err;
using rtk::Error;
using rtk::Result;

// ---------------------------------------------------------------------------
// serde's rules for one field of a struct (see compat/json.hpp, which applies
// the same rules to JSON): a missing field is an error unless the Rust field is
// `Option` (→ nullopt) or carries `#[serde(default)]` (→ the default); a wrong
// type is an error. The error text need not match serde's.
// ---------------------------------------------------------------------------

Error missing_field(std::string_view key) {
  return Error::msg(fmt::format("missing field `{}`", key));
}

Error unknown_field(std::string_view key) {
  return Error::msg(fmt::format("unknown field `{}`", key));
}

/// The TOML type name serde's own message would use.
std::string_view type_name(const toml::node& n) {
  if (n.is_string()) return "string";
  if (n.is_integer()) return "integer";
  if (n.is_floating_point()) return "float";
  if (n.is_boolean()) return "boolean";
  if (n.is_array()) return "sequence";
  if (n.is_table()) return "map";
  if (n.is_date()) return "datetime";
  if (n.is_time()) return "datetime";
  if (n.is_date_time()) return "datetime";
  return "a TOML value";
}

Error invalid_type(const toml::node& n, std::string_view expected) {
  return Error::msg(fmt::format("invalid type: {}, expected {}", type_name(n), expected));
}

/// `#[serde(deny_unknown_fields)]`.
Result<rtk::Unit> deny_unknown_fields(const toml::table& t,
                                      std::initializer_list<std::string_view> known) {
  for (const auto& [key, node] : t) {
    bool found = false;
    for (std::string_view k : known) {
      if (key.str() == k) {
        found = true;
        break;
      }
    }
    if (!found) return Err(unknown_field(key.str()));
  }
  return rtk::Ok();
}

/// `field: String` — required.
Result<std::string> field_string(const toml::table& t, std::string_view key) {
  const toml::node* n = t.get(key);
  if (n == nullptr) return Err(missing_field(key));
  if (!n->is_string()) return Err(invalid_type(*n, "a string"));
  return std::string(*n->value<std::string>());
}

/// `field: Option<String>` — absent is None; a wrong type is an error.
Result<std::optional<std::string>> field_opt_string(const toml::table& t, std::string_view key) {
  const toml::node* n = t.get(key);
  if (n == nullptr) return std::optional<std::string>{};
  if (!n->is_string()) return Err(invalid_type(*n, "a string"));
  return std::optional<std::string>{std::string(*n->value<std::string>())};
}

/// `#[serde(default)] field: bool` — absent is false; an integer is not a bool.
Result<bool> field_bool_or_default(const toml::table& t, std::string_view key) {
  const toml::node* n = t.get(key);
  if (n == nullptr) return false;
  if (!n->is_boolean()) return Err(invalid_type(*n, "a boolean"));
  return *n->value<bool>();
}

/// `field: Option<usize>` — absent is None; a negative or non-integer value is an error.
Result<std::optional<size_t>> field_opt_usize(const toml::table& t, std::string_view key) {
  const toml::node* n = t.get(key);
  if (n == nullptr) return std::optional<size_t>{};
  if (!n->is_integer()) return Err(invalid_type(*n, "usize"));
  const int64_t v = *n->value<int64_t>();
  if (v < 0) return Err(Error::msg(fmt::format("invalid value: integer `{}`, expected usize", v)));
  return std::optional<size_t>{static_cast<size_t>(v)};
}

/// `field: u32` — required.
Result<uint32_t> field_u32(const toml::table& t, std::string_view key) {
  const toml::node* n = t.get(key);
  if (n == nullptr) return Err(missing_field(key));
  if (!n->is_integer()) return Err(invalid_type(*n, "u32"));
  const int64_t v = *n->value<int64_t>();
  if (v < 0 || v > static_cast<int64_t>(UINT32_MAX)) {
    return Err(Error::msg(fmt::format("invalid value: integer `{}`, expected u32", v)));
  }
  return static_cast<uint32_t>(v);
}

/// `#[serde(default)] field: Vec<String>` — absent is empty; a non-string
/// element or a non-array value is an error.
Result<std::vector<std::string>> field_string_vec_or_default(const toml::table& t,
                                                             std::string_view key) {
  std::vector<std::string> out;
  const toml::node* n = t.get(key);
  if (n == nullptr) return out;
  if (!n->is_array()) return Err(invalid_type(*n, "a sequence"));
  for (const toml::node& element : *n->as_array()) {
    if (!element.is_string()) return Err(invalid_type(element, "a string"));
    out.push_back(std::string(*element.value<std::string>()));
  }
  return out;
}

/// The elements of an array field whose elements are tables: serde reads
/// `Vec<T>` from a sequence, so a bare table is a type error, not one element.
Result<const toml::array*> field_table_array(const toml::table& t, std::string_view key) {
  const toml::node* n = t.get(key);
  if (n == nullptr) return static_cast<const toml::array*>(nullptr);
  if (!n->is_array()) return Err(invalid_type(*n, "a sequence"));
  const toml::array* array = n->as_array();
  for (const toml::node& element : *array) {
    if (!element.is_table()) return Err(invalid_type(element, "a map"));
  }
  return array;
}

}  // namespace

// ---------------------------------------------------------------------------
// Deserialization types (TOML schema)
// ---------------------------------------------------------------------------

Result<MatchOutputRule> MatchOutputRule::from_toml(const toml::table& t) {
  RTK_TRY_VOID(deny_unknown_fields(t, {"pattern", "message", "unless"}));
  MatchOutputRule rule;
  rule.pattern = RTK_TRY(field_string(t, "pattern"));
  rule.message = RTK_TRY(field_string(t, "message"));
  rule.unless = RTK_TRY(field_opt_string(t, "unless"));
  return rule;
}

Result<ReplaceRule> ReplaceRule::from_toml(const toml::table& t) {
  RTK_TRY_VOID(deny_unknown_fields(t, {"pattern", "replacement"}));
  ReplaceRule rule;
  rule.pattern = RTK_TRY(field_string(t, "pattern"));
  rule.replacement = RTK_TRY(field_string(t, "replacement"));
  return rule;
}

Result<TomlFilterTestDef> TomlFilterTestDef::from_toml(const toml::table& t) {
  RTK_TRY_VOID(deny_unknown_fields(t, {"name", "input", "expected"}));
  TomlFilterTestDef def;
  def.name = RTK_TRY(field_string(t, "name"));
  def.input = RTK_TRY(field_string(t, "input"));
  def.expected = RTK_TRY(field_string(t, "expected"));
  return def;
}

Result<TomlFilterFile> TomlFilterFile::from_toml(const toml::table& t) {
  TomlFilterFile file;
  file.schema_version = RTK_TRY(field_u32(t, "schema_version"));
  if (const toml::node* filters = t.get("filters")) {
    if (!filters->is_table()) return Err(invalid_type(*filters, "a map"));
    for (const auto& [key, node] : *filters->as_table()) {
      if (!node.is_table()) return Err(invalid_type(node, "a map"));
      file.filters.emplace(std::string(key.str()),
                           RTK_TRY(TomlFilterDef::from_toml(*node.as_table())));
    }
  }
  if (const toml::node* tests = t.get("tests")) {
    if (!tests->is_table()) return Err(invalid_type(*tests, "a map"));
    for (const auto& [key, node] : *tests->as_table()) {
      if (!node.is_array()) return Err(invalid_type(node, "a sequence"));
      std::vector<TomlFilterTestDef> list;
      for (const toml::node& element : *node.as_array()) {
        if (!element.is_table()) return Err(invalid_type(element, "a map"));
        list.push_back(RTK_TRY(TomlFilterTestDef::from_toml(*element.as_table())));
      }
      file.tests.emplace(std::string(key.str()), std::move(list));
    }
  }
  return file;
}

Result<TomlFilterDef> TomlFilterDef::from_toml(const toml::table& t) {
  RTK_TRY_VOID(deny_unknown_fields(t, {"description", "match_command", "exclude_command",
                                       "strip_ansi", "replace", "match_output",
                                       "strip_lines_matching", "keep_lines_matching",
                                       "truncate_lines_at", "head_lines", "tail_lines",
                                       "max_lines", "on_empty", "filter_stderr"}));
  TomlFilterDef def;
  def.description = RTK_TRY(field_opt_string(t, "description"));
  def.match_command = RTK_TRY(field_string(t, "match_command"));
  def.exclude_command = RTK_TRY(field_opt_string(t, "exclude_command"));
  def.strip_ansi = RTK_TRY(field_bool_or_default(t, "strip_ansi"));
  if (const toml::array* replace = RTK_TRY(field_table_array(t, "replace"))) {
    for (const toml::node& element : *replace) {
      def.replace.push_back(RTK_TRY(ReplaceRule::from_toml(*element.as_table())));
    }
  }
  if (const toml::array* match_output = RTK_TRY(field_table_array(t, "match_output"))) {
    for (const toml::node& element : *match_output) {
      def.match_output.push_back(RTK_TRY(MatchOutputRule::from_toml(*element.as_table())));
    }
  }
  def.strip_lines_matching = RTK_TRY(field_string_vec_or_default(t, "strip_lines_matching"));
  def.keep_lines_matching = RTK_TRY(field_string_vec_or_default(t, "keep_lines_matching"));
  def.truncate_lines_at = RTK_TRY(field_opt_usize(t, "truncate_lines_at"));
  def.head_lines = RTK_TRY(field_opt_usize(t, "head_lines"));
  def.tail_lines = RTK_TRY(field_opt_usize(t, "tail_lines"));
  def.max_lines = RTK_TRY(field_opt_usize(t, "max_lines"));
  def.on_empty = RTK_TRY(field_opt_string(t, "on_empty"));
  def.filter_stderr = RTK_TRY(field_bool_or_default(t, "filter_stderr"));
  return def;
}

namespace {

// ---------------------------------------------------------------------------
// Compile errors
//
// Rust's `Result<_, String>`: every compile error below is the same text in an
// `rtk::Error`, whose `Display` is the outermost message alone.
// ---------------------------------------------------------------------------

Error compile_error(std::string msg) { return Error::msg(std::move(msg)); }

/// `Regex::new(p).map_err(|e| format!("{}: {}", what, e))`.
Result<rtk::Regex> compile_regex(std::string_view pattern, std::string_view what) {
  Result<rtk::Regex> compiled = rtk::Regex::new_(pattern);
  if (compiled.is_err()) {
    return Err(compile_error(fmt::format("{}: {}", what, std::move(compiled).error().to_string())));
  }
  return compiled;
}

/// `fn compile_filter(name: String, def: TomlFilterDef) -> Result<CompiledFilter, String>`
/// — private in Rust; declared here because `TomlFilterRegistry::parse_and_compile`
/// and `collect_test_outcomes` (both in this file) are its only callers.
Result<CompiledFilter> compile_filter(const std::string& name, const TomlFilterDef& def);

}  // namespace

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TomlFilterRegistry TomlFilterRegistry::load() {
  std::vector<CompiledFilter> filters;

  // The registry is built once per process. In a test build the user and
  // project filters it would read belong to whichever test's directories
  // were current first, so it holds the built-in filters alone.
#ifndef RTK_TEST
  for (const rtk::Path& path : hooks::trust::gated_filter_paths()) {
    extend_with_trusted(filters, path);
  }
#endif

  Result<std::vector<CompiledFilter>> builtin = parse_and_compile(builtin_filters_toml(), "builtin");
  if (builtin.is_ok()) {
    std::vector<CompiledFilter> parsed = std::move(builtin).value();
    filters.insert(filters.end(), std::make_move_iterator(parsed.begin()),
                   std::make_move_iterator(parsed.end()));
  } else {
    rtk::io::eprintln("[rtk] warning: builtin filters: {}", builtin.error().to_string());
  }

  return TomlFilterRegistry{std::move(filters)};
}

void TomlFilterRegistry::extend_with_trusted(std::vector<CompiledFilter>& filters,
                                             const rtk::Path& path) {
  if (!path.exists()) {
    return;
  }
  const std::string label = path.display();
  Result<std::pair<hooks::trust::TrustStatus, std::optional<std::string>>> checked =
      hooks::trust::check_trust_with_content(path);
  const std::pair<hooks::trust::TrustStatus, std::optional<std::string>> trusted =
      checked.is_ok() ? std::move(checked).value()
                      : std::pair<hooks::trust::TrustStatus, std::optional<std::string>>{
                            hooks::trust::TrustStatus::Untrusted, std::nullopt};
  switch (trusted.first.kind) {
    case hooks::trust::TrustStatus::Kind::Trusted:
    case hooks::trust::TrustStatus::Kind::EnvOverride:
      if (trusted.second) {
        Result<std::vector<CompiledFilter>> parsed = parse_and_compile(*trusted.second, label);
        if (parsed.is_ok()) {
          std::vector<CompiledFilter> compiled = std::move(parsed).value();
          filters.insert(filters.end(), std::make_move_iterator(compiled.begin()),
                         std::make_move_iterator(compiled.end()));
        } else {
          rtk::io::eprintln("[rtk] warning: {}: {}", label, parsed.error().to_string());
        }
      }
      break;
    case hooks::trust::TrustStatus::Kind::Untrusted:
    case hooks::trust::TrustStatus::Kind::ContentChanged:
      break;
  }
}

Result<std::vector<CompiledFilter>> TomlFilterRegistry::parse_and_compile(std::string_view content,
                                                                         std::string_view source) {
  toml::parse_result parsed = toml::parse(content);
  if (parsed.failed()) {
    return Err(compile_error(
        fmt::format("TOML parse error in {}: {}", source, parsed.error().description())));
  }
  Result<TomlFilterFile> file_result = TomlFilterFile::from_toml(parsed.table());
  if (file_result.is_err()) {
    return Err(compile_error(fmt::format("TOML parse error in {}: {}", source,
                                         file_result.error().to_string())));
  }
  const TomlFilterFile file = std::move(file_result).value();

  if (file.schema_version != 1) {
    return Err(compile_error(fmt::format("unsupported schema_version {} in {} (expected 1)",
                                         file.schema_version, source)));
  }

  std::vector<CompiledFilter> compiled;
  for (const auto& [name, def] : file.filters) {
    if (!detail::is_fully_anchored(def.match_command)) {
      rtk::io::eprintln(
          "[rtk] warning: filter '{}' in {}: match_command '{}' has a top-level branch "
          "that does not start with '^'; it would match a path component mid-command. "
          "Filter ignored.",
          name, source, def.match_command);
      continue;
    }
    Result<CompiledFilter> filter = compile_filter(name, def);
    if (filter.is_ok()) {
      compiled.push_back(std::move(filter).value());
    } else {
      rtk::io::eprintln("[rtk] warning: filter '{}' in {}: {}", name, source,
                        filter.error().to_string());
    }
  }
  return compiled;
}

/// Commands already handled by dedicated Rust modules (routed by Clap before TOML).
/// A TOML filter whose match_command matches one of these will never activate —
/// Clap routes the command before `run_fallback()` is reached.
constexpr std::array<std::string_view, 51> RUST_HANDLED_COMMANDS = {
    "ls",
    "tree",
    "read",
    "smart",
    "git",
    "gh",
    "aws",
    "psql",
    "pnpm",
    "err",
    "test",
    "json",
    "deps",
    "env",
    "find",
    "diff",
    "log",
    "docker",
    "kubectl",
    "summary",
    "grep",
    "init",
    "wget",
    "wc",
    "gain",
    "config",
    "ctest",
    "vitest",
    "prisma",
    "tsc",
    "next",
    "lint",
    "prettier",
    "format",
    "playwright",
    "cargo",
    "npm",
    "npx",
    "curl",
    "discover",
    "ruff",
    "pytest",
    "mypy",
    "pip",
    "sqlfluff",
    "go",
    "golangci-lint",
    "rewrite",
    "bypass",
    "verify",
    "learn",
};

namespace {

template <size_t N>
bool contains_command(const std::array<std::string_view, N>& commands, std::string_view name) {
  for (std::string_view command : commands) {
    if (command == name) return true;
  }
  return false;
}

}  // namespace

bool is_rtk_reserved_command(std::string_view name) {
  return contains_command(RUST_HANDLED_COMMANDS, name) ||
         contains_command(constants::RTK_META_COMMANDS, name);
}

namespace {

/// `toml::from_str::<TomlFilterFile>(content)`.
Result<TomlFilterFile> parse_filter_file(std::string_view content) {
  toml::parse_result parsed = toml::parse(content);
  if (parsed.failed()) {
    return Err(compile_error(std::string(parsed.error().description())));
  }
  return TomlFilterFile::from_toml(parsed.table());
}

}  // namespace

namespace {

Result<CompiledFilter> compile_filter(const std::string& name, const TomlFilterDef& def) {
  // Mutual exclusion: strip and keep cannot both be set
  if (!def.strip_lines_matching.empty() && !def.keep_lines_matching.empty()) {
    return Err(compile_error(
        "strip_lines_matching and keep_lines_matching are mutually exclusive"));
  }

  Result<rtk::Regex> match_regex =
      compile_regex(def.match_command, "invalid match_command regex");
  if (match_regex.is_err()) return Err(std::move(match_regex).error());

  std::optional<rtk::Regex> exclude_regex;
  if (def.exclude_command) {
    Result<rtk::Regex> compiled =
        compile_regex(*def.exclude_command, "invalid exclude_command regex");
    if (compiled.is_err()) return Err(std::move(compiled).error());
    exclude_regex = std::move(compiled).value();
  }

  // Shadow warning: if match_command matches a Rust-handled command, this filter
  // will never activate (Clap routes before run_fallback). Warn the author.
  for (std::string_view cmd : RUST_HANDLED_COMMANDS) {
    if (match_regex.value().is_match(cmd)) {
      rtk::io::eprintln(
          "[rtk] warning: filter '{}' match_command matches '{}' which is already "
          "handled by a Rust module — this filter will never activate for that command",
          name, cmd);
      break;
    }
  }

  std::vector<CompiledReplaceRule> replace;
  for (const ReplaceRule& r : def.replace) {
    Result<rtk::Regex> pattern =
        compile_regex(r.pattern, fmt::format("invalid replace pattern '{}'", r.pattern));
    if (pattern.is_err()) return Err(std::move(pattern).error());
    replace.push_back(CompiledReplaceRule{std::move(pattern).value(), r.replacement});
  }

  std::vector<CompiledMatchOutputRule> match_output;
  for (const MatchOutputRule& r : def.match_output) {
    Result<rtk::Regex> pattern =
        compile_regex(r.pattern, fmt::format("invalid match_output pattern '{}'", r.pattern));
    if (pattern.is_err()) return Err(std::move(pattern).error());
    std::optional<rtk::Regex> unless;
    if (r.unless) {
      Result<rtk::Regex> compiled = compile_regex(
          *r.unless, fmt::format("invalid match_output unless pattern '{}'", *r.unless));
      if (compiled.is_err()) return Err(std::move(compiled).error());
      unless = std::move(compiled).value();
    }
    match_output.push_back(
        CompiledMatchOutputRule{std::move(pattern).value(), r.message, std::move(unless)});
  }

  LineFilter line_filter = LineFilter(LineFilter::None{});
  if (!def.strip_lines_matching.empty()) {
    Result<rtk::RegexSet> set = rtk::RegexSet::new_(def.strip_lines_matching);
    if (set.is_err()) {
      return Err(compile_error(fmt::format("invalid strip_lines_matching regex: {}",
                                           std::move(set).error().to_string())));
    }
    line_filter = LineFilter(LineFilter::Strip{std::move(set).value()});
  } else if (!def.keep_lines_matching.empty()) {
    Result<rtk::RegexSet> set = rtk::RegexSet::new_(def.keep_lines_matching);
    if (set.is_err()) {
      return Err(compile_error(fmt::format("invalid keep_lines_matching regex: {}",
                                           std::move(set).error().to_string())));
    }
    line_filter = LineFilter(LineFilter::Keep{std::move(set).value()});
  }

  // The `Ok(CompiledFilter { name, description, .. })` literal.
  return CompiledFilter{
      .name = name,
      .description = def.description,
      .match_regex = std::move(match_regex).value(),
      .exclude_regex = std::move(exclude_regex),
      .strip_ansi = def.strip_ansi,
      .replace = std::move(replace),
      .match_output = std::move(match_output),
      .line_filter = std::move(line_filter),
      .truncate_lines_at = def.truncate_lines_at,
      .head_lines = def.head_lines,
      .tail_lines = def.tail_lines,
      .max_lines = def.max_lines,
      .on_empty = def.on_empty,
      .filter_stderr = def.filter_stderr,
  };
}

// ---------------------------------------------------------------------------
// Singleton (lazy-loaded, one-time cost)
// ---------------------------------------------------------------------------

/// `static REGISTRY: LazyLock<TomlFilterRegistry>`.
const TomlFilterRegistry& registry() {
  static const TomlFilterRegistry loaded = TomlFilterRegistry::load();
  return loaded;
}

}  // namespace

bool toml_disabled() { return core::user_env::var("RTK_NO_TOML") == std::optional<std::string>{"1"}; }

std::vector<std::pair<std::string, std::string>> active_filter_summaries(std::string_view content) {
  std::vector<std::pair<std::string, std::string>> summaries;
  Result<TomlFilterFile> parsed = parse_filter_file(content);
  if (parsed.is_err()) return summaries;
  for (const auto& [name, def] : parsed.value().filters) {
    summaries.emplace_back(name, def.match_command);
  }
  return summaries;
}

std::optional<std::string> filter_parse_error(std::string_view content) {
  Result<TomlFilterFile> parsed = parse_filter_file(content);
  if (parsed.is_err()) return std::move(parsed).error().to_string();
  return std::nullopt;
}

namespace {

/// `static MATCH_RULES: LazyLock<(RegexSet, Vec<Option<Regex>>)>`.
struct MatchRules {
  rtk::RegexSet set;
  std::vector<std::optional<rtk::Regex>> excludes;
};

std::vector<std::pair<std::string, std::optional<std::string>>> collect_match_rules();

MatchRules build_match_rules() {
  std::vector<std::string> valid_patterns;
  std::vector<std::optional<rtk::Regex>> valid_excludes;
  for (auto& [pattern, exclude] : collect_match_rules()) {
    if (rtk::Regex::new_(pattern).is_err()) {
      continue;
    }
    std::optional<rtk::Regex> compiled_exclude;
    if (exclude) {
      Result<rtk::Regex> compiled = rtk::Regex::new_(*exclude);
      if (compiled.is_err()) continue;
      compiled_exclude = std::move(compiled).value();
    }
    valid_patterns.push_back(std::move(pattern));
    valid_excludes.push_back(std::move(compiled_exclude));
  }
  Result<rtk::RegexSet> set = rtk::RegexSet::new_(valid_patterns);
  if (set.is_ok()) return MatchRules{std::move(set).value(), std::move(valid_excludes)};
  return MatchRules{rtk::RegexSet(std::vector<std::string>{}), {}};
}

/// `static MATCH_RULES` — private; the function-local static of
/// `command_matches_filter` and of `build_match_rules`.
const MatchRules& match_rules() {
  static const MatchRules rules = build_match_rules();
  return rules;
}

}  // namespace

bool command_matches_filter(std::string_view command) {
  const MatchRules& rules = match_rules();
  for (size_t idx : rules.set.matches(command)) {
    if (!(rules.excludes[idx] && rules.excludes[idx]->is_match(command))) {
      return true;
    }
  }
  return false;
}

namespace {

std::vector<std::pair<std::string, std::optional<std::string>>> match_rules_in(
    std::string_view content);

std::vector<std::pair<std::string, std::optional<std::string>>> collect_match_rules() {
  std::vector<std::pair<std::string, std::optional<std::string>>> rules;
#ifndef RTK_TEST
  for (const rtk::Path& path : hooks::trust::gated_filter_paths()) {
    if (!path.exists()) {
      continue;
    }
    Result<std::pair<hooks::trust::TrustStatus, std::optional<std::string>>> checked =
        hooks::trust::check_trust_with_content(path);
    const std::pair<hooks::trust::TrustStatus, std::optional<std::string>> trusted =
        checked.is_ok() ? std::move(checked).value()
                        : std::pair<hooks::trust::TrustStatus, std::optional<std::string>>{
                              hooks::trust::TrustStatus::Untrusted, std::nullopt};
    if ((trusted.first.kind == hooks::trust::TrustStatus::Kind::Trusted ||
         trusted.first.kind == hooks::trust::TrustStatus::Kind::EnvOverride) &&
        trusted.second) {
      std::vector<std::pair<std::string, std::optional<std::string>>> found =
          match_rules_in(*trusted.second);
      rules.insert(rules.end(), std::make_move_iterator(found.begin()),
                   std::make_move_iterator(found.end()));
    }
  }
#endif
  std::vector<std::pair<std::string, std::optional<std::string>>> builtin =
      match_rules_in(builtin_filters_toml());
  rules.insert(rules.end(), std::make_move_iterator(builtin.begin()),
               std::make_move_iterator(builtin.end()));
  return rules;
}

/// Strip a leading inline-flag group such as `(?i)` so the anchor check sees the
/// pattern body. `(?:` opens a non-capturing group and is left alone.
std::string_view strip_inline_flags(std::string_view branch) {
  std::optional<std::string_view> rest = rtk::str::strip_prefix(branch, "(?");
  if (!rest) {
    return branch;
  }
  std::optional<size_t> end = rtk::str::find(*rest, ')');
  if (!end) {
    return branch;
  }
  bool all_flags = true;
  for (char32_t c : rtk::str::chars(rtk::str::slice(*rest, 0, *end))) {
    if (!rtk::str::contains("imsuxU-", c)) {
      all_flags = false;
      break;
    }
  }
  if (all_flags) {
    return rtk::str::slice(*rest, *end + 1);
  }
  return branch;
}

/// Split `pattern` on top-level `|`, ignoring alternations nested inside groups
/// or character classes.
std::vector<std::string_view> top_level_branches(std::string_view pattern) {
  std::vector<std::string_view> branches;
  size_t depth = 0;
  bool escaped = false;
  bool in_class = false;
  size_t start = 0;

  for (const auto& [idx, character] : rtk::str::char_indices(pattern)) {
    if (escaped) {
      escaped = false;
      continue;
    }
    switch (character) {
      case U'\\':
        escaped = true;
        break;
      case U'[':
        if (!in_class) in_class = true;
        break;
      case U']':
        if (in_class) in_class = false;
        break;
      case U'(':
        if (!in_class) depth += 1;
        break;
      case U')':
        if (!in_class) depth = depth == 0 ? 0 : depth - 1;
        break;
      case U'|':
        if (!in_class && depth == 0) {
          branches.push_back(rtk::str::slice(pattern, start, idx));
          start = idx + 1;
        }
        break;
      default:
        break;
    }
  }
  branches.push_back(rtk::str::slice(pattern, start));
  return branches;
}

std::vector<std::pair<std::string, std::optional<std::string>>> match_rules_in(
    std::string_view content) {
  std::vector<std::pair<std::string, std::optional<std::string>>> rules;
  Result<TomlFilterFile> parsed = parse_filter_file(content);
  if (parsed.is_ok() && parsed.value().schema_version == 1) {
    for (const auto& [name, def] : parsed.value().filters) {
      if (!detail::is_fully_anchored(def.match_command)) continue;
      rules.emplace_back(def.match_command, def.exclude_command);
    }
  }
  return rules;
}

}  // namespace

bool detail::is_fully_anchored(std::string_view pattern) {
  for (std::string_view branch : top_level_branches(pattern)) {
    if (!rtk::str::starts_with(strip_inline_flags(branch), "^")) return false;
  }
  return true;
}

#ifdef RTK_TEST
std::vector<std::string> detail::match_patterns_in(std::string_view content) {
  std::vector<std::string> patterns;
  for (auto& [pattern, exclude] : match_rules_in(content)) {
    patterns.push_back(std::move(pattern));
  }
  return patterns;
}
#endif

// ---------------------------------------------------------------------------
// Public API — pure functions (testable without global state)
// ---------------------------------------------------------------------------

bool CompiledFilter::matches(std::string_view command) const {
  return match_regex.is_match(command) &&
         !(exclude_regex && exclude_regex->is_match(command));
}

const CompiledFilter* find_filter_in(std::string_view command,
                                     const std::vector<CompiledFilter>& filters) {
  for (const CompiledFilter& f : filters) {
    if (f.matches(command)) return &f;
  }
  return nullptr;
}

namespace {

/// `s.trim().is_empty()` on the joined pipeline output.
std::string join_lines(const std::vector<std::string>& lines) {
  return rtk::str::join(lines, "\n");
}

}  // namespace

std::string apply_filter(const CompiledFilter& filter, std::string_view stdout) {
  return apply_filter_with_info(filter, stdout).first;
}

std::pair<std::string, Lossiness> apply_filter_with_info(const CompiledFilter& filter,
                                                         std::string_view stdout) {
  std::vector<std::string> lines;
  for (std::string_view line : rtk::str::lines(stdout)) {
    lines.emplace_back(line);
  }

  // 1. strip_ansi
  if (filter.strip_ansi) {
    std::vector<std::string> next;
    next.reserve(lines.size());
    for (const std::string& l : lines) {
      next.push_back(core::utils::strip_ansi(l));
    }
    lines = std::move(next);
  }

  // 2. replace — line-by-line, rules chained sequentially
  if (!filter.replace.empty()) {
    std::vector<std::string> next;
    next.reserve(lines.size());
    for (std::string line : lines) {
      for (const CompiledReplaceRule& rule : filter.replace) {
        line = rule.pattern.replace_all(line, rule.replacement);
      }
      next.push_back(std::move(line));
    }
    lines = std::move(next);
  }

  // 3. match_output — short-circuit on full blob match (first rule wins)
  //    If `unless` is set and also matches the blob, the rule is skipped.
  if (!filter.match_output.empty()) {
    const std::string blob = join_lines(lines);
    for (const CompiledMatchOutputRule& rule : filter.match_output) {
      if (rule.pattern.is_match(blob)) {
        if (rule.unless && rule.unless->is_match(blob)) {
          continue;  // errors/warnings present — skip this rule
        }
        return {rule.message, Lossiness(Lossiness::Whole{})};
      }
    }
  }

  // 4. strip OR keep (mutually exclusive)
  {
    const auto& variant = filter.line_filter.value();
    if (const auto* strip = std::get_if<LineFilter::Strip>(&variant)) {
      std::vector<std::string> kept;
      for (std::string& l : lines) {
        if (!strip->set.is_match(l)) kept.push_back(std::move(l));
      }
      lines = std::move(kept);
    } else if (const auto* keep = std::get_if<LineFilter::Keep>(&variant)) {
      std::vector<std::string> kept;
      for (std::string& l : lines) {
        if (keep->set.is_match(l)) kept.push_back(std::move(l));
      }
      lines = std::move(kept);
    }
  }

  // 5. truncate_lines_at — uses utils::truncate (unicode-safe)
  bool intra_line_loss = false;
  if (filter.truncate_lines_at) {
    const size_t max_chars = *filter.truncate_lines_at;
    std::vector<std::string> next;
    next.reserve(lines.size());
    for (const std::string& line : lines) {
      std::string truncated = core::utils::truncate(line, max_chars);
      if (truncated != line) {
        intra_line_loss = true;
      }
      next.push_back(std::move(truncated));
    }
    lines = std::move(next);
  }

  const bool snapshot_for_tail = !intra_line_loss && !filter.tail_lines &&
                                 (filter.head_lines || filter.max_lines);
  std::optional<std::vector<std::string>> pre_cut;
  if (snapshot_for_tail) pre_cut = lines;

  // 6. head + tail
  const size_t total = lines.size();
  bool noncontiguous_drop = false;
  std::optional<size_t> head_cut;
  if (filter.head_lines && filter.tail_lines) {
    const size_t head = *filter.head_lines;
    const size_t tail = *filter.tail_lines;
    if (total > head + tail) {
      std::vector<std::string> result(lines.begin(), lines.begin() + static_cast<ptrdiff_t>(head));
      result.push_back(fmt::format("... ({} lines omitted)", total - head - tail));
      result.insert(result.end(), lines.begin() + static_cast<ptrdiff_t>(total - tail), lines.end());
      lines = std::move(result);
      noncontiguous_drop = true;
    }
  } else if (filter.head_lines) {
    const size_t head = *filter.head_lines;
    if (total > head) {
      lines.resize(head);
      lines.push_back(fmt::format("... ({} lines omitted)", total - head));
      head_cut = head;
    }
  } else if (filter.tail_lines && total > *filter.tail_lines) {
    const size_t tail = *filter.tail_lines;
    const size_t omitted = total - tail;
    lines = std::vector<std::string>(lines.begin() + static_cast<ptrdiff_t>(omitted), lines.end());
    lines.insert(lines.begin(), fmt::format("... ({} lines omitted)", omitted));
    noncontiguous_drop = true;
  }

  // 7. max_lines — absolute cap applied after head/tail (includes omit messages)
  std::optional<size_t> max_cut;
  if (filter.max_lines && lines.size() > *filter.max_lines) {
    const size_t max = *filter.max_lines;
    const size_t dropped = lines.size() - max;
    lines.resize(max);
    lines.push_back(fmt::format("... ({} lines truncated)", dropped));
    max_cut = max;
  }

  // 8. on_empty
  const std::string result = join_lines(lines);
  if (rtk::str::trim(result).empty() && filter.on_empty) {
    return {*filter.on_empty, Lossiness(Lossiness::None{})};
  }

  Lossiness loss = Lossiness(Lossiness::None{});
  if (pre_cut) {
    if (head_cut && max_cut) {
      loss = Lossiness(Lossiness::Whole{});
    } else if (head_cut) {
      loss = Lossiness(Lossiness::Tail{join_lines(*pre_cut), *head_cut + 1});
    } else if (max_cut) {
      loss = Lossiness(Lossiness::Tail{join_lines(*pre_cut), *max_cut + 1});
    }
  } else if (noncontiguous_drop || intra_line_loss || head_cut || max_cut) {
    loss = Lossiness(Lossiness::Whole{});
  }

  return {result, std::move(loss)};
}

// ---------------------------------------------------------------------------
// rtk verify — inline test execution
// ---------------------------------------------------------------------------

VerifyResults run_filter_tests(std::optional<std::string_view> filter_name_opt) {
  std::vector<TestOutcome> outcomes;
  std::vector<std::string> all_filter_names;
  std::unordered_set<std::string> tested_filter_names;

  std::string_view builtin = builtin_filters_toml();
  detail::collect_test_outcomes(builtin, filter_name_opt, outcomes, all_filter_names,
                                tested_filter_names);

  // Trust-gated: only verify project-local filters if trusted (SA-2025-RTK-002)
  const rtk::PathBuf project_path = core::user_dirs::in_working_dir(".rtk/filters.toml");
  if (project_path.exists()) {
    Result<std::pair<hooks::trust::TrustStatus, std::optional<std::string>>> checked =
        hooks::trust::check_trust_with_content(project_path);
    const std::pair<hooks::trust::TrustStatus, std::optional<std::string>> trusted =
        checked.is_ok() ? std::move(checked).value()
                        : std::pair<hooks::trust::TrustStatus, std::optional<std::string>>{
                              hooks::trust::TrustStatus::Untrusted, std::nullopt};
    switch (trusted.first.kind) {
      case hooks::trust::TrustStatus::Kind::Trusted:
      case hooks::trust::TrustStatus::Kind::EnvOverride:
        if (trusted.second) {
          detail::collect_test_outcomes(*trusted.second, filter_name_opt, outcomes,
                                        all_filter_names, tested_filter_names);
        }
        break;
      default:
        rtk::io::eprintln("[rtk] WARNING: untrusted project filters skipped in verify");
        break;
    }
  }

  std::vector<std::string> filters_without_tests;
  for (std::string& name : all_filter_names) {
    // When a specific filter is requested, only report that one as missing tests
    if (filter_name_opt && name != *filter_name_opt) continue;
    if (tested_filter_names.find(name) == tested_filter_names.end()) {
      filters_without_tests.push_back(std::move(name));
    }
  }

  return VerifyResults{std::move(outcomes), std::move(filters_without_tests)};
}

void detail::collect_test_outcomes(std::string_view content,
                                   std::optional<std::string_view> filter_name_opt,
                                   std::vector<TestOutcome>& outcomes,
                                   std::vector<std::string>& all_filter_names,
                                   std::unordered_set<std::string>& tested_filter_names) {
  Result<TomlFilterFile> parsed = parse_filter_file(content);
  if (parsed.is_err()) {
    rtk::io::eprintln("[rtk] warning: TOML parse error during verify: {}",
                      parsed.error().to_string());
    return;
  }
  TomlFilterFile file = std::move(parsed).value();

  // Compile all filters and track their names
  std::map<std::string, CompiledFilter> compiled_filters;
  for (const auto& [name, def] : file.filters) {
    all_filter_names.push_back(name);
    Result<CompiledFilter> compiled = compile_filter(name, def);
    if (compiled.is_ok()) {
      compiled_filters.emplace(name, std::move(compiled).value());
    } else {
      rtk::io::eprintln("[rtk] warning: filter '{}' compilation error: {}", name,
                        compiled.error().to_string());
    }
  }

  // Run tests
  for (const auto& [filter_name, tests] : file.tests) {
    if (filter_name_opt && filter_name != *filter_name_opt) {
      continue;
    }

    tested_filter_names.insert(filter_name);

    auto found = compiled_filters.find(filter_name);
    if (found == compiled_filters.end()) {
      rtk::io::eprintln("[rtk] warning: [[tests.{}]] references unknown filter", filter_name);
      continue;
    }
    const CompiledFilter& compiled = found->second;

    for (const TomlFilterTestDef& test : tests) {
      const std::string actual = apply_filter(compiled, test.input);
      // Trim trailing newlines: TOML multiline strings end with a newline
      const std::string actual_cmp(rtk::str::trim_end_matches(actual, '\n'));
      const std::string expected_cmp(rtk::str::trim_end_matches(test.expected, '\n'));
      outcomes.push_back(TestOutcome{filter_name, test.name, actual_cmp == expected_cmp,
                                     actual_cmp, expected_cmp});
    }
  }
}

// ---------------------------------------------------------------------------
// Convenience wrapper (uses singleton — for run_fallback)
// ---------------------------------------------------------------------------

const CompiledFilter* find_matching_filter(std::string_view command) {
  if (core::user_env::var("RTK_TOML_DEBUG")) {
    rtk::io::eprintln("[rtk:toml] looking up filter for: {} ({} filters loaded)",
                      rtk::str::debug(command), registry().filters.size());
  }
  const CompiledFilter* result = find_filter_in(command, registry().filters);
  if (core::user_env::var("RTK_TOML_DEBUG")) {
    if (result != nullptr) {
      rtk::io::eprintln("[rtk:toml] matched filter: '{}'", result->name);
    } else {
      rtk::io::eprintln("[rtk:toml] no filter matched — passthrough");
    }
  }
  return result;
}

}  // namespace rtk::core::toml_filter
