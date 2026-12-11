//! Content-addressed recall store backing `rtk recall`.
//
// Mapping notes:
//  * Byte slices follow `compat/process.hpp`, which maps `Output::stdout`
//    (`Vec<u8>`) to a `std::string` of bytes: `&[u8]` is `std::string_view`,
//    `Vec<u8>` is `std::string`. Gzip (flate2) and SHA-256 (sha2) are an
//    implementation detail of the .cpp — zlib there — and appear in no
//    signature here.
//  * `regex::bytes::Regex` is `rtk::Regex`, compiled through `new_bytes`.
//  * `impl Write` (`std::io::Write`, no compat header) is the abstract class
//    `detail::Writer`, a trait becoming an abstract class; the Rust tests' own
//    `impl Write` structs derive from it.
//  * `Stored` is an enum with data: a `std::variant` of the structs named after
//    its variants, as `parser/mod.hpp` maps `ParseResult`.
//  * Declared in the Rust file's order with three deviations C++ forces: the
//    C++-only scaffolding (`detail::Writer`, `FileId`, `CachedConn`,
//    `CONN_CACHE`, the helpers the header's templates call) comes first, since
//    a type must be declared before its users; `migrate_initial` and
//    `migrate_recalled` are declared before `MIGRATIONS` names them; and
//    `RecallStat` and `RecallArgs` keep the Rust file's own order, which
//    already places them before their users.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"
#include "core/db.hpp"

#include <toml++/toml.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::core::retriever {

// `const DEFAULT_MAX_ENTRY_BYTES: usize = 10 * 1024 * 1024;`
// `const DEFAULT_MAX_ENTRIES: usize = 200;`
// `const DEFAULT_RETENTION_DAYS: u32 = 30;`
// `const HASH_HEX_LEN: usize = 16;`                     — `detail` below
// `const DEFAULT_TEE_MAX_FILES: usize = 20;`
// `const DEFAULT_TEE_MAX_FILE_SIZE: usize = 1_048_576;`
// The five that only `RetrieverConfig`'s `Default` reads are its default member
// initialisers, with the Rust constant's name beside each.

inline constexpr size_t MIN_FAILURE_BYTES = 500;

// #[derive(Debug, Clone, Copy, PartialEq, Default, Serialize, Deserialize)]
// #[serde(rename_all = "lowercase")]
enum class RecoveryMode {
  /// `#[default]`
  Sqlite,
  Tee,
  Disabled,
};

// #[derive(Debug, Clone, Serialize, Deserialize)]
// #[serde(default)]
struct RetrieverConfig {
  RecoveryMode mode = RecoveryMode::Sqlite;
  size_t max_entry_bytes = 10 * 1024 * 1024;  // DEFAULT_MAX_ENTRY_BYTES
  size_t max_entries = 200;                   // DEFAULT_MAX_ENTRIES
  uint32_t retention_days = 30;               // DEFAULT_RETENTION_DAYS
  bool compression = true;
  // #[serde(skip_serializing_if = "Option::is_none")]
  std::optional<rtk::PathBuf> database_path;
  size_t tee_max_files = 20;             // DEFAULT_TEE_MAX_FILES
  size_t tee_max_file_size = 1'048'576;  // DEFAULT_TEE_MAX_FILE_SIZE
  // #[serde(skip_serializing_if = "Option::is_none")]
  std::optional<rtk::PathBuf> tee_directory;
  /// Legacy `[tee] mode = "always"`: archive successful runs too. Tee mode only.
  bool tee_on_success = false;

  /// serde's `Deserialize` impl. `#[serde(default)]` on the struct: a key that
  /// is absent takes the default initialiser above.
  static rtk::Result<RetrieverConfig> from_toml(const toml::table& value);
  /// serde's `Serialize` impl: field declaration order, `database_path` and
  /// `tee_directory` omitted when `None`.
  toml::table to_toml() const;
};

/// serde's derive for the unit-only `RecoveryMode` with
/// `#[serde(rename_all = "lowercase")]`: the variant's lowercase name is the
/// TOML value, and the only spellings accepted. C++-only scaffolding — Rust's
/// spelling of it is the derive, which the `toml` crate reaches through
/// `Deserialize` — but `RetrieverConfig::from_toml` and `set_recall_mode` both
/// need it by name.
std::optional<RecoveryMode> from_name(std::string_view name);
std::string_view name(RecoveryMode mode);

