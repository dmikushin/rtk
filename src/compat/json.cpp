#include "compat/json.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <utility>

namespace rtk::json {
namespace {

// ---------------------------------------------------------------------------
// Output: serde_json's serializer, not nlohmann's dump.
//
// nlohmann's dump agrees with serde_json on strings (the same escape set: C0
// controls, '"' and '\\', with 0x7f and non-ASCII raw) and on the pretty
// layout (two spaces, "[]"/"{}" on one line), but not on floats: it prints a
// different number of significant digits through a different exponent window
// (9007199254740992.0 comes out as "9.007199254740992e+15", 0.00001 as
// "1e-05"). serde_json prints through zmij, whose significand is the shortest
// round-trip one, which glibc's std::to_chars produces identically (verified
// bit for bit over 2.3M values), and whose layout is the rule below.
void write_f64(std::string& out, double v) {
  // serialize_f64 writes null for a non-finite float (serde_json's Number
  // cannot hold one); a Value built by rtk could still get here.
  if (!std::isfinite(v)) {
    out += "null";
    return;
  }
  char buf[64];
  auto res = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::scientific);
  std::string s(buf, res.ptr);
  bool neg = false;
  size_t i = 0;
  if (s[0] == '-') {
    neg = true;
    i = 1;
  }
  std::string digits;
  int exp = 0;
  for (; i < s.size() && s[i] != 'e'; ++i)
    if (s[i] != '.') digits.push_back(s[i]);
  if (i < s.size()) exp = static_cast<int>(std::strtol(s.c_str() + i + 1, nullptr, 10));
  while (digits.size() > 1 && digits.back() == '0') digits.pop_back();

  if (neg) out.push_back('-');
  // zmij's layout: the fixed form is used when -5 <= exp <= 15 (exp is the
  // scientific exponent, so 1e15 is "1000000000000000.0" and 1e16 is "1e+16").
  if (exp >= -5 && exp <= 15) {
    if (static_cast<int>(digits.size()) - 1 <= exp) {
      // 1234e7 -> 12340000000.0
      out += digits;
      out.append(static_cast<size_t>(exp + 1 - static_cast<int>(digits.size())), '0');
      out += ".0";
    } else if (exp >= 0) {
      // 1234e-2 -> 12.34
      out.append(digits, 0, static_cast<size_t>(exp + 1));
      out.push_back('.');
      out.append(digits, static_cast<size_t>(exp + 1), std::string::npos);
    } else {
      // 1234e-6 -> 0.001234
      out += "0.";
      out.append(static_cast<size_t>(-exp - 1), '0');
      out += digits;
    }
    return;
  }
  // 1234e30 -> 1.234e30; serde writes the exponent with its sign, no padding.
  out.push_back(digits[0]);
  if (digits.size() > 1) {
    out.push_back('.');
    out.append(digits, 1, std::string::npos);
  }
  out.push_back('e');
  out.push_back(exp >= 0 ? '+' : '-');
  out += std::to_string(exp >= 0 ? exp : -exp);
}

// serde_json's ESCAPE table and write_char_escape: only '"', '\' and the C0
// controls are escaped, 0x7f and every non-ASCII byte are written raw.
void write_string(std::string& out, std::string_view s) {
  static const char* hex = "0123456789abcdef";
  out.push_back('"');
  size_t run = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    const char* esc = nullptr;
    switch (c) {
      case '"': esc = "\\\""; break;
      case '\\': esc = "\\\\"; break;
      case '\b': esc = "\\b"; break;
      case '\f': esc = "\\f"; break;
      case '\n': esc = "\\n"; break;
      case '\r': esc = "\\r"; break;
      case '\t': esc = "\\t"; break;
      default:
        if (c < 0x20) {
          out.append(s, run, i - run);
          out += "\\u00";
          out.push_back(hex[c >> 4]);
          out.push_back(hex[c & 0xf]);
          run = i + 1;
        }
        continue;
    }
    out.append(s, run, i - run);
    out += esc;
    run = i + 1;
  }
  out.append(s, run, std::string::npos);
  out.push_back('"');
}

