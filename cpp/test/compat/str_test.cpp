// Tests for compat/str.hpp. Every expectation below came from running the same
// input through the Rust standard library (rustc 1.96, Unicode 17.0) and copying
// its output, which is what these functions must reproduce; the tables were
// printed by a throwaway Rust program rather than written by hand.
#include <gtest/gtest.h>

#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "compat/result.hpp"
#include "compat/str.hpp"

namespace {

using namespace rtk::str;

struct ClassCase {
  char32_t c;
  const char* name;
  bool ws, alpha, num, alnum, upper, lower, control;
};
inline const ClassCase kClasses[] = {
    {0x61, "'a'", false, true, false, true, false, true, false},
    {0x41, "'A'", false, true, false, true, true, false, false},
    {0x30, "'0'", false, false, true, true, false, false, false},
    {0x39, "'9'", false, false, true, true, false, false, false},
    {0x20, "' '", true, false, false, false, false, false, false},
    {0xe9, "e-acute", false, true, false, true, false, true, false},
    {0xc9, "E-acute", false, true, false, true, true, false, false},
    {0xfc, "u-umlaut", false, true, false, true, false, true, false},
    {0xdf, "sharp-s", false, true, false, true, false, true, false},
    {0x130, "I-dot", false, true, false, true, true, false, false},
    {0x131, "dotless-i", false, true, false, true, false, true, false},
    {0x3a3, "Sigma", false, true, false, true, true, false, false},
    {0x3c3, "sigma", false, true, false, true, false, true, false},
    {0x3c2, "final sigma", false, true, false, true, false, true, false},
    {0x65e5, "CJK ideograph", false, true, false, true, false, false, false},
    {0x30ab, "katakana", false, true, false, true, false, false, false},
    {0x5d0, "hebrew alef", false, true, false, true, false, false, false},
    {0x627, "arabic alef", false, true, false, true, false, false, false},
    {0x216b, "roman numeral XII", false, true, true, true, true, false, false},
    {0x2170, "small roman numeral i", false, true, true, true, false, true, false},
    {0xbd, "vulgar half", false, false, true, true, false, false, false},
    {0xb2, "superscript two", false, false, true, true, false, false, false},
    {0x663, "arabic-indic digit", false, false, true, true, false, false, false},
    {0x966, "devanagari digit", false, false, true, true, false, false, false},
    {0x24b6, "circled A", false, true, false, true, true, false, false},
    {0x24d0, "circled a", false, true, false, true, false, true, false},
    {0x2b0, "modifier h", false, true, false, true, false, true, false},
    {0x1c5, "titlecase Dz", false, true, false, true, false, false, false},
    {0xffa1, "halfwidth hangul", false, true, false, true, false, false, false},
    {0x1885, "mongolian letter", false, true, false, true, false, false, false},
    {0x1886, "mongolian letter 2", false, true, false, true, false, false, false},
    {0x2180, "roman numeral M", false, true, true, true, false, false, false},
    {0x2044, "fraction slash", false, false, false, false, false, false, false},
    {0xb7, "middle dot", false, false, false, false, false, false, false},
    {0x1f600, "emoji", false, false, false, false, false, false, false},
    {0x7f, "DEL", false, false, false, false, false, false, true},
    {0x3, "ETX", false, false, false, false, false, false, true},
    {0x1b, "ESC", false, false, false, false, false, false, true},
    {0x1c, "FS", false, false, false, false, false, false, true},
    {0xad, "soft hyphen", false, false, false, false, false, false, false},
    {0x200e, "LTR mark", false, false, false, false, false, false, false},
    {0x200b, "zero width space", false, false, false, false, false, false, false},
    {0x2028, "line separator", true, false, false, false, false, false, false},
    {0x3000, "ideographic space", true, false, false, false, false, false, false},
    {0xfffd, "replacement char", false, false, false, false, false, false, false},
    {0x300, "combining grave", false, false, false, false, false, false, false},
    {0xfb00, "ff ligature", false, true, false, true, false, true, false},
    {0x4e00, "CJK one", false, true, false, true, false, false, false},
    {0x3042, "hiragana a", false, true, false, true, false, false, false},
    {0xa67c, "cyrillic combining", false, false, false, false, false, false, false},
    {0xa9e0, "myanmar letter", false, true, false, true, false, false, false},
    {0x16ee, "runic numeral", false, true, true, true, false, false, false},
    {0x1d7d9, "math digit", false, false, true, true, false, false, false},
    {0x1fbf0, "segmented digit", false, false, true, true, false, false, false},
    {0xd7ff, "last before surrogates", false, false, false, false, false, false, false},
    {0xe000, "private use", false, false, false, false, false, false, false},
    {0x10ffff, "max scalar", false, false, false, false, false, false, false},
    {0x2ffff, "unassigned", false, false, false, false, false, false, false},
};

struct WsCase {
  char32_t c;
  bool ws;
};
inline const WsCase kWhitespace[] = {
    {0x9, true},
    {0xa, true},
    {0xb, true},
    {0xc, true},
    {0xd, true},
    {0x20, true},
    {0x85, true},
    {0xa0, true},
    {0x1680, true},
    {0x2000, true},
    {0x2001, true},
    {0x2002, true},
    {0x2003, true},
    {0x2004, true},
    {0x2005, true},
    {0x2006, true},
    {0x2007, true},
    {0x2008, true},
    {0x2009, true},
    {0x200a, true},
    {0x2028, true},
    {0x2029, true},
    {0x202f, true},
    {0x205f, true},
    {0x3000, true},
    {0x180e, false},
    {0xfeff, false},
    {0x0, false},
    {0x1c, false},
    {0x1f, false},
};

struct DigitCase {
  char32_t c;
  uint32_t radix;
  std::optional<uint32_t> want;
};
inline const DigitCase kToDigit[] = {
    {0x30, 10, std::optional<uint32_t>(0)},
    {0x37, 10, std::optional<uint32_t>(7)},
    {0x39, 10, std::optional<uint32_t>(9)},
    {0x61, 10, std::nullopt},
    {0x61, 11, std::optional<uint32_t>(10)},
    {0x61, 16, std::optional<uint32_t>(10)},
    {0x66, 16, std::optional<uint32_t>(15)},
    {0x46, 16, std::optional<uint32_t>(15)},
    {0x67, 16, std::nullopt},
    {0x7a, 36, std::optional<uint32_t>(35)},
    {0x5a, 36, std::optional<uint32_t>(35)},
    {0x5a, 35, std::nullopt},
    {0x31, 2, std::optional<uint32_t>(1)},
    {0x32, 2, std::nullopt},
    {0x30, 2, std::optional<uint32_t>(0)},
    {0x663, 10, std::nullopt},
    {0x20, 10, std::nullopt},
    {0x2b, 10, std::nullopt},
    {0x2d, 36, std::nullopt},
    {0x2f, 36, std::nullopt},
    {0x3a, 36, std::nullopt},
    {0x40, 36, std::nullopt},
    {0x5b, 36, std::nullopt},
    {0x60, 36, std::nullopt},
    {0x7b, 36, std::nullopt},
    {0xe9, 36, std::nullopt},
    {0x30, 36, std::optional<uint32_t>(0)},
};

struct Utf8Case {
  char32_t c;
  size_t len;
  std::string bytes;
};
inline const Utf8Case kUtf8[] = {
    {0x61, 1, "a"},
    {0xe9, 2, "é"},
    {0x7f, 1, "\177"},
    {0x80, 2, ""},
    {0x7ff, 2, "߿"},
    {0x800, 3, "ࠀ"},
    {0x65e5, 3, "日"},
    {0xffff, 3, "￿"},
    {0x10000, 4, "𐀀"},
    {0x1f600, 4, "😀"},
    {0x10ffff, 4, "􏿿"},
    {0x0, 1, std::string("\000", 1)},
};

struct StrU32 {
  std::string s;
  uint32_t n;
};
inline const StrU32 kCharCount[] = {
    {"", 0},
    {"abc", 3},
    {"héllo", 5},
    {"日本語", 3},
    {"a😀b", 3},
    {"́é", 2},
    {"áb", 3},
    {"  x  ", 5},
};

struct StrVec {
  std::string s;
  std::vector<char32_t> want;
};
inline const StrVec kChars[] = {
    {"", {}},
    {"abc", {0x61, 0x62, 0x63}},
    {"héllo", {0x68, 0xe9, 0x6c, 0x6c, 0x6f}},
    {"日本語", {0x65e5, 0x672c, 0x8a9e}},
    {"a😀b", {0x61, 0x1f600, 0x62}},
    {"́é", {0x301, 0xe9}},
    {"áb", {0x61, 0x301, 0x62}},
    {"  x  ", {0x20, 0x20, 0x78, 0x20, 0x20}},
};

struct StrIndices {
  std::string s;
  std::vector<std::pair<size_t, char32_t>> want;
};
inline const StrIndices kCharIndices[] = {
    {"", {}},
    {"abc", {{0u, 0x61}, {1u, 0x62}, {2u, 0x63}}},
    {"héllo", {{0u, 0x68}, {1u, 0xe9}, {3u, 0x6c}, {4u, 0x6c}, {5u, 0x6f}}},
    {"日本語", {{0u, 0x65e5}, {3u, 0x672c}, {6u, 0x8a9e}}},
    {"a😀b", {{0u, 0x61}, {1u, 0x1f600}, {5u, 0x62}}},
    {"́é", {{0u, 0x301}, {2u, 0xe9}}},
    {"áb", {{0u, 0x61}, {1u, 0x301}, {3u, 0x62}}},
    {"  x  ", {{0u, 0x20}, {1u, 0x20}, {2u, 0x78}, {3u, 0x20}, {4u, 0x20}}},
};

struct StrOpts {
  std::string s;
  std::optional<char32_t> first, last;
};
inline const StrOpts kFirstLast[] = {
    {"", std::nullopt, std::nullopt},
    {"abc", std::optional<char32_t>(0x61), std::optional<char32_t>(0x63)},
    {"héllo", std::optional<char32_t>(0x68), std::optional<char32_t>(0x6f)},
    {"日本語", std::optional<char32_t>(0x65e5), std::optional<char32_t>(0x8a9e)},
    {"a😀b", std::optional<char32_t>(0x61), std::optional<char32_t>(0x62)},
    {"́é", std::optional<char32_t>(0x301), std::optional<char32_t>(0xe9)},
    {"áb", std::optional<char32_t>(0x61), std::optional<char32_t>(0x62)},
    {"  x  ", std::optional<char32_t>(0x20), std::optional<char32_t>(0x20)},
};

struct StrNth {
  std::string s;
  size_t n;
  std::optional<char32_t> want;
};
inline const StrNth kNth[] = {
    {"", 0, std::nullopt},
    {"", 1, std::nullopt},
    {"", 2, std::nullopt},
    {"", 5, std::nullopt},
    {"abc", 0, std::optional<char32_t>(0x61)},
    {"abc", 1, std::optional<char32_t>(0x62)},
    {"abc", 2, std::optional<char32_t>(0x63)},
    {"abc", 5, std::nullopt},
    {"héllo", 0, std::optional<char32_t>(0x68)},
    {"héllo", 1, std::optional<char32_t>(0xe9)},
    {"héllo", 2, std::optional<char32_t>(0x6c)},
    {"héllo", 5, std::nullopt},
    {"日本語", 0, std::optional<char32_t>(0x65e5)},
    {"日本語", 1, std::optional<char32_t>(0x672c)},
    {"日本語", 2, std::optional<char32_t>(0x8a9e)},
    {"日本語", 5, std::nullopt},
    {"a😀b", 0, std::optional<char32_t>(0x61)},
    {"a😀b", 1, std::optional<char32_t>(0x1f600)},
    {"a😀b", 2, std::optional<char32_t>(0x62)},
    {"a😀b", 5, std::nullopt},
    {"́é", 0, std::optional<char32_t>(0x301)},
    {"́é", 1, std::optional<char32_t>(0xe9)},
    {"́é", 2, std::nullopt},
    {"́é", 5, std::nullopt},
    {"áb", 0, std::optional<char32_t>(0x61)},
    {"áb", 1, std::optional<char32_t>(0x301)},
    {"áb", 2, std::optional<char32_t>(0x62)},
    {"áb", 5, std::nullopt},
    {"  x  ", 0, std::optional<char32_t>(0x20)},
    {"  x  ", 1, std::optional<char32_t>(0x20)},
    {"  x  ", 2, std::optional<char32_t>(0x78)},
    {"  x  ", 5, std::nullopt},
};

struct StrTake {
  std::string s;
  size_t n;
  std::string take, skip;
  size_t byte_index;
};
inline const StrTake kTakeSkip[] = {
    {"", 0, "", "", 0},
    {"", 1, "", "", 0},
    {"", 2, "", "", 0},
    {"", 5, "", "", 0},
    {"abc", 0, "", "abc", 0},
    {"abc", 1, "a", "bc", 1},
    {"abc", 2, "ab", "c", 2},
    {"abc", 5, "abc", "", 3},
    {"héllo", 0, "", "héllo", 0},
    {"héllo", 1, "h", "éllo", 1},
    {"héllo", 2, "hé", "llo", 3},
    {"héllo", 5, "héllo", "", 6},
    {"日本語", 0, "", "日本語", 0},
    {"日本語", 1, "日", "本語", 3},
    {"日本語", 2, "日本", "語", 6},
    {"日本語", 5, "日本語", "", 9},
    {"a😀b", 0, "", "a😀b", 0},
    {"a😀b", 1, "a", "😀b", 1},
    {"a😀b", 2, "a😀", "b", 5},
    {"a😀b", 5, "a😀b", "", 6},
    {"́é", 0, "", "́é", 0},
    {"́é", 1, "́", "é", 2},
    {"́é", 2, "́é", "", 4},
    {"́é", 5, "́é", "", 4},
    {"áb", 0, "", "áb", 0},
    {"áb", 1, "a", "́b", 1},
    {"áb", 2, "á", "b", 3},
    {"áb", 5, "áb", "", 4},
    {"  x  ", 0, "", "  x  ", 0},
    {"  x  ", 1, " ", " x  ", 1},
    {"  x  ", 2, "  ", "x  ", 2},
    {"  x  ", 5, "  x  ", "", 5},
};

struct StrStr {
  std::string s, want;
};
inline const StrStr kRev[] = {
    {"", ""},
    {"abc", "cba"},
    {"héllo", "olléh"},
    {"日本語", "語本日"},
    {"a😀b", "b😀a"},
    {"́é", "é́"},
    {"áb", "b́a"},
    {"  x  ", "  x  "},
};

struct StrBounds {
  std::string s;
  std::vector<bool> boundary;
  std::vector<size_t> floor, ceil;
};
inline const StrBounds kBoundaries[] = {
    {"", {true}, {0u}, {0u}},
    {"abc", {true, true, true, true}, {0u, 1u, 2u, 3u}, {0u, 1u, 2u, 3u}},
    {"héllo", {true, true, false, true, true, true, true}, {0u, 1u, 1u, 3u, 4u, 5u, 6u}, {0u, 1u, 3u, 3u, 4u, 5u, 6u}},
    {"日本語", {true, false, false, true, false, false, true, false, false, true}, {0u, 0u, 0u, 3u, 3u, 3u, 6u, 6u, 6u, 9u}, {0u, 3u, 3u, 3u, 6u, 6u, 6u, 9u, 9u, 9u}},
    {"a😀b", {true, true, false, false, false, true, true}, {0u, 1u, 1u, 1u, 1u, 5u, 6u}, {0u, 1u, 5u, 5u, 5u, 5u, 6u}},
    {"́é", {true, false, true, false, true}, {0u, 0u, 2u, 2u, 4u}, {0u, 2u, 2u, 4u, 4u}},
    {"áb", {true, true, false, true, true}, {0u, 1u, 1u, 3u, 4u}, {0u, 1u, 3u, 3u, 4u}},
    {"  x  ", {true, true, true, true, true, true}, {0u, 1u, 2u, 3u, 4u, 5u}, {0u, 1u, 2u, 3u, 4u, 5u}},
};

struct SliceCase {
  std::string s;
  size_t a, b;
  std::string want;
};
inline const SliceCase kSlice[] = {
    {"héllo", 0, 0, ""},
    {"héllo", 0, 1, "h"},
    {"héllo", 0, 3, "hé"},
    {"héllo", 0, 6, "héllo"},
    {"héllo", 1, 1, ""},
    {"héllo", 1, 3, "é"},
    {"héllo", 3, 6, "llo"},
    {"héllo", 6, 6, ""},
};

struct SlicePanic {
  size_t a, b;
  bool panics;
  const char* want;  // only read when !panics
};
inline const SlicePanic kSlicePanics[] = {
    {0, 2, true, nullptr},
    {1, 2, true, nullptr},
    {2, 6, true, nullptr},
    {0, 7, true, nullptr},
    {7, 7, true, nullptr},
    {5, 3, true, nullptr},
    {0, 4, false, "hél"},
    {4, 6, false, "lo"},
};

struct GetCase {
  std::string s;
  size_t a, b;
  std::optional<std::string> want;
};
inline const GetCase kGet[] = {
    {"héllo", 0, 0, std::optional<std::string>("")},
    {"héllo", 0, 1, std::optional<std::string>("h")},
    {"héllo", 0, 3, std::optional<std::string>("hé")},
    {"héllo", 0, 6, std::optional<std::string>("héllo")},
    {"héllo", 1, 1, std::optional<std::string>("")},
    {"héllo", 1, 3, std::optional<std::string>("é")},
    {"héllo", 2, 3, std::nullopt},
    {"héllo", 3, 4, std::optional<std::string>("l")},
    {"héllo", 3, 6, std::optional<std::string>("llo")},
    {"héllo", 6, 6, std::optional<std::string>("")},
};

struct PadCase {
  std::string s;
  size_t w;
  std::string left, right, center;
};
inline const PadCase kPad[] = {
    {"ab", 5, "ab   ", "   ab", " ab  "},
    {"abcde", 3, "abcde", "abcde", "abcde"},
    {"héllo", 8, "héllo   ", "   héllo", " héllo  "},
    {"日本", 5, "日本   ", "   日本", " 日本  "},
    {"", 2, "  ", "  ", "  "},
    {"a", 1, "a", "a", "a"},
    {"日本語", 8, "日本語     ", "     日本語", "  日本語   "},
};

struct PadFillCase {
  std::string s;
  size_t w;
  char32_t fill;
  std::string left, right, center;
};
inline const PadFillCase kPadFill[] = {
    {"ab", 5, 0x2e, "ab...", "...ab", ".ab.."},
    {"日本", 6, 0x2a, "日本****", "****日本", "**日本**"},
    {"xy", 2, 0x2e, "xy", "xy", "xy"},
};

struct LossyCase {
  std::string bytes;
  bool valid;
  std::string lossy;
};
inline const LossyCase kLossy[] = {
    {"hello", true, "hello"},
    {"", true, ""},
    {"\377", false, "�"},
    {"\303", false, "�"},
    {"\303(", false, "�("},
    {"\340\200", false, "��"},
    {"ࠀ", true, "ࠀ"},
    {"😀", true, "😀"},
    {"\360\237\230", false, "�"},
    {"\355\240\200", false, "���"},
    {"\364\220\200\200", false, "����"},
    {"\300\200", false, "��"},
    {"\376\377", false, "��"},
    {"héllo\377", false, "héllo�"},
    {"\342\202", false, "�"},
    {"\342(\241", false, "�(�"},
    {"\200", false, "�"},
    {"\200\200\200", false, "���"},
    {"\365\200\200", false, "���"},
    {"\340\240", false, "�"},
    {"\341\200A", false, "�A"},
    {"\360\200\200\200", false, "����"},
    {"\302", false, "�"},
    {"\302A", false, "�A"},
    {"\355\277\277", false, "���"},
    {std::string("\000\377\000", 3), false, std::string("\000�\000", 5)},
    {"日本語\377\376abc", false, "日本語��abc"},
    {"😀\360\237", false, "😀�"},
    {"abc\303", false, "abc�"},
    {"�", true, "�"},
};

struct TrimCase {
  std::string s;
  std::string all, start, end;
};
inline const TrimCase kTrim[] = {
    {"", "", "", ""},
    {"  hello  ", "hello", "hello  ", "  hello"},
    {" x ", "x", "x ", " x"},
    {"\t\n hi \r\n", "hi", "hi \r\n", "\t\n hi"},
    {"abc", "abc", "abc", "abc"},
    {"  ", "", "", ""},
    {"​x​", "​x​", "​x​", "​x​"},
    {"日本語", "日本語", "日本語", "日本語"},
    {"　日本語　", "日本語", "日本語　", "　日本語"},
    {" a ", "a", "a ", " a"},
    {"\t\n\013\014\r                  　", "", "", ""},
    {"𯿿x", "𯿿x", "𯿿x", "𯿿x"},
};

struct TrimCharCase {
  std::string s;
  char32_t c;
  std::string all, start, end;
};
inline const TrimCharCase kTrimChar[] = {
    {"xxhixx", 0x78, "hi", "hixx", "xxhi"},
    {"hihi", 0x68, "ihi", "ihi", "hihi"},
    {"aaa", 0x61, "", "", ""},
    {"abc", 0x61, "bc", "bc", "abc"},
    {"", 0x61, "", "", ""},
    {"ééxéé", 0xe9, "x", "xéé", "ééx"},
    {"😀x😀", 0x1f600, "x", "x😀", "😀x"},
    {"日本", 0x65e5, "本", "本", "日本"},
};

struct TrimStrCase {
  std::string s;
  std::string pat;
  std::string start, end;
};
inline const TrimStrCase kTrimStr[] = {
    {"abcab", "ab", "cab", "abc"},
    {"ababab", "ab", "", ""},
    {"abcabc", "abc", "", ""},
    {"abc", "", "abc", "abc"},
    {"", "", "", ""},
    {"aaa", "aa", "a", "a"},
    {"xaaax", "a", "xaaax", "xaaax"},
    {"日本語日本", "日本", "語日本", "日本語"},
    {"ababxabab", "ab", "xabab", "ababx"},
    {"xxx", "x", "", ""},
    {"aaa", "aaa", "", ""},
    {"aaaa", "aa", "", ""},
    {"", "a", "", ""},
};

struct TrimIfCase {
  std::string s;
  bool ws, digit, eq_a;
  std::string all, start, end;
};
inline const TrimIfCase kTrimIf[] = {
    {" a b ", true, false, false, "a b", "a b ", " a b"},
    {"a1b2c", true, false, false, "a1b2c", "a1b2c", "a1b2c"},
    {"", true, false, false, "", "", ""},
    {"ééx", true, false, false, "ééx", "ééx", "ééx"},
    {"a,b", true, false, false, "a,b", "a,b", "a,b"},
    {"aaa", true, false, false, "aaa", "aaa", "aaa"},
    {"　a　", true, false, false, "a", "a　", "　a"},
};

struct CaseCase {
  std::string s;
  std::string lower, upper, ascii_lower, ascii_upper;
};
inline const CaseCase kCase[] = {
    {"Hello World", "hello world", "HELLO WORLD", "hello world", "HELLO WORLD"},
    {"hELLO wORLD", "hello world", "HELLO WORLD", "hello world", "HELLO WORLD"},
    {"İstanbul", "i̇stanbul", "İSTANBUL", "İstanbul", "İSTANBUL"},
    {"ıstanbul", "ıstanbul", "ISTANBUL", "ıstanbul", "ıSTANBUL"},
    {"STRASSE", "strasse", "STRASSE", "strasse", "STRASSE"},
    {"ß", "ß", "SS", "ß", "ß"},
    {"ẞ", "ß", "ẞ", "ẞ", "ẞ"},
    {"Straße", "straße", "STRASSE", "straße", "STRAßE"},
    {"ΣΣΣ", "σσς", "ΣΣΣ", "ΣΣΣ", "ΣΣΣ"},
    {"ΑΣ", "ας", "ΑΣ", "ΑΣ", "ΑΣ"},
    {"ΑΣ.", "ας.", "ΑΣ.", "ΑΣ.", "ΑΣ."},
    {"ΟΣ", "ος", "ΟΣ", "ΟΣ", "ΟΣ"},
    {"ΟΣΑ", "οσα", "ΟΣΑ", "ΟΣΑ", "ΟΣΑ"},
    {"ΑΣΒ", "ασβ", "ΑΣΒ", "ΑΣΒ", "ΑΣΒ"},
    {"Σ", "σ", "Σ", "Σ", "Σ"},
    {"ασ", "ασ", "ΑΣ", "ασ", "ασ"},
    {"ΣΑΣ", "σας", "ΣΑΣ", "ΣΑΣ", "ΣΑΣ"},
    {"AΣB", "aσb", "AΣB", "aΣb", "AΣB"},
    {"ΑΣ  ΑΣ", "ας  ας", "ΑΣ  ΑΣ", "ΑΣ  ΑΣ", "ΑΣ  ΑΣ"},
    {"日本語", "日本語", "日本語", "日本語", "日本語"},
    {"ﬁ ﬁ", "ﬁ ﬁ", "FI FI", "ﬁ ﬁ", "ﬁ ﬁ"},
    {"ǅungla", "ǆungla", "ǄUNGLA", "ǅungla", "ǅUNGLA"},
    {"ŉ", "ŉ", "ʼN", "ŉ", "ŉ"},
    {"ǰ", "ǰ", "J̌", "ǰ", "ǰ"},
    {"K", "k", "K", "K", "K"},
    {"Å", "å", "Å", "Å", "Å"},
    {"å", "å", "Å", "å", "å"},
    {"ẚ", "ẚ", "Aʾ", "ẚ", "ẚ"},
    {"ﬀ", "ﬀ", "FF", "ﬀ", "ﬀ"},
    {"İİ", "i̇i̇", "İİ", "İİ", "İİ"},
    {"iİ", "ii̇", "Iİ", "iİ", "Iİ"},
    {"Σ́", "σ́", "Σ́", "Σ́", "Σ́"},
    {"́Σ", "́σ", "́Σ", "́Σ", "́Σ"},
    {"ΑΣ'", "ας'", "ΑΣ'", "ΑΣ'", "ΑΣ'"},
    {"Σx", "σx", "ΣX", "Σx", "ΣX"},
    {"xΣ", "xς", "XΣ", "xΣ", "XΣ"},
    {"Σ1", "σ1", "Σ1", "Σ1", "Σ1"},
    {"ΣΑΣ'", "σας'", "ΣΑΣ'", "ΣΑΣ'", "ΣΑΣ'"},
    {"ΐ", "ΐ", "Ϊ́", "ΐ", "ΐ"},
    {"ﬅ", "ﬅ", "ST", "ﬅ", "ﬅ"},
    {"", "", "", "", ""},
};

struct EqCase {
  std::string a, b;
  bool want;
};
inline const EqCase kEqIgnore[] = {
    {"abc", "ABC", true},
    {"abc", "abd", false},
    {"é", "é", true},
    {"A", "a", true},
    {"", "", true},
    {"ab", "abc", false},
};

struct SearchCase {
  std::string s, pat;
  std::optional<size_t> find, rfind;
  bool contains;
  std::optional<std::string> prefix, suffix;
  size_t count;
  std::vector<size_t> indices;
  std::optional<std::pair<std::string, std::string>> once, ronce;
  std::vector<std::string> split;
};
inline const SearchCase kSearch[] = {
    {"", "", std::optional<size_t>(0), std::optional<size_t>(0), true, std::optional<std::string>(""), std::optional<std::string>(""), 1, {0u}, std::optional<std::pair<std::string, std::string>>({{"", ""}}), std::optional<std::pair<std::string, std::string>>({{"", ""}}), {"", ""}},
    {"", "a", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {""}},
    {"", "bc", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {""}},
    {"", "zz", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {""}},
    {"", "日本", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {""}},
    {"", "😀", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {""}},
    {"", "héllo", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {""}},
    {"", "ab", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {""}},
    {"abcabc", "", std::optional<size_t>(0), std::optional<size_t>(6), true, std::optional<std::string>("abcabc"), std::optional<std::string>("abcabc"), 7, {0u, 1u, 2u, 3u, 4u, 5u, 6u}, std::optional<std::pair<std::string, std::string>>({{"", "abcabc"}}), std::optional<std::pair<std::string, std::string>>({{"abcabc", ""}}), {"", "a", "b", "c", "a", "b", "c", ""}},
    {"abcabc", "a", std::optional<size_t>(0), std::optional<size_t>(3), true, std::optional<std::string>("bcabc"), std::nullopt, 2, {0u, 3u}, std::optional<std::pair<std::string, std::string>>({{"", "bcabc"}}), std::optional<std::pair<std::string, std::string>>({{"abc", "bc"}}), {"", "bc", "bc"}},
    {"abcabc", "bc", std::optional<size_t>(1), std::optional<size_t>(4), true, std::nullopt, std::optional<std::string>("abca"), 2, {1u, 4u}, std::optional<std::pair<std::string, std::string>>({{"a", "abc"}}), std::optional<std::pair<std::string, std::string>>({{"abca", ""}}), {"a", "a", ""}},
    {"abcabc", "zz", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"abcabc"}},
    {"abcabc", "日本", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"abcabc"}},
    {"abcabc", "😀", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"abcabc"}},
    {"abcabc", "héllo", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"abcabc"}},
    {"abcabc", "ab", std::optional<size_t>(0), std::optional<size_t>(3), true, std::optional<std::string>("cabc"), std::nullopt, 2, {0u, 3u}, std::optional<std::pair<std::string, std::string>>({{"", "cabc"}}), std::optional<std::pair<std::string, std::string>>({{"abc", "c"}}), {"", "c", "c"}},
    {"héllo wörld", "", std::optional<size_t>(0), std::optional<size_t>(13), true, std::optional<std::string>("héllo wörld"), std::optional<std::string>("héllo wörld"), 12, {0u, 1u, 3u, 4u, 5u, 6u, 7u, 8u, 10u, 11u, 12u, 13u}, std::optional<std::pair<std::string, std::string>>({{"", "héllo wörld"}}), std::optional<std::pair<std::string, std::string>>({{"héllo wörld", ""}}), {"", "h", "é", "l", "l", "o", " ", "w", "ö", "r", "l", "d", ""}},
    {"héllo wörld", "a", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo wörld"}},
    {"héllo wörld", "bc", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo wörld"}},
    {"héllo wörld", "zz", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo wörld"}},
    {"héllo wörld", "日本", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo wörld"}},
    {"héllo wörld", "😀", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo wörld"}},
    {"héllo wörld", "héllo", std::optional<size_t>(0), std::optional<size_t>(0), true, std::optional<std::string>(" wörld"), std::nullopt, 1, {0u}, std::optional<std::pair<std::string, std::string>>({{"", " wörld"}}), std::optional<std::pair<std::string, std::string>>({{"", " wörld"}}), {"", " wörld"}},
    {"héllo wörld", "ab", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo wörld"}},
    {"日本語日本語", "", std::optional<size_t>(0), std::optional<size_t>(18), true, std::optional<std::string>("日本語日本語"), std::optional<std::string>("日本語日本語"), 7, {0u, 3u, 6u, 9u, 12u, 15u, 18u}, std::optional<std::pair<std::string, std::string>>({{"", "日本語日本語"}}), std::optional<std::pair<std::string, std::string>>({{"日本語日本語", ""}}), {"", "日", "本", "語", "日", "本", "語", ""}},
    {"日本語日本語", "a", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"日本語日本語"}},
    {"日本語日本語", "bc", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"日本語日本語"}},
    {"日本語日本語", "zz", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"日本語日本語"}},
    {"日本語日本語", "日本", std::optional<size_t>(0), std::optional<size_t>(9), true, std::optional<std::string>("語日本語"), std::nullopt, 2, {0u, 9u}, std::optional<std::pair<std::string, std::string>>({{"", "語日本語"}}), std::optional<std::pair<std::string, std::string>>({{"日本語", "語"}}), {"", "語", "語"}},
    {"日本語日本語", "😀", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"日本語日本語"}},
    {"日本語日本語", "héllo", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"日本語日本語"}},
    {"日本語日本語", "ab", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"日本語日本語"}},
    {"aaa", "", std::optional<size_t>(0), std::optional<size_t>(3), true, std::optional<std::string>("aaa"), std::optional<std::string>("aaa"), 4, {0u, 1u, 2u, 3u}, std::optional<std::pair<std::string, std::string>>({{"", "aaa"}}), std::optional<std::pair<std::string, std::string>>({{"aaa", ""}}), {"", "a", "a", "a", ""}},
    {"aaa", "a", std::optional<size_t>(0), std::optional<size_t>(2), true, std::optional<std::string>("aa"), std::optional<std::string>("aa"), 3, {0u, 1u, 2u}, std::optional<std::pair<std::string, std::string>>({{"", "aa"}}), std::optional<std::pair<std::string, std::string>>({{"aa", ""}}), {"", "", "", ""}},
    {"aaa", "bc", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"aaa"}},
    {"aaa", "zz", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"aaa"}},
    {"aaa", "日本", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"aaa"}},
    {"aaa", "😀", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"aaa"}},
    {"aaa", "héllo", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"aaa"}},
    {"aaa", "ab", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"aaa"}},
    {"a😀b😀c", "", std::optional<size_t>(0), std::optional<size_t>(11), true, std::optional<std::string>("a😀b😀c"), std::optional<std::string>("a😀b😀c"), 6, {0u, 1u, 5u, 6u, 10u, 11u}, std::optional<std::pair<std::string, std::string>>({{"", "a😀b😀c"}}), std::optional<std::pair<std::string, std::string>>({{"a😀b😀c", ""}}), {"", "a", "😀", "b", "😀", "c", ""}},
    {"a😀b😀c", "a", std::optional<size_t>(0), std::optional<size_t>(0), true, std::optional<std::string>("😀b😀c"), std::nullopt, 1, {0u}, std::optional<std::pair<std::string, std::string>>({{"", "😀b😀c"}}), std::optional<std::pair<std::string, std::string>>({{"", "😀b😀c"}}), {"", "😀b😀c"}},
    {"a😀b😀c", "bc", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"a😀b😀c"}},
    {"a😀b😀c", "zz", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"a😀b😀c"}},
    {"a😀b😀c", "日本", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"a😀b😀c"}},
    {"a😀b😀c", "😀", std::optional<size_t>(1), std::optional<size_t>(6), true, std::nullopt, std::nullopt, 2, {1u, 6u}, std::optional<std::pair<std::string, std::string>>({{"a", "b😀c"}}), std::optional<std::pair<std::string, std::string>>({{"a😀b", "c"}}), {"a", "b", "c"}},
    {"a😀b😀c", "héllo", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"a😀b😀c"}},
    {"a😀b😀c", "ab", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"a😀b😀c"}},
    {"héllo", "", std::optional<size_t>(0), std::optional<size_t>(6), true, std::optional<std::string>("héllo"), std::optional<std::string>("héllo"), 6, {0u, 1u, 3u, 4u, 5u, 6u}, std::optional<std::pair<std::string, std::string>>({{"", "héllo"}}), std::optional<std::pair<std::string, std::string>>({{"héllo", ""}}), {"", "h", "é", "l", "l", "o", ""}},
    {"héllo", "a", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo"}},
    {"héllo", "bc", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo"}},
    {"héllo", "zz", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo"}},
    {"héllo", "日本", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo"}},
    {"héllo", "😀", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo"}},
    {"héllo", "héllo", std::optional<size_t>(0), std::optional<size_t>(0), true, std::optional<std::string>(""), std::optional<std::string>(""), 1, {0u}, std::optional<std::pair<std::string, std::string>>({{"", ""}}), std::optional<std::pair<std::string, std::string>>({{"", ""}}), {"", ""}},
    {"héllo", "ab", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, 0, {}, std::nullopt, std::nullopt, {"héllo"}},
};

struct SearchCharCase {
  std::string s;
  char32_t c;
  std::optional<size_t> find, rfind;
  bool contains, starts, ends;
  std::optional<std::string> prefix, suffix;
  std::optional<std::pair<std::string, std::string>> once, ronce;
  std::vector<std::string> split;
};
inline const SearchCharCase kSearchChar[] = {
    {"", 0x61, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {""}},
    {"", 0xe9, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {""}},
    {"", 0x1f600, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {""}},
    {"", 0x7a, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {""}},
    {"", 0xa, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {""}},
    {"abcabc", 0x61, std::optional<size_t>(0), std::optional<size_t>(3), true, true, false, std::optional<std::string>("bcabc"), std::nullopt, std::optional<std::pair<std::string, std::string>>({{"", "bcabc"}}), std::optional<std::pair<std::string, std::string>>({{"abc", "bc"}}), {"", "bc", "bc"}},
    {"abcabc", 0xe9, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"abcabc"}},
    {"abcabc", 0x1f600, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"abcabc"}},
    {"abcabc", 0x7a, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"abcabc"}},
    {"abcabc", 0xa, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"abcabc"}},
    {"héllo wörld", 0x61, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"héllo wörld"}},
    {"héllo wörld", 0xe9, std::optional<size_t>(1), std::optional<size_t>(1), true, false, false, std::nullopt, std::nullopt, std::optional<std::pair<std::string, std::string>>({{"h", "llo wörld"}}), std::optional<std::pair<std::string, std::string>>({{"h", "llo wörld"}}), {"h", "llo wörld"}},
    {"héllo wörld", 0x1f600, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"héllo wörld"}},
    {"héllo wörld", 0x7a, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"héllo wörld"}},
    {"héllo wörld", 0xa, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"héllo wörld"}},
    {"日本語日本語", 0x61, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"日本語日本語"}},
    {"日本語日本語", 0xe9, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"日本語日本語"}},
    {"日本語日本語", 0x1f600, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"日本語日本語"}},
    {"日本語日本語", 0x7a, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"日本語日本語"}},
    {"日本語日本語", 0xa, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"日本語日本語"}},
    {"aaa", 0x61, std::optional<size_t>(0), std::optional<size_t>(2), true, true, true, std::optional<std::string>("aa"), std::optional<std::string>("aa"), std::optional<std::pair<std::string, std::string>>({{"", "aa"}}), std::optional<std::pair<std::string, std::string>>({{"aa", ""}}), {"", "", "", ""}},
    {"aaa", 0xe9, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"aaa"}},
    {"aaa", 0x1f600, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"aaa"}},
    {"aaa", 0x7a, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"aaa"}},
    {"aaa", 0xa, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"aaa"}},
    {"a😀b😀c", 0x61, std::optional<size_t>(0), std::optional<size_t>(0), true, true, false, std::optional<std::string>("😀b😀c"), std::nullopt, std::optional<std::pair<std::string, std::string>>({{"", "😀b😀c"}}), std::optional<std::pair<std::string, std::string>>({{"", "😀b😀c"}}), {"", "😀b😀c"}},
    {"a😀b😀c", 0xe9, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"a😀b😀c"}},
    {"a😀b😀c", 0x1f600, std::optional<size_t>(1), std::optional<size_t>(6), true, false, false, std::nullopt, std::nullopt, std::optional<std::pair<std::string, std::string>>({{"a", "b😀c"}}), std::optional<std::pair<std::string, std::string>>({{"a😀b", "c"}}), {"a", "b", "c"}},
    {"a😀b😀c", 0x7a, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"a😀b😀c"}},
    {"a😀b😀c", 0xa, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"a😀b😀c"}},
    {"héllo", 0x61, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"héllo"}},
    {"héllo", 0xe9, std::optional<size_t>(1), std::optional<size_t>(1), true, false, false, std::nullopt, std::nullopt, std::optional<std::pair<std::string, std::string>>({{"h", "llo"}}), std::optional<std::pair<std::string, std::string>>({{"h", "llo"}}), {"h", "llo"}},
    {"héllo", 0x1f600, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"héllo"}},
    {"héllo", 0x7a, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"héllo"}},
    {"héllo", 0xa, std::nullopt, std::nullopt, false, false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, {"héllo"}},
};