struct StoredRef {
  std::string hash;
  size_t hidden_lines = 0;
};

/// `Stored::Saved(StoredRef)`
struct Saved {
  StoredRef value;
};
/// `Stored::Unavailable`
struct Unavailable {};
/// `Stored::Empty`
struct Empty {};

/// An enum with data: `std::get_if<Saved>(&stored)` is `if let
/// Stored::Saved(s) = stored`, and the variant names stay usable unqualified
/// (`return Saved{ref};`).
class Stored : public std::variant<Saved, Unavailable, Empty> {
 public:
  using Base = std::variant<Saved, Unavailable, Empty>;

  Stored(Saved s) : Base(std::move(s)) {}        // NOLINT: Stored::Saved
  Stored(Unavailable u) : Base(std::move(u)) {}  // NOLINT: Stored::Unavailable
  Stored(Empty e) : Base(std::move(e)) {}        // NOLINT: Stored::Empty
};

namespace detail {

// ── C++ scaffolding the Rust file takes from `std` ───────────────────────────

/// `std::io::Write`, which has no compat header. `emit_recall` and
/// `recall_from` write through it, and the Rust tests implement it for their own
/// structs; a trait is an abstract class. `std::io::stdout().lock()` is the
/// .cpp's concrete Stdout writer.
class Writer {
 public:
  virtual ~Writer() = default;
  /// `write(&[u8]) -> io::Result<usize>`: the bytes accepted, or the error.
  virtual rtk::Result<size_t> write(std::string_view data) = 0;
  /// `flush() -> io::Result<()>`
  virtual rtk::Result<rtk::Unit> flush() = 0;
};

/// Which file a path named when its connection was opened, so a store deleted
/// and recreated at the same path is not served through the old, unlinked file.
///
/// `#[cfg(unix)] type FileId = (u64, u64);` — kept unconditionally, as the
/// platform section says; the `#[cfg(not(unix))] type FileId = ();` arm is
/// dropped.
using FileId = std::pair<uint64_t, uint64_t>;

/// The `FileId` of the file `path` names now, `None` when it is not there.
std::optional<FileId> file_id(const rtk::Path& path);

using CachedConn = std::optional<std::tuple<rtk::PathBuf, FileId, rtk::core::db::Opened>>;

/// `thread_local! { static CONN_CACHE: RefCell<CachedConn> = const { .. } }`:
/// the per-thread connection to the store. `CONN_CACHE.with(..)` in the Rust
/// tests is `CONN_CACHE` itself; `BorrowMut` has no C++ counterpart.
/// test-visible: private in Rust
inline thread_local CachedConn CONN_CACHE;

/// `const HASH_HEX_LEN: usize = 16;` — how many hex digits of the digest name a
/// stored entry.
/// test-visible: private in Rust
inline constexpr size_t HASH_HEX_LEN = 16;

/// The `Result<T>` a closure returns: `impl FnOnce(&Connection) -> Result<T>`.
template <typename F>
using QueryResult = std::invoke_result_t<F&, const rtk::core::db::Connection&>;

/// The `T` of that `Result<T>`: the value the closure-taking helpers below pass
/// through, whose Rust return types the compiler infers.
template <typename F>
using QueryValue = typename QueryResult<F>::value_type;

/// `.map(Some)`: an `Ok(v)` becomes `Ok(Some(v))`, an `Err` passes through.
template <typename T>
rtk::Result<std::optional<T>> some_of(rtk::Result<T> r) {
  if (r.is_err()) return rtk::Err(std::move(r).error());
  return std::optional<T>(std::move(r).value());
}

}  // namespace detail

