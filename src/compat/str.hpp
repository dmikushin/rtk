// Rust `str`/`String`/`char` semantics over UTF-8 std::string.
//
// A Rust String is UTF-8 and so is every std::string handed around here.
// Functions take std::string_view and return views into their argument where
// Rust returns `&str`; keep the argument alive as you would the borrow.
//
// Semantics are Rust's, not the C library's: `trim` strips Unicode White_Space,
// `lines` drops one trailing "\r" per line, `split_whitespace` splits on Unicode
// whitespace and drops empties, `parse` rejects surrounding whitespace,
// `char_count` counts code points. Byte offsets are byte offsets, as in Rust.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::str {

using sv = std::string_view;

// ---- char (Unicode scalar value) ------------------------------------------

bool is_whitespace(char32_t c);   // char::is_whitespace (White_Space)
bool is_alphabetic(char32_t c);   // char::is_alphabetic
bool is_numeric(char32_t c);      // char::is_numeric
bool is_alphanumeric(char32_t c); // char::is_alphanumeric
bool is_uppercase(char32_t c);
bool is_lowercase(char32_t c);
bool is_control(char32_t c);
inline bool is_ascii(char32_t c) { return c < 0x80; }
inline bool is_ascii_digit(char32_t c) { return c >= '0' && c <= '9'; }
inline bool is_ascii_hexdigit(char32_t c) {
  return is_ascii_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
inline bool is_ascii_alphabetic(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
inline bool is_ascii_alphanumeric(char32_t c) { return is_ascii_alphabetic(c) || is_ascii_digit(c); }
inline bool is_ascii_uppercase(char32_t c) { return c >= 'A' && c <= 'Z'; }
inline bool is_ascii_lowercase(char32_t c) { return c >= 'a' && c <= 'z'; }
inline bool is_ascii_whitespace(char32_t c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\x0c' || c == '\r';
}
inline bool is_ascii_punctuation(char32_t c) {
  return (c >= 0x21 && c <= 0x2f) || (c >= 0x3a && c <= 0x40) || (c >= 0x5b && c <= 0x60) ||
         (c >= 0x7b && c <= 0x7e);
}
inline bool is_ascii_graphic(char32_t c) { return c >= 0x21 && c <= 0x7e; }
inline bool is_ascii_control(char32_t c) { return c < 0x20 || c == 0x7f; }
/// char::to_digit(radix)
std::optional<uint32_t> to_digit(char32_t c, uint32_t radix);
/// char::len_utf8
size_t len_utf8(char32_t c);
/// Encode one char as UTF-8 (`c.to_string()`).
std::string from_char(char32_t c);

// ---- decoding ---------------------------------------------------------------

/// Decode the char starting at byte `i` (which must be a char boundary);
/// returns {char, byte length}.
std::pair<char32_t, size_t> decode_at(sv s, size_t i);
/// `s.chars().collect::<Vec<_>>()`
std::vector<char32_t> chars(sv s);
/// `s.char_indices()`
std::vector<std::pair<size_t, char32_t>> char_indices(sv s);
/// `s.chars().count()`
size_t char_count(sv s);
/// `s.chars().next()` / `.next_back()`
std::optional<char32_t> first_char(sv s);
std::optional<char32_t> last_char(sv s);
/// `s.chars().nth(n)`
std::optional<char32_t> nth_char(sv s, size_t n);
/// `s.chars().take(n).collect::<String>()`
std::string take_chars(sv s, size_t n);
/// `s.chars().skip(n).collect::<String>()`
std::string skip_chars(sv s, size_t n);
/// `s.chars().rev().collect::<String>()`
std::string rev_chars(sv s);
bool is_char_boundary(sv s, size_t i);
/// `str::floor_char_boundary` / `ceil_char_boundary`
size_t floor_char_boundary(sv s, size_t i);
size_t ceil_char_boundary(sv s, size_t i);
/// The byte index of the n-th char, or s.size() when there are fewer.
size_t byte_index_of_char(sv s, size_t n);
/// `&s[a..b]`, `&s[a..]` (b = npos), `&s[..b]`: panics, as Rust does, when a
/// bound is past the end, a > b, or a bound is not a char boundary.
sv slice(sv s, size_t a, size_t b = sv::npos);
/// `s.get(a..b)`: nullopt where `slice` would panic.
std::optional<sv> get(sv s, size_t a, size_t b = sv::npos);
/// `format!("{:<w$}", s)` / `{:>w$}` / `{:^w$}` with Rust's char-count padding.
std::string pad_left_align(sv s, size_t width, char32_t fill = ' ');   // {:<w}
std::string pad_right_align(sv s, size_t width, char32_t fill = ' ');  // {:>w}
std::string pad_center(sv s, size_t width, char32_t fill = ' ');       // {:^w}

/// `String::from_utf8_lossy` (invalid sequences → U+FFFD, Rust's maximal-subpart rule).
std::string from_utf8_lossy(sv bytes);
/// `std::str::from_utf8(bytes).is_ok()`
bool is_valid_utf8(sv bytes);

// ---- trimming and case --------------------------------------------------------

sv trim(sv s);
sv trim_start(sv s);
sv trim_end(sv s);
sv trim_matches(sv s, char32_t c);
sv trim_start_matches(sv s, sv pat);  // removes the prefix repeatedly
sv trim_end_matches(sv s, sv pat);    // removes the suffix repeatedly
sv trim_start_matches(sv s, char32_t c);
sv trim_end_matches(sv s, char32_t c);
template <typename Pred>
sv trim_matches_if(sv s, Pred pred);
template <typename Pred>
sv trim_start_matches_if(sv s, Pred pred);
template <typename Pred>
sv trim_end_matches_if(sv s, Pred pred);

std::string to_lowercase(sv s);  // Unicode, as str::to_lowercase
std::string to_uppercase(sv s);
std::string to_ascii_lowercase(sv s);
std::string to_ascii_uppercase(sv s);
bool eq_ignore_ascii_case(sv a, sv b);

// ---- searching --------------------------------------------------------------

inline bool contains(sv s, sv pat) { return s.find(pat) != sv::npos; }
bool contains(sv s, char32_t c);
template <typename Pred>
bool contains_if(sv s, Pred pred);
inline bool starts_with(sv s, sv p) { return s.substr(0, p.size()) == p; }
inline bool ends_with(sv s, sv p) { return s.size() >= p.size() && s.substr(s.size() - p.size()) == p; }
bool starts_with(sv s, char32_t c);
bool ends_with(sv s, char32_t c);
std::optional<size_t> find(sv s, sv pat);
std::optional<size_t> find(sv s, char32_t c);
std::optional<size_t> rfind(sv s, sv pat);
std::optional<size_t> rfind(sv s, char32_t c);
template <typename Pred>
std::optional<size_t> find_if(sv s, Pred pred);  // byte index of first char matching
template <typename Pred>
std::optional<size_t> rfind_if(sv s, Pred pred);
std::optional<sv> strip_prefix(sv s, sv p);
std::optional<sv> strip_suffix(sv s, sv p);
std::optional<sv> strip_prefix(sv s, char32_t c);
std::optional<sv> strip_suffix(sv s, char32_t c);
/// `s.matches(pat).count()`
size_t matches_count(sv s, sv pat);
/// `s.match_indices(pat)` → byte offsets
std::vector<size_t> match_indices(sv s, sv pat);

// ---- splitting --------------------------------------------------------------

/// `s.lines()`: split on "\n", strip one trailing "\r" per line, no final empty line.
std::vector<sv> lines(sv s);
/// `s.split(pat)` (keeps empty pieces; empty pattern splits between chars as Rust does)
std::vector<sv> split(sv s, sv pat);
std::vector<sv> split(sv s, char32_t c);
template <typename Pred>
std::vector<sv> split_if(sv s, Pred pred);
/// `s.splitn(n, pat)`
std::vector<sv> splitn(sv s, size_t n, sv pat);
std::vector<sv> splitn(sv s, size_t n, char32_t c);
/// `s.rsplit(pat)` (pieces in reverse order, as Rust yields them)
std::vector<sv> rsplit(sv s, sv pat);
std::vector<sv> rsplit(sv s, char32_t c);
/// `s.rsplitn(n, pat)` (reverse order)
std::vector<sv> rsplitn(sv s, size_t n, sv pat);
std::vector<sv> rsplitn(sv s, size_t n, char32_t c);
/// `s.split_terminator(pat)`
std::vector<sv> split_terminator(sv s, sv pat);
std::vector<sv> split_terminator(sv s, char32_t c);
/// `s.split_whitespace()` (Unicode whitespace) / `split_ascii_whitespace()`
std::vector<sv> split_whitespace(sv s);
std::vector<sv> split_ascii_whitespace(sv s);
/// `s.split_once(pat)` / `rsplit_once`
std::optional<std::pair<sv, sv>> split_once(sv s, sv pat);
std::optional<std::pair<sv, sv>> split_once(sv s, char32_t c);
std::optional<std::pair<sv, sv>> rsplit_once(sv s, sv pat);
std::optional<std::pair<sv, sv>> rsplit_once(sv s, char32_t c);
/// `s.split_at(mid)`
inline std::pair<sv, sv> split_at(sv s, size_t mid) { return {s.substr(0, mid), s.substr(mid)}; }
/// `s.split_inclusive('\n')`
std::vector<sv> split_inclusive(sv s, char32_t c);

// ---- building ---------------------------------------------------------------

std::string replace(sv s, sv from, sv to);
std::string replace(sv s, char32_t from, sv to);
std::string replacen(sv s, sv from, sv to, size_t n);
std::string repeat(sv s, size_t n);
template <typename Range>
std::string join(const Range& parts, sv sep);
/// `s.escape_debug()` / `format!("{:?}", s)` (with the surrounding quotes)
std::string debug(sv s);
/// `format!("{:?}", c)`
std::string debug_char(char32_t c);
/// `format!("{}", x)` for an f64: the shortest digit string that round-trips,
/// always in positional notation (never an exponent), "inf"/"-inf"/"NaN".
std::string display_f64(double x);

// ---- parsing ----------------------------------------------------------------

/// `s.parse::<T>()` with Rust's rules (no surrounding whitespace, optional '+'
/// for integers, overflow is an error). Supported: all integer types, f64, f32, bool.
template <typename T>
std::optional<T> parse(sv s);

}  // namespace rtk::str

#include "compat/str_impl.hpp"