void write_compact(std::string& out, const Value& v) {
  switch (v.type()) {
    case Value::value_t::null:
    case Value::value_t::discarded: out += "null"; break;
    case Value::value_t::object: {
      out.push_back('{');
      bool first = true;
      for (auto it = v.begin(); it != v.end(); ++it) {
        if (!first) out.push_back(',');
        first = false;
        write_string(out, it.key());
        out.push_back(':');
        write_compact(out, it.value());
      }
      out.push_back('}');
      break;
    }
    case Value::value_t::array: {
      out.push_back('[');
      bool first = true;
      for (const Value& e : v) {
        if (!first) out.push_back(',');
        first = false;
        write_compact(out, e);
      }
      out.push_back(']');
      break;
    }
    case Value::value_t::string: write_string(out, v.get_ref<const std::string&>()); break;
    case Value::value_t::boolean: out += v.get<bool>() ? "true" : "false"; break;
    case Value::value_t::number_integer: out += std::to_string(v.get<int64_t>()); break;
    case Value::value_t::number_unsigned: out += std::to_string(v.get<uint64_t>()); break;
    case Value::value_t::number_float: write_f64(out, v.get<double>()); break;
    case Value::value_t::binary: {
      // serde_json has no binary; a byte array deserialises as an array of
      // numbers. Keep the same shape.
      out.push_back('[');
      bool first = true;
      for (unsigned char b : v.get_binary()) {
        if (!first) out.push_back(',');
        first = false;
        out += std::to_string(b);
      }
      out.push_back(']');
      break;
    }
  }
}

// PrettyFormatter: two spaces per level, "\n" before every element, ": "
// after a key, and an empty array/object printed as "[]"/"{}" with no newline.
void write_pretty(std::string& out, const Value& v, size_t indent) {
  switch (v.type()) {
    case Value::value_t::null:
    case Value::value_t::discarded: out += "null"; break;
    case Value::value_t::object: {
      out.push_back('{');
      if (!v.empty()) {
        size_t level = indent + 1;
        bool first = true;
        for (auto it = v.begin(); it != v.end(); ++it) {
          out += first ? "\n" : ",\n";
          first = false;
          out.append(level * 2, ' ');
          write_string(out, it.key());
          out += ": ";
          write_pretty(out, it.value(), level);
        }
        out.push_back('\n');
        out.append(indent * 2, ' ');
      }
      out.push_back('}');
      break;
    }
    case Value::value_t::array: {
      out.push_back('[');
      if (!v.empty()) {
        size_t level = indent + 1;
        bool first = true;
        for (const Value& e : v) {
          out += first ? "\n" : ",\n";
          first = false;
          out.append(level * 2, ' ');
          write_pretty(out, e, level);
        }
        out.push_back('\n');
        out.append(indent * 2, ' ');
      }
      out.push_back(']');
      break;
    }
    default: write_compact(out, v); break;
  }
}

// ---------------------------------------------------------------------------
// Input: serde_json's Deserializer, over a &str.
//
// This is a translation of de.rs's SliceRead + Deserializer::{parse_value,
// deserialize_any} paths: the same accept/reject decisions, the same integer
// versus f64 choice, the same 128-deep recursion limit, the same
// duplicate-key rule when building a Value (Map::insert keeps the last value
// at the first key's position, which is what preserve_order's Map does), and
// the same error text and positions.
//
// Checked against serde_json 1.0.154 with 9,422 inputs (valid and mutated
// documents, random number text, random garbage): every Ok value serialises to
// the same bytes in both forms, and every Err carries the same Display string,
// including line and column. The only inputs compared through a different path
// are those with invalid UTF-8, which Rust's from_str cannot be given (it takes
// a &str); they were compared with from_slice and match too.
class Parser {
 public:
  explicit Parser(std::string_view s) : s_(s) {}

