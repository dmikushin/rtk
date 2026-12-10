//! SQLite plumbing shared by rtk's databases (tracking, recall): the private
//! open, owner-only permissions on the database and its sidecars, and the
//! versioned migration engine. Each database keeps its own versions enum and
//! its own steps; this module applies them.
//
// rusqlite is the SQLite C API here, and the types rusqlite puts into the
// signature of every caller are declared in this header, because every module
// that touches a database names them through it:
//
//   rusqlite                                    rtk::core::db
//   Connection                                  Connection            (RAII: closes on drop)
//   Connection::open / open_with_flags           Connection::open / open_with_flags
//   Connection::open_in_memory                  Connection::open_in_memory
//   Statement<'_>                               Statement             (RAII: finalizes on drop)
//   Rows / Row                                  Rows / Row
//   Transaction<'conn>                          Transaction           (publicly derives from
//                                                                       Connection: Rust's
//                                                                       Transaction Derefs to one)
//   OpenFlags::default()                        OpenFlags::default_() (`default` is a keyword)
//   params![a, b]                               params(a, b)
//   row.get::<_, T>(i)?                         row.get<T>(i)
//   conn.query_row(..).optional()               conn.query_row_optional(..)
//   Error::SqliteFailure                        rtk::Error::from_sqlite(rtk::SqliteError{…}, display)
//
// Every SQLite failure becomes `rtk::Error::from_sqlite(rtk::SqliteError{
// extended_code, message}, display)` with `display` equal to rusqlite's
// Display of the same error, so error text matches the Rust binary byte for
// byte.
//
// Templates have no `.cpp` (PORTING.md, "Headers"), so the generic half of the
// migrator — `Schema<V>`, `open_and_migrate`, `open_existing_and_migrate`,
// `apply_migrations`, `claim`, `recovering`, `run_steps` — is defined here over
// the non-generic helpers in `namespace detail`, whose definitions live in
// db.cpp.
#pragma once

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/result.hpp"
#include "compat/time.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>
#include <sqlite3.h>

#include <atomic>
#include <chrono>
#include <concepts>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace rtk::core::db {

class Connection;
class Row;
class Rows;
class Statement;
class Transaction;

// ── Values and parameters ────────────────────────────────────────────────────

/// rusqlite's `types::Value`: one SQL value, owned. What `params!` bodies hold,
/// and what a row exposes borrowed as `ValueRef`.
class Value {
 public:
  enum class Kind : uint8_t { Null, Integer, Real, Text, Blob };

  Value() = default;        // rusqlite: Value::Null
  Value(std::nullptr_t) {}  // NOLINT: binds NULL
  /// `impl ToSql for` an integer type: SQLite stores them all as INTEGER.
  template <std::integral T>
    requires(!std::same_as<std::remove_cvref_t<T>, bool>)
  Value(T v) : kind_(Kind::Integer), integer_(static_cast<int64_t>(v)) {}  // NOLINT
  /// `impl ToSql for bool`: rusqlite stores 0/1.
  Value(bool v) : kind_(Kind::Integer), integer_(v ? 1 : 0) {}  // NOLINT
  Value(double v) : kind_(Kind::Real), real_(v) {}              // NOLINT
  Value(const char* v) : kind_(Kind::Text), bytes_(v) {}        // NOLINT
  Value(std::string v) : kind_(Kind::Text), bytes_(std::move(v)) {}  // NOLINT
  Value(std::string_view v) : kind_(Kind::Text), bytes_(v) {}        // NOLINT
  /// `impl ToSql for Vec<u8>`: a BLOB, never TEXT.
  Value(std::vector<uint8_t> blob)  // NOLINT
      : kind_(Kind::Blob), bytes_(blob.begin(), blob.end()) {}
  /// `impl ToSql for Option<T>`: None is NULL, Some goes through T's ToSql.
  template <typename T>
  Value(const std::optional<T>& v) {  // NOLINT
    if (v) *this = Value(*v);
  }

  Kind kind() const { return kind_; }
  int64_t as_integer() const { return integer_; }
  double as_real() const { return real_; }
  /// The TEXT (UTF-8) or BLOB bytes.
  const std::string& bytes() const { return bytes_; }

 private:
  Kind kind_ = Kind::Null;
  int64_t integer_ = 0;
  double real_ = 0;
  std::string bytes_;
};

/// rusqlite's `Type`'s Display: the variant's name, which `InvalidColumnType`
/// prints.
std::string_view type_name(Value::Kind kind);

/// rusqlite's `Params`: the positional `?1, ?2, …` bindings.
using Params = std::vector<Value>;

/// `params![a, b, c]`; `params![]` — rusqlite's empty slice `[]` — is
/// `Params{}`, and `params()` builds the empty list too.
template <typename... Ts>
Params params(Ts&&... ts) {
  return Params{Value(std::forward<Ts>(ts))...};
}

/// rusqlite's `types::ValueRef`: one SQL value as a row exposes it, borrowed
/// from the statement (valid until the next step).
struct ValueRef {
  Value::Kind kind = Value::Kind::Null;
  int64_t integer = 0;
  double real = 0;
  std::string_view bytes;  // TEXT (UTF-8) or BLOB
  /// The column's name, which rusqlite's `Row::get` re-reads from the statement
  /// to spell `InvalidColumnType`; `Row::get_ref` fills it in.
  std::string_view name;
};

namespace detail {

/// A row callback's result, unwrapped from `rtk::Result`.
template <typename R>
struct ResultValue;
template <typename T>
struct ResultValue<rtk::Result<T>> {
  using type = T;
};

/// Whether `err` is rusqlite's `Error::QueryReturnedNoRows` (Display: "Query
/// returned no rows"). `OptionalExtension::optional` tests for it, so
/// `Connection::query_row_optional` needs it before the enum below defines it.
bool is_query_returned_no_rows(const rtk::Error& err);

}  // namespace detail

/// rusqlite's `FromSql`: how a column's value becomes `T`. A wrong SQL type is
/// a conversion error, not a value, as in rusqlite. These are ordinary classes
/// (each specialisation is a class, not a template), so they live in db.cpp.
///
/// A failed conversion returns `Err(FromSqlError::InvalidType)`, which is what
/// `FromSql::column_result` itself does in Rust; rusqlite's `Row::get` is what
/// re-spells it as `InvalidColumnType`/`IntegralValueOutOfRange`/`Utf8Error`
/// with the column's index and name, and `Row::get` here does the same.
template <typename T>
struct FromSql;

