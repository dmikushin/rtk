//! Content-addressed recall store backing `rtk recall`.

#include "core/retriever.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/config.hpp"
#include "core/constants.hpp"
#include "core/tee_file.hpp"
#include "core/tracking.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rtk::core::retriever {

namespace {

// ── SHA-256, for `content_hash` below ───────────────────────────────────────
//
// Rust's `content_hash` digests through the `sha2` crate; the C++ translation
// carries the same algorithm here, since `sha2` appears in this file's
// signature nowhere and the digest is an implementation detail of the sixteen
// hex characters that name an entry. (`core/tee_file.cpp` carries the same
// algorithm for its own `short_hash`.)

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

/// `Sha256::digest(bytes)`: the 32-byte digest of `bytes`.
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

constexpr char HEX[] = "0123456789abcdef";

/// flate2's `Compression::default()`, which is `Compression(6)`.
constexpr int GZIP_LEVEL = 6;

/// `std::io::stdout().lock()`, the writer `run_recall` hands `recall_from`:
/// `compat/io.hpp`'s buffered stdout, flushed as Rust's own is.
class StdoutWriter : public detail::Writer {
 public:
  rtk::Result<size_t> write(std::string_view data) override {
    RTK_TRY_VOID(rtk::io::stdout_write_all(data));
    return data.size();
  }
  rtk::Result<rtk::Unit> flush() override { return rtk::io::stdout_flush(); }
};

}  // namespace

// `const DEFAULT_MAX_ENTRY_BYTES`, `DEFAULT_MAX_ENTRIES`, `DEFAULT_RETENTION_DAYS`,
// `HASH_HEX_LEN`, `DEFAULT_TEE_MAX_FILES`, `DEFAULT_TEE_MAX_FILE_SIZE` are the
// header's (`HASH_HEX_LEN` in `detail`).

// #[derive(Debug, Clone, Copy, PartialEq, Default, Serialize, Deserialize)]
// #[serde(rename_all = "lowercase")]
// pub enum RecoveryMode { #[default] Sqlite, Tee, Disabled }

std::optional<RecoveryMode> from_name(std::string_view name) {
  if (name == "sqlite") return RecoveryMode::Sqlite;
  if (name == "tee") return RecoveryMode::Tee;
  if (name == "disabled") return RecoveryMode::Disabled;
  return std::nullopt;
}

std::string_view name(RecoveryMode mode) {
  switch (mode) {
    case RecoveryMode::Sqlite:
      return "sqlite";
    case RecoveryMode::Tee:
      return "tee";
    case RecoveryMode::Disabled:
      return "disabled";
  }
  return "sqlite";
}

rtk::Result<RetrieverConfig> RetrieverConfig::from_toml(const toml::table& value) {
  // `#[serde(default)]` on the struct: every key below is optional, and an
  // absent one keeps the default initialiser the header declares.
  RetrieverConfig out;
  if (const toml::node* node = value.get("mode")) {
    std::optional<std::string> text = node->value<std::string>();
    if (!text) {
      RTK_BAIL("invalid type: expected a string for `mode`");
    }
    std::optional<RecoveryMode> parsed = from_name(*text);
    if (!parsed) {
      RTK_BAIL("unknown variant `{}`, expected one of `sqlite`, `tee`, `disabled`", *text);
    }
    out.mode = *parsed;
  }
  const auto read_usize = [&](const char* key, size_t& into) -> rtk::Result<rtk::Unit> {
    if (const toml::node* node = value.get(key)) {
      std::optional<int64_t> n = node->value<int64_t>();
      if (!n) RTK_BAIL("invalid type: expected an integer for `{}`", key);
      into = static_cast<size_t>(*n);
    }
    return rtk::Ok();
  };
  RTK_TRY_VOID(read_usize("max_entry_bytes", out.max_entry_bytes));
  RTK_TRY_VOID(read_usize("max_entries", out.max_entries));
  if (const toml::node* node = value.get("retention_days")) {
    std::optional<int64_t> n = node->value<int64_t>();
    if (!n) RTK_BAIL("invalid type: expected an integer for `retention_days`");
    out.retention_days = static_cast<uint32_t>(*n);
  }
  if (const toml::node* node = value.get("compression")) {
    std::optional<bool> b = node->value<bool>();
    if (!b) RTK_BAIL("invalid type: expected a boolean for `compression`");
    out.compression = *b;
  }
  const auto read_path = [&](const char* key, std::optional<rtk::PathBuf>& into) -> rtk::Result<rtk::Unit> {
    if (const toml::node* node = value.get(key)) {
      std::optional<std::string> text = node->value<std::string>();
      if (!text) RTK_BAIL("invalid type: expected a string for `{}`", key);
      into = rtk::PathBuf(*text);
    }
    return rtk::Ok();
  };
  RTK_TRY_VOID(read_path("database_path", out.database_path));
  RTK_TRY_VOID(read_usize("tee_max_files", out.tee_max_files));
  RTK_TRY_VOID(read_usize("tee_max_file_size", out.tee_max_file_size));
  RTK_TRY_VOID(read_path("tee_directory", out.tee_directory));
  if (const toml::node* node = value.get("tee_on_success")) {
    std::optional<bool> b = node->value<bool>();
    if (!b) RTK_BAIL("invalid type: expected a boolean for `tee_on_success`");
    out.tee_on_success = *b;
  }
  return out;
}

toml::table RetrieverConfig::to_toml() const {
  toml::table out;
  out.insert("mode", std::string(name(mode)));
  out.insert("max_entry_bytes", static_cast<int64_t>(max_entry_bytes));
  out.insert("max_entries", static_cast<int64_t>(max_entries));
  out.insert("retention_days", static_cast<int64_t>(retention_days));
  out.insert("compression", compression);
  // #[serde(skip_serializing_if = "Option::is_none")]
  if (database_path) out.insert("database_path", database_path->to_string_lossy());
  out.insert("tee_max_files", static_cast<int64_t>(tee_max_files));
  out.insert("tee_max_file_size", static_cast<int64_t>(tee_max_file_size));
  // #[serde(skip_serializing_if = "Option::is_none")]
  if (tee_directory) out.insert("tee_directory", tee_directory->to_string_lossy());
  out.insert("tee_on_success", tee_on_success);
  return out;
}