namespace detail {

/// `fn now_secs() -> i64` is private and reaches nothing the tests call: .cpp.

/// test-visible: private in Rust
std::string content_hash(std::string_view command, std::string_view content);

// test-visible: private in Rust
size_t count_lines(std::string_view bytes);

// test-visible: private in Rust
std::string_view slice_from_line(std::string_view bytes, size_t from);

// test-visible: private in Rust
std::string_view slice_first_lines(std::string_view bytes, size_t n);

// test-visible: private in Rust
std::string grep_bytes(std::string_view input, std::string_view pattern);

// test-visible: private in Rust
rtk::Result<std::string> gzip(std::string_view data);

// test-visible: private in Rust
rtk::Result<std::string> gunzip(std::string_view data);

// test-visible: private in Rust
rtk::Result<rtk::PathBuf> db_path(const RetrieverConfig& cfg);

// test-visible: private in Rust
rtk::Result<rtk::core::db::Opened> open_path(const rtk::Path& path);

/// The store at `path`, or `None` when there is none: nothing is created.
// test-visible: private in Rust
rtk::Result<std::optional<rtk::core::db::Opened>> open_existing_path(const rtk::Path& path);

/// A fresh connection to the store, creating it if needed.
#ifdef RTK_TEST
rtk::Result<rtk::core::db::Connection> open(const RetrieverConfig& cfg);
#endif

// `fn hint_missing_table(cfg: &RetrieverConfig, err: &anyhow::Error)` — private,
// reached only by `store`, `report_missing_table` and `run_recall`: .cpp.

// test-visible: private in Rust
rtk::Result<rtk::Unit> ensure_schema_fresh_with(const RetrieverConfig& cfg);

/// [`ensure_schema_fresh_with`] for the store's path, when there is one.
// test-visible: private in Rust
rtk::Result<rtk::Unit> replay_at(std::optional<rtk::PathBuf> path, const RetrieverConfig& cfg);

// ── RecallSchema: declared before `MIGRATIONS` names it ─────────────────────

/// Recall-DB schema versions, stored in the SQLite `user_version` pragma. Each
/// variant names the schema change it introduced.
///
/// A new schema change is a new variant directly above `Next` with the next
/// value, its step appended to `MIGRATIONS`, and a test upgrading a database
/// stamped at the previous variant. Released values never change. The rules
/// every step follows are on `db::Schema::steps`.
// test-visible: private in Rust
enum class RecallSchema : int32_t {
  /// `recall`, `tee_reads` and `recall_stats`, with their indexes. A new
  /// database gets `recall.recalled` here.
  Initial = 1,
  /// `recall.recalled`, for databases created before the column existed.
  Recalled = 2,
  // New schema changes go directly above this line.
  Next,
};

/// Current recall-DB schema version: the newest `RecallSchema` variant, the
/// stamp of a fully migrated database.
// test-visible: private in Rust
inline constexpr int64_t SCHEMA_VERSION = static_cast<int64_t>(RecallSchema::Next) - 1;

/// `impl Version for RecallSchema { fn number(self) -> i64 { self as i64 } }`.
/// An enum has no members to add, so the trait becomes this free function; its
/// spelling is db.hpp's `Version` requirement to make, if it asks for another.
// test-visible: private in Rust
inline constexpr int64_t number(RecallSchema self) { return static_cast<int64_t>(self); }

// Declared before `MIGRATIONS` names them; Rust declares them after it.
// test-visible: private in Rust
rtk::Result<rtk::Unit> migrate_initial(const rtk::core::db::Connection& conn);

// test-visible: private in Rust
rtk::Result<rtk::Unit> migrate_recalled(const rtk::core::db::Connection& conn);

/// One step per `RecallSchema`, in order: step `i` brings a database to
/// version `i + 1`.
// test-visible: private in Rust
inline const std::vector<std::pair<RecallSchema, rtk::core::db::Migration>> MIGRATIONS = {
    {RecallSchema::Initial, migrate_initial},
    {RecallSchema::Recalled, migrate_recalled},
};

// The Rust file's `const _: () = { … }` block after `MIGRATIONS` (every variant
// listed once, in order, and `DbKind::Next` still within a byte) has no constant
// form over a `std::vector`, and runs before `main` in the .cpp, as
// `tracking.hpp` records for its own.

/// No recall stamp was ever released, so an untagged file with a stamp is a
/// tracking database.
///
/// `const SCHEMA: Schema<RecallSchema> = Schema { kind: DbKind::Recall,
/// owns_untagged_stamps: false, steps: MIGRATIONS }`. It borrows `MIGRATIONS`,
/// so it is a reference to a function-local static, as a `LazyLock` is.
// test-visible: private in Rust
const rtk::core::db::Schema<RecallSchema>& SCHEMA();

/// `f` on the connection. On a store that is behind, the error of a statement
/// that needs what the store lacks says why.
// test-visible: private in Rust
template <typename F>
auto query(const rtk::core::db::Opened& opened, F&& f) -> QueryResult<F> {
  using R = QueryResult<F>;
  R outcome = std::forward<F>(f)(opened.conn);
  if (outcome.is_err()) {
    return R(rtk::Err(SCHEMA().explain_missing(std::move(outcome).error(), opened.behind)));
  }
  return outcome;
}

/// `f` on the per-thread connection to the store at `path`. The cached
/// connection is served only while the path still names the file it was opened
/// on (one `stat`); otherwise the cache is cleared and `open` runs. `None` when
/// `open` finds no store.
// test-visible: private in Rust
template <typename Open, typename F>
rtk::Result<std::optional<QueryValue<F>>> with_cached(rtk::PathBuf path, Open&& open, F&& f) {
  using T = QueryValue<F>;
  // `let mut cache = cache.borrow_mut();`
  std::optional<FileId> before = file_id(path);
  if (CONN_CACHE && std::get<0>(*CONN_CACHE) == path && before.has_value() &&
      before == std::get<1>(*CONN_CACHE)) {
    return some_of<T>(query(std::get<2>(*CONN_CACHE), f));
  }
  CONN_CACHE.reset();
  rtk::Result<std::optional<rtk::core::db::Opened>> opened = std::forward<Open>(open)(path);
  if (opened.is_err()) return rtk::Err(std::move(opened).error());
  std::optional<rtk::core::db::Opened> store = std::move(opened).value();
  if (!store) return std::optional<T>{};
  // The path must still name the file it did before the open: one deleted
  // and recreated in between leaves this connection on the old file, which
  // is then used once and never cached. A file this open created has no
  // earlier id.
  std::optional<FileId> after = file_id(path);
  bool swapped = before.has_value() && before != after;
  if (swapped || !after) return some_of<T>(query(*store, f));
  CONN_CACHE.emplace(std::move(path), *after, std::move(*store));
  return some_of<T>(query(std::get<2>(*CONN_CACHE), f));
}

// test-visible: private in Rust
template <typename F>
rtk::Result<QueryValue<F>> with_open(const RetrieverConfig& cfg, F&& f) {
  using T = QueryValue<F>;
  rtk::Result<std::optional<T>> cached = with_cached(
      RTK_TRY(db_path(cfg)), [](const rtk::Path& path) { return some_of(open_path(path)); },
      std::forward<F>(f));
  if (cached.is_err()) return rtk::Err(std::move(cached).error());
  std::optional<T> value = std::move(cached).value();
  if (!value) return rtk::Err(rtk::Error::msg("the recall store did not open"));
  return std::move(*value);
}

/// `f` on the per-thread connection to the store, or `None` when there is no
/// store: unlike `with_open`, it never creates one. Every reader and the tee
/// paths, which run once per command, go through it.
// test-visible: private in Rust
template <typename F>
rtk::Result<std::optional<QueryValue<F>>> with_existing(const RetrieverConfig& cfg, F&& f) {
  return with_cached(
      RTK_TRY(db_path(cfg)), [](const rtk::Path& path) { return open_existing_path(path); },
      std::forward<F>(f));
}

// test-visible: private in Rust
std::string_view stat_family(std::string_view slug);

// `fn strip_shortened_hash(s: &str) -> &str` — reached only by `stat_key`: .cpp.

// test-visible: private in Rust
std::string stat_key(std::string_view slug);

// test-visible: private in Rust
void bump_stat(const rtk::core::db::Connection& conn, std::string_view slug, std::string_view mode,
               std::string_view column);

}  // namespace detail