template <>
struct FromSql<int64_t> {
  static rtk::Result<int64_t> column_result(const ValueRef& v, size_t column);
};
template <>
struct FromSql<int32_t> {
  static rtk::Result<int32_t> column_result(const ValueRef& v, size_t column);
};
template <>
struct FromSql<double> {
  static rtk::Result<double> column_result(const ValueRef& v, size_t column);
};
template <>
struct FromSql<bool> {
  static rtk::Result<bool> column_result(const ValueRef& v, size_t column);
};
template <>
struct FromSql<std::string> {
  static rtk::Result<std::string> column_result(const ValueRef& v, size_t column);
};
template <>
struct FromSql<std::vector<uint8_t>> {
  static rtk::Result<std::vector<uint8_t>> column_result(const ValueRef& v, size_t column);
};
/// `impl FromSql for Option<T>`: NULL is None, anything else goes through `T`.
template <typename T>
struct FromSql<std::optional<T>> {
  static rtk::Result<std::optional<T>> column_result(const ValueRef& v, size_t column) {
    if (v.kind == Value::Kind::Null) return std::optional<T>{};
    rtk::Result<T> inner = FromSql<T>::column_result(v, column);
    if (inner.is_err()) return rtk::Err(std::move(inner).error());
    return std::optional<T>(std::move(inner).value());
  }
};

// ── Open flags and transactions ─────────────────────────────────────────────

/// rusqlite's `OpenFlags`: the `bitflags!` set over SQLite's `SQLITE_OPEN_*`.
/// `OpenFlags::default()` is spelled `OpenFlags::default_()` (`default` is a
/// C++ keyword) and is READ_WRITE | CREATE | NO_MUTEX | URI, as in rusqlite.
///
/// The associated constants cannot keep rusqlite's names: `SQLITE_OPEN_READ_ONLY`
/// and friends are macros of sqlite3.h, which would rewrite the identifiers.
/// `kReadOnly` is `OpenFlags::SQLITE_OPEN_READ_ONLY`, `kReadWrite`
/// `SQLITE_OPEN_READ_WRITE`, `kCreate` `SQLITE_OPEN_CREATE`, `kUri`
/// `SQLITE_OPEN_URI`, `kNoMutex` `SQLITE_OPEN_NO_MUTEX`.
class OpenFlags {
 public:
  constexpr OpenFlags() = default;

  static constexpr OpenFlags default_() { return OpenFlags(kReadWrite_bits | kCreate_bits | kNoMutex_bits | kUri_bits); }
  static constexpr OpenFlags kReadOnly() { return OpenFlags(kReadOnly_bits); }
  static constexpr OpenFlags kReadWrite() { return OpenFlags(kReadWrite_bits); }
  static constexpr OpenFlags kCreate() { return OpenFlags(kCreate_bits); }
  static constexpr OpenFlags kUri() { return OpenFlags(kUri_bits); }
  static constexpr OpenFlags kNoMutex() { return OpenFlags(kNoMutex_bits); }
  /// `SQLITE_OPEN_EXRESCODE`, which rusqlite's open adds so every failure
  /// carries SQLite's extended result code.
  static constexpr OpenFlags kExrescode() { return OpenFlags(kExrescode_bits); }

  /// `self.contains(other)`
  constexpr bool contains(OpenFlags o) const { return (bits_ & o.bits_) == o.bits_; }
  /// `a | b`
  friend constexpr OpenFlags operator|(OpenFlags a, OpenFlags b) { return OpenFlags(a.bits_ | b.bits_); }
  /// `a - b`: bitflags' `Sub`, clearing b's bits.
  friend constexpr OpenFlags operator-(OpenFlags a, OpenFlags b) {
    return OpenFlags(a.bits_ & ~b.bits_);
  }
  constexpr int32_t bits() const { return bits_; }

 private:
  explicit constexpr OpenFlags(int32_t bits) : bits_(bits) {}
  static constexpr int32_t kReadOnly_bits = SQLITE_OPEN_READONLY;
  static constexpr int32_t kReadWrite_bits = SQLITE_OPEN_READWRITE;
  static constexpr int32_t kCreate_bits = SQLITE_OPEN_CREATE;
  static constexpr int32_t kUri_bits = SQLITE_OPEN_URI;
  static constexpr int32_t kNoMutex_bits = SQLITE_OPEN_NOMUTEX;
  static constexpr int32_t kExrescode_bits = SQLITE_OPEN_EXRESCODE;
  int32_t bits_ = 0;
};

/// rusqlite's `TransactionBehavior`. rtk uses only `Immediate`, whose
/// transaction takes the write lock before reading the stamp.
enum class TransactionBehavior { Deferred, Immediate, Exclusive };

// ── Connection ─────────────────────────────────────────────────────────────

/// A busy handler (`Connection::busy_handler`): return false to give up.
/// rusqlite's `FnMut(i32) -> bool`; `std::nullopt` clears it.
using BusyHandler = std::function<bool(int32_t attempts)>;

/// rusqlite's `Connection`: one SQLite handle, closed when destroyed
/// (rusqlite's `Drop`). Movable, not copyable.
class Connection {
 public:
  Connection() = default;
  Connection(Connection&& o) noexcept;
  Connection& operator=(Connection&& o) noexcept;
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;
  virtual ~Connection();

  /// `Connection::open(path)`: rusqlite's default flags. rusqlite's open also
  /// turns on extended result codes and a 5000 ms busy timeout per connection.
  static rtk::Result<Connection> open(const rtk::Path& path);
  /// `Connection::open_with_flags(path, flags)` (same extended codes and busy
  /// timeout `open` applies).
  static rtk::Result<Connection> open_with_flags(const rtk::Path& path, OpenFlags flags);
  /// `Connection::open_in_memory()`: `:memory:`, default flags.
  static rtk::Result<Connection> open_in_memory();

