// Rust `str`/`String`/`char` semantics over UTF-8 std::string.
//
// Translated from the Rust standard library, which is the specification here:
// core/src/str/pattern.rs (the pattern searchers), core/src/str/iter.rs
// (SplitInternal and the iterator adapters), core/src/str/mod.rs (the `str`
// methods), core/src/fmt/mod.rs (Debug for str), core/src/char/methods.rs
// (escape_debug, the classification methods), alloc/src/str.rs
// (to_lowercase/to_uppercase) and core/src/unicode/ (the property and case
// tables they read).
//
// The Unicode data is Rust's own: Unicode 17.0 as of rustc 1.96. utf8proc 2.9.0
// ships Unicode 15.1, so it supplies the general category and the simple case
// mappings only, and the tables below hold every codepoint where Rust and
// utf8proc disagree. They were produced by dumping each property from Rust and
// from utf8proc and diffing the two sets.
#include "compat/str.hpp"

#include <utf8proc.h>

#include <array>
#include <charconv>
#include <cstddef>
#include <iterator>
#include <limits>
#include <string>
#include <system_error>

#include "compat/result.hpp"

namespace rtk::str {

namespace {

struct CharRange {
  char32_t lo;
  char32_t hi;
};

constexpr bool in_ranges(const CharRange* r, size_t n, char32_t c) {
  size_t lo = 0;
  size_t hi = n;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (c < r[mid].lo) {
      hi = mid;
    } else if (c > r[mid].hi) {
      lo = mid + 1;
    } else {
      return true;
    }
  }
  return false;
}

template <size_t N>
constexpr bool in_ranges(const CharRange (&r)[N], char32_t c) {
  return in_ranges(r, N, c);
}

// One entry of conversions::to_lower / to_upper: a char and the up to three
// chars it maps to (Rust's [char; 3], zero-terminated).
struct CaseMap {
  char32_t cp;
  char32_t to[3];
};

constexpr const CaseMap* find_case(const CaseMap* arr, size_t n, char32_t cp) {
  size_t lo = 0;
  size_t hi = n;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (arr[mid].cp < cp) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  if (lo < n && arr[lo].cp == cp) return &arr[lo];
  return nullptr;
}

// ---- Unicode tables ------------------------------------------------------
//
// Rust 1.96 uses Unicode 17.0 and utf8proc 2.9.0 here uses 15.1, so each
// property is utf8proc's general category plus the deltas below. The deltas
// were obtained by dumping the property from Rust and diffing.

// White_Space, 25 codepoints (char::is_whitespace)
constexpr CharRange kWhiteSpace[] = {
    {0x9, 0xd}, {0x20, 0x20}, {0x85, 0x85}, {0xa0, 0xa0}, {0x1680, 0x1680}, {0x2000, 0x200a},
    {0x2028, 0x2029}, {0x202f, 0x202f}, {0x205f, 0x205f}, {0x3000, 0x3000},
};

// 10459 codepoints in L*/Nl's complement that are Alphabetic (Other_Alphabetic, Unicode 16-17)
constexpr CharRange kAlphabeticAdd[] = {
    {0x345, 0x345}, {0x363, 0x36f}, {0x5b0, 0x5bd}, {0x5bf, 0x5bf}, {0x5c1, 0x5c2},
    {0x5c4, 0x5c5}, {0x5c7, 0x5c7}, {0x610, 0x61a}, {0x64b, 0x657}, {0x659, 0x65f},
    {0x670, 0x670}, {0x6d6, 0x6dc}, {0x6e1, 0x6e4}, {0x6e7, 0x6e8}, {0x6ed, 0x6ed},
    {0x711, 0x711}, {0x730, 0x73f}, {0x7a6, 0x7b0}, {0x816, 0x817}, {0x81b, 0x823},
    {0x825, 0x827}, {0x829, 0x82c}, {0x88f, 0x88f}, {0x897, 0x897}, {0x8d4, 0x8df},
    {0x8e3, 0x8e9}, {0x8f0, 0x903}, {0x93a, 0x93b}, {0x93e, 0x94c}, {0x94e, 0x94f},
    {0x955, 0x957}, {0x962, 0x963}, {0x981, 0x983}, {0x9be, 0x9c4}, {0x9c7, 0x9c8},
    {0x9cb, 0x9cc}, {0x9d7, 0x9d7}, {0x9e2, 0x9e3}, {0xa01, 0xa03}, {0xa3e, 0xa42},
    {0xa47, 0xa48}, {0xa4b, 0xa4c}, {0xa51, 0xa51}, {0xa70, 0xa71}, {0xa75, 0xa75},
    {0xa81, 0xa83}, {0xabe, 0xac5}, {0xac7, 0xac9}, {0xacb, 0xacc}, {0xae2, 0xae3},
    {0xafa, 0xafc}, {0xb01, 0xb03}, {0xb3e, 0xb44}, {0xb47, 0xb48}, {0xb4b, 0xb4c},
    {0xb56, 0xb57}, {0xb62, 0xb63}, {0xb82, 0xb82}, {0xbbe, 0xbc2}, {0xbc6, 0xbc8},
    {0xbca, 0xbcc}, {0xbd7, 0xbd7}, {0xc00, 0xc04}, {0xc3e, 0xc44}, {0xc46, 0xc48},
    {0xc4a, 0xc4c}, {0xc55, 0xc56}, {0xc5c, 0xc5c}, {0xc62, 0xc63}, {0xc81, 0xc83},
    {0xcbe, 0xcc4}, {0xcc6, 0xcc8}, {0xcca, 0xccc}, {0xcd5, 0xcd6}, {0xcdc, 0xcdc},
    {0xce2, 0xce3}, {0xcf3, 0xcf3}, {0xd00, 0xd03}, {0xd3e, 0xd44}, {0xd46, 0xd48},
    {0xd4a, 0xd4c}, {0xd57, 0xd57}, {0xd62, 0xd63}, {0xd81, 0xd83}, {0xdcf, 0xdd4},
    {0xdd6, 0xdd6}, {0xdd8, 0xddf}, {0xdf2, 0xdf3}, {0xe31, 0xe31}, {0xe34, 0xe3a},
    {0xe4d, 0xe4d}, {0xeb1, 0xeb1}, {0xeb4, 0xeb9}, {0xebb, 0xebc}, {0xecd, 0xecd},
    {0xf71, 0xf83}, {0xf8d, 0xf97}, {0xf99, 0xfbc}, {0x102b, 0x1036}, {0x1038, 0x1038},
    {0x103b, 0x103e}, {0x1056, 0x1059}, {0x105e, 0x1060}, {0x1062, 0x1064}, {0x1067, 0x106d},
    {0x1071, 0x1074}, {0x1082, 0x108d}, {0x108f, 0x108f}, {0x109a, 0x109d}, {0x1712, 0x1713},
    {0x1732, 0x1733}, {0x1752, 0x1753}, {0x1772, 0x1773}, {0x17b6, 0x17c8}, {0x1885, 0x1886},
    {0x18a9, 0x18a9}, {0x1920, 0x192b}, {0x1930, 0x1938}, {0x1a17, 0x1a1b}, {0x1a55, 0x1a5e},
    {0x1a61, 0x1a74}, {0x1abf, 0x1ac0}, {0x1acc, 0x1ace}, {0x1b00, 0x1b04}, {0x1b35, 0x1b43},
    {0x1b80, 0x1b82}, {0x1ba1, 0x1ba9}, {0x1bac, 0x1bad}, {0x1be7, 0x1bf1}, {0x1c24, 0x1c36},
    {0x1c89, 0x1c8a}, {0x1dd3, 0x1df4}, {0x24b6, 0x24e9}, {0x2de0, 0x2dff}, {0xa674, 0xa67b},
    {0xa69e, 0xa69f}, {0xa7cb, 0xa7cf}, {0xa7d2, 0xa7d2}, {0xa7d4, 0xa7d4}, {0xa7da, 0xa7dc},
    {0xa7f1, 0xa7f1}, {0xa802, 0xa802}, {0xa80b, 0xa80b}, {0xa823, 0xa827}, {0xa880, 0xa881},
    {0xa8b4, 0xa8c3}, {0xa8c5, 0xa8c5}, {0xa8ff, 0xa8ff}, {0xa926, 0xa92a}, {0xa947, 0xa952},
    {0xa980, 0xa983}, {0xa9b4, 0xa9bf}, {0xa9e5, 0xa9e5}, {0xaa29, 0xaa36}, {0xaa43, 0xaa43},
    {0xaa4c, 0xaa4d}, {0xaa7b, 0xaa7d}, {0xaab0, 0xaab0}, {0xaab2, 0xaab4}, {0xaab7, 0xaab8},
    {0xaabe, 0xaabe}, {0xaaeb, 0xaaef}, {0xaaf5, 0xaaf5}, {0xabe3, 0xabea}, {0xfb1e, 0xfb1e},
    {0x10376, 0x1037a}, {0x105c0, 0x105f3}, {0x10940, 0x10959}, {0x10a01, 0x10a03},
    {0x10a05, 0x10a06}, {0x10a0c, 0x10a0f}, {0x10d24, 0x10d27}, {0x10d4a, 0x10d65},
    {0x10d69, 0x10d69}, {0x10d6f, 0x10d85}, {0x10eab, 0x10eac}, {0x10ec2, 0x10ec7},
    {0x10efa, 0x10efc}, {0x11000, 0x11002}, {0x11038, 0x11045}, {0x11073, 0x11074},
    {0x11080, 0x11082}, {0x110b0, 0x110b8}, {0x110c2, 0x110c2}, {0x11100, 0x11102},
    {0x11127, 0x11132}, {0x11145, 0x11146}, {0x11180, 0x11182}, {0x111b3, 0x111bf},
    {0x111ce, 0x111cf}, {0x1122c, 0x11234}, {0x11237, 0x11237}, {0x1123e, 0x1123e},
    {0x11241, 0x11241}, {0x112df, 0x112e8}, {0x11300, 0x11303}, {0x1133e, 0x11344},
    {0x11347, 0x11348}, {0x1134b, 0x1134c}, {0x11357, 0x11357}, {0x11362, 0x11363},
    {0x11380, 0x11389}, {0x1138b, 0x1138b}, {0x1138e, 0x1138e}, {0x11390, 0x113b5},
    {0x113b7, 0x113c0}, {0x113c2, 0x113c2}, {0x113c5, 0x113c5}, {0x113c7, 0x113ca},
    {0x113cc, 0x113cd}, {0x113d1, 0x113d1}, {0x113d3, 0x113d3}, {0x11435, 0x11441},
    {0x11443, 0x11445}, {0x114b0, 0x114c1}, {0x115af, 0x115b5}, {0x115b8, 0x115be},
    {0x115dc, 0x115dd}, {0x11630, 0x1163e}, {0x11640, 0x11640}, {0x116ab, 0x116b5},
    {0x1171d, 0x1172a}, {0x1182c, 0x11838}, {0x11930, 0x11935}, {0x11937, 0x11938},
    {0x1193b, 0x1193c}, {0x11940, 0x11940}, {0x11942, 0x11942}, {0x119d1, 0x119d7},
    {0x119da, 0x119df}, {0x119e4, 0x119e4}, {0x11a01, 0x11a0a}, {0x11a35, 0x11a39},
    {0x11a3b, 0x11a3e}, {0x11a51, 0x11a5b}, {0x11a8a, 0x11a97}, {0x11b60, 0x11b67},
    {0x11bc0, 0x11be0}, {0x11c2f, 0x11c36}, {0x11c38, 0x11c3e}, {0x11c92, 0x11ca7},
    {0x11ca9, 0x11cb6}, {0x11d31, 0x11d36}, {0x11d3a, 0x11d3a}, {0x11d3c, 0x11d3d},
    {0x11d3f, 0x11d41}, {0x11d43, 0x11d43}, {0x11d47, 0x11d47}, {0x11d8a, 0x11d8e},
    {0x11d90, 0x11d91}, {0x11d93, 0x11d96}, {0x11db0, 0x11ddb}, {0x11ef3, 0x11ef6},
    {0x11f00, 0x11f01}, {0x11f03, 0x11f03}, {0x11f34, 0x11f3a}, {0x11f3e, 0x11f40},
    {0x13460, 0x143fa}, {0x16100, 0x1612e}, {0x16d40, 0x16d6c}, {0x16ea0, 0x16eb8},
    {0x16ebb, 0x16ed3}, {0x16f4f, 0x16f4f}, {0x16f51, 0x16f87}, {0x16f8f, 0x16f92},
    {0x16ff0, 0x16ff6}, {0x187f8, 0x187ff}, {0x18cff, 0x18cff}, {0x18d09, 0x18d1e},
    {0x18d80, 0x18df2}, {0x1bc9e, 0x1bc9e}, {0x1e000, 0x1e006}, {0x1e008, 0x1e018},
    {0x1e01b, 0x1e021}, {0x1e023, 0x1e024}, {0x1e026, 0x1e02a}, {0x1e08f, 0x1e08f},
    {0x1e5d0, 0x1e5ed}, {0x1e5f0, 0x1e5f0}, {0x1e6c0, 0x1e6de}, {0x1e6e0, 0x1e6f5},
    {0x1e6fe, 0x1e6ff}, {0x1e947, 0x1e947}, {0x1f130, 0x1f149}, {0x1f150, 0x1f169},
    {0x1f170, 0x1f189}, {0x2b73a, 0x2b73f}, {0x2cea2, 0x2cead}, {0x323b0, 0x33479},
};

// 93 codepoints numeric beyond Nd/Nl/No (Unicode 16-17 additions)
constexpr CharRange kNumAdd[] = {
    {0x10d40, 0x10d49}, {0x116d0, 0x116e3}, {0x11bf0, 0x11bf9}, {0x11de0, 0x11de9},
    {0x16130, 0x16139}, {0x16d70, 0x16d79}, {0x16ff4, 0x16ff6}, {0x1ccf0, 0x1ccf9},
    {0x1e5f1, 0x1e5fa},
};

// 175 codepoints Uppercase beyond category Lu
constexpr CharRange kUpperAdd[] = {
    {0x1c89, 0x1c89}, {0x2160, 0x216f}, {0x24b6, 0x24cf}, {0xa7cb, 0xa7cc}, {0xa7ce, 0xa7ce},
    {0xa7d2, 0xa7d2}, {0xa7d4, 0xa7d4}, {0xa7da, 0xa7da}, {0xa7dc, 0xa7dc}, {0x10d50, 0x10d65},
    {0x16ea0, 0x16eb8}, {0x1f130, 0x1f149}, {0x1f150, 0x1f169}, {0x1f170, 0x1f189},
};

// 363 codepoints Lowercase beyond category Ll (Lo/Lm with the Lowercase property)
constexpr CharRange kLowerAdd[] = {
    {0xaa, 0xaa}, {0xba, 0xba}, {0x2b0, 0x2b8}, {0x2c0, 0x2c1}, {0x2e0, 0x2e4}, {0x345, 0x345},
    {0x37a, 0x37a}, {0x10fc, 0x10fc}, {0x1c8a, 0x1c8a}, {0x1d2c, 0x1d6a}, {0x1d78, 0x1d78},
    {0x1d9b, 0x1dbf}, {0x2071, 0x2071}, {0x207f, 0x207f}, {0x2090, 0x209c}, {0x2170, 0x217f},
    {0x24d0, 0x24e9}, {0x2c7c, 0x2c7d}, {0xa69c, 0xa69d}, {0xa770, 0xa770}, {0xa7cd, 0xa7cd},
    {0xa7cf, 0xa7cf}, {0xa7db, 0xa7db}, {0xa7f1, 0xa7f4}, {0xa7f8, 0xa7f9}, {0xab5c, 0xab5f},
    {0xab69, 0xab69}, {0x10780, 0x10780}, {0x10783, 0x10785}, {0x10787, 0x107b0},
    {0x107b2, 0x107ba}, {0x10d70, 0x10d85}, {0x16ebb, 0x16ed3}, {0x1e030, 0x1e06d},
};

// 1 codepoints category Ll that are not Lowercase
constexpr CharRange kLowerDel[] = {
    {0x295, 0x295},
};

// 9989 codepoints utf8proc calls unassigned/control but Rust prints (Unicode 16-17)
constexpr CharRange kPrintableAdd[] = {
    {0x20, 0x20}, {0x88f, 0x88f}, {0x897, 0x897}, {0xc5c, 0xc5c}, {0xcdc, 0xcdc},
    {0x1acf, 0x1add}, {0x1ae0, 0x1aeb}, {0x1b4e, 0x1b4f}, {0x1b7f, 0x1b7f}, {0x1c89, 0x1c8a},
    {0x20c1, 0x20c1}, {0x2427, 0x2429}, {0x2b96, 0x2b96}, {0x31e4, 0x31e5}, {0xa7cb, 0xa7cf},
    {0xa7d2, 0xa7d2}, {0xa7d4, 0xa7d4}, {0xa7da, 0xa7dc}, {0xa7f1, 0xa7f1}, {0xfbc3, 0xfbd2},
    {0xfd90, 0xfd91}, {0xfdc8, 0xfdce}, {0x105c0, 0x105f3}, {0x10940, 0x10959},
    {0x10d40, 0x10d65}, {0x10d69, 0x10d85}, {0x10d8e, 0x10d8f}, {0x10ec2, 0x10ec7},
    {0x10ed0, 0x10ed8}, {0x10efa, 0x10efc}, {0x11380, 0x11389}, {0x1138b, 0x1138b},
    {0x1138e, 0x1138e}, {0x11390, 0x113b5}, {0x113b7, 0x113c0}, {0x113c2, 0x113c2},
    {0x113c5, 0x113c5}, {0x113c7, 0x113ca}, {0x113cc, 0x113d5}, {0x113d7, 0x113d8},
    {0x113e1, 0x113e2}, {0x116d0, 0x116e3}, {0x11b60, 0x11b67}, {0x11bc0, 0x11be1},
    {0x11bf0, 0x11bf9}, {0x11db0, 0x11ddb}, {0x11de0, 0x11de9}, {0x11f5a, 0x11f5a},
    {0x13460, 0x143fa}, {0x16100, 0x16139}, {0x16d40, 0x16d79}, {0x16ea0, 0x16eb8},
    {0x16ebb, 0x16ed3}, {0x16ff2, 0x16ff6}, {0x187f8, 0x187ff}, {0x18cff, 0x18cff},
    {0x18d09, 0x18d1e}, {0x18d80, 0x18df2}, {0x1cc00, 0x1ccfc}, {0x1cd00, 0x1ceb3},
    {0x1ceba, 0x1ced0}, {0x1cee0, 0x1cef0}, {0x1e5d0, 0x1e5fa}, {0x1e5ff, 0x1e5ff},
    {0x1e6c0, 0x1e6de}, {0x1e6e0, 0x1e6f5}, {0x1e6fe, 0x1e6ff}, {0x1f6d8, 0x1f6d8},
    {0x1f777, 0x1f77a}, {0x1f8b2, 0x1f8bb}, {0x1f8c0, 0x1f8c1}, {0x1f8d0, 0x1f8d8},
    {0x1fa54, 0x1fa57}, {0x1fa89, 0x1fa8a}, {0x1fa8e, 0x1fa8f}, {0x1fabe, 0x1fabe},
    {0x1fac6, 0x1fac6}, {0x1fac8, 0x1fac8}, {0x1facd, 0x1facd}, {0x1fadc, 0x1fadc},
    {0x1fadf, 0x1fadf}, {0x1fae9, 0x1faea}, {0x1faef, 0x1faef}, {0x1fbcb, 0x1fbef},
    {0x1fbfa, 0x1fbfa}, {0x2b73a, 0x2b73f}, {0x2cea2, 0x2cead}, {0x323b0, 0x33479},
};

// 2048 codepoints utf8proc prints but Rust escapes (surrogates, which are not scalars)
constexpr CharRange kPrintableDel[] = {
    {0xd800, 0xdfff},
};

// 138 codepoints Grapheme_Extend beyond Mn/Me
constexpr CharRange kGraphemeExtendAdd[] = {
    {0x897, 0x897}, {0x9be, 0x9be}, {0x9d7, 0x9d7}, {0xb3e, 0xb3e}, {0xb57, 0xb57},
    {0xbbe, 0xbbe}, {0xbd7, 0xbd7}, {0xcc0, 0xcc0}, {0xcc2, 0xcc2}, {0xcc7, 0xcc8},
    {0xcca, 0xccb}, {0xcd5, 0xcd6}, {0xd3e, 0xd3e}, {0xd57, 0xd57}, {0xdcf, 0xdcf},
    {0xddf, 0xddf}, {0x1715, 0x1715}, {0x1734, 0x1734}, {0x1acf, 0x1add}, {0x1ae0, 0x1aeb},
    {0x1b35, 0x1b35}, {0x1b3b, 0x1b3b}, {0x1b3d, 0x1b3d}, {0x1b43, 0x1b44}, {0x1baa, 0x1baa},
    {0x1bf2, 0x1bf3}, {0x302e, 0x302f}, {0xa953, 0xa953}, {0xa9c0, 0xa9c0}, {0xff9e, 0xff9f},
    {0x10d69, 0x10d6d}, {0x10efa, 0x10efc}, {0x111c0, 0x111c0}, {0x11235, 0x11235},
    {0x1133e, 0x1133e}, {0x1134d, 0x1134d}, {0x11357, 0x11357}, {0x113b8, 0x113b8},
    {0x113bb, 0x113c0}, {0x113c2, 0x113c2}, {0x113c5, 0x113c5}, {0x113c7, 0x113c9},
    {0x113ce, 0x113d0}, {0x113d2, 0x113d2}, {0x113e1, 0x113e2}, {0x114b0, 0x114b0},
    {0x114bd, 0x114bd}, {0x115af, 0x115af}, {0x116b6, 0x116b6}, {0x11930, 0x11930},
    {0x1193d, 0x1193d}, {0x11b60, 0x11b60}, {0x11b62, 0x11b64}, {0x11b66, 0x11b66},
    {0x11f41, 0x11f41}, {0x11f5a, 0x11f5a}, {0x1611e, 0x16129}, {0x1612d, 0x1612f},
    {0x16ff0, 0x16ff1}, {0x1d165, 0x1d166}, {0x1d16d, 0x1d172}, {0x1e5ee, 0x1e5ef},
    {0x1e6e3, 0x1e6e3}, {0x1e6e6, 0x1e6e6}, {0x1e6ee, 0x1e6ef}, {0x1e6f5, 0x1e6f5},
};

// 1 codepoints Mn/Me that are not Grapheme_Extend
constexpr CharRange kGraphemeExtendDel[] = {
    {0x1171e, 0x1171e},
};

// 102 codepoints Case_Ignorable beyond Mn/Me/Cf/Lm/Sk
constexpr CharRange kCaseIgnorableAdd[] = {
    {0xb7, 0xb7}, {0x387, 0x387}, {0x55f, 0x55f}, {0x5f4, 0x5f4}, {0x897, 0x897},
    {0x1acf, 0x1add}, {0x1ae0, 0x1aeb}, {0x2018, 0x2019}, {0x2024, 0x2024}, {0x2027, 0x2027},
    {0xa7f1, 0xa7f1}, {0xfe13, 0xfe13}, {0xfe52, 0xfe52}, {0xfe55, 0xfe55}, {0xff07, 0xff07},
    {0xff0e, 0xff0e}, {0xff1a, 0xff1a}, {0x10d4e, 0x10d4e}, {0x10d69, 0x10d6d},
    {0x10d6f, 0x10d6f}, {0x10ec5, 0x10ec5}, {0x10efa, 0x10efc}, {0x113bb, 0x113c0},
    {0x113ce, 0x113ce}, {0x113d0, 0x113d0}, {0x113d2, 0x113d2}, {0x113e1, 0x113e2},
    {0x11b60, 0x11b60}, {0x11b62, 0x11b64}, {0x11b66, 0x11b66}, {0x11dd9, 0x11dd9},
    {0x11f5a, 0x11f5a}, {0x1611e, 0x16129}, {0x1612d, 0x1612f}, {0x16d40, 0x16d42},
    {0x16d6b, 0x16d6c}, {0x16ff2, 0x16ff3}, {0x1e5ee, 0x1e5ef}, {0x1e6e3, 0x1e6e3},
    {0x1e6e6, 0x1e6e6}, {0x1e6ee, 0x1e6ef}, {0x1e6f5, 0x1e6f5}, {0x1e6ff, 0x1e6ff},
};

// 1 codepoints that set that are not Case_Ignorable
constexpr CharRange kCaseIgnorableDel[] = {
    {0x1171e, 0x1171e},
};

// 1 codepoint lowercases to more than one char (conversions::to_lower)
constexpr CaseMap kLowerMulti[] = {
    {0x130, {0x69, 0x307, 0x0}},
};

// 55 one-to-one lowercase mappings utf8proc 15.1 lacks
constexpr CaseMap kLowerMapAdd[] = {
    {0x1c89, {0x1c8a, 0x0, 0x0}}, {0xa7cb, {0x264, 0x0, 0x0}}, {0xa7cc, {0xa7cd, 0x0, 0x0}},
    {0xa7ce, {0xa7cf, 0x0, 0x0}}, {0xa7d2, {0xa7d3, 0x0, 0x0}}, {0xa7d4, {0xa7d5, 0x0, 0x0}},
    {0xa7da, {0xa7db, 0x0, 0x0}}, {0xa7dc, {0x19b, 0x0, 0x0}}, {0x10d50, {0x10d70, 0x0, 0x0}},
    {0x10d51, {0x10d71, 0x0, 0x0}}, {0x10d52, {0x10d72, 0x0, 0x0}},
    {0x10d53, {0x10d73, 0x0, 0x0}}, {0x10d54, {0x10d74, 0x0, 0x0}},
    {0x10d55, {0x10d75, 0x0, 0x0}}, {0x10d56, {0x10d76, 0x0, 0x0}},
    {0x10d57, {0x10d77, 0x0, 0x0}}, {0x10d58, {0x10d78, 0x0, 0x0}},
    {0x10d59, {0x10d79, 0x0, 0x0}}, {0x10d5a, {0x10d7a, 0x0, 0x0}},
    {0x10d5b, {0x10d7b, 0x0, 0x0}}, {0x10d5c, {0x10d7c, 0x0, 0x0}},
    {0x10d5d, {0x10d7d, 0x0, 0x0}}, {0x10d5e, {0x10d7e, 0x0, 0x0}},
    {0x10d5f, {0x10d7f, 0x0, 0x0}}, {0x10d60, {0x10d80, 0x0, 0x0}},
    {0x10d61, {0x10d81, 0x0, 0x0}}, {0x10d62, {0x10d82, 0x0, 0x0}},
    {0x10d63, {0x10d83, 0x0, 0x0}}, {0x10d64, {0x10d84, 0x0, 0x0}},
    {0x10d65, {0x10d85, 0x0, 0x0}}, {0x16ea0, {0x16ebb, 0x0, 0x0}},
    {0x16ea1, {0x16ebc, 0x0, 0x0}}, {0x16ea2, {0x16ebd, 0x0, 0x0}},
    {0x16ea3, {0x16ebe, 0x0, 0x0}}, {0x16ea4, {0x16ebf, 0x0, 0x0}},
    {0x16ea5, {0x16ec0, 0x0, 0x0}}, {0x16ea6, {0x16ec1, 0x0, 0x0}},
    {0x16ea7, {0x16ec2, 0x0, 0x0}}, {0x16ea8, {0x16ec3, 0x0, 0x0}},
    {0x16ea9, {0x16ec4, 0x0, 0x0}}, {0x16eaa, {0x16ec5, 0x0, 0x0}},
    {0x16eab, {0x16ec6, 0x0, 0x0}}, {0x16eac, {0x16ec7, 0x0, 0x0}},
    {0x16ead, {0x16ec8, 0x0, 0x0}}, {0x16eae, {0x16ec9, 0x0, 0x0}},
    {0x16eaf, {0x16eca, 0x0, 0x0}}, {0x16eb0, {0x16ecb, 0x0, 0x0}},
    {0x16eb1, {0x16ecc, 0x0, 0x0}}, {0x16eb2, {0x16ecd, 0x0, 0x0}},
    {0x16eb3, {0x16ece, 0x0, 0x0}}, {0x16eb4, {0x16ecf, 0x0, 0x0}},
    {0x16eb5, {0x16ed0, 0x0, 0x0}}, {0x16eb6, {0x16ed1, 0x0, 0x0}},
    {0x16eb7, {0x16ed2, 0x0, 0x0}}, {0x16eb8, {0x16ed3, 0x0, 0x0}},
};

// 102 codepoints uppercase to more than one char (conversions::to_upper)
constexpr CaseMap kUpperMulti[] = {
    {0xdf, {0x53, 0x53, 0x0}}, {0x149, {0x2bc, 0x4e, 0x0}}, {0x1f0, {0x4a, 0x30c, 0x0}},
    {0x390, {0x399, 0x308, 0x301}}, {0x3b0, {0x3a5, 0x308, 0x301}},
    {0x587, {0x535, 0x552, 0x0}}, {0x1e96, {0x48, 0x331, 0x0}}, {0x1e97, {0x54, 0x308, 0x0}},
    {0x1e98, {0x57, 0x30a, 0x0}}, {0x1e99, {0x59, 0x30a, 0x0}}, {0x1e9a, {0x41, 0x2be, 0x0}},
    {0x1f50, {0x3a5, 0x313, 0x0}}, {0x1f52, {0x3a5, 0x313, 0x300}},
    {0x1f54, {0x3a5, 0x313, 0x301}}, {0x1f56, {0x3a5, 0x313, 0x342}},
    {0x1f80, {0x1f08, 0x399, 0x0}}, {0x1f81, {0x1f09, 0x399, 0x0}},
    {0x1f82, {0x1f0a, 0x399, 0x0}}, {0x1f83, {0x1f0b, 0x399, 0x0}},
    {0x1f84, {0x1f0c, 0x399, 0x0}}, {0x1f85, {0x1f0d, 0x399, 0x0}},
    {0x1f86, {0x1f0e, 0x399, 0x0}}, {0x1f87, {0x1f0f, 0x399, 0x0}},
    {0x1f88, {0x1f08, 0x399, 0x0}}, {0x1f89, {0x1f09, 0x399, 0x0}},
    {0x1f8a, {0x1f0a, 0x399, 0x0}}, {0x1f8b, {0x1f0b, 0x399, 0x0}},
    {0x1f8c, {0x1f0c, 0x399, 0x0}}, {0x1f8d, {0x1f0d, 0x399, 0x0}},
    {0x1f8e, {0x1f0e, 0x399, 0x0}}, {0x1f8f, {0x1f0f, 0x399, 0x0}},
    {0x1f90, {0x1f28, 0x399, 0x0}}, {0x1f91, {0x1f29, 0x399, 0x0}},
    {0x1f92, {0x1f2a, 0x399, 0x0}}, {0x1f93, {0x1f2b, 0x399, 0x0}},
    {0x1f94, {0x1f2c, 0x399, 0x0}}, {0x1f95, {0x1f2d, 0x399, 0x0}},
    {0x1f96, {0x1f2e, 0x399, 0x0}}, {0x1f97, {0x1f2f, 0x399, 0x0}},
    {0x1f98, {0x1f28, 0x399, 0x0}}, {0x1f99, {0x1f29, 0x399, 0x0}},
    {0x1f9a, {0x1f2a, 0x399, 0x0}}, {0x1f9b, {0x1f2b, 0x399, 0x0}},
    {0x1f9c, {0x1f2c, 0x399, 0x0}}, {0x1f9d, {0x1f2d, 0x399, 0x0}},
    {0x1f9e, {0x1f2e, 0x399, 0x0}}, {0x1f9f, {0x1f2f, 0x399, 0x0}},
    {0x1fa0, {0x1f68, 0x399, 0x0}}, {0x1fa1, {0x1f69, 0x399, 0x0}},
    {0x1fa2, {0x1f6a, 0x399, 0x0}}, {0x1fa3, {0x1f6b, 0x399, 0x0}},
    {0x1fa4, {0x1f6c, 0x399, 0x0}}, {0x1fa5, {0x1f6d, 0x399, 0x0}},
    {0x1fa6, {0x1f6e, 0x399, 0x0}}, {0x1fa7, {0x1f6f, 0x399, 0x0}},
    {0x1fa8, {0x1f68, 0x399, 0x0}}, {0x1fa9, {0x1f69, 0x399, 0x0}},
    {0x1faa, {0x1f6a, 0x399, 0x0}}, {0x1fab, {0x1f6b, 0x399, 0x0}},
    {0x1fac, {0x1f6c, 0x399, 0x0}}, {0x1fad, {0x1f6d, 0x399, 0x0}},
    {0x1fae, {0x1f6e, 0x399, 0x0}}, {0x1faf, {0x1f6f, 0x399, 0x0}},
    {0x1fb2, {0x1fba, 0x399, 0x0}}, {0x1fb3, {0x391, 0x399, 0x0}},
    {0x1fb4, {0x386, 0x399, 0x0}}, {0x1fb6, {0x391, 0x342, 0x0}},
    {0x1fb7, {0x391, 0x342, 0x399}}, {0x1fbc, {0x391, 0x399, 0x0}},
    {0x1fc2, {0x1fca, 0x399, 0x0}}, {0x1fc3, {0x397, 0x399, 0x0}},
    {0x1fc4, {0x389, 0x399, 0x0}}, {0x1fc6, {0x397, 0x342, 0x0}},
    {0x1fc7, {0x397, 0x342, 0x399}}, {0x1fcc, {0x397, 0x399, 0x0}},
    {0x1fd2, {0x399, 0x308, 0x300}}, {0x1fd3, {0x399, 0x308, 0x301}},
    {0x1fd6, {0x399, 0x342, 0x0}}, {0x1fd7, {0x399, 0x308, 0x342}},
    {0x1fe2, {0x3a5, 0x308, 0x300}}, {0x1fe3, {0x3a5, 0x308, 0x301}},
    {0x1fe4, {0x3a1, 0x313, 0x0}}, {0x1fe6, {0x3a5, 0x342, 0x0}},
    {0x1fe7, {0x3a5, 0x308, 0x342}}, {0x1ff2, {0x1ffa, 0x399, 0x0}},
    {0x1ff3, {0x3a9, 0x399, 0x0}}, {0x1ff4, {0x38f, 0x399, 0x0}}, {0x1ff6, {0x3a9, 0x342, 0x0}},
    {0x1ff7, {0x3a9, 0x342, 0x399}}, {0x1ffc, {0x3a9, 0x399, 0x0}}, {0xfb00, {0x46, 0x46, 0x0}},
    {0xfb01, {0x46, 0x49, 0x0}}, {0xfb02, {0x46, 0x4c, 0x0}}, {0xfb03, {0x46, 0x46, 0x49}},
    {0xfb04, {0x46, 0x46, 0x4c}}, {0xfb05, {0x53, 0x54, 0x0}}, {0xfb06, {0x53, 0x54, 0x0}},
    {0xfb13, {0x544, 0x546, 0x0}}, {0xfb14, {0x544, 0x535, 0x0}}, {0xfb15, {0x544, 0x53b, 0x0}},
    {0xfb16, {0x54e, 0x546, 0x0}}, {0xfb17, {0x544, 0x53d, 0x0}},
};

// 55 one-to-one uppercase mappings utf8proc 15.1 lacks
constexpr CaseMap kUpperMapAdd[] = {
    {0x19b, {0xa7dc, 0x0, 0x0}}, {0x264, {0xa7cb, 0x0, 0x0}}, {0x1c8a, {0x1c89, 0x0, 0x0}},
    {0xa7cd, {0xa7cc, 0x0, 0x0}}, {0xa7cf, {0xa7ce, 0x0, 0x0}}, {0xa7d3, {0xa7d2, 0x0, 0x0}},
    {0xa7d5, {0xa7d4, 0x0, 0x0}}, {0xa7db, {0xa7da, 0x0, 0x0}}, {0x10d70, {0x10d50, 0x0, 0x0}},
    {0x10d71, {0x10d51, 0x0, 0x0}}, {0x10d72, {0x10d52, 0x0, 0x0}},
    {0x10d73, {0x10d53, 0x0, 0x0}}, {0x10d74, {0x10d54, 0x0, 0x0}},
    {0x10d75, {0x10d55, 0x0, 0x0}}, {0x10d76, {0x10d56, 0x0, 0x0}},
    {0x10d77, {0x10d57, 0x0, 0x0}}, {0x10d78, {0x10d58, 0x0, 0x0}},
    {0x10d79, {0x10d59, 0x0, 0x0}}, {0x10d7a, {0x10d5a, 0x0, 0x0}},
    {0x10d7b, {0x10d5b, 0x0, 0x0}}, {0x10d7c, {0x10d5c, 0x0, 0x0}},
    {0x10d7d, {0x10d5d, 0x0, 0x0}}, {0x10d7e, {0x10d5e, 0x0, 0x0}},
    {0x10d7f, {0x10d5f, 0x0, 0x0}}, {0x10d80, {0x10d60, 0x0, 0x0}},
    {0x10d81, {0x10d61, 0x0, 0x0}}, {0x10d82, {0x10d62, 0x0, 0x0}},
    {0x10d83, {0x10d63, 0x0, 0x0}}, {0x10d84, {0x10d64, 0x0, 0x0}},
    {0x10d85, {0x10d65, 0x0, 0x0}}, {0x16ebb, {0x16ea0, 0x0, 0x0}},
    {0x16ebc, {0x16ea1, 0x0, 0x0}}, {0x16ebd, {0x16ea2, 0x0, 0x0}},
    {0x16ebe, {0x16ea3, 0x0, 0x0}}, {0x16ebf, {0x16ea4, 0x0, 0x0}},
    {0x16ec0, {0x16ea5, 0x0, 0x0}}, {0x16ec1, {0x16ea6, 0x0, 0x0}},
    {0x16ec2, {0x16ea7, 0x0, 0x0}}, {0x16ec3, {0x16ea8, 0x0, 0x0}},
    {0x16ec4, {0x16ea9, 0x0, 0x0}}, {0x16ec5, {0x16eaa, 0x0, 0x0}},
    {0x16ec6, {0x16eab, 0x0, 0x0}}, {0x16ec7, {0x16eac, 0x0, 0x0}},
    {0x16ec8, {0x16ead, 0x0, 0x0}}, {0x16ec9, {0x16eae, 0x0, 0x0}},
    {0x16eca, {0x16eaf, 0x0, 0x0}}, {0x16ecb, {0x16eb0, 0x0, 0x0}},
    {0x16ecc, {0x16eb1, 0x0, 0x0}}, {0x16ecd, {0x16eb2, 0x0, 0x0}},
    {0x16ece, {0x16eb3, 0x0, 0x0}}, {0x16ecf, {0x16eb4, 0x0, 0x0}},
    {0x16ed0, {0x16eb5, 0x0, 0x0}}, {0x16ed1, {0x16eb6, 0x0, 0x0}},
    {0x16ed2, {0x16eb7, 0x0, 0x0}}, {0x16ed3, {0x16eb8, 0x0, 0x0}},
};


constexpr utf8proc_int32_t kCn = UTF8PROC_CATEGORY_CN;
constexpr utf8proc_int32_t kCc = UTF8PROC_CATEGORY_CC;
constexpr utf8proc_int32_t kCf = UTF8PROC_CATEGORY_CF;
constexpr utf8proc_int32_t kCs = UTF8PROC_CATEGORY_CS;
constexpr utf8proc_int32_t kCo = UTF8PROC_CATEGORY_CO;
constexpr utf8proc_int32_t kZl = UTF8PROC_CATEGORY_ZL;
constexpr utf8proc_int32_t kZp = UTF8PROC_CATEGORY_ZP;
constexpr utf8proc_int32_t kZs = UTF8PROC_CATEGORY_ZS;
constexpr utf8proc_int32_t kLu = UTF8PROC_CATEGORY_LU;
constexpr utf8proc_int32_t kLl = UTF8PROC_CATEGORY_LL;
constexpr utf8proc_int32_t kLt = UTF8PROC_CATEGORY_LT;
constexpr utf8proc_int32_t kLm = UTF8PROC_CATEGORY_LM;
constexpr utf8proc_int32_t kLo = UTF8PROC_CATEGORY_LO;
constexpr utf8proc_int32_t kMn = UTF8PROC_CATEGORY_MN;
constexpr utf8proc_int32_t kMe = UTF8PROC_CATEGORY_ME;
constexpr utf8proc_int32_t kNd = UTF8PROC_CATEGORY_ND;
constexpr utf8proc_int32_t kNl = UTF8PROC_CATEGORY_NL;
constexpr utf8proc_int32_t kNo = UTF8PROC_CATEGORY_NO;
constexpr utf8proc_int32_t kSk = UTF8PROC_CATEGORY_SK;

utf8proc_int32_t category(char32_t c) {
  if (c > 0x10ffff) return kCn;
  return utf8proc_category(static_cast<utf8proc_int32_t>(c));
}

// char::is_whitespace: ' ' and U+0009..=U+000D are hard-coded there, the rest is
// White_Space.
bool white_space(char32_t c) {
  if (c == ' ') return true;
  if (c >= 0x9 && c <= 0xd) return true;
  if (c < 0x85) return false;
  return in_ranges(kWhiteSpace, c);
}

// The byte index of the char containing byte `i` (i < s.size()).
size_t char_start_before(sv s, size_t i) {
  size_t k = i;
  while (k > 0 && (static_cast<unsigned char>(s[k]) & 0xc0) == 0x80) --k;
  return k;
}

}  // namespace