namespace detail {

/// `fn now_secs() -> i64` is private and reaches nothing the tests call.
namespace {

int64_t now_secs() {
  rtk::Result<Duration> since = rtk::SystemTime::now().duration_since(rtk::SystemTime::unix_epoch());
  if (since.is_err()) return 0;
  return static_cast<int64_t>(since.value().as_secs());
}

}  // namespace

std::string content_hash(std::string_view command, std::string_view content) {
  std::string message(command);
  message.push_back(static_cast<char>(0));
  message.append(content);
  const std::array<uint8_t, 32> digest = sha256_digest(message);
  // `format!("{:x}", HexDisplay(&hasher.finalize()[..HASH_HEX_LEN / 2]))`
  std::string out;
  for (size_t i = 0; i < HASH_HEX_LEN / 2; ++i) {
    out.push_back(HEX[digest[i] >> 4]);
    out.push_back(HEX[digest[i] & 0x0f]);
  }
  return out;
}

size_t count_lines(std::string_view bytes) {
  if (bytes.empty()) {
    return 0;
  }
  const size_t newlines = static_cast<size_t>(std::count(bytes.begin(), bytes.end(), '\n'));
  if (bytes.back() == '\n') {
    return newlines;
  }
  return newlines + 1;
}

std::string_view slice_from_line(std::string_view bytes, size_t from) {
  if (from <= 1) {
    return bytes;
  }
  size_t seen = 0;
  for (size_t i = 0; i < bytes.size(); ++i) {
    if (bytes[i] == '\n') {
      seen += 1;
      if (seen == from - 1) {
        return bytes.substr(i + 1);
      }
    }
  }
  return std::string_view{};
}

std::string_view slice_first_lines(std::string_view bytes, size_t n) {
  if (n == 0) {
    return std::string_view{};
  }
  size_t seen = 0;
  for (size_t i = 0; i < bytes.size(); ++i) {
    if (bytes[i] == '\n') {
      seen += 1;
      if (seen == n) {
        return bytes.substr(0, i + 1);
      }
    }
  }
  return bytes;
}

std::string grep_bytes(std::string_view input, std::string_view pattern) {
  std::optional<rtk::Regex> re;
  rtk::Result<rtk::Regex> compiled = rtk::Regex::new_bytes(pattern);
  if (compiled.is_ok()) {
    re = std::move(compiled).value();
  } else {
    rtk::Result<rtk::Regex> escaped = rtk::Regex::new_bytes(rtk::regex_escape(pattern));
    if (escaped.is_ok()) re = std::move(escaped).value();
  }
  if (!re) {
    return std::string(input);
  }
  std::string out;
  for (const std::string_view line : rtk::str::split_inclusive(input, U'\n')) {
    const std::optional<std::string_view> suffix = rtk::str::strip_suffix(line, std::string_view("\n"));
    const std::string_view body = suffix ? *suffix : line;
    if (re->is_match(body)) {
      out.append(line);
    }
  }
  return out;
}

rtk::Result<std::string> gzip(std::string_view data) {
  z_stream stream{};
  if (deflateInit2(&stream, GZIP_LEVEL, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
    return rtk::Err(rtk::Error::msg("gzip write"));
  }
  struct End {
    z_stream* stream;
    ~End() { deflateEnd(stream); }
  } end{&stream};

  std::string out;
  char buffer[16384];
  size_t fed = 0;
  int code = Z_OK;
  while (true) {
    if (stream.avail_in == 0 && fed < data.size()) {
      const size_t chunk = std::min<size_t>(data.size() - fed, 0xffffffffu);
      stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data() + fed));
      stream.avail_in = static_cast<uInt>(chunk);
      fed += chunk;
    }
    stream.next_out = reinterpret_cast<Bytef*>(buffer);
    stream.avail_out = sizeof buffer;
    code = deflate(&stream, Z_FINISH);
    if (code == Z_STREAM_ERROR) {
      return rtk::Err(rtk::Error::msg("gzip finish"));
    }
    out.append(buffer, sizeof buffer - stream.avail_out);
    if (code == Z_STREAM_END) break;
  }
  // flate2's `GzBuilder` writes OS byte 255 ("cross-platform reproducible
  // streams") where zlib writes 3 (Unix); the rest of the header matches.
  if (out.size() >= 10) out[9] = static_cast<char>(0xff);
  return out;
}

rtk::Result<std::string> gunzip(std::string_view data) {
  z_stream stream{};
  if (inflateInit2(&stream, 15 + 16) != Z_OK) {
    return rtk::Err(rtk::Error::msg("gunzip"));
  }
  struct End {
    z_stream* stream;
    ~End() { inflateEnd(stream); }
  } end{&stream};

  std::string out;
  char buffer[16384];
  size_t fed = 0;
  while (true) {
    if (stream.avail_in == 0 && fed < data.size()) {
      const size_t chunk = std::min<size_t>(data.size() - fed, 0xffffffffu);
      stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data() + fed));
      stream.avail_in = static_cast<uInt>(chunk);
      fed += chunk;
    }
    stream.next_out = reinterpret_cast<Bytef*>(buffer);
    stream.avail_out = sizeof buffer;
    const int code = inflate(&stream, Z_NO_FLUSH);
    if (code != Z_OK && code != Z_STREAM_END) {
      return rtk::Err(rtk::Error::msg("gunzip"));
    }
    out.append(buffer, sizeof buffer - stream.avail_out);
    if (code == Z_STREAM_END) break;
    if (stream.avail_in == 0 && fed >= data.size() && code == Z_OK && stream.avail_out != 0) {
      // Truncated stream: zlib has no more input and asked for none.
      return rtk::Err(rtk::Error::msg("gunzip"));
    }
  }
  return out;
}

rtk::Result<rtk::PathBuf> db_path(const RetrieverConfig& cfg) {
  if (std::optional<std::string> from_env = rtk::core::user_env::var("RTK_RECALL_DB")) {
    return rtk::PathBuf(*from_env);
  }
  if (cfg.database_path) {
    return *cfg.database_path;
  }
  // A test that names no store must never reach the developer's own: its rows
  // would mix with real usage. `user_dirs::data` answers
  // with a scratch directory in a test build.
  std::optional<rtk::PathBuf> base = rtk::core::user_dirs::data();
  if (!base) return rtk::Err(rtk::Error::msg("no local data directory available"));
  return base->join(rtk::Path(rtk::core::constants::RECALL_DB));
}