  // rusqlite takes `&self` for every method below except `busy_handler`
  // (`&mut self`), so the C++ ones are `const` and a migration step, which
  // receives a `const Connection&`, can run SQL on it. `mutable` on the handle
  // mirrors rusqlite's interior mutability (`RefCell`), not a mutable state.
  /// `execute(sql, params)`: one statement that must not return rows; the
  /// number of rows changed (`ExecuteReturnedResults` is an error).
  virtual rtk::Result<size_t> execute(std::string_view sql, const Params& params) const;
  /// `execute_batch(sql)`: semicolon-separated statements.
  virtual rtk::Result<rtk::Unit> execute_batch(std::string_view sql) const;
  /// `query_row(sql, params, f)`: prepare, step once, hand the row to `f`. No
  /// row is `QueryReturnedNoRows`, a second one is
  /// `QueryReturnedMoreThanOneRow`, as in rusqlite.
  template <typename F>
  rtk::Result<typename detail::ResultValue<std::invoke_result_t<F&, const Row&>>::type> query_row(
      std::string_view sql, const Params& params, F&& f) const;
  /// `conn.query_row(.., ..).optional()` (rusqlite's `OptionalExtension`):
  /// `QueryReturnedNoRows` becomes `std::nullopt`; every other error stays.
  template <typename F>
  rtk::Result<std::optional<typename detail::ResultValue<std::invoke_result_t<F&, const Row&>>::type>>
  query_row_optional(std::string_view sql, const Params& params, F&& f) const;
  /// `prepare(sql)`: the `Statement` borrows this connection and must be
  /// destroyed first, which rusqlite enforces at compile time.
  virtual rtk::Result<Statement> prepare(std::string_view sql) const;
  /// `pragma_update(schema_name, pragma_name, value)`, e.g.
  /// `pragma_update(std::nullopt, "user_version", 3)`. Names and the value are
  /// escaped the way rusqlite escapes them.
  virtual rtk::Result<rtk::Unit> pragma_update(std::optional<std::string_view> schema_name,
                                               std::string_view pragma_name,
                                               const Value& value) const;
  /// `path()`: the file backing `main`, `""` for a temporary database, None
  /// when unknown.
  virtual std::optional<std::string> path() const;
  /// `is_readonly(name)`, `name` being the schema (`"main"`).
  virtual rtk::Result<bool> is_readonly(std::string_view db_name) const;
  /// `busy_timeout(d)`.
  virtual rtk::Result<rtk::Unit> busy_timeout(Duration d) const;
  /// `busy_handler(cb)` — rusqlite's one `&mut self` method.
  virtual rtk::Result<rtk::Unit> busy_handler(std::optional<BusyHandler> handler);
  /// `unchecked_transaction()`: BEGIN DEFERRED now, borrowing only `&self`.
  virtual rtk::Result<Transaction> unchecked_transaction() const;
  /// `is_autocommit()`.
  virtual bool is_autocommit() const;

  /// The raw handle, for this module's own .cpp (rusqlite keeps it private).
  sqlite3* handle() const { return db_; }

 protected:
  /// For `Transaction`: it shares its connection's handle without owning it,
  /// as rusqlite's `Transaction` does through `Deref<Target = Connection>`.
  struct SharedHandle {};
  Connection(sqlite3* db, SharedHandle) : db_(db), owns_(false) {}

  // `mutable` is what makes the `const` methods above possible: rusqlite's
  // `Connection` wraps its handle in a `RefCell` for the same reason (SQLite
  // mutates the handle under `&self`).
  mutable sqlite3* db_ = nullptr;  // NOLINT: owned unless owns_ is false

 private:
  bool owns_ = true;
};

/// rusqlite's `Row`: one row of a result set, read by column index.
class Row {
 public:
  Row() = default;
  Row(sqlite3_stmt* stmt, Connection* conn) : stmt_(stmt), conn_(conn) {}

  /// `get_ref(idx)`: `InvalidColumnIndex` as an error.
  rtk::Result<ValueRef> get_ref(size_t index) const;
  /// `get::<_, T>(idx)?`.
  template <typename T>
  rtk::Result<T> get(size_t index) const {
    rtk::Result<ValueRef> v = get_ref(index);
    if (v.is_err()) return rtk::Err(std::move(v).error());
    return FromSql<T>::column_result(v.value(), index);
  }
  /// `row.as_ref().column_count()`
  size_t column_count() const;

 private:
  sqlite3_stmt* stmt_ = nullptr;  // NOLINT
  Connection* conn_ = nullptr;    // NOLINT
};

/// rusqlite's `Rows`: the result set of a `Statement`, stepped row by row. A
/// `Row` it yields is valid until the next `next()`.
class Rows {
 public:
  Rows() = default;
  Rows(sqlite3_stmt* stmt, Connection* conn) : stmt_(stmt), conn_(conn) {}

  /// `Iterator for Rows`: None once the statement is done; a failed step is
  /// the error the iterator yields.
  rtk::Result<std::optional<Row>> next();

 private:
  sqlite3_stmt* stmt_ = nullptr;  // NOLINT
  Connection* conn_ = nullptr;    // NOLINT
};

/// rusqlite's `Statement`: a prepared statement, finalized when destroyed.
class Statement {
 public:
  Statement() = default;
  Statement(sqlite3_stmt* stmt, Connection* conn) : stmt_(stmt), conn_(conn) {}
  Statement(Statement&& o) noexcept;
  Statement& operator=(Statement&& o) noexcept;
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;
  ~Statement();

  /// `query_map(params, f)`: every row through `f`, collected. Rust's lazy
  /// iterator becomes a vector because every caller collects it at once; the
  /// first error stops the walk, as `collect::<Result<Vec<_>, _>>` does. A
  /// caller that discards row errors (`filter_map(|r| r.ok())`) uses `query`
  /// and drops the failures itself.
  template <typename F>
  rtk::Result<std::vector<typename detail::ResultValue<std::invoke_result_t<F&, const Row&>>::type>>
  query_map(const Params& params, F&& f) {
    using T = typename detail::ResultValue<std::invoke_result_t<F&, const Row&>>::type;
    RTK_TRY_VOID(bind(params));
    std::vector<T> out;
    while (true) {
      rtk::Result<std::optional<Row>> row = step();
      if (row.is_err()) return rtk::Err(std::move(row).error());
      if (!row.value()) break;
      rtk::Result<T> value = f(*row.value());
      if (value.is_err()) return rtk::Err(std::move(value).error());
      out.push_back(std::move(value).value());
    }
    return out;
  }

  /// `query_row(params, f)`: exactly one row (rusqlite's
  /// `QueryReturnedNoRows` / `QueryReturnedMoreThanOneRow`).
  template <typename F>
  rtk::Result<typename detail::ResultValue<std::invoke_result_t<F&, const Row&>>::type> query_row(
      const Params& params, F&& f) {
    using T = typename detail::ResultValue<std::invoke_result_t<F&, const Row&>>::type;
    RTK_TRY_VOID(bind(params));
    rtk::Result<std::optional<Row>> first = step();
    if (first.is_err()) return rtk::Err(std::move(first).error());
    if (!first.value()) return rtk::Err(no_rows_error());
    rtk::Result<T> value = f(*first.value());
    if (value.is_err()) return rtk::Err(std::move(value).error());
    rtk::Result<std::optional<Row>> extra = step();
    if (extra.is_err()) return rtk::Err(std::move(extra).error());
    if (extra.value()) return rtk::Err(more_than_one_row_error());
    return value;
  }