// ---- char classification ---------------------------------------------------

bool is_whitespace(char32_t c) { return white_space(c); }

bool is_alphabetic(char32_t c) {
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) return true;
  if (c <= 0xa9) return false;
  // Alphabetic = L* | Nl | Other_Alphabetic; the category gives the first two
  // terms and kAlphabeticAdd the rest.
  utf8proc_int32_t cat = category(c);
  if (cat == kLu || cat == kLl || cat == kLt || cat == kLm || cat == kLo || cat == kNl) return true;
  return in_ranges(kAlphabeticAdd, c);
}

bool is_numeric(char32_t c) {
  if (c >= '0' && c <= '9') return true;
  if (c <= 0xb1) return false;
  utf8proc_int32_t cat = category(c);
  if (cat == kNd || cat == kNl || cat == kNo) return true;
  return in_ranges(kNumAdd, c);
}

bool is_alphanumeric(char32_t c) {
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return true;
  if (c <= 0xa9) return false;
  return is_alphabetic(c) || is_numeric(c);
}

bool is_uppercase(char32_t c) {
  if (c >= 'A' && c <= 'Z') return true;
  if (c <= 0xbf) return false;
  if (category(c) == kLu) return true;
  return in_ranges(kUpperAdd, c);
}

bool is_lowercase(char32_t c) {
  if (c >= 'a' && c <= 'z') return true;
  if (c <= 0xa9) return false;
  if (in_ranges(kLowerDel, c)) return false;
  if (category(c) == kLl) return true;
  return in_ranges(kLowerAdd, c);
}