rtk::Result<rtk::core::db::Opened> open_path(const rtk::Path& path) {
  return rtk::core::db::open_and_migrate(path, SCHEMA(), rtk::core::db::MigrationMode::GatedByVersion);
}

/// The store at `path`, or `None` when there is none: nothing is created.
rtk::Result<std::optional<rtk::core::db::Opened>> open_existing_path(const rtk::Path& path) {
  return rtk::core::db::open_existing_and_migrate(path, SCHEMA(),
                                                 rtk::core::db::MigrationMode::GatedByVersion);
}

#ifdef RTK_TEST
/// A fresh connection to the store, creating it if needed.
rtk::Result<rtk::core::db::Connection> open(const RetrieverConfig& cfg) {
  rtk::Result<rtk::core::db::Opened> opened = open_path(RTK_TRY(db_path(cfg)));
  if (opened.is_err()) return rtk::Err(std::move(opened).error());
  return std::move(opened).value().conn;
}
#endif

std::optional<FileId> file_id(const rtk::Path& path) {
  rtk::Result<rtk::fs::Metadata> meta = rtk::fs::metadata(path);
  if (meta.is_err()) return std::nullopt;
  return FileId{meta.value().dev, meta.value().ino};
}

// `type CachedConn`, `CONN_CACHE` and `HASH_HEX_LEN` are the header's.
// `fn query` and `fn with_cached`/`with_open`/`with_existing` are the header's
// templates.

void hint_missing_table(const RetrieverConfig& cfg, const rtk::Error& err);

}  // namespace detail

/// [`hint_missing_table`] for a report on the store that failed with `err`.
void report_missing_table(const rtk::Error& err) {
  rtk::Result<rtk::core::config::Config> loaded = rtk::core::config::Config::load();
  rtk::core::config::Config config = loaded.is_ok() ? std::move(loaded).value()
                                                    : rtk::core::config::Config{};
  detail::hint_missing_table(config.retriever, err);
}