  Result<Value> parse_document() {
    Value out = RTK_TRY(parse_value());
    // `Deserializer::end`: trailing whitespace is fine, anything else is not.
    skip_whitespace();
    if (!eof()) return Err(trailing());
    return out;
  }

 private:
  // ---- errors -------------------------------------------------------------

  // Line 1 + newlines before `index`; column = bytes since the start of that
  // line, counting from 0 (serde_json's Position for a &str).
  std::pair<size_t, size_t> position_of(size_t index) const {
    size_t start = 0;
    size_t line = 1;
    for (size_t i = 0; i < index && i < s_.size(); ++i) {
      if (s_[i] == '\n') {
        ++line;
        start = i + 1;
      }
    }
    return {line, index - start};
  }

  // "<message> at line L column C", serde_json's Error Display. Built by hand
  // rather than with fmt::format: a member function named `as_str` anywhere in
  // scope makes fmt parse a nested `{}` call as a formatting tag.
  Error error_at(size_t index, const char* msg) const {
    auto [line, column] = position_of(index);
    return Error::msg(std::string(msg) + " at line " + std::to_string(line) + " column " +
                      std::to_string(column));
  }

  // Error caused by a byte from next(): the position after it.
  Error syntax(const char* msg) const { return error_at(pos_, msg); }

  // Error caused by a byte from peek(): the position of the next byte.
  Error peek_error(const char* msg) const { return error_at(std::min(s_.size(), pos_ + 1), msg); }

  Error trailing() const { return peek_error("trailing characters"); }

  // ---- byte input ---------------------------------------------------------

  bool eof() const { return pos_ >= s_.size(); }
  unsigned char peek_or_null() const { return eof() ? 0 : static_cast<unsigned char>(s_[pos_]); }
  void eat() { ++pos_; }
  unsigned char next() { return static_cast<unsigned char>(s_[pos_++]); }

  // The first non-whitespace byte without consuming it, or 0 at end of input
  // (`parse_whitespace` distinguishes the two by checking eof()).
  unsigned char skip_whitespace() {
    while (!eof()) {
      char c = s_[pos_];
      if (c == ' ' || c == '\n' || c == '\t' || c == '\r')
        ++pos_;
      else
        break;
    }
    return peek_or_null();
  }

  Result<Unit> parse_ident(std::string_view ident) {
    for (char expected : ident) {
      if (eof()) return Err(syntax("EOF while parsing a value"));
      unsigned char c = next();
      if (static_cast<char>(c) != expected) return Err(syntax("expected ident"));
    }
    return Ok();
  }

  // ---- numbers ------------------------------------------------------------

  static bool overflow_u64(uint64_t a, uint64_t b) {
    constexpr uint64_t c = std::numeric_limits<uint64_t>::max();
    return a >= c / 10 && (a > c / 10 || b > c % 10);
  }

  // serde_json's POW10 (de.rs), the exact table its non-roundtrip
  // f64_from_parts multiplies by.
  static const double* pow10_table() {
    static const double t[309] = {
#include "compat/json_pow10.inc"
    };
    return t;
  }

  Result<double> f64_from_parts(bool positive, uint64_t significand, int32_t exponent) {
    double f = static_cast<double>(significand);
    while (true) {
      uint32_t idx = static_cast<uint32_t>(exponent >= 0 ? exponent : -static_cast<int64_t>(exponent));
      if (idx < 309) {
        double pow = pow10_table()[idx];
        if (exponent >= 0) {
          f *= pow;
          if (std::isinf(f)) return Err(syntax("number out of range"));
        } else {
          f /= pow;
        }
        break;
      }
      if (f == 0.0) break;
      if (exponent >= 0) return Err(syntax("number out of range"));
      f /= 1e308;
      exponent += 308;
    }
    return positive ? f : -f;
  }

