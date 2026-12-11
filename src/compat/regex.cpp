#include "compat/regex.hpp"

#include <pcre2.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The `regex` crate over PCRE2.
//
// PCRE2 supplies the matching semantics: leftmost-first alternation, Unicode
// classes under UTF+UCP, `$` only at the very end under PCRE2_DOLLAR_ENDONLY
// (Rust's `$` never matches before a final "\n"), and `(?m)^` at the end of a
// subject that ends with a newline under PCRE2_ALT_CIRCUMFLEX (same reason).
// What PCRE2 has no switch for is reproduced by hand:
//
//   * Rust's iteration rule over matches (regex-automata's
//     `util::iter::Searcher::advance`): the next search starts where the
//     previous match ended, and an empty match that begins exactly there is
//     discarded and the search re-run one byte further. The engines never
//     report a match starting inside a code point, so in UTF mode that byte is
//     stepped up to the next boundary.
//   * Rust's replacement-string syntax, in `Captures::expand`.
//   * Rust's `find_at` and the per-iteration searches: `^` cannot match at a
//     start offset that is not the start of the subject (PCRE2_NOTBOL stands in
//     for that, which is what Rust's engines do for their non-zero start).
//   * The escapes whose sets PCRE2 spells differently (`\w` `\s` and their
//     negations), in `translate_pattern`.
//
// `\b` and `\B` are the one place the two engines can disagree: PCRE2 derives a
// boundary from its own `\w`, which differs from Rust's on a handful of
// characters (superscript digits, a few Unicode-16 letters). See the report.