  /// `execute(params)`: one statement that must not return rows. The row count
  /// is SQLite's `changes()`, as rusqlite reports it.
  rtk::Result<size_t> execute(const Params& params);
  /// `query(params)`: the unconsumed rows.
  rtk::Result<Rows> query(const Params& params);

  /// `column_count()`
  size_t column_count() const;

 private:
  /// `bind(params)`.
  rtk::Result<rtk::Unit> bind(const Params& params);
  /// One `sqlite3_step`: None once the statement is done.
  rtk::Result<std::optional<Row>> step();
  /// `Error::QueryReturnedNoRows` / `Error::QueryReturnedMoreThanOneRow`.
  static rtk::Error no_rows_error();
  static rtk::Error more_than_one_row_error();

  sqlite3_stmt* stmt_ = nullptr;  // NOLINT
  Connection* conn_ = nullptr;    // NOLINT
};

/// rusqlite's `Transaction`: BEGIN on construction, ROLLBACK on drop unless it
/// was committed. Rust's `Transaction` Derefs to `Connection`, so this derives
/// publicly from one: a `const Connection&` parameter takes a transaction
/// unchanged, which is how a migration step receives it.
class Transaction : public Connection {
 public:
  /// `Transaction::new_unchecked(&conn, behavior)`: rusqlite takes the
  /// connection by shared reference and returns a `Transaction<'_>`.
  static rtk::Result<Transaction> new_unchecked(const Connection& conn,
                                                TransactionBehavior behavior);

  /// Holds a connection's handle without owning it, the way rusqlite's
  /// `Transaction` began on a `&Connection` it derefs to.
  Transaction(sqlite3* db, SharedHandle tag) : Connection(db, tag) {}

  Transaction(Transaction&& o) noexcept;
  Transaction& operator=(Transaction&& o) noexcept;
  Transaction(const Transaction&) = delete;
  Transaction& operator=(const Transaction&) = delete;
  ~Transaction() override;

  /// `commit()`.
  rtk::Result<rtk::Unit> commit();
  /// `rollback()`.
  rtk::Result<rtk::Unit> rollback();

 private:
  /// rusqlite's `finish_`, which `Drop` runs: a transaction not committed is
  /// rolled back, and one already over is left alone.
  void finish_();
  /// `Transaction::new_unchecked`'s construction: a `Transaction` sharing the
  /// handle of the `Connection` it began on.
  static Transaction from_handle(sqlite3* db) { return Transaction(db, SharedHandle{}); }
  bool finished_ = false;
};

// `Connection::query_row` needs `Statement` complete, so it is defined here.
template <typename F>
rtk::Result<typename detail::ResultValue<std::invoke_result_t<F&, const Row&>>::type>
Connection::query_row(std::string_view sql, const Params& params, F&& f) const {
  rtk::Result<Statement> stmt = prepare(sql);
  if (stmt.is_err()) return rtk::Err(std::move(stmt).error());
  return stmt.value().query_row(params, std::forward<F>(f));
}

template <typename F>
rtk::Result<std::optional<typename detail::ResultValue<std::invoke_result_t<F&, const Row&>>::type>>
Connection::query_row_optional(std::string_view sql, const Params& params, F&& f) const {
  using T = typename detail::ResultValue<std::invoke_result_t<F&, const Row&>>::type;
  rtk::Result<T> row = query_row(sql, params, std::forward<F>(f));
  if (row.is_err()) {
    /// `OptionalExtension::optional` maps only QueryReturnedNoRows to None.
    if (detail::is_query_returned_no_rows(row.error())) return std::optional<T>{};
    return rtk::Err(std::move(row).error());
  }
  return std::optional<T>(std::move(row).value());
}

// ── Errors ─────────────────────────────────────────────────────────────────

/// rusqlite's `ErrorCode` (libsqlite3-sys's `ErrorCode`): the primary result
/// code, the low byte of SQLite's extended code. `sqlite_reported` takes one.
enum class ErrorCode : int32_t {
  InternalMalfunction,
  PermissionDenied,
  OperationAborted,
  DatabaseBusy,
  DatabaseLocked,
  OutOfMemory,
  ReadOnly,
  OperationInterrupted,
  SystemIoFailure,
  DatabaseCorrupt,
  NotFound,
  DiskFull,
  CannotOpen,
  FileLockingProtocolFailed,
  SchemaChanged,
  TooBig,
  ConstraintViolation,
  TypeMismatch,
  ApiMisuse,
  NoLargeFileSupport,
  AuthorizationForStatementDenied,
  ParameterOutOfRange,
  NotADatabase,
  Unknown,
};

// ── Schema versions and migrations ──────────────────────────────────────────

/// A database's schema versions, stored in the SQLite `user_version` pragma.
/// Each database's versions enum implements it, and its variants are what
/// `Debug` prints in the errors naming a migration step.
///
/// Rust's `Version: Copy + Debug`; here `Copy` is `std::copyable` and `number`
/// is the free function each enum's module declares beside it (an enum has no
/// members to add) — `rtk::core::tracking::detail::number(SchemaVersion)`. The
/// `Debug` half is `detail::debug_version` below.
template <typename V>
concept Version = std::copyable<V> && requires(const V& v) {
  { number(v) } -> std::convertible_to<int64_t>;
};

/// `type Migration = fn(&Connection) -> Result<()>`: one migration step.
using Migration = rtk::Result<rtk::Unit> (*)(const Connection&);

/// The rtk databases. A kind's number goes in the low byte of the file's
/// `application_id`, so the databases refuse each other's files instead of
/// reading the other's `user_version` as their own.
enum class DbKind : int32_t {
  Tracking = 1,
  Recall = 2,
  // New databases go directly above this line.
  Next = 3,
};

namespace detail {

/// `struct KindInfo`: one entry of `DbKind`'s table.
struct KindInfo {
  DbKind kind;
  /// Names the database in errors.
  std::string_view label;
  /// Where the user points this database elsewhere.
  std::string_view path_settings;
};

/// `const KINDS: &[KindInfo]`, one entry per `DbKind`, in order. The Rust
/// file's `const _: () = { … }` block after it (every kind listed once, in
/// order, and `DbKind::Next` still within a byte) has no constant form over a
/// `std::vector`; it is a start-up check in the .cpp.
inline const std::vector<KindInfo> KINDS = {
    KindInfo{DbKind::Tracking, "tracking", "RTK_DB_PATH or [tracking] database_path"},
    KindInfo{DbKind::Recall, "recall", "RTK_RECALL_DB or [retriever] database_path"},
};

/// `{version:?}`, which `#[derive(Debug)]` on a fieldless enum spells as the
/// variant name. A module supplies `debug(v)` beside its enum (found by
/// argument-dependent lookup); with none, the version number stands in, so a
/// module that has not spelled its `Debug` yet still compiles and reads
/// sensibly.
template <Version V>
std::string debug_version(V v) {
  if constexpr (requires { debug(v); }) {
    return debug(v);
  } else {
    return std::to_string(number(v));
  }
}

/// `struct NotUpgraded(String)`: a statement failed on what a database that is
/// behind lacks, and says so. It has no SQLite cause, so a second
/// `missing_object` finds nothing in it.
struct NotUpgraded {
  std::string message;
};

}  // namespace detail