bool is_control(char32_t c) {
  // Cc can never change, so Rust hard-codes it: U+0000..=U+001F, U+007F..=U+009F.
  return c <= 0x1f || (c >= 0x7f && c <= 0x9f);
}

std::optional<uint32_t> to_digit(char32_t c, uint32_t radix) {
  if (radix < 2 || radix > 36) {
    rtk::panic("to_digit: invalid radix -- radix must be in the range 2 to 36 inclusive");
  }
  // char::to_digit's arithmetic, in u32 with the same wrapping.
  constexpr uint32_t kMask = ~static_cast<uint32_t>(0x20);
  uint32_t value;
  if (c > '9' && radix > 10) {
    value = ((static_cast<uint32_t>(c) - static_cast<uint32_t>('A')) & kMask) + 10;
  } else {
    value = static_cast<uint32_t>(c) - static_cast<uint32_t>('0');
  }
  if (value < radix) return value;
  return std::nullopt;
}

size_t len_utf8(char32_t c) {
  if (c < 0x80) return 1;
  if (c < 0x800) return 2;
  if (c < 0x10000) return 3;
  return 4;
}

std::string from_char(char32_t c) {
  std::string out;
  if (c < 0x80) {
    out.push_back(static_cast<char>(c));
  } else if (c < 0x800) {
    out.push_back(static_cast<char>(0xc0 | (c >> 6)));
    out.push_back(static_cast<char>(0x80 | (c & 0x3f)));
  } else if (c < 0x10000) {
    out.push_back(static_cast<char>(0xe0 | (c >> 12)));
    out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (c & 0x3f)));
  } else {
    out.push_back(static_cast<char>(0xf0 | (c >> 18)));
    out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (c & 0x3f)));
  }
  return out;
}