namespace detail {

rtk::Result<rtk::Unit> ensure_schema_fresh_with(const RetrieverConfig& cfg) {
  // `db_path` fails only for want of a data directory, so no store exists.
  rtk::Result<rtk::PathBuf> path = db_path(cfg);
  return replay_at(path.is_ok() ? std::optional<rtk::PathBuf>(std::move(path).value()) : std::nullopt,
                 cfg);
}

/// [`ensure_schema_fresh_with`] for the store's path, when there is one.
rtk::Result<rtk::Unit> replay_at(std::optional<rtk::PathBuf> path, const RetrieverConfig& cfg) {
  if (recovery_disabled_by_env() || cfg.mode == RecoveryMode::Disabled) {
    return rtk::Ok();
  }
  if (!path) {
    return rtk::Ok();
  }
  RTK_TRY_VOID(rtk::core::db::open_existing_and_migrate(*path, SCHEMA(),
                                                        rtk::core::db::MigrationMode::Always));
  return rtk::Ok();
}

// `enum class RecallSchema`, `SCHEMA_VERSION`, `fn number`, and the
// declarations of `migrate_initial` / `migrate_recalled` are the header's.

namespace {

/// The Rust file's `const _: () = { … }` block after `MIGRATIONS`: every variant
/// listed once, in order, and `DbKind::Next` still within a byte. A
/// `std::vector` has no constant form, so this runs before `main`.
const bool kMigrationsChecked = [] {
  for (size_t i = 0; i < MIGRATIONS.size(); ++i) {
    if (number(MIGRATIONS[i].first) != static_cast<int64_t>(i) + 1) {
      rtk::panic("MIGRATIONS must list every RecallSchema once, in order");
    }
  }
  if (static_cast<int64_t>(MIGRATIONS.size()) != SCHEMA_VERSION) {
    rtk::panic("MIGRATIONS must list every RecallSchema once, in order");
  }
  if (static_cast<size_t>(rtk::core::db::DbKind::Recall) >=
      static_cast<size_t>(rtk::core::db::DbKind::Next)) {
    rtk::panic("a kind is one byte");
  }
  return true;
}();

}  // namespace

rtk::Result<rtk::Unit> migrate_initial(const rtk::core::db::Connection& conn) {
  return conn
      .execute_batch(
          "CREATE TABLE IF NOT EXISTS recall (\n"
          "            hash        TEXT PRIMARY KEY,\n"
          "            command     TEXT NOT NULL,\n"
          "            cwd         TEXT,\n"
          "            exit_code   INTEGER,\n"
          "            created_at  INTEGER NOT NULL,\n"
          "            total_lines INTEGER NOT NULL,\n"
          "            shown_upto  INTEGER NOT NULL,\n"
          "            byte_size   INTEGER NOT NULL,\n"
          "            truncated   INTEGER NOT NULL,\n"
          "            codec       TEXT NOT NULL,\n"
          "            blob        BLOB NOT NULL,\n"
          "            recalled    INTEGER NOT NULL DEFAULT 0\n"
          "        );\n"
          "        CREATE TABLE IF NOT EXISTS tee_reads (\n"
          "            path TEXT PRIMARY KEY\n"
          "        );\n"
          "        CREATE INDEX IF NOT EXISTS idx_recall_command ON recall(command, created_at "
          "DESC);\n"
          "        CREATE INDEX IF NOT EXISTS idx_recall_created ON recall(created_at);\n"
          "        CREATE TABLE IF NOT EXISTS recall_stats (\n"
          "            slug     TEXT NOT NULL,\n"
          "            mode     TEXT NOT NULL,\n"
          "            elisions INTEGER NOT NULL DEFAULT 0,\n"
          "            recalls  INTEGER NOT NULL DEFAULT 0,\n"
          "            PRIMARY KEY (slug, mode)\n"
          "        );")
      .context("Failed to create the recall tables");
}

rtk::Result<rtk::Unit> migrate_recalled(const rtk::core::db::Connection& conn) {
  return rtk::core::db::add_column_if_missing(conn, "recall", "recalled", "INTEGER NOT NULL DEFAULT 0");
}

/// Tells the user when `err` is the store lacking a table its stamp covers, which only
/// a new store brings back, and only while recall is enabled.
void hint_missing_table(const RetrieverConfig& cfg, const rtk::Error& err) {
  if (recovery_disabled_by_env() || cfg.mode == RecoveryMode::Disabled) {
    return;
  }
  if (std::optional<std::string_view> msg = rtk::core::db::missing_table(err)) {
    rtk::io::eprintln("{}", SCHEMA().repair_hint(*msg));
  }
}

/// No recall stamp was ever released, so an untagged file with a stamp is a
/// tracking database.
const rtk::core::db::Schema<RecallSchema>& SCHEMA() {
  static const rtk::core::db::Schema<RecallSchema> schema{
      rtk::core::db::DbKind::Recall,
      false,
      &MIGRATIONS,
  };
  return schema;
}

std::string_view stat_family(std::string_view slug) {
  std::optional<size_t> found = rtk::str::find_if(slug, [](char32_t c) {
    return rtk::str::is_ascii_digit(c);
  });
  if (found && *found > 0 && slug[*found - 1] == '_') {
    return slug.substr(0, *found - 1);
  }
  return slug;
}

namespace {

/// `fn strip_shortened_hash(s: &str) -> &str` — reached only by `stat_key`.
std::string_view strip_shortened_hash(std::string_view s) {
  auto b = reinterpret_cast<const unsigned char*>(s.data());
  if (s.size() == 15 && b[8] == '_') {
    bool ok = true;
    for (const char32_t c : rtk::str::chars(s.substr(9))) {
      if (!(rtk::str::is_ascii_digit(c) || (c >= U'a' && c <= U'f'))) {
        ok = false;
        break;
      }
    }
    if (ok) return s.substr(0, 8);
  }
  return s;
}

}  // namespace

std::string stat_key(std::string_view slug) {
  const std::string sanitized = rtk::core::tee_file::sanitize_slug(slug);
  return std::string(stat_family(strip_shortened_hash(sanitized)));
}

void bump_stat(const rtk::core::db::Connection& conn, std::string_view slug, std::string_view mode,
               std::string_view column) {
  // `let slug = stat_key(slug); let slug = slug.as_str();` — the reshadowed
  // key, which C++ cannot redeclare, so it takes another name.
  const std::string key = stat_key(slug);
  const std::string_view key_view = key;
  std::string_view sql;
  if (column == "elisions") {
    sql =
        "INSERT INTO recall_stats (slug, mode, elisions, recalls) VALUES (?1, ?2, 1, 0)\n"
        "             ON CONFLICT(slug, mode) DO UPDATE SET elisions = elisions + 1";
  } else if (column == "recalls") {
    sql =
        "INSERT INTO recall_stats (slug, mode, elisions, recalls) VALUES (?1, ?2, 0, 1)\n"
        "             ON CONFLICT(slug, mode) DO UPDATE SET recalls = recalls + 1";
  } else {
    return;
  }
  (void)conn.execute(sql, rtk::core::db::params(key_view, mode));
}

// `pub struct RecallStat` is the header's.

rtk::Result<std::vector<RecallStat>> stats_snapshot_with(const RetrieverConfig& cfg) {
  rtk::Result<std::optional<std::vector<RecallStat>>> snapshot =
      with_existing(cfg, [](const rtk::core::db::Connection& conn) {
        return stats_snapshot_on(conn);
      });
  if (snapshot.is_err()) return rtk::Err(std::move(snapshot).error());
  std::optional<std::vector<RecallStat>> value = std::move(snapshot).value();
  return value ? std::move(*value) : std::vector<RecallStat>{};
}

rtk::Result<std::vector<RecallStat>> stats_snapshot_on(const rtk::core::db::Connection& conn) {
  rtk::Result<rtk::core::db::Statement> stmt_r =
      conn.prepare("SELECT slug, mode, elisions, recalls FROM recall_stats");
  if (stmt_r.is_err()) return rtk::Err(std::move(stmt_r).error());
  rtk::core::db::Statement stmt = std::move(stmt_r).value();
  // `rows.filter_map(|r| r.ok())`: a row that fails to read is dropped, not
  // fatal, so the walk is `query` and the failures are skipped here.
  rtk::Result<rtk::core::db::Rows> rows = stmt.query(rtk::core::db::Params{});
  if (rows.is_err()) return rtk::Err(std::move(rows).error());
  rtk::core::db::Rows& cursor = rows.value();
  std::map<std::pair<std::string, std::string>, std::pair<int64_t, int64_t>> agg;
  while (true) {
    rtk::Result<std::optional<rtk::core::db::Row>> next = cursor.next();
    if (next.is_err() || !next.value()) break;
    const rtk::core::db::Row& r = *next.value();
    rtk::Result<std::string> slug_r = r.get<std::string>(0);
    rtk::Result<std::string> mode_r = r.get<std::string>(1);
    rtk::Result<int64_t> elisions_r = r.get<int64_t>(2);
    rtk::Result<int64_t> recalls_r = r.get<int64_t>(3);
    if (slug_r.is_err() || mode_r.is_err() || elisions_r.is_err() || recalls_r.is_err()) continue;
    const std::string& slug = slug_r.value();
    const std::string& mode = mode_r.value();
    const int64_t elisions = elisions_r.value();
    const int64_t recalls = recalls_r.value();
    auto& entry = agg[{mode, stat_key(slug)}];
    entry.first += elisions;
    entry.second += recalls;
  }
  std::vector<RecallStat> stats;
  stats.reserve(agg.size());
  for (const auto& [key, counts] : agg) {
    stats.push_back(RecallStat{key.second, key.first, counts.first, counts.second});
  }
  std::sort(stats.begin(), stats.end(), [](const RecallStat& a, const RecallStat& b) {
    if (a.mode != b.mode) return a.mode < b.mode;
    if (b.elisions != a.elisions) return b.elisions < a.elisions;
    return a.slug < b.slug;
  });
  return stats;
}

}  // namespace detail

rtk::Result<std::vector<RecallStat>> stats_snapshot() {
  rtk::Result<rtk::core::config::Config> loaded = rtk::core::config::Config::load();
  rtk::core::config::Config config = loaded.is_ok() ? std::move(loaded).value()
                                                    : rtk::core::config::Config{};
  const RetrieverConfig& cfg = config.retriever;
  return detail::stats_snapshot_with(cfg);
}

