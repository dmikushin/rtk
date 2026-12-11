//! Reads user settings from config.toml.
//
// serde + toml in Rust are toml++ here (compiled with TOML_EXCEPTIONS=0, so
// every call yields toml::parse_result). Every `#[derive(Deserialize)]` struct
// gains `static rtk::Result<T> from_toml(const toml::table&)` — serde's
// `Deserialize` impl, the thing `toml::from_str` handed the parsed value to —
// and every `#[derive(Serialize)]` struct gains `toml::table to_toml() const`
// — serde's `Serialize` impl, which `toml::to_string_pretty` printed.
//
// The serde attributes stay as comments above each field, because they are the
// on-disk format: `#[serde(default)]` is "a missing key means the Default
// value", `#[serde(skip)]` is "never read, never written", and
// `#[serde(skip_serializing_if = "Option::is_none")]` is "omit a None key".
//
// Note for config.cpp: `toml::to_string_pretty` writes a struct's fields in
// declaration order, while toml++'s serializer sorts a `toml::table`'s keys, so
// the printer behind `Config::save`/`show_config` must emit declaration order
// to stay byte-identical with the Rust binary.
//
// Declaration order: Rust declares `Config` first and its member structs after
// it; C++ members must be complete types, so the member structs are defined
// first here. The order of the members of `Config` is unchanged.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"
#include "core/constants.hpp"
#include "core/retriever.hpp"

#include <toml++/toml.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::core::config {

// #[derive(Debug, Default, Serialize, Deserialize)]
struct HooksConfig {
  /// Commands to exclude from auto-rewrite (e.g. ["curl", "playwright"]).
  // #[serde(default)]
  std::vector<std::string> exclude_commands;

  /// Wrapper prefixes that should be transparently stripped before routing
  /// to a filter, then re-prepended on the rewrite. For example, with
  /// `transparent_prefixes = ["docker exec mycontainer"]`, the command
  /// `docker exec mycontainer git status` rewrites to
  /// `docker exec mycontainer rtk git status` instead of passing through
  /// unrewritten.
  ///
  /// Useful for any per-project env wrapper that sits in front of every
  /// command — e.g. `docker exec mycontainer`, `direnv exec .`, `poetry run`,
  /// or `bundle exec`.
  ///
  /// Matching is literal, not pattern-based. Configure the exact concrete
  /// prefix you actually use, such as `docker exec mycontainer`.
  ///
  /// Extends the built-in `SHELL_PREFIX_BUILTINS` list (`noglob`, `command`,
  /// `builtin`, `exec`, `nocorrect`) with user- or organization-specific
  /// wrappers. Matching is strict: a configured prefix `"foo bar"` matches
  /// a command that starts with `"foo bar "` (or strictly equals `"foo bar"`),
  /// not anything else.
  // #[serde(default)]
  std::vector<std::string> transparent_prefixes;

  /// serde's `Deserialize` impl.
  static rtk::Result<HooksConfig> from_toml(const toml::table& value);
  /// serde's `Serialize` impl.
  toml::table to_toml() const;
};

// #[derive(Debug, Serialize, Deserialize)]
struct TrackingConfig {
  // No field-level #[serde(default)]: `enabled` and `history_days` are required
  // keys; `database_path` is an Option, so a missing key is None.
  bool enabled = true;
  uint32_t history_days = static_cast<uint32_t>(rtk::core::constants::DEFAULT_HISTORY_DAYS);
  // #[serde(skip_serializing_if = "Option::is_none")]
  std::optional<rtk::PathBuf> database_path;

  /// serde's `Deserialize` impl.
  static rtk::Result<TrackingConfig> from_toml(const toml::table& value);
  /// serde's `Serialize` impl.
  toml::table to_toml() const;
};

// #[derive(Debug, Serialize, Deserialize)]
struct DisplayConfig {
  bool colors = true;
  bool emoji = true;
  size_t max_width = 120;