// ---- decoding ---------------------------------------------------------------

bool is_char_boundary(sv s, size_t i) {
  if (i == 0) return true;
  if (i >= s.size()) return i == s.size();
  return (static_cast<unsigned char>(s[i]) & 0xc0) != 0x80;
}

std::pair<char32_t, size_t> decode_at(sv s, size_t i) {
  unsigned char b = static_cast<unsigned char>(s[i]);
  if (b < 0x80) return {b, 1};
  size_t len;
  char32_t cp;
  if (b >= 0xc2 && b <= 0xdf) {
    len = 2;
    cp = b & 0x1f;
  } else if (b >= 0xe0 && b <= 0xef) {
    len = 3;
    cp = b & 0x0f;
  } else if (b >= 0xf0 && b <= 0xf4) {
    len = 4;
    cp = b & 0x07;
  } else {
    // Not the lead byte of a valid UTF-8 sequence; nothing to decode.
    return {0xfffd, 1};
  }
  if (i + len > s.size()) return {0xfffd, 1};
  for (size_t k = 1; k < len; ++k) {
    unsigned char nb = static_cast<unsigned char>(s[i + k]);
    if ((nb & 0xc0) != 0x80) return {0xfffd, 1};
    cp = (cp << 6) | (nb & 0x3f);
  }
  return {cp, len};
}