namespace rtk {
namespace {

// ---- UTF-8 stepping ---------------------------------------------------------

bool is_cont(unsigned char b) { return (b & 0xC0) == 0x80; }

size_t next_char_start(std::string_view s, size_t i) {
  if (i >= s.size()) return s.size();
  size_t j = i + 1;
  while (j < s.size() && is_cont(static_cast<unsigned char>(s[j]))) ++j;
  return j;
}

// ---- pattern pre-scan -------------------------------------------------------

bool is_word_byte(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

// Rust's `\s` is exactly Unicode White_Space. PCRE2's `\s` under UCP is `\p{Z}`
// plus \t \n \v \f \r, which also holds U+180E (Mongolian vowel separator:
// `Zs` in old Unicode versions, `Cf` since 6.3, White_Space never).
constexpr char kSpaceClass[] =
    R"([\x09-\x0D\x20\x{85}\x{A0}\x{1680}\x{2000}-\x{200A}\x{2028}\x{2029}\x{202F}\x{205F}\x{3000}])";
constexpr char kSpaceMembers[] =
    R"(\x09-\x0D\x20\x{85}\x{A0}\x{1680}\x{2000}-\x{200A}\x{2028}\x{2029}\x{202F}\x{205F}\x{3000})";
// Rust's `\w` is regex-syntax's `perl_word`, UTS#18's word set: Alphabetic + M
// + Nd + Pc + Join_Control. PCRE2's is `\p{L}\p{N}\p{Mn}\p{Pc}` — all of N
// rather than Nd, and no Alphabetic outside L. On every code point PCRE2 10.44
// knows, this expression and Rust's table agree exactly.
constexpr char kWordClass[] = R"([\p{Alphabetic}\p{M}\p{Nd}\p{Pc}\x{200C}\x{200D}])";
constexpr char kWordMembers[] = R"(\p{Alphabetic}\p{M}\p{Nd}\p{Pc}\x{200C}\x{200D})";
// The negations, as a bracket class's members (PCRE2 accepts `[^..]` nested in
// a class, where a look-ahead would not be an option).
constexpr char kNotWordMembers[] = R"([^\p{Alphabetic}\p{M}\p{Nd}\p{Pc}\x{200C}\x{200D}])";
constexpr char kNotSpaceMembers[] =
    R"([^\x09-\x0D\x20\x{85}\x{A0}\x{1680}\x{2000}-\x{200A}\x{2028}\x{2029}\x{202F}\x{205F}\x{3000}])";

// The PCRE2 spelling of `\w` `\W` `\s` `\S`, or empty when PCRE2 already
// reads the escape as Rust does. `in_class` picks the form whose members are
// spliced into a class rather than standing alone. `\d` and `\D` need no
// translation: PCRE2's `\d` is `\p{Nd}`, which is Rust's. `\b` and `\B` are
// left alone too; they are defined in terms of `\w`, so the few code points on
// which the two `\w` sets differ make a boundary differ as well — see the
// report accompanying this file.
std::string escape_replacement(char e, bool in_class) {
  switch (e) {
    case 'w': return in_class ? kWordMembers : kWordClass;
    case 'W':
      return in_class ? std::string(kNotWordMembers) : "[^" + std::string(kWordMembers) + "]";
    case 's': return in_class ? kSpaceMembers : kSpaceClass;
    case 'S':
      return in_class ? std::string(kNotSpaceMembers) : "[^" + std::string(kSpaceMembers) + "]";
    default: return {};
  }
}

bool is_hex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

unsigned hex_value(char c) {
  if (c >= '0' && c <= '9') return static_cast<unsigned>(c - '0');
  if (c >= 'a' && c <= 'f') return static_cast<unsigned>(c - 'a' + 10);
  return static_cast<unsigned>(c - 'A' + 10);
}

// Rust's braced code point escape `\u{2500}` / `\x{2500}` becomes PCRE2's
// `\x{2500}`. `i` is at the backslash; on success `i` moves past the closing
// brace and the translated escape is appended.
bool translate_codepoint_escape(std::string_view pattern, size_t& i, std::string& out,
                                std::string& error) {
  size_t close = pattern.find('}', i + 3);
  bool valid = close != std::string_view::npos && close > i + 3;
  char32_t cp = 0;
  for (size_t k = i + 3; valid && k < close; ++k) {
    if (!is_hex(pattern[k]) || cp > 0x10FFFF / 16) {
      valid = false;
      break;
    }
    cp = cp * 16 + hex_value(pattern[k]);
  }
  if (!valid || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
    error = fmt::format(
        "regex parse error:\n    {}\n    {}^^^^^\nerror: hexadecimal literal is not a Unicode "
        "scalar value",
        std::string(pattern), std::string(i, ' '));
    return false;
  }
  out += fmt::format("\\x{{{:x}}}", static_cast<uint32_t>(cp));
  i = close + 1;
  return true;
}

// A look-around, which the regex crate does not have and PCRE2 does: refused,
// so that a pattern means in C++ exactly what it means in Rust.
bool reject_lookaround(std::string_view pattern, size_t i, std::string& error) {
  char d = pattern[i + 2];
  size_t width = 3;
  bool look = d == '=' || d == '!';
  if (!look && d == '<' && i + 3 < pattern.size() &&
      (pattern[i + 3] == '=' || pattern[i + 3] == '!')) {
    look = true;
    width = 4;
  }
  if (!look) return true;
  error = fmt::format(
      "regex parse error:\n    {}\n    {}{}\nerror: look-around, including look-ahead and "
      "look-behind, is not supported",
      std::string(pattern), std::string(i, ' '), std::string(width, '^'));
  return false;
}

// The pattern as PCRE2 should read it. Rust's syntax PCRE2 lacks is rewritten
// (`\u{..}`; `\w` `\W` `\s` `\S` to their exact Rust sets) or refused (class
// set operations, look-around); every other byte is passed through untouched.
bool translate_pattern(std::string_view pattern, std::string& out, std::string& error) {
  out.clear();
  out.reserve(pattern.size());
  size_t n = pattern.size();
  // Inside a class only set operations are refused and only the class escapes
  // are rewritten; PCRE2 reads a leading `]` as a member, as Rust does.
  bool in_class = false;
  for (size_t i = 0; i < n;) {
    char c = pattern[i];
    if (c == '\\' && i + 1 < n) {
      char e = pattern[i + 1];
      if ((e == 'u' || e == 'U') && i + 2 < n && pattern[i + 2] == '{') {
        if (!translate_codepoint_escape(pattern, i, out, error)) return false;
        continue;
      }
      if (e == 'x' && i + 2 < n && pattern[i + 2] == '{') {
        // PCRE2 spells `\x{..}` the same way; only the scalar check differs.
        if (!translate_codepoint_escape(pattern, i, out, error)) return false;
        continue;
      }
      if (!in_class && (e == 'u' || e == 'U')) {
        // `\uFFFF` without braces is Rust's four-digit form; PCRE2 has no \u.
        if (i + 5 < n && is_hex(pattern[i + 2]) && is_hex(pattern[i + 3]) &&
            is_hex(pattern[i + 4]) && is_hex(pattern[i + 5])) {
          uint32_t cpv = 0;
          for (size_t k = i + 2; k < i + 6; ++k) cpv = cpv * 16 + hex_value(pattern[k]);
          out += fmt::format("\\x{{{:x}}}", cpv);
          i += 6;
          continue;
        }
      }
      std::string rep = escape_replacement(e, in_class);
      if (!rep.empty()) {
        out += rep;
        i += 2;
        continue;
      }
      if (in_class && (e == 'b' || e == 'B')) {
        // `[\b]` is a backspace in PCRE2 and an error in Rust.
        error = fmt::format(
            "regex parse error:\n    {}\n    {}^^\nerror: invalid escape sequence found in "
            "character class",
            std::string(pattern), std::string(i, ' '));
        return false;
      }
      out += c;
      out += e;
      i += 2;
      continue;
    }
    if (in_class) {
      if (c == ']') {
        in_class = false;
        out += c;
        ++i;
        continue;
      }
      char d = c, e = i + 1 < n ? pattern[i + 1] : '\0';
      if ((d == '&' && e == '&') || (d == '-' && e == '-') || (d == '~' && e == '~')) {
        error = fmt::format(
            "regex parse error:\n    {}\n    {}^^\nerror: class set operations are not supported "
            "by PCRE2",
            std::string(pattern), std::string(i, ' '));
        return false;
      }
      out += c;
      ++i;
      continue;
    }
    if (c == '[') {
      in_class = true;
      out += c;
      ++i;
      continue;
    }
    if (c == '(' && i + 2 < n && pattern[i + 1] == '?' && !reject_lookaround(pattern, i, error)) {
      return false;
    }
    out += c;
    ++i;
  }
  return true;
}

// PCRE2's own diagnosis, laid out the way the regex crate lays out a parse
// error, so a caller printing the error prints something of the same shape.
std::string pcre2_error_message(int errcode, PCRE2_SIZE erroffset, std::string_view pattern) {
  PCRE2_UCHAR buf[512];
  int rc = pcre2_get_error_message(errcode, buf, sizeof buf);
  std::string msg = rc >= 0 ? std::string(reinterpret_cast<const char*>(buf))
                            : fmt::format("PCRE2 error {}", errcode);
  size_t off = static_cast<size_t>(erroffset);
  if (off <= pattern.size()) {
    return fmt::format("regex parse error:\n    {}\n    {}^\nerror: {}", std::string(pattern),
                       std::string(off, ' '), msg);
  }
  return fmt::format("regex parse error: error: {}", msg);
}

// ---- PCRE2 handles ----------------------------------------------------------

struct CodeDeleter {
  void operator()(pcre2_code* c) const {
    if (c) pcre2_code_free(c);
  }
};
struct MatchDataDeleter {
  void operator()(pcre2_match_data* m) const {
    if (m) pcre2_match_data_free(m);
  }
};
using Code = std::unique_ptr<pcre2_code, CodeDeleter>;
using MatchData = std::unique_ptr<pcre2_match_data, MatchDataDeleter>;
using Span = std::pair<size_t, size_t>;
using Names = std::vector<std::pair<std::string, size_t>>;

// regex::escape's set: `is_meta_character` in regex-syntax.
bool is_meta_character(char c) {
  switch (c) {
    case '\\':
    case '.':
    case '+':
    case '*':
    case '?':
    case '(':
    case ')':
    case '|':
    case '[':
    case ']':
    case '{':
    case '}':
    case '^':
    case '$':
    case '#':
    case '&':
    case '-':
    case '~':
      return true;
    default:
      return false;
  }
}

// A capture reference that is a run of digits, parsed the way
// `str::parse::<usize>` parses it: an all-digit reference that overflows is not
// a group number, and is then looked up as a name and expands to nothing.
std::optional<size_t> parse_index(std::string_view digits) {
  if (digits.empty()) return std::nullopt;
  size_t value = 0;
  for (char c : digits) {
    if (c < '0' || c > '9') return std::nullopt;
    size_t d = static_cast<size_t>(c - '0');
    if (value > (static_cast<size_t>(-1) - d) / 10) return std::nullopt;  // overflow
    value = value * 10 + d;
  }
  return value;
}

}  // namespace

// ---- Regex::Impl ------------------------------------------------------------

struct Regex::Impl {
  Code code;
  bool utf = true;  // regex::Regex (UTF mode) vs regex::bytes::Regex
  size_t caps = 1;
  std::shared_ptr<const Names> names;