struct RecallStat {
  std::string slug;
  std::string mode;
  int64_t elisions = 0;
  int64_t recalls = 0;
};

namespace detail {

// test-visible: private in Rust
rtk::Result<std::vector<RecallStat>> stats_snapshot_with(const RetrieverConfig& cfg);

// test-visible: private in Rust
rtk::Result<std::vector<RecallStat>> stats_snapshot_on(const rtk::core::db::Connection& conn);

}  // namespace detail

rtk::Result<std::vector<RecallStat>> stats_snapshot();

/// What to tell the user when a migration of the store failed on open.
std::optional<std::string> not_upgraded();

namespace detail {

// test-visible: private in Rust
std::optional<std::string> not_upgraded_with(const RetrieverConfig& cfg);

}  // namespace detail

rtk::Result<rtk::Unit> reset_stats();

namespace detail {

// test-visible: private in Rust
rtk::Result<rtk::Unit> reset_stats_with(const RetrieverConfig& cfg);

}  // namespace detail

void record_tee_elision(const RetrieverConfig& cfg, std::string_view slug);

namespace detail {

// test-visible: private in Rust
void mark_recalled(const rtk::core::db::Connection& conn, std::string_view hash,
                   std::string_view command);

// test-visible: private in Rust
void record_tee_recall_on(const rtk::core::db::Connection& conn, std::string_view slug,
                          std::string_view path);

}  // namespace detail

