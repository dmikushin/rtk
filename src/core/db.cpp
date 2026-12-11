// SQLite plumbing shared by rtk's databases, translated file for file from
// src/core/db.rs. The first half is the rusqlite 0.43 mirror the header
// declares — Connection, Statement, Row(s), Transaction over the SQLite C
// API, with rusqlite's open flags, extended result codes, 5000 ms busy timeout
// and error texts. The second half is db.rs's own migrator.

#include "core/db.hpp"

#include "compat/str.hpp"

#include <sqlite3.h>
#include <sys/stat.h>

#include <climits>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>

namespace rtk::core::db {

namespace {

// ---- UTF-8 -----------------------------------------------------------------
//
// `std::str::from_utf8`, which `ValueRef::as_str` runs over a TEXT column, and
// `Utf8Error`, whose Display rusqlite puts in `Error::Utf8Error`. This is core's
// run_utf8_validation (library/core/src/str/validations.rs) without the
// word-at-a-time fast path, which only changes speed.

/// core's UTF8_CHAR_WIDTH: the width a first byte announces, 0 when it starts
/// no valid sequence.
constexpr uint8_t UTF8_CHAR_WIDTH[256] = {
    // 1  2  3  4  5  6  7  8  9  A  B  C  D  E  F
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 0
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 1
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 2
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 3
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 4
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 5
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 6
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 7
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // 8
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // 9
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // A
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // B
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,  // C
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,  // D
    3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,  // E
    4, 4, 4, 4, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // F
};

constexpr bool is_cont_byte(uint8_t b) { return (b & 0xC0) == 0x80; }

/// `str::Utf8Error`.
struct Utf8Error {
  size_t valid_up_to = 0;
  /// The length of the invalid sequence, `None` when the input ended first.
  std::optional<size_t> error_len;
};

/// `str::from_utf8(bytes).err()`: the first failure, or nothing when valid.
std::optional<Utf8Error> validate_utf8(std::string_view v) {
  const size_t len = v.size();
  size_t index = 0;
  while (index < len) {
    const size_t old_offset = index;
    auto at = [&](std::optional<size_t> error_len) { return Utf8Error{old_offset, error_len}; };
    // `next!()`: step to the next byte, failing when the input ends.
    auto next = [&]() -> std::optional<uint8_t> {
      index += 1;
      if (index >= len) return std::nullopt;
      return static_cast<uint8_t>(v[index]);
    };
    const uint8_t first = static_cast<uint8_t>(v[index]);
    if (first < 128) {
      // Ascii case, this needs to go last since it's the hot path.
      index += 1;
      continue;
    }
    const size_t w = UTF8_CHAR_WIDTH[first];
    std::optional<uint8_t> second_v = next();
    if (!second_v) return at(std::nullopt);
    const uint8_t second = *second_v;
    if (w == 2) {
      if (!is_cont_byte(second)) return at(1);
    } else if (w == 3) {
      // First byte 0xE0: second byte must be in 0xA0..=0xBF
      // First byte 0xED: second byte must be in 0x80..=0x9F
      // Other valid first bytes: second can be in 0x80..=0xBF
      const bool second_ok = (first == 0xE0 && second >= 0xA0 && second <= 0xBF) ||
                             (first == 0xED && second >= 0x80 && second <= 0x9F) ||
                             (first >= 0xE1 && first <= 0xEF && first != 0xED && second >= 0x80 &&
                              second <= 0xBF);
      if (!second_ok) return at(1);
      std::optional<uint8_t> third = next();
      if (!third || !is_cont_byte(*third)) return at(2);
    } else if (w == 4) {
      // First byte 0xF0: second byte must be in 0x90..=0xBF
      // First byte 0xF4: second byte must be in 0x80..=0x8F
      // Other valid first bytes: second can be in 0x80..=0xBF
      const bool second_ok = (first == 0xF0 && second >= 0x90 && second <= 0xBF) ||
                             (first == 0xF4 && second >= 0x80 && second <= 0x8F) ||
                             (first >= 0xF1 && first <= 0xF3 && second >= 0x80 && second <= 0xBF);
      if (!second_ok) return at(1);
      std::optional<uint8_t> third = next();
      if (!third || !is_cont_byte(*third)) return at(2);
      std::optional<uint8_t> fourth = next();
      if (!fourth || !is_cont_byte(*fourth)) return at(3);
    } else {
      return at(1);
    }
    index += 1;
  }
  return std::nullopt;
}

/// `Utf8Error`'s Display.
std::string utf8_error_display(const Utf8Error& e) {
  if (e.error_len) {
    return fmt::format("invalid utf-8 sequence of {} bytes from index {}", *e.error_len,
                       e.valid_up_to);
  }
  return fmt::format("incomplete utf-8 byte sequence from index {}", e.valid_up_to);
}

// ---- Errors ----------------------------------------------------------------

/// libsqlite3-sys's `code_to_str`: SQLite's own text for a result code.
std::string code_to_str(int code) {
  const char* s = sqlite3_errstr(code);
  if (s == nullptr) return "Unknown errod code";
  return std::string(s);
}

/// `ffi::Error::new(result_code).code`: the primary code, the low byte.
ErrorCode primary_code(int result_code) {
  switch (result_code & 0xff) {
    case SQLITE_INTERNAL: return ErrorCode::InternalMalfunction;
    case SQLITE_PERM: return ErrorCode::PermissionDenied;
    case SQLITE_ABORT: return ErrorCode::OperationAborted;
    case SQLITE_BUSY: return ErrorCode::DatabaseBusy;
    case SQLITE_LOCKED: return ErrorCode::DatabaseLocked;
    case SQLITE_NOMEM: return ErrorCode::OutOfMemory;
    case SQLITE_READONLY: return ErrorCode::ReadOnly;
    case SQLITE_INTERRUPT: return ErrorCode::OperationInterrupted;
    case SQLITE_IOERR: return ErrorCode::SystemIoFailure;
    case SQLITE_CORRUPT: return ErrorCode::DatabaseCorrupt;
    case SQLITE_NOTFOUND: return ErrorCode::NotFound;
    case SQLITE_FULL: return ErrorCode::DiskFull;
    case SQLITE_CANTOPEN: return ErrorCode::CannotOpen;
    case SQLITE_PROTOCOL: return ErrorCode::FileLockingProtocolFailed;
    case SQLITE_SCHEMA: return ErrorCode::SchemaChanged;
    case SQLITE_TOOBIG: return ErrorCode::TooBig;
    case SQLITE_CONSTRAINT: return ErrorCode::ConstraintViolation;
    case SQLITE_MISMATCH: return ErrorCode::TypeMismatch;
    case SQLITE_MISUSE: return ErrorCode::ApiMisuse;
    case SQLITE_NOLFS: return ErrorCode::NoLargeFileSupport;
    case SQLITE_AUTH: return ErrorCode::AuthorizationForStatementDenied;
    case SQLITE_RANGE: return ErrorCode::ParameterOutOfRange;
    case SQLITE_NOTADB: return ErrorCode::NotADatabase;
    default: return ErrorCode::Unknown;
  }
}

/// libsqlite3-sys's Display of `ffi::Error`, which is what
/// `SqliteFailure(_, None)` prints: "Error code {n}: {text}".
std::string failure_display(int extended_code, const std::optional<std::string>& message) {
  if (message) return *message;
  return fmt::format("Error code {}: {}", extended_code, code_to_str(extended_code));
}

/// rusqlite's `error_from_sqlite_code`.
rtk::Error error_from_code(int code, std::optional<std::string> message) {
  return rtk::Error::from_sqlite(SqliteError{code, message, false}, failure_display(code, message));
}

/// rusqlite's `error_msg(db, code)`: the handle's message when the handle is
/// the one that reported `code`, SQLite's text for the code otherwise.
std::optional<std::string> error_msg(sqlite3* db, int code) {
  if (db == nullptr || sqlite3_errcode(db) != code) {
    const char* err_str = sqlite3_errstr(code);
    if (err_str == nullptr) return std::nullopt;
    return std::string(err_str);
  }
  return std::string(sqlite3_errmsg(db));
}

/// rusqlite's `error_from_handle`.
rtk::Error error_from_handle(sqlite3* db, int code) {
  return error_from_code(code, error_msg(db, code));
}

/// rusqlite's `error_with_offset`: a failed prepare whose offset SQLite knows
/// becomes `SqlInputError`, displayed as "{msg} in {sql} at offset {offset}".
rtk::Error error_with_offset(sqlite3* db, int code, std::string_view sql) {
  if (db == nullptr) return error_from_code(code, std::nullopt);
  std::optional<std::string> msg = error_msg(db, code);
  if (primary_code(code) == ErrorCode::Unknown) {
    int offset = sqlite3_error_offset(db);
    if (offset >= 0) {
      std::string message = msg ? *msg : std::string("error");
      return rtk::Error::from_sqlite(SqliteError{code, message, true},
                                     fmt::format("{} in {} at offset {}", message, sql, offset));
    }
  }
  return error_from_code(code, msg);
}

/// rusqlite's `decode_result`.
rtk::Result<rtk::Unit> decode_result(sqlite3* db, int code) {
  if (code == SQLITE_OK) return rtk::Ok();
  return rtk::Err(error_from_handle(db, code));
}

/// rusqlite's `Error::ExecuteReturnedResults`.
rtk::Error execute_returned_results() {
  return rtk::Error::msg("Execute returned results - did you mean to call query?");
}

/// rusqlite's `Error::InvalidParameterCount`.
rtk::Error invalid_parameter_count(uint64_t got, uint64_t needed) {
  return rtk::Error::msg(
      fmt::format("Wrong number of parameters passed to query. Got {}, needed {}", got, needed));
}

/// rusqlite's `Error::NulError`, whose Display is std's NulError's.
rtk::Error nul_error(size_t position) {
  return rtk::Error::msg(fmt::format("nul byte found in provided data at position: {}", position));
}

/// rusqlite's `Error::Empty`.
rtk::Error empty_sql() { return rtk::Error::msg("SQL is empty or comment only"); }

/// rusqlite's `Error::MultipleStatement`.
rtk::Error multiple_statement() { return rtk::Error::msg("Multiple statements provided"); }

/// rusqlite's `Error::InvalidColumnIndex`.
rtk::Error invalid_column_index(size_t index) {
  return rtk::Error::msg(fmt::format("Invalid column index: {}", index));
}

/// rusqlite's `Error::InvalidColumnType`, where `Type`'s Display is the
/// variant's name.
rtk::Error invalid_column_type(const ValueRef& v, size_t column) {
  return rtk::Error::msg(
      fmt::format("Invalid column type {} at index: {}, name: {}", type_name(v.kind), column, v.name));
}

/// rusqlite's `Error::IntegralValueOutOfRange`.
rtk::Error integral_value_out_of_range(size_t column, int64_t value) {
  return rtk::Error::msg(fmt::format("Integer {} out of range at index {}", value, column));
}

/// rusqlite's `Error::Utf8Error`.
rtk::Error utf8_column_error(const Utf8Error& err, size_t column) {
  return rtk::Error::msg(fmt::format("{} at index {}", utf8_error_display(err), column));
}

// ---- Binding ---------------------------------------------------------------

/// rusqlite's `str_for_sqlite`: an empty string is bound with a pointer that
/// lives forever, so it stays an empty TEXT rather than becoming NULL.
struct SqliteText {
  const char* ptr;
  sqlite3_uint64 len;
  sqlite3_destructor_type destructor;
};

SqliteText text_for_sqlite(std::string_view s) {
  if (!s.empty()) {
    return SqliteText{s.data(), static_cast<sqlite3_uint64>(s.size()), SQLITE_TRANSIENT};
  }
  return SqliteText{"", 0, SQLITE_STATIC};
}

/// rusqlite's `Statement::bind_parameter`.
rtk::Result<rtk::Unit> bind_parameter(sqlite3* db, sqlite3_stmt* stmt, size_t ndx, const Value& v) {
  const int index = static_cast<int>(ndx);
  switch (v.kind()) {
    case Value::Kind::Null: return decode_result(db, sqlite3_bind_null(stmt, index));
    case Value::Kind::Integer:
      return decode_result(db, sqlite3_bind_int64(stmt, index, v.as_integer()));
    case Value::Kind::Real:
      return decode_result(db, sqlite3_bind_double(stmt, index, v.as_real()));
    case Value::Kind::Text: {
      SqliteText t = text_for_sqlite(v.bytes());
      return decode_result(
          db, sqlite3_bind_text64(stmt, index, t.ptr, t.len, t.destructor, SQLITE_UTF8));
    }
    case Value::Kind::Blob: {
      const std::string& b = v.bytes();
      if (b.empty()) return decode_result(db, sqlite3_bind_zeroblob64(stmt, index, 0));
      return decode_result(db, sqlite3_bind_blob64(stmt, index, b.data(),
                                                   static_cast<sqlite3_uint64>(b.size()),
                                                   SQLITE_TRANSIENT));
    }
  }
  return rtk::Ok();
}

/// rusqlite's `InnerConnection::prepare`: the statement and the byte offset the
/// input continues at (0 when nothing follows it).
rtk::Result<std::pair<sqlite3_stmt*, size_t>> prepare_raw(sqlite3* db, std::string_view sql) {
  if (sql.size() > static_cast<size_t>(INT_MAX)) {
    return rtk::Err(error_from_code(SQLITE_TOOBIG, std::nullopt));
  }
  const int len = static_cast<int>(sql.size());
  sqlite3_stmt* c_stmt = nullptr;
  const char* c_tail = nullptr;
  int r = sqlite3_prepare_v3(db, sql.data(), len, 0, &c_stmt, &c_tail);
  // If there is an error, *ppStmt is set to NULL.
  if (r != SQLITE_OK) return rtk::Err(error_with_offset(db, r, sql));
  size_t tail = 0;
  if (c_tail != nullptr) {
    const ptrdiff_t n = c_tail - sql.data();
    if (n > 0 && static_cast<size_t>(n) < sql.size()) tail = static_cast<size_t>(n);
  }
  return std::pair<sqlite3_stmt*, size_t>(c_stmt, tail);
}

/// rusqlite's `Connection::prepare_with_flags`: one statement, `Error::Empty`
/// when the input is blank, `Error::MultipleStatement` when another follows.
rtk::Result<sqlite3_stmt*> prepare_single(sqlite3* db, std::string_view sql) {
  std::pair<sqlite3_stmt*, size_t> first = RTK_TRY(prepare_raw(db, sql));
  sqlite3_stmt* stmt = first.first;
  const size_t tail = first.second;
  if (stmt == nullptr) return rtk::Err(empty_sql());
  if (tail != 0) {
    rtk::Result<std::pair<sqlite3_stmt*, size_t>> rest_r = prepare_raw(db, sql.substr(tail));
    if (rest_r.is_err()) {
      sqlite3_finalize(stmt);
      return rtk::Err(std::move(rest_r).error());
    }
    sqlite3_stmt* rest = rest_r.value().first;
    if (rest == nullptr) return stmt;  // Err(Error::Empty) => Ok(stmt)
    sqlite3_finalize(rest);
    sqlite3_finalize(stmt);
    return rtk::Err(multiple_statement());
  }
  return stmt;
}

/// rusqlite's `Rows::reset`.
rtk::Result<rtk::Unit> reset_statement(sqlite3* db, sqlite3_stmt* stmt) {
  const int code = sqlite3_reset(stmt);
  if (code == SQLITE_OK) return rtk::Ok();
  return rtk::Err(error_from_handle(db, code));
}

/// `sqlite3_column_name`, which lives as long as the statement does.
std::string_view column_name(sqlite3_stmt* stmt, size_t idx) {
  const char* name = sqlite3_column_name(stmt, static_cast<int>(idx));
  if (name == nullptr) return std::string_view();
  return std::string_view(name);
}

/// rusqlite's `Statement::value_ref`.
ValueRef value_ref(sqlite3_stmt* stmt, size_t col) {
  ValueRef v;
  const int c = static_cast<int>(col);
  switch (sqlite3_column_type(stmt, c)) {
    case SQLITE_INTEGER:
      v.kind = Value::Kind::Integer;
      v.integer = sqlite3_column_int64(stmt, c);
      break;
    case SQLITE_FLOAT:
      v.kind = Value::Kind::Real;
      v.real = sqlite3_column_double(stmt, c);
      break;
    case SQLITE_TEXT: {
      // Quoting from "Using SQLite" book: To avoid problems, an application
      // should first extract the desired type using a sqlite3_column_xxx()
      // function, and then call the appropriate sqlite3_column_bytes() function.
      const unsigned char* text = sqlite3_column_text(stmt, c);
      const int len = sqlite3_column_bytes(stmt, c);
      v.kind = Value::Kind::Text;
      if (text != nullptr && len > 0) {
        v.bytes = std::string_view(reinterpret_cast<const char*>(text), static_cast<size_t>(len));
      } else if (text != nullptr) {
        v.bytes = std::string_view(reinterpret_cast<const char*>(text), 0);
      }
      break;
    }
    case SQLITE_BLOB: {
      const int len = sqlite3_column_bytes(stmt, c);
      const void* blob = sqlite3_column_blob(stmt, c);
      v.kind = Value::Kind::Blob;
      if (blob != nullptr) {
        v.bytes = std::string_view(static_cast<const char*>(blob), static_cast<size_t>(len));
      }
      break;
    }
    default: v.kind = Value::Kind::Null; break;
  }
  return v;
}

/// rusqlite's `Statement::step`.
rtk::Result<bool> step_statement(sqlite3* db, sqlite3_stmt* stmt) {
  const int code = sqlite3_step(stmt);
  if (code == SQLITE_ROW) return true;
  if (code == SQLITE_DONE) return false;
  return rtk::Err(error_from_handle(db, code));
}

// ---- Pragma SQL ------------------------------------------------------------

/// rusqlite's `is_identifier_start`.
bool is_identifier_start(char32_t c) {
  return (c >= 'A' && c <= 'Z') || c == '_' || (c >= 'a' && c <= 'z') || c > 0x7F;
}

/// rusqlite's `is_identifier_continue`.
bool is_identifier_continue(char32_t c) {
  return c == '$' || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || c == '_' ||
         (c >= 'a' && c <= 'z') || c > 0x7F;
}

/// rusqlite's `is_identifier`.
bool is_identifier(std::string_view s) {
  size_t i = 0;
  bool first = true;
  while (i < s.size()) {
    auto [c, n] = rtk::str::decode_at(s, i);
    if (first) {
      if (!is_identifier_start(c)) return false;
      first = false;
    } else if (!is_identifier_continue(c)) {
      return false;
    }
    i += n;
  }
  return true;
}

/// rusqlite's `Sql::wrap_and_escape`: escape `quote` by doubling it.
void wrap_and_escape(std::string& out, std::string_view s, char quote) {
  out.push_back(quote);
  for (char ch : s) {
    if (ch == quote) out.push_back(ch);
    out.push_back(ch);
  }
  out.push_back(quote);
}

// ---- Busy handler ----------------------------------------------------------

/// The clientdata name rusqlite stores the busy handler under, so a later
/// `busy_timeout` or a second `busy_handler` has SQLite free it.
constexpr const char* BUSY_HANDLER = "sqlite3_busy_handler";

void free_busy_handler(void* p) { delete static_cast<BusyHandler*>(p); }

int busy_handler_trampoline(void* p_arg, int count) {
  // rusqlite's catch_unwind(..).unwrap_or_default(): a panicking handler says
  // no more attempts.
  try {
    return (*static_cast<BusyHandler*>(p_arg))(static_cast<int32_t>(count)) ? 1 : 0;
  } catch (...) {
    return 0;
  }
}

}  // namespace

std::string_view type_name(Value::Kind kind) {
  // impl fmt::Display for Type: `f.pad("Null")` and friends.
  switch (kind) {
    case Value::Kind::Null: return "Null";
    case Value::Kind::Integer: return "Integer";
    case Value::Kind::Real: return "Real";
    case Value::Kind::Text: return "Text";
    case Value::Kind::Blob: return "Blob";
  }
  return "Null";
}

// ── FromSql ─────────────────────────────────────────────────────────────────
//
// A wrong SQL type is `FromSqlError::InvalidType`, which `Row::get` re-spells as
// `InvalidColumnType` with the column's index and name; out-of-range integers
// and invalid UTF-8 keep the values they name.

rtk::Result<int64_t> FromSql<int64_t>::column_result(const ValueRef& v, size_t column) {
  if (v.kind != Value::Kind::Integer) {
    return rtk::Err(invalid_column_type(v, column));
  }
  return v.integer;
}

rtk::Result<int32_t> FromSql<int32_t>::column_result(const ValueRef& v, size_t column) {
  // `let i = i64::column_result(value)?; i.try_into()`
  rtk::Result<int64_t> i = FromSql<int64_t>::column_result(v, column);
  if (i.is_err()) return rtk::Err(std::move(i).error());
  if (i.value() < INT32_MIN || i.value() > INT32_MAX) {
    return rtk::Err(integral_value_out_of_range(column, i.value()));
  }
  return static_cast<int32_t>(i.value());
}

rtk::Result<double> FromSql<double>::column_result(const ValueRef& v, size_t column) {
  (void)column;
  if (v.kind == Value::Kind::Integer) return static_cast<double>(v.integer);
  if (v.kind == Value::Kind::Real) return v.real;
  return rtk::Err(invalid_column_type(v, column));
}

rtk::Result<bool> FromSql<bool>::column_result(const ValueRef& v, size_t column) {
  rtk::Result<int64_t> i = FromSql<int64_t>::column_result(v, column);
  if (i.is_err()) return rtk::Err(std::move(i).error());
  return i.value() != 0;
}

rtk::Result<std::string> FromSql<std::string>::column_result(const ValueRef& v, size_t column) {
  // `value.as_str().map(ToString::to_string)`: TEXT only, and valid UTF-8.
  if (v.kind != Value::Kind::Text) return rtk::Err(invalid_column_type(v, column));
  std::optional<Utf8Error> err = validate_utf8(v.bytes);
  if (err) return rtk::Err(utf8_column_error(*err, column));
  return std::string(v.bytes);
}

rtk::Result<std::vector<uint8_t>> FromSql<std::vector<uint8_t>>::column_result(const ValueRef& v,
                                                                               size_t column) {
  (void)column;
  if (v.kind != Value::Kind::Blob) return rtk::Err(invalid_column_type(v, column));
  return std::vector<uint8_t>(v.bytes.begin(), v.bytes.end());
}

namespace detail {

bool is_query_returned_no_rows(const rtk::Error& err) {
  // `Err(Error::QueryReturnedNoRows)` and nothing else: `query_row` hands the
  // error back unwrapped, so the chain holds that one link.
  const std::vector<ErrorCause>& chain = err.chain();
  return chain.size() == 1 && !chain[0].io && !chain[0].sqlite &&
         chain[0].message == "Query returned no rows";
}

}  // namespace detail

// ── Connection ──────────────────────────────────────────────────────────────

Connection::Connection(Connection&& o) noexcept : db_(o.db_), owns_(o.owns_) {
  o.db_ = nullptr;
  o.owns_ = false;
}

Connection& Connection::operator=(Connection&& o) noexcept {
  if (this != &o) {
    if (owns_ && db_ != nullptr) sqlite3_close(db_);
    db_ = o.db_;
    owns_ = o.owns_;
    o.db_ = nullptr;
    o.owns_ = false;
  }
  return *this;
}

Connection::~Connection() {
  if (owns_ && db_ != nullptr) sqlite3_close(db_);
  db_ = nullptr;
}

rtk::Result<Connection> Connection::open(const rtk::Path& path) {
  return open_with_flags(path, OpenFlags::default_());
}

rtk::Result<Connection> Connection::open_in_memory() {
  return open_with_flags(rtk::Path(":memory:"), OpenFlags::default_());
}

rtk::Result<Connection> Connection::open_with_flags(const rtk::Path& path, OpenFlags flags) {
  // `path_to_cstring`, which on Unix takes the bytes as they are: an embedded
  // NUL is `Error::NulError`.
  const std::string& bytes = path.as_str();
  const size_t nul = bytes.find('\0');
  if (nul != std::string::npos) return rtk::Err(nul_error(nul));
  // Turn on extended result codes before opening the database to have a better
  // diagnostic if a failure happens. The bundled SQLite is past 3.37.0, where
  // SQLITE_OPEN_EXRESCODE does exactly that.
  const bool exrescode = true;
  sqlite3* db = nullptr;
  int r = sqlite3_open_v2(bytes.c_str(), &db, (flags | OpenFlags::kExrescode()).bits(), nullptr);
  if (r != SQLITE_OK) {
    if (db == nullptr) {
      return rtk::Err(error_from_code(r, bytes));
    }
    rtk::Error e = error_from_handle(db, r);
    const SqliteError* sqlite = e.sqlite();
    if (sqlite != nullptr && !sqlite->sql_input_error && sqlite->message &&
        primary_code(sqlite->extended_code) == ErrorCode::CannotOpen) {
      // `err!(r, "{msg}: {}", c_path.to_string_lossy())`
      std::string message = fmt::format("{}: {}", *sqlite->message, bytes);
      e = rtk::Error::from_sqlite(SqliteError{r, message, false}, message);
    }
    sqlite3_close(db);
    return rtk::Err(std::move(e));
  }
  // attempt to turn on extended results code; don't fail if we can't.
  if (!exrescode) sqlite3_extended_result_codes(db, 1);
  r = sqlite3_busy_timeout(db, 5000);
  if (r != SQLITE_OK) {
    rtk::Error e = error_from_handle(db, r);
    sqlite3_close(db);
    return rtk::Err(std::move(e));
  }
  Connection conn;
  conn.owns_ = true;
  conn.db_ = db;
  return conn;
}

rtk::Result<size_t> Connection::execute(std::string_view sql, const Params& params) const {
  rtk::Result<Statement> stmt = prepare(sql);
  if (stmt.is_err()) return rtk::Err(std::move(stmt).error());
  return stmt.value().execute(params);
}

rtk::Result<rtk::Unit> Connection::execute_batch(std::string_view sql) const {
  std::string_view rest = sql;
  while (!rest.empty()) {
    std::pair<sqlite3_stmt*, size_t> prepared = RTK_TRY(prepare_raw(db_, rest));
    const size_t tail = prepared.second;
    sqlite3_stmt* stmt = prepared.first;
    if (stmt != nullptr) {
      // Some PRAGMA may return rows, which rusqlite steps past without looking.
      rtk::Result<bool> stepped = step_statement(db_, stmt);
      sqlite3_finalize(stmt);
      if (stepped.is_err()) return rtk::Err(std::move(stepped).error());
    }
    if (tail == 0 || tail >= rest.size()) break;
    rest = rest.substr(tail);
  }
  return rtk::Ok();
}

rtk::Result<Statement> Connection::prepare(std::string_view sql) const {
  sqlite3_stmt* stmt = RTK_TRY(prepare_single(db_, sql));
  return Statement(stmt, const_cast<Connection*>(this));
}

rtk::Result<rtk::Unit> Connection::pragma_update(std::optional<std::string_view> schema_name,
                                                 std::string_view pragma_name,
                                                 const Value& value) const {
  // rusqlite's `Sql`: PRAGMA, schema name, pragma name, `=`, value, each escaped
  // its way. `extra_check` is off, so the name is taken when it is an
  // identifier, and `SQLITE_MISUSE` says so otherwise.
  if (pragma_name.empty() || !is_identifier(pragma_name)) {
    return rtk::Err(error_from_code(SQLITE_MISUSE,
                                    fmt::format("Invalid pragma \"{}\"", pragma_name)));
  }
  std::string sql = "PRAGMA ";
  if (schema_name) {
    if (is_identifier(*schema_name)) {
      sql += *schema_name;
    } else {
      wrap_and_escape(sql, *schema_name, '"');
    }
    sql += ".";
  }
  sql += pragma_name;
  sql += "=";
  switch (value.kind()) {
    case Value::Kind::Integer: sql += std::to_string(value.as_integer()); break;
    case Value::Kind::Real: sql += rtk::str::display_f64(value.as_real()); break;
    case Value::Kind::Text: wrap_and_escape(sql, value.bytes(), '\''); break;
    default:
      return rtk::Err(error_from_code(SQLITE_MISUSE,
                                      fmt::format("Unsupported value \"{}\"", type_name(value.kind()))));
  }
  return execute_batch(sql);
}

std::optional<std::string> Connection::path() const {
  const char* name = sqlite3_db_filename(db_, "main");
  // `CStr::from_ptr(name).to_str().ok()`: a name that is not UTF-8 is not
  // reported.
  if (name == nullptr) return std::nullopt;
  std::string_view s(name);
  if (validate_utf8(s)) return std::nullopt;
  return std::string(s);
}

rtk::Result<bool> Connection::is_readonly(std::string_view db_name) const {
  const std::string name(db_name);
  const int r = sqlite3_db_readonly(db_, name.c_str());
  if (r == 0) return false;
  if (r == 1) return true;
  if (r == -1) {
    return rtk::Err(error_from_code(
        SQLITE_MISUSE, fmt::format("{} is not the name of a database", rtk::str::debug(name))));
  }
  return rtk::Err(error_from_code(r, "Unexpected result"));
}

rtk::Result<rtk::Unit> Connection::busy_timeout(Duration d) const {
  // `timeout.as_secs().checked_mul(1000).and_then(..).and_then(try_into)`
  // `.expect("too big")`.
  const uint64_t ms = d.as_secs() * 1000 + d.subsec_millis();
  if (ms > static_cast<uint64_t>(INT_MAX)) rtk::panic("too big");
  rtk::Result<rtk::Unit> res = decode_result(db_, sqlite3_busy_timeout(db_, static_cast<int>(ms)));
  if (res.is_ok()) {
    // rusqlite sets clientdata(c"sqlite3_busy_handler", None, ..) so SQLite
    // frees the handler a previous `busy_handler` installed.
    sqlite3_set_clientdata(db_, BUSY_HANDLER, nullptr, nullptr);
  }
  return res;
}

rtk::Result<rtk::Unit> Connection::busy_handler(std::optional<BusyHandler> handler) {
  BusyHandler* ptr = handler ? new BusyHandler(std::move(*handler)) : nullptr;
  // set_clientdata calls `preset` first and frees the previous data after, so
  // SQLite never holds a dangling pointer to it.
  rtk::Result<rtk::Unit> preset = decode_result(
      db_, sqlite3_busy_handler(db_, ptr != nullptr ? busy_handler_trampoline : nullptr, ptr));
  if (preset.is_err()) {
    delete ptr;
    return preset;
  }
  rtk::Result<rtk::Unit> res = decode_result(
      db_, sqlite3_set_clientdata(db_, BUSY_HANDLER, ptr, ptr != nullptr ? free_busy_handler : nullptr));
  if (res.is_err()) {
    sqlite3_busy_handler(db_, nullptr, nullptr);
    return res;
  }
  return rtk::Ok();
}

rtk::Result<Transaction> Connection::unchecked_transaction() const {
  return Transaction::new_unchecked(*this, TransactionBehavior::Deferred);
}

bool Connection::is_autocommit() const { return sqlite3_get_autocommit(db_) != 0; }

// ── Statement ───────────────────────────────────────────────────────────────

Statement::Statement(Statement&& o) noexcept : stmt_(o.stmt_), conn_(o.conn_) {
  o.stmt_ = nullptr;
  o.conn_ = nullptr;
}

Statement& Statement::operator=(Statement&& o) noexcept {
  if (this != &o) {
    if (stmt_ != nullptr) sqlite3_finalize(stmt_);
    stmt_ = o.stmt_;
    conn_ = o.conn_;
    o.stmt_ = nullptr;
    o.conn_ = nullptr;
  }
  return *this;
}

Statement::~Statement() {
  if (stmt_ != nullptr) sqlite3_finalize(stmt_);
  stmt_ = nullptr;
}

rtk::Result<size_t> Statement::execute(const Params& params) {
  RTK_TRY_VOID(bind(params));
  // check_update() is a no-op without rusqlite's `extra_check` feature.
  const int r = sqlite3_step(stmt_);
  const int rr = sqlite3_reset(stmt_);
  if (r == SQLITE_DONE) {
    if (rr == SQLITE_OK) return static_cast<size_t>(sqlite3_changes64(conn_->handle()));
    return rtk::Err(error_from_handle(conn_->handle(), rr));
  }
  if (r == SQLITE_ROW) return rtk::Err(execute_returned_results());
  return rtk::Err(error_from_handle(conn_->handle(), r));
}

rtk::Result<rtk::Unit> Statement::bind(const Params& params) {
  const int expected_raw = sqlite3_bind_parameter_count(stmt_);
  const uint64_t expected = expected_raw > 0 ? static_cast<uint64_t>(expected_raw) : 0;
  uint64_t index = 0;
  for (const Value& p : params) {
    index += 1;  // The leftmost SQL parameter has an index of 1.
    if (index > expected) break;
    RTK_TRY_VOID(bind_parameter(conn_->handle(), stmt_, static_cast<size_t>(index), p));
  }
  if (index == expected) return rtk::Ok();
  return rtk::Err(invalid_parameter_count(index, expected));
}

rtk::Result<std::optional<Row>> Statement::step() {
  rtk::Result<bool> stepped = step_statement(conn_->handle(), stmt_);
  if (stepped.is_err()) return rtk::Err(std::move(stepped).error());
  if (!stepped.value()) return std::optional<Row>{};
  return std::optional<Row>(Row(stmt_, conn_));
}

rtk::Error Statement::no_rows_error() { return rtk::Error::msg("Query returned no rows"); }

rtk::Result<Rows> Statement::query(const Params& params) {
  RTK_TRY_VOID(bind(params));
  return Rows(stmt_, conn_);
}

size_t Statement::column_count() const {
  return static_cast<size_t>(sqlite3_column_count(stmt_));
}

// ── Row / Rows ──────────────────────────────────────────────────────────────

rtk::Result<ValueRef> Row::get_ref(size_t index) const {
  if (index >= column_count()) return rtk::Err(invalid_column_index(index));
  ValueRef v = value_ref(stmt_, index);
  v.name = column_name(stmt_, index);
  return v;
}

size_t Row::column_count() const {
  if (stmt_ == nullptr) return 0;
  return static_cast<size_t>(sqlite3_column_count(stmt_));
}

rtk::Result<std::optional<Row>> Rows::next() {
  if (stmt_ == nullptr) return std::optional<Row>{};
  rtk::Result<bool> stepped = step_statement(conn_->handle(), stmt_);
  if (stepped.is_err()) {
    // prevents infinite loop on error
    (void)reset_statement(conn_->handle(), stmt_);
    stmt_ = nullptr;
    return rtk::Err(std::move(stepped).error());
  }
  if (stepped.value()) return std::optional<Row>(Row(stmt_, conn_));
  sqlite3_stmt* done = stmt_;
  stmt_ = nullptr;
  rtk::Result<rtk::Unit> reset = reset_statement(conn_->handle(), done);
  if (reset.is_err()) return rtk::Err(std::move(reset).error());
  return std::optional<Row>{};
}

// ── Transaction ─────────────────────────────────────────────────────────────

rtk::Result<Transaction> Transaction::new_unchecked(const Connection& conn,
                                                    TransactionBehavior behavior) {
  std::string_view query;
  switch (behavior) {
    case TransactionBehavior::Deferred: query = "BEGIN DEFERRED"; break;
    case TransactionBehavior::Immediate: query = "BEGIN IMMEDIATE"; break;
    case TransactionBehavior::Exclusive: query = "BEGIN EXCLUSIVE"; break;
  }
  RTK_TRY_VOID(conn.execute_batch(query));
  return Transaction::from_handle(conn.handle());
}

Transaction::Transaction(Transaction&& o) noexcept : Connection(std::move(o)), finished_(o.finished_) {
  // The moved-from transaction owns nothing more to finish.
  o.finished_ = true;
  o.db_ = nullptr;
}

Transaction& Transaction::operator=(Transaction&& o) noexcept {
  if (this != &o) {
    finish_();
    Connection::operator=(std::move(o));
    finished_ = o.finished_;
    o.finished_ = true;
  }
  return *this;
}

Transaction::~Transaction() { finish_(); }

void Transaction::finish_() {
  if (finished_) return;
  finished_ = true;
  // rusqlite's `finish_`: nothing to do once the transaction is over.
  if (is_autocommit()) return;
  (void)execute_batch("ROLLBACK");
}

rtk::Result<rtk::Unit> Transaction::commit() {
  // rusqlite's `commit` consumes the transaction; a failed COMMIT leaves the
  // rollback to `finish_`, as Drop does there.
  rtk::Result<rtk::Unit> r = execute_batch("COMMIT");
  if (r.is_ok()) finished_ = true;
  return r;
}

rtk::Result<rtk::Unit> Transaction::rollback() {
  rtk::Result<rtk::Unit> r = execute_batch("ROLLBACK");
  if (r.is_ok()) finished_ = true;
  return r;
}

// ── db.rs: the databases ────────────────────────────────────────────────────

namespace {

/// `file:…?immutable=1` build helper: the bytes of a path with the URI's
/// reserved characters percent-encoded.
std::string escape_uri_path(const std::string& slashed) {
  std::string uri(slashed.starts_with("//") ? "file://" : "file:");
  for (unsigned char byte : slashed) {
    switch (byte) {
      case '/':
      case ':':
      case '-':
      case '_':
      case '.':
      case '~': uri.push_back(static_cast<char>(byte)); break;
      default:
        if ((byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z')) {
          uri.push_back(static_cast<char>(byte));
        } else {
          uri += fmt::format("%{:02X}", byte);
        }
        break;
    }
  }
  return uri;
}

/// `PermissionsExt::mode()`: `st_mode & 0o7777`, which is what a
/// `std::fs::Permissions` carries. `fs::Metadata::mode` is the raw `st_mode`.
constexpr uint32_t permissions_mode(uint32_t st_mode) { return st_mode & 07777; }

/// `meta.permissions().mode() & needed == needed` (`#[cfg(unix)] owner_can`).
bool owner_can(const rtk::fs::Metadata& meta, uint32_t needed) {
  return (permissions_mode(meta.mode) & needed) == needed;
}

/// Whether `msg` is SQLite's wording for a table or column the database lacks:
/// "no such table/column" for a SELECT or DELETE, "has no column named" for an
/// INSERT's column list.
bool names_missing_object(std::string_view msg) {
  return rtk::str::contains(msg, "no such table") || rtk::str::contains(msg, "no such column") ||
         rtk::str::contains(msg, "has no column named");
}

}  // namespace

// ── DbKind ──────────────────────────────────────────────────────────────────

std::optional<DbKind> from_application_id(int32_t application_id) {
  // `KINDS.iter().map(|info| info.kind).find(|kind| kind.application_id() == id)`
  for (const detail::KindInfo& entry : detail::KINDS) {
    if (rtk::core::db::application_id(entry.kind) == application_id) return entry.kind;
  }
  return std::nullopt;
}

const detail::KindInfo& info(DbKind self) {
  // `KINDS[self as usize - 1]`: a kind with no entry is a panic, not a bad read.
  const size_t index = static_cast<size_t>(static_cast<int32_t>(self)) - 1;
  if (index >= detail::KINDS.size()) rtk::panic("KINDS must list every DbKind once, in order");
  return detail::KINDS[index];
}

namespace {

// The Rust file's `const _: () = { … }` block after KINDS, which has no
// constant form over a `std::vector`: every kind is listed once, in order, and
// `DbKind::Next` is still within a byte. It runs before `main`.
[[maybe_unused]] const bool KINDS_ARE_IN_ORDER = [] {
  for (size_t i = 0; i < detail::KINDS.size(); ++i) {
    if (static_cast<size_t>(static_cast<int32_t>(detail::KINDS[i].kind)) != i + 1) {
      rtk::panic("KINDS must list every DbKind once, in order");
    }
  }
  if (detail::KINDS.size() != static_cast<size_t>(DbKind::Next) - 1) {
    rtk::panic("KINDS must list every DbKind once, in order");
  }
  if (static_cast<size_t>(DbKind::Next) > 256) rtk::panic("a kind is one byte");
  return true;
}();

}  // namespace

// ── Errors in a chain ───────────────────────────────────────────────────────

namespace detail {

/// Whether SQLite gave `code` for a failure in `err`'s chain.
bool sqlite_reported(const rtk::Error& err, ErrorCode code) {
  // `chain().any(|cause| cause.downcast_ref::<rusqlite::Error>()
  //                    .and_then(Error::sqlite_error_code) == Some(code))`
  for (const ErrorCause& cause : err.chain()) {
    if (cause.sqlite && primary_code(cause.sqlite->extended_code) == code) return true;
  }
  return false;
}

/// What SQLite said, or the innermost cause of a failure that did not come
/// from it.
std::string cause(const rtk::Error& err) {
  for (const ErrorCause& c : err.chain()) {
    if (c.sqlite) return c.message;
  }
  return err.root_cause().message;
}

}  // namespace detail

std::optional<std::string_view> missing_object(const rtk::Error& err) {
  for (const ErrorCause& c : err.chain()) {
    if (!c.sqlite || !c.sqlite->message) continue;
    if (names_missing_object(*c.sqlite->message)) return std::string_view(*c.sqlite->message);
  }
  return std::nullopt;
}

std::optional<std::string_view> missing_table(const rtk::Error& err) {
  std::optional<std::string_view> msg = missing_object(err);
  if (msg && rtk::str::contains(*msg, "no such table")) return msg;
  return std::nullopt;
}

// ── Files and their modes ───────────────────────────────────────────────────

namespace detail {

/// `immutable_uri`: the `file:` URI of `path` with `immutable=1`.
std::string immutable_uri(const rtk::Path& path) {
  // `path.as_os_str().as_encoded_bytes()`, with the Windows branch dropped.
  std::string slashed = path.as_str();
  // A path that starts with two slashes needs the empty authority: SQLite
  // takes what follows `file://` for a host.
  std::string uri = escape_uri_path(slashed);
  uri += "?immutable=1";
  return uri;
}

/// `on_read_only_filesystem`: whether `path` is on a filesystem that refuses
/// writes to everyone. A file only this process cannot write may be changing,
/// which an immutable read must not meet.
bool on_read_only_filesystem(const rtk::Path& path) {
  rtk::fs::OpenOptions opts;
  opts.write = true;
  rtk::Result<rtk::fs::File> opened = opts.open(path);
  if (opened.is_ok()) return false;
  const IoError* io = opened.error().io();
  return io != nullptr && io->kind == IoErrorKind::ReadOnlyFilesystem;
}

/// `log_holds_data`: whether the `-wal` or the rollback `-journal` next to the
/// file holds pages an immutable read would miss.
bool log_holds_data(const rtk::Path& db_path) {
  rtk::Result<rtk::Path> resolved_r = rtk::fs::canonicalize(db_path);
  rtk::PathBuf resolved = resolved_r.is_ok() ? resolved_r.value() : rtk::PathBuf(db_path);
  for (std::string_view suffix : {"-wal", "-journal"}) {
    rtk::Result<rtk::fs::Metadata> meta = rtk::fs::metadata(sibling(resolved, suffix));
    if (meta.is_ok() && meta.value().len > 0) return true;
  }
  return false;
}

/// `sibling`: SQLite appends `-wal`/`-shm`/`-journal` to the whole filename, so
/// these are siblings rather than extension swaps. Concatenate on the name, not
/// `PathBuf::push`, which would append a component and silently target
/// `history.db/-wal`.
rtk::PathBuf sibling(const rtk::Path& db_path, std::string_view suffix) {
  std::string name = db_path.as_str();
  name += suffix;
  return rtk::PathBuf(name);
}

/// `should_reopen`: a read-only connection is worth replacing only when the
/// file can be written.
bool should_reopen(bool connection_readonly, const std::function<bool()>& file_writable) {
  return connection_readonly && file_writable();
}

/// `writable`: whether this process can write to `path`, found by opening it
/// for writing (nothing is created, truncated or written).
bool writable(const rtk::Path& path) {
  rtk::fs::OpenOptions opts;
  opts.write = true;
  rtk::Result<rtk::fs::File> opened = opts.open(path);
  return opened.is_ok();
}

/// `restrict_sidecars`: SQLite puts the sidecars next to the file a symlink
/// resolves to, not next to the link.
void restrict_sidecars(const rtk::Path& db_path) {
  rtk::Result<rtk::Path> resolved_r = rtk::fs::canonicalize(db_path);
  rtk::PathBuf resolved = resolved_r.is_ok() ? resolved_r.value() : rtk::PathBuf(db_path);
  for (const rtk::PathBuf& sidecar : db_sidecars(resolved)) {
    rtk::core::utils::restrict_file(sidecar);
  }
}

}  // namespace detail

std::vector<rtk::PathBuf> db_sidecars(const rtk::Path& db_path) {
  std::vector<rtk::PathBuf> out;
  for (std::string_view suffix : {"-wal", "-shm"}) out.push_back(detail::sibling(db_path, suffix));
  return out;
}

// ── Opening ─────────────────────────────────────────────────────────────────

namespace detail {

/// `open_db`: `Connection::open_with_flags(path, flags)` with the failure
/// contextualised. rusqlite gives every connection a 5000 ms busy timeout when
/// it opens it, so the first read waits for a lock another connection holds.
rtk::Result<Connection> open_db(const rtk::Path& path, OpenFlags flags, std::string_view label) {
  return Connection::open_with_flags(path, flags).with_context([&] {
    return fmt::format("Failed to open {} DB: {}", label, path.display());
  });
}

/// `private_dir`: the directory of `path`, created if needed and owner-only. It
/// is cheap when the directory is already right (its chmod is a no-op past the
/// first call, see `utils::set_owner_only`).
rtk::Result<rtk::Unit> private_dir(const rtk::Path& path, std::string_view label) {
  if (std::optional<rtk::Path> parent = path.parent()) {
    RTK_TRY_VOID(rtk::core::utils::create_private_dir(*parent).with_context([&] {
      return fmt::format("Failed to create the {} DB directory: {}", label, parent->display());
    }));
  }
  return rtk::Ok();
}

/// `pre_create`: creates the file private (`0600`) when there is none. The
/// creation is exclusive, so a file that appears in the meantime is not ours to
/// chmod: it is left to `claim`, which reads it first, and so is its directory.
rtk::Result<rtk::Unit> pre_create(const rtk::Path& path, std::string_view label) {
  auto attempt = [&]() -> rtk::Result<rtk::Unit> {
    rtk::fs::OpenOptions opts;
    opts.write = true;
    opts.create_new = true;
    rtk::Result<rtk::fs::File> opened = rtk::core::utils::open_private(opts, path);
    if (opened.is_ok()) return rtk::Ok();
    const IoError* io = opened.error().io();
    // Err(e) if e.kind() == ErrorKind::AlreadyExists => Ok(())
    if (io != nullptr && io->kind == IoErrorKind::AlreadyExists) return rtk::Ok();
    return rtk::Err(std::move(opened).error());
  };
  rtk::Result<rtk::Unit> outcome = attempt();
  if (outcome.is_err()) {
    const IoError* io = outcome.error().io();
    // The directory is missing: prepare it, which says why when it cannot be,
    // and try again. Any other failure is reported as it is.
    if (io != nullptr && io->kind == IoErrorKind::NotFound) {
      RTK_TRY_VOID(private_dir(path, label));
      outcome = attempt();
    }
  }
  if (outcome.is_err()) {
    return rtk::Err(std::move(outcome).error().context(
        fmt::format("Failed to pre-create private {} DB file: {}", label, path.display())));
  }
  return rtk::Ok();
}

/// `unlock`: after a failed create, open or first read, gives the owner back a
/// directory or a file they cannot use (a restored backup, a `chmod`), and says
/// what it replaced. The failure may have another cause. A directory or a file
/// its owner can use is left alone.
rtk::Result<Unlocked> unlock(const rtk::Path& path, std::string_view label) {
  Unlocked unlocked;
  if (std::optional<rtk::Path> parent = path.parent()) {
    rtk::Result<rtk::fs::Metadata> meta_r = rtk::fs::metadata(*parent);
    if (meta_r.is_ok() && meta_r.value().is_dir() && !owner_can(meta_r.value(), 0700)) {
      RTK_TRY_VOID(private_dir(path, label));
      unlocked.dir = permissions_mode(meta_r.value().mode);
    }
  }
  rtk::Result<rtk::fs::Metadata> meta_r = rtk::fs::metadata(path);
  if (meta_r.is_ok() && meta_r.value().is_file() && !owner_can(meta_r.value(), 0600)) {
    rtk::core::utils::restrict_file(path);
    unlocked.file = permissions_mode(meta_r.value().mode);
  }
  return unlocked;
}

void Unlocked::restore(const rtk::Path& path) const {
  // The file goes first: its directory may not let it be reached afterwards.
  if (file) (void)rtk::fs::set_permissions(path, *file);
  if (dir) {
    if (std::optional<rtk::Path> parent = path.parent()) {
      (void)rtk::fs::set_permissions(*parent, *dir);
    }
  }
}

/// `read_identity`: the file's `application_id` and `user_version`, in one
/// query.
rtk::Result<std::pair<int32_t, int64_t>> read_identity(const Connection& conn,
                                                       std::string_view label) {
  return conn
      .query_row(
          "SELECT application_id, user_version FROM pragma_application_id, pragma_user_version",
          Params{},
          [](const Row& row) -> rtk::Result<std::pair<int32_t, int64_t>> {
            int32_t tag = RTK_TRY(row.get<int32_t>(0));
            int64_t stamp = RTK_TRY(row.get<int64_t>(1));
            return std::pair<int32_t, int64_t>(tag, stamp);
          })
      .with_context([&] { return fmt::format("Failed to read the {} DB version", label); });
}

/// `check_owner`: refuses a file that is another database's — tagged with a
/// different `application_id`, or untagged with a stamp only a database that
/// tags nothing could have written. The error says whose file it is and where
/// to point this database instead.
rtk::Result<rtk::Unit> check_owner(const Connection& conn, DbKind kind, bool owns_untagged_stamps,
                                   int32_t tag, int64_t stamp) {
  const int32_t own = application_id(kind);
  if (tag == own || (tag == 0 && (owns_untagged_stamps || stamp == 0))) {
    return rtk::Ok();
  }
  std::optional<std::string> db_file = conn.path();
  std::string path = (db_file && !db_file->empty()) ? *db_file : std::string("this file");
  const std::string label(info(kind).label);
  std::string whose;
  if (std::optional<DbKind> other = from_application_id(tag)) {
    whose = fmt::format("is the rtk {} database, not the {} one", info(*other).label, label);
  } else if (is_rtk_id(tag)) {
    whose = fmt::format("is a newer rtk database, not the {} one", label);
  } else if (tag == 0) {
    whose = fmt::format(
        "is not the {} database (it is an older rtk database or another application's file)", label);
  } else {
    whose = "belongs to another application";
  }
  return rtk::Err(rtk::Error::msg(fmt::format("{} {}; set {} to another file", path, whose,
                                              info(kind).path_settings)));
}

/// `open_immutable`: a read-only connection that asks SQLite to trust the file
/// not to change — it takes no lock and needs no `-shm`, and reads the file
/// without any `-wal`. The tag and the stamp are read with it.
rtk::Result<OpenedRaw> open_immutable(const rtk::Path& path, std::string_view label) {
  Connection conn = RTK_TRY(open_db(
      rtk::Path(immutable_uri(path)),
      OpenFlags::kReadOnly() | OpenFlags::kUri() | OpenFlags::kNoMutex(), label));
  Identity identity = RTK_TRY(read_identity(conn, label));
  return OpenedRaw(std::move(conn), identity);
}

/// `peek`: the file read without its sidecars, or None when it cannot be read
/// that way. A file that is not a database or not this one is refused.
rtk::Result<std::optional<OpenedRaw>> peek(const rtk::Path& path, DbKind kind,
                                           bool owns_untagged_stamps, std::string_view label) {
  rtk::Result<OpenedRaw> opened = open_immutable(path, label);
  if (opened.is_ok()) {
    OpenedRaw raw = std::move(opened).value();
    RTK_TRY_VOID(check_owner(std::get<0>(raw), kind, owns_untagged_stamps, std::get<0>(std::get<1>(raw)),
                             std::get<1>(std::get<1>(raw))));
    return std::optional<OpenedRaw>(std::move(raw));
  }
  // Err(e) if sqlite_reported(&e, ErrorCode::NotADatabase) => Err(e)
  if (sqlite_reported(opened.error(), ErrorCode::NotADatabase)) {
    return rtk::Err(std::move(opened).error());
  }
  return std::optional<OpenedRaw>{};
}

/// `open_and_read`: creates the file when there is none, opens it and reads its
/// tag and stamp.
rtk::Result<OpenedRaw> open_and_read(const rtk::Path& path, std::string_view label) {
  RTK_TRY_VOID(pre_create(path, label));
  Connection conn = RTK_TRY(open_db(path, OpenFlags::default_(), label));
  Identity identity = RTK_TRY(read_identity(conn, label));
  return OpenedRaw(std::move(conn), identity);
}

/// `open_existing_and_read`: opens the file if it is there and reads its tag
/// and stamp.
rtk::Result<std::optional<OpenedRaw>> open_existing_and_read(const rtk::Path& path, OpenFlags flags,
                                                             std::string_view label) {
  rtk::Result<Connection> opened = open_db(path, flags, label);
  if (opened.is_err()) {
    // A file that vanished first, or that cannot be seen at all, is not there.
    if (!path.exists()) return std::optional<OpenedRaw>{};
    return rtk::Err(std::move(opened).error());
  }
  Connection conn = std::move(opened).value();
  Identity identity = RTK_TRY(read_identity(conn, label));
  return std::optional<OpenedRaw>(OpenedRaw(std::move(conn), identity));
}

}  // namespace detail

// ── add_column_if_missing / column_exists ───────────────────────────────────

rtk::Result<rtk::Unit> add_column_if_missing(const Connection& conn, std::string_view table,
                                             std::string_view column, std::string_view decl) {
  bool present = RTK_TRY(column_exists(conn, table, column));
  if (!present) {
    RTK_TRY_VOID(conn
                     .execute(fmt::format("ALTER TABLE {} ADD COLUMN {} {}", table, column, decl),
                              Params{})
                     .with_context([&] {
                       return fmt::format("Failed to add column {}.{}", table, column);
                     }));
  }
  return rtk::Ok();
}

rtk::Result<bool> column_exists(const Connection& conn, std::string_view table,
                                std::string_view column) {
  // Column names compare case-insensitively, as SQLite compares them.
  return conn
      .query_row(
          "SELECT EXISTS(SELECT 1 FROM pragma_table_info(?1) WHERE name = ?2 COLLATE NOCASE)",
          params(table, column), [](const Row& row) { return row.get<bool>(0); })
      .with_context([&] { return fmt::format("Failed to inspect columns of {}", table); });
}

// ── cfg(test) ───────────────────────────────────────────────────────────────

#ifdef RTK_TEST

bool schema_object_exists(const Connection& conn, std::string_view kind, std::string_view name) {
  return conn
      .query_row("SELECT EXISTS(SELECT 1 FROM sqlite_master WHERE type = ?1 AND name = ?2)",
                 params(kind, name), [](const Row& row) { return row.get<bool>(0); })
      .expect("sqlite_master should be readable");
}

bool table_exists(const Connection& conn, std::string_view name) {
  return schema_object_exists(conn, "table", name);
}

namespace testing {

bool signal_and_retry(int32_t attempts) {
  // (In Rust this finds the waiting thread's flag in a process-wide
  // `LazyLock<Mutex<HashMap<ThreadId, Arc<AtomicBool>>>>`; here each `Waiter`
  // owns its own flag, which is the same thing without the map, and its busy
  // handler sets it before calling this.)
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  return attempts < 6000;
}

detail::Identity identity(const Connection& conn) {
  return detail::read_identity(conn, "test").expect("identity should be readable");
}

int64_t user_version(const Connection& conn) { return identity(conn).second; }

int32_t application_id(const Connection& conn) { return identity(conn).first; }

uint32_t mode_bits(const rtk::Path& path) {
  rtk::fs::Metadata meta = rtk::fs::metadata(path).expect("path should exist");
  return meta.mode & 0777;
}

void chmod(const rtk::Path& path, uint32_t mode) {
  rtk::fs::set_permissions(path, mode).expect("chmod should succeed");
}

rtk::Result<rtk::Unit> failing_step(const Connection& conn) {
  (void)conn;
  RTK_BAIL("step failed");
}

void enable_wal(const Connection& conn) {
  std::string mode = conn.query_row("PRAGMA journal_mode=WAL", Params{},
                                    [](const Row& row) { return row.get<std::string>(0); })
                         .expect("journal mode should be settable");
  if (mode != "wal") {
    // `assert_eq!(mode, "wal", "these tests need WAL's concurrent readers")`
    rtk::panic(fmt::format(
        "assertion `left == right` failed: these tests need WAL's concurrent readers\n  left: "
        "{}\n right: \"wal\"",
        rtk::str::debug(mode)));
  }
}

}  // namespace testing

#endif  // RTK_TEST

}  // namespace rtk::core::db