/// `impl DbKind`: an enum has no members to add, so its methods are free
/// functions taking the kind.

/// "RTK" in the upper three bytes of an `application_id`.
inline constexpr int32_t APPLICATION_ID_PREFIX = 0x52544B00;

/// The `application_id` written to this database's files.
constexpr int32_t application_id(DbKind self) {
  return APPLICATION_ID_PREFIX | static_cast<int32_t>(self);
}

/// The kind whose files carry `application_id`, if this build knows it.
std::optional<DbKind> from_application_id(int32_t application_id);

/// Whether `application_id` is one an rtk database writes, of a kind this
/// build may not know: a newer build's.
constexpr bool is_rtk_id(int32_t application_id) {
  return (application_id & ~0xFF) == APPLICATION_ID_PREFIX && (application_id & 0xFF) != 0;
}

/// `self.info()`: `KINDS` lists every kind in order, so a kind's entry is at
/// its number.
const detail::KindInfo& info(DbKind self);

/// Whether to gate schema migrations behind `user_version` (the hot-path
/// default) or always re-run them.
enum class MigrationMode { GatedByVersion, Always };

/// SQLite's message for the first cause in `err`'s chain where a statement
/// failed on a table or column the database lacks. `pub(crate)`.
///
/// Rust borrows the message out of `err`; the view returned here points into
/// `err`, which must outlive it.
std::optional<std::string_view> missing_object(const rtk::Error& err);

/// The message of `missing_object` when what is missing is a table, which a new
/// database brings back. An error `Schema::explain_missing` explained has no
/// such cause. `pub(crate)`.
std::optional<std::string_view> missing_table(const rtk::Error& err);

/// What identifies one of rtk's databases and how it migrates.
template <Version V>
struct Schema {
  DbKind kind;
  /// Whether a file with no `application_id` and a nonzero `user_version` is
  /// this database's. True for a database whose releases never tagged their
  /// files: another database's untagged file can only carry a zero stamp.
  bool owns_untagged_stamps;
  /// One step per version, in order. A new schema change is a new step, and a
  /// released step never changes the schema it produces: a gated open never
  /// runs it again on a database stamped at its version. Every step must stay
  /// idempotent: `MigrationMode::Always` replays all of them, in order, on a
  /// database at any version, including one stamped by a newer build.
  const std::vector<std::pair<V, Migration>>* steps;

  /// Names the database in errors.
  std::string_view label() const { return info(kind).label; }

  /// Why this database may lack part of its schema, with the `Opened::behind`
  /// cause.
  std::string not_upgraded(std::string_view why) const {
    return fmt::format("{} database was not upgraded: {}", label(), why);
  }

  /// What to tell the user about `what` a database at its stamp lacks. The
  /// steps the stamp covers do not run again on a normal open, so only a new
  /// file brings the missing part back.
  std::string repair_hint(std::string_view what) const {
    return fmt::format("rtk: {} database looks corrupted ({}). Delete it to recreate it.",
                       label(), what);
  }

  /// On a database that is `behind`, an error from a statement that needs what
  /// it lacks becomes SQLite's message with `not_upgraded`. Any other error is
  /// returned as it is.
  rtk::Error explain_missing(rtk::Error err, const std::optional<std::string>& behind) const {
    if (!behind) return err;
    std::optional<std::string_view> msg = missing_object(err);
    if (!msg) return err;
    return rtk::Error::msg(fmt::format("{} ({})", *msg, not_upgraded(*behind)));
  }
};

/// A database as `open_and_migrate` or `open_existing_and_migrate` left it.
struct Opened {
  Connection conn;
  /// Why a step failed, when one did: it was rolled back, the stamp stays below
  /// it for the next open to try again, and the database is used as it is.
  std::optional<std::string> behind;
};

// ── The migrator ────────────────────────────────────────────────────────────

/// Open (creating if needed) the `schema` database at `path`, apply pragmas,
/// and run its steps per `mode`. A step that fails does not fail a gated open:
/// see `Opened::behind`. Refusing a file that is not this database's stays an
/// error, and so does a failed step in `Always` mode.
template <Version V>
rtk::Result<Opened> open_and_migrate(const rtk::Path& path, const Schema<V>& schema,
                                     MigrationMode mode);

/// Like `open_and_migrate` for a database that is already there:
/// `std::nullopt` when it is not, and nothing is created. The file is opened
/// without `SQLITE_OPEN_CREATE`, so one that vanishes first is not recreated,
/// and its directory is left alone unless its owner cannot use it.
template <Version V>
rtk::Result<std::optional<Opened>> open_existing_and_migrate(const rtk::Path& path,
                                                             const Schema<V>& schema,
                                                             MigrationMode mode);

/// Reads the tag and stamp of a connection the caller opened itself, refuses it
/// unless it is this database's, and runs the steps: what `claim` does for a
/// file it opens. `pub(crate)`.
template <Version V>
rtk::Result<rtk::Unit> apply_migrations(const Connection& conn, const Schema<V>& schema,
                                        MigrationMode mode);

/// Add `table.column` unless it already exists, so a failed `ALTER` fails the
/// step instead of being mistaken for the column already being there.
/// `pub(crate)`.
rtk::Result<rtk::Unit> add_column_if_missing(const Connection& conn, std::string_view table,
                                             std::string_view column, std::string_view decl);

/// Column names compare case-insensitively, as SQLite compares them.
/// `pub(crate)`.
rtk::Result<bool> column_exists(const Connection& conn, std::string_view table,
                                std::string_view column);

/// The `-wal` and `-shm` files next to `db_path`. `pub(crate)`.
std::vector<rtk::PathBuf> db_sidecars(const rtk::Path& db_path);

// ── Internals ───────────────────────────────────────────────────────────────
//
// Private in Rust. The non-generic halves are defined in db.cpp; the generic
// ones (templates) are defined at the bottom of this header.