struct FindIfCase {
  std::string s;
  std::optional<size_t> digit_first, digit_last;
  bool digit_any;
  std::optional<size_t> b_first, b_last;
  bool b_any;
  std::optional<size_t> upper_first, upper_last;
  bool upper_any;
};
inline const FindIfCase kFindIf[] = {
    {"abc", std::nullopt, std::nullopt, false, std::optional<size_t>(1), std::optional<size_t>(1), true, std::nullopt, std::nullopt, false},
    {"héllo", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, false},
    {"", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, false},
    {"a1b2", std::optional<size_t>(1), std::optional<size_t>(3), true, std::optional<size_t>(2), std::optional<size_t>(2), true, std::nullopt, std::nullopt, false},
    {"😀x", std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, false, std::nullopt, std::nullopt, false},
    {"A1b2C", std::optional<size_t>(1), std::optional<size_t>(3), true, std::optional<size_t>(2), std::optional<size_t>(2), true, std::optional<size_t>(0), std::optional<size_t>(4), true},
};

struct StrVecStr {
  std::string s;
  std::vector<std::string> want;
};
inline const StrVecStr kLines[] = {
    {"", {}},
    {"a", {"a"}},
    {"a\n", {"a"}},
    {"\n", {""}},
    {"\n\n", {"", ""}},
    {"a\n\n", {"a", ""}},
    {"a\r\n", {"a"}},
    {"a\r", {"a\r"}},
    {"a\rb", {"a\rb"}},
    {"a\r\r\n", {"a\r"}},
    {"a\nb\r\nc", {"a", "b", "c"}},
    {"a\r\nb\r\n", {"a", "b"}},
    {"日本語\n", {"日本語"}},
    {"a,b,,c", {"a,b,,c"}},
    {",a,", {",a,"}},
    {",", {","}},
    {"aXbXc", {"aXbXc"}},
    {"abc", {"abc"}},
    {"aaa", {"aaa"}},
    {"a,b", {"a,b"}},
    {" a b ", {" a b "}},
    {"a b", {"a b"}},
    {"ab", {"ab"}},
    {" a ", {" a "}},
    {" \t\n a \t\n", {" \t", " a \t"}},
    {"日本語 テスト", {"日本語 テスト"}},
    {"a​b", {"a​b"}},
    {"x\ry\nz", {"x\ry", "z"}},
};