/// What to tell the user when a migration of the store failed on open.
std::optional<std::string> not_upgraded() {
  rtk::Result<rtk::core::config::Config> loaded = rtk::core::config::Config::load();
  rtk::core::config::Config config = loaded.is_ok() ? std::move(loaded).value()
                                                    : rtk::core::config::Config{};
  return detail::not_upgraded_with(config.retriever);
}

namespace detail {

std::optional<std::string> not_upgraded_with(const RetrieverConfig& cfg) {
  rtk::Result<std::optional<rtk::Unit>> probe =
      with_existing(cfg, [](const rtk::core::db::Connection&) -> rtk::Result<rtk::Unit> {
        return rtk::Ok();
      });
  if (probe.is_err()) return std::nullopt;
  if (!probe.value()) return std::nullopt;
  const CachedConn& cache = CONN_CACHE;
  if (!cache) return std::nullopt;
  const rtk::core::db::Opened& opened = std::get<2>(*cache);
  if (!opened.behind) return std::nullopt;
  return SCHEMA().not_upgraded(*opened.behind);
}

}  // namespace detail

rtk::Result<rtk::Unit> reset_stats() {
  rtk::Result<rtk::core::config::Config> loaded = rtk::core::config::Config::load();
  rtk::core::config::Config config = loaded.is_ok() ? std::move(loaded).value()
                                                    : rtk::core::config::Config{};
  return detail::reset_stats_with(config.retriever);
}

namespace detail {

rtk::Result<rtk::Unit> reset_stats_with(const RetrieverConfig& cfg) {
  // A reset needs every column, so the migration gets another chance. A step that
  // still fails stops the reset only if it left one out, and that error says why.
  if (not_upgraded_with(cfg)) {
    (void)ensure_schema_fresh_with(cfg);
    // The cached connection still says it is behind: the next one will know.
    CONN_CACHE.reset();
  }
  // A transaction that rolls back on drop: the connection outlives this call.
  rtk::Result<std::optional<rtk::Unit>> cleared = with_existing(
      cfg, [](const rtk::core::db::Connection& conn) -> rtk::Result<rtk::Unit> {
        rtk::Result<rtk::core::db::Transaction> tx_r =
            conn.unchecked_transaction().context("Failed to start the recall stats reset");
        if (tx_r.is_err()) return rtk::Err(std::move(tx_r).error());
        rtk::core::db::Transaction tx = std::move(tx_r).value();
        RTK_TRY_VOID(tx.execute_batch("DELETE FROM recall_stats;\n"
                                      "             DELETE FROM tee_reads;\n"
                                      "             UPDATE recall SET recalled = 0;")
                         .context("Failed to clear recall stats"));
        RTK_TRY_VOID(tx.commit().context("Failed to commit the recall stats reset"));
        return rtk::Ok();
      });
  if (cleared.is_err()) return rtk::Err(std::move(cleared).error());
  return rtk::Ok();
}

}  // namespace detail

void record_tee_elision(const RetrieverConfig& cfg, std::string_view slug) {
  if (cfg.mode == RecoveryMode::Disabled) {
    return;
  }
  // Never create the store from the tee path: choosing tee must leave no
  // sqlite artifact behind. Stats are recorded only into an existing store.
  (void)detail::with_existing(cfg, [&](const rtk::core::db::Connection& conn) -> rtk::Result<rtk::Unit> {
    detail::bump_stat(conn, slug, "tee", "elisions");
    return rtk::Ok();
  });
}

namespace detail {

void mark_recalled(const rtk::core::db::Connection& conn, std::string_view hash,
                   std::string_view command) {
  rtk::Result<size_t> changed_r = conn.execute(
      "UPDATE recall SET recalled = 1 WHERE hash = ?1 AND recalled = 0", rtk::core::db::params(hash));
  const size_t changed = changed_r.is_ok() ? changed_r.value() : 0;
  if (changed > 0) {
    bump_stat(conn, command, "sqlite", "recalls");
  }
}

void record_tee_recall_on(const rtk::core::db::Connection& conn, std::string_view slug,
                          std::string_view path) {
  rtk::Result<size_t> inserted_r = conn.execute(
      "INSERT OR IGNORE INTO tee_reads (path) VALUES (?1)", rtk::core::db::params(path));
  const size_t inserted = inserted_r.is_ok() ? inserted_r.value() : 0;
  if (inserted > 0) {
    bump_stat(conn, slug, "tee", "recalls");
    (void)conn.execute(
        "DELETE FROM tee_reads WHERE rowid NOT IN (\n"
        "                SELECT rowid FROM tee_reads ORDER BY rowid DESC LIMIT 500\n"
        "            )",
        rtk::core::db::Params{});
  }
}

}  // namespace detail

bool recovery_disabled_by_env() {
  auto is_zero = [](const std::optional<std::string>& value) {
    return value.has_value() && *value == "0";
  };
  return is_zero(rtk::core::user_env::var("RTK_RECALL")) ||
         is_zero(rtk::core::user_env::var("RTK_TEE"));
}

namespace detail {

void record_tee_recall_with(const RetrieverConfig& cfg, std::string_view slug,
                            std::string_view path) {
  if (recovery_disabled_by_env() || cfg.mode == RecoveryMode::Disabled) {
    return;
  }
  (void)with_existing(cfg, [&](const rtk::core::db::Connection& conn) -> rtk::Result<rtk::Unit> {
    record_tee_recall_on(conn, slug, path);
    return rtk::Ok();
  });
}

}  // namespace detail

void record_tee_recall(std::string_view slug, std::string_view path) {
  rtk::Result<rtk::core::config::Config> loaded = rtk::core::config::Config::load();
  rtk::core::config::Config config = loaded.is_ok() ? std::move(loaded).value()
                                                    : rtk::core::config::Config{};
  detail::record_tee_recall_with(config.retriever, slug, path);
}