std::vector<char32_t> chars(sv s) {
  std::vector<char32_t> out;
  size_t i = 0;
  while (i < s.size()) {
    auto [c, n] = decode_at(s, i);
    out.push_back(c);
    i += n;
  }
  return out;
}

std::vector<std::pair<size_t, char32_t>> char_indices(sv s) {
  std::vector<std::pair<size_t, char32_t>> out;
  size_t i = 0;
  while (i < s.size()) {
    auto [c, n] = decode_at(s, i);
    out.emplace_back(i, c);
    i += n;
  }
  return out;
}

size_t char_count(sv s) {
  size_t i = 0;
  size_t n = 0;
  while (i < s.size()) {
    i += decode_at(s, i).second;
    ++n;
  }
  return n;
}

std::optional<char32_t> first_char(sv s) {
  if (s.empty()) return std::nullopt;
  return decode_at(s, 0).first;
}

std::optional<char32_t> last_char(sv s) {
  if (s.empty()) return std::nullopt;
  return decode_at(s, char_start_before(s, s.size() - 1)).first;
}

std::optional<char32_t> nth_char(sv s, size_t n) {
  size_t i = 0;
  while (i < s.size()) {
    auto [c, len] = decode_at(s, i);
    if (n == 0) return c;
    --n;
    i += len;
  }
  return std::nullopt;
}

size_t byte_index_of_char(sv s, size_t n) {
  size_t i = 0;
  while (i < s.size()) {
    if (n == 0) return i;
    --n;
    i += decode_at(s, i).second;
  }
  return s.size();
}

std::string take_chars(sv s, size_t n) { return std::string(s.substr(0, byte_index_of_char(s, n))); }

std::string skip_chars(sv s, size_t n) { return std::string(s.substr(byte_index_of_char(s, n))); }

std::string rev_chars(sv s) {
  std::string out;
  size_t end = s.size();
  while (end > 0) {
    size_t i = char_start_before(s, end - 1);
    out.append(s.substr(i, end - i));
    end = i;
  }
  return out;
}

size_t floor_char_boundary(sv s, size_t i) {
  if (i > s.size()) rtk::panic("floor_char_boundary: index out of bounds");
  size_t j = i;
  while (j > 0 && !is_char_boundary(s, j)) --j;
  return j;
}

size_t ceil_char_boundary(sv s, size_t i) {
  if (i > s.size()) rtk::panic("ceil_char_boundary: index out of bounds");
  size_t j = i;
  while (j < s.size() && !is_char_boundary(s, j)) ++j;
  return j;
}

sv slice(sv s, size_t a, size_t b) {
  if (b == sv::npos) b = s.size();
  if (a > b) {
    rtk::panic("slice index starts at " + std::to_string(a) + " but ends at " + std::to_string(b));
  }
  if (b > s.size()) {
    rtk::panic("range end index " + std::to_string(b) + " out of range for slice of length " +
               std::to_string(s.size()));
  }
  if (!is_char_boundary(s, a) || !is_char_boundary(s, b)) {
    rtk::panic("byte index is not a char boundary");
  }
  return s.substr(a, b - a);
}