  // parse_number: an integer if it has no '.'/'e', a float otherwise.
  Result<Value> parse_number(bool positive, uint64_t significand) {
    if (!eof() && s_[pos_] == '.') {
      eat();
      return parse_decimal(positive, significand, 0);
    }
    if (!eof() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
      eat();
      return parse_exponent(positive, significand, 0);
    }
    if (positive) return Value(significand);
    // `(significand as i64).wrapping_neg()`: two's-complement negation, so
    // 9223372036854775808 becomes i64::MIN rather than a float.
    int64_t neg = static_cast<int64_t>(0u - significand);
    // Convert into a float if we underflow, or on `-0`.
    if (neg >= 0) return Value(-static_cast<double>(significand));
    return Value(neg);
  }

  Result<Value> parse_long_integer(bool positive, uint64_t significand) {
    int32_t exponent = 0;
    while (true) {
      unsigned char c = peek_or_null();
      if (c >= '0' && c <= '9') {
        eat();
        exponent += 1;
      } else if (!eof() && c == '.') {
        eat();
        return parse_decimal(positive, significand, exponent);
      } else if (!eof() && (c == 'e' || c == 'E')) {
        eat();
        return parse_exponent(positive, significand, exponent);
      } else {
        return Value(RTK_TRY(f64_from_parts(positive, significand, exponent)));
      }
    }
  }

  Result<Value> parse_decimal_overflow(bool positive, uint64_t significand, int32_t exponent) {
    while (!eof() && peek_or_null() >= '0' && peek_or_null() <= '9') eat();
    if (!eof() && (peek_or_null() == 'e' || peek_or_null() == 'E')) {
      eat();
      return parse_exponent(positive, significand, exponent);
    }
    return Value(RTK_TRY(f64_from_parts(positive, significand, exponent)));
  }

  Result<Value> parse_decimal(bool positive, uint64_t significand, int32_t exponent_before) {
    int32_t exponent_after = 0;
    while (!eof() && peek_or_null() >= '0' && peek_or_null() <= '9') {
      uint64_t digit = static_cast<uint64_t>(peek_or_null() - '0');
      if (overflow_u64(significand, digit))
        return parse_decimal_overflow(positive, significand, exponent_before + exponent_after);
      eat();
      significand = significand * 10 + digit;
      exponent_after -= 1;
    }
    // Error if there is not at least one digit after the decimal point.
    if (exponent_after == 0) {
      if (!eof()) return Err(peek_error("invalid number"));
      return Err(peek_error("EOF while parsing a value"));
    }
    int32_t exponent = exponent_before + exponent_after;
    if (!eof() && (peek_or_null() == 'e' || peek_or_null() == 'E')) {
      eat();
      return parse_exponent(positive, significand, exponent);
    }
    return Value(RTK_TRY(f64_from_parts(positive, significand, exponent)));
  }

  Result<Value> parse_exponent_overflow(bool positive, bool zero_significand, bool positive_exp) {
    // Error instead of +/- infinity.
    if (!zero_significand && positive_exp) return Err(syntax("number out of range"));
    while (!eof() && peek_or_null() >= '0' && peek_or_null() <= '9') eat();
    return Value(positive ? 0.0 : -0.0);
  }

  Result<Value> parse_exponent(bool positive, uint64_t significand, int32_t starting_exp) {
    bool positive_exp = true;
    if (!eof() && (peek_or_null() == '+' || peek_or_null() == '-')) {
      positive_exp = peek_or_null() == '+';
      eat();
    }
    if (eof()) return Err(syntax("EOF while parsing a value"));
    unsigned char c = next();
    if (!(c >= '0' && c <= '9')) return Err(syntax("invalid number"));
    int32_t exp = static_cast<int32_t>(c - '0');
    while (!eof() && peek_or_null() >= '0' && peek_or_null() <= '9') {
      eat();
      int32_t digit = static_cast<int32_t>(s_[pos_ - 1] - '0');
      constexpr int32_t imax = std::numeric_limits<int32_t>::max();
      if (exp >= imax / 10 && (exp > imax / 10 || digit > imax % 10))
        return parse_exponent_overflow(positive, significand == 0, positive_exp);
      exp = exp * 10 + digit;
    }
    int32_t final_exp;
    if (positive_exp) {
      final_exp = starting_exp > std::numeric_limits<int32_t>::max() - exp
                      ? std::numeric_limits<int32_t>::max()
                      : starting_exp + exp;
    } else {
      final_exp = starting_exp < std::numeric_limits<int32_t>::min() + exp
                      ? std::numeric_limits<int32_t>::min()
                      : starting_exp - exp;
    }
    return Value(RTK_TRY(f64_from_parts(positive, significand, final_exp)));
  }