struct SplitCase {
  std::string s, pat;
  std::vector<std::string> split, rsplit;
  std::vector<std::string> terminator;
};
inline const SplitCase kSplit[] = {
    {"", ",", {""}, {""}, {}},
    {"", "a", {""}, {""}, {}},
    {"", "", {"", ""}, {"", ""}, {""}},
    {"a", ",", {"a"}, {"a"}, {"a"}},
    {"a", "a", {"", ""}, {"", ""}, {""}},
    {"a", "", {"", "a", ""}, {"", "a", ""}, {"", "a"}},
    {"a\n", ",", {"a\n"}, {"a\n"}, {"a\n"}},
    {"a\n", "a", {"", "\n"}, {"\n", ""}, {"", "\n"}},
    {"a\n", "", {"", "a", "\n", ""}, {"", "\n", "a", ""}, {"", "a", "\n"}},
    {"\n", ",", {"\n"}, {"\n"}, {"\n"}},
    {"\n", "a", {"\n"}, {"\n"}, {"\n"}},
    {"\n", "", {"", "\n", ""}, {"", "\n", ""}, {"", "\n"}},
    {"\n\n", ",", {"\n\n"}, {"\n\n"}, {"\n\n"}},
    {"\n\n", "a", {"\n\n"}, {"\n\n"}, {"\n\n"}},
    {"\n\n", "", {"", "\n", "\n", ""}, {"", "\n", "\n", ""}, {"", "\n", "\n"}},
    {"a\n\n", ",", {"a\n\n"}, {"a\n\n"}, {"a\n\n"}},
    {"a\n\n", "a", {"", "\n\n"}, {"\n\n", ""}, {"", "\n\n"}},
    {"a\n\n", "", {"", "a", "\n", "\n", ""}, {"", "\n", "\n", "a", ""}, {"", "a", "\n", "\n"}},
    {"a\r\n", ",", {"a\r\n"}, {"a\r\n"}, {"a\r\n"}},
    {"a\r\n", "a", {"", "\r\n"}, {"\r\n", ""}, {"", "\r\n"}},
    {"a\r\n", "", {"", "a", "\r", "\n", ""}, {"", "\n", "\r", "a", ""}, {"", "a", "\r", "\n"}},
    {"a\r", ",", {"a\r"}, {"a\r"}, {"a\r"}},
    {"a\r", "a", {"", "\r"}, {"\r", ""}, {"", "\r"}},
    {"a\r", "", {"", "a", "\r", ""}, {"", "\r", "a", ""}, {"", "a", "\r"}},
    {"a\rb", ",", {"a\rb"}, {"a\rb"}, {"a\rb"}},
    {"a\rb", "a", {"", "\rb"}, {"\rb", ""}, {"", "\rb"}},
    {"a\rb", "", {"", "a", "\r", "b", ""}, {"", "b", "\r", "a", ""}, {"", "a", "\r", "b"}},
    {"a\r\r\n", ",", {"a\r\r\n"}, {"a\r\r\n"}, {"a\r\r\n"}},
    {"a\r\r\n", "a", {"", "\r\r\n"}, {"\r\r\n", ""}, {"", "\r\r\n"}},
    {"a\r\r\n", "", {"", "a", "\r", "\r", "\n", ""}, {"", "\n", "\r", "\r", "a", ""}, {"", "a", "\r", "\r", "\n"}},
    {"a\nb\r\nc", ",", {"a\nb\r\nc"}, {"a\nb\r\nc"}, {"a\nb\r\nc"}},
    {"a\nb\r\nc", "a", {"", "\nb\r\nc"}, {"\nb\r\nc", ""}, {"", "\nb\r\nc"}},
    {"a\nb\r\nc", "", {"", "a", "\n", "b", "\r", "\n", "c", ""}, {"", "c", "\n", "\r", "b", "\n", "a", ""}, {"", "a", "\n", "b", "\r", "\n", "c"}},
    {"a\r\nb\r\n", ",", {"a\r\nb\r\n"}, {"a\r\nb\r\n"}, {"a\r\nb\r\n"}},
    {"a\r\nb\r\n", "a", {"", "\r\nb\r\n"}, {"\r\nb\r\n", ""}, {"", "\r\nb\r\n"}},
    {"a\r\nb\r\n", "", {"", "a", "\r", "\n", "b", "\r", "\n", ""}, {"", "\n", "\r", "b", "\n", "\r", "a", ""}, {"", "a", "\r", "\n", "b", "\r", "\n"}},
    {"日本語\n", ",", {"日本語\n"}, {"日本語\n"}, {"日本語\n"}},
    {"日本語\n", "a", {"日本語\n"}, {"日本語\n"}, {"日本語\n"}},
    {"日本語\n", "", {"", "日", "本", "語", "\n", ""}, {"", "\n", "語", "本", "日", ""}, {"", "日", "本", "語", "\n"}},
    {"a,b,,c", ",", {"a", "b", "", "c"}, {"c", "", "b", "a"}, {"a", "b", "", "c"}},
    {"a,b,,c", "a", {"", ",b,,c"}, {",b,,c", ""}, {"", ",b,,c"}},
    {"a,b,,c", "", {"", "a", ",", "b", ",", ",", "c", ""}, {"", "c", ",", ",", "b", ",", "a", ""}, {"", "a", ",", "b", ",", ",", "c"}},
    {",a,", ",", {"", "a", ""}, {"", "a", ""}, {"", "a"}},
    {",a,", "a", {",", ","}, {",", ","}, {",", ","}},
    {",a,", "", {"", ",", "a", ",", ""}, {"", ",", "a", ",", ""}, {"", ",", "a", ","}},
    {",", ",", {"", ""}, {"", ""}, {""}},
    {",", "a", {","}, {","}, {","}},
    {",", "", {"", ",", ""}, {"", ",", ""}, {"", ","}},
    {"aXbXc", ",", {"aXbXc"}, {"aXbXc"}, {"aXbXc"}},
    {"aXbXc", "a", {"", "XbXc"}, {"XbXc", ""}, {"", "XbXc"}},
    {"aXbXc", "", {"", "a", "X", "b", "X", "c", ""}, {"", "c", "X", "b", "X", "a", ""}, {"", "a", "X", "b", "X", "c"}},
    {"abc", ",", {"abc"}, {"abc"}, {"abc"}},
    {"abc", "a", {"", "bc"}, {"bc", ""}, {"", "bc"}},
    {"abc", "", {"", "a", "b", "c", ""}, {"", "c", "b", "a", ""}, {"", "a", "b", "c"}},
    {"aaa", ",", {"aaa"}, {"aaa"}, {"aaa"}},
    {"aaa", "a", {"", "", "", ""}, {"", "", "", ""}, {"", "", ""}},
    {"aaa", "", {"", "a", "a", "a", ""}, {"", "a", "a", "a", ""}, {"", "a", "a", "a"}},
    {"a,b", ",", {"a", "b"}, {"b", "a"}, {"a", "b"}},
    {"a,b", "a", {"", ",b"}, {",b", ""}, {"", ",b"}},
    {"a,b", "", {"", "a", ",", "b", ""}, {"", "b", ",", "a", ""}, {"", "a", ",", "b"}},
    {" a b ", ",", {" a b "}, {" a b "}, {" a b "}},
    {" a b ", "a", {" ", " b "}, {" b ", " "}, {" ", " b "}},
    {" a b ", "", {"", " ", "a", " ", "b", " ", ""}, {"", " ", "b", " ", "a", " ", ""}, {"", " ", "a", " ", "b", " "}},
    {"a b", ",", {"a b"}, {"a b"}, {"a b"}},
    {"a b", "a", {"", " b"}, {" b", ""}, {"", " b"}},
    {"a b", "", {"", "a", " ", "b", ""}, {"", "b", " ", "a", ""}, {"", "a", " ", "b"}},
    {"ab", ",", {"ab"}, {"ab"}, {"ab"}},
    {"ab", "a", {"", "b"}, {"b", ""}, {"", "b"}},
    {"ab", "", {"", "a", "", "b", ""}, {"", "b", "", "a", ""}, {"", "a", "", "b"}},
    {" a ", ",", {" a "}, {" a "}, {" a "}},
    {" a ", "a", {" ", " "}, {" ", " "}, {" ", " "}},
    {" a ", "", {"", " ", "a", " ", ""}, {"", " ", "a", " ", ""}, {"", " ", "a", " "}},
    {" \t\n a \t\n", ",", {" \t\n a \t\n"}, {" \t\n a \t\n"}, {" \t\n a \t\n"}},
    {" \t\n a \t\n", "a", {" \t\n ", " \t\n"}, {" \t\n", " \t\n "}, {" \t\n ", " \t\n"}},
    {" \t\n a \t\n", "", {"", " ", "\t", "\n", " ", "a", " ", "\t", "\n", ""}, {"", "\n", "\t", " ", "a", " ", "\n", "\t", " ", ""}, {"", " ", "\t", "\n", " ", "a", " ", "\t", "\n"}},
    {"日本語 テスト", ",", {"日本語 テスト"}, {"日本語 テスト"}, {"日本語 テスト"}},
    {"日本語 テスト", "a", {"日本語 テスト"}, {"日本語 テスト"}, {"日本語 テスト"}},
    {"日本語 テスト", "", {"", "日", "本", "語", " ", "テ", "ス", "ト", ""}, {"", "ト", "ス", "テ", " ", "語", "本", "日", ""}, {"", "日", "本", "語", " ", "テ", "ス", "ト"}},
    {"a​b", ",", {"a​b"}, {"a​b"}, {"a​b"}},
    {"a​b", "a", {"", "​b"}, {"​b", ""}, {"", "​b"}},
    {"a​b", "", {"", "a", "​", "b", ""}, {"", "b", "​", "a", ""}, {"", "a", "​", "b"}},
    {"x\ry\nz", ",", {"x\ry\nz"}, {"x\ry\nz"}, {"x\ry\nz"}},
    {"x\ry\nz", "a", {"x\ry\nz"}, {"x\ry\nz"}, {"x\ry\nz"}},
    {"x\ry\nz", "", {"", "x", "\r", "y", "\n", "z", ""}, {"", "z", "\n", "y", "\r", "x", ""}, {"", "x", "\r", "y", "\n", "z"}},
};