  /// serde's `Deserialize` impl.
  static rtk::Result<DisplayConfig> from_toml(const toml::table& value);
  /// serde's `Serialize` impl.
  toml::table to_toml() const;
};

// #[derive(Debug, Serialize, Deserialize)]
struct FilterConfig {
  std::vector<std::string> ignore_dirs = {
      ".git", "node_modules", "target", "__pycache__", ".venv", "vendor",
  };
  std::vector<std::string> ignore_files = {"*.lock", "*.min.js", "*.min.css"};

  /// serde's `Deserialize` impl.
  static rtk::Result<FilterConfig> from_toml(const toml::table& value);
  /// serde's `Serialize` impl.
  toml::table to_toml() const;
};

// #[derive(Debug, Serialize, Deserialize)]
struct LimitsConfig {
  /// Max total grep results to show (default: 200)
  size_t grep_max_results = 200;
  /// Max matches per file in grep output (default: 25)
  size_t grep_max_per_file = 25;
  /// Max staged/modified files shown in git status (default: 15)
  size_t status_max_files = 15;
  /// Max untracked files shown in git status (default: 10)
  size_t status_max_untracked = 10;
  /// Max chars for parser passthrough fallback (default: 2000)
  size_t passthrough_max_chars = 2000;

  /// serde's `Deserialize` impl.
  static rtk::Result<LimitsConfig> from_toml(const toml::table& value);
  /// serde's `Serialize` impl.
  toml::table to_toml() const;
};

// #[derive(Debug, Serialize, Deserialize, Default)]
// #[serde(default)]
//
// Private in Rust; declared here because it is the payload of `Config::tee`
// (C++ needs the layout) and because `Config::from_toml` deserialises it.
struct LegacyTeeConfig {
  // The struct-level #[serde(default)] covers every field: each key is optional.
  std::optional<bool> enabled;
  std::optional<std::string> mode;
  std::optional<size_t> max_files;
  std::optional<size_t> max_file_size;
  std::optional<rtk::PathBuf> directory;

  /// serde's `Deserialize` impl.
  static rtk::Result<LegacyTeeConfig> from_toml(const toml::table& value);
  /// serde's `Serialize` impl.
  toml::table to_toml() const;
};

// #[derive(Debug, Serialize, Deserialize, Default)]
struct Config {
  // #[serde(default)]
  TrackingConfig tracking;
  // #[serde(default)]
  DisplayConfig display;
  // #[serde(default)]
  FilterConfig filters;
  // #[serde(default)]
  rtk::core::retriever::RetrieverConfig retriever;
  // #[serde(default, skip_serializing_if = "Option::is_none")]
  // private in Rust
  std::optional<LegacyTeeConfig> tee;
  // #[serde(skip)]
  bool migrated_from_legacy_tee = false;
  // #[serde(skip)]
  bool legacy_tee_fields_merged = false;
  // #[serde(default)]
  HooksConfig hooks;
  // #[serde(default)]
  LimitsConfig limits;

  /// serde's `Deserialize` impl: `Config::deserialize(value)`.
  static rtk::Result<Config> from_toml(const toml::table& value);

  /// serde's `Serialize` impl: what `toml::to_string_pretty(&config)` printed.
  toml::table to_toml() const;

  /// `impl Config { pub fn load() -> Result<Self> }`.
  static rtk::Result<Config> load();

  /// `impl Config { pub fn save(&self) -> Result<()> }`.
  rtk::Result<rtk::Unit> save() const;

  /// `impl Config { pub fn create_default() -> Result<PathBuf> }`.
  static rtk::Result<rtk::PathBuf> create_default();

  /// `impl Config { fn from_toml(content: &str) -> Result<Self> }` — the file's
  /// own entry point, which parses the text and then applies the legacy `[tee]`
  /// migration. Private in Rust, and the test module calls it, so it is
  /// declared here; it overloads the serde `from_toml` above on purpose, as the
  /// two Rust items share the name.
  static rtk::Result<Config> from_toml(std::string_view content);