namespace detail {

void evict(const rtk::core::db::Connection& conn, const RetrieverConfig& cfg,
           std::string_view keep_hash) {
  if (cfg.retention_days > 0) {
    const int64_t cutoff = now_secs() - static_cast<int64_t>(cfg.retention_days) * 86'400;
    (void)conn.execute("DELETE FROM recall WHERE created_at < ?1 AND hash != ?2",
                       rtk::core::db::params(cutoff, keep_hash));
  }
  if (cfg.max_entries > 0) {
    rtk::Result<int64_t> count_r = conn.query_row(
        "SELECT COUNT(*) FROM recall", rtk::core::db::Params{},
        [](const rtk::core::db::Row& r) { return r.get<int64_t>(0); });
    const int64_t count = count_r.is_ok() ? count_r.value() : 0;
    const int64_t excess = count - static_cast<int64_t>(cfg.max_entries);
    if (excess > 0) {
      (void)conn.execute(
          "DELETE FROM recall WHERE rowid IN (\n"
          "                    SELECT rowid FROM recall WHERE hash != ?2\n"
          "                    ORDER BY created_at ASC, rowid ASC LIMIT ?1\n"
          "                )",
          rtk::core::db::params(excess, keep_hash));
    }
  }
}

}  // namespace detail

Stored store(const RetrieverConfig& cfg, std::string_view content, std::string_view command,
             std::optional<int32_t> exit_code, size_t shown_upto) {
  if (content.empty()) {
    return Empty{};
  }
  rtk::Result<StoredRef> result =
      detail::store_inner(cfg, content, command, exit_code, std::max<size_t>(shown_upto, 1));
  if (result.is_err()) {
    detail::hint_missing_table(cfg, result.error());
    return Unavailable{};
  }
  return Saved{std::move(result).value()};
}

namespace detail {

rtk::Result<StoredRef> store_inner(const RetrieverConfig& cfg, std::string_view content,
                                   std::string_view command, std::optional<int32_t> exit_code,
                                   size_t shown_upto) {
  const size_t cap = cfg.max_entry_bytes;
  const auto cut_at_line = [cap](std::string_view slice) -> size_t {
    const std::string_view head = slice.substr(0, cap);
    const std::optional<size_t> found = rtk::str::rfind(head, static_cast<char32_t>('\n'));
    return found ? *found + 1 : cap;
  };
  // Over the cap the store keeps the hidden tail rather than the prefix the
  // agent already saw, so the hint can never promise more than recall returns.
  std::string_view payload;
  size_t stored_shown_upto = 0;
  bool truncated = false;
  if (content.size() <= cap) {
    payload = content;
    stored_shown_upto = shown_upto;
    truncated = false;
  } else if (shown_upto > 1) {
    const std::string_view hidden = slice_from_line(content, shown_upto);
    if (hidden.size() > cap) {
      payload = hidden.substr(0, cut_at_line(hidden));
      stored_shown_upto = 1;
      truncated = true;
    } else {
      payload = hidden;
      stored_shown_upto = 1;
      truncated = true;
    }
  } else {
    payload = content.substr(0, cut_at_line(content));
    stored_shown_upto = 1;
    truncated = true;
  }
  const size_t total_lines = count_lines(payload);
  const size_t shown = stored_shown_upto;
  const std::string hash = content_hash(command, content);
  std::string blob;
  std::string_view codec;
  if (cfg.compression) {
    rtk::Result<std::string> z = gzip(payload);
    if (z.is_ok()) {
      blob = std::move(z).value();
      codec = "gzip";
    } else {
      blob = std::string(payload);
      codec = "raw";
    }
  } else {
    blob = std::string(payload);
    codec = "raw";
  }
  rtk::Result<rtk::PathBuf> cwd_r = rtk::core::user_dirs::current_dir();
  std::optional<std::string> cwd;
  if (cwd_r.is_ok()) cwd = cwd_r.value().to_string_lossy();

  return with_open(cfg, [&](const rtk::core::db::Connection& conn) -> rtk::Result<StoredRef> {
    RTK_TRY_VOID(conn.execute(
                     "INSERT INTO recall\n"
                     "         (hash, command, cwd, exit_code, created_at, total_lines, "
                     "shown_upto, byte_size, truncated, codec, blob)\n"
                     "         VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)\n"
                     "         ON CONFLICT(hash) DO UPDATE SET\n"
                     "             command = excluded.command,\n"
                     "             cwd = excluded.cwd,\n"
                     "             exit_code = excluded.exit_code,\n"
                     "             created_at = excluded.created_at,\n"
                     "             total_lines = excluded.total_lines,\n"
                     "             shown_upto = excluded.shown_upto,\n"
                     "             byte_size = excluded.byte_size,\n"
                     "             truncated = excluded.truncated,\n"
                     "             codec = excluded.codec,\n"
                     "             blob = excluded.blob",
                     rtk::core::db::params(
                         hash, command, cwd, exit_code, now_secs(),
                         static_cast<int64_t>(total_lines), static_cast<int64_t>(shown),
                         static_cast<int64_t>(content.size()),
                         static_cast<int64_t>(truncated ? 1 : 0), codec,
                         std::vector<uint8_t>(blob.begin(), blob.end())))
                 .context("insert recall row"));
    bump_stat(conn, command, "sqlite", "elisions");
    evict(conn, cfg, hash);

    // `total_lines.saturating_sub(shown_upto.saturating_sub(1))`
    const size_t shown_minus_one = shown > 0 ? shown - 1 : 0;
    return StoredRef{
        hash,
        total_lines > shown_minus_one ? total_lines - shown_minus_one : 0,
    };
  });
}

std::pair<size_t, rtk::Result<rtk::Unit>> emit_recall(Writer& writer, std::string_view output) {
  size_t written = 0;
  while (written < output.size()) {
    rtk::Result<size_t> result = writer.write(output.substr(written));
    if (result.is_err()) {
      // `Err(e) if e.kind() == io::ErrorKind::Interrupted => continue`
      const rtk::IoError* io = result.error().io();
      if (io != nullptr && io->kind == rtk::IoErrorKind::Interrupted) continue;
      return {written, rtk::Err(std::move(result).error())};
    }
    const size_t n = result.value();
    if (n == 0) {
      return {written, rtk::Err(rtk::Error::from_io(
                            rtk::IoError::new_(rtk::IoErrorKind::Other, "failed to write whole buffer")))};
    }
    written += n;
  }
  return {written, writer.flush()};
}

/// `fn map_row` and `const SELECT_COLS: &str` — private, reached only from
/// `load_by_hash`.
namespace {

constexpr std::string_view SELECT_COLS = "shown_upto, truncated, codec, blob, command, hash";

rtk::Result<Row> map_row(const rtk::core::db::Row& r) {
  Row row;
  row.shown_upto = static_cast<size_t>(RTK_TRY(r.get<int64_t>(0)));
  row.truncated = RTK_TRY(r.get<int64_t>(1)) != 0;
  row.codec = RTK_TRY(r.get<std::string>(2));
  const std::vector<uint8_t> blob = RTK_TRY(r.get<std::vector<uint8_t>>(3));
  row.blob.assign(blob.begin(), blob.end());
  row.command = RTK_TRY(r.get<std::string>(4));
  row.hash = RTK_TRY(r.get<std::string>(5));
  return row;
}

}  // namespace

rtk::Result<std::optional<Row>> load_by_hash(const rtk::core::db::Connection& conn,
                                             std::string_view hash) {
  const std::string exact = fmt::format("SELECT {} FROM recall WHERE hash = ?1", SELECT_COLS);
  rtk::Result<std::optional<Row>> found =
      conn.query_row_optional(exact, rtk::core::db::params(hash), map_row);
  if (found.is_err()) return rtk::Err(std::move(found).error());
  if (found.value()) {
    return found;
  }
  rtk::Result<rtk::core::db::Statement> stmt_r = conn.prepare(
      "SELECT hash FROM recall WHERE substr(hash, 1, length(?1)) = ?1 ORDER BY hash ASC");
  if (stmt_r.is_err()) return rtk::Err(std::move(stmt_r).error());
  rtk::core::db::Statement stmt = std::move(stmt_r).value();
  // `query_map(params![hash], |r| r.get(0))? .filter_map(|r| r.ok())`: binding
  // is fatal, a row that fails to read is dropped.
  rtk::Result<rtk::core::db::Rows> candidates_rows = stmt.query(rtk::core::db::params(hash));
  if (candidates_rows.is_err()) return rtk::Err(std::move(candidates_rows).error());
  std::vector<std::string> candidates;
  while (true) {
    rtk::Result<std::optional<rtk::core::db::Row>> next = candidates_rows.value().next();
    if (next.is_err() || !next.value()) break;
    rtk::Result<std::string> value = next.value()->get<std::string>(0);
    if (value.is_ok()) candidates.push_back(std::move(value).value());
  }
  if (candidates.empty()) return std::optional<Row>{};
  if (candidates.size() == 1) {
    const std::string sql = fmt::format("SELECT {} FROM recall WHERE hash = ?1", SELECT_COLS);
    return conn.query_row_optional(sql, rtk::core::db::params(candidates[0]), map_row);
  }
  RTK_BAIL("ambiguous hash prefix '{}': matches {}", hash, rtk::str::join(candidates, ", "));
}

rtk::Result<std::string> decode(const Row& row) {
  if (row.codec == "gzip") {
    return gunzip(row.blob);
  }
  return row.blob;
}

#ifdef RTK_TEST
/// What `rtk recall <hash>` would print, without the printing: a test that
/// follows a recovery hint sees what a caller following it sees, down to the
/// entry's own `shown_upto`, which is where the command starts reading.
std::optional<std::string> recalled_content(std::string_view hash) {
  rtk::Result<rtk::core::config::Config> loaded = rtk::core::config::Config::load();
  rtk::core::config::Config config = loaded.is_ok() ? std::move(loaded).value()
                                                    : rtk::core::config::Config{};
  const RetrieverConfig& cfg = config.retriever;
  rtk::Result<std::optional<std::string>> content =
      with_existing(cfg, [&](const rtk::core::db::Connection& conn) -> rtk::Result<std::string> {
        rtk::Result<std::optional<Row>> row = load_by_hash(conn, hash);
        if (row.is_err()) return rtk::Err(std::move(row).error());
        if (!row.value()) return rtk::Err(rtk::Error::msg("no matching entry"));
        const std::string full = RTK_TRY(decode(*row.value()));
        if (!rtk::str::is_valid_utf8(full)) {
          return rtk::Err(rtk::Error::from_io(rtk::IoError::new_(
              rtk::IoErrorKind::InvalidData, "invalid utf-8 sequence of 1 bytes from index 0")));
        }
        return std::string(slice_from_line(full, row.value()->shown_upto));
      });
  if (content.is_err()) return std::nullopt;
  return std::move(content).value();
}
#endif

}  // namespace detail

