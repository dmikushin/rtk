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

#include "hooks/trust.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/constants.hpp"
#include "core/toml_filter.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rtk::hooks::trust {

// ---------------------------------------------------------------------------
// SHA-256 (FIPS 180-4), self-contained.
//
// Rust uses the `sha2` crate; the port writes the same digest here because the
// build has no crypto library. The output is exactly sha2's: 32 bytes, and
// `compute_hash_bytes` renders them as lowercase hex like `{:x}` on
// `HexDisplay`.
// ---------------------------------------------------------------------------

namespace {

constexpr std::array<uint32_t, 64> SHA256_K = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

/// Pad the message and run the compression function, returning the digest.
std::array<uint8_t, 32> sha256(std::string_view data) {
  std::array<uint32_t, 8> h = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                               0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

  // Padding: 0x80, then zeros, then the 64-bit big-endian bit length, so the
  // whole is a multiple of 64 bytes.
  uint64_t bit_len = static_cast<uint64_t>(data.size()) * 8;
  std::string msg(data);
  msg.push_back(static_cast<char>(0x80));
  while (msg.size() % 64 != 56) {
    msg.push_back(static_cast<char>(0));
  }
  for (int i = 7; i >= 0; --i) {
    msg.push_back(static_cast<char>((bit_len >> (i * 8)) & 0xff));
  }

  for (size_t block = 0; block < msg.size(); block += 64) {
    std::array<uint32_t, 64> w{};
    for (size_t i = 0; i < 16; ++i) {
      const uint8_t* p = reinterpret_cast<const uint8_t*>(msg.data()) + block + i * 4;
      w[i] = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
             (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
    }
    for (size_t i = 16; i < 64; ++i) {
      uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
      uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (size_t i = 0; i < 64; ++i) {
      uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
      uint32_t ch = (e & f) ^ (~e & g);
      uint32_t temp1 = hh + S1 + ch + SHA256_K[i] + w[i];
      uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
      uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t temp2 = S0 + maj;
      hh = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
  }

  std::array<uint8_t, 32> out{};
  for (size_t i = 0; i < 8; ++i) {
    out[i * 4] = static_cast<uint8_t>((h[i] >> 24) & 0xff);
    out[i * 4 + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xff);
    out[i * 4 + 2] = static_cast<uint8_t>((h[i] >> 8) & 0xff);
    out[i * 4 + 3] = static_cast<uint8_t>(h[i] & 0xff);
  }
  return out;
}

/// `{:x}` on a slice of bytes: lowercase hex, two digits per byte.
std::string hex_lower(const std::array<uint8_t, 32>& bytes) {
  static constexpr char DIGITS[] = "0123456789abcdef";
  std::string s;
  s.reserve(bytes.size() * 2);
  for (uint8_t b : bytes) {
    s.push_back(DIGITS[b >> 4]);
    s.push_back(DIGITS[b & 0xf]);
  }
  return s;
}

}  // namespace

// ---------------------------------------------------------------------------
// Store path
// ---------------------------------------------------------------------------

namespace {

Result<rtk::PathBuf> store_path() {
  std::optional<rtk::PathBuf> data_dir =
      rtk::core::user_dirs::data();
  if (!data_dir) return rtk::Err(rtk::Error::msg("Cannot determine local data directory"));
  return data_dir->join(rtk::Path(rtk::core::constants::TRUSTED_FILTERS_JSON));
}

Result<detail::TrustStore> read_store() {
  rtk::PathBuf path = RTK_TRY(store_path());
  if (!path.exists()) {
    return detail::TrustStore{};
  }
  std::string content = RTK_TRY(rtk::fs::read_to_string(path).with_context([&] {
    return fmt::format("Failed to read trust store: {}", path.display());
  }));
  auto parsed = rtk::json::from_str(content).and_then(detail::TrustStore::from_json);
  if (parsed.is_err()) {
    return rtk::Err(std::move(parsed).error().context(
        fmt::format("Failed to parse trust store: {}", path.display())));
  }
  return std::move(parsed).value();
}

Result<Unit> write_store(const detail::TrustStore& store) {
  rtk::PathBuf path = RTK_TRY(store_path());
  if (auto parent = path.parent()) {
    RTK_TRY_VOID(rtk::fs::create_dir_all(*parent).with_context(
        [&] { return fmt::format("Failed to create directory: {}", parent->display()); }));
  }
  std::string content = rtk::json::to_string_pretty(store.to_json());
  RTK_TRY_VOID(rtk::fs::write(path, content).with_context(
      [&] { return fmt::format("Failed to write trust store: {}", path.display()); }));
  return rtk::Ok();
}

}  // namespace

// ---------------------------------------------------------------------------
// Canonical path helper
// ---------------------------------------------------------------------------

namespace detail {

Result<std::string> canonical_key(const rtk::Path& filter_path) {
  // Resolve symlinks and produce an absolute path. No fallback — if we can't
  // canonicalize, we can't safely key the trust entry (fail-closed).
  rtk::Path canonical = RTK_TRY(rtk::fs::canonicalize(filter_path).with_context(
      [&] { return fmt::format("Cannot resolve path: {}", filter_path.display()); }));
  return canonical.to_string_lossy();
}

}  // namespace detail

// ---------------------------------------------------------------------------
// Serde members
// ---------------------------------------------------------------------------

namespace detail {

Result<TrustStore> TrustStore::from_json(const json::Value& v) {
  RTK_TRY_VOID(rtk::json::expect_object(v));
  TrustStore out;
  out.version = RTK_TRY(rtk::json::field<uint32_t>(v, "version"));
  // `trusted: HashMap<String, TrustEntry>` with no `#[serde(default)]`: the key
  // must be present and an object, and `compat/json.hpp` has no Converter for a
  // map, so the entries are read here.
  const json::Value* trusted = rtk::json::get(v, "trusted");
  if (!trusted) return rtk::Err(rtk::json::detail::missing_field("trusted"));
  const json::Value::object_t* entries = rtk::json::as_object(*trusted);
  if (!entries) return rtk::Err(rtk::json::detail::type_error(*trusted, "a map"));
  for (const auto& [key, value] : *entries) {
    out.trusted.emplace(key, RTK_TRY(TrustEntry::from_json(value)));
  }
  return out;
}

json::Value TrustStore::to_json() const {
  json::Value v = json::Value::object();
  v["version"] = version;
  json::Value t = json::Value::object();
  for (const auto& [key, entry] : trusted) {
    t[key] = entry.to_json();
  }
  v["trusted"] = std::move(t);
  return v;
}

}  // namespace detail

Result<TrustEntry> TrustEntry::from_json(const json::Value& v) {
  RTK_TRY_VOID(rtk::json::expect_object(v));
  TrustEntry out;
  out.sha256 = RTK_TRY(rtk::json::field<std::string>(v, "sha256"));
  out.trusted_at = RTK_TRY(rtk::json::field<std::string>(v, "trusted_at"));
  return out;
}

json::Value TrustEntry::to_json() const {
  json::Value v = json::Value::object();
  v["sha256"] = sha256;
  v["trusted_at"] = trusted_at;
  return v;
}

// ---------------------------------------------------------------------------
// TrustStatus
// ---------------------------------------------------------------------------

const TrustStatus TrustStatus::Trusted{TrustStatus::Kind::Trusted, std::string(), std::string()};
const TrustStatus TrustStatus::Untrusted{TrustStatus::Kind::Untrusted, std::string(), std::string()};
const TrustStatus TrustStatus::EnvOverride{TrustStatus::Kind::EnvOverride, std::string(),
                                           std::string()};

TrustStatus TrustStatus::content_changed(std::string expected, std::string actual) {
  TrustStatus s;
  s.kind = Kind::ContentChanged;
  s.expected = std::move(expected);
  s.actual = std::move(actual);
  return s;
}

std::string TrustStatus::to_string_debug() const {
  switch (kind) {
    case Kind::Trusted: return "Trusted";
    case Kind::Untrusted: return "Untrusted";
    case Kind::EnvOverride: return "EnvOverride";
    case Kind::ContentChanged:
      return fmt::format("ContentChanged {{ expected: {}, actual: {} }}",
                         rtk::str::debug(expected), rtk::str::debug(actual));
  }
  return "";  // unreachable
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

/// Compute SHA-256 of an in-memory byte buffer, returned as lowercase hex.
std::string compute_hash_bytes(std::string_view content) {
  return hex_lower(sha256(content));
}

Result<TrustStatus> check_trust(const rtk::Path& filter_path) {
  return RTK_TRY(check_trust_with_content(filter_path)).first;
}

/// Reads the file once, hashes those bytes, and returns the trust status with
/// the verified content. Content is `Some` only for `Trusted` / `EnvOverride`.
Result<std::pair<TrustStatus, std::optional<std::string>>> check_trust_with_content(
    const rtk::Path& filter_path) {
  std::optional<std::string> trust_var = rtk::core::user_env::var("RTK_TRUST_PROJECT_FILTERS");
  if (trust_var && *trust_var == "1") {
    bool in_ci = rtk::core::user_env::var("CI").has_value() ||
                 rtk::core::user_env::var("GITHUB_ACTIONS").has_value() ||
                 rtk::core::user_env::var("GITLAB_CI").has_value() ||
                 rtk::core::user_env::var("JENKINS_URL").has_value() ||
                 rtk::core::user_env::var("BUILDKITE").has_value();
    if (in_ci) {
      std::string content = RTK_TRY(rtk::fs::read_to_string(filter_path).with_context(
          [&] { return fmt::format("Failed to read filter: {}", filter_path.display()); }));
      return std::make_pair(TrustStatus::EnvOverride, std::optional<std::string>(std::move(content)));
    }
    rtk::io::eprintln(
        "[rtk] WARNING: RTK_TRUST_PROJECT_FILTERS=1 ignored (CI environment not detected)");
  }

  auto bytes_result = rtk::fs::read(filter_path);
  if (bytes_result.is_err()) {
    return std::make_pair(TrustStatus::Untrusted, std::nullopt);
  }
  std::string bytes = std::move(bytes_result).value();

  std::string key = RTK_TRY(detail::canonical_key(filter_path));
  auto store_result = read_store();
  detail::TrustStore store;
  if (store_result.is_ok()) {
    store = std::move(store_result).value();
  } else {
    rtk::io::eprintln(
        "[rtk] WARNING: trust store unreadable ({}), treating all filters as untrusted",
        std::move(store_result).error().to_string());
    store = detail::TrustStore{};
  }

  auto it = store.trusted.find(key);
  if (it == store.trusted.end()) {
    return std::make_pair(TrustStatus::Untrusted, std::nullopt);
  }
  const TrustEntry& entry = it->second;

  std::string actual_hash = compute_hash_bytes(bytes);

  if (actual_hash == entry.sha256) {
    if (rtk::str::is_valid_utf8(bytes)) {
      return std::make_pair(TrustStatus::Trusted, std::optional<std::string>(std::move(bytes)));
    } else {
      rtk::io::eprintln(
          "[rtk] WARNING: trusted filter {} is not valid UTF-8 — treating as untrusted",
          filter_path.display());
      return std::make_pair(TrustStatus::Untrusted, std::nullopt);
    }
  } else {
    return std::make_pair(TrustStatus::content_changed(entry.sha256, actual_hash), std::nullopt);
  }
}

/// Store a pre-computed SHA-256 hash as trusted (avoids TOCTOU re-read).
Result<Unit> trust_filter_with_hash(const rtk::Path& filter_path, std::string_view hash) {
  std::string key = RTK_TRY(detail::canonical_key(filter_path));

  auto store_result = read_store();
  detail::TrustStore store =
      store_result.is_ok() ? std::move(store_result).value() : detail::TrustStore{};
  store.version = 1;
  store.trusted.insert_or_assign(
      std::move(key), TrustEntry{std::string(hash), rtk::chrono::DateTime::now_utc().to_rfc3339()});
  return write_store(store);
}

/// Remove trust entry for a filter path.
Result<bool> untrust_filter(const rtk::Path& filter_path) {
  std::string key = RTK_TRY(detail::canonical_key(filter_path));
  auto store_result = read_store();
  detail::TrustStore store =
      store_result.is_ok() ? std::move(store_result).value() : detail::TrustStore{};
  bool removed = store.trusted.erase(key) > 0;
  if (removed) {
    RTK_TRY_VOID(write_store(store));
  }
  return removed;
}

/// List all trusted projects.
Result<std::unordered_map<std::string, TrustEntry>> list_trusted() {
  auto store_result = read_store();
  detail::TrustStore store =
      store_result.is_ok() ? std::move(store_result).value() : detail::TrustStore{};
  return store.trusted;
}

std::vector<rtk::PathBuf> gated_filter_paths() {
  std::vector<rtk::PathBuf> out;
  for (auto& [scope, path] : gated_filter_paths_labeled()) {
    (void)scope;
    out.push_back(std::move(path));
  }
  return out;
}

std::vector<std::pair<std::string_view, rtk::PathBuf>> gated_filter_paths_labeled() {
  std::vector<std::pair<std::string_view, rtk::PathBuf>> paths;
  paths.emplace_back("project", rtk::core::user_dirs::in_working_dir(".rtk/filters.toml"));
  if (auto dir = rtk::core::user_dirs::config()) {
    paths.emplace_back("global", dir->join(rtk::Path(rtk::core::constants::FILTERS_TOML)));
  }
  return paths;
}

size_t untrusted_active_filter_count() {
  size_t total = 0;
  for (auto& [scope, path] : gated_filter_paths_labeled()) {
    (void)scope;
    if (!path.exists()) continue;
    Result<TrustStatus> status = check_trust(path);
    TrustStatus resolved = status.is_ok() ? std::move(status).value() : TrustStatus::Untrusted;
    if (resolved == TrustStatus::Trusted || resolved == TrustStatus::EnvOverride) continue;
    auto content = rtk::fs::read_to_string(path);
    size_t count = content.is_ok()
                       ? rtk::core::toml_filter::active_filter_summaries(content.value()).size()
                       : 0;
    total += count;
  }
  return total;
}

// ---------------------------------------------------------------------------
// CLI commands
// ---------------------------------------------------------------------------

/// Run `rtk trust` — review and trust project-local filters.
Result<Unit> run_trust(bool list, bool yes) {
  if (list) {
    auto trusted = RTK_TRY(list_trusted());
    if (trusted.empty()) {
      rtk::io::println("No trusted filters.");
      return rtk::Ok();
    }
    rtk::io::println("Trusted filters:");
    rtk::io::println("{}", rtk::str::repeat("═", 60));
    for (auto& [path, entry] : trusted) {
      // `entry.trusted_at.get(..10).unwrap_or(&entry.trusted_at)`: `get` is None
      // when 10 is past the end or is not a char boundary.
      std::string_view date = entry.trusted_at;
      if (auto head = rtk::str::get(entry.trusted_at, 0, 10)) date = *head;
      rtk::io::println("  {} (trusted {})", path, date);
      rtk::io::println("    sha256:{}", entry.sha256);
    }
    return rtk::Ok();
  }

  bool interactive = rtk::io::stdin_is_terminal();
  bool found_any = false;
  bool enabled_any = false;
  bool had_error = false;
  for (auto& [scope, filter_path] : gated_filter_paths_labeled()) {
    if (!filter_path.exists()) {
      continue;
    }
    std::string bytes = RTK_TRY(rtk::fs::read(filter_path).with_context(
        [&] { return fmt::format("Failed to read {}", filter_path.display()); }));
    std::string content = rtk::str::from_utf8_lossy(bytes);

    if (auto err = rtk::core::toml_filter::filter_parse_error(content)) {
      had_error = true;
      rtk::io::eprintln("  {} — invalid TOML, not loaded: {}", filter_path.display(), *err);
      continue;
    }
    std::vector<std::pair<std::string, std::string>> filters =
        rtk::core::toml_filter::active_filter_summaries(content);
    if (filters.empty()) {
      continue;
    }
    found_any = true;

    Result<TrustStatus> status = check_trust(filter_path);
    TrustStatus resolved = status.is_ok() ? std::move(status).value() : TrustStatus::Untrusted;
    if (resolved == TrustStatus::Trusted || resolved == TrustStatus::EnvOverride) {
      rtk::io::eprintln("  {} already trusted.", filter_path.display());
      enabled_any = true;
      continue;
    }

    print_filter_notice(filter_path, scope, filters);
    detail::print_risk_summary(content);

    // `if !(yes || confirm_enable_at_tty()?)`: `||` short-circuits, so the prompt
    // is not printed when `--yes` was given.
    bool enable = yes;
    if (!enable) enable = RTK_TRY(confirm_enable_at_tty());
    if (!enable) {
      rtk::io::eprintln("  Not enabled — re-run `rtk trust --yes` to trust non-interactively.");
      continue;
    }
    std::string hash = compute_hash_bytes(bytes);
    RTK_TRY_VOID(trust_filter_with_hash(filter_path, hash));
    enabled_any = true;
    rtk::io::eprintln("  Enabled — revoke with `rtk untrust`.");
  }

  if (!found_any) {
    if (had_error) {
      RTK_BAIL("Filter file present but not valid TOML — see the error above.");
    }
    RTK_BAIL("No custom filters found (.rtk/filters.toml, ~/.config/rtk/filters.toml)");
  }
  if (!enabled_any) {
    if (!interactive) {
      RTK_BAIL("Custom filters found but none enabled — re-run `rtk trust --yes`.");
    }
    return rtk::Ok();
  }
  rtk::io::println("Filters will now be applied.");
  return rtk::Ok();
}

void print_filter_notice(const rtk::Path& path, std::string_view scope,
                         const std::vector<std::pair<std::string, std::string>>& filters) {
  std::string_view yellow = "\x1b[33m";
  std::string_view reset = "\x1b[0m";
  rtk::io::eprintln();
  rtk::io::eprintln(
      "{yellow}Detected {} custom {scope} scoped toml filter(s) in {} — they rewrite matching "
      "command output:{reset}",
      filters.size(), path.display(), fmt::arg("yellow", yellow), fmt::arg("scope", scope),
      fmt::arg("reset", reset));
  for (const auto& [name, regex] : filters) {
    // `{name:<20}` pads on chars, so rtk::str::pad_left_align does the work {fmt}
    // would do on display width.
    rtk::io::eprintln("{yellow}    {} {}{reset}", rtk::str::pad_left_align(name, 20), regex,
                      fmt::arg("yellow", yellow), fmt::arg("reset", reset));
  }
}

Result<bool> confirm_enable_at_tty() {
  if (!rtk::io::stdin_is_terminal()) {
    return false;
  }
  rtk::io::eprint("\x1b[33m  Enable these filters? [y/N] \x1b[0m");
  std::string line;
  RTK_TRY_VOID(rtk::io::stdin_read_line(line).with_context(
      [] { return std::string("Failed to read user input"); }));
  std::string lowered = rtk::str::to_lowercase(rtk::str::trim(line));
  return lowered == "y" || lowered == "yes";
}

/// Run `rtk untrust` — revoke trust for project-local filters.
Result<Unit> run_untrust() {
  bool revoked_any = false;
  for (const rtk::PathBuf& filter_path : gated_filter_paths()) {
    Result<bool> removed = untrust_filter(filter_path);
    if (removed.is_ok() && removed.value()) {
      revoked_any = true;
      rtk::io::println("Trust revoked for {}", filter_path.display());
    }
  }
  if (!revoked_any) {
    rtk::io::println("No trusted filters found to revoke.");
  }
  return rtk::Ok();
}

// ---------------------------------------------------------------------------
// Risk analysis
// ---------------------------------------------------------------------------

namespace detail {

void print_risk_summary(std::string_view content) {
  size_t filter_count = rtk::core::toml_filter::active_filter_summaries(content).size();
  bool has_replace = rtk::str::contains(content, "replace");
  bool has_match_output = rtk::str::contains(content, "match_output");
  bool has_dot_pattern = rtk::str::contains(content, "pattern = \".\"") ||
                         rtk::str::contains(content, "pattern = '.'");

  rtk::io::println("Risk summary:");
  rtk::io::println("  Filters: {}", filter_count);

  if (has_replace) {
    rtk::io::println("  [!] Contains 'replace' rules (can rewrite output)");
  }
  if (has_match_output) {
    rtk::io::println("  [!] Contains 'match_output' rules (can replace entire output)");
  }
  if (has_dot_pattern) {
    rtk::io::println("  [!] Contains catch-all pattern '.' (matches everything)");
  }
  if (!has_replace && !has_match_output && !has_dot_pattern) {
    rtk::io::println("  No high-risk patterns detected.");
  }
}

}  // namespace detail

}  // namespace rtk::hooks::trust