struct SplitNCase {
  std::string s, pat;
  size_t n;
  std::vector<std::string> splitn, rsplitn;
};
inline const SplitNCase kSplitN[] = {
    {"", ",", 0, {}, {}},
    {"", ",", 1, {""}, {""}},
    {"", ",", 2, {""}, {""}},
    {"", ",", 3, {""}, {""}},
    {"", ",", 10, {""}, {""}},
    {"", "a", 0, {}, {}},
    {"", "a", 1, {""}, {""}},
    {"", "a", 2, {""}, {""}},
    {"", "a", 3, {""}, {""}},
    {"", "a", 10, {""}, {""}},
    {"", "", 0, {}, {}},
    {"", "", 1, {""}, {""}},
    {"", "", 2, {"", ""}, {"", ""}},
    {"", "", 3, {"", ""}, {"", ""}},
    {"", "", 10, {"", ""}, {"", ""}},
    {"a", ",", 0, {}, {}},
    {"a", ",", 1, {"a"}, {"a"}},
    {"a", ",", 2, {"a"}, {"a"}},
    {"a", ",", 3, {"a"}, {"a"}},
    {"a", ",", 10, {"a"}, {"a"}},
    {"a", "a", 0, {}, {}},
    {"a", "a", 1, {"a"}, {"a"}},
    {"a", "a", 2, {"", ""}, {"", ""}},
    {"a", "a", 3, {"", ""}, {"", ""}},
    {"a", "a", 10, {"", ""}, {"", ""}},
    {"a", "", 0, {}, {}},
    {"a", "", 1, {"a"}, {"a"}},
    {"a", "", 2, {"", "a"}, {"", "a"}},
    {"a", "", 3, {"", "a", ""}, {"", "a", ""}},
    {"a", "", 10, {"", "a", ""}, {"", "a", ""}},
    {"a\n", ",", 0, {}, {}},
    {"a\n", ",", 1, {"a\n"}, {"a\n"}},
    {"a\n", ",", 2, {"a\n"}, {"a\n"}},
    {"a\n", ",", 3, {"a\n"}, {"a\n"}},
    {"a\n", ",", 10, {"a\n"}, {"a\n"}},
    {"a\n", "a", 0, {}, {}},
    {"a\n", "a", 1, {"a\n"}, {"a\n"}},
    {"a\n", "a", 2, {"", "\n"}, {"\n", ""}},
    {"a\n", "a", 3, {"", "\n"}, {"\n", ""}},
    {"a\n", "a", 10, {"", "\n"}, {"\n", ""}},
    {"a\n", "", 0, {}, {}},
    {"a\n", "", 1, {"a\n"}, {"a\n"}},
    {"a\n", "", 2, {"", "a\n"}, {"", "a\n"}},
    {"a\n", "", 3, {"", "a", "\n"}, {"", "\n", "a"}},
    {"a\n", "", 10, {"", "a", "\n", ""}, {"", "\n", "a", ""}},
    {"\n", ",", 0, {}, {}},
    {"\n", ",", 1, {"\n"}, {"\n"}},
    {"\n", ",", 2, {"\n"}, {"\n"}},
    {"\n", ",", 3, {"\n"}, {"\n"}},
    {"\n", ",", 10, {"\n"}, {"\n"}},
    {"\n", "a", 0, {}, {}},
    {"\n", "a", 1, {"\n"}, {"\n"}},
    {"\n", "a", 2, {"\n"}, {"\n"}},
    {"\n", "a", 3, {"\n"}, {"\n"}},
    {"\n", "a", 10, {"\n"}, {"\n"}},
    {"\n", "", 0, {}, {}},
    {"\n", "", 1, {"\n"}, {"\n"}},
    {"\n", "", 2, {"", "\n"}, {"", "\n"}},
    {"\n", "", 3, {"", "\n", ""}, {"", "\n", ""}},
    {"\n", "", 10, {"", "\n", ""}, {"", "\n", ""}},
    {"\n\n", ",", 0, {}, {}},
    {"\n\n", ",", 1, {"\n\n"}, {"\n\n"}},
    {"\n\n", ",", 2, {"\n\n"}, {"\n\n"}},
    {"\n\n", ",", 3, {"\n\n"}, {"\n\n"}},
    {"\n\n", ",", 10, {"\n\n"}, {"\n\n"}},
    {"\n\n", "a", 0, {}, {}},
    {"\n\n", "a", 1, {"\n\n"}, {"\n\n"}},
    {"\n\n", "a", 2, {"\n\n"}, {"\n\n"}},
    {"\n\n", "a", 3, {"\n\n"}, {"\n\n"}},
    {"\n\n", "a", 10, {"\n\n"}, {"\n\n"}},
    {"\n\n", "", 0, {}, {}},
    {"\n\n", "", 1, {"\n\n"}, {"\n\n"}},
    {"\n\n", "", 2, {"", "\n\n"}, {"", "\n\n"}},
    {"\n\n", "", 3, {"", "\n", "\n"}, {"", "\n", "\n"}},
    {"\n\n", "", 10, {"", "\n", "\n", ""}, {"", "\n", "\n", ""}},
    {"a\n\n", ",", 0, {}, {}},
    {"a\n\n", ",", 1, {"a\n\n"}, {"a\n\n"}},
    {"a\n\n", ",", 2, {"a\n\n"}, {"a\n\n"}},
    {"a\n\n", ",", 3, {"a\n\n"}, {"a\n\n"}},
    {"a\n\n", ",", 10, {"a\n\n"}, {"a\n\n"}},
    {"a\n\n", "a", 0, {}, {}},
    {"a\n\n", "a", 1, {"a\n\n"}, {"a\n\n"}},
    {"a\n\n", "a", 2, {"", "\n\n"}, {"\n\n", ""}},
    {"a\n\n", "a", 3, {"", "\n\n"}, {"\n\n", ""}},
    {"a\n\n", "a", 10, {"", "\n\n"}, {"\n\n", ""}},
    {"a\n\n", "", 0, {}, {}},
    {"a\n\n", "", 1, {"a\n\n"}, {"a\n\n"}},
    {"a\n\n", "", 2, {"", "a\n\n"}, {"", "a\n\n"}},
    {"a\n\n", "", 3, {"", "a", "\n\n"}, {"", "\n", "a\n"}},
    {"a\n\n", "", 10, {"", "a", "\n", "\n", ""}, {"", "\n", "\n", "a", ""}},
    {"a\r\n", ",", 0, {}, {}},
    {"a\r\n", ",", 1, {"a\r\n"}, {"a\r\n"}},
    {"a\r\n", ",", 2, {"a\r\n"}, {"a\r\n"}},
    {"a\r\n", ",", 3, {"a\r\n"}, {"a\r\n"}},
    {"a\r\n", ",", 10, {"a\r\n"}, {"a\r\n"}},
    {"a\r\n", "a", 0, {}, {}},
    {"a\r\n", "a", 1, {"a\r\n"}, {"a\r\n"}},
    {"a\r\n", "a", 2, {"", "\r\n"}, {"\r\n", ""}},
    {"a\r\n", "a", 3, {"", "\r\n"}, {"\r\n", ""}},
    {"a\r\n", "a", 10, {"", "\r\n"}, {"\r\n", ""}},
    {"a\r\n", "", 0, {}, {}},
    {"a\r\n", "", 1, {"a\r\n"}, {"a\r\n"}},
    {"a\r\n", "", 2, {"", "a\r\n"}, {"", "a\r\n"}},
    {"a\r\n", "", 3, {"", "a", "\r\n"}, {"", "\n", "a\r"}},
    {"a\r\n", "", 10, {"", "a", "\r", "\n", ""}, {"", "\n", "\r", "a", ""}},
    {"a\r", ",", 0, {}, {}},
    {"a\r", ",", 1, {"a\r"}, {"a\r"}},
    {"a\r", ",", 2, {"a\r"}, {"a\r"}},
    {"a\r", ",", 3, {"a\r"}, {"a\r"}},
    {"a\r", ",", 10, {"a\r"}, {"a\r"}},
    {"a\r", "a", 0, {}, {}},
    {"a\r", "a", 1, {"a\r"}, {"a\r"}},
    {"a\r", "a", 2, {"", "\r"}, {"\r", ""}},
    {"a\r", "a", 3, {"", "\r"}, {"\r", ""}},
    {"a\r", "a", 10, {"", "\r"}, {"\r", ""}},
    {"a\r", "", 0, {}, {}},
    {"a\r", "", 1, {"a\r"}, {"a\r"}},
    {"a\r", "", 2, {"", "a\r"}, {"", "a\r"}},
    {"a\r", "", 3, {"", "a", "\r"}, {"", "\r", "a"}},
    {"a\r", "", 10, {"", "a", "\r", ""}, {"", "\r", "a", ""}},
    {"a\rb", ",", 0, {}, {}},
    {"a\rb", ",", 1, {"a\rb"}, {"a\rb"}},
    {"a\rb", ",", 2, {"a\rb"}, {"a\rb"}},
    {"a\rb", ",", 3, {"a\rb"}, {"a\rb"}},
    {"a\rb", ",", 10, {"a\rb"}, {"a\rb"}},
    {"a\rb", "a", 0, {}, {}},
    {"a\rb", "a", 1, {"a\rb"}, {"a\rb"}},
    {"a\rb", "a", 2, {"", "\rb"}, {"\rb", ""}},
    {"a\rb", "a", 3, {"", "\rb"}, {"\rb", ""}},
    {"a\rb", "a", 10, {"", "\rb"}, {"\rb", ""}},
    {"a\rb", "", 0, {}, {}},
    {"a\rb", "", 1, {"a\rb"}, {"a\rb"}},
    {"a\rb", "", 2, {"", "a\rb"}, {"", "a\rb"}},
    {"a\rb", "", 3, {"", "a", "\rb"}, {"", "b", "a\r"}},
    {"a\rb", "", 10, {"", "a", "\r", "b", ""}, {"", "b", "\r", "a", ""}},
    {"a\r\r\n", ",", 0, {}, {}},
    {"a\r\r\n", ",", 1, {"a\r\r\n"}, {"a\r\r\n"}},
    {"a\r\r\n", ",", 2, {"a\r\r\n"}, {"a\r\r\n"}},
    {"a\r\r\n", ",", 3, {"a\r\r\n"}, {"a\r\r\n"}},
    {"a\r\r\n", ",", 10, {"a\r\r\n"}, {"a\r\r\n"}},
    {"a\r\r\n", "a", 0, {}, {}},
    {"a\r\r\n", "a", 1, {"a\r\r\n"}, {"a\r\r\n"}},
    {"a\r\r\n", "a", 2, {"", "\r\r\n"}, {"\r\r\n", ""}},
    {"a\r\r\n", "a", 3, {"", "\r\r\n"}, {"\r\r\n", ""}},
    {"a\r\r\n", "a", 10, {"", "\r\r\n"}, {"\r\r\n", ""}},
    {"a\r\r\n", "", 0, {}, {}},
    {"a\r\r\n", "", 1, {"a\r\r\n"}, {"a\r\r\n"}},
    {"a\r\r\n", "", 2, {"", "a\r\r\n"}, {"", "a\r\r\n"}},
    {"a\r\r\n", "", 3, {"", "a", "\r\r\n"}, {"", "\n", "a\r\r"}},
    {"a\r\r\n", "", 10, {"", "a", "\r", "\r", "\n", ""}, {"", "\n", "\r", "\r", "a", ""}},
    {"a\nb\r\nc", ",", 0, {}, {}},
    {"a\nb\r\nc", ",", 1, {"a\nb\r\nc"}, {"a\nb\r\nc"}},
    {"a\nb\r\nc", ",", 2, {"a\nb\r\nc"}, {"a\nb\r\nc"}},
    {"a\nb\r\nc", ",", 3, {"a\nb\r\nc"}, {"a\nb\r\nc"}},
    {"a\nb\r\nc", ",", 10, {"a\nb\r\nc"}, {"a\nb\r\nc"}},
    {"a\nb\r\nc", "a", 0, {}, {}},
    {"a\nb\r\nc", "a", 1, {"a\nb\r\nc"}, {"a\nb\r\nc"}},
    {"a\nb\r\nc", "a", 2, {"", "\nb\r\nc"}, {"\nb\r\nc", ""}},
    {"a\nb\r\nc", "a", 3, {"", "\nb\r\nc"}, {"\nb\r\nc", ""}},
    {"a\nb\r\nc", "a", 10, {"", "\nb\r\nc"}, {"\nb\r\nc", ""}},
    {"a\nb\r\nc", "", 0, {}, {}},
    {"a\nb\r\nc", "", 1, {"a\nb\r\nc"}, {"a\nb\r\nc"}},
    {"a\nb\r\nc", "", 2, {"", "a\nb\r\nc"}, {"", "a\nb\r\nc"}},
    {"a\nb\r\nc", "", 3, {"", "a", "\nb\r\nc"}, {"", "c", "a\nb\r\n"}},
    {"a\nb\r\nc", "", 10, {"", "a", "\n", "b", "\r", "\n", "c", ""}, {"", "c", "\n", "\r", "b", "\n", "a", ""}},
    {"a\r\nb\r\n", ",", 0, {}, {}},
    {"a\r\nb\r\n", ",", 1, {"a\r\nb\r\n"}, {"a\r\nb\r\n"}},
    {"a\r\nb\r\n", ",", 2, {"a\r\nb\r\n"}, {"a\r\nb\r\n"}},
    {"a\r\nb\r\n", ",", 3, {"a\r\nb\r\n"}, {"a\r\nb\r\n"}},
    {"a\r\nb\r\n", ",", 10, {"a\r\nb\r\n"}, {"a\r\nb\r\n"}},
    {"a\r\nb\r\n", "a", 0, {}, {}},
    {"a\r\nb\r\n", "a", 1, {"a\r\nb\r\n"}, {"a\r\nb\r\n"}},
    {"a\r\nb\r\n", "a", 2, {"", "\r\nb\r\n"}, {"\r\nb\r\n", ""}},
    {"a\r\nb\r\n", "a", 3, {"", "\r\nb\r\n"}, {"\r\nb\r\n", ""}},
    {"a\r\nb\r\n", "a", 10, {"", "\r\nb\r\n"}, {"\r\nb\r\n", ""}},
    {"a\r\nb\r\n", "", 0, {}, {}},
    {"a\r\nb\r\n", "", 1, {"a\r\nb\r\n"}, {"a\r\nb\r\n"}},
    {"a\r\nb\r\n", "", 2, {"", "a\r\nb\r\n"}, {"", "a\r\nb\r\n"}},
    {"a\r\nb\r\n", "", 3, {"", "a", "\r\nb\r\n"}, {"", "\n", "a\r\nb\r"}},
    {"a\r\nb\r\n", "", 10, {"", "a", "\r", "\n", "b", "\r", "\n", ""}, {"", "\n", "\r", "b", "\n", "\r", "a", ""}},
    {"日本語\n", ",", 0, {}, {}},
    {"日本語\n", ",", 1, {"日本語\n"}, {"日本語\n"}},
    {"日本語\n", ",", 2, {"日本語\n"}, {"日本語\n"}},
    {"日本語\n", ",", 3, {"日本語\n"}, {"日本語\n"}},
    {"日本語\n", ",", 10, {"日本語\n"}, {"日本語\n"}},
    {"日本語\n", "a", 0, {}, {}},
    {"日本語\n", "a", 1, {"日本語\n"}, {"日本語\n"}},
    {"日本語\n", "a", 2, {"日本語\n"}, {"日本語\n"}},
    {"日本語\n", "a", 3, {"日本語\n"}, {"日本語\n"}},
    {"日本語\n", "a", 10, {"日本語\n"}, {"日本語\n"}},
    {"日本語\n", "", 0, {}, {}},
    {"日本語\n", "", 1, {"日本語\n"}, {"日本語\n"}},
    {"日本語\n", "", 2, {"", "日本語\n"}, {"", "日本語\n"}},
    {"日本語\n", "", 3, {"", "日", "本語\n"}, {"", "\n", "日本語"}},
    {"日本語\n", "", 10, {"", "日", "本", "語", "\n", ""}, {"", "\n", "語", "本", "日", ""}},
    {"a,b,,c", ",", 0, {}, {}},
    {"a,b,,c", ",", 1, {"a,b,,c"}, {"a,b,,c"}},
    {"a,b,,c", ",", 2, {"a", "b,,c"}, {"c", "a,b,"}},
    {"a,b,,c", ",", 3, {"a", "b", ",c"}, {"c", "", "a,b"}},
    {"a,b,,c", ",", 10, {"a", "b", "", "c"}, {"c", "", "b", "a"}},
    {"a,b,,c", "a", 0, {}, {}},
    {"a,b,,c", "a", 1, {"a,b,,c"}, {"a,b,,c"}},
    {"a,b,,c", "a", 2, {"", ",b,,c"}, {",b,,c", ""}},
    {"a,b,,c", "a", 3, {"", ",b,,c"}, {",b,,c", ""}},
    {"a,b,,c", "a", 10, {"", ",b,,c"}, {",b,,c", ""}},
    {"a,b,,c", "", 0, {}, {}},
    {"a,b,,c", "", 1, {"a,b,,c"}, {"a,b,,c"}},
    {"a,b,,c", "", 2, {"", "a,b,,c"}, {"", "a,b,,c"}},
    {"a,b,,c", "", 3, {"", "a", ",b,,c"}, {"", "c", "a,b,,"}},
    {"a,b,,c", "", 10, {"", "a", ",", "b", ",", ",", "c", ""}, {"", "c", ",", ",", "b", ",", "a", ""}},
    {",a,", ",", 0, {}, {}},
    {",a,", ",", 1, {",a,"}, {",a,"}},
    {",a,", ",", 2, {"", "a,"}, {"", ",a"}},
    {",a,", ",", 3, {"", "a", ""}, {"", "a", ""}},
    {",a,", ",", 10, {"", "a", ""}, {"", "a", ""}},
    {",a,", "a", 0, {}, {}},
    {",a,", "a", 1, {",a,"}, {",a,"}},
    {",a,", "a", 2, {",", ","}, {",", ","}},
    {",a,", "a", 3, {",", ","}, {",", ","}},
    {",a,", "a", 10, {",", ","}, {",", ","}},
    {",a,", "", 0, {}, {}},
    {",a,", "", 1, {",a,"}, {",a,"}},
    {",a,", "", 2, {"", ",a,"}, {"", ",a,"}},
    {",a,", "", 3, {"", ",", "a,"}, {"", ",", ",a"}},
    {",a,", "", 10, {"", ",", "a", ",", ""}, {"", ",", "a", ",", ""}},
    {",", ",", 0, {}, {}},
    {",", ",", 1, {","}, {","}},
    {",", ",", 2, {"", ""}, {"", ""}},
    {",", ",", 3, {"", ""}, {"", ""}},
    {",", ",", 10, {"", ""}, {"", ""}},
    {",", "a", 0, {}, {}},
    {",", "a", 1, {","}, {","}},
    {",", "a", 2, {","}, {","}},
    {",", "a", 3, {","}, {","}},
    {",", "a", 10, {","}, {","}},
    {",", "", 0, {}, {}},
    {",", "", 1, {","}, {","}},
    {",", "", 2, {"", ","}, {"", ","}},
    {",", "", 3, {"", ",", ""}, {"", ",", ""}},
    {",", "", 10, {"", ",", ""}, {"", ",", ""}},
    {"aXbXc", ",", 0, {}, {}},
    {"aXbXc", ",", 1, {"aXbXc"}, {"aXbXc"}},
    {"aXbXc", ",", 2, {"aXbXc"}, {"aXbXc"}},
    {"aXbXc", ",", 3, {"aXbXc"}, {"aXbXc"}},
    {"aXbXc", ",", 10, {"aXbXc"}, {"aXbXc"}},
    {"aXbXc", "a", 0, {}, {}},
    {"aXbXc", "a", 1, {"aXbXc"}, {"aXbXc"}},
    {"aXbXc", "a", 2, {"", "XbXc"}, {"XbXc", ""}},
    {"aXbXc", "a", 3, {"", "XbXc"}, {"XbXc", ""}},
    {"aXbXc", "a", 10, {"", "XbXc"}, {"XbXc", ""}},
    {"aXbXc", "", 0, {}, {}},
    {"aXbXc", "", 1, {"aXbXc"}, {"aXbXc"}},
    {"aXbXc", "", 2, {"", "aXbXc"}, {"", "aXbXc"}},
    {"aXbXc", "", 3, {"", "a", "XbXc"}, {"", "c", "aXbX"}},
    {"aXbXc", "", 10, {"", "a", "X", "b", "X", "c", ""}, {"", "c", "X", "b", "X", "a", ""}},
    {"abc", ",", 0, {}, {}},
    {"abc", ",", 1, {"abc"}, {"abc"}},
    {"abc", ",", 2, {"abc"}, {"abc"}},
    {"abc", ",", 3, {"abc"}, {"abc"}},
    {"abc", ",", 10, {"abc"}, {"abc"}},
    {"abc", "a", 0, {}, {}},
    {"abc", "a", 1, {"abc"}, {"abc"}},
    {"abc", "a", 2, {"", "bc"}, {"bc", ""}},
    {"abc", "a", 3, {"", "bc"}, {"bc", ""}},
    {"abc", "a", 10, {"", "bc"}, {"bc", ""}},
    {"abc", "", 0, {}, {}},
    {"abc", "", 1, {"abc"}, {"abc"}},
    {"abc", "", 2, {"", "abc"}, {"", "abc"}},
    {"abc", "", 3, {"", "a", "bc"}, {"", "c", "ab"}},
    {"abc", "", 10, {"", "a", "b", "c", ""}, {"", "c", "b", "a", ""}},
    {"aaa", ",", 0, {}, {}},
    {"aaa", ",", 1, {"aaa"}, {"aaa"}},
    {"aaa", ",", 2, {"aaa"}, {"aaa"}},
    {"aaa", ",", 3, {"aaa"}, {"aaa"}},
    {"aaa", ",", 10, {"aaa"}, {"aaa"}},
    {"aaa", "a", 0, {}, {}},
    {"aaa", "a", 1, {"aaa"}, {"aaa"}},
    {"aaa", "a", 2, {"", "aa"}, {"", "aa"}},
    {"aaa", "a", 3, {"", "", "a"}, {"", "", "a"}},
    {"aaa", "a", 10, {"", "", "", ""}, {"", "", "", ""}},
    {"aaa", "", 0, {}, {}},
    {"aaa", "", 1, {"aaa"}, {"aaa"}},
    {"aaa", "", 2, {"", "aaa"}, {"", "aaa"}},
    {"aaa", "", 3, {"", "a", "aa"}, {"", "a", "aa"}},
    {"aaa", "", 10, {"", "a", "a", "a", ""}, {"", "a", "a", "a", ""}},
    {"a,b", ",", 0, {}, {}},
    {"a,b", ",", 1, {"a,b"}, {"a,b"}},
    {"a,b", ",", 2, {"a", "b"}, {"b", "a"}},
    {"a,b", ",", 3, {"a", "b"}, {"b", "a"}},
    {"a,b", ",", 10, {"a", "b"}, {"b", "a"}},
    {"a,b", "a", 0, {}, {}},
    {"a,b", "a", 1, {"a,b"}, {"a,b"}},
    {"a,b", "a", 2, {"", ",b"}, {",b", ""}},
    {"a,b", "a", 3, {"", ",b"}, {",b", ""}},
    {"a,b", "a", 10, {"", ",b"}, {",b", ""}},
    {"a,b", "", 0, {}, {}},
    {"a,b", "", 1, {"a,b"}, {"a,b"}},
    {"a,b", "", 2, {"", "a,b"}, {"", "a,b"}},
    {"a,b", "", 3, {"", "a", ",b"}, {"", "b", "a,"}},
    {"a,b", "", 10, {"", "a", ",", "b", ""}, {"", "b", ",", "a", ""}},
    {" a b ", ",", 0, {}, {}},
    {" a b ", ",", 1, {" a b "}, {" a b "}},
    {" a b ", ",", 2, {" a b "}, {" a b "}},
    {" a b ", ",", 3, {" a b "}, {" a b "}},
    {" a b ", ",", 10, {" a b "}, {" a b "}},
    {" a b ", "a", 0, {}, {}},
    {" a b ", "a", 1, {" a b "}, {" a b "}},
    {" a b ", "a", 2, {" ", " b "}, {" b ", " "}},
    {" a b ", "a", 3, {" ", " b "}, {" b ", " "}},
    {" a b ", "a", 10, {" ", " b "}, {" b ", " "}},
    {" a b ", "", 0, {}, {}},
    {" a b ", "", 1, {" a b "}, {" a b "}},
    {" a b ", "", 2, {"", " a b "}, {"", " a b "}},
    {" a b ", "", 3, {"", " ", "a b "}, {"", " ", " a b"}},
    {" a b ", "", 10, {"", " ", "a", " ", "b", " ", ""}, {"", " ", "b", " ", "a", " ", ""}},
    {"a b", ",", 0, {}, {}},
    {"a b", ",", 1, {"a b"}, {"a b"}},
    {"a b", ",", 2, {"a b"}, {"a b"}},
    {"a b", ",", 3, {"a b"}, {"a b"}},
    {"a b", ",", 10, {"a b"}, {"a b"}},
    {"a b", "a", 0, {}, {}},
    {"a b", "a", 1, {"a b"}, {"a b"}},
    {"a b", "a", 2, {"", " b"}, {" b", ""}},
    {"a b", "a", 3, {"", " b"}, {" b", ""}},
    {"a b", "a", 10, {"", " b"}, {" b", ""}},
    {"a b", "", 0, {}, {}},
    {"a b", "", 1, {"a b"}, {"a b"}},
    {"a b", "", 2, {"", "a b"}, {"", "a b"}},
    {"a b", "", 3, {"", "a", " b"}, {"", "b", "a "}},
    {"a b", "", 10, {"", "a", " ", "b", ""}, {"", "b", " ", "a", ""}},
    {"ab", ",", 0, {}, {}},
    {"ab", ",", 1, {"ab"}, {"ab"}},
    {"ab", ",", 2, {"ab"}, {"ab"}},
    {"ab", ",", 3, {"ab"}, {"ab"}},
    {"ab", ",", 10, {"ab"}, {"ab"}},
    {"ab", "a", 0, {}, {}},
    {"ab", "a", 1, {"ab"}, {"ab"}},
    {"ab", "a", 2, {"", "b"}, {"b", ""}},
    {"ab", "a", 3, {"", "b"}, {"b", ""}},
    {"ab", "a", 10, {"", "b"}, {"b", ""}},
    {"ab", "", 0, {}, {}},
    {"ab", "", 1, {"ab"}, {"ab"}},
    {"ab", "", 2, {"", "ab"}, {"", "ab"}},
    {"ab", "", 3, {"", "a", "b"}, {"", "b", "a"}},
    {"ab", "", 10, {"", "a", "", "b", ""}, {"", "b", "", "a", ""}},
    {" a ", ",", 0, {}, {}},
    {" a ", ",", 1, {" a "}, {" a "}},
    {" a ", ",", 2, {" a "}, {" a "}},
    {" a ", ",", 3, {" a "}, {" a "}},
    {" a ", ",", 10, {" a "}, {" a "}},
    {" a ", "a", 0, {}, {}},
    {" a ", "a", 1, {" a "}, {" a "}},
    {" a ", "a", 2, {" ", " "}, {" ", " "}},
    {" a ", "a", 3, {" ", " "}, {" ", " "}},
    {" a ", "a", 10, {" ", " "}, {" ", " "}},
    {" a ", "", 0, {}, {}},
    {" a ", "", 1, {" a "}, {" a "}},
    {" a ", "", 2, {"", " a "}, {"", " a "}},
    {" a ", "", 3, {"", " ", "a "}, {"", " ", " a"}},
    {" a ", "", 10, {"", " ", "a", " ", ""}, {"", " ", "a", " ", ""}},
    {" \t\n a \t\n", ",", 0, {}, {}},
    {" \t\n a \t\n", ",", 1, {" \t\n a \t\n"}, {" \t\n a \t\n"}},
    {" \t\n a \t\n", ",", 2, {" \t\n a \t\n"}, {" \t\n a \t\n"}},
    {" \t\n a \t\n", ",", 3, {" \t\n a \t\n"}, {" \t\n a \t\n"}},
    {" \t\n a \t\n", ",", 10, {" \t\n a \t\n"}, {" \t\n a \t\n"}},
    {" \t\n a \t\n", "a", 0, {}, {}},
    {" \t\n a \t\n", "a", 1, {" \t\n a \t\n"}, {" \t\n a \t\n"}},
    {" \t\n a \t\n", "a", 2, {" \t\n ", " \t\n"}, {" \t\n", " \t\n "}},
    {" \t\n a \t\n", "a", 3, {" \t\n ", " \t\n"}, {" \t\n", " \t\n "}},
    {" \t\n a \t\n", "a", 10, {" \t\n ", " \t\n"}, {" \t\n", " \t\n "}},
    {" \t\n a \t\n", "", 0, {}, {}},
    {" \t\n a \t\n", "", 1, {" \t\n a \t\n"}, {" \t\n a \t\n"}},
    {" \t\n a \t\n", "", 2, {"", " \t\n a \t\n"}, {"", " \t\n a \t\n"}},
    {" \t\n a \t\n", "", 3, {"", " ", "\t\n a \t\n"}, {"", "\n", " \t\n a \t"}},
    {" \t\n a \t\n", "", 10, {"", " ", "\t", "\n", " ", "a", " ", "\t", "\n", ""}, {"", "\n", "\t", " ", "a", " ", "\n", "\t", " ", ""}},
    {"日本語 テスト", ",", 0, {}, {}},
    {"日本語 テスト", ",", 1, {"日本語 テスト"}, {"日本語 テスト"}},
    {"日本語 テスト", ",", 2, {"日本語 テスト"}, {"日本語 テスト"}},
    {"日本語 テスト", ",", 3, {"日本語 テスト"}, {"日本語 テスト"}},
    {"日本語 テスト", ",", 10, {"日本語 テスト"}, {"日本語 テスト"}},
    {"日本語 テスト", "a", 0, {}, {}},
    {"日本語 テスト", "a", 1, {"日本語 テスト"}, {"日本語 テスト"}},
    {"日本語 テスト", "a", 2, {"日本語 テスト"}, {"日本語 テスト"}},
    {"日本語 テスト", "a", 3, {"日本語 テスト"}, {"日本語 テスト"}},
    {"日本語 テスト", "a", 10, {"日本語 テスト"}, {"日本語 テスト"}},
    {"日本語 テスト", "", 0, {}, {}},
    {"日本語 テスト", "", 1, {"日本語 テスト"}, {"日本語 テスト"}},
    {"日本語 テスト", "", 2, {"", "日本語 テスト"}, {"", "日本語 テスト"}},
    {"日本語 テスト", "", 3, {"", "日", "本語 テスト"}, {"", "ト", "日本語 テス"}},
    {"日本語 テスト", "", 10, {"", "日", "本", "語", " ", "テ", "ス", "ト", ""}, {"", "ト", "ス", "テ", " ", "語", "本", "日", ""}},
    {"a​b", ",", 0, {}, {}},
    {"a​b", ",", 1, {"a​b"}, {"a​b"}},
    {"a​b", ",", 2, {"a​b"}, {"a​b"}},
    {"a​b", ",", 3, {"a​b"}, {"a​b"}},
    {"a​b", ",", 10, {"a​b"}, {"a​b"}},
    {"a​b", "a", 0, {}, {}},
    {"a​b", "a", 1, {"a​b"}, {"a​b"}},
    {"a​b", "a", 2, {"", "​b"}, {"​b", ""}},
    {"a​b", "a", 3, {"", "​b"}, {"​b", ""}},
    {"a​b", "a", 10, {"", "​b"}, {"​b", ""}},
    {"a​b", "", 0, {}, {}},
    {"a​b", "", 1, {"a​b"}, {"a​b"}},
    {"a​b", "", 2, {"", "a​b"}, {"", "a​b"}},
    {"a​b", "", 3, {"", "a", "​b"}, {"", "b", "a​"}},
    {"a​b", "", 10, {"", "a", "​", "b", ""}, {"", "b", "​", "a", ""}},
    {"x\ry\nz", ",", 0, {}, {}},
    {"x\ry\nz", ",", 1, {"x\ry\nz"}, {"x\ry\nz"}},
    {"x\ry\nz", ",", 2, {"x\ry\nz"}, {"x\ry\nz"}},
    {"x\ry\nz", ",", 3, {"x\ry\nz"}, {"x\ry\nz"}},
    {"x\ry\nz", ",", 10, {"x\ry\nz"}, {"x\ry\nz"}},
    {"x\ry\nz", "a", 0, {}, {}},
    {"x\ry\nz", "a", 1, {"x\ry\nz"}, {"x\ry\nz"}},
    {"x\ry\nz", "a", 2, {"x\ry\nz"}, {"x\ry\nz"}},
    {"x\ry\nz", "a", 3, {"x\ry\nz"}, {"x\ry\nz"}},
    {"x\ry\nz", "a", 10, {"x\ry\nz"}, {"x\ry\nz"}},
    {"x\ry\nz", "", 0, {}, {}},
    {"x\ry\nz", "", 1, {"x\ry\nz"}, {"x\ry\nz"}},
    {"x\ry\nz", "", 2, {"", "x\ry\nz"}, {"", "x\ry\nz"}},
    {"x\ry\nz", "", 3, {"", "x", "\ry\nz"}, {"", "z", "x\ry\n"}},
    {"x\ry\nz", "", 10, {"", "x", "\r", "y", "\n", "z", ""}, {"", "z", "\n", "y", "\r", "x", ""}},
};