  size_t group_count() const { return caps; }

  // Compile `pattern`; on failure returns null and fills `error`.
  //
  // Both variants are Unicode: the regex crate's `bytes::Regex` reads the same
  // pattern syntax as `Regex` (its `\w` `\s` and `.` are Unicode by default
  // too) and differs only in the haystack it accepts. PCRE2_MATCH_INVALID_UTF
  // is what lets the bytes variant search arbitrary bytes: a byte that does not
  // decode is never matched by a class or by `.`, exactly as regex-automata
  // treats a non-UTF-8 byte. Without it PCRE2 refuses such a haystack outright.
  static std::shared_ptr<Impl> create(std::string_view pattern, bool utf, std::string& error) {
    std::string translated;
    if (!translate_pattern(pattern, translated, error)) return nullptr;
    int errcode = 0;
    PCRE2_SIZE erroffset = 0;
    uint32_t options = PCRE2_DOLLAR_ENDONLY | PCRE2_ALT_CIRCUMFLEX | PCRE2_UTF | PCRE2_UCP;
    if (!utf) options |= PCRE2_MATCH_INVALID_UTF;
    pcre2_code* raw = pcre2_compile(reinterpret_cast<PCRE2_SPTR>(translated.data()),
                                    translated.size(), options, &errcode, &erroffset, nullptr);
    if (!raw) {
      error = pcre2_error_message(errcode, erroffset, pattern);
      return nullptr;
    }
    auto impl = std::make_shared<Impl>();
    impl->code.reset(raw);
    impl->utf = utf;
    uint32_t capcount = 0;
    pcre2_pattern_info(raw, PCRE2_INFO_CAPTURECOUNT, &capcount);
    impl->caps = static_cast<size_t>(capcount) + 1;

    auto names = std::make_shared<Names>();
    uint32_t count = 0, entry = 0;
    PCRE2_SPTR table = nullptr;
    pcre2_pattern_info(raw, PCRE2_INFO_NAMECOUNT, &count);
    pcre2_pattern_info(raw, PCRE2_INFO_NAMEENTRYSIZE, &entry);
    pcre2_pattern_info(raw, PCRE2_INFO_NAMETABLE, &table);
    for (uint32_t k = 0; table != nullptr && k < count; ++k) {
      const PCRE2_UCHAR* e = table + k * entry;
      size_t index = (static_cast<size_t>(e[0]) << 8) | static_cast<size_t>(e[1]);
      names->emplace_back(std::string(reinterpret_cast<const char*>(e + 2)), index);
    }
    std::sort(names->begin(), names->end(),
              [](const auto& a, const auto& b) { return a.second < b.second; });
    impl->names = names;
    return impl;
  }