namespace detail {

rtk::Result<Connection> open_db(const rtk::Path& path, OpenFlags flags, std::string_view label);
rtk::Result<rtk::Unit> pre_create(const rtk::Path& path, std::string_view label);
rtk::Result<rtk::Unit> private_dir(const rtk::Path& path, std::string_view label);
rtk::Result<std::pair<int32_t, int64_t>> read_identity(const Connection& conn, std::string_view label);
bool on_read_only_filesystem(const rtk::Path& path);
bool log_holds_data(const rtk::Path& db_path);
rtk::PathBuf sibling(const rtk::Path& db_path, std::string_view suffix);
bool should_reopen(bool connection_readonly, const std::function<bool()>& file_writable);
bool writable(const rtk::Path& path);
std::string immutable_uri(const rtk::Path& path);
bool sqlite_reported(const rtk::Error& err, ErrorCode code);
std::string cause(const rtk::Error& err);
void restrict_sidecars(const rtk::Path& db_path);
rtk::Result<rtk::Unit> check_owner(const Connection& conn, DbKind kind, bool owns_untagged_stamps,
                                   int32_t tag, int64_t stamp);

/// `(Connection, (application_id, user_version))`, as `open_and_read`,
/// `open_immutable`, `peek` and `recovering` pass it around.
using Identity = std::pair<int32_t, int64_t>;
using OpenedRaw = std::tuple<Connection, Identity>;

/// The modes `unlock` replaced, for a file that turns out not to be ours.
/// (`fs::Permissions` is a mode here: it is all `restore` and the callers keep.)
struct Unlocked {
  std::optional<uint32_t> dir;
  std::optional<uint32_t> file;

  bool any() const { return dir.has_value() || file.has_value(); }

  /// The file goes first: its directory may not let it be reached afterwards.
  void restore(const rtk::Path& path) const;
};

rtk::Result<Unlocked> unlock(const rtk::Path& path, std::string_view label);

/// Creates the file when there is none, opens it and reads its tag and stamp.
rtk::Result<OpenedRaw> open_and_read(const rtk::Path& path, std::string_view label);

/// Opens the file if it is there and reads its tag and stamp.
rtk::Result<std::optional<OpenedRaw>> open_existing_and_read(const rtk::Path& path, OpenFlags flags,
                                                             std::string_view label);

/// A read-only connection that asks SQLite to trust the file not to change.
rtk::Result<OpenedRaw> open_immutable(const rtk::Path& path, std::string_view label);

/// The file read without its sidecars, or None when it cannot be read that way.
rtk::Result<std::optional<OpenedRaw>> peek(const rtk::Path& path, DbKind kind,
                                           bool owns_untagged_stamps, std::string_view label);

/// Runs `attempt`. When it fails, the file is first read without its sidecars or
/// a writable directory, when that is possible: a file that is not a database or
/// not this one is refused as it is. Otherwise the owner gets back what they
/// cannot use (see `unlock`) and `attempt` runs again. What still fails on a
/// read-only filesystem, which nothing writes to, is served by that read unless
/// a `-wal` or a hot `-journal` holds what the read would miss.
///
/// Rust's `T: From<(Connection, (i32, i64))>` is `from_identity`, the one
/// conversion the two callers make: `T` itself, or `Option<T>`.
template <typename T, typename Attempt, typename ReadOnly, typename FromIdentity>
rtk::Result<T> recovering(const rtk::Path& path, DbKind kind, bool owns_untagged_stamps,
                          std::string_view label, Attempt&& attempt, ReadOnly&& read_only,
                          FromIdentity&& from_identity) {
  rtk::Result<T> first = attempt();
  if (first.is_ok()) return first;

  rtk::Error failure = std::move(first).error();
  rtk::Result<std::optional<OpenedRaw>> peeked_r = peek(path, kind, owns_untagged_stamps, label);
  if (peeked_r.is_err()) return rtk::Err(std::move(peeked_r).error());
  std::optional<OpenedRaw> peeked = std::move(peeked_r).value();
  rtk::Result<Unlocked> unlocked_r = unlock(path, label);
  if (unlocked_r.is_err()) return rtk::Err(std::move(unlocked_r).error());
  Unlocked unlocked = std::move(unlocked_r).value();
  if (!peeked && unlocked.any()) {
    // Only now can the file be read: one that is refused gets its modes back.
    rtk::Result<std::optional<OpenedRaw>> again = peek(path, kind, owns_untagged_stamps, label);
    if (again.is_err()) {
      unlocked.restore(path);
      return rtk::Err(std::move(again).error());
    }
    peeked = std::move(again).value();
  }
  rtk::Result<T> retried =
      unlocked.any() ? attempt() : rtk::Result<T>(rtk::Err(std::move(failure)));
  if (retried.is_ok()) return retried;
  if (peeked && read_only(path) && !log_holds_data(path)) {
    return from_identity(std::move(*peeked));
  }
  return rtk::Err(std::move(retried).error());
}

/// Apply the schema's steps in order, each in its own `IMMEDIATE` transaction
/// that reads `user_version` and raises it to the step's version, so a failed
/// step leaves the database at the previous version and the next open resumes
/// there. `seen` is the file's `user_version`, read and checked by the caller.
template <Version V>
rtk::Result<rtk::Unit> run_steps(const Connection& conn, const Schema<V>& schema,
                                 MigrationMode mode, int64_t seen);

/// `fn claim`: what `open_and_migrate` does with a connection whose tag and
/// stamp have been read. `flags` are the ones `conn` was opened with.
template <Version V>
rtk::Result<Opened> claim(Connection conn, Identity identity, const rtk::Path& path,
                          const Schema<V>& schema, MigrationMode mode, OpenFlags flags);

}  // namespace detail

// ── The migrator's generic bodies ───────────────────────────────────────────
//
// A template is defined in its header, so the bodies live here: `detail`'s
// helpers first, then the three public templates, which the declarations
// above bind to these definitions.