std::optional<sv> get(sv s, size_t a, size_t b) {
  if (b == sv::npos) b = s.size();
  if (a > b || b > s.size()) return std::nullopt;
  if (!is_char_boundary(s, a) || !is_char_boundary(s, b)) return std::nullopt;
  return s.substr(a, b - a);
}

// ---- padding ----------------------------------------------------------------

namespace {

// format!("{:<w$}") / {:>w$} / {:^w$}: the width counts chars, and centre
// alignment puts the extra pad on the right.
std::string pad_to(sv s, size_t width, char32_t fill, int align) {
  size_t len = char_count(s);
  if (len >= width) return std::string(s);
  size_t pad = width - len;
  size_t left = align < 0 ? 0 : align == 0 ? pad / 2 : pad;
  size_t right = pad - left;
  std::string f = from_char(fill);
  std::string out;
  for (size_t i = 0; i < left; ++i) out.append(f);
  out.append(s);
  for (size_t i = 0; i < right; ++i) out.append(f);
  return out;
}

}  // namespace

std::string pad_left_align(sv s, size_t width, char32_t fill) { return pad_to(s, width, fill, -1); }
std::string pad_right_align(sv s, size_t width, char32_t fill) { return pad_to(s, width, fill, 1); }
std::string pad_center(sv s, size_t width, char32_t fill) { return pad_to(s, width, fill, 0); }

// ---- UTF-8 validation and lossy decoding ------------------------------------

bool is_valid_utf8(sv bytes) {
  size_t i = 0;
  size_t n = bytes.size();
  while (i < n) {
    unsigned char b = static_cast<unsigned char>(bytes[i]);
    if (b < 0x80) {
      ++i;
      continue;
    }
    size_t len;
    char32_t cp;
    if (b >= 0xc2 && b <= 0xdf) {
      len = 2;
      cp = b & 0x1f;
    } else if (b >= 0xe0 && b <= 0xef) {
      len = 3;
      cp = b & 0x0f;
    } else if (b >= 0xf0 && b <= 0xf4) {
      len = 4;
      cp = b & 0x07;
    } else {
      return false;
    }
    if (i + len > n) return false;
    for (size_t k = 1; k < len; ++k) {
      unsigned char nb = static_cast<unsigned char>(bytes[i + k]);
      if ((nb & 0xc0) != 0x80) return false;
      cp = (cp << 6) | (nb & 0x3f);
    }
    if (len == 3 && cp < 0x800) return false;
    if (len == 4 && cp < 0x10000) return false;
    if (cp > 0x10ffff) return false;
    if (cp >= 0xd800 && cp <= 0xdfff) return false;
    i += len;
  }
  return true;
}

std::string from_utf8_lossy(sv bytes) {
  // String::from_utf8_lossy: every maximal invalid subpart becomes one U+FFFD.
  // Rust's decoder consumes the longest prefix that is still a valid prefix of
  // some sequence, which the narrowed first-continuation-byte ranges below give.
  static constexpr char kReplacement[] = "\xef\xbf\xbd";
  std::string out;
  out.reserve(bytes.size());
  const size_t n = bytes.size();
  size_t i = 0;
  size_t valid_start = 0;
  while (i < n) {
    unsigned char b = static_cast<unsigned char>(bytes[i]);
    if (b < 0x80) {
      ++i;
      continue;
    }
    size_t want;
    if (b >= 0xc2 && b <= 0xdf) {
      want = 2;
    } else if (b >= 0xe0 && b <= 0xef) {
      want = 3;
    } else if (b >= 0xf0 && b <= 0xf4) {
      want = 4;
    } else {
      // An illegal lead byte is a one-byte invalid subpart.
      out.append(bytes.substr(valid_start, i - valid_start));
      out.append(kReplacement);
      ++i;
      valid_start = i;
      continue;
    }
    size_t k = 1;
    bool ok = true;
    for (; k < want; ++k) {
      if (i + k >= n) {
        ok = false;
        break;
      }
      unsigned char nb = static_cast<unsigned char>(bytes[i + k]);
      if (k == 1) {
        // For the sequences that would encode a surrogate, an overlong form or
        // a value above U+10FFFF, the first continuation byte's range narrows.
        bool bad = b == 0xe0   ? nb < 0xa0
                   : b == 0xed ? nb > 0x9f
                   : b == 0xf0 ? nb < 0x90
                   : b == 0xf4 ? nb > 0x8f
                               : false;
        if (bad) {
          ok = false;
          break;
        }
      }
      if ((nb & 0xc0) != 0x80) {
        ok = false;
        break;
      }
    }
    if (ok) {
      i += want;
      continue;
    }
    out.append(bytes.substr(valid_start, i - valid_start));
    out.append(kReplacement);
    // The invalid subpart is the lead byte plus the continuation bytes that were
    // still valid prefixes of it.
    i += k;
    valid_start = i;
  }
  out.append(bytes.substr(valid_start));
  return out;
}

// ---- trimming ----------------------------------------------------------------

sv trim(sv s) {
  size_t start = 0;
  while (start < s.size()) {
    auto [c, n] = decode_at(s, start);
    if (!white_space(c)) break;
    start += n;
  }
  size_t end = s.size();
  while (end > start) {
    size_t i = char_start_before(s, end - 1);
    if (!white_space(decode_at(s, i).first)) break;
    end = i;
  }
  return s.substr(start, end - start);
}

sv trim_start(sv s) {
  size_t start = 0;
  while (start < s.size()) {
    auto [c, n] = decode_at(s, start);
    if (!white_space(c)) break;
    start += n;
  }
  return s.substr(start);
}

sv trim_end(sv s) {
  size_t end = s.size();
  while (end > 0) {
    size_t i = char_start_before(s, end - 1);
    if (!white_space(decode_at(s, i).first)) break;
    end = i;
  }
  return s.substr(0, end);
}

sv trim_matches(sv s, char32_t c) {
  return trim_matches_if(s, [c](char32_t x) { return x == c; });
}

sv trim_start_matches(sv s, char32_t c) {
  return trim_start_matches_if(s, [c](char32_t x) { return x == c; });
}

sv trim_end_matches(sv s, char32_t c) {
  return trim_end_matches_if(s, [c](char32_t x) { return x == c; });
}

sv trim_start_matches(sv s, sv pat) {
  // str::trim_start_matches(&str): strip the prefix for as long as it matches.
  // An empty pattern matches without consuming, so nothing is stripped.
  if (pat.empty()) return s;
  sv out = s;
  while (out.size() >= pat.size() && out.substr(0, pat.size()) == pat) out = out.substr(pat.size());
  return out;
}

sv trim_end_matches(sv s, sv pat) {
  if (pat.empty()) return s;
  sv out = s;
  while (out.size() >= pat.size() && out.substr(out.size() - pat.size()) == pat) {
    out = out.substr(0, out.size() - pat.size());
  }
  return out;
}

// ---- case conversion ---------------------------------------------------------

namespace {

// Case_Ignorable, for the Final_Sigma rule. char::is_case_ignorable hard-codes
// the ASCII members and asks the table for the rest.
bool is_case_ignorable(char32_t c) {
  if (c < 0x80) return c == '\'' || c == '.' || c == ':' || c == '^' || c == '`';
  utf8proc_int32_t cat = category(c);
  if (cat == kMn || cat == kMe || cat == kCf || cat == kLm || cat == kSk) {
    return !in_ranges(kCaseIgnorableDel, c);
  }
  return in_ranges(kCaseIgnorableAdd, c);
}

bool is_cased(char32_t c) { return is_uppercase(c) || is_lowercase(c) || category(c) == kLt; }

// conversions::to_lower: the ASCII shortcut below U+00C0, then the table.
std::array<char32_t, 3> to_lower_chars(char32_t c) {
  if (c < 0xc0) return {(c >= 'A' && c <= 'Z') ? c + 32 : c, 0, 0};
  if (const CaseMap* m = find_case(kLowerMulti, std::size(kLowerMulti), c)) {
    return {m->to[0], m->to[1], m->to[2]};
  }
  if (const CaseMap* m = find_case(kLowerMapAdd, std::size(kLowerMapAdd), c)) {
    return {m->to[0], m->to[1], m->to[2]};
  }
  if (c > 0x10ffff) return {c, 0, 0};
  return {static_cast<char32_t>(utf8proc_tolower(static_cast<utf8proc_int32_t>(c))), 0, 0};
}

// conversions::to_upper: the ASCII shortcut below U+00B5, then the table.
std::array<char32_t, 3> to_upper_chars(char32_t c) {
  if (c < 0xb5) return {(c >= 'a' && c <= 'z') ? c - 32 : c, 0, 0};
  if (const CaseMap* m = find_case(kUpperMulti, std::size(kUpperMulti), c)) {
    return {m->to[0], m->to[1], m->to[2]};
  }
  if (const CaseMap* m = find_case(kUpperMapAdd, std::size(kUpperMapAdd), c)) {
    return {m->to[0], m->to[1], m->to[2]};
  }
  if (c > 0x10ffff) return {c, 0, 0};
  return {static_cast<char32_t>(utf8proc_toupper(static_cast<utf8proc_int32_t>(c))), 0, 0};
}

}  // namespace

std::string to_lowercase(sv s) {
  // alloc/src/str.rs::to_lowercase, including the Final_Sigma rule: Σ maps to ς
  // when only case-ignorables separate it from a preceding cased char and no
  // cased char follows.
  std::string out;
  out.reserve(s.size());
  size_t i = 0;
  while (i < s.size()) {
    auto [c, n] = decode_at(s, i);
    if (c == 0x3a3) {
      bool before = false;
      for (size_t j = i; j > 0;) {
        size_t k = char_start_before(s, j - 1);
        char32_t p = decode_at(s, k).first;
        if (!is_case_ignorable(p)) {
          before = is_cased(p);
          break;
        }
        j = k;
      }
      bool after = false;
      for (size_t j = i + 2; j < s.size();) {
        auto [p, pn] = decode_at(s, j);
        if (!is_case_ignorable(p)) {
          after = is_cased(p);
          break;
        }
        j += pn;
      }
      out.append(from_char(before && !after ? 0x3c2 : 0x3c3));
      i += n;
      continue;
    }
    for (char32_t x : to_lower_chars(c)) {
      if (x == 0) break;
      out.append(from_char(x));
    }
    i += n;
  }
  return out;
}