// `pub struct RecallArgs` is the header's.

namespace {

/// What a failure to reach the store is reported as, unlike a failure on an entry
/// in a store that is there.
constexpr std::string_view UNAVAILABLE = "store unavailable";

}  // namespace

rtk::Result<int32_t> run_recall(RecallArgs args) {
  if (!args.hash && !args.list) {
    rtk::io::eprintln("rtk recall: provide a <hash> (from a recovery hint) or --list");
    return 2;
  }
  rtk::Result<rtk::core::config::Config> loaded = rtk::core::config::Config::load();
  rtk::core::config::Config config = loaded.is_ok() ? std::move(loaded).value()
                                                    : rtk::core::config::Config{};
  const RetrieverConfig& cfg = config.retriever;
  rtk::Result<std::optional<int32_t>> recalled = [&]() -> rtk::Result<std::optional<int32_t>> {
    rtk::Result<rtk::PathBuf> path = detail::db_path(cfg).context(std::string(UNAVAILABLE));
    if (path.is_err()) return rtk::Err(std::move(path).error());
    StdoutWriter writer;
    return detail::with_cached(
        std::move(path).value(),
        [](const rtk::Path& p) -> rtk::Result<std::optional<rtk::core::db::Opened>> {
          return detail::open_existing_path(p).context(std::string(UNAVAILABLE));
        },
        [&](const rtk::core::db::Connection& conn) {
          return detail::recall_from(conn, args, writer);
        });
  }();
  if (recalled.is_err()) {
    rtk::Error err = std::move(recalled).error();
    detail::hint_missing_table(cfg, err);
    rtk::io::eprintln("rtk recall: {}", err.to_string_alternate());
    return 1;
  }
  std::optional<int32_t> code = std::move(recalled).value();
  if (code) {
    return *code;
  }
  if (args.list) {
    rtk::io::println("(no recall entries)");
    return 0;
  }
  rtk::io::eprintln("rtk recall: no matching entry (try `rtk recall --list`)");
  return 1;
}