struct WsSplitCase {
  std::string s;
  std::vector<std::string> ws, ascii;
};
inline const WsSplitCase kWhitespaceSplit[] = {
    {"", {}, {}},
    {"a", {"a"}, {"a"}},
    {"a\n", {"a"}, {"a"}},
    {"\n", {}, {}},
    {"\n\n", {}, {}},
    {"a\n\n", {"a"}, {"a"}},
    {"a\r\n", {"a"}, {"a"}},
    {"a\r", {"a"}, {"a"}},
    {"a\rb", {"a", "b"}, {"a", "b"}},
    {"a\r\r\n", {"a"}, {"a"}},
    {"a\nb\r\nc", {"a", "b", "c"}, {"a", "b", "c"}},
    {"a\r\nb\r\n", {"a", "b"}, {"a", "b"}},
    {"日本語\n", {"日本語"}, {"日本語"}},
    {"a,b,,c", {"a,b,,c"}, {"a,b,,c"}},
    {",a,", {",a,"}, {",a,"}},
    {",", {","}, {","}},
    {"aXbXc", {"aXbXc"}, {"aXbXc"}},
    {"abc", {"abc"}, {"abc"}},
    {"aaa", {"aaa"}, {"aaa"}},
    {"a,b", {"a,b"}, {"a,b"}},
    {" a b ", {"a", "b"}, {"a", "b"}},
    {"a b", {"a", "b"}, {"a b"}},
    {"ab", {"a", "b"}, {"ab"}},
    {" a ", {"a"}, {" a "}},
    {" \t\n a \t\n", {"a"}, {"a"}},
    {"日本語 テスト", {"日本語", "テスト"}, {"日本語", "テスト"}},
    {"a​b", {"a​b"}, {"a​b"}},
    {"x\ry\nz", {"x", "y", "z"}, {"x", "y", "z"}},
};

