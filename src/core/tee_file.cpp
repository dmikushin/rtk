//! Legacy file-based recovery ("tee" mode) — may be deprecated. Prefer the
//! sqlite recall store (`[retriever] mode = "sqlite"`); see retriever.rs.

#include "core/tee_file.hpp"

#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/config.hpp"
#include "core/retriever.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::core::tee_file {

namespace {

// ── SHA-256, for `short_hash` below ─────────────────────────────────────────
//
// Rust's `short_hash` digests through the `sha2` crate; the C++ translation
// carries the same algorithm here, since `sha2` appears in this file's
// signature nowhere and the digest is an implementation detail of the six hex
// characters printed.

constexpr uint32_t K256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u};

constexpr uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

/// `Sha256::digest(s.as_bytes())`: the 32-byte digest of `s`.
std::array<uint8_t, 32> sha256_digest(std::string_view s) {
  uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                   0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

  // The message, padded as FIPS 180-4 says: 0x80, zeros, then the bit length.
  std::string msg(s);
  const uint64_t bit_len = static_cast<uint64_t>(s.size()) * 8;
  msg.push_back(static_cast<char>(0x80));
  while (msg.size() % 64 != 56) msg.push_back(static_cast<char>(0));
  for (int i = 7; i >= 0; --i) {
    msg.push_back(static_cast<char>((bit_len >> (i * 8)) & 0xff));
  }

  for (size_t off = 0; off < msg.size(); off += 64) {
    uint32_t w[64];
    for (size_t i = 0; i < 16; ++i) {
      const auto* p = reinterpret_cast<const unsigned char*>(msg.data() + off + i * 4);
      w[i] = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
             (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
    }
    for (size_t i = 16; i < 64; ++i) {
      uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
      uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], k = h[7];
    for (size_t i = 0; i < 64; ++i) {
      uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
      uint32_t ch = (e & f) ^ (~e & g);
      uint32_t temp1 = k + s1 + ch + K256[i] + w[i];
      uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
      uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t temp2 = s0 + maj;
      k = g;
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
    h[7] += k;
  }

  std::array<uint8_t, 32> out{};
  for (size_t i = 0; i < 8; ++i) {
    out[i * 4] = static_cast<uint8_t>(h[i] >> 24);
    out[i * 4 + 1] = static_cast<uint8_t>(h[i] >> 16);
    out[i * 4 + 2] = static_cast<uint8_t>(h[i] >> 8);
    out[i * 4 + 3] = static_cast<uint8_t>(h[i]);
  }
  return out;
}

/// First 6 hex chars (24 bits) of the SHA-256 of `s` — a compact tag to keep
/// shortened slugs distinct. Not collision-resistant on its own: 24 bits hits a
/// birthday collision after only a few thousand distinct slugs. It's safe here
/// because a clash also requires the identical readable prefix *and* the same
/// epoch second, which together scope tee writes exactly as before.
std::string short_hash(std::string_view s) {
  static constexpr char HEX[] = "0123456789abcdef";
  const std::array<uint8_t, 32> digest = sha256_digest(s);
  // `format!("{:x}", HexDisplay(&Sha256::digest(s.as_bytes())[..3]))`
  std::string out;
  for (size_t i = 0; i < 3; ++i) {
    out.push_back(HEX[digest[i] >> 4]);
    out.push_back(HEX[digest[i] & 0x0f]);
  }
  return out;
}

constexpr uint64_t LEGACY_ACTIVITY_WINDOW_SECS = 30 * 86'400;

}  // namespace

/// Sanitize a command slug for use in filenames.
/// Replaces non-alphanumeric chars (except underscore/hyphen) with underscore.
/// Long slugs (usually an embedded file path that duplicates the command the LLM
/// already issued) collapse to a short readable prefix plus a short disambiguating
/// hash, keeping recovery filenames unique but compact — fewer tokens per tee hint.
std::string sanitize_slug(std::string_view slug) {
  std::string sanitized;
  for (const char32_t c : rtk::str::chars(slug)) {
    if (rtk::str::is_ascii_alphanumeric(c) || c == U'_' || c == U'-') {
      sanitized += rtk::str::from_char(c);
    } else {
      sanitized.push_back('_');
    }
  }
  constexpr size_t MAX_READABLE = 24;
  if (sanitized.size() <= MAX_READABLE) {
    return sanitized;
  }
  const std::string prefix = rtk::str::take_chars(sanitized, 8);
  return fmt::format("{}_{}", prefix, short_hash(sanitized));
}

namespace detail {

bool has_recent_logs(const rtk::Path& dir, rtk::SystemTime now) {
  rtk::Result<std::vector<rtk::fs::DirEntry>> entries = rtk::fs::read_dir(dir);
  if (entries.is_err()) return false;
  for (const rtk::fs::DirEntry& e : entries.value()) {
    const std::optional<std::string> ext = e.path.extension();
    if (!ext || *ext != "log") continue;
    rtk::Result<rtk::fs::Metadata> m = rtk::fs::symlink_metadata(e.path);
    if (m.is_err()) continue;
    const rtk::SystemTime mtime = m.value().modified;
    rtk::Result<rtk::Duration> age = now.duration_since(mtime);
    const bool recent = age.is_ok() && age.value().as_secs() < LEGACY_ACTIVITY_WINDOW_SECS;
    if (recent) return true;
  }
  return false;
}

}  // namespace detail

bool legacy_tee_migration_pending() {
  rtk::Result<rtk::core::config::Config> loaded = rtk::core::config::Config::load();
  if (loaded.is_err()) {
    return false;
  }
  const rtk::core::config::Config& config = loaded.value();
  if (config.retriever.mode != rtk::core::retriever::RecoveryMode::Sqlite) {
    return false;
  }
  std::optional<rtk::PathBuf> dir = get_tee_dir(config.retriever);
  if (!dir) {
    return false;
  }
  return detail::has_recent_logs(*dir, rtk::SystemTime::now());
}

std::optional<rtk::PathBuf> resolved_tee_dir() {
  rtk::Result<rtk::core::config::Config> loaded = rtk::core::config::Config::load();
  if (loaded.is_err()) return std::nullopt;
  const rtk::core::retriever::RetrieverConfig cfg = loaded.value().retriever;
  return get_tee_dir(cfg);
}

/// In a test build `RTK_TEE_DIR` is only what the test itself set, never an
/// exported one — that names the developer's own spool — and `tee_directory`
/// comes from the test's own configuration. `cleanup_old_files` deletes from
/// whatever this returns, so a test that sets either points it at a directory
/// of its own.
std::optional<rtk::PathBuf> get_tee_dir(const rtk::core::retriever::RetrieverConfig& cfg) {
  if (std::optional<std::string> dir = rtk::core::user_env::var("RTK_TEE_DIR")) {
    return rtk::PathBuf(std::move(*dir));
  }
  if (cfg.tee_directory) {
    return *cfg.tee_directory;
  }
  std::optional<rtk::PathBuf> data = rtk::core::user_dirs::data();
  if (data) return data->join(rtk::Path("tee"));
  return std::nullopt;
}

namespace detail {

void cleanup_old_files(const rtk::Path& dir, size_t max_files) {
  std::vector<rtk::fs::DirEntry> entries;
  if (rtk::Result<std::vector<rtk::fs::DirEntry>> read = rtk::fs::read_dir(dir)) {
    for (rtk::fs::DirEntry& e : read.value()) {
      const std::optional<std::string> ext = e.path.extension();
      if (ext && *ext == "log") entries.push_back(std::move(e));
    }
  }
  if (entries.size() <= max_files) {
    return;
  }
  std::stable_sort(entries.begin(), entries.end(),
                   [](const rtk::fs::DirEntry& a, const rtk::fs::DirEntry& b) {
                     return a.file_name < b.file_name;
                   });
  const size_t to_remove = entries.size() - max_files;
  for (size_t i = 0; i < to_remove; ++i) {
    // nosemgrep: filesystem-deletion
    (void)rtk::fs::remove_file(entries[i].path);
  }
}

namespace {

std::optional<rtk::Unit> create_tee_dir(const rtk::Path& tee_dir) {
  if (std::optional<rtk::Path> parent = tee_dir.parent()) {
    (void)rtk::core::utils::create_private_dir(*parent);
  }
  rtk::Result<rtk::Unit> made = rtk::core::utils::create_private_dir(tee_dir);
  if (made.is_err()) return std::nullopt;
  return rtk::Unit{};
}

}  // namespace

std::optional<rtk::PathBuf> write_tee_file(std::string_view raw, std::string_view slug,
                                           const rtk::Path& dir, size_t max_file_size,
                                           size_t max_files) {
  // `let slug = sanitize_slug(slug);` — a shadowing binding in Rust. C++ may
  // neither shadow a parameter nor name the new variable in its own
  // initialiser, so the sanitised slug is a distinct binding used below.
  const std::string clean_slug = sanitize_slug(slug);
  rtk::Result<rtk::Duration> since_epoch =
      rtk::SystemTime::now().duration_since(rtk::SystemTime::unix_epoch());
  if (since_epoch.is_err()) return std::nullopt;
  const uint64_t epoch = since_epoch.value().as_secs();
  const std::string filename = fmt::format("{}_{}.log", epoch, clean_slug);
  return write_named_tee_file(raw, filename, dir, max_file_size, max_files);
}

}  // namespace detail

std::optional<rtk::PathBuf> write_named_tee_file(std::string_view raw, std::string_view filename,
                                                 const rtk::Path& dir, size_t max_file_size,
                                                 size_t max_files) {
  std::optional<rtk::Unit> created = detail::create_tee_dir(dir);
  if (!created) return std::nullopt;
  const rtk::PathBuf filepath = dir.join(rtk::Path(filename));
  std::string content;
  if (raw.size() > max_file_size) {
    size_t boundary = 0;
    for (const auto& [i, c] : rtk::str::char_indices(raw)) {
      if (i >= max_file_size) break;
      boundary = i + rtk::str::len_utf8(c);
    }
    content = fmt::format("{}\n\n--- truncated at {} bytes ---", raw.substr(0, boundary),
                          max_file_size);
  } else {
    content = std::string(raw);
  }
  rtk::fs::OpenOptions opts;
  opts.write = true;
  opts.create = true;
  opts.truncate = true;
  rtk::Result<rtk::fs::File> opened = rtk::core::utils::open_private(opts, filepath);
  if (opened.is_err()) return std::nullopt;
  rtk::fs::File file = std::move(opened).value();
  rtk::Result<rtk::Unit> written = file.write_all(content);
  if (written.is_err()) return std::nullopt;
  detail::cleanup_old_files(dir, max_files);
  return filepath;
}

namespace detail {

/// The home the hint's `~/` and `$HOME/` are expanded against: the invoking
/// shell's `$HOME`, which Git Bash/MSYS set themselves and which can differ
/// from the OS profile folder on redirected/roaming Windows profiles. Falls
/// back to `user_dirs::home` when `HOME` is unset.
std::optional<rtk::PathBuf> hint_home() {
  // An empty (but set) HOME would otherwise become an empty PathBuf, and
  // `Path::strip_prefix("")` trivially succeeds for any path — every teed
  // file would then read as "home-relative" and get a bogus `~/` prefix.
  std::optional<std::string> raw = rtk::core::user_dirs::env_path("HOME");
  if (raw && raw->empty()) raw = std::nullopt;
  std::optional<rtk::PathBuf> from_env;
  if (raw) from_env = rtk::PathBuf(std::move(*raw));
  if (from_env) return from_env;
  return rtk::core::user_dirs::home();
}

std::string display_path(const rtk::Path& path) {
  std::optional<rtk::PathBuf> home = hint_home();
  if (home) {
    if (std::optional<rtk::Path> relative = path.strip_prefix(*home)) {
      // Normalize to forward slashes so the hint never mixes `~/` with
      // native (backslash) separators on Windows.
      std::string shown = relative->display();
      std::replace(shown.begin(), shown.end(), rtk::MAIN_SEPARATOR, '/');
      return fmt::format("~/{}", shown);
    }
  }
  return path.display();
}

namespace {

bool needs_shell_quoting(std::string_view path) {
  for (const char32_t c : rtk::str::chars(path)) {
    if (rtk::str::is_whitespace(c)) return true;
    switch (c) {
      case U'\'':
      case U'"':
      case U'\\':
      case U'$':
      case U'`':
      case U'!':
      case U'#':
      case U'&':
      case U'(':
      case U')':
      case U';':
      case U'<':
      case U'>':
      case U'?':
      case U'[':
      case U']':
      case U'{':
      case U'}':
      case U'|':
      case U'*':
        return true;
      default:
        break;
    }
  }
  return false;
}

std::string escape_double_quoted_path(std::string_view path) {
  std::string escaped;
  escaped.reserve(path.size());
  for (const char32_t c : rtk::str::chars(path)) {
    if (c == U'\\' || c == U'"' || c == U'$' || c == U'`') {
      escaped.push_back('\\');
    }
    escaped += rtk::str::from_char(c);
  }
  return escaped;
}

}  // namespace

std::string display_shell_path(const rtk::Path& path) {
  const std::string display = display_path(path);
  if (!needs_shell_quoting(display)) {
    return display;
  }

  if (std::optional<std::string_view> relative = rtk::str::strip_prefix(display, "~/")) {
    std::string relative_path(*relative);
    std::replace(relative_path.begin(), relative_path.end(), rtk::MAIN_SEPARATOR, '/');
    return fmt::format("\"$HOME/{}\"", escape_double_quoted_path(relative_path));
  }

  return fmt::format("\"{}\"", escape_double_quoted_path(display));
}

namespace {

std::optional<rtk::PathBuf> write(const rtk::core::retriever::RetrieverConfig& cfg,
                                  std::string_view content, std::string_view slug) {
  std::optional<rtk::PathBuf> dir = get_tee_dir(cfg);
  if (!dir) return std::nullopt;
  return write_tee_file(content, slug, *dir, cfg.tee_max_file_size, cfg.tee_max_files);
}

}  // namespace

}  // namespace detail

std::string format_hint(const rtk::Path& path) {
  return fmt::format("[full output: {}]", detail::display_shell_path(path));
}

std::optional<std::string> tee_and_hint(const rtk::core::retriever::RetrieverConfig& cfg,
                                        std::string_view raw, std::string_view slug) {
  std::optional<rtk::PathBuf> path = detail::write(cfg, raw, slug);
  if (!path) return std::nullopt;
  return format_hint(*path);
}

std::optional<std::string> force_tee_hint(const rtk::core::retriever::RetrieverConfig& cfg,
                                          std::string_view content, std::string_view slug) {
  std::optional<rtk::PathBuf> path = detail::write(cfg, content, slug);
  if (!path) return std::nullopt;
  return fmt::format("[full output: {}]", detail::display_shell_path(*path));
}

std::optional<std::string> force_tee_tail_hint(const rtk::core::retriever::RetrieverConfig& cfg,
                                               std::string_view content, std::string_view slug,
                                               size_t line_offset) {
  std::optional<rtk::PathBuf> path = detail::write(cfg, content, slug);
  if (!path) return std::nullopt;
  return fmt::format("[see remaining: tail -n +{} {}]", line_offset,
                     detail::display_shell_path(*path));
}

}  // namespace rtk::core::tee_file