bool recovery_disabled_by_env();

namespace detail {

// test-visible: private in Rust
void record_tee_recall_with(const RetrieverConfig& cfg, std::string_view slug,
                            std::string_view path);

}  // namespace detail

void record_tee_recall(std::string_view slug, std::string_view path);

namespace detail {

// test-visible: private in Rust
void evict(const rtk::core::db::Connection& conn, const RetrieverConfig& cfg,
           std::string_view keep_hash);

}  // namespace detail

Stored store(const RetrieverConfig& cfg, std::string_view content, std::string_view command,
             std::optional<int32_t> exit_code, size_t shown_upto);

namespace detail {

// test-visible: private in Rust
rtk::Result<StoredRef> store_inner(const RetrieverConfig& cfg, std::string_view content,
                                   std::string_view command, std::optional<int32_t> exit_code,
                                   size_t shown_upto);

/// Count bytes actually accepted by stdout, including a partial write before an
/// error. Token estimates use exactly those bytes, never the full stored blob.
// test-visible: private in Rust
std::pair<size_t, rtk::Result<rtk::Unit>> emit_recall(Writer& writer, std::string_view output);

// `#[derive(Debug)] struct Row`: one `recall` row's stored columns.
// test-visible: private in Rust
struct Row {
  size_t shown_upto = 0;
  bool truncated = false;
  std::string codec;
  std::string blob;
  std::string command;
  std::string hash;
};

// `fn map_row` and `const SELECT_COLS: &str` — private, reached only from
// `load_by_hash` and the .cpp's own rusqlite-shaped helper: .cpp.

// test-visible: private in Rust
rtk::Result<std::optional<Row>> load_by_hash(const rtk::core::db::Connection& conn,
                                             std::string_view hash);

// test-visible: private in Rust
rtk::Result<std::string> decode(const Row& row);

#ifdef RTK_TEST
/// What `rtk recall <hash>` would print, without the printing: a test that
/// follows a recovery hint sees what a caller following it sees, down to the
/// entry's own `shown_upto`, which is where the command starts reading.
std::optional<std::string> recalled_content(std::string_view hash);
#endif

}  // namespace detail

struct RecallArgs {
  std::optional<std::string_view> hash;
  bool full = false;
  std::optional<size_t> from;
  std::optional<size_t> lines;
  std::optional<std::string_view> grep;
  bool list = false;
};

// `const UNAVAILABLE: &str = "store unavailable";` — private: .cpp.

rtk::Result<int32_t> run_recall(RecallArgs args);

namespace detail {

// test-visible: private in Rust
rtk::Result<int32_t> recall_from(const rtk::core::db::Connection& conn, const RecallArgs& args,
                                 Writer& writer);

// `fn list_entries(conn: &Connection) -> Result<i32>` — private, reached only by
// `recall_from`: .cpp.

}  // namespace detail

/// [`hint_missing_table`] for a report on the store that failed with `err`.
void report_missing_table(const rtk::Error& err);

}  // namespace rtk::core::retriever