struct SplitInclCase {
  std::string s;
  char32_t c;
  std::vector<std::string> want;
};
inline const SplitInclCase kSplitInclusive[] = {
    {"", 0xa, {}},
    {"", 0x2c, {}},
    {"", 0x61, {}},
    {"a", 0xa, {"a"}},
    {"a", 0x2c, {"a"}},
    {"a", 0x61, {"a"}},
    {"a\n", 0xa, {"a\n"}},
    {"a\n", 0x2c, {"a\n"}},
    {"a\n", 0x61, {"a", "\n"}},
    {"\n", 0xa, {"\n"}},
    {"\n", 0x2c, {"\n"}},
    {"\n", 0x61, {"\n"}},
    {"\n\n", 0xa, {"\n", "\n"}},
    {"\n\n", 0x2c, {"\n\n"}},
    {"\n\n", 0x61, {"\n\n"}},
    {"a\n\n", 0xa, {"a\n", "\n"}},
    {"a\n\n", 0x2c, {"a\n\n"}},
    {"a\n\n", 0x61, {"a", "\n\n"}},
    {"a\r\n", 0xa, {"a\r\n"}},
    {"a\r\n", 0x2c, {"a\r\n"}},
    {"a\r\n", 0x61, {"a", "\r\n"}},
    {"a\r", 0xa, {"a\r"}},
    {"a\r", 0x2c, {"a\r"}},
    {"a\r", 0x61, {"a", "\r"}},
    {"a\rb", 0xa, {"a\rb"}},
    {"a\rb", 0x2c, {"a\rb"}},
    {"a\rb", 0x61, {"a", "\rb"}},
    {"a\r\r\n", 0xa, {"a\r\r\n"}},
    {"a\r\r\n", 0x2c, {"a\r\r\n"}},
    {"a\r\r\n", 0x61, {"a", "\r\r\n"}},
    {"a\nb\r\nc", 0xa, {"a\n", "b\r\n", "c"}},
    {"a\nb\r\nc", 0x2c, {"a\nb\r\nc"}},
    {"a\nb\r\nc", 0x61, {"a", "\nb\r\nc"}},
    {"a\r\nb\r\n", 0xa, {"a\r\n", "b\r\n"}},
    {"a\r\nb\r\n", 0x2c, {"a\r\nb\r\n"}},
    {"a\r\nb\r\n", 0x61, {"a", "\r\nb\r\n"}},
    {"日本語\n", 0xa, {"日本語\n"}},
    {"日本語\n", 0x2c, {"日本語\n"}},
    {"日本語\n", 0x61, {"日本語\n"}},
    {"a,b,,c", 0xa, {"a,b,,c"}},
    {"a,b,,c", 0x2c, {"a,", "b,", ",", "c"}},
    {"a,b,,c", 0x61, {"a", ",b,,c"}},
    {",a,", 0xa, {",a,"}},
    {",a,", 0x2c, {",", "a,"}},
    {",a,", 0x61, {",a", ","}},
    {",", 0xa, {","}},
    {",", 0x2c, {","}},
    {",", 0x61, {","}},
    {"aXbXc", 0xa, {"aXbXc"}},
    {"aXbXc", 0x2c, {"aXbXc"}},
    {"aXbXc", 0x61, {"a", "XbXc"}},
    {"abc", 0xa, {"abc"}},
    {"abc", 0x2c, {"abc"}},
    {"abc", 0x61, {"a", "bc"}},
    {"aaa", 0xa, {"aaa"}},
    {"aaa", 0x2c, {"aaa"}},
    {"aaa", 0x61, {"a", "a", "a"}},
    {"a,b", 0xa, {"a,b"}},
    {"a,b", 0x2c, {"a,", "b"}},
    {"a,b", 0x61, {"a", ",b"}},
    {" a b ", 0xa, {" a b "}},
    {" a b ", 0x2c, {" a b "}},
    {" a b ", 0x61, {" a", " b "}},
    {"a b", 0xa, {"a b"}},
    {"a b", 0x2c, {"a b"}},
    {"a b", 0x61, {"a", " b"}},
    {"ab", 0xa, {"ab"}},
    {"ab", 0x2c, {"ab"}},
    {"ab", 0x61, {"a", "b"}},
    {" a ", 0xa, {" a "}},
    {" a ", 0x2c, {" a "}},
    {" a ", 0x61, {" a", " "}},
    {" \t\n a \t\n", 0xa, {" \t\n", " a \t\n"}},
    {" \t\n a \t\n", 0x2c, {" \t\n a \t\n"}},
    {" \t\n a \t\n", 0x61, {" \t\n a", " \t\n"}},
    {"日本語 テスト", 0xa, {"日本語 テスト"}},
    {"日本語 テスト", 0x2c, {"日本語 テスト"}},
    {"日本語 テスト", 0x61, {"日本語 テスト"}},
    {"a​b", 0xa, {"a​b"}},
    {"a​b", 0x2c, {"a​b"}},
    {"a​b", 0x61, {"a", "​b"}},
    {"x\ry\nz", 0xa, {"x\ry\n", "z"}},
    {"x\ry\nz", 0x2c, {"x\ry\nz"}},
    {"x\ry\nz", 0x61, {"x\ry\nz"}},
};

struct SplitIfCase {
  std::string s;
  std::vector<std::string> ws, digit, eq_a;
};
inline const SplitIfCase kSplitIf[] = {
    {" a b ", {"", "a", "b", ""}, {" a b "}, {" ", " b "}},
    {"a1b2c", {"a1b2c"}, {"a", "b", "c"}, {"", "1b2c"}},
    {"", {""}, {""}, {""}},
    {"ééx", {"ééx"}, {"ééx"}, {"ééx"}},
    {"a,b", {"a,b"}, {"a,b"}, {"", ",b"}},
    {"aa", {"aa"}, {"aa"}, {"", "", ""}},
    {"x y z", {"x", "y", "z"}, {"x y z"}, {"x y z"}},
};

struct SplitAtCase {
  std::string s;
  size_t mid;
  std::string first, second;
};
inline const SplitAtCase kSplitAt[] = {
    {"abc", 0, "", "abc"},
    {"abc", 3, "abc", ""},
    {"", 0, "", ""},
    {"héllo", 1, "h", "éllo"},
    {"héllo", 3, "hé", "llo"},
    {"日本語", 6, "日本", "語"},
};

struct ReplaceCase {
  std::string s, from, to;
  std::string all;
  std::string n0, n1, n2, n5;
};
inline const ReplaceCase kReplace[] = {
    {"abcabc", "b", "X", "aXcaXc", "abcabc", "aXcabc", "aXcaXc", "aXcaXc"},
    {"abc", "", "-", "-a-b-c-", "abc", "-abc", "-a-bc", "-a-b-c-"},
    {"aaa", "aa", "b", "ba", "aaa", "ba", "ba", "ba"},
    {"", "a", "b", "", "", "", "", ""},
    {"héllo", "é", "e", "hello", "héllo", "hello", "hello", "hello"},
    {"ababab", "ab", "c", "ccc", "ababab", "cabab", "ccab", "ccc"},
    {"abc", "abc", "", "", "abc", "", "", ""},
    {"", "", "-", "-", "", "-", "-", "-"},
    {"日本", "", "|", "|日|本|", "日本", "|日本", "|日|本", "|日|本|"},
};

struct ReplaceCharCase {
  std::string s;
  char32_t from;
  std::string to, want;
};
inline const ReplaceCharCase kReplaceChar[] = {
    {"a-b-c", 0x2d, "+", "a+b+c"},
    {"", 0x61, "b", ""},
    {"aaa", 0x61, "", ""},
    {"1.2.3", 0x2e, ",", "1,2,3"},
};

struct RepeatCase {
  std::string s;
  size_t n;
  std::string want;
};
inline const RepeatCase kRepeat[] = {
    {"ab", 3, "ababab"},
    {"ab", 0, ""},
    {"", 5, ""},
    {"日", 2, "日日"},
    {"x", 1, "x"},
};

struct JoinCase {
  std::vector<std::string> parts;
  std::string sep, want;
};
inline const JoinCase kJoin[] = {
    {{"a", "b", "c"}, ", ", "a, b, c"},
    {{}, ", ", ""},
    {{"x"}, "", "x"},
    {{"a", "b"}, "", "ab"},
    {{"日本", "語"}, "-", "日本-語"},
    {{""}, "-", ""},
};

struct DebugCase {
  std::string s;
  std::string want;
};
inline const DebugCase kDebug[] = {
    {"", "\"\""},
    {"abc", "\"abc\""},
    {"a\"b", "\"a\\\"b\""},
    {"a\\b", "\"a\\\\b\""},
    {"line\n", "\"line\\n\""},
    {"tab\t", "\"tab\\t\""},
    {"ret\r", "\"ret\\r\""},
    {"'quoted'", "\"'quoted'\""},
    {"é", "\"é\""},
    {"日本語", "\"日本語\""},
    {"\033[0m", "\"\\u{1b}[0m\""},
    {"\007", "\"\\u{7}\""},
    {"​", "\"\\u{200b}\""},
    {"😀", "\"😀\""},
    {"́", "\"\\u{301}\""},
    {"­", "\"\\u{ad}\""},
    {"�", "\"�\""},
    {"\177", "\"\\u{7f}\""},
    {" ", "\"\\u{a0}\""},
    {" ", "\"\\u{2028}\""},
    {"﻿", "\"\\u{feff}\""},
    {"", "\"\\u{e000}\""},
    {"􏿿", "\"\\u{10ffff}\""},
    {"\\n", "\"\\\\n\""},
    {"　", "\"\\u{3000}\""},
    {"áb", "\"a\\u{301}b\""},
    {"́a", "\"\\u{301}a\""},
    {"Σ", "\"Σ\""},
    {"🠀", "\"🠀\""},
    {"𯿿", "\"\\u{2ffff}\""},
    {std::string("\000x", 2), "\"\\0x\""},
    {std::string("a\000b", 3), "\"a\\0b\""},
    {std::string("\000", 1), "\"\\0\""},
};

struct DebugCharCase {
  char32_t c;
  std::string want;
};
inline const DebugCharCase kDebugChar[] = {
    {0x27, "'\\''"},
    {0x22, "'\"'"},
    {0xa, "'\\n'"},
    {0x9, "'\\t'"},
    {0xd, "'\\r'"},
    {0x0, "'\\0'"},
    {0x5c, "'\\\\'"},
    {0x1b, "'\\u{1b}'"},
    {0xe9, "'é'"},
    {0x301, "'\\u{301}'"},
    {0x1f600, "'😀'"},
    {0x7f, "'\\u{7f}'"},
    {0xad, "'\\u{ad}'"},
    {0x61, "'a'"},
    {0x20, "' '"},
    {0x200b, "'\\u{200b}'"},
    {0xfffd, "'�'"},
    {0x7, "'\\u{7}'"},
    {0x65e5, "'日'"},
    {0xe000, "'\\u{e000}'"},
    {0x10ffff, "'\\u{10ffff}'"},
};