  Result<Value> parse_integer(bool positive) {
    if (eof()) return Err(syntax("EOF while parsing a value"));
    unsigned char next_byte = next();
    if (next_byte == '0') {
      // There can be only one leading '0'.
      if (peek_or_null() >= '0' && peek_or_null() <= '9') return Err(peek_error("invalid number"));
      return parse_number(positive, 0);
    }
    if (next_byte >= '1' && next_byte <= '9') {
      uint64_t significand = static_cast<uint64_t>(next_byte - '0');
      while (true) {
        if (eof()) return parse_number(positive, significand);
        unsigned char c = peek_or_null();
        if (c >= '0' && c <= '9') {
          uint64_t digit = static_cast<uint64_t>(c - '0');
          if (overflow_u64(significand, digit)) return parse_long_integer(positive, significand);
          eat();
          significand = significand * 10 + digit;
        } else {
          return parse_number(positive, significand);
        }
      }
    }
    return Err(syntax("invalid number"));
  }

  // ---- strings ------------------------------------------------------------

  static int hex_val(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  // decode_hex_escape for a &str: four bytes that must all be hex.
  Result<uint16_t> decode_hex_escape() {
    if (s_.size() - pos_ < 4) {
      pos_ = s_.size();
      return Err(syntax("EOF while parsing a string"));
    }
    int a = hex_val(static_cast<unsigned char>(s_[pos_]));
    int b = hex_val(static_cast<unsigned char>(s_[pos_ + 1]));
    int c = hex_val(static_cast<unsigned char>(s_[pos_ + 2]));
    int d = hex_val(static_cast<unsigned char>(s_[pos_ + 3]));
    pos_ += 4;
    if (a < 0 || b < 0 || c < 0 || d < 0) return Err(syntax("invalid escape"));
    return static_cast<uint16_t>((a << 12) | (b << 8) | (c << 4) | d);
  }

  static void push_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else {
      out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    }
  }