  // One search from `start`. The whole haystack is given to PCRE2, so that
  // look-behind and `\b` see the context on both sides; PCRE2_NOTBOL keeps `^`
  // from matching at a start offset that is not the start of the subject, as
  // Rust's engines do.
  //
  // A start offset inside a code point is where the iteration rule can land.
  // Under PCRE2_UTF that is an error, so the offset is stepped up to the next
  // boundary first; under PCRE2_MATCH_INVALID_UTF PCRE2 accepts it and reports
  // nothing from inside the character, which is the same answer.
  std::optional<Span> search_at(std::string_view s, size_t start, pcre2_match_data* md) const {
    if (start > s.size()) return std::nullopt;
    if (utf && start < s.size() && is_cont(static_cast<unsigned char>(s[start]))) {
      start = next_char_start(s, start);
    }
    uint32_t options = start > 0 ? PCRE2_NOTBOL : 0;
    int rc = pcre2_match(code.get(), reinterpret_cast<PCRE2_SPTR>(s.data()), s.size(), start,
                         options, md, nullptr);
    if (rc < 0) return std::nullopt;  // NOMATCH, and any other error
    PCRE2_SIZE* ov = pcre2_get_ovector_pointer(md);
    if (ov[0] == PCRE2_UNSET || ov[1] == PCRE2_UNSET) return std::nullopt;
    return Span{static_cast<size_t>(ov[0]), static_cast<size_t>(ov[1])};
  }

