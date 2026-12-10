// Template definitions for compat/str.hpp. Included at the end of that header;
// do not include it directly.
//
// Like str.cpp, these follow the Rust standard library function named in the
// header's comment rather than any convenient equivalent: the trim/find/split
// predicates walk chars exactly as Rust's iterators do.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace rtk::str {

// ---- trimming with a predicate ---------------------------------------------

template <typename Pred>
sv trim_start_matches_if(sv s, Pred pred) {
  size_t start = 0;
  while (start < s.size()) {
    auto [c, n] = decode_at(s, start);
    if (!pred(c)) break;
    start += n;
  }
  return s.substr(start);
}

template <typename Pred>
sv trim_end_matches_if(sv s, Pred pred) {
  size_t end = s.size();
  while (end > 0) {
    size_t i = end - 1;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xc0) == 0x80) --i;
    if (!pred(decode_at(s, i).first)) break;
    end = i;
  }
  return s.substr(0, end);
}

template <typename Pred>
sv trim_matches_if(sv s, Pred pred) {
  // str::trim_matches: strip from both ends, never overlapping.
  sv rest = trim_start_matches_if(s, pred);
  return rest.substr(0, trim_end_matches_if(rest, pred).size());
}

// ---- searching with a predicate --------------------------------------------

template <typename Pred>
bool contains_if(sv s, Pred pred) {
  size_t i = 0;
  while (i < s.size()) {
    auto [c, n] = decode_at(s, i);
    if (pred(c)) return true;
    i += n;
  }
  return false;
}

template <typename Pred>
std::optional<size_t> find_if(sv s, Pred pred) {
  // byte index of the first char matching
  size_t i = 0;
  while (i < s.size()) {
    auto [c, n] = decode_at(s, i);
    if (pred(c)) return i;
    i += n;
  }
  return std::nullopt;
}

template <typename Pred>
std::optional<size_t> rfind_if(sv s, Pred pred) {
  size_t end = s.size();
  while (end > 0) {
    size_t i = end - 1;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xc0) == 0x80) --i;
    if (pred(decode_at(s, i).first)) return i;
    end = i;
  }
  return std::nullopt;
}

// ---- splitting with a predicate --------------------------------------------

template <typename Pred>
std::vector<sv> split_if(sv s, Pred pred) {
  // MultiCharEqPattern: a match is one char, and there is no match at the end of
  // the haystack, so SplitInternal yields a piece for every run between matches
  // and the trailing remainder.
  std::vector<sv> out;
  size_t begin = 0;
  size_t i = 0;
  while (i < s.size()) {
    auto [c, n] = decode_at(s, i);
    if (pred(c)) {
      out.push_back(s.substr(begin, i - begin));
      i += n;
      begin = i;
    } else {
      i += n;
    }
  }
  out.push_back(s.substr(begin));
  return out;
}

// ---- building --------------------------------------------------------------

template <typename Range>
std::string join(const Range& parts, sv sep) {
  // [T]::join(sep): sep between the elements, nothing for 0 or 1 of them.
  std::string out;
  bool first = true;
  for (const auto& p : parts) {
    if (!first) out.append(sep);
    first = false;
    out.append(p);
  }
  return out;
}

// ---- parsing ---------------------------------------------------------------