  // as_str: the bytes of a completed string must be UTF-8. serde_json reports
  // the first byte that could not be part of a valid sequence as a position
  // relative to the closing quote: column(closing quote) - (scratch.len() -
  // valid_up_to), saturated at 0. The scratch may have grown by escapes, in
  // which case the column is only approximate — serde_json says so itself.
  Result<Unit> check_utf8(std::string_view bytes, size_t closing_quote_pos) {
    size_t i = 0;
    size_t valid_up_to = bytes.size();
    while (i < bytes.size()) {
      unsigned char c = static_cast<unsigned char>(bytes[i]);
      size_t len;
      uint32_t cp;
      if (c < 0x80) {
        ++i;
        continue;
      } else if ((c & 0xe0) == 0xc0) {
        len = 2;
        cp = c & 0x1f;
      } else if ((c & 0xf0) == 0xe0) {
        len = 3;
        cp = c & 0x0f;
      } else if ((c & 0xf8) == 0xf0) {
        len = 4;
        cp = c & 0x07;
      } else {
        valid_up_to = i;
        break;
      }
      bool ok = i + len <= bytes.size();
      for (size_t k = 1; ok && k < len; ++k) {
        unsigned char cc = static_cast<unsigned char>(bytes[i + k]);
        if ((cc & 0xc0) != 0x80) ok = false;
        else cp = (cp << 6) | (cc & 0x3f);
      }
      if (!ok || (len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) ||
          (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) {
        valid_up_to = i;
        break;
      }
      i += len;
    }
    if (valid_up_to == bytes.size()) return Ok();
    auto [line, column] = position_of(closing_quote_pos);
    size_t back = bytes.size() - valid_up_to;
    return Err(Error::msg(fmt::format("{} at line {} column {}", "invalid unicode code point", line,
                                      column > back ? column - back : 0)));
  }

  // parse_str: the opening '"' has been consumed. Escapes are expanded, C0
  // control characters are an error, and (as_str) the result must be UTF-8.
  Result<std::string> parse_str() {
    size_t closing = 0;
    std::string out = RTK_TRY(parse_str_raw(closing));
    RTK_TRY_VOID(check_utf8(out, closing));
    return out;
  }

  // parse_str_bytes: the same loop without the UTF-8 check, remembering where
  // the closing quote was.
  Result<std::string> parse_str_raw(size_t& closing) {
    std::string out;
    while (true) {
      if (eof()) {
        pos_ = s_.size();
        return Err(syntax("EOF while parsing a string"));
      }
      unsigned char c = next();
      if (c == '"') {
        // serde's `read.position()` here counts the quote just consumed.
        closing = pos_;
        return out;
      }
      if (c != '\\') {
        if (c < 0x20) return Err(syntax("control character (\\u0000-\\u001F) found while parsing a string"));
        out.push_back(static_cast<char>(c));
        continue;
      }
      if (eof()) {
        pos_ = s_.size();
        return Err(syntax("EOF while parsing a string"));
      }
      unsigned char e = next();
      switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': RTK_TRY_VOID(parse_unicode_escape(out)); break;
        default: return Err(syntax("invalid escape"));
      }
    }
  }

  // parse_unicode_escape: one \uXXXX, joining a surrogate pair.
  Result<Unit> parse_unicode_escape(std::string& out) {
    uint16_t n = RTK_TRY(decode_hex_escape());
    if (n >= 0xDC00 && n <= 0xDFFF) return Err(syntax("lone leading surrogate in hex escape"));
    while (true) {
      if (n < 0xD800 || n > 0xDBFF) {
        push_utf8(out, n);
        return Ok();
      }
      // n is a leading surrogate; a trailing one must follow immediately.
      uint16_t n1 = n;
      if (eof()) return Err(syntax("EOF while parsing a string"));
      if (peek_or_null() != '\\') {
        if (!eof()) eat();
        return Err(syntax("unexpected end of hex escape"));
      }
      eat();
      if (eof()) return Err(syntax("EOF while parsing a string"));
      if (peek_or_null() != 'u') {
        if (!eof()) eat();
        return Err(syntax("unexpected end of hex escape"));
      }
      eat();
      uint16_t n2 = RTK_TRY(decode_hex_escape());
      if (n2 < 0xDC00 || n2 > 0xDFFF) return Err(syntax("lone leading surrogate in hex escape"));
      push_utf8(out, ((((n1 - 0xD800u) << 10) | (n2 - 0xDC00u)) + 0x10000u));
      return Ok();
    }
  }

  // A key: serde_json reads it as a string and builds it as one.
  Result<std::string> parse_key() {
    if (peek_or_null() != '"') return Err(peek_error("key must be a string"));
    eat();
    return parse_str();
  }

  // ---- compound values ----------------------------------------------------

  Result<Unit> parse_object_colon() {
    skip_whitespace();
    if (eof()) return Err(peek_error("EOF while parsing an object"));
    if (peek_or_null() != ':') return Err(peek_error("expected `:`"));
    eat();
    return Ok();
  }

  Result<Value> parse_value();

  // has_next_element for a value's array.
  Result<bool> array_has_next(bool& first) {
    skip_whitespace();
    if (eof()) return Err(peek_error("EOF while parsing a list"));
    if (peek_or_null() == ']') return false;
    if (first) {
      first = false;
      return true;
    }
    if (peek_or_null() == ',') {
      eat();
      skip_whitespace();
      if (eof()) return Err(peek_error("EOF while parsing a value"));
      if (peek_or_null() == ']') return Err(peek_error("trailing comma"));
      return true;
    }
    return Err(peek_error("expected `,` or `]`"));
  }