namespace detail {

template <Version V>
rtk::Result<rtk::Unit> run_steps(const Connection& conn, const Schema<V>& schema,
                                 MigrationMode mode, int64_t seen) {
  std::string_view label = schema.label();
  bool gated = mode == MigrationMode::GatedByVersion;
  std::optional<int64_t> last;
  if (!schema.steps->empty()) last = number(schema.steps->back().first);
  for (const auto& step : *schema.steps) {
    V version = step.first;
    Migration migrate = step.second;
    int64_t version_number = number(version);
    // The hot-path gate: on a current database the one read of the tag and the
    // stamp is the only cost. A step at or below the stamp was applied before the
    // stamp reached it, and a stamp lowered afterwards (an older build's
    // full replay) only makes a later open replay it, so it needs no lock.
    if (gated && seen >= version_number) {
      continue;
    }
    rtk::Result<Transaction> tx_r = Transaction::new_unchecked(conn, TransactionBehavior::Immediate)
                                        .with_context([&] {
                                          return fmt::format(
                                              "Failed to start migration {} of the {} DB",
                                              debug_version(version), label);
                                        });
    if (tx_r.is_err()) return rtk::Err(std::move(tx_r).error());
    Transaction tx = std::move(tx_r).value();
    rtk::Result<Identity> identity = read_identity(tx, label);
    if (identity.is_err()) return rtk::Err(std::move(identity).error());
    auto [tag, stamped] = identity.value();
    RTK_TRY_VOID(check_owner(tx, schema.kind, schema.owns_untagged_stamps, tag, stamped));
    if (gated && stamped >= version_number) {
      RTK_TRY_VOID(tx.rollback().with_context(
          [&] { return fmt::format("Failed to release the {} DB lock", label); }));
      continue;
    }
    RTK_TRY_VOID(migrate(tx).with_context([&] {
      return fmt::format("Migration {} of the {} DB failed", debug_version(version), label);
    }));
    // SQLite can roll back the whole transaction on its own (SQLITE_IOERR,
    // SQLITE_FULL, SQLITE_NOMEM). The steps here return that error, but a
    // step that discarded it would have run the rest in autocommit, and must
    // not be stamped.
    if (tx.is_autocommit()) {
      RTK_BAIL("Migration {} of the {} DB was rolled back by SQLite", debug_version(version), label);
    }
    // A gated step only gets here with the stamp below it. `Always` raises
    // the stamp the same way, and on the last step also hands it back, which
    // lowers a newer build's.
    if (stamped < version_number || (last && version_number == *last)) {
      RTK_TRY_VOID(tx.pragma_update(std::nullopt, "user_version", Value(version_number))
                       .with_context([&] {
                         return fmt::format("Failed to stamp the {} DB at {}", label,
                                            debug_version(version));
                       }));
      if (tag != application_id(schema.kind)) {
        RTK_TRY_VOID(
            tx.pragma_update(std::nullopt, "application_id", Value(application_id(schema.kind)))
                .with_context([&] { return fmt::format("Failed to tag the {} DB", label); }));
      }
    }
    RTK_TRY_VOID(tx.commit().with_context([&] {
      return fmt::format("Failed to commit migration {} of the {} DB", debug_version(version),
                         label);
    }));
  }

  return rtk::Ok();
}

template <Version V>
rtk::Result<Opened> claim(Connection conn, Identity identity, const rtk::Path& path,
                          const Schema<V>& schema, MigrationMode mode, OpenFlags flags) {
  std::string_view label = schema.label();
  RTK_TRY_VOID(check_owner(conn, schema.kind, schema.owns_untagged_stamps, identity.first,
                           identity.second));
  if (flags.contains(OpenFlags::kCreate())) {
    // The directory is ours to tighten once the file has been found to be ours,
    // whether this open created it or this read confirms it.
    RTK_TRY_VOID(private_dir(path, label));
  } else {
    // A rollback-journal file reads fine in a directory it cannot write to.
    RTK_TRY_VOID(unlock(path, label));
  }
  rtk::core::utils::restrict_file(path);
  // A file without owner write (a backup restored as `0444`) opens read-only,
  // and a connection stays read-only after the file is made writable, so it
  // is opened again once the chmod has made the file ours to write. A file the
  // chmod could not make writable (another owner's, a read-only mount) keeps
  // its connection: opening it again every time would only cost. It is the
  // file this open has just read and chmodded: its tag is not read again. The
  // `-wal`/`-shm` the read-only connection created copy the file's mode, so
  // they are made writable too.
  bool readonly = conn.is_readonly("main").unwrap_or(false);
  if (should_reopen(readonly, [&] { return writable(path); })) {
    conn = Connection();
    restrict_sidecars(path);
    rtk::Result<Connection> reopened = open_db(path, flags, label);
    if (reopened.is_err()) return rtk::Err(std::move(reopened).error());
    conn = std::move(reopened).value();
  }
  // WAL for concurrent access (multiple Claude Code instances). It is refused
  // on some filesystems (NFS, read-only), which stays non-fatal. It is cheap on
  // every open: WAL persists in the DB file.
  (void)conn.execute_batch("PRAGMA journal_mode=WAL;");
  // A loose `-wal`/`-shm` (a restored backup) is repaired before a step writes
  // history into it. What SQLite creates from here on copies the file's mode.
  restrict_sidecars(path);
  bool gated = mode == MigrationMode::GatedByVersion;
  rtk::Result<rtk::Unit> stepped = run_steps(conn, schema, mode, identity.second);
  if (stepped.is_ok()) return Opened{std::move(conn), std::nullopt};
  if (gated) {
    // The steps refuse a file tagged since it was first read: that stays fatal.
    rtk::Result<Identity> again = read_identity(conn, label);
    if (again.is_ok()) {
      RTK_TRY_VOID(check_owner(conn, schema.kind, schema.owns_untagged_stamps, again.value().first,
                               again.value().second));
    }
    return Opened{std::move(conn), cause(stepped.error())};
  }
  return rtk::Err(std::move(stepped).error());
}

}  // namespace detail

// ── The public migrator ─────────────────────────────────────────────────────

template <Version V>
rtk::Result<Opened> open_and_migrate(const rtk::Path& path, const Schema<V>& schema,
                                     MigrationMode mode) {
  std::string_view label = schema.label();
  // For a brand-new DB, create its directory and pre-create the file ourselves
  // via `open_private` so SQLite derives the -wal/-shm modes from an
  // already-private DB instead of the umask: that file is ours by
  // construction. An already-existing DB skips that pre-create's own redundant
  // open()/close() pair (a second file open on top of the `Connection::open`
  // right after it), and neither it nor its directory is touched until it has
  // been read and found to be ours, unless it could not be read without that:
  // see `unlock` and `claim`. The tracking DB's open is on
  // the hot path for every `rtk <cmd>` and, since rtk-ai/rtk#3206's
  // hook_decisions ground-truth logging, every single PreToolUse hook call (not
  // just RTK-covered ones), so avoiding that redundant open on the
  // already-set-up common case matters for the <10ms budget.
  rtk::Result<detail::OpenedRaw> recovered = detail::recovering<detail::OpenedRaw>(
      path, schema.kind, schema.owns_untagged_stamps, label,
      [&] { return detail::open_and_read(path, label); }, detail::on_read_only_filesystem,
      [](detail::OpenedRaw&& raw) { return raw; });
  if (recovered.is_err()) return rtk::Err(std::move(recovered).error());
  auto [conn, identity] = std::move(recovered).value();
  return detail::claim(std::move(conn), identity, path, schema, mode, OpenFlags::default_());
}

