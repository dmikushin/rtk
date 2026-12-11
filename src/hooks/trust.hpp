// Controls which project-local TOML filters are allowed to run.
//
// `.rtk/filters.toml` is loaded from CWD with highest priority. An attacker
// can commit this file to a public repo to control what an LLM sees — hiding
// malicious code, suppressing security scanner output, or rewriting command
// output entirely via `replace` and `match_output` primitives.
//
// This module implements a trust-before-load model:
// - Untrusted filters are **skipped** (not "loaded with warning")
// - `rtk trust` stores the SHA-256 hash after user review
// - Content changes invalidate trust (re-review required)
// - `RTK_TRUST_PROJECT_FILTERS=1` overrides for CI pipelines
//
// Mapping notes:
//  * `enum TrustStatus { Trusted, Untrusted, ContentChanged { expected, actual },
//    EnvOverride }` has data in one variant while every use compares whole values
//    (`assert_eq!(status, TrustStatus::Untrusted)`, `matches!(.., Trusted |
//    EnvOverride)`) and one arm destructures it. It becomes an `enum class Kind`
//    tag with the two `ContentChanged` fields beside it: `TrustStatus::Trusted` /
//    `Untrusted` / `EnvOverride` are constant instances, `content_changed(..)`
//    builds the data variant, `is_content_changed()` is that match arm, and the
//    defaulted `==` covers Rust's `PartialEq`. Fields of the other variants do
//    not exist in Rust; here they are empty strings that never take part in a
//    comparison of another variant because both sides are built the same way.
//  * `HashMap<String, TrustEntry>` for the store: `rtk trust --list` prints every
//    entry, and Rust's iteration order is unspecified, so the output order has
//    never been pinned. `std::unordered_map` has the same "unspecified"; nothing
//    here relies on an order and nothing sorts.
//  * `#[derive(Serialize, Deserialize, Default)] struct TrustStore` is private in
//    Rust but the test module builds it and round-trips it through
//    `serde_json::to_string_pretty`, so it is `detail::TrustStore` with its serde
//    members. `store_path`, `read_store` and `write_store` are private and
//    untested: they stay in trust.cpp.
#pragma once

#include "compat/fs.hpp"
#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/result.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rtk::hooks::trust {

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

/// `#[derive(Serialize, Deserialize, Clone)] pub struct TrustEntry`
struct TrustEntry {
  std::string sha256;
  std::string trusted_at;

  static Result<TrustEntry> from_json(const json::Value& v);
  json::Value to_json() const;
};

/// `#[derive(Debug, PartialEq)] pub enum TrustStatus`
///
/// `ContentChanged { expected, actual }` carries data, so the tag and the payload
/// live side by side: `kind` says which variant, `expected`/`actual` hold the
/// fields of the `ContentChanged` arm. The defaulted `==` compares all three, so
/// `status == TrustStatus::Untrusted` is true exactly for a status built as
/// `Untrusted` (whose payload is empty).
struct TrustStatus {
  enum class Kind { Trusted, Untrusted, ContentChanged, EnvOverride };

  Kind kind = Kind::Untrusted;
  std::string expected;  // ContentChanged only
  std::string actual;    // ContentChanged only

  static const TrustStatus Trusted;
  static const TrustStatus Untrusted;
  static const TrustStatus EnvOverride;
  /// `TrustStatus::ContentChanged { expected, actual }`
  static TrustStatus content_changed(std::string expected, std::string actual);

  bool operator==(const TrustStatus& o) const = default;

  /// The `ContentChanged { expected, actual } =>` arm.
  bool is_content_changed() const { return kind == Kind::ContentChanged; }

  /// `{:?}` as the derive prints it: `Untrusted`, and
  /// `ContentChanged { expected: "..", actual: ".." }` for the data arm.
  std::string to_string_debug() const;
};

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

/// Check if a project-local filter file is trusted.
///
/// Priority: env var > hash match > untrusted.
/// All errors are soft — if anything fails, returns Untrusted (fail-secure).
/// `#[cfg_attr(not(test), allow(dead_code))]`
/// Compute SHA-256 of an in-memory byte buffer, returned as lowercase hex.
///
/// (The two doc blocks above are one block in the Rust source: the first three
/// lines were meant for `check_trust` but upstream left them attached to
/// `compute_hash_bytes`. Kept in the Rust order, as the one rule requires.)
std::string compute_hash_bytes(std::string_view content);

Result<TrustStatus> check_trust(const rtk::Path& filter_path);

/// Reads the file once, hashes those bytes, and returns the trust status with
/// the verified content. Content is `Some` only for `Trusted` / `EnvOverride`.
Result<std::pair<TrustStatus, std::optional<std::string>>> check_trust_with_content(
    const rtk::Path& filter_path);

/// Store a pre-computed SHA-256 hash as trusted (avoids TOCTOU re-read).
Result<Unit> trust_filter_with_hash(const rtk::Path& filter_path, std::string_view hash);

/// Remove trust entry for a filter path.
Result<bool> untrust_filter(const rtk::Path& filter_path);

/// List all trusted projects.
Result<std::unordered_map<std::string, TrustEntry>> list_trusted();

std::vector<rtk::Path> gated_filter_paths();

std::vector<std::pair<std::string_view, rtk::Path>> gated_filter_paths_labeled();

size_t untrusted_active_filter_count();

// ---------------------------------------------------------------------------
// CLI commands
// ---------------------------------------------------------------------------

/// Run `rtk trust` — review and trust project-local filters.
Result<Unit> run_trust(bool list, bool yes);

void print_filter_notice(const rtk::Path& path, std::string_view scope,
                         const std::vector<std::pair<std::string, std::string>>& filters);

Result<bool> confirm_enable_at_tty();

/// Run `rtk untrust` — revoke trust for project-local filters.
Result<Unit> run_untrust();

// ---------------------------------------------------------------------------
// Test-visible private items (the `#[cfg(test)] mod tests` reaches these)
// ---------------------------------------------------------------------------

namespace detail {

/// `#[derive(Serialize, Deserialize, Default)] struct TrustStore`
///
/// The tests build a store by hand (`TrustStore::default()`, then
/// `store.version = 1` and `store.trusted.insert(..)`) and round-trip it through
/// `serde_json::to_string_pretty`, so the type and its serde members are here.
/// `store_path`, `read_store` and `write_store` are not reached by the tests and
/// stay private in trust.cpp.
struct TrustStore {
  uint32_t version = 0;
  std::unordered_map<std::string, TrustEntry> trusted;

  static Result<TrustStore> from_json(const json::Value& v);
  json::Value to_json() const;
};

// test-visible: private in Rust
Result<std::string> canonical_key(const rtk::Path& filter_path);

// test-visible: private in Rust
/// Risk analysis: `fn print_risk_summary(content: &str)`
void print_risk_summary(std::string_view content);

}  // namespace detail

}  // namespace rtk::hooks::trust