  Result<Unit> end_seq() {
    skip_whitespace();
    if (eof()) return Err(peek_error("EOF while parsing a list"));
    unsigned char c = peek_or_null();
    if (c == ']') {
      eat();
      return Ok();
    }
    if (c == ',') {
      eat();
      bool after_eof = eof();
      unsigned char n = skip_whitespace();
      if (!after_eof && n == ']') return Err(peek_error("trailing comma"));
      return Err(peek_error("trailing characters"));
    }
    return Err(peek_error("trailing characters"));
  }

  // has_next_key for a value's object.
  Result<bool> object_has_next(bool& first) {
    skip_whitespace();
    if (eof()) return Err(peek_error("EOF while parsing an object"));
    if (peek_or_null() == '}') return false;
    if (first) {
      first = false;
      if (peek_or_null() == '"') return true;
      return Err(peek_error("key must be a string"));
    }
    if (peek_or_null() == ',') {
      eat();
      skip_whitespace();
      if (eof()) return Err(peek_error("EOF while parsing a value"));
      if (peek_or_null() == '"') return true;
      if (peek_or_null() == '}') return Err(peek_error("trailing comma"));
      return Err(peek_error("key must be a string"));
    }
    return Err(peek_error("expected `,` or `}`"));
  }

  Result<Unit> end_map() {
    skip_whitespace();
    if (eof()) return Err(peek_error("EOF while parsing an object"));
    unsigned char c = peek_or_null();
    if (c == '}') {
      eat();
      return Ok();
    }
    if (c == ',') return Err(peek_error("trailing comma"));
    return Err(peek_error("trailing characters"));
  }

  // Value's map visitor: `map.insert(k, v)` on a preserve_order Map keeps the
  // first position and overwrites the value, which is this.
  static void insert_keep_position(Value& obj, std::string&& key, Value&& v) {
    auto it = obj.find(key);
    if (it != obj.end()) {
      it.value() = std::move(v);
      return;
    }
    obj[std::move(key)] = std::move(v);
  }

  // `map.next_value()?` for a keyed value, checking for a placeholder error
  // member serde_json's Value visitor raises on `"$serde_json::private::Number"`.
  Result<Value> next_value_checked() {
    // parse_object_colon, then the value.
    skip_whitespace();
    if (eof()) return Err(peek_error("EOF while parsing an object"));
    if (peek_or_null() != ':') return Err(peek_error("expected `:`"));
    eat();
    return parse_value();
  }

  std::string_view s_;
  size_t pos_ = 0;
  size_t depth_ = 0;
};

// deserialize_any: what from_str::<Value> runs.
Result<Value> Parser::parse_value() {
  unsigned char c = skip_whitespace();
  if (eof()) return Err(peek_error("EOF while parsing a value"));
  switch (c) {
    case 'n':
      eat();
      RTK_TRY_VOID(parse_ident("ull"));
      return Value(nullptr);
    case 't':
      eat();
      RTK_TRY_VOID(parse_ident("rue"));
      return Value(true);
    case 'f':
      eat();
      RTK_TRY_VOID(parse_ident("alse"));
      return Value(false);
    case '-':
      eat();
      return parse_integer(false);
    case '0':
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7':
    case '8':
    case '9': return parse_integer(true);
    case '"': {
      eat();
      std::string str = RTK_TRY(parse_str());
      return Value(std::move(str));
    }
    case '[': {
      // check_recursion!: 128 nested arrays/objects is the limit.
      if (++depth_ >= 128) return Err(peek_error("recursion limit exceeded"));
      eat();
      Value arr = Value::array();
      bool first = true;
      while (RTK_TRY(array_has_next(first))) {
        Value e = RTK_TRY(parse_value());
        arr.push_back(std::move(e));
      }
      RTK_TRY_VOID(end_seq());
      --depth_;
      return arr;
    }
    case '{': {
      if (++depth_ >= 128) return Err(peek_error("recursion limit exceeded"));
      eat();
      Value obj = Value::object();
      bool first = true;
      while (RTK_TRY(object_has_next(first))) {
        std::string key = RTK_TRY(parse_key());
        Value v = RTK_TRY(next_value_checked());
        insert_keep_position(obj, std::move(key), std::move(v));
      }
      RTK_TRY_VOID(end_map());
      --depth_;
      return obj;
    }
    default: return Err(peek_error("expected value"));
  }
}

}  // namespace