  // regex_automata's `Searcher::advance`. `start` is where the next search
  // begins and `last_end` the previous match's end (nullopt before the first
  // match); both are advanced here.
  std::optional<Span> advance(std::string_view s, size_t& start, std::optional<size_t>& last_end,
                              pcre2_match_data* md) const {
    for (;;) {
      auto span = search_at(s, start, md);
      if (!span) return std::nullopt;
      if (span->first == span->second && last_end && span->second == *last_end) {
        // Empty, and it starts where the previous match ended: make progress
        // and keep the matches from overlapping.
        if (start >= s.size()) return std::nullopt;
        ++start;
        continue;
      }
      start = span->second;
      last_end = span->second;
      return span;
    }
  }

  // The span of every group of the match held in `md`.
  std::vector<std::optional<Span>> spans_of(pcre2_match_data* md) const {
    PCRE2_SIZE* ov = pcre2_get_ovector_pointer(md);
    std::vector<std::optional<Span>> out(caps);
    for (size_t i = 0; i < caps; ++i) {
      if (ov[2 * i] != PCRE2_UNSET && ov[2 * i + 1] != PCRE2_UNSET) {
        out[i] = Span{static_cast<size_t>(ov[2 * i]), static_cast<size_t>(ov[2 * i + 1])};
      }
    }
    return out;
  }
};

// ---- construction -----------------------------------------------------------

Result<Regex> Regex::new_(std::string_view pattern) {
  std::string error;
  auto impl = Impl::create(pattern, true, error);
  if (!impl) return Err(Error::msg(std::move(error)));
  Regex re;
  re.impl_ = std::move(impl);
  re.pattern_ = std::string(pattern);
  return re;
}

Result<Regex> Regex::new_bytes(std::string_view pattern) {
  std::string error;
  auto impl = Impl::create(pattern, false, error);
  if (!impl) return Err(Error::msg(std::move(error)));
  Regex re;
  re.impl_ = std::move(impl);
  re.pattern_ = std::string(pattern);
  return re;
}

Regex::Regex(std::string_view pattern) {
  auto r = new_(pattern);
  if (r.is_err()) {
    rtk::panic("called `Result::unwrap()` on an `Err` value: " + r.error().to_string_debug());
  }
  *this = std::move(r).value();
}

Regex::~Regex() = default;

size_t Regex::captures_len() const { return impl_ ? impl_->group_count() : 0; }

bool Regex::is_match(std::string_view s) const {
  if (!impl_) return false;
  auto md = MatchData(pcre2_match_data_create_from_pattern(impl_->code.get(), nullptr));
  return impl_->search_at(s, 0, md.get()).has_value();
}

std::optional<Match> Regex::find(std::string_view s) const { return find_at(s, 0); }

std::optional<Match> Regex::find_at(std::string_view s, size_t start) const {
  if (!impl_) return std::nullopt;
  auto md = MatchData(pcre2_match_data_create_from_pattern(impl_->code.get(), nullptr));
  auto span = impl_->search_at(s, start, md.get());
  if (!span) return std::nullopt;
  return Match(s, span->first, span->second);
}

// The three loops over matches below all walk like Rust's iterators: each
// search starts at the previous match's end and the empty-match rule of
// `Impl::advance` applies.

std::vector<Match> Regex::find_iter(std::string_view s) const {
  std::vector<Match> out;
  if (!impl_) return out;
  auto md = MatchData(pcre2_match_data_create_from_pattern(impl_->code.get(), nullptr));
  size_t start = 0;
  std::optional<size_t> last_end;
  while (auto span = impl_->advance(s, start, last_end, md.get())) {
    out.emplace_back(s, span->first, span->second);
  }
  return out;
}

std::optional<Captures> Regex::captures(std::string_view s) const {
  if (!impl_) return std::nullopt;
  auto md = MatchData(pcre2_match_data_create_from_pattern(impl_->code.get(), nullptr));
  auto span = impl_->search_at(s, 0, md.get());
  if (!span) return std::nullopt;
  Captures caps;
  caps.h_ = s;
  caps.spans_ = impl_->spans_of(md.get());
  caps.names_ = impl_->names;
  return caps;
}

std::vector<Captures> Regex::captures_iter(std::string_view s) const {
  std::vector<Captures> out;
  if (!impl_) return out;
  auto md = MatchData(pcre2_match_data_create_from_pattern(impl_->code.get(), nullptr));
  size_t start = 0;
  std::optional<size_t> last_end;
  while (auto span = impl_->advance(s, start, last_end, md.get())) {
    Captures caps;
    caps.h_ = s;
    caps.spans_ = impl_->spans_of(md.get());
    caps.names_ = impl_->names;
    out.push_back(std::move(caps));
  }
  return out;
}

namespace {

// Regex::replacen's loop over the matches already found by `captures_iter`:
// every match up to `limit` (0 = all) is replaced by what `f` returns, with the
// text between the previous match's end and this match's start copied as it is.
std::string splice(std::string_view s, const std::vector<Captures>& matches, size_t limit,
                   const std::function<std::string(const Captures&)>& f) {
  std::string out;
  out.reserve(s.size());
  size_t last = 0;
  size_t count = 0;
  for (const auto& caps : matches) {
    if (limit > 0 && count >= limit) break;
    auto whole = caps.get(0);
    if (!whole) continue;
    out.append(s.substr(last, whole->start() - last));
    out += f(caps);
    last = whole->end();
    ++count;
  }
  out.append(s.substr(last));
  return out;
}

}  // namespace

std::string Regex::replacen(std::string_view s, size_t limit, std::string_view rep) const {
  if (!impl_) return std::string(s);
  return splice(s, captures_iter(s), limit,
                [rep](const Captures& caps) { return caps.expand(rep); });
}

std::string Regex::replace_all(std::string_view s, std::string_view rep) const {
  return replacen(s, 0, rep);
}

std::string Regex::replace(std::string_view s, std::string_view rep) const {
  return replacen(s, 1, rep);
}

std::string Regex::replace_all_fn(std::string_view s,
                                  const std::function<std::string(const Captures&)>& f) const {
  if (!impl_) return std::string(s);
  return splice(s, captures_iter(s), 0, f);
}

std::string Regex::replace_fn(std::string_view s,
                              const std::function<std::string(const Captures&)>& f) const {
  if (!impl_) return std::string(s);
  return splice(s, captures_iter(s), 1, f);
}

std::string Regex::replace_all_literal(std::string_view s, std::string_view rep) const {
  if (!impl_) return std::string(s);
  return splice(s, captures_iter(s), 0, [rep](const Captures&) { return std::string(rep); });
}

// Regex::split and Regex::splitn, as regex-automata's `meta::Split` walks the
// matches: the piece before each match, then whatever follows the last one, so
// a match at the very end leaves a trailing empty piece.
std::vector<std::string_view> Regex::split(std::string_view s) const {
  std::vector<std::string_view> out;
  if (!impl_) {
    out.push_back(s);
    return out;
  }
  auto md = MatchData(pcre2_match_data_create_from_pattern(impl_->code.get(), nullptr));
  size_t start = 0;
  size_t last = 0;
  std::optional<size_t> last_end;
  while (auto span = impl_->advance(s, start, last_end, md.get())) {
    out.push_back(s.substr(last, span->first - last));
    last = span->second;
  }
  out.push_back(s.substr(last));
  return out;
}

std::vector<std::string_view> Regex::splitn(std::string_view s, size_t limit) const {
  std::vector<std::string_view> out;
  if (limit == 0) return out;
  if (!impl_) {
    out.push_back(s);
    return out;
  }
  auto md = MatchData(pcre2_match_data_create_from_pattern(impl_->code.get(), nullptr));
  size_t start = 0;
  size_t last = 0;
  std::optional<size_t> last_end;
  // `limit - 1` splits, then the rest of the haystack as the last piece.
  while (out.size() + 1 < limit) {
    auto span = impl_->advance(s, start, last_end, md.get());
    if (!span) break;
    out.push_back(s.substr(last, span->first - last));
    last = span->second;
  }
  out.push_back(s.substr(last));
  return out;
}

// ---- Captures ---------------------------------------------------------------

std::optional<Match> Captures::get(size_t i) const {
  if (i >= spans_.size() || !spans_[i]) return std::nullopt;
  return Match(h_, spans_[i]->first, spans_[i]->second);
}

std::optional<Match> Captures::name(std::string_view n) const {
  if (!names_) return std::nullopt;
  for (const auto& entry : *names_) {
    if (entry.first == n) return get(entry.second);
  }
  return std::nullopt;
}

std::string_view Captures::operator[](size_t i) const {
  auto m = get(i);
  if (!m) rtk::panic(fmt::format("no group at index '{}'", i));
  return m->as_str();
}

std::string_view Captures::operator[](std::string_view n) const {
  auto m = name(n);
  if (!m) rtk::panic(fmt::format("no group named '{}'", n));
  return m->as_str();
}

// regex-automata's `interpolate::string`: `$name` takes the longest run of
// [_0-9A-Za-z], `${name}` is the braced form, `$$` is a literal `$`, a `$` that
// begins no reference stays as it is, and a reference to a group that does not
// exist or did not take part expands to nothing.
std::string Captures::expand(std::string_view replacement) const {
  std::string dst;
  dst.reserve(replacement.size());
  size_t n = replacement.size();
  size_t i = 0;
  auto append_group = [this, &dst](size_t index) {
    if (auto m = get(index)) dst.append(m->as_str());
  };
  auto append_name = [this, &dst, &append_group](std::string_view name) {
    if (!names_) return;
    for (const auto& entry : *names_) {
      if (entry.first == name) {
        append_group(entry.second);
        return;
      }
    }
  };
  while (i < n) {
    size_t dollar = replacement.find('$', i);
    if (dollar == std::string_view::npos) break;
    dst.append(replacement.substr(i, dollar - i));
    i = dollar;
    if (i + 1 < n && replacement[i + 1] == '$') {
      dst += '$';
      i += 2;
      continue;
    }
    size_t ref_start = i + 1;
    if (ref_start < n && replacement[ref_start] == '{') {
      size_t close = replacement.find('}', ref_start + 1);
      if (close == std::string_view::npos) {
        dst += '$';
        ++i;
        continue;
      }
      std::string_view ref = replacement.substr(ref_start + 1, close - ref_start - 1);
      if (auto index = parse_index(ref)) {
        append_group(*index);
      } else {
        append_name(ref);
      }
      i = close + 1;
      continue;
    }
    size_t ref_end = ref_start;
    while (ref_end < n && is_word_byte(replacement[ref_end])) ++ref_end;
    if (ref_end == ref_start) {
      dst += '$';
      ++i;
      continue;
    }
    std::string_view ref = replacement.substr(ref_start, ref_end - ref_start);
    if (auto index = parse_index(ref)) {
      append_group(*index);
    } else {
      append_name(ref);
    }
    i = ref_end;
  }
  dst.append(replacement.substr(i));
  return dst;
}

// ---- RegexSet ---------------------------------------------------------------

RegexSet::RegexSet(const std::vector<std::string>& patterns) {
  auto r = new_(patterns);
  if (r.is_err()) rtk::panic(r.error().to_string());
  *this = std::move(r).value();
}

Result<RegexSet> RegexSet::new_(const std::vector<std::string>& patterns) {
  RegexSet set;
  set.patterns_ = patterns;
  set.regexes_.reserve(patterns.size());
  for (const auto& p : patterns) set.regexes_.push_back(RTK_TRY(Regex::new_(p)));
  return set;
}

bool RegexSet::is_match(std::string_view s) const {
  for (const auto& re : regexes_) {
    if (re.is_match(s)) return true;
  }
  return false;
}

std::vector<size_t> RegexSet::matches(std::string_view s) const {
  std::vector<size_t> out;
  for (size_t i = 0; i < regexes_.size(); ++i) {
    if (regexes_[i].is_match(s)) out.push_back(i);
  }
  return out;
}

// ---- regex::escape ----------------------------------------------------------

std::string regex_escape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + s.size() / 4);
  for (char c : s) {
    if (is_meta_character(c)) out += '\\';
    out += c;
  }
  return out;
}

}  // namespace rtk