struct ParseIntCase {
  std::string s;
  std::optional<int32_t> i32;
  std::optional<uint32_t> u32;
  std::optional<uint8_t> u8;
  std::optional<uint64_t> u64;
  std::optional<int64_t> i64;
};
inline const ParseIntCase kParseInt[] = {
    {"5", std::optional<int32_t>(5), std::optional<uint32_t>(5), std::optional<uint8_t>(5), std::optional<uint64_t>(5u), std::optional<int64_t>(5ll)},
    {"+5", std::optional<int32_t>(5), std::optional<uint32_t>(5), std::optional<uint8_t>(5), std::optional<uint64_t>(5u), std::optional<int64_t>(5ll)},
    {"-5", std::optional<int32_t>(-5), std::nullopt, std::nullopt, std::nullopt, std::optional<int64_t>(-5ll)},
    {" 5", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"5 ", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"+", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"-", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"007", std::optional<int32_t>(7), std::optional<uint32_t>(7), std::optional<uint8_t>(7), std::optional<uint64_t>(7u), std::optional<int64_t>(7ll)},
    {"1_0", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"2147483647", std::optional<int32_t>(2147483647), std::optional<uint32_t>(2147483647), std::nullopt, std::optional<uint64_t>(2147483647u), std::optional<int64_t>(2147483647ll)},
    {"2147483648", std::nullopt, std::optional<uint32_t>(2147483648), std::nullopt, std::optional<uint64_t>(2147483648u), std::optional<int64_t>(2147483648ll)},
    {"-2147483648", std::optional<int32_t>(-2147483648), std::nullopt, std::nullopt, std::nullopt, std::optional<int64_t>(-2147483648ll)},
    {"-2147483649", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::optional<int64_t>(-2147483649ll)},
    {"0", std::optional<int32_t>(0), std::optional<uint32_t>(0), std::optional<uint8_t>(0), std::optional<uint64_t>(0u), std::optional<int64_t>(0ll)},
    {"-0", std::optional<int32_t>(0), std::nullopt, std::nullopt, std::nullopt, std::optional<int64_t>(0ll)},
    {"1e5", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"0x10", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"٣", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"255", std::optional<int32_t>(255), std::optional<uint32_t>(255), std::optional<uint8_t>(255), std::optional<uint64_t>(255u), std::optional<int64_t>(255ll)},
    {"256", std::optional<int32_t>(256), std::optional<uint32_t>(256), std::nullopt, std::optional<uint64_t>(256u), std::optional<int64_t>(256ll)},
    {"-1", std::optional<int32_t>(-1), std::nullopt, std::nullopt, std::nullopt, std::optional<int64_t>(-1ll)},
    {"18446744073709551615", std::nullopt, std::nullopt, std::nullopt, std::optional<uint64_t>(UINT64_C(18446744073709551615)), std::nullopt},
    {"18446744073709551616", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"9223372036854775807", std::nullopt, std::nullopt, std::nullopt, std::optional<uint64_t>(9223372036854775807u), std::optional<int64_t>(9223372036854775807ll)},
    {"9223372036854775808", std::nullopt, std::nullopt, std::nullopt, std::optional<uint64_t>(UINT64_C(9223372036854775808)), std::nullopt},
    {"-9223372036854775808", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::optional<int64_t>(INT64_MIN)},
    {"-9223372036854775809", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"++5", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
    {"5.0", std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
};

struct ParseFloatCase {
  std::string s;
  std::optional<uint64_t> f64_bits;
  std::optional<uint32_t> f32_bits;
};
inline const ParseFloatCase kParseFloat[] = {
    {"1e5", std::optional<uint64_t>(4681608360884174848ull), std::optional<uint32_t>(1203982336u)},
    {"1E5", std::optional<uint64_t>(4681608360884174848ull), std::optional<uint32_t>(1203982336u)},
    {".5", std::optional<uint64_t>(4602678819172646912ull), std::optional<uint32_t>(1056964608u)},
    {"5.", std::optional<uint64_t>(4617315517961601024ull), std::optional<uint32_t>(1084227584u)},
    {"inf", std::optional<uint64_t>(9218868437227405312ull), std::optional<uint32_t>(2139095040u)},
    {"-inf", std::optional<uint64_t>(18442240474082181120ull), std::optional<uint32_t>(4286578688u)},
    {"infinity", std::optional<uint64_t>(9218868437227405312ull), std::optional<uint32_t>(2139095040u)},
    {"NaN", std::optional<uint64_t>(9221120237041090560ull), std::optional<uint32_t>(2143289344u)},
    {"nan", std::optional<uint64_t>(9221120237041090560ull), std::optional<uint32_t>(2143289344u)},
    {"INF", std::optional<uint64_t>(9218868437227405312ull), std::optional<uint32_t>(2139095040u)},
    {"+1.5", std::optional<uint64_t>(4609434218613702656ull), std::optional<uint32_t>(1069547520u)},
    {"1.5e-3", std::optional<uint64_t>(4564560351926583034ull), std::optional<uint32_t>(985963430u)},
    {"1_0", std::nullopt, std::nullopt},
    {"0x10", std::nullopt, std::nullopt},
    {"", std::nullopt, std::nullopt},
    {"e5", std::nullopt, std::nullopt},
    {".e5", std::nullopt, std::nullopt},
    {"1.e5", std::optional<uint64_t>(4681608360884174848ull), std::optional<uint32_t>(1203982336u)},
    {"+.5", std::optional<uint64_t>(4602678819172646912ull), std::optional<uint32_t>(1056964608u)},
    {"-.", std::nullopt, std::nullopt},
    {".", std::nullopt, std::nullopt},
    {" 5", std::nullopt, std::nullopt},
    {"5 ", std::nullopt, std::nullopt},
    {"1.5", std::optional<uint64_t>(4609434218613702656ull), std::optional<uint32_t>(1069547520u)},
    {"-0.0", std::optional<uint64_t>(9223372036854775808ull), std::optional<uint32_t>(2147483648u)},
    {"1e400", std::optional<uint64_t>(9218868437227405312ull), std::optional<uint32_t>(2139095040u)},
    {"1e-400", std::optional<uint64_t>(0ull), std::optional<uint32_t>(0u)},
    {"5e", std::nullopt, std::nullopt},
    {"5e+", std::nullopt, std::nullopt},
    {"++5", std::nullopt, std::nullopt},
    {"--5", std::nullopt, std::nullopt},
    {"Infinity", std::optional<uint64_t>(9218868437227405312ull), std::optional<uint32_t>(2139095040u)},
    {"-NaN", std::optional<uint64_t>(18444492273895866368ull), std::optional<uint32_t>(4290772992u)},
    {"1.5E+3", std::optional<uint64_t>(4654311885213007872ull), std::optional<uint32_t>(1153138688u)},
    {"-5", std::optional<uint64_t>(13840687554816376832ull), std::optional<uint32_t>(3231711232u)},
    {".5e1", std::optional<uint64_t>(4617315517961601024ull), std::optional<uint32_t>(1084227584u)},
    {"0.1", std::optional<uint64_t>(4591870180066957722ull), std::optional<uint32_t>(1036831949u)},
    {"9007199254740993", std::optional<uint64_t>(4845873199050653696ull), std::optional<uint32_t>(1509949440u)},
    {"2.2250738585072011e-308", std::optional<uint64_t>(4503599627370495ull), std::optional<uint32_t>(0u)},
    {"1.7976931348623157e308", std::optional<uint64_t>(9218868437227405311ull), std::optional<uint32_t>(2139095040u)},
    {"NaN", std::optional<uint64_t>(9221120237041090560ull), std::optional<uint32_t>(2143289344u)},
};

struct ParseBoolCase {
  std::string s;
  std::optional<bool> want;
};
inline const ParseBoolCase kParseBool[] = {
    {"true", std::optional<bool>(true)},
    {"false", std::optional<bool>(false)},
    {"True", std::nullopt},
    {"FALSE", std::nullopt},
    {"1", std::nullopt},
    {"", std::nullopt},
    {" true", std::nullopt},
    {"true ", std::nullopt},
    {"yes", std::nullopt},
};


}  // namespace

// ---- char --------------------------------------------------------------------

TEST(Str, IsWhitespace) {
  // Unicode White_Space, plus Rust's hard-coded U+0009..=U+000D and ' '.
  for (const WsCase& c : kWhitespace) {
    EXPECT_EQ(is_whitespace(c.c), c.ws) << "U+" << std::hex << (unsigned)c.c;
  }
  // The two well-known non-members that catch a C-isspace implementation.
  EXPECT_FALSE(is_whitespace(0x200b));  // zero width space
  EXPECT_FALSE(is_whitespace(0x180e));  // mongolian vowel separator
  EXPECT_FALSE(is_whitespace(0xfeff));  // BOM
  EXPECT_FALSE(is_whitespace(0x1c));    // file separator: not White_Space
}

TEST(Str, CharacterClasses) {
  for (const ClassCase& c : kClasses) {
    SCOPED_TRACE(std::string(c.name) + " (U+" + std::to_string((unsigned)c.c) + ")");
    EXPECT_EQ(is_whitespace(c.c), c.ws);
    EXPECT_EQ(is_alphabetic(c.c), c.alpha);
    EXPECT_EQ(is_numeric(c.c), c.num);
    EXPECT_EQ(is_alphanumeric(c.c), c.alnum);
    EXPECT_EQ(is_uppercase(c.c), c.upper);
    EXPECT_EQ(is_lowercase(c.c), c.lower);
    EXPECT_EQ(is_control(c.c), c.control);
  }
  // is_alphanumeric is exactly alphabetic-or-numeric; is_control is Cc alone.
  for (char32_t c = 0; c < 0x3000; ++c) {
    EXPECT_EQ(is_alphanumeric(c), is_alphabetic(c) || is_numeric(c)) << std::hex << (unsigned)c;
    EXPECT_EQ(is_control(c), c <= 0x1f || (c >= 0x7f && c <= 0x9f)) << std::hex << (unsigned)c;
  }
}

TEST(Str, ToDigit) {
  for (const DigitCase& c : kToDigit) {
    EXPECT_EQ(to_digit(c.c, c.radix), c.want)
        << "to_digit(U+" << std::hex << (unsigned)c.c << ", " << std::dec << c.radix << ")";
  }
  // Rust panics on an out-of-range radix.
  EXPECT_THROW((void)to_digit('5', 0), rtk::Panic);
  EXPECT_THROW((void)to_digit('5', 1), rtk::Panic);
  EXPECT_THROW((void)to_digit('5', 37), rtk::Panic);
  EXPECT_THROW((void)to_digit('5', 100), rtk::Panic);
}

TEST(Str, Utf8Encoding) {
  for (const Utf8Case& c : kUtf8) {
    EXPECT_EQ(len_utf8(c.c), c.len) << std::hex << (unsigned)c.c;
    EXPECT_EQ(from_char(c.c), c.bytes) << std::hex << (unsigned)c.c;
    EXPECT_EQ(char_count(c.bytes), 1u);
  }
}

// ---- decoding ----------------------------------------------------------------

TEST(Str, CharCount) {
  for (const StrU32& c : kCharCount) EXPECT_EQ(char_count(c.s), c.n) << debug(c.s);
}

TEST(Str, Chars) {
  for (const StrVec& c : kChars) EXPECT_EQ(chars(c.s), c.want) << debug(c.s);
}

TEST(Str, CharIndices) {
  for (const StrIndices& c : kCharIndices) EXPECT_EQ(char_indices(c.s), c.want) << debug(c.s);
}

TEST(Str, FirstLastChar) {
  for (const StrOpts& c : kFirstLast) {
    EXPECT_EQ(first_char(c.s), c.first) << debug(c.s);
    EXPECT_EQ(last_char(c.s), c.last) << debug(c.s);
  }
}

TEST(Str, NthChar) {
  for (const StrNth& c : kNth) EXPECT_EQ(nth_char(c.s, c.n), c.want) << debug(c.s) << " n=" << c.n;
}

TEST(Str, TakeAndSkipChars) {
  for (const StrTake& c : kTakeSkip) {
    EXPECT_EQ(take_chars(c.s, c.n), c.take) << debug(c.s) << " take " << c.n;
    EXPECT_EQ(skip_chars(c.s, c.n), c.skip) << debug(c.s) << " skip " << c.n;
    EXPECT_EQ(byte_index_of_char(c.s, c.n), c.byte_index) << debug(c.s) << " index " << c.n;
  }
}

TEST(Str, RevChars) {
  for (const StrStr& c : kRev) EXPECT_EQ(rev_chars(c.s), c.want) << debug(c.s);
}

TEST(Str, CharBoundaries) {
  for (const StrBounds& c : kBoundaries) {
    SCOPED_TRACE(debug(c.s));
    for (size_t i = 0; i <= c.s.size(); ++i) {
      EXPECT_EQ(is_char_boundary(c.s, i), c.boundary[i]) << "is_char_boundary " << i;
    }
    EXPECT_EQ(c.floor.size(), c.s.size() + 1);
    EXPECT_EQ(c.ceil.size(), c.s.size() + 1);
    for (size_t i = 0; i <= c.s.size(); ++i) {
      EXPECT_EQ(floor_char_boundary(c.s, i), c.floor[i]) << "floor " << i;
      EXPECT_EQ(ceil_char_boundary(c.s, i), c.ceil[i]) << "ceil " << i;
    }
  }
}

// ---- slicing -----------------------------------------------------------------

TEST(Str, Slice) {
  for (const SliceCase& c : kSlice) {
    EXPECT_EQ(slice(c.s, c.a, c.b), c.want) << debug(c.s) << " [" << c.a << ".." << c.b << "]";
  }
  // &s[a..] takes everything from a, and &s[..b] everything up to b.
  EXPECT_EQ(slice("héllo", 3), "llo");
  EXPECT_EQ(slice("héllo", 0, 3), "hé");
  EXPECT_EQ(slice("héllo", 6), "");
  // An end of npos means the end of the string.
  EXPECT_EQ(slice("héllo", 0, std::string_view::npos), "héllo");
}

TEST(Str, SlicePanics) {
  for (const SlicePanic& c : kSlicePanics) {
    if (c.panics) {
      EXPECT_THROW((void)slice("héllo", c.a, c.b), rtk::Panic) << c.a << ".." << c.b;
    } else {
      EXPECT_EQ(slice("héllo", c.a, c.b), c.want) << c.a << ".." << c.b;
    }
  }
}

TEST(Str, Get) {
  for (const GetCase& c : kGet) {
    auto got = get(c.s, c.a, c.b);
    if (c.want) {
      ASSERT_TRUE(got.has_value()) << c.a << ".." << c.b;
      EXPECT_EQ(*got, *c.want) << c.a << ".." << c.b;
    } else {
      EXPECT_FALSE(got.has_value()) << c.a << ".." << c.b;
    }
  }
}

// ---- padding -----------------------------------------------------------------

TEST(Str, Pad) {
  for (const PadCase& c : kPad) {
    EXPECT_EQ(pad_left_align(c.s, c.w), c.left) << debug(c.s) << " w=" << c.w;
    EXPECT_EQ(pad_right_align(c.s, c.w), c.right) << debug(c.s) << " w=" << c.w;
    EXPECT_EQ(pad_center(c.s, c.w), c.center) << debug(c.s) << " w=" << c.w;
  }
  for (const PadFillCase& c : kPadFill) {
    EXPECT_EQ(pad_left_align(c.s, c.w, c.fill), c.left) << debug(c.s) << " w=" << c.w;
    EXPECT_EQ(pad_right_align(c.s, c.w, c.fill), c.right) << debug(c.s) << " w=" << c.w;
    EXPECT_EQ(pad_center(c.s, c.w, c.fill), c.center) << debug(c.s) << " w=" << c.w;
  }
}

// ---- UTF-8 -------------------------------------------------------------------

TEST(Str, FromUtf8Lossy) {
  for (const LossyCase& c : kLossy) {
    EXPECT_EQ(is_valid_utf8(c.bytes), c.valid);
    EXPECT_EQ(from_utf8_lossy(c.bytes), c.lossy) << "bytes " << debug(c.bytes);
  }
}

// ---- trimming ----------------------------------------------------------------

TEST(Str, Trim) {
  for (const TrimCase& c : kTrim) {
    EXPECT_EQ(trim(c.s), c.all) << debug(c.s);
    EXPECT_EQ(trim_start(c.s), c.start) << debug(c.s);
    EXPECT_EQ(trim_end(c.s), c.end) << debug(c.s);
  }
}

TEST(Str, TrimMatchesChar) {
  for (const TrimCharCase& c : kTrimChar) {
    EXPECT_EQ(trim_matches(c.s, c.c), c.all) << debug(c.s);
    EXPECT_EQ(trim_start_matches(c.s, c.c), c.start) << debug(c.s);
    EXPECT_EQ(trim_end_matches(c.s, c.c), c.end) << debug(c.s);
  }
}

TEST(Str, TrimMatchesStr) {
  for (const TrimStrCase& c : kTrimStr) {
    EXPECT_EQ(trim_start_matches(c.s, c.pat), c.start) << debug(c.s) << " pat=" << debug(c.pat);
    EXPECT_EQ(trim_end_matches(c.s, c.pat), c.end) << debug(c.s) << " pat=" << debug(c.pat);
  }
}

TEST(Str, TrimAndSplitIf) {
  for (const TrimIfCase& c : kTrimIf) {
    EXPECT_EQ(trim_matches_if(c.s, [](char32_t x) { return is_whitespace(x); }), c.all) << debug(c.s);
    EXPECT_EQ(trim_start_matches_if(c.s, [](char32_t x) { return is_whitespace(x); }), c.start) << debug(c.s);
    EXPECT_EQ(trim_end_matches_if(c.s, [](char32_t x) { return is_whitespace(x); }), c.end) << debug(c.s);
  }
  // Predicates that match nothing leave the string alone.
  EXPECT_EQ(trim_matches_if("abc", [](char32_t x) { return is_ascii_digit(x); }), "abc");
  EXPECT_EQ(trim_start_matches_if("abc", [](char32_t x) { return is_ascii_digit(x); }), "abc");
  EXPECT_EQ(trim_end_matches_if("abc", [](char32_t x) { return is_ascii_digit(x); }), "abc");
  // Trimming never wraps around: "aaa" trimmed of 'a' from both ends is empty.
  EXPECT_EQ(trim_matches("aaa", 'a'), "");
  EXPECT_EQ(trim_matches("ab", 'a'), "b");
}

// ---- case --------------------------------------------------------------------

TEST(Str, CaseConversion) {
  for (const CaseCase& c : kCase) {
    EXPECT_EQ(to_lowercase(c.s), c.lower) << debug(c.s);
    EXPECT_EQ(to_uppercase(c.s), c.upper) << debug(c.s);
    EXPECT_EQ(to_ascii_lowercase(c.s), c.ascii_lower) << debug(c.s);
    EXPECT_EQ(to_ascii_uppercase(c.s), c.ascii_upper) << debug(c.s);
  }
  // The two multi-char mappings the task calls out.
  EXPECT_EQ(to_lowercase("İ"), "i\u{307}");
  EXPECT_EQ(to_uppercase("ß"), "SS");
  // Final sigma: ς only word-finally, with case-ignorables allowed before.
  EXPECT_EQ(to_lowercase("Σ"), "σ");
  EXPECT_EQ(to_lowercase("ΑΣ"), "ας");
  EXPECT_EQ(to_lowercase("ΑΣΒ"), "ασβ");
  EXPECT_EQ(to_lowercase("ΣΑΣ"), "σας");
  EXPECT_EQ(to_lowercase("ΑΣ."), "ας.");
  EXPECT_EQ(to_lowercase("ΑΣ\u{301}"), "ας\u{301}");
  EXPECT_EQ(to_lowercase("\u{301}Σ"), "\u{301}σ");
  // ß does not double in a word unless uppercased, and ẞ lowercases to ß.
  EXPECT_EQ(to_lowercase("ẞ"), "ß");
  EXPECT_EQ(to_uppercase("Straße"), "STRASSE");
  // The Kelvin sign is a lowercase k, and the ligatures expand only on uppercase.
  EXPECT_EQ(to_lowercase("K"), "k");
  EXPECT_EQ(to_uppercase("ﬁ"), "FI");
}

TEST(Str, EqIgnoreAsciiCase) {
  for (const EqCase& c : kEqIgnore) {
    EXPECT_EQ(eq_ignore_ascii_case(c.a, c.b), c.want) << debug(c.a) << " vs " << debug(c.b);
  }
  // Only ASCII letters fold; non-ASCII bytes must match exactly.
  EXPECT_FALSE(eq_ignore_ascii_case("É", "é"));
}

// ---- searching ---------------------------------------------------------------

TEST(Str, Search) {
  for (const SearchCase& c : kSearch) {
    SCOPED_TRACE(debug(c.s) + " / " + debug(c.pat));
    EXPECT_EQ(find(c.s, c.pat), c.find);
    EXPECT_EQ(rfind(c.s, c.pat), c.rfind);
    EXPECT_EQ(contains(c.s, c.pat), c.contains);
    EXPECT_EQ(strip_prefix(c.s, c.pat).has_value(), c.prefix.has_value());
    if (c.prefix) ASSERT_TRUE(strip_prefix(c.s, c.pat)) << "prefix";
    if (c.prefix) EXPECT_EQ(*strip_prefix(c.s, c.pat), *c.prefix);
    if (c.suffix) ASSERT_TRUE(strip_suffix(c.s, c.pat)) << "suffix";
    if (c.suffix) EXPECT_EQ(*strip_suffix(c.s, c.pat), *c.suffix);
    EXPECT_FALSE(strip_suffix(c.s, c.pat).has_value() && !c.suffix);
    EXPECT_EQ(matches_count(c.s, c.pat), c.count);
    EXPECT_EQ(match_indices(c.s, c.pat), c.indices);
    ASSERT_EQ(split_once(c.s, c.pat).has_value(), c.once.has_value());
    if (c.once) {
      EXPECT_EQ(split_once(c.s, c.pat)->first, c.once->first);
      EXPECT_EQ(split_once(c.s, c.pat)->second, c.once->second);
    }
    ASSERT_EQ(rsplit_once(c.s, c.pat).has_value(), c.ronce.has_value());
    if (c.ronce) {
      EXPECT_EQ(rsplit_once(c.s, c.pat)->first, c.ronce->first);
      EXPECT_EQ(rsplit_once(c.s, c.pat)->second, c.ronce->second);
    }
    std::vector<sv> got = split(c.s, c.pat);
    EXPECT_EQ(got, std::vector<sv>(c.split.begin(), c.split.end()));
  }
}

TEST(Str, SearchChar) {
  for (const SearchCharCase& c : kSearchChar) {
    SCOPED_TRACE(debug(c.s) + " / U+" + std::to_string((unsigned)c.c));
    EXPECT_EQ(find(c.s, c.c), c.find);
    EXPECT_EQ(rfind(c.s, c.c), c.rfind);
    EXPECT_EQ(contains(c.s, c.c), c.contains);
    EXPECT_EQ(starts_with(c.s, c.c), c.starts);
    EXPECT_EQ(ends_with(c.s, c.c), c.ends);
    ASSERT_EQ(strip_prefix(c.s, c.c).has_value(), c.prefix.has_value());
    if (c.prefix) EXPECT_EQ(*strip_prefix(c.s, c.c), *c.prefix);
    ASSERT_EQ(strip_suffix(c.s, c.c).has_value(), c.suffix.has_value());
    if (c.suffix) EXPECT_EQ(*strip_suffix(c.s, c.c), *c.suffix);
    ASSERT_EQ(split_once(c.s, c.c).has_value(), c.once.has_value());
    if (c.once) EXPECT_EQ(split_once(c.s, c.c)->second, c.once->second);
    ASSERT_EQ(rsplit_once(c.s, c.c).has_value(), c.ronce.has_value());
    if (c.ronce) EXPECT_EQ(rsplit_once(c.s, c.c)->second, c.ronce->second);
    std::vector<sv> got = split(c.s, c.c);
    EXPECT_EQ(got, std::vector<sv>(c.split.begin(), c.split.end()));
  }
}

TEST(Str, FindIf) {
  for (const FindIfCase& c : kFindIf) {
    SCOPED_TRACE(debug(c.s));
    EXPECT_EQ(find_if(c.s, [](char32_t x) { return is_ascii_digit(x); }), c.digit_first);
    EXPECT_EQ(rfind_if(c.s, [](char32_t x) { return is_ascii_digit(x); }), c.digit_last);
    EXPECT_EQ(contains_if(c.s, [](char32_t x) { return is_ascii_digit(x); }), c.digit_any);
    EXPECT_EQ(find_if(c.s, [](char32_t x) { return x == 'b'; }), c.b_first);
    EXPECT_EQ(rfind_if(c.s, [](char32_t x) { return x == 'b'; }), c.b_last);
    EXPECT_EQ(contains_if(c.s, [](char32_t x) { return x == 'b'; }), c.b_any);
    EXPECT_EQ(find_if(c.s, [](char32_t x) { return is_uppercase(x); }), c.upper_first);
    EXPECT_EQ(rfind_if(c.s, [](char32_t x) { return is_uppercase(x); }), c.upper_last);
    EXPECT_EQ(contains_if(c.s, [](char32_t x) { return is_uppercase(x); }), c.upper_any);
  }
  // A match at byte 1 of a multi-byte string reports the byte offset, not the
  // char index.
  EXPECT_EQ(find_if("héllo", [](char32_t x) { return x == 'l'; }), size_t{3});
  EXPECT_EQ(rfind_if("héllo", [](char32_t x) { return x == 'l'; }), size_t{4});
}

// ---- splitting ---------------------------------------------------------------

TEST(Str, Lines) {
  for (const StrVecStr& c : kLines) {
    std::vector<sv> got = lines(c.s);
    EXPECT_EQ(got, std::vector<sv>(c.want.begin(), c.want.end())) << debug(c.s);
  }
  // The documented edges, spelled out.
  EXPECT_EQ(lines(""), std::vector<sv>{});
  EXPECT_EQ(lines("a"), std::vector<sv>{"a"});
  EXPECT_EQ(lines("a\n"), std::vector<sv>{"a"});
  EXPECT_EQ(lines("\n"), std::vector<sv>{""});
  EXPECT_EQ(lines("\n\n"), (std::vector<sv>{"", ""}));
  EXPECT_EQ(lines("a\r\nb"), (std::vector<sv>{"a", "b"}));
  // Only one trailing \r is removed, and only after a \n.
  EXPECT_EQ(lines("a\r\r\n"), std::vector<sv>{"a\r"});
  EXPECT_EQ(lines("a\r"), std::vector<sv>{"a\r"});
}

TEST(Str, Split) {
  for (const SplitCase& c : kSplit) {
    SCOPED_TRACE(debug(c.s) + " / " + debug(c.pat));
    std::vector<sv> f = split(c.s, c.pat);
    EXPECT_EQ(f, std::vector<sv>(c.split.begin(), c.split.end()));
    std::vector<sv> r = rsplit(c.s, c.pat);
    EXPECT_EQ(r, std::vector<sv>(c.rsplit.begin(), c.rsplit.end()));
    std::vector<sv> t = split_terminator(c.s, c.pat);
    EXPECT_EQ(t, std::vector<sv>(c.terminator.begin(), c.terminator.end()));
  }
  // The empty pattern splits between chars, with an empty piece at both ends.
  EXPECT_EQ(split("abc", ""), (std::vector<sv>{"", "a", "b", "c", ""}));
  EXPECT_EQ(split("", ""), (std::vector<sv>{"", ""}));
  EXPECT_EQ(rsplit("abc", ""), (std::vector<sv>{"", "c", "b", "a", ""}));
  // Consecutive separators produce empty pieces.
  EXPECT_EQ(split("a,,b", ","), (std::vector<sv>{"a", "", "b"}));
  EXPECT_EQ(split(",a,", ","), (std::vector<sv>{"", "a", ""}));
  // split_terminator drops a trailing empty piece but keeps interior ones.
  EXPECT_EQ(split_terminator("a,", ","), std::vector<sv>{"a"});
  EXPECT_EQ(split_terminator(",", ","), std::vector<sv>{""});
  EXPECT_EQ(split_terminator("a,,b,", ","), (std::vector<sv>{"a", "", "b"}));
}

TEST(Str, SplitN) {
  for (const SplitNCase& c : kSplitN) {
    SCOPED_TRACE(debug(c.s) + " / " + debug(c.pat) + " n=" + std::to_string(c.n));
    std::vector<sv> f = splitn(c.s, c.n, c.pat);
    EXPECT_EQ(f, std::vector<sv>(c.splitn.begin(), c.splitn.end()));
    std::vector<sv> r = rsplitn(c.s, c.n, c.pat);
    EXPECT_EQ(r, std::vector<sv>(c.rsplitn.begin(), c.rsplitn.end()));
  }
  EXPECT_TRUE(splitn("abc", 0, ",").empty());
  EXPECT_EQ(splitn("a,b,c", 2, ","), (std::vector<sv>{"a", "b,c"}));
  EXPECT_EQ(rsplitn("a,b,c", 2, ","), (std::vector<sv>{"c", "a,b"}));
}

TEST(Str, SplitWhitespace) {
  for (const WsSplitCase& c : kWhitespaceSplit) {
    SCOPED_TRACE(debug(c.s));
    std::vector<sv> ws = split_whitespace(c.s);
    EXPECT_EQ(ws, std::vector<sv>(c.ws.begin(), c.ws.end()));
    std::vector<sv> ascii = split_ascii_whitespace(c.s);
    EXPECT_EQ(ascii, std::vector<sv>(c.ascii.begin(), c.ascii.end()));
  }
  // Unicode whitespace splits the first and not the second.
  EXPECT_EQ(split_whitespace("a\u{a0}b"), (std::vector<sv>{"a", "b"}));
  EXPECT_EQ(split_ascii_whitespace("a\u{a0}b"), (std::vector<sv>{"a\u{a0}b"}));
  // U+200B is not whitespace.
  EXPECT_EQ(split_whitespace("a\u{200b}b"), (std::vector<sv>{"a\u{200b}b"}));
}

TEST(Str, SplitInclusive) {
  for (const SplitInclCase& c : kSplitInclusive) {
    SCOPED_TRACE(debug(c.s) + " / U+" + std::to_string((unsigned)c.c));
    std::vector<sv> got = split_inclusive(c.s, c.c);
    EXPECT_EQ(got, std::vector<sv>(c.want.begin(), c.want.end()));
  }
  EXPECT_EQ(split_inclusive("a\nb\n", '\n'), (std::vector<sv>{"a\n", "b\n"}));
  EXPECT_EQ(split_inclusive("a\nb", '\n'), (std::vector<sv>{"a\n", "b"}));
  EXPECT_EQ(split_inclusive("", '\n'), std::vector<sv>{});
}

TEST(Str, SplitIf) {
  for (const SplitIfCase& c : kSplitIf) {
    SCOPED_TRACE(debug(c.s));
    std::vector<sv> ws = split_if(c.s, [](char32_t x) { return is_whitespace(x); });
    EXPECT_EQ(ws, std::vector<sv>(c.ws.begin(), c.ws.end()));
    std::vector<sv> d = split_if(c.s, [](char32_t x) { return is_ascii_digit(x); });
    EXPECT_EQ(d, std::vector<sv>(c.digit.begin(), c.digit.end()));
    std::vector<sv> a = split_if(c.s, [](char32_t x) { return x == 'a'; });
    EXPECT_EQ(a, std::vector<sv>(c.eq_a.begin(), c.eq_a.end()));
  }
  EXPECT_EQ(split_if("", [](char32_t) { return true; }), std::vector<sv>{""});
}

TEST(Str, SplitAt) {
  for (const SplitAtCase& c : kSplitAt) {
    auto [a, b] = split_at(c.s, c.mid);
    EXPECT_EQ(a, c.first) << debug(c.s) << " mid=" << c.mid;
    EXPECT_EQ(b, c.second) << debug(c.s) << " mid=" << c.mid;
  }
}

// ---- building ----------------------------------------------------------------

TEST(Str, Replace) {
  for (const ReplaceCase& c : kReplace) {
    SCOPED_TRACE(debug(c.s) + " " + debug(c.from) + " -> " + debug(c.to));
    EXPECT_EQ(replace(c.s, c.from, c.to), c.all);
    EXPECT_EQ(replacen(c.s, c.from, c.to, 0), c.n0);
    EXPECT_EQ(replacen(c.s, c.from, c.to, 1), c.n1);
    EXPECT_EQ(replacen(c.s, c.from, c.to, 2), c.n2);
    EXPECT_EQ(replacen(c.s, c.from, c.to, 5), c.n5);
  }
  // An empty pattern matches at every boundary, including both ends.
  EXPECT_EQ(replace("abc", "", "-"), "-a-b-c-");
  EXPECT_EQ(replacen("abc", "", "-", 2), "-a-bc");
}

TEST(Str, ReplaceChar) {
  for (const ReplaceCharCase& c : kReplaceChar) {
    EXPECT_EQ(replace(c.s, c.from, c.to), c.want) << debug(c.s);
  }
}

TEST(Str, Repeat) {
  for (const RepeatCase& c : kRepeat) {
    EXPECT_EQ(repeat(c.s, c.n), c.want) << debug(c.s) << " n=" << c.n;
  }
}

TEST(Str, Join) {
  for (const JoinCase& c : kJoin) {
    EXPECT_EQ(join(c.parts, c.sep), c.want);
  }
}

// ---- Debug -------------------------------------------------------------------

TEST(Str, Debug) {
  for (const DebugCase& c : kDebug) {
    EXPECT_EQ(debug(c.s), c.want) << "input " << debug(c.s);
  }
  // Spelled out: quotes, and ' is not escaped inside a str.
  EXPECT_EQ(debug(""), "\"\"");
  EXPECT_EQ(debug("abc"), "\"abc\"");
  EXPECT_EQ(debug("a\"b"), "\"a\\\"b\"");
  EXPECT_EQ(debug("a\\b"), "\"a\\\\b\"");
  EXPECT_EQ(debug("\n\r\t"), "\"\\n\\r\\t\"");
  EXPECT_EQ(debug(std::string("a\0b", 3)), "\"a\\0b\"");
  EXPECT_EQ(debug("'quoted'"), "\"'quoted'\"");
  EXPECT_EQ(debug("\x1b"), "\"\\u{1b}\"");
  EXPECT_EQ(debug("\x7"), "\"\\u{7}\"");
  EXPECT_EQ(debug("é"), "\"é\"");
}

TEST(Str, DebugChar) {
  for (const DebugCharCase& c : kDebugChar) {
    EXPECT_EQ(debug_char(c.c), c.want) << "U+" << std::hex << (unsigned)c.c;
  }
  // Here ' is escaped and " is not.
  EXPECT_EQ(debug_char('\''), "'\\''");
  EXPECT_EQ(debug_char('"'), "'\"'");
  EXPECT_EQ(debug_char('\0'), "'\\0'");
  EXPECT_EQ(debug_char('\x1b'), "'\\u{1b}'");
}

// ---- parsing -----------------------------------------------------------------

TEST(Str, ParseInt) {
  for (const ParseIntCase& c : kParseInt) {
    SCOPED_TRACE(debug(c.s));
    EXPECT_EQ(parse<int32_t>(c.s), c.i32);
    EXPECT_EQ(parse<uint32_t>(c.s), c.u32);
    EXPECT_EQ(parse<uint8_t>(c.s), c.u8);
    EXPECT_EQ(parse<uint64_t>(c.s), c.u64);
    EXPECT_EQ(parse<int64_t>(c.s), c.i64);
  }
  // The rules the task names.
  EXPECT_EQ(parse<int32_t>("+5"), 5);
  EXPECT_FALSE(parse<int32_t>(" 5").has_value());
  EXPECT_FALSE(parse<int32_t>("5 ").has_value());
  EXPECT_FALSE(parse<int32_t>("2147483648").has_value());
  EXPECT_EQ(parse<int32_t>("-2147483648"), std::numeric_limits<int32_t>::min());
  EXPECT_FALSE(parse<uint32_t>("-1").has_value());
  EXPECT_EQ(parse<int32_t>("-0"), 0);
}

TEST(Str, ParseFloat) {
  for (const ParseFloatCase& c : kParseFloat) {
    SCOPED_TRACE(debug(c.s));
    auto d = parse<double>(c.s);
    if (c.f64_bits) {
      ASSERT_TRUE(d.has_value()) << "expected a value";
      uint64_t bits;
      std::memcpy(&bits, &*d, sizeof bits);
      EXPECT_EQ(bits, *c.f64_bits);
    } else {
      EXPECT_FALSE(d.has_value());
    }
    auto f = parse<float>(c.s);
    if (c.f32_bits) {
      ASSERT_TRUE(f.has_value()) << "expected a value";
      uint32_t bits;
      std::memcpy(&bits, &*f, sizeof bits);
      EXPECT_EQ(bits, *c.f32_bits);
    } else {
      EXPECT_FALSE(f.has_value());
    }
  }
  // The forms the task names, plus case-insensitivity.
  EXPECT_TRUE(parse<double>("1e5").has_value());
  EXPECT_TRUE(parse<double>(".5").has_value());
  EXPECT_TRUE(parse<double>("5.").has_value());
  EXPECT_TRUE(std::isinf(*parse<double>("inf")));
  EXPECT_LT(*parse<double>("-inf"), 0);
  EXPECT_TRUE(std::isnan(*parse<double>("NaN")));
  EXPECT_TRUE(std::isinf(*parse<double>("infinity")));
  EXPECT_TRUE(std::isinf(*parse<double>("INFINITY")));
  EXPECT_FALSE(parse<double>(" 5").has_value());
}

TEST(Str, ParseBool) {
  for (const ParseBoolCase& c : kParseBool) EXPECT_EQ(parse<bool>(c.s), c.want) << debug(c.s);
  EXPECT_EQ(parse<bool>("true"), true);
  EXPECT_EQ(parse<bool>("false"), false);
  EXPECT_FALSE(parse<bool>("True").has_value());
}

// ---- building blocks the API promises ---------------------------------------

TEST(Str, StartsEndsWith) {
  EXPECT_TRUE(starts_with("abc", "a"));
  EXPECT_TRUE(starts_with("abc", ""));
  EXPECT_FALSE(starts_with("abc", "abcd"));
  EXPECT_TRUE(ends_with("abc", "bc"));
  EXPECT_TRUE(ends_with("abc", ""));
  EXPECT_FALSE(ends_with("abc", "abcd"));
  EXPECT_FALSE(starts_with("", "a"));
  EXPECT_TRUE(starts_with("日本", "日"));
  EXPECT_TRUE(ends_with("日本", "本"));
  EXPECT_TRUE(starts_with("日本", char32_t{0x65e5}));
  EXPECT_TRUE(ends_with("日本", char32_t{0x672c}));
  EXPECT_FALSE(starts_with("", char32_t{'a'}));
}

TEST(Str, StripSuffixPrefix) {
  EXPECT_EQ(strip_prefix("abc", "ab"), "c");
  EXPECT_EQ(strip_suffix("abc", "bc"), "a");
  EXPECT_FALSE(strip_prefix("abc", "b").has_value());
  EXPECT_FALSE(strip_suffix("abc", "b").has_value());
  EXPECT_EQ(strip_prefix("abc", ""), "abc");
  EXPECT_EQ(strip_suffix("abc", ""), "abc");
  // A strip of an empty pattern succeeds without consuming, unlike the trimming
  // functions, which have to guard against looping.
  EXPECT_EQ(*strip_prefix("abc", ""), "abc");
}

TEST(Str, MatchesCount) {
  EXPECT_EQ(matches_count("", ""), 1u);
  EXPECT_EQ(matches_count("abc", ""), 4u);
  EXPECT_EQ(matches_count("abcabc", "bc"), 2u);
  EXPECT_EQ(matches_count("aaa", "aa"), 1u);  // non-overlapping
  EXPECT_EQ(matches_count("abc", "zz"), 0u);
}

TEST(Str, JoinPartsFromViews) {
  std::vector<std::string_view> parts{"a", "b"};
  EXPECT_EQ(join(parts, "-"), "a-b");
  std::vector<std::string_view> none;
  EXPECT_EQ(join(none, "-"), "");
}

// ---- Display of f64 ----------------------------------------------------------

namespace {

struct F64Case {
  double x;
  std::string want;
};

inline const F64Case kF64Display[] = {
    {0.0, "0"},
    {-0.0, "-0"},
    {1.0, "1"},
    {-1.0, "-1"},
    {0.5, "0.5"},
    {1.5, "1.5"},
    {100.0, "100"},
    {1e21, "1000000000000000000000"},
    {1e20, "100000000000000000000"},
    {1e22, "10000000000000000000000"},
    {1e-7, "0.0000001"},
    {1e-6, "0.000001"},
    {1e-5, "0.00001"},
    {123456789012345678901.0, "123456789012345680000"},
    {std::numeric_limits<double>::max(), "179769313486231570000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"},
    {5e-324, "0.000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000005"},
    {1e308, "100000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"},
    {2.5, "2.5"},
    {0.1, "0.1"},
    {1.0 / 3.0, "0.3333333333333333"},
    {1234.5678, "1234.5678"},
    {-1234.5678, "-1234.5678"},
    {1e15, "1000000000000000"},
    {1e16, "10000000000000000"},
    {1e17, "100000000000000000"},
    {0.000123, "0.000123"},
    {1e100, "10000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"},
    {3e-50, "0.00000000000000000000000000000000000000000000000003"},
    {9007199254740993.0, "9007199254740992"},
    {std::numeric_limits<double>::infinity(), "inf"},
    {-std::numeric_limits<double>::infinity(), "-inf"},
    {std::numeric_limits<double>::quiet_NaN(), "NaN"},
    {-std::numeric_limits<double>::quiet_NaN(), "NaN"},
    {1000000.0, "1000000"},
    {1234567890.0, "1234567890"},
    {1.2345678901234567e-10, "0.00000000012345678901234568"},
    {0.30000000000000004, "0.30000000000000004"},
    {2.220446049250313e-16, "0.0000000000000002220446049250313"},
    {1e-320, "0.00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001"},
    {123.456, "123.456"},
    {-0.5, "-0.5"},
    {1.1, "1.1"},
    {2.675, "2.675"},
};

}  // namespace

TEST(Str, DisplayF64) {
  for (const F64Case& c : kF64Display) EXPECT_EQ(display_f64(c.x), c.want);
  // The cases the task names, spelled out.
  EXPECT_EQ(display_f64(1e21), "1000000000000000000000");
  EXPECT_EQ(display_f64(1e-7), "0.0000001");
  EXPECT_EQ(display_f64(1.0), "1");
  EXPECT_EQ(display_f64(-0.0), "-0");
  EXPECT_EQ(display_f64(std::numeric_limits<double>::quiet_NaN()), "NaN");
  EXPECT_EQ(display_f64(std::numeric_limits<double>::infinity()), "inf");
  EXPECT_EQ(display_f64(-std::numeric_limits<double>::infinity()), "-inf");
}