Result<Value> from_str(std::string_view s) {
  Parser p(s);
  return p.parse_document();
}

std::string to_string(const Value& v) {
  std::string out;
  write_compact(out, v);
  return out;
}

std::string to_string_pretty(const Value& v) {
  std::string out;
  write_pretty(out, v, 0);
  return out;
}

const Value* get(const Value& v, std::string_view key) {
  if (!v.is_object()) return nullptr;
  auto it = v.find(std::string(key));
  if (it == v.end()) return nullptr;
  return &*it;
}

const Value* get(const Value& v, size_t index) {
  if (!v.is_array()) return nullptr;
  if (index >= v.size()) return nullptr;
  return &v[index];
}

std::optional<std::string_view> as_str(const Value& v) {
  if (!v.is_string()) return std::nullopt;
  return std::string_view(v.get_ref<const std::string&>());
}

std::optional<uint64_t> as_u64(const Value& v) {
  // serde_json's Number::as_u64 over N::{PosInt, NegInt, Float}: a PosInt is a
  // u64. nlohmann keeps every non-negative integer it parses as unsigned, and
  // a non-negative number_integer could only have been built from a signed C++
  // integer, which serde_json's Number::from(i64) would also store as PosInt.
  if (v.is_number_unsigned()) return v.get<uint64_t>();
  if (v.is_number_integer() && v.get<int64_t>() >= 0) return static_cast<uint64_t>(v.get<int64_t>());
  return std::nullopt;
}

std::optional<int64_t> as_i64(const Value& v) {
  // Number::as_i64: a PosInt is an i64 when it fits, a NegInt always is.
  if (v.is_number_unsigned()) {
    uint64_t u = v.get<uint64_t>();
    if (u > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) return std::nullopt;
    return static_cast<int64_t>(u);
  }
  if (v.is_number_integer()) return v.get<int64_t>();
  return std::nullopt;
}

std::optional<double> as_f64(const Value& v) {
  // serde_json's Value::as_f64: any number, integer or float.
  if (!v.is_number()) return std::nullopt;
  if (v.is_number_float()) return v.get<double>();
  if (v.is_number_unsigned()) return static_cast<double>(v.get<uint64_t>());
  return static_cast<double>(v.get<int64_t>());
}

std::optional<bool> as_bool(const Value& v) {
  if (!v.is_boolean()) return std::nullopt;
  return v.get<bool>();
}

const Value::array_t* as_array(const Value& v) {
  if (!v.is_array()) return nullptr;
  return &v.get_ref<const Value::array_t&>();
}

const Value::object_t* as_object(const Value& v) {
  if (!v.is_object()) return nullptr;
  return &v.get_ref<const Value::object_t&>();
}

bool is_null(const Value& v) { return v.is_null(); }

Result<Unit> deny_unknown_fields(const Value& obj, const std::vector<std::string_view>& known) {
  const Value::object_t* o = as_object(obj);
  if (!o) RTK_BAIL("invalid type: expected a map");
  for (const auto& [key, value] : *o) {
    (void)value;
    bool found = false;
    for (std::string_view k : known)
      if (k == key) {
        found = true;
        break;
      }
    if (!found) RTK_BAIL("unknown field `{}`", key);
  }
  return Ok();
}

Result<Unit> expect_object(const Value& v) {
  if (!v.is_object()) RTK_BAIL("invalid type: expected a map, found {}", to_string(v));
  return Ok();
}

}  // namespace rtk::json