std::string to_uppercase(sv s) {
  std::string out;
  out.reserve(s.size());
  size_t i = 0;
  while (i < s.size()) {
    auto [c, n] = decode_at(s, i);
    for (char32_t x : to_upper_chars(c)) {
      if (x == 0) break;
      out.append(from_char(x));
    }
    i += n;
  }
  return out;
}

std::string to_ascii_lowercase(sv s) {
  std::string out(s);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

std::string to_ascii_uppercase(sv s) {
  std::string out(s);
  for (char& c : out) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  }
  return out;
}

bool eq_ignore_ascii_case(sv a, sv b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    unsigned char x = static_cast<unsigned char>(a[i]);
    unsigned char y = static_cast<unsigned char>(b[i]);
    if (x >= 'A' && x <= 'Z') x = static_cast<unsigned char>(x - 'A' + 'a');
    if (y >= 'A' && y <= 'Z') y = static_cast<unsigned char>(y - 'A' + 'a');
    if (x != y) return false;
  }
  return true;
}

// ---- searching --------------------------------------------------------------

bool contains(sv s, char32_t c) { return find(s, c).has_value(); }

bool starts_with(sv s, char32_t c) {
  if (s.empty()) return false;
  return decode_at(s, 0).first == c;
}

bool ends_with(sv s, char32_t c) {
  if (s.empty()) return false;
  return decode_at(s, char_start_before(s, s.size() - 1)).first == c;
}

std::optional<size_t> find(sv s, sv pat) {
  size_t p = s.find(pat);
  if (p == sv::npos) return std::nullopt;
  return p;
}

std::optional<size_t> find(sv s, char32_t c) {
  size_t i = 0;
  while (i < s.size()) {
    auto [x, n] = decode_at(s, i);
    if (x == c) return i;
    i += n;
  }
  return std::nullopt;
}

std::optional<size_t> rfind(sv s, sv pat) {
  size_t p = s.rfind(pat);
  if (p == sv::npos) return std::nullopt;
  return p;
}

std::optional<size_t> rfind(sv s, char32_t c) {
  size_t end = s.size();
  while (end > 0) {
    size_t i = char_start_before(s, end - 1);
    if (decode_at(s, i).first == c) return i;
    end = i;
  }
  return std::nullopt;
}

std::optional<sv> strip_prefix(sv s, sv p) {
  if (s.size() < p.size() || s.substr(0, p.size()) != p) return std::nullopt;
  return s.substr(p.size());
}

std::optional<sv> strip_suffix(sv s, sv p) {
  if (s.size() < p.size() || s.substr(s.size() - p.size()) != p) return std::nullopt;
  return s.substr(0, s.size() - p.size());
}

std::optional<sv> strip_prefix(sv s, char32_t c) {
  if (s.empty()) return std::nullopt;
  auto [x, n] = decode_at(s, 0);
  if (x != c) return std::nullopt;
  return s.substr(n);
}

std::optional<sv> strip_suffix(sv s, char32_t c) {
  if (s.empty()) return std::nullopt;
  size_t i = char_start_before(s, s.size() - 1);
  if (decode_at(s, i).first != c) return std::nullopt;
  return s.substr(0, i);
}

std::vector<size_t> match_indices(sv s, sv pat) {
  // str::Matches over StrSearcher: an empty pattern matches at every char
  // boundary including the end, and Matches steps one char past each match.
  std::vector<size_t> out;
  if (pat.empty()) {
    size_t pos = 0;
    while (true) {
      out.push_back(pos);
      if (pos >= s.size()) break;
      pos += decode_at(s, pos).second;
    }
    return out;
  }
  size_t pos = 0;
  while (pos <= s.size()) {
    size_t at = s.find(pat, pos);
    if (at == sv::npos) break;
    out.push_back(at);
    pos = at + pat.size();
  }
  return out;
}

size_t matches_count(sv s, sv pat) { return match_indices(s, pat).size(); }

// ---- splitting --------------------------------------------------------------

namespace {

// SplitInternal (core/src/str/iter.rs): the piece boundaries, whether a trailing
// empty piece is allowed, and the matcher. The matcher is either a two-way string
// search, which for our purposes is find/rfind from the current boundary, or, for
// an empty pattern, StrSearcher::Empty, whose EmptyNeedle alternates a match with
// rejecting one char and therefore needs its own position and match parity.
struct SplitInternal {
  sv whole;
  sv pat;
  size_t start = 0;  // start of the next piece
  size_t end;        // end of the uniterated part
  bool allow_trailing_empty;
  bool finished = false;

  // EmptyNeedle state (only used when pat is empty).
  size_t needle_pos = 0;
  size_t needle_end;
  bool is_match_fw = true;
  bool is_match_bw = true;
  bool needle_finished = false;

  SplitInternal(sv s, sv p, bool trailing)
      : whole(s), pat(p), end(s.size()), allow_trailing_empty(trailing), needle_end(s.size()) {}

  enum class Step { Match, Reject, Done };

  // StrSearcher::next / next_back, reduced to what the split iterators ask for.
  Step needle_step(bool forward) {
    if (needle_finished) return Step::Done;
    bool is_match = forward ? is_match_fw : is_match_bw;
    (forward ? is_match_fw : is_match_bw) = !is_match;
    if (is_match) return Step::Match;
    if (forward) {
      if (needle_pos >= whole.size()) {
        needle_finished = true;
        return Step::Done;
      }
      needle_pos += decode_at(whole, needle_pos).second;
      return Step::Reject;
    }
    if (needle_end == 0) {
      needle_finished = true;
      return Step::Done;
    }
    needle_end = char_start_before(whole, needle_end - 1);
    return Step::Reject;
  }

  // Searcher::next_match / next_match_back: skip over rejects.
  std::optional<std::pair<size_t, size_t>> next_match() {
    if (pat.empty()) {
      while (true) {
        switch (needle_step(true)) {
          case Step::Match:
            return std::pair<size_t, size_t>(needle_pos, needle_pos);
          case Step::Done:
            return std::nullopt;
          case Step::Reject:
            break;
        }
      }
    }
    if (pat.size() > whole.size() - start) return std::nullopt;
    size_t at = whole.substr(0, end).find(pat, start);
    if (at == sv::npos) return std::nullopt;
    return std::pair<size_t, size_t>(at, at + pat.size());
  }

  std::optional<std::pair<size_t, size_t>> next_match_back() {
    if (pat.empty()) {
      while (true) {
        switch (needle_step(false)) {
          case Step::Match:
            return std::pair<size_t, size_t>(needle_end, needle_end);
          case Step::Done:
            return std::nullopt;
          case Step::Reject:
            break;
        }
      }
    }
    if (end == 0 || pat.size() > end) return std::nullopt;
    size_t at = whole.substr(0, end).rfind(pat);
    if (at == sv::npos) return std::nullopt;
    return std::pair<size_t, size_t>(at, at + pat.size());
  }

  std::optional<sv> get_end() {
    if (finished) return std::nullopt;
    finished = true;
    if (allow_trailing_empty || end > start) return whole.substr(start, end - start);
    return std::nullopt;
  }

  std::optional<sv> next() {
    if (finished) return std::nullopt;
    if (auto m = next_match()) {
      sv elt = whole.substr(start, m->first - start);
      start = m->second;
      return elt;
    }
    return get_end();
  }

  std::optional<sv> next_back() {
    if (finished) return std::nullopt;
    if (!allow_trailing_empty) {
      // SplitInternal::next_back drops one trailing empty piece up front.
      allow_trailing_empty = true;
      auto elt = next_back();
      if (elt && !elt->empty()) return elt;
      if (finished) return std::nullopt;
    }
    if (auto m = next_match_back()) {
      sv elt = whole.substr(m->second, end - m->second);
      end = m->first;
      return elt;
    }
    finished = true;
    return whole.substr(start, end - start);
  }
};

}  // namespace

std::vector<sv> lines(sv s) {
  // Lines = split_inclusive('\n').map(strip one '\n', then one '\r').
  std::vector<sv> out;
  size_t begin = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '\n') continue;
    sv line = s.substr(begin, i - begin);
    if (!line.empty() && line.back() == '\r') line = line.substr(0, line.size() - 1);
    out.push_back(line);
    begin = i + 1;
  }
  // No final empty line after a trailing '\n'.
  if (begin < s.size()) out.push_back(s.substr(begin));
  return out;
}

std::vector<sv> split(sv s, sv pat) {
  SplitInternal it(s, pat, /*trailing=*/true);
  std::vector<sv> out;
  while (auto p = it.next()) out.push_back(*p);
  return out;
}

std::vector<sv> split(sv s, char32_t c) { return split(s, from_char(c)); }

std::vector<sv> splitn(sv s, size_t n, sv pat) {
  std::vector<sv> out;
  if (n == 0) return out;
  SplitInternal it(s, pat, /*trailing=*/true);
  size_t count = n;
  while (true) {
    if (count == 1) {
      if (auto p = it.get_end()) out.push_back(*p);
      break;
    }
    --count;
    auto p = it.next();
    if (!p) break;
    out.push_back(*p);
  }
  return out;
}

std::vector<sv> splitn(sv s, size_t n, char32_t c) { return splitn(s, n, from_char(c)); }

std::vector<sv> rsplit(sv s, sv pat) {
  SplitInternal it(s, pat, /*trailing=*/true);
  std::vector<sv> out;
  while (auto p = it.next_back()) out.push_back(*p);
  return out;
}

std::vector<sv> rsplit(sv s, char32_t c) { return rsplit(s, from_char(c)); }