template <Version V>
rtk::Result<std::optional<Opened>> open_existing_and_migrate(const rtk::Path& path,
                                                             const Schema<V>& schema,
                                                             MigrationMode mode) {
  std::string_view label = schema.label();
  OpenFlags flags = OpenFlags::default_() - OpenFlags::kCreate();
  rtk::Result<std::optional<detail::OpenedRaw>> recovered =
      detail::recovering<std::optional<detail::OpenedRaw>>(
          path, schema.kind, schema.owns_untagged_stamps, label,
          [&] { return detail::open_existing_and_read(path, flags, label); },
          detail::on_read_only_filesystem,
          [](detail::OpenedRaw&& raw) { return std::optional<detail::OpenedRaw>(std::move(raw)); });
  if (recovered.is_err()) return rtk::Err(std::move(recovered).error());
  std::optional<detail::OpenedRaw> maybe = std::move(recovered).value();
  if (!maybe) {
    return std::optional<Opened>{};
  }
  auto [conn, identity] = std::move(*maybe);
  rtk::Result<Opened> opened =
      detail::claim(std::move(conn), identity, path, schema, mode, flags);
  if (opened.is_err()) return rtk::Err(std::move(opened).error());
  return std::optional<Opened>(std::move(opened).value());
}

template <Version V>
rtk::Result<rtk::Unit> apply_migrations(const Connection& conn, const Schema<V>& schema,
                                        MigrationMode mode) {
  rtk::Result<detail::Identity> identity = detail::read_identity(conn, schema.label());
  if (identity.is_err()) return rtk::Err(std::move(identity).error());
  auto [tag, stamp] = identity.value();
  RTK_TRY_VOID(detail::check_owner(conn, schema.kind, schema.owns_untagged_stamps, tag, stamp));
  return detail::run_steps(conn, schema, mode, stamp);
}

// ── cfg(test) ──────────────────────────────────────────────────────────────

#ifdef RTK_TEST
/// Whether `sqlite_master` holds an object of `kind` (`table`, `index`, …)
/// named `name`. `#[cfg(test)] pub(crate)`.
bool schema_object_exists(const Connection& conn, std::string_view kind, std::string_view name);

/// `#[cfg(test)] pub(crate)`: a table of that name exists.
bool table_exists(const Connection& conn, std::string_view name);

/// Scaffolding for tests that hold a database's write lock and watch another
/// connection wait for it. `#[cfg(test)] pub(crate) mod testing`.
namespace testing {

/// The busy handler `spawn_waiter` installs: it sets the waiting thread's flag
/// and keeps waiting until SQLite gives up, as `signal_and_retry` does.
///
/// (In Rust the flag is found in a process-wide `LazyLock<Mutex<HashMap<
/// ThreadId, Arc<AtomicBool>>>>`; here each `Waiter` owns its own flag, which
/// is the same thing without the map.)
bool signal_and_retry(int32_t attempts);

/// The file's `application_id` and `user_version`.
detail::Identity identity(const Connection& conn);
int64_t user_version(const Connection& conn);
/// `testing::application_id`; it does not hide `rtk::core::db::application_id`
/// (a kind's tag), which a caller reaches by its qualified name.
int32_t application_id(const Connection& conn);

/// The permission bits of `path`. `#[cfg(unix)]`.
uint32_t mode_bits(const rtk::Path& path);
/// `#[cfg(unix)]`
void chmod(const rtk::Path& path, uint32_t mode);

/// A step that always fails.
rtk::Result<rtk::Unit> failing_step(const Connection& conn);

/// Puts `conn` in WAL mode, where readers do not wait for the writer.
void enable_wal(const Connection& conn);

/// Work running on its own thread and connection to a database, whose busy
/// handler records that it had to wait. `T` is the work's result.
template <typename T>
class Waiter {
 public:
  /// Blocks until the work is waiting on a lock another connection holds.
  void wait_until_blocked() {
    auto deadline = Instant::now() + Duration::from_secs(30);
    while (!waited_->load(std::memory_order_seq_cst)) {
      if (finished_->load(std::memory_order_seq_cst)) {
        rtk::panic("the work finished before waiting on the lock");
      }
      if (!(Instant::now() < deadline)) {
        rtk::panic("the work should wait on the lock");
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }

  /// `self.handle.join()`: the work's value, or the panic it threw. Rust's
  /// `join` hands back the panic (`Err(Box<dyn Any>)`); `std::thread` would
  /// call `terminate` on an escaping exception, so the panic is caught on the
  /// work's thread and rethrown here.
  T join() {
    handle_.join();
    if (*panic_) std::rethrow_exception(*panic_);
    return std::move(outcome_->value());
  }

 private:
  template <typename U>
  friend Waiter<U> spawn_waiter(const rtk::Path& path, std::function<U(const Connection&)> work);
  std::thread handle_;
  std::shared_ptr<std::atomic<bool>> waited_;
  std::shared_ptr<std::atomic<bool>> finished_;
  std::shared_ptr<std::optional<T>> outcome_;
  std::shared_ptr<std::exception_ptr> panic_;
};

/// Runs `work` on a new thread, on a fresh connection to `path`.
///
/// The three shared cells are what the work's thread and `Waiter` both reach:
/// `waited` is the busy handler's flag, `finished` tells `wait_until_blocked`
/// that the work ended before it waited, `outcome` and `panic` carry the result
/// or the panic back to `join`.
template <typename T>
Waiter<T> spawn_waiter(const rtk::Path& path, std::function<T(const Connection&)> work) {
  auto waited = std::make_shared<std::atomic<bool>>(false);
  auto finished = std::make_shared<std::atomic<bool>>(false);
  auto outcome = std::make_shared<std::optional<T>>();
  auto panic = std::make_shared<std::exception_ptr>();
  Waiter<T> waiter;
  waiter.waited_ = waited;
  waiter.finished_ = finished;
  waiter.outcome_ = outcome;
  waiter.panic_ = panic;
  waiter.handle_ = std::thread([path, work = std::move(work), waited, finished, outcome, panic] {
    // Rust's `join` returns the panic; catch it so `std::thread` does not call
    // `terminate` (see `Waiter::join`).
    try {
      Connection conn = Connection::open(path).expect("open should succeed");
      conn.busy_handler([waited](int32_t attempts) {
            waited->store(true);
            return signal_and_retry(attempts);
          })
          .unwrap();
      T value = work(conn);
      *outcome = std::move(value);
    } catch (...) {
      *panic = std::current_exception();
    }
    finished->store(true);
  });
  return waiter;
}

}  // namespace testing
#endif  // RTK_TEST

}  // namespace rtk::core::db