namespace detail {

// `fn list_entries(conn: &Connection) -> Result<i32>` — private, reached only by
// `recall_from`. Rust declares it after it, which C++ cannot.
rtk::Result<int32_t> list_entries(const rtk::core::db::Connection& conn);

rtk::Result<int32_t> recall_from(const rtk::core::db::Connection& conn, const RecallArgs& args,
                                 Writer& writer) {
  if (args.list) {
    return list_entries(conn);
  }

  // `args.list` returned above and the usage guard rejected a missing hash,
  // so a hash is present here.
  if (!args.hash) {
    return 2;
  }
  const std::string_view hash = *args.hash;
  rtk::Result<std::optional<Row>> row_r = load_by_hash(conn, hash);
  if (row_r.is_err()) return rtk::Err(std::move(row_r).error());
  std::optional<Row> row_slot = std::move(row_r).value();
  if (!row_slot) {
    rtk::io::eprintln("rtk recall: no matching entry (try `rtk recall --list`)");
    return 1;
  }
  const Row& row = *row_slot;

  const std::string full = RTK_TRY(decode(row));
  std::string sliced;
  if (args.full) {
    sliced = full;
  } else if (args.from) {
    sliced = std::string(slice_from_line(full, *args.from));
  } else if (args.lines) {
    sliced = std::string(slice_first_lines(full, *args.lines));
  } else {
    sliced = std::string(slice_from_line(full, row.shown_upto));
  }
  std::string out;
  if (args.grep) {
    const std::string_view pat = *args.grep;
    if (rtk::Regex::new_bytes(pat).is_err()) {
      rtk::io::eprintln(
          "rtk recall: note: --grep pattern is not a valid regex, matching it literally");
    }
    out = grep_bytes(sliced, pat);
  } else {
    out = std::move(sliced);
  }

  if (out.empty() && row.truncated && !args.grep) {
    rtk::io::eprintln(
        "rtk recall: the requested lines were lost — this entry was stored truncated at the cap "
        "in force at the time");
    return 1;
  }
  auto [emitted, result] = emit_recall(writer, out);
  if ((result.is_ok() || emitted > 0)) {
    rtk::Result<rtk::core::tracking::Tracker> tracker = rtk::core::tracking::Tracker::new_();
    if (tracker.is_ok()) {
      (void)tracker.value().record_recall_event(emitted, std::nullopt, std::nullopt);
    }
  }
  RTK_TRY_VOID(std::move(result).context("write recalled output"));
  mark_recalled(conn, row.hash, row.command);

  if (row.truncated) {
    rtk::io::eprintln(
        "rtk recall: note: this entry was stored truncated (output exceeded the cap in force at "
        "the time)");
  }
  return 0;
}

/// `fn list_entries(conn: &Connection) -> Result<i32>` — private, reached only by
/// `recall_from`.
rtk::Result<int32_t> list_entries(const rtk::core::db::Connection& conn) {
  rtk::Result<rtk::core::db::Statement> stmt_r = conn.prepare(
      "SELECT hash, command, total_lines, shown_upto, exit_code, truncated, byte_size "
      "FROM recall ORDER BY created_at DESC LIMIT 50");
  if (stmt_r.is_err()) return rtk::Err(std::move(stmt_r).error());
  rtk::core::db::Statement stmt = std::move(stmt_r).value();
  using ListRow = std::tuple<std::string, std::string, int64_t, int64_t, std::optional<int64_t>,
                             int64_t, int64_t>;
  rtk::Result<std::vector<ListRow>> rows = stmt.query_map(
      rtk::core::db::Params{}, [](const rtk::core::db::Row& r) -> rtk::Result<ListRow> {
        const std::string hash = RTK_TRY(r.get<std::string>(0));
        const std::string command = RTK_TRY(r.get<std::string>(1));
        const int64_t total = RTK_TRY(r.get<int64_t>(2));
        const int64_t shown = RTK_TRY(r.get<int64_t>(3));
        const std::optional<int64_t> exit = RTK_TRY(r.get<std::optional<int64_t>>(4));
        const int64_t truncated = RTK_TRY(r.get<int64_t>(5));
        const int64_t byte_size = RTK_TRY(r.get<int64_t>(6));
        return ListRow(hash, command, total, shown, exit, truncated, byte_size);
      });
  if (rows.is_err()) return rtk::Err(std::move(rows).error());

  // `{:<18}`/`{:<26}` pad by char count in Rust, by display width in {fmt}; the
  // text columns go through `pad_left_align` so a non-ASCII command pads alike.
  rtk::io::println("{} {} {:>7} {:>7} {:>9} {:>5} TRUNC",
                   rtk::str::pad_left_align("HASH", 18), rtk::str::pad_left_align("COMMAND", 26),
                   "LINES", "HIDDEN", "ORIG", "EXIT");
  size_t n = 0;
  for (const auto& row : rows.value()) {
    const auto& [hash, command, total, shown, exit, truncated, byte_size] = row;
    // `total.saturating_sub(shown.saturating_sub(1)).max(0)`
    const int64_t shown_minus_one = shown > 0 ? shown - 1 : 0;
    const int64_t hidden = total > shown_minus_one ? total - shown_minus_one : 0;
    std::string cmd;
    if (rtk::str::char_count(command) > 26) {
      const std::string head = rtk::str::take_chars(command, 25);
      cmd = fmt::format("{}…", head);
    } else {
      cmd = command;
    }
    rtk::io::println("{} {} {:>7} {:>7} {:>9} {:>5} {}", rtk::str::pad_left_align(hash, 18),
                     rtk::str::pad_left_align(cmd, 26), total, hidden,
                     rtk::core::utils::format_tokens(static_cast<size_t>(std::max<int64_t>(byte_size, 0))),
                     exit ? std::to_string(*exit) : std::string("-"),
                     truncated != 0 ? "yes" : "");
    n += 1;
  }
  if (n == 0) {
    rtk::io::println("(no recall entries)");
  }
  return 0;
}

}  // namespace detail

}  // namespace rtk::core::retriever