  /// `fn migrate_legacy_tee(&mut self, has_retriever, explicit_retriever_keys)`.
  /// Private in Rust, called from `from_toml(std::string_view)` only.
  void migrate_legacy_tee(bool has_retriever,
                          const std::vector<std::string>& explicit_retriever_keys);
};

/// Get limits config. Falls back to defaults if config can't be loaded.
LimitsConfig limits();

/// Get `(exclude_commands, transparent_prefixes)` for hook-rewrite decisions.
/// Falls back to empty (no exclusions/prefixes) if config can't be loaded.
/// Shared by every place that decides whether/how to rewrite a command
/// (`hooks::rewrite_cmd`, `rtk rewrite`'s CLI entry point) so they can't
/// drift from each other.
///
/// Reads the process-wide cached config (see `cached_config`), not a fresh
/// `Config::load()`: this is on the PreToolUse hook's hot path, and
/// `tracking::get_db_path` (called via `Tracker::new()` for `hook_decisions`
/// logging, right after this in the same hook invocation) also reads config —
/// without caching, that's two full disk-read-plus-TOML-parse round trips per
/// single Bash tool call instead of one.
std::pair<std::vector<std::string>, std::vector<std::string>> hook_rewrite_params();

/// Process-wide cached `Config::load()` result, populated on first use.
///
/// Safe for read-only callers on hot paths that may load config multiple times
/// within a single `rtk` invocation (a `rtk` process is short-lived and exits
/// after one subcommand, so there's no cross-invocation staleness to worry
/// about) — but NOT used by any path that mutates and saves config within the
/// same process run (a load-mutate-save),
/// since those must always observe a fresh read. Only reach for this from a
/// caller that never itself writes config.toml.
///
/// In a test build every call loads afresh from the calling test's own
/// `user_dirs::config`: a process-wide cache would hold whichever test's
/// configuration was read first, and hand it to all the others.
///
/// Rust returns `std::sync::Arc<Config>` and cannot fail; in a test build it
/// loads with `unwrap_or_default()`, so there is nothing to report.
std::shared_ptr<Config> cached_config();  // pub(crate)

/// `set_recall_mode(mode)`: rewrites `[retriever] mode` in config.toml,
/// migrating a legacy `[tee]` section on the way.
rtk::Result<rtk::PathBuf> set_recall_mode(rtk::core::retriever::RecoveryMode mode);

/// `show_recall_mode()`: prints the recall mode and where it came from.
rtk::Result<rtk::Unit> show_recall_mode();

/// `show_config()`: prints the config path and the effective configuration.
rtk::Result<rtk::Unit> show_config();

/// `fn get_config_path() -> Result<PathBuf>` — `<config dir>/config.toml`, or
/// `./rtk/config.toml` where the platform names no config directory. Private in
/// Rust; `Config::load`/`save` call it, and the test module reaches it through
/// `use super::*`.
// test-visible: private in Rust
rtk::Result<rtk::PathBuf> get_config_path();

/// `toml::to_string_pretty(&config)` — serde's `Serialize` impl rendered by the
/// `toml` crate's pretty printer. Written by hand here because toml++ sorts a
/// table's keys and formats arrays and tables its own way: this walks the
/// fields in the order the Rust structs declare them, which is the order serde
/// emits, and reproduces the crate's layout byte for byte.
std::string pretty_document(const Config& config);

namespace detail {

// `fn apply_recall_mode(content: &str, mode) -> Result<String>` — the single
// place that rewrites config.toml for `rtk config recall`, keeping every other
// byte (toml_edit in Rust). Private in Rust, called by `set_recall_mode` and by
// the test module.
// test-visible: private in Rust
rtk::Result<std::string> apply_recall_mode(std::string_view content,
                                           rtk::core::retriever::RecoveryMode mode);

}  // namespace detail

}  // namespace rtk::core::config