std::vector<sv> rsplitn(sv s, size_t n, sv pat) {
  std::vector<sv> out;
  if (n == 0) return out;
  SplitInternal it(s, pat, /*trailing=*/true);
  size_t count = n;
  while (true) {
    if (count == 1) {
      if (auto p = it.get_end()) out.push_back(*p);
      break;
    }
    --count;
    auto p = it.next_back();
    if (!p) break;
    out.push_back(*p);
  }
  return out;
}

std::vector<sv> rsplitn(sv s, size_t n, char32_t c) { return rsplitn(s, n, from_char(c)); }

std::vector<sv> split_terminator(sv s, sv pat) {
  SplitInternal it(s, pat, /*trailing=*/false);
  std::vector<sv> out;
  while (auto p = it.next()) out.push_back(*p);
  return out;
}

std::vector<sv> split_terminator(sv s, char32_t c) { return split_terminator(s, from_char(c)); }

std::vector<sv> split_whitespace(sv s) {
  std::vector<sv> out;
  size_t i = 0;
  while (i < s.size()) {
    auto [c, n] = decode_at(s, i);
    if (white_space(c)) {
      i += n;
      continue;
    }
    size_t begin = i;
    while (i < s.size()) {
      auto [d, m] = decode_at(s, i);
      if (white_space(d)) break;
      i += m;
    }
    out.push_back(s.substr(begin, i - begin));
  }
  return out;
}

std::vector<sv> split_ascii_whitespace(sv s) {
  // SplitAsciiWhitespace tests bytes: only ASCII whitespace separates.
  std::vector<sv> out;
  size_t i = 0;
  while (i < s.size()) {
    if (is_ascii_whitespace(static_cast<unsigned char>(s[i]))) {
      ++i;
      continue;
    }
    size_t begin = i;
    while (i < s.size() && !is_ascii_whitespace(static_cast<unsigned char>(s[i]))) ++i;
    out.push_back(s.substr(begin, i - begin));
  }
  return out;
}

std::optional<std::pair<sv, sv>> split_once(sv s, sv pat) {
  size_t at = s.find(pat);
  if (at == sv::npos) return std::nullopt;
  return std::pair<sv, sv>(s.substr(0, at), s.substr(at + pat.size()));
}

std::optional<std::pair<sv, sv>> split_once(sv s, char32_t c) { return split_once(s, from_char(c)); }

std::optional<std::pair<sv, sv>> rsplit_once(sv s, sv pat) {
  size_t at = s.rfind(pat);
  if (at == sv::npos) return std::nullopt;
  return std::pair<sv, sv>(s.substr(0, at), s.substr(at + pat.size()));
}

std::optional<std::pair<sv, sv>> rsplit_once(sv s, char32_t c) { return rsplit_once(s, from_char(c)); }

std::vector<sv> split_inclusive(sv s, char32_t c) {
  // SplitInternal::next_inclusive: the piece ends after the match.
  std::vector<sv> out;
  std::string p = from_char(c);
  size_t begin = 0;
  size_t at = 0;
  while ((at = s.find(p, at)) != sv::npos) {
    out.push_back(s.substr(begin, at + p.size() - begin));
    at += p.size();
    begin = at;
  }
  if (begin < s.size()) out.push_back(s.substr(begin));
  return out;
}

// ---- building ---------------------------------------------------------------

std::string replace(sv s, sv from, sv to) {
  // str::replace is match_indices(from) joined with `to`, plus the head and tail.
  std::string out;
  size_t last_end = 0;
  for (size_t at : match_indices(s, from)) {
    out.append(s.substr(last_end, at - last_end));
    out.append(to);
    last_end = at + from.size();
  }
  out.append(s.substr(last_end));
  return out;
}

std::string replace(sv s, char32_t from, sv to) { return replace(s, from_char(from), to); }

std::string replacen(sv s, sv from, sv to, size_t n) {
  std::string out;
  size_t last_end = 0;
  size_t done = 0;
  if (from.empty()) {
    // An empty pattern matches at every char boundary; take the first n.
    size_t pos = 0;
    while (done < n) {
      out.append(s.substr(last_end, pos - last_end));
      out.append(to);
      last_end = pos;
      ++done;
      if (pos >= s.size()) break;
      pos += decode_at(s, pos).second;
    }
    out.append(s.substr(last_end));
    return out;
  }
  size_t pos = 0;
  while (done < n) {
    size_t at = s.find(from, pos);
    if (at == sv::npos) break;
    out.append(s.substr(last_end, at - last_end));
    out.append(to);
    last_end = at + from.size();
    pos = last_end;
    ++done;
  }
  out.append(s.substr(last_end));
  return out;
}

std::string repeat(sv s, size_t n) {
  if (n == 0 || s.empty()) return std::string();
  if (s.size() > std::string().max_size() / n) rtk::panic("capacity overflow");
  std::string out;
  out.reserve(s.size() * n);
  for (size_t i = 0; i < n; ++i) out.append(s);
  return out;
}

// ---- Debug ------------------------------------------------------------------

namespace {

// EscapeUnicode: \u{hex}, lowercase, no leading zeros.
void push_unicode_escape(std::string& out, char32_t c) {
  static constexpr char kHex[] = "0123456789abcdef";
  out.append("\\u{");
  char digits[8];
  int n = 0;
  if (c == 0) {
    digits[n++] = '0';
  } else {
    char32_t v = c;
    while (v != 0) {
      digits[n++] = kHex[v & 0xf];
      v >>= 4;
    }
    for (int i = 0; i < n / 2; ++i) {
      char t = digits[i];
      digits[i] = digits[n - 1 - i];
      digits[n - 1 - i] = t;
    }
  }
  out.append(digits, static_cast<size_t>(n));
  out.push_back('}');
}

// char::is_grapheme_extended: c > U+02FF and Grapheme_Extend.
bool is_grapheme_extended(char32_t c) {
  if (c <= 0x2ff) return false;
  if (in_ranges(kGraphemeExtendDel, c)) return false;
  utf8proc_int32_t cat = category(c);
  if (cat == kMn || cat == kMe) return true;
  return in_ranges(kGraphemeExtendAdd, c);
}

// unicode::printable::is_printable: what escape_debug leaves alone.
bool is_printable(char32_t c) {
  if (c >= 0x20 && c <= 0x7e) return true;
  utf8proc_int32_t cat = category(c);
  if (cat == kCn || cat == kCc || cat == kCf || cat == kCs || cat == kCo || cat == kZl || cat == kZp ||
      cat == kZs) {
    return in_ranges(kPrintableAdd, c);
  }
  return !in_ranges(kPrintableDel, c);
}

// char::escape_debug_ext with the flags the Debug impl passes.
void escape_debug_ext(std::string& out, char32_t c, bool escape_grapheme_extended,
                      bool escape_single_quote, bool escape_double_quote) {
  switch (c) {
    case 0:
      out.append("\\0");
      return;
    case '\t':
      out.append("\\t");
      return;
    case '\r':
      out.append("\\r");
      return;
    case '\n':
      out.append("\\n");
      return;
    case '\\':
      out.append("\\\\");
      return;
    case '"':
      if (escape_double_quote) {
        out.append("\\\"");
        return;
      }
      break;
    case '\'':
      if (escape_single_quote) {
        out.append("\\'");
        return;
      }
      break;
    default:
      break;
  }
  if (escape_grapheme_extended && is_grapheme_extended(c)) {
    push_unicode_escape(out, c);
    return;
  }
  if (is_printable(c)) {
    out.append(from_char(c));
    return;
  }
  push_unicode_escape(out, c);
}

}  // namespace

std::string debug(sv s) {
  // impl Debug for str: double quotes, single quotes not escaped.
  std::string out = "\"";
  size_t i = 0;
  while (i < s.size()) {
    auto [c, n] = decode_at(s, i);
    escape_debug_ext(out, c, /*escape_grapheme_extended=*/true, /*escape_single_quote=*/false,
                     /*escape_double_quote=*/true);
    i += n;
  }
  out.push_back('"');
  return out;
}

std::string debug_char(char32_t c) {
  // impl Debug for char: single quotes; here ' is escaped and " is not.
  std::string out = "'";
  escape_debug_ext(out, c, /*escape_grapheme_extended=*/true, /*escape_single_quote=*/true,
                   /*escape_double_quote=*/false);
  out.push_back('\'');
  return out;
}

std::string display_f64(double x) {
  // impl Display for f64 goes through flt2dec's shortest-mode formatting and then
  // prints the digit string in positional notation whatever the exponent. The
  // shortest round-tripping digits are what std::to_chars produces in its
  // shortest form; only the layout differs.
  if (std::isnan(x)) return "NaN";
  if (std::isinf(x)) return x < 0 ? "-inf" : "inf";
  char buf[64];
  auto res = std::to_chars(buf, buf + sizeof buf, x, std::chars_format::scientific);
  std::string sci(buf, res.ptr);  // like "-1.2345678e+03"
  std::string out;
  size_t i = 0;
  if (sci[0] == '-') {
    out.push_back('-');
    i = 1;
  }
  std::string digits;
  int exp = 0;
  bool seen_e = false;
  for (; i < sci.size(); ++i) {
    char c = sci[i];
    if (c == '.') continue;
    if (c == 'e' || c == 'E') {
      seen_e = true;
      exp = std::atoi(sci.c_str() + i + 1);
      break;
    }
    digits.push_back(c);
  }
  (void)seen_e;
  // `digits` is d1..dn with an implied decimal point after d1 and an exponent of
  // `exp`, i.e. the value is 0.d1..dn * 10^(exp + 1).
  while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
  int point = exp + 1;  // digits before the decimal point
  if (point <= 0) {
    out.push_back('0');
    out.push_back('.');
    out.append(static_cast<size_t>(-point), '0');
    out.append(digits);
  } else if (static_cast<size_t>(point) >= digits.size()) {
    out.append(digits);
    out.append(static_cast<size_t>(point) - digits.size(), '0');
  } else {
    out.append(digits.substr(0, static_cast<size_t>(point)));
    out.push_back('.');
    out.append(digits.substr(static_cast<size_t>(point)));
  }
  return out;
}

}  // namespace rtk::str