namespace detail {

// from_str_radix, including the sign rules and the checked digit loop.
template <typename T>
std::optional<T> parse_int(sv s) {
  constexpr bool kSigned = static_cast<T>(-1) < static_cast<T>(0);
  using U = std::make_unsigned_t<T>;
  if constexpr (!kSigned) {
    if (!s.empty() && s[0] == '-') return std::nullopt;
  }
  if (s.empty()) return std::nullopt;
  bool positive = true;
  size_t i = 0;
  if (s[0] == '+' || s[0] == '-') {
    if (s.size() == 1) return std::nullopt;
    positive = s[0] == '+';
    i = 1;
  }
  const U max = static_cast<U>(std::numeric_limits<T>::max());
  // The magnitude of T::MIN, one more than MAX.
  const U neg_max = kSigned ? static_cast<U>(max) + U{1} : U{0};
  U result = 0;
  for (; i < s.size(); ++i) {
    unsigned char b = static_cast<unsigned char>(s[i]);
    if (b < '0' || b > '9') return std::nullopt;
    U digit = static_cast<U>(b - '0');
    // checked_mul(10) then checked_add / checked_sub, as Rust does. For negative
    // numbers the magnitude may reach neg_max, which MAX + 1 covers.
    U bound = positive ? max : neg_max;
    if (result > static_cast<U>(bound / 10)) return std::nullopt;
    result = static_cast<U>(result * 10);
    if (result > static_cast<U>(bound - digit)) return std::nullopt;
    result = static_cast<U>(result + digit);
  }
  if constexpr (!kSigned) return static_cast<T>(result);
  if (positive) return static_cast<T>(result);
  if (result == neg_max) return std::numeric_limits<T>::min();
  return static_cast<T>(static_cast<U>(U{0} - result));
}

// dec2flt's grammar:
//   Float  ::= Sign? ( 'inf' | 'infinity' | 'nan' | Number )
//   Number ::= ( Digit+ | Digit+ '.' Digit* | Digit* '.' Digit+ ) Exp?
//   Exp    ::= 'e' Sign? Digit+
template <typename F>
std::optional<F> parse_float(sv s) {
  if (s.empty()) return std::nullopt;
  bool negative = false;
  size_t i = 0;
  if (s[0] == '-' || s[0] == '+') {
    negative = s[0] == '-';
    i = 1;
    if (i == s.size()) return std::nullopt;
  }
  sv body = s.substr(i);

  // parse_number
  size_t p = 0;
  size_t digits = 0;
  while (p < body.size() && body[p] >= '0' && body[p] <= '9') {
    ++p;
    ++digits;
  }
  if (p < body.size() && body[p] == '.') {
    ++p;
    while (p < body.size() && body[p] >= '0' && body[p] <= '9') {
      ++p;
      ++digits;
    }
  }
  bool is_number = digits > 0;
  if (is_number && p < body.size() && (body[p] == 'e' || body[p] == 'E')) {
    ++p;
    if (p < body.size() && (body[p] == '+' || body[p] == '-')) ++p;
    size_t exp_digits = 0;
    while (p < body.size() && body[p] >= '0' && body[p] <= '9') {
      ++p;
      ++exp_digits;
    }
    if (exp_digits == 0) is_number = false;
  }
  if (is_number && p == body.size()) {
    // The grammar above is exactly what strtof/strtod accept, and both round
    // correctly, which is Rust's contract too.
    std::string tmp(body);
    char* end = nullptr;
    F v;
    if constexpr (std::is_same_v<F, double>) {
      v = static_cast<F>(std::strtod(tmp.c_str(), &end));
    } else {
      v = static_cast<F>(std::strtof(tmp.c_str(), &end));
    }
    if (end != tmp.c_str() + tmp.size()) return std::nullopt;
    return negative ? static_cast<F>(-v) : v;
  }

  // parse_inf_nan: only these three words, case-insensitively.
  auto iequals = [](sv a, sv b) {
    if (a.size() != b.size()) return false;
    for (size_t k = 0; k < a.size(); ++k) {
      unsigned char x = static_cast<unsigned char>(a[k]);
      unsigned char y = static_cast<unsigned char>(b[k]);
      if (x >= 'A' && x <= 'Z') x = static_cast<unsigned char>(x - 'A' + 'a');
      if (x != y) return false;
    }
    return true;
  };
  if (iequals(body, "inf") || iequals(body, "infinity")) {
    F v = std::numeric_limits<F>::infinity();
    return negative ? static_cast<F>(-v) : v;
  }
  if (iequals(body, "nan")) {
    F v = std::numeric_limits<F>::quiet_NaN();
    return negative ? static_cast<F>(-v) : v;
  }
  return std::nullopt;
}

}  // namespace detail

template <typename T>
std::optional<T> parse(sv s) {
  if constexpr (std::is_same_v<T, bool>) {
    // FromStr for bool accepts exactly these two.
    if (s == "true") return true;
    if (s == "false") return false;
    return std::nullopt;
  } else if constexpr (std::is_same_v<T, float> || std::is_same_v<T, double>) {
    return detail::parse_float<T>(s);
  } else if constexpr (std::is_integral_v<T>) {
    return detail::parse_int<T>(s);
  } else {
    static_assert(!sizeof(T), "rtk::str::parse supports integers, f32/f64 and bool");
  }
}

}  // namespace rtk::str
