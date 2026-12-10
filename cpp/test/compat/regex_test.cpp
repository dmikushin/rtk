// rtk::Regex against the values the `regex` crate (1.13, the version in
// Cargo.lock) produces for the same patterns and haystacks. Every expected
// value below was printed by that crate.
#include "compat/regex.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

std::string spans(const std::vector<rtk::Match>& ms) {
  std::string out;
  for (const auto& m : ms) {
    out += "(" + std::to_string(m.start()) + "," + std::to_string(m.end()) + ")";
  }
  return out;
}

std::string strings(const std::vector<std::string_view>& vs) {
  std::string out;
  for (size_t i = 0; i < vs.size(); ++i) {
    if (i) out += "|";
    out += std::string(vs[i]);
  }
  return out;
}

std::string groups(const rtk::Captures& c) {
  std::string out = "[";
  for (size_t i = 0; i < c.len(); ++i) {
    auto m = c.get(i);
    if (m) {
      out += std::to_string(m->start()) + "," + std::to_string(m->end()) + ";";
    } else {
      out += "-;";
    }
  }
  out += "]";
  return out;
}

std::string all_groups(const std::vector<rtk::Captures>& cs) {
  std::string out;
  for (const auto& c : cs) out += groups(c);
  return out;
}

std::string hex_of(std::string_view s) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  out.reserve(s.size() * 2);
  for (unsigned char c : s) {
    out += digits[c >> 4];
    out += digits[c & 0xF];
  }
  return out;
}

}  // namespace

// ---- the empty-match iteration rule ----------------------------------------

TEST(Regex, FindIterEmptyMatches) {
  // `a*` on "baaac": the empty match at 0, the run at 1..4, then 4..4 is
  // suppressed because it starts where the last match ended, and 5..5 closes.
  EXPECT_EQ(spans(rtk::Regex("a*").find_iter("baaac")), "(0,0)(1,4)(5,5)");
  EXPECT_EQ(spans(rtk::Regex("a*").find_iter("aaa")), "(0,3)");
  EXPECT_EQ(spans(rtk::Regex("a*").find_iter("")), "(0,0)");
  EXPECT_EQ(spans(rtk::Regex("").find_iter("abc")), "(0,0)(1,1)(2,2)(3,3)");
  EXPECT_EQ(spans(rtk::Regex("x*").find_iter("abc")), "(0,0)(1,1)(2,2)(3,3)");
  // Empty matches step a code point, not a byte.
  EXPECT_EQ(spans(rtk::Regex("").find_iter("éé")), "(0,0)(2,2)(4,4)");
  EXPECT_EQ(spans(rtk::Regex("x?").find_iter("éé")), "(0,0)(2,2)(4,4)");
  // `\b` boundaries.
  EXPECT_EQ(spans(rtk::Regex(R"(\b)").find_iter("wo rd")), "(0,0)(2,2)(3,3)(5,5)");
  EXPECT_EQ(spans(rtk::Regex(R"(\b)").find_iter("")), "");
  // An alternation whose empty branch loses to the longer one, as Rust's
  // leftmost-first matching decides it.
  EXPECT_EQ(spans(rtk::Regex("a|").find_iter("a")), "(0,1)");
  EXPECT_EQ(spans(rtk::Regex("(|a)").find_iter("a")), "(0,0)(1,1)");
}

TEST(Regex, EmptyMatchesInReplaceAndSplit) {
  EXPECT_EQ(rtk::Regex("a*").replace_all("baaac", "-"), "-b-c-");
  EXPECT_EQ(rtk::Regex("a*").replace("baaac", "-"), "-baaac");
  EXPECT_EQ(rtk::Regex("a*").replacen("baaac", 2, "-"), "-b-c");
  EXPECT_EQ(strings(rtk::Regex("a*").split("baaac")), "|b|c|");
  EXPECT_EQ(strings(rtk::Regex("").split("abc")), "|a|b|c|");
  EXPECT_EQ(strings(rtk::Regex(R"(\b)").split("wo rd")), "|wo| |rd|");
  EXPECT_EQ(strings(rtk::Regex("a").split("ba")), "b|");
  EXPECT_EQ(strings(rtk::Regex("a").split("ab")), "|b");
  EXPECT_EQ(strings(rtk::Regex("a*").split("")), "|");
}

// ---- `$` and `^`; multiline; the end of the text ----------------------------

TEST(Regex, DollarAndCircumflex) {
  // Rust's `$` never matches before a final "\n".
  EXPECT_EQ(spans(rtk::Regex("$").find_iter("a\n")), "(2,2)");
  EXPECT_EQ(spans(rtk::Regex("$").find_iter("a")), "(1,1)");
  EXPECT_TRUE(rtk::Regex("^$").find("a\n") == std::nullopt);
  EXPECT_EQ(spans(rtk::Regex("^$").find_iter("")), "(0,0)");
  EXPECT_EQ(spans(rtk::Regex("$").find_iter("")), "(0,0)");
  EXPECT_EQ(spans(rtk::Regex("^").find_iter("")), "(0,0)");
  EXPECT_EQ(spans(rtk::Regex("(?m)$").find_iter("a\n")), "(1,1)(2,2)");
  EXPECT_EQ(spans(rtk::Regex("(?m)$").find_iter("a\nb\n")), "(1,1)(3,3)(4,4)");
  EXPECT_EQ(spans(rtk::Regex("(?m)$").find_iter("\n\n")), "(0,0)(1,1)(2,2)");
  EXPECT_EQ(spans(rtk::Regex("(?m)^").find_iter("a\n")), "(0,0)(2,2)");
  EXPECT_EQ(spans(rtk::Regex("(?m)^").find_iter("\na")), "(0,0)(1,1)");
  EXPECT_EQ(spans(rtk::Regex("(?m)^$").find_iter("\n")), "(0,0)(1,1)");
  EXPECT_EQ(spans(rtk::Regex(R"((?m)$\n)").find_iter("a\n\nb")), "(1,2)(2,3)");
  EXPECT_EQ(spans(rtk::Regex(R"((?m)\r?$)").find_iter("a\r\nb\r\n")), "(1,2)(4,5)(6,6)");
  // `.` excludes "\n" unless (?s); `(?s).` matches it.
  EXPECT_EQ(spans(rtk::Regex(".").find_iter("a\nb")), "(0,1)(2,3)");
  EXPECT_EQ(spans(rtk::Regex("(?s).").find_iter("a\nb")), "(0,1)(1,2)(2,3)");
}

// ---- Unicode classes ---------------------------------------------------------

TEST(Regex, UnicodeClasses) {
  // \d is Unicode decimal digits: ARABIC-INDIC ONE is a match.
  EXPECT_EQ(rtk::Regex(R"(\d)").find("١")->as_str(), "١");
  EXPECT_EQ(rtk::Regex(R"(\d+)").find("abc١٢٣")->start(), 3u);
  // \w covers é, and é is one code point (two bytes) so `\w` spans two bytes.
  EXPECT_EQ(spans(rtk::Regex(R"(\w)").find_iter("aé b")), "(0,1)(1,3)(4,5)");
  // Rust's \w is UTS#18's word set (Alphabetic + M + Nd + Pc + Join_Control),
  // which is not PCRE2's \p{L}\p{N}\p{Mn}\p{Pc}: a combining mark and a Roman
  // numeral are word characters here, a superscript two is not.
  EXPECT_EQ(spans(rtk::Regex(R"(\w)").find_iter("\u0301")), "(0,2)");
  EXPECT_EQ(spans(rtk::Regex(R"(\w)").find_iter("\u2160")), "(0,3)");
  EXPECT_TRUE(rtk::Regex(R"(\w)").find("\u00b2") == std::nullopt);
  EXPECT_EQ(spans(rtk::Regex(R"(\w)").find_iter("\u200c")), "(0,3)");
  // \s is White_Space: U+2028 is a space, U+180E is not.
  EXPECT_TRUE(rtk::Regex(R"(\s)").find("\u2028").has_value());
  EXPECT_TRUE(rtk::Regex(R"(\s)").find("\u0085").has_value());
  EXPECT_TRUE(rtk::Regex(R"(\s)").find("\u00a0").has_value());
  EXPECT_TRUE(rtk::Regex(R"(\s)").find("\u180e") == std::nullopt);
  // (?i) folds KELVIN SIGN to k and LONG S to s.
  EXPECT_TRUE(rtk::Regex("(?i)k").is_match("\u212a"));
  EXPECT_TRUE(rtk::Regex("(?i)s").is_match("ſ"));
  EXPECT_TRUE(rtk::Regex("(?i)é").is_match("É"));
}

// ---- captures ---------------------------------------------------------------

TEST(Regex, Captures) {
  rtk::Regex re(R"((?P<first>a)(b)?)");
  EXPECT_EQ(re.captures_len(), 3u);
  auto caps = re.captures("a");
  ASSERT_TRUE(caps.has_value());
  EXPECT_EQ(caps->len(), 3u);
  EXPECT_EQ(caps->get(0)->as_str(), "a");
  EXPECT_EQ(caps->get(1)->as_str(), "a");
  EXPECT_TRUE(caps->get(2) == std::nullopt);
  EXPECT_TRUE(caps->get(9) == std::nullopt);
  EXPECT_EQ(caps->name("first")->as_str(), "a");
  EXPECT_TRUE(caps->name("nope") == std::nullopt);
  EXPECT_EQ((*caps)["first"], "a");
  EXPECT_EQ(all_groups(re.captures_iter("ab")), "[0,2;0,1;1,2;]");

  EXPECT_THROW((*caps)[2], rtk::Panic);
  EXPECT_THROW((*caps)["nope"], rtk::Panic);
  try {
    (*caps)[2];
  } catch (const rtk::Panic& p) {
    EXPECT_EQ(p.message, "no group at index '2'");
  }
  try {
    (*caps)["nope"];
  } catch (const rtk::Panic& p) {
    EXPECT_EQ(p.message, "no group named 'nope'");
  }
}

// ---- replacement-string expansion -------------------------------------------

TEST(Regex, ReplacementExpansion) {
  // `$1`, `${1}`, named forms, `$$`, and a reference that does not exist.
  EXPECT_EQ(rtk::Regex(R"((\w+))").replace_all("ab cd", "[$1]"), "[ab] [cd]");
  EXPECT_EQ(rtk::Regex(R"((\w+))").replace("ab cd", "[$1]"), "[ab] cd");
  EXPECT_EQ(rtk::Regex(R"((\w+))").replace_all("ab", "[$9]"), "[]");
  EXPECT_EQ(rtk::Regex("(a)|(b)").replace_all("b", "<$1>"), "<>");
  // `$1a` is the group named "1a", not group 1 followed by "a"; `${1}a` is group
  // 1 followed by a literal "a".
  EXPECT_EQ(rtk::Regex("(a)(1a)?").replace_all("a", "<$1a>"), "<>");
  EXPECT_EQ(rtk::Regex("(a)(1a)?").replace_all("a", "<${1}a>"), "<aa>");
  EXPECT_EQ(rtk::Regex("a").replace_all("a", "$$"), "$");
  EXPECT_EQ(rtk::Regex("a").replace_all("a", "$"), "$");
  EXPECT_EQ(rtk::Regex("a").replace_all("a", "$ x"), "$ x");
  EXPECT_EQ(rtk::Regex("(a)").replace_all("a", "${1}x"), "ax");
  EXPECT_EQ(rtk::Regex("(a)").replace_all("a", "${1"), "${1");
  EXPECT_EQ(rtk::Regex("(?P<w>x)").replace_all("x", "<$w>"), "<x>");
  // The longest word run wins: `$w1` is group "w1", not group "w" and a "1".
  EXPECT_EQ(rtk::Regex("(?P<w>x)(?P<w1>y)?").replace_all("xy", "<$w1>"), "<y>");
  EXPECT_EQ(rtk::Regex("abc").replace_all("abc", "<$0>"), "<abc>");
  EXPECT_EQ(rtk::Regex("(abc)").replace_all("abc", "<$00>"), "<abc>");
  // An all-digit reference that overflows usize is a name, and expands to "".
  EXPECT_EQ(rtk::Regex("x").replace_all("x", "<$99999999999999999999>"), "<>");
  EXPECT_EQ(rtk::Regex("(x)").replace_all("x", "<${0}>"), "<x>");
  EXPECT_EQ(rtk::Regex("x").replace_all("x", "a$"), "a$");
  EXPECT_EQ(rtk::Regex("x").replace_all("x", "a${"), "a${");
  // Captures::expand directly (`caps.expand` in Rust).
  auto caps = rtk::Regex("(?P<day>[0-9]{2})-(?P<month>[0-9]{2})").captures("14-03");
  ASSERT_TRUE(caps.has_value());
  EXPECT_EQ(caps->expand("year=$day, month=$month"), "year=14, month=03");
}

// ---- splitn and replacen ----------------------------------------------------

TEST(Regex, SplitN) {
  EXPECT_EQ(strings(rtk::Regex(R"(\W+)").splitn("Hey! How are you?", 3)), "Hey|How|are you?");
  EXPECT_EQ(strings(rtk::Regex("X").splitn("", 3)), "");
  EXPECT_EQ(strings(rtk::Regex("X").splitn("lionXXtigerXleopard", 3)), "lion||tigerXleopard");
  EXPECT_EQ(strings(rtk::Regex("X").splitn("abcXdef", 1)), "abcXdef");
  EXPECT_EQ(strings(rtk::Regex("X").splitn("abcdef", 2)), "abcdef");
  EXPECT_EQ(rtk::Regex("X").splitn("abcXdef", 0).size(), 0u);
}

TEST(Regex, Replacen) {
  EXPECT_EQ(rtk::Regex("a").replacen("aaa", 0, "X"), "XXX");
  EXPECT_EQ(rtk::Regex("a").replacen("aaa", 2, "X"), "XXa");
  EXPECT_EQ(rtk::Regex("a").replacen("aaa", 5, "X"), "XXX");
  EXPECT_EQ(rtk::Regex("a").replacen("aaa", 1, "X"), "Xaa");
}

// ---- find_at ----------------------------------------------------------------

TEST(Regex, FindAt) {
  // The start offset is a search start, not a truncation: look-behind context
  // and `^`'s subject-start meaning both survive.
  auto re = rtk::Regex("^a");
  EXPECT_TRUE(re.find_at("aaa", 1) == std::nullopt);
  EXPECT_TRUE(re.find_at("aaa", 0).has_value());
  auto word = rtk::Regex(R"(\bchew\b)");
  EXPECT_TRUE(word.find_at("eschew", 2) == std::nullopt);
  // `$` still reaches the end of the subject from a later start.
  EXPECT_EQ(rtk::Regex("$").find_at("aa", 1)->start(), 2u);
}

// ---- RegexSet ---------------------------------------------------------------

TEST(Regex, RegexSetMatches) {
  rtk::RegexSet set({R"(^git\s)", R"(^cargo\s)", R"(\d+)", R"(^git\s)"});
  EXPECT_EQ(set.len(), 4u);
  EXPECT_EQ(set.matches("git x"), (std::vector<size_t>{0, 3}));
  EXPECT_EQ(set.matches("cargo 1 2"), (std::vector<size_t>{1, 2}));
  EXPECT_EQ(set.matches("nothing here"), (std::vector<size_t>{}));
  EXPECT_TRUE(set.is_match("git x"));
  EXPECT_FALSE(set.is_match("gitx"));
}

// ---- regex::escape ----------------------------------------------------------

TEST(Regex, Escape) {
  EXPECT_EQ(rtk::regex_escape(R"(a.b*c+d?e(f)g|h[i]j{k}l^m$n#o&p-q~r\s)"),
            R"(a\.b\*c\+d\?e\(f\)g\|h\[i\]j\{k\}l\^m\$n\#o\&p\-q\~r\\s)");
  EXPECT_EQ(rtk::regex_escape("héllo→"), "héllo→");
  EXPECT_EQ(rtk::regex_escape(""), "");
}

// ---- compilation ------------------------------------------------------------

TEST(Regex, Compiles) {
  EXPECT_TRUE(rtk::Regex::new_(R"(\d+\s+\w+)").is_ok());
  EXPECT_TRUE(rtk::Regex::new_("[\\u{2500}-\\u{257F}]+").is_ok());
  EXPECT_TRUE(rtk::Regex::new_("").is_ok());
  EXPECT_EQ(rtk::Regex("(a)(b)(c)").captures_len(), 4u);
  EXPECT_EQ(rtk::Regex("(?:a)(?P<x>b)").captures_len(), 2u);
  // Rust's class set operations are refused rather than read as literals.
  EXPECT_TRUE(rtk::Regex::new_("[a&&b]").is_err());
  EXPECT_TRUE(rtk::Regex::new_("[a--b]").is_err());
  EXPECT_TRUE(rtk::Regex::new_("[a~~b]").is_err());
  EXPECT_TRUE(rtk::Regex::new_(R"((?=x))").is_err());
  // A pattern PCRE2 itself rejects is an error, and the panic carries it.
  EXPECT_TRUE(rtk::Regex::new_("a(").is_err());
  EXPECT_THROW(rtk::Regex("a("), rtk::Panic);
  EXPECT_THROW(rtk::Regex("[a&&b]"), rtk::Panic);
  // as_str() is the pattern as given, not the translation handed to PCRE2.
  EXPECT_EQ(rtk::Regex("[\\u{2500}]+").as_str(), "[\\u{2500}]+");
}

// ---- regex::bytes::Regex -----------------------------------------------------

// bytes mode reads the same pattern syntax as `Regex` — its classes are
// Unicode by default too — and differs only in the haystack: a byte that is
// not valid UTF-8 is simply never matched by a class or by `.`. Values from
// regex::bytes::Regex.
TEST(Regex, BytesMode) {
  auto m = [](const char* pattern, std::string_view hay) {
    auto r = rtk::Regex::new_bytes(pattern);
    EXPECT_TRUE(r.is_ok()) << pattern;
    return r.is_ok() && r.value().is_match(hay);
  };
  EXPECT_TRUE(m(R"(\w+)", "h\303\251llo"));        // \w is Unicode here
  EXPECT_TRUE(m(R"(^\w+$)", "\303\251"));          // é is one \w code point
  EXPECT_TRUE(m(R"(\d{3})", "abc\331\241\331\242\331\243"));
  EXPECT_TRUE(m(R"(\s)", "\302\240x"));
  EXPECT_FALSE(m(R"(\bfoo\b)", "\303\251foo"));
  EXPECT_TRUE(m(R"(\u{2500}+)", "\342\224\200\342\224\200"));
  // A lone 0xff is not text: `.` will not match it, and it is no word character.
  EXPECT_FALSE(m(R"(a.c)", std::string("a\377c")));
  EXPECT_FALSE(m(R"(.)", std::string("\377")));
  EXPECT_TRUE(m(R"(.)", std::string("a\377c")));
  EXPECT_FALSE(m(R"(\w)", std::string("\377")));
  EXPECT_TRUE(m(R"((?i)k)", "\342\204\252"));
  EXPECT_TRUE(m(R"(\p{Greek})", "\316\261"));
  // A bytes pattern compiles where a UTF pattern would need valid input.
  EXPECT_TRUE(rtk::Regex::new_bytes("a.c").is_ok());
}

// ---- generated: every rtk pattern compiles -----------------------------------

// The list below is every regex rtk compiles, taken from src/**/*.rs and
// src/filters/*.toml. The regex crate accepts all of them (verified with the
// crate itself); so must this port.
// Generated from every regex rtk compiles: the literals handed to
// Regex::new / Regex::new_bytes / RegexSet::new, the `pattern` fields of the
// RULES table, the label_scan call() literals, and the TOML filters.
// Each of these compiles in the regex crate too (verified there).
static const char* const kRtkPatterns[] = {
    "^(upload|download|delete|copy|move):",
    "-\\[ RECORD \\d+ \\]-",
    "^[-+]+$",
    "^\\(\\d+ rows?\\)$",
    "^-\\[ RECORD (\\d+) \\]-",
    "(?m)^\\s*(?P<file>[^\\r\\n:(]+)\\((?P<line>\\d+),(?P<column>\\d+)\\):\\s*(?P<kind>error|warning)\\s*(?:(?P<code>[A-Za-z]+\\d+)\\s*:\\s*)?(?P<msg>.*)$",
    "(?mi)^\\s*(?P<count>\\d+)\\s+(?P<kind>warning|error)\\(s\\)",
    "(?i)\\b(?P<count>\\d+)\\s+error\\(s\\)",
    "(?i)\\b(?P<count>\\d+)\\s+warning\\(s\\)",
    "(?mi)^.+\\(\\d+,\\d+\\):\\s*error(?:\\s+[A-Za-z]{2,}\\d{3,})?(?:\\s*:.*)?$",
    "(?mi)^.+\\(\\d+,\\d+\\):\\s*warning(?:\\s+[A-Za-z]{2,}\\d{3,})?(?:\\s*:.*)?$",
    "(?m)^\\s*Time Elapsed\\s+(?P<duration>[^\\r\\n]+)$",
    "(?m)(?:Passed!|Failed!)\\s*-\\s*Failed:\\s*(?P<failed>\\d+),\\s*Passed:\\s*(?P<passed>\\d+),\\s*Skipped:\\s*(?P<skipped>\\d+),\\s*Total:\\s*(?P<total>\\d+),\\s*Duration:\\s*(?P<duration>[^\\r\\n-]+)",
    "(?mi)^\\s*Test summary:\\s*total:\\s*(?P<total>\\d+),\\s*failed:\\s*(?P<failed>\\d+),\\s*(?:succeeded|passed):\\s*(?P<passed>\\d+),\\s*skipped:\\s*(?P<skipped>\\d+),\\s*duration:\\s*(?P<duration>[^\\r\\n]+)$",
    "(?m)^\\s*Test run for\\s+(?P<dll>[^\\r\\n(]*\\.dll)",
    "(?m)^\\s*Failed\\s+(?P<name>[^\\r\\n\\[]+)\\s+\\[[^\\]\\r\\n]+\\]\\s*$",
    "(?m)^\\s*Restored\\s+.+\\.csproj\\s*\\(",
    "(?mi)^\\s*(?:(?P<file>.+?)\\s+:\\s+)?(?P<kind>warning|error)\\s+(?P<code>[A-Za-z]{2,}\\d{3,})\\s*:\\s*(?P<msg>.+)$",
    "(?m)^\\s*([A-Za-z]:)?[^\\r\\n]*\\.csproj(?:\\s|$)",
    "[\\x20-\\x7E]{5,}",
    "^[A-Za-z]{2,}\\d{3,}$",
    "(?i)([A-Za-z]:)?[/\\\\][^\\s]+\\.(cs|vb|fs)",
    "^ .+\\| *(?:\\d+(?: [-+]+)?|Bin\\b.*) *$",
    "^(?:[-+] \\S|-+\\s*$|--[A-Za-z])",
    "(?s)<!--.*?-->",
    "(?m)^\\s*\\[!\\[[^\\]]*\\]\\([^)]*\\)\\]\\([^)]*\\)\\s*$",
    "(?m)^\\s*!\\[[^\\]]*\\]\\([^)]*\\)\\s*$",
    "(?m)^\\s*(?:---+|\\*\\*\\*+|___+)\\s*$",
    "\\n{3,}",
    "/-/merge_requests/(\\d+)",
    "section_(?:start|end):\\d+:[a-z0-9_]+(?:\\x1b\\[0K|\\[0K)*",
    "\\[[\\d;]+[A-Za-z]",
    "\\b[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\\.[A-Za-z]{2,}\\b",
    "(?:Created|Pushed|pushed|Deleted|deleted)\\s+branch\\s+[`\"']?([a-zA-Z0-9/_.\\-+@]+)",
    "(Created|Updated)\\s+pull\\s+request\\s+#(\\d+)\\s+for\\s+([^\\s:]+)(?::\\s*(\\S+))?",
    "^[○●◐λ✓]\\s+([\\w/\\-\\.]+)\\s+(\\d+(?:\\.\\d+)?)\\s*(kB|B)\\s+(\\d+(?:\\.\\d+)?)\\s*(kB|B)",
    "(\\d+(?:\\.\\d+)?)\\s*(s|ms)",
    "^(?:\\d+(?:\\.\\d+)? (?:bytes|[kMGT]?B)|-)$",
    "(\\d+)\\s+(passed|failed|flaky|skipped)",
    "\\((\\d+(?:\\.\\d+)?)(ms|s|m)\\)",
    "[×✗]\\s+.*?›\\s+([^›]+\\.spec\\.[tj]sx?)",
    "^(.+?)\\((\\d+),(\\d+)\\):\\s+(error|warning)\\s+(TS\\d+):\\s+(.+)$",
    "^(.+?):(\\d+):(\\d+)\\s+-\\s+(error|warning)\\s+(TS\\d+):\\s+(.+)$",
    "^(error|warning)\\s+(TS\\d+):\\s+(.+)$",
    "Tests\\s+(?:(\\d+)\\s+failed\\s+\\|\\s+)?(\\d+)\\s+passed",
    "Duration\\s+([\\d.]+)(ms|s)",
    "^> Task :",
    "^\\* Try:|^> Run with --|^> Get more help at",
    "^BUILD (SUCCESSFUL|FAILED)",
    "^\\d+ actionable tasks?",
    "^(Starting a Gradle Daemon|Daemon will be stopped|Reusing configuration cache|Calculating task graph|> Configure project|Deprecated Gradle features|You can use|For more on this|Configuration cache entry)",
    "^\\s*\\d+%|^Downloading|^Configuring|^Resolving|^\\[Incubating\\]|^Wrote HTML report|^class \\S+ could not|^\\[android-",
    "(?i)(^FAILURE:|^\\* What went wrong:|^\\* Where:|> Could not|e: |error:|^Execution failed|Lint found \\d+ error)",
    "^(w: |warning:|Warning:|WARNING:)",
    "gradle\\.com/s/|Publishing build scan",
    "FAILED$| FAILED ",
    " PASSED$| SKIPPED$",
    "\\d+ tests? completed|\\d+ tests? failed|There were failing tests|See the report at",
    "^INSTRUMENTATION_STATUS[_CODE]*:",
    "^INSTRUMENTATION_RESULT:",
    "^INSTRUMENTATION_CODE:",
    "^Starting \\d+ tests? on ",
    "^Installing APK",
    "[^:]+:\\d+:.*[Ee]rror:.*\\[",
    "[^:]+:\\d+:.*[Ww]arning:.*\\[",
    "[^:]+:\\d+:\\d+:.*[Ll]int",
    "[^:]+:\\d+:\\d+:.*error",
    "\\d+ (issues?|errors?|warnings?)",
    "Wrote (HTML|XML|text) report|file://|/build/reports/lint",
    "^\\[INFO\\] Running ",
    "^\\[INFO\\] Running \\S+\\s*$",
    "^\\[(?:INFO|ERROR|WARNING)\\] Tests run: \\d+, Failures: (\\d+), Errors: (\\d+), Skipped: \\d+, Time elapsed: [^ ]+ s(?:\\s+<<<\\s*(?:FAILURE|ERROR)!)?\\s+--?\\s+in (.+)$",
    "^\\[(?:INFO|ERROR)\\] BUILD (?:SUCCESS|FAILURE)$",
    "^\\[INFO\\] Results:\\s*$",
    "^\\[(?:INFO|ERROR)\\] Tests run: \\d+, Failures: \\d+, Errors: \\d+, Skipped: \\d+\\s*$",
    "^\\[INFO\\] --- .* @ .* ---$",
    "^\\[INFO\\] --- (?:maven-)?(surefire|failsafe)(?:-plugin)?:\\S+ \\([^)]*\\) @ .* ---$",
    "^\\[INFO\\] Building .*\\[\\d+/\\d+\\]\\s*$",
    "^\\[INFO\\] -+< .+ >-+$",
    "^\\[INFO\\] Reactor Summary for ",
    "/[^:]+\\.java:\\[\\d+,\\d+\\]",
    "[\\u{2500}-\\u{257F}\\u{2580}-\\u{259F}\\u{25A0}-\\u{25FF}\\u{27A0}-\\u{27BF}]+",
    "\\.{3,}",
    "[ \\t]{2,}",
    "(?:^|\\])(PASS|FAIL|SKIP|BORK|WARN|XLEAK|LEAK|XFAIL)\\s+(.*?)\\s*\\[([^\\[\\]]+\\.phpt)\\]",
    "^\\s*(Tests passed|Tests failed|Tests skipped|Tests warned|Expected fail|Expected leak|Tests leaked|Tests borked)\\s*:\\s*(\\d+)",
    "^\\s*Number of tests\\s*:\\s*(\\d+)",
    "^\\s*Time taken\\s*:\\s*([0-9.]+)",
    "^\\d+\\) \\S",
    "\\x1b\\[[0-9;]*[A-Za-z]",
    "[\\x00-\\x08\\x0B\\x0C\\x0E-\\x1F\\x7F]",
    "^(.+?):(\\d+)(?::\\d+)?: (error|warning|note): (.+?)(?:\\s+\\[(.+)\\])?$",
    "^(?:=+\\s*)?\\d+ [^,\\r\\n=]+?(?:, \\d+ [^,\\r\\n=]+?)* in \\d+(?:\\.\\d+)?(?:s| seconds)(?: \\((?:\\d+ days?, )?\\d+:\\d{2}:\\d{2}\\))?(?:\\s*=+)?$",
    "^\\s*File \".*\", line \\d+.*$",
    "^\\s*[A-Za-z_][A-Za-z0-9_.]*(?:Error|Exception):",
    "^\\s*at .+:\\d+:\\d+.*$",
    "(?i)\\berror\\b",
    "(?i)\\bfailed\\b",
    "(?i)\\bfailure\\b",
    "(?i)\\bexception\\b",
    "(?i)\\bpanic\\b",
    "(?i)\\bwarn(?:ing)?\\b",
    "(?i)\\bassert(?:ion)?\\b",
    "^\\s*FAILED\\b",
    "^\\s*ERROR\\b",
    "^\\s*E\\s+",
    "^\\s*Caused by:",
    "^\\s*note:",
    "^\\s*help:",
    "^\\d+\\)\\s+(Failure|Error):$",
    "(?i)running via spring preloader",
    "(?i)(coverage report|simplecov|coverage/|\\.simplecov|All Files.*Lines)",
    "^DEPRECATION WARNING:",
    "^Finished in \\d",
    "saved screenshot to (.+)",
    "(\\d+) examples?, (\\d+) failures?",
    "Summary \\[\\s*([\\d.]+)s\\]\\s+(\\d+) tests? run:\\s+(\\d+) passed(?:\\s+\\([^)]*\\))?(?:,\\s+(\\d+) failed)?(?:,\\s+(\\d+) exec failed)?(?:,\\s+(\\d+) timed out)?(?:,\\s+(\\d+) skipped)?",
    "Starting \\d+ tests? across (\\d+) binar(?:y|ies)",
    "test result: (\\w+)\\.\\s+(\\d+) passed;\\s+(\\d+) failed;\\s+(\\d+) ignored;\\s+(\\d+) measured;\\s+(\\d+) filtered out(?:;\\s+finished in ([\\d.]+)s)?",
    "Tests: succeeded (\\d+), failed (\\d+), canceled (\\d+), ignored (\\d+), pending (\\d+)",
    "^\\[info\\] (?:Passed|Failed): Total \\d+, Failed (\\d+), Errors (\\d+), Passed (\\d+)",
    "Suites: completed (\\d+), aborted (\\d+)",
    "Run completed in (\\d+) seconds?",
    "\\[info\\] Compiling (\\d+) Scala source",
    "\\[success\\] Total time: (\\d+) s",
    "^\\[error\\]",
    "^\\[info\\] (welcome to sbt|loading |set current project|Updating |Resolved |Fetching |downloading |Done )",
    "^(?P<file>[^:]+):(?P<line>\\d+):(?P<content>.*)$",
    "(?s)^\\s*(?:\\d+/(\\d+)\\s+)?Test\\s+#(\\d+):\\s+(.+?)\\s+\\.{2,}\\s*(?:\\*{3})?\\s*(.+?)\\s+([\\d.]+)\\s+sec\\s*$",
    "^\\s*(?:\\d+/\\d+\\s+)?Test\\s+#\\d+:",
    "[\\d.]+\\s+sec\\s*$",
    "^\\s*Start\\s+(\\d+):\\s*(.*?)\\s*$",
    "^\\s*\\d+%\\s+tests passed,\\s+(\\d+)\\s+tests failed out of\\s+(\\d+)",
    "^\\s*Total Test time \\(real\\)\\s+=\\s+([\\d.]+)\\s+sec",
    "^([a-zA-Z0-9_-]+)\\s*=\\s*(?:\"([^\"]+)\"|.*version\\s*=\\s*\"([^\"]+)\")",
    "^\\[([^\\]]+)\\]",
    "^([a-zA-Z0-9_-]+)([=<>!~]+.*)?$",
    "^\\d{4}[-/]\\d{2}[-/]\\d{2}[T ]\\d{2}:\\d{2}:\\d{2}[.,]?\\d*\\s*",
    "[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}",
    "0x[0-9a-fA-F]+",
    "\\b\\d{4,}\\b",
    "/[\\w./\\-]+",
    "\\s+(Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec)\\s+\\d{1,2}\\s+(?:\\d{4}|\\d{2}:\\d{2})\\s+",
    "^([^\\x00]+)\\x00(\\d+)([:-])(.*)$",
    "(?i)^.*error[\\s:\\[].*$",
    "(?i)^.*\\berr\\b.*$",
    "(?i)^.*warning[\\s:\\[].*$",
    "(?i)^.*\\bwarn\\b.*$",
    "(?i)^.*failed.*$",
    "(?i)^.*failure.*$",
    "(?i)^.*exception.*$",
    "(?i)^.*panic.*$",
    "^error\\[E\\d+\\]:.*$",
    "^\\s*--> .*:\\d+:\\d+$",
    "^Traceback.*$",
    "^\\s*at .*:\\d+:\\d+.*$",
    "^.*\\.go:\\d+:.*$",
    "^TS\\d+ \\[ERROR\\]:",
    "^Ran \\d+ test",
    "^Bailed out after \\d+ failure",
    "^(?:snapshots:\\s|\\d+ snapshots?,)",
    "^File\\s*\\|.*%\\s*Funcs",
    "^(?:\\(fail\\)|✗)\\s.*\\[[\\d.]+(?:µ|m)?s\\]$",
    "^\\S.* => \\S+:\\d+:\\d+$",
    "\\{([A-Za-z_]\\w*)",
    "\\bfn\\s+\\w+",
    "^b?r(#*)\"",
    "\\blet\\s+\\(",
    "\\b[A-Za-z_]\\w*\\b",
    "include_(?:str|bytes)!\\(\\s*\"([^\"]+)\"\\s*\\)",
    "\\b(?:dirs::|home::home_dir|env::home_dir)|\\buse\\s+(?:dirs|home)\\b",
    "(\\buser_env::)?\\bvars?(?:_os)?\\(",
    "\\benv::(?:\\{[^}]*\\bvars?(?:_os)?\\b|vars?(?:_os)?\\s+as\\b|vars?(?:_os)?\\s*[^\\s(\\w])",
    "\\benv::(?:current_dir\\b|\\{[^}]*\\bcurrent_dir\\b)",
    "\\b(?:env_path|user_env::var(?:_os)?)\\(",
    "^[A-Za-z_][A-Za-z0-9_]*\\+?=",
    "^[A-Z_][A-Z0-9_]*=",
    "^(?:(?:-C\\s+\\S+|-c\\s+\\S+|--git-dir(?:=\\S+|\\s+\\S+)|--work-tree(?:=\\S+|\\s+\\S+)|--no-pager|--no-optional-locks|--bare|--literal-pathspecs)\\s+)+",
    "^(?:(?:-r|--recursive|-w|--workspace-root|--filter(?:=\\S+|\\s+\\S+)|-F(?:=\\S+|\\s+\\S+))\\s+)+",
    "^head\\s+-(\\d+)\\s+(\\S+)$",
    "^head\\s+--lines=(\\d+)\\s+(\\S+)$",
    "^head\\s+-n\\s+(\\d+)\\s+(\\S+)$",
    "^head\\s+--lines\\s+(\\d+)\\s+(\\S+)$",
    "^head\\s+(\\S+)$",
    "^tail\\s+-(\\d+)\\s+(\\S+)$",
    "^tail\\s+-n\\s+(\\d+)\\s+(\\S+)$",
    "^tail\\s+--lines=(\\d+)\\s+(\\S+)$",
    "^tail\\s+--lines\\s+(\\d+)\\s+(\\S+)$",
    "(?m)[ \\t\\x0B\\x0C]*\\\\\\r?\\n[ \\t\\x0B\\x0C]*",
    "\\\\\\r?\\n",
    "",
    "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])",
    "^gh\\s+(pr|issue|run|repo|api|release)(?:\\s|$|[;|&()<>])",
    "^glab\\s+(mr|issue|ci|pipeline|api|release)(?:\\s|$|[;|&()<>])",
    "^cargo\\s+(build|test|clippy|check|fmt|install)(?:\\s|$|[;|&()<>])",
    "^pnpm\\s+(exec|i|install|list|ls|outdated|run|run-script)",
    "^npm\\s+(exec|run|run-script|rum|urn|x)(\\s|$)",
    "^npx\\s+",
    "^(cat|head|tail)\\s+",
    "^grep\\s+",
    "^rg\\s+",
    "^ast-grep\\s+",
    "^ls(\\s|$)",
    "^find\\s+",
    "^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?tsc(\\s|$)",
    "^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?(biome|eslint|lint)(\\s|$)",
    "^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?prettier(?:\\s|$|[;|&()<>])",
    "^ng\\s+build(?:\\s|$|[;|&()<>])",
    "^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?next\\s+build(?:\\s|$|[;|&()<>])",
    "^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?jest(\\s+run)?(\\s|$)",
    "^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?vitest(\\s+run)?(\\s|$)",
    "^ctest(?:\\s|$)",
    "^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?playwright(?:\\s|$|[;|&()<>])",
    "^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?prisma(?:\\s|$|[;|&()<>])",
    "^docker\\s+(ps|images|logs|run|exec|build|compose\\s+(ps|logs|build))(?:\\s|$|[;|&()<>])",
    "^kubectl\\s+(get|logs|describe|apply)(?:\\s|$|[;|&()<>])",
    "^oc\\s+(get|logs|describe|apply|status|adm)(?:\\s|$|[;|&()<>])",
    "^tree(\\s|$)",
    "^diff\\s+",
    "^curl\\s+",
    "^wget\\s+",
    "^(python3?\\s+-m\\s+)?mypy(\\s|$)",
    "^ruff\\s+(check|format)(?:\\s|$|[;|&()<>])",
    "^sqlfluff\\s+lint(?:\\s|$|[;|&()<>])",
    "^(python[0-9.]*\\s+-m\\s+)?pytest(\\s|$)",
    "^(pip3?|uv\\s+pip)\\s+(list|outdated|install|show)(?:\\s|$|[;|&()<>])",
    "^uv\\s+run(?:\\s|$)",
    "^go\\s+(test|build|vet)(?:\\s|$|[;|&()<>])",
    "^(?:golangci-lint|golangci)\\s+(run)(?:\\s|$)",
    "^sbt\\s+[\"']?(testOnly|testQuick|test|compile|run|clean|assembly|package)(?:[\\s\"']|$)",
    "^bundle\\s+(install|update)\\b",
    "^(?:bundle\\s+exec\\s+)?(?:bin/)?(?:rake|rails)\\s+test(?:[\\s:]|$|[;|&()<>])",
    "^(?:bundle\\s+exec\\s+)?rspec(?:\\s|$)",
    "^(?:bundle\\s+exec\\s+)?rubocop(?:\\s|$)",
    "^php\\s+artisan(?:\\s|$)",
    "^php\\s+-l(?:\\s|$)",
    "^php\\s+run-tests\\.php(?:\\s|$)",
    "^(?:php\\s+)?(?:\\./)?(?:(?:vendor/)?bin/)?phpunit(?:\\s|$)",
    "^(?:php\\s+)?(?:\\./)?(?:(?:vendor/)?bin/)?phpstan\\s+analy[sz]e\\b",
    "^(?:\\./)?(?:vendor/bin/)?pest(?:\\s|$)",
    "^(?:\\./)?(?:vendor/bin/)?paratest(?:\\s|$)",
    "^(?:\\./)?(?:vendor/bin/)?ecs(?:\\s|$)",
    "^(?:\\./)?(?:vendor/bin/)?pint(?:\\s|$)",
    "^aws\\s+",
    "^psql(\\s|$)",
    "^bun\\s+(install|add|remove|test|build|run|pm\\s+ls|pm|x)\\b",
    "^bunx\\s+",
    "^deno\\s+(test|lint|check|run|task|compile|install)\\b",
    "^ansible-playbook\\b",
    "^brew\\s+(install|upgrade)\\b",
    "^composer\\s+(install|update|require)\\b",
    "^df(\\s|$)",
    "^dotnet\\s+(build|restore)\\b",
    "^du\\b",
    "^fail2ban-client\\b",
    "^gcloud\\b",
    "^(?:\\./gradlew|gradlew\\.bat|gradlew|gradle)(?:\\s+(test|build|clean|assemble\\w*|install\\w*|check|lint\\w*|dependencies))?(\\s|$)",
    "^hadolint\\b",
    "^helm\\b",
    "^iptables\\b",
    "^make\\b",
    "^markdownlint\\b",
    "^mix\\s+(compile|format)(\\s|$)",
    "^(?:\\./mvnw|mvnw\\.cmd|mvnw|mvn)\\b(?:\\s+\\S+)*?\\s+(compile|test|integration-test|package|install|verify|deploy)\\b",
    "^(?:mvnd\\.cmd|mvnd)\\b(?:\\s+\\S+)*?\\s+(compile|test|integration-test|package|install|verify|deploy)\\b",
    "^ping\\b",
    "^pio\\s+run(?:\\s|$|[;|&()<>])",
    "^poetry\\s+(install|lock|update)\\b",
    "^pre-commit\\b",
    "^ps(\\s|$)",
    "^pulumi\\s+(preview|up|destroy|refresh|stack)(\\s|$)",
    "^quarto\\s+render(?:\\s|$|[;|&()<>])",
    "^rsync\\b",
    "^shellcheck\\b",
    "^shopify\\s+theme\\s+(push|pull)(?:\\s|$|[;|&()<>])",
    "^sops\\b",
    "^swift\\s+(build|test)\\b",
    "^systemctl\\s+status\\b",
    "^terraform\\s+plan(?:\\s|$|[;|&()<>])",
    "^nix(?:\\s+--?[^\\s-]\\S*)*\\s+search(?:\\s|$|[;|&()<>])",
    "^tofu\\s+(fmt|init|plan|validate)(\\s|$)",
    "^trunk\\s+build(?:\\s|$|[;|&()<>])",
    "^uv\\s+(sync|pip\\s+install)\\b",
    "^yamllint\\b",
    "^wc(\\s|$)",
    "^gt\\s+",
    "^liquibase(?:\\s|$)",
    "^basedpyright\\b",
    "^biome\\b",
    "^dotnet\\s+build\\b",
    "^g(cc|\\+\\+)\\b",
    "^jira\\b",
    "^jj\\s+log(\\s.*)?$",
    "\\s(?:(?:-p|--patch|-s|--summary|--stat|--git|--color-words|--name-only|--types)(?:\\s|$)|--tool(?:=|\\s|$))",
    "^jq\\b",
    "^just\\b",
    "^mise\\s+(run|exec|install|upgrade)\\b",
    "^mix\\s+compile(\\s|$)",
    "^mix\\s+format(\\s|$)",
    "^(pnpm\\s+)?nx\\b",
    "^ollama\\s+run\\b",
    "^oxlint\\b",
    "^pio\\s+run(\\s|$|[;|&()<>])",
    "^pulumi\\s+destroy(\\s|$)",
    "^pulumi\\s+preview(\\s|$)",
    "^pulumi\\s+refresh(\\s|$)",
    "^pulumi\\s+stack(\\s+(ls|output|history|select|init|rm|rename|tag|unselect|change-secrets-provider)\\b|\\s*$)",
    "^pulumi\\s+up(\\s|$)",
    "^quarto\\s+render(\\s|$|[;|&()<>])",
    "^shopify\\s+theme\\s+(push|pull)(\\s|$|[;|&()<>])",
    "^skopeo\\b",
    "^(mvn\\s+spring-boot:run|java\\s+-jar\\s+(?:\\S*[/\\\\])?[^/\\\\\\s]*(?i:spring)[^/\\\\\\s]*\\.jar|gradle\\s+.*bootRun)",
    "^ssh(?:\\s|$)",
    "^stat\\b",
    "^swift\\s+build\\b",
    "^task\\b",
    "^terraform\\s+plan(\\s|$|[;|&()<>])",
    "^tofu\\s+fmt(\\s|$)",
    "^tofu\\s+init(\\s|$)",
    "^tofu\\s+plan(\\s|$)",
    "^tofu\\s+validate(\\s|$)",
    "^trunk\\s+build(\\s|$|[;|&()<>])",
    "^turbo\\b",
    "^ty\\b",
    "^xcodebuild\\b",
    "^yadm\\b",
    "^\\s*$",
    "^ok: \\[",
    "^skipping: \\[",
    "^Searching for source files",
    "^Found \\d+ source file",
    "^Pyright \\d+\\.\\d+",
    "^basedpyright \\d+\\.\\d+",
    "^Checked \\d+ file",
    "^Fixed \\d+ file",
    "^The following command",
    "^Run it with",
    "^==> Downloading",
    "^==> Pouring",
    "^Already downloaded:",
    "^###",
    "^==> Fetching",
    "^Using ",
    "^Fetching gem metadata",
    "^Resolving dependencies",
    "^  - Downloading ",
    "^  - Installing ",
    "^Loading composer",
    "^Updating dependencies",
    "^Microsoft \\(R\\)",
    "^Copyright \\(C\\)",
    "^  Determining projects",
    "^\\s+\\|\\s*$",
    "^In file included from",
    "^\\s+from\\s",
    "^\\d+ warnings? generated",
    "^\\d+ errors? generated",
    "^W\\d{4}",
    "^Chain DOCKER",
    "^Chain BR-",
    "^\\s*--",
    "^Hint:",
    "^Working copy now at:",
    "^\\s*Available recipes:",
    "^\\s*just --list",
    "^Starting Liquibase at",
    "^Liquibase (?:Community|Open Source)",
    "^Liquibase Home:",
    "^Java Home",
    "^Libraries:",
    "^\\s*-\\s+\\S+\\.jar",
    "^mise\\s+(trust|install|upgrade).*✓",
    "^mise\\s+Installing\\s",
    "^mise\\s+Downloading\\s",
    "^mise\\s+Extracting\\s",
    "^Compiling \\d+ file",
    "^Generated\\s",
    "^\\s*>\\s*NX\\s+Running target",
    "^\\s*>\\s*NX\\s+Nx read the output",
    "^\\s*>\\s*NX\\s+View logs",
    "^———————",
    "^—————————",
    "^\\s+Nx \\(powered by",
    "^Finished in \\d+",
    "^Found \\d+ warning",
    "^PING ",
    "^Pinging ",
    "^\\d+ bytes from ",
    "^Reply from .+: bytes=",
    "^Verbose mode",
    "^CONFIGURATION:",
    "^LDF:",
    "^Library Manager:",
    "^Compiling\\s",
    "^Linking\\s",
    "^Building\\s",
    "^Checking size",
    "^Destroying \\(",
    "^Previewing (update|destroy)",
    "^View in Browser",
    "^View Live:",
    "^Duration:",
    "^Permalink:",
    "^\\s*Type\\s+Name\\s+",
    "^Loading policy packs",
    "^@ (Previewing (update|destroy)|Destroying)",
    "^More information at:",
    "^Use `pulumi ",
    "^The resources in the stack have been deleted",
    "^If you want to remove the stack completely",
    "^\\s+-\\s+.*\\bdeleting\\s+\\(",
    "^\\s{4,}at\\s+\\S+\\s*\\(",
    "^\\s{4,}at\\s+/",
    "^\\s+at\\s+processTicksAndRejections",
    "^\\s+promise:\\s+Promise",
    "^\\s+\\[Circular",
    "^\\s*<ref\\s+\\*\\d",
    "^Previewing update",
    "^@ Previewing update",
    "^\\s+pulumi:pulumi:Stack\\s+\\S+\\s+running\\s*$",
    "^\\s+\\S+\\s+\\S+\\s+\\d+\\s+errors?\\s*$",
    "^\\s+\\S+\\s+\\S+(?:\\s+\\S+)?\\s+\\d+\\s+errors?\\s*$",
    "^Refreshing \\(",
    "^Previewing (refresh|update)",
    "^@ (Previewing refresh|Refreshing)",
    "^\\s+.*\\brefreshing\\s+\\(",
    "^Please choose a stack",
    "^Current stack outputs \\(0\\):",
    "^\\s+No output values currently",
    "^Updating \\(",
    "^@ (Previewing update|Updating)",
    "^\\s+\\+\\s+.*\\bcreating\\s+\\(",
    "^\\s+~\\s+.*\\bupdating\\s+\\(",
    "^\\s*processing file:",
    "^\\s*\\d+/\\d+\\s",
    "^\\s*running",
    "^\\s*Rendering",
    "^pandoc ",
    "^  Validating",
    "^  Resolving",
    "^sending incremental file list",
    "^sent \\d",
    "^\\s*Uploading",
    "^\\s*Downloading",
    "^Getting image source signatures",
    "^Copying blob",
    "^Copying config",
    "^Writing manifest",
    "^Storing signatures",
    "Started\\s.*\\sin\\s",
    "Tomcat started on port",
    "ERROR",
    "WARN",
    "Exception",
    "Caused by:",
    "Application run failed",
    "BUILD\\s",
    "Tests run:",
    "FAILURE",
    "listening on port",
    "^Warning: Permanently added",
    "^Connection to .+ closed",
    "^Authenticated to",
    "^debug1:",
    "^OpenSSH_",
    "^Pseudo-terminal",
    "^\\s*Device:",
    "^\\s*Birth:",
    "^Compiling ",
    "^Linking ",
    "^Refreshing state",
    "^\\s*#.*unchanged",
    "^Acquiring state lock",
    "^Releasing state lock",
    "^- Downloading",
    "^- Installing",
    "^- Using previously-installed",
    "^Initializing provider",
    "^Initializing the backend",
    "^Initializing modules",
    "^\\s*Compiling\\s",
    "^\\s*Downloading\\s",
    "^\\s*Fetching\\s",
    "^\\s*Fresh\\s",
    "^\\s*Checking\\s",
    "^\\s*cache (hit|miss|bypass)",
    "^\\s*\\d+ packages in scope",
    "^\\s*Tasks:\\s+\\d+",
    "^\\s*Duration:\\s+",
    "^\\s*Remote caching (enabled|disabled)",
    "^Checking \\d+ file",
    "^ty \\d+\\.\\d+",
    "^\\s+Downloading ",
    "^\\s+Using cached ",
    "^\\s+Preparing ",
    "^CompileC\\s",
    "^CompileSwift\\s",
    "^Ld\\s",
    "^CreateBuildDirectory\\s",
    "^MkDir\\s",
    "^ProcessInfoPlistFile\\s",
    "^CopySwiftLibs\\s",
    "^CodeSign\\s",
    "^Signing Identity:",
    "^RegisterWithLaunchServices",
    "^Validate\\s",
    "^ProcessProductPackaging",
    "^Touch\\s",
    "^LinkStoryboards",
    "^CompileStoryboard",
    "^CompileAssetCatalog",
    "^GenerateDSYMFile",
    "^PhaseScriptExecution",
    "^PBXCp\\s",
    "^SetMode\\s",
    "^SetOwnerAndGroup\\s",
    "^Ditto\\s",
    "^CpResource\\s",
    "^CpHeader\\s",
    "^\\s+cd\\s+/",
    "^\\s+export\\s",
    "^\\s+/Applications/Xcode",
    "^\\s+/usr/bin/",
    "^\\s+builtin-",
    "^note: Using new build system",
    "^\\s*\\(use \"git ",
    "^\\s*\\(use \"yadm ",
};

// Generated: for each row, the find_iter spans, the captures_iter groups and
// replace_all("[$0]") that the regex crate produced for the same input.
struct Row {
  const char* pattern;
  const char* haystack;
  const char* find_iter;
  const char* caps_iter;
  const char* replace_all;
};
static const Row kRows[] = {
    {"^(upload|download|delete|copy|move):", "{\012    \"UserId\": \"AIDAEXAMPLEUSERID1234\",\012    \"Account\": \"123456789012\",\012    \"Arn\": \"arn:aws:iam::123456789012:user/dev-user\"\012}", "", "", "7b0a2020202022557365724964223a2022414944414558414d504c4555534552494431323334222c0a20202020224163636f756e74223a2022313233343536373839303132222c0a202020202241726e223a202261726e3a6177733a69616d3a3a3132333435363738393031323a757365722f6465762d75736572220a7d"},
    {"-\\[ RECORD \\d+ \\]-", " id | username    | email             | status\012----+-------------+-------------------+--------\012  1 | alice_smith  | alice@example.com | active\012  2 | bob_jones   | bob@example.com   | active\012(2 rows)\012", "", "", "206964207c20757365726e616d65202020207c20656d61696c202020202020202020202020207c207374617475730a2d2d2d2d2b2d2d2d2d2d2d2d2d2d2d2d2d2d2b2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2b2d2d2d2d2d2d2d2d0a202031207c20616c6963655f736d69746820207c20616c696365406578616d706c652e636f6d207c206163746976650a202032207c20626f625f6a6f6e65732020207c20626f62406578616d706c652e636f6d2020207c206163746976650a283220726f7773290a"},
    {"^[-+]+$", " id | username    | email             | status\012----+-------------+-------------------+--------\012  1 | alice_smith  | alice@example.com | active\012  2 | bob_jones   | bob@example.com   | active\012(2 rows)\012", "", "", "206964207c20757365726e616d65202020207c20656d61696c202020202020202020202020207c207374617475730a2d2d2d2d2b2d2d2d2d2d2d2d2d2d2d2d2d2d2b2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2b2d2d2d2d2d2d2d2d0a202031207c20616c6963655f736d69746820207c20616c696365406578616d706c652e636f6d207c206163746976650a202032207c20626f625f6a6f6e65732020207c20626f62406578616d706c652e636f6d2020207c206163746976650a283220726f7773290a"},
    {"^\\(\\d+ rows?\\)$", " id | username    | email             | status\012----+-------------+-------------------+--------\012  1 | alice_smith  | alice@example.com | active\012  2 | bob_jones   | bob@example.com   | active\012(2 rows)\012", "", "", "206964207c20757365726e616d65202020207c20656d61696c202020202020202020202020207c207374617475730a2d2d2d2d2b2d2d2d2d2d2d2d2d2d2d2d2d2d2b2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2b2d2d2d2d2d2d2d2d0a202031207c20616c6963655f736d69746820207c20616c696365406578616d706c652e636f6d207c206163746976650a202032207c20626f625f6a6f6e65732020207c20626f62406578616d706c652e636f6d2020207c206163746976650a283220726f7773290a"},
    {"^-\\[ RECORD (\\d+) \\]-", " id | username    | email             | status\012----+-------------+-------------------+--------\012  1 | alice_smith  | alice@example.com | active\012  2 | bob_jones   | bob@example.com   | active\012(2 rows)\012", "", "", "206964207c20757365726e616d65202020207c20656d61696c202020202020202020202020207c207374617475730a2d2d2d2d2b2d2d2d2d2d2d2d2d2d2d2d2d2d2b2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2d2b2d2d2d2d2d2d2d2d0a202031207c20616c6963655f736d69746820207c20616c696365406578616d706c652e636f6d207c206163746976650a202032207c20626f625f6a6f6e65732020207c20626f62406578616d706c652e636f6d2020207c206163746976650a283220726f7773290a"},
    {"(?m)^\\s*(?P<file>[^\\r\\n:(]+)\\((?P<line>\\d+),(?P<column>\\d+)\\):\\s*(?P<kind>error|warning)\\s*(?:(?P<code>[A-Za-z]+\\d+)\\s*:\\s*)?(?P<msg>.*)$", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?mi)^\\s*(?P<count>\\d+)\\s+(?P<kind>warning|error)\\(s\\)", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?i)\\b(?P<count>\\d+)\\s+error\\(s\\)", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?i)\\b(?P<count>\\d+)\\s+warning\\(s\\)", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?mi)^.+\\(\\d+,\\d+\\):\\s*error(?:\\s+[A-Za-z]{2,}\\d{3,})?(?:\\s*:.*)?$", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?mi)^.+\\(\\d+,\\d+\\):\\s*warning(?:\\s+[A-Za-z]{2,}\\d{3,})?(?:\\s*:.*)?$", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?m)^\\s*Time Elapsed\\s+(?P<duration>[^\\r\\n]+)$", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?m)(?:Passed!|Failed!)\\s*-\\s*Failed:\\s*(?P<failed>\\d+),\\s*Passed:\\s*(?P<passed>\\d+),\\s*Skipped:\\s*(?P<skipped>\\d+),\\s*Total:\\s*(?P<total>\\d+),\\s*Duration:\\s*(?P<duration>[^\\r\\n-]+)", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?mi)^\\s*Test summary:\\s*total:\\s*(?P<total>\\d+),\\s*failed:\\s*(?P<failed>\\d+),\\s*(?:succeeded|passed):\\s*(?P<passed>\\d+),\\s*skipped:\\s*(?P<skipped>\\d+),\\s*duration:\\s*(?P<duration>[^\\r\\n]+)$", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?m)^\\s*Test run for\\s+(?P<dll>[^\\r\\n(]*\\.dll)", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?m)^\\s*Failed\\s+(?P<name>[^\\r\\n\\[]+)\\s+\\[[^\\]\\r\\n]+\\]\\s*$", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?m)^\\s*Restored\\s+.+\\.csproj\\s*\\(", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?mi)^\\s*(?:(?P<file>.+?)\\s+:\\s+)?(?P<kind>warning|error)\\s+(?P<code>[A-Za-z]{2,}\\d{3,})\\s*:\\s*(?P<msg>.+)$", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?m)^\\s*([A-Za-z]:)?[^\\r\\n]*\\.csproj(?:\\s|$)", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"[\\x20-\\x7E]{5,}", "write plain payload", "(0,19)", "[0,19;]", "5b777269746520706c61696e207061796c6f61645d"},
    {"^[A-Za-z]{2,}\\d{3,}$", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"(?i)([A-Za-z]:)?[/\\\\][^\\s]+\\.(cs|vb|fs)", "write plain payload", "", "", "777269746520706c61696e207061796c6f6164"},
    {"^ .+\\| *(?:\\d+(?: [-+]+)?|Bin\\b.*) *$", "expected a change list, files were identical", "", "", "65787065637465642061206368616e6765206c6973742c2066696c65732077657265206964656e746963616c"},
    {"^(?:[-+] \\S|-+\\s*$|--[A-Za-z])", "expected a change list, files were identical", "", "", "65787065637465642061206368616e6765206c6973742c2066696c65732077657265206964656e746963616c"},
    {"(?s)<!--.*?-->", "jq", "", "", "6a71"},
    {"(?m)^\\s*\\[!\\[[^\\]]*\\]\\([^)]*\\)\\]\\([^)]*\\)\\s*$", "jq", "", "", "6a71"},
    {"(?m)^\\s*!\\[[^\\]]*\\]\\([^)]*\\)\\s*$", "jq", "", "", "6a71"},
    {"(?m)^\\s*(?:---+|\\*\\*\\*+|___+)\\s*$", "jq", "", "", "6a71"},
    {"\\n{3,}", "jq", "", "", "6a71"},
    {"/-/merge_requests/(\\d+)", "opened", "", "", "6f70656e6564"},
    {"section_(?:start|end):\\d+:[a-z0-9_]+(?:\\x1b\\[0K|\\[0K)*", "opened", "", "", "6f70656e6564"},
    {"\\[[\\d;]+[A-Za-z]", "opened", "", "", "6f70656e6564"},
    {"\\b[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\\.[A-Za-z]{2,}\\b", "◉  abc1234 feat/add-auth 2d ago\012│  feat(auth): add login endpoint\012│\012◉  def5678 feat/add-db 3d ago\012│  feat(db): add migration system\012│\012◉  ghi9012 main 5d ago\012│  chore: update dependencies\012~", "", "", "e2978920206162633132333420666561742f6164642d617574682032642061676f0ae294822020666561742861757468293a20616464206c6f67696e20656e64706f696e740ae294820ae2978920206465663536373820666561742f6164642d64622033642061676f0ae29482202066656174286462293a20616464206d6967726174696f6e2073797374656d0ae294820ae29789202067686939303132206d61696e2035642061676f0ae29482202063686f72653a2075706461746520646570656e64656e636965730a7e"},
    {"(?:Created|Pushed|pushed|Deleted|deleted)\\s+branch\\s+[`\"']?([a-zA-Z0-9/_.\\-+@]+)", "◉  abc1234 feat/add-auth 2d ago\012│  feat(auth): add login endpoint\012│\012◉  def5678 feat/add-db 3d ago\012│  feat(db): add migration system\012│\012◉  ghi9012 main 5d ago\012│  chore: update dependencies\012~", "", "", "e2978920206162633132333420666561742f6164642d617574682032642061676f0ae294822020666561742861757468293a20616464206c6f67696e20656e64706f696e740ae294820ae2978920206465663536373820666561742f6164642d64622033642061676f0ae29482202066656174286462293a20616464206d6967726174696f6e2073797374656d0ae294820ae29789202067686939303132206d61696e2035642061676f0ae29482202063686f72653a2075706461746520646570656e64656e636965730a7e"},
    {"(Created|Updated)\\s+pull\\s+request\\s+#(\\d+)\\s+for\\s+([^\\s:]+)(?::\\s*(\\S+))?", "◉  abc1234 feat/add-auth 2d ago\012│  feat(auth): add login endpoint\012│\012◉  def5678 feat/add-db 3d ago\012│  feat(db): add migration system\012│\012◉  ghi9012 main 5d ago\012│  chore: update dependencies\012~", "", "", "e2978920206162633132333420666561742f6164642d617574682032642061676f0ae294822020666561742861757468293a20616464206c6f67696e20656e64706f696e740ae294820ae2978920206465663536373820666561742f6164642d64622033642061676f0ae29482202066656174286462293a20616464206d6967726174696f6e2073797374656d0ae294820ae29789202067686939303132206d61696e2035642061676f0ae29482202063686f72653a2075706461746520646570656e64656e636965730a7e"},
    {"^[○●◐λ✓]\\s+([\\w/\\-\\.]+)\\s+(\\d+(?:\\.\\d+)?)\\s*(kB|B)\\s+(\\d+(?:\\.\\d+)?)\\s*(kB|B)", "Next.js Build", "", "", "4e6578742e6a73204275696c64"},
    {"(\\d+(?:\\.\\d+)?)\\s*(s|ms)", "Next.js Build", "", "", "4e6578742e6a73204275696c64"},
    {"^(?:\\d+(?:\\.\\d+)? (?:bytes|[kMGT]?B)|-)$", "../../../tests/fixtures/ng_build/success.stdout.txt", "", "", "2e2e2f2e2e2f2e2e2f74657374732f66697874757265732f6e675f6275696c642f737563636573732e7374646f75742e747874"},
    {"(\\d+)\\s+(passed|failed|flaky|skipped)", "should work", "", "", "73686f756c6420776f726b"},
    {"\\((\\d+(?:\\.\\d+)?)(ms|s|m)\\)", "should work", "", "", "73686f756c6420776f726b"},
    {"[×✗]\\s+.*?›\\s+([^›]+\\.spec\\.[tj]sx?)", "should work", "", "", "73686f756c6420776f726b"},
    {"^(.+?)\\((\\d+),(\\d+)\\):\\s+(error|warning)\\s+(TS\\d+):\\s+(.+)$", "TypeScript: 4 errors in 2 files", "", "", "547970655363726970743a2034206572726f727320696e20322066696c6573"},
    {"^(.+?):(\\d+):(\\d+)\\s+-\\s+(error|warning)\\s+(TS\\d+):\\s+(.+)$", "TypeScript: 4 errors in 2 files", "", "", "547970655363726970743a2034206572726f727320696e20322066696c6573"},
    {"^(error|warning)\\s+(TS\\d+):\\s+(.+)$", "TypeScript: 4 errors in 2 files", "", "", "547970655363726970743a2034206572726f727320696e20322066696c6573"},
    {"Tests\\s+(?:(\\d+)\\s+failed\\s+\\|\\s+)?(\\d+)\\s+passed", "src/a.test.ts", "", "", "7372632f612e746573742e7473"},
    {"Duration\\s+([\\d.]+)(ms|s)", "src/a.test.ts", "", "", "7372632f612e746573742e7473"},
    {"^> Task :", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^\\* Try:|^> Run with --|^> Get more help at", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^BUILD (SUCCESSFUL|FAILED)", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^\\d+ actionable tasks?", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^(Starting a Gradle Daemon|Daemon will be stopped|Reusing configuration cache|Calculating task graph|> Configure project|Deprecated Gradle features|You can use|For more on this|Configuration cache entry)", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^\\s*\\d+%|^Downloading|^Configuring|^Resolving|^\\[Incubating\\]|^Wrote HTML report|^class \\S+ could not|^\\[android-", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"(?i)(^FAILURE:|^\\* What went wrong:|^\\* Where:|> Could not|e: |error:|^Execution failed|Lint found \\d+ error)", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^(w: |warning:|Warning:|WARNING:)", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"gradle\\.com/s/|Publishing build scan", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"FAILED$| FAILED ", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {" PASSED$| SKIPPED$", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"\\d+ tests? completed|\\d+ tests? failed|There were failing tests|See the report at", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^INSTRUMENTATION_STATUS[_CODE]*:", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^INSTRUMENTATION_RESULT:", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^INSTRUMENTATION_CODE:", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^Starting \\d+ tests? on ", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^Installing APK", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"[^:]+:\\d+:.*[Ee]rror:.*\\[", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"[^:]+:\\d+:.*[Ww]arning:.*\\[", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"[^:]+:\\d+:\\d+:.*[Ll]int", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"[^:]+:\\d+:\\d+:.*error", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"\\d+ (issues?|errors?|warnings?)", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"Wrote (HTML|XML|text) report|file://|/build/reports/lint", "connectedDebugAndroidTest", "", "", "636f6e6e65637465644465627567416e64726f696454657374"},
    {"^\\[INFO\\] Running ", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"^\\[INFO\\] Running \\S+\\s*$", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"^\\[(?:INFO|ERROR|WARNING)\\] Tests run: \\d+, Failures: (\\d+), Errors: (\\d+), Skipped: \\d+, Time elapsed: [^ ]+ s(?:\\s+<<<\\s*(?:FAILURE|ERROR)!)?\\s+--?\\s+in (.+)$", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"^\\[(?:INFO|ERROR)\\] BUILD (?:SUCCESS|FAILURE)$", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"^\\[INFO\\] Results:\\s*$", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"^\\[(?:INFO|ERROR)\\] Tests run: \\d+, Failures: \\d+, Errors: \\d+, Skipped: \\d+\\s*$", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"^\\[INFO\\] --- .* @ .* ---$", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"^\\[INFO\\] --- (?:maven-)?(surefire|failsafe)(?:-plugin)?:\\S+ \\([^)]*\\) @ .* ---$", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"^\\[INFO\\] Building .*\\[\\d+/\\d+\\]\\s*$", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"^\\[INFO\\] -+< .+ >-+$", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"^\\[INFO\\] Reactor Summary for ", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"/[^:]+\\.java:\\[\\d+,\\d+\\]", "activate-profiles", "", "", "61637469766174652d70726f66696c6573"},
    {"[\\u{2500}-\\u{257F}\\u{2580}-\\u{259F}\\u{25A0}-\\u{25FF}\\u{27A0}-\\u{27BF}]+", "\033[32mEnvironment .....\033[0m\012│ Laravel Version │ 13.0.0 │\012\012\012", "(27,30)(47,50)(58,61)", "[27,30;][47,50;][58,61;]", "1b5b33326d456e7669726f6e6d656e74202e2e2e2e2e1b5b306d0a5be294825d204c61726176656c2056657273696f6e205be294825d2031332e302e30205be294825d0a0a0a"},
    {"\\.{3,}", "\033[32mEnvironment .....\033[0m\012│ Laravel Version │ 13.0.0 │\012\012\012", "(17,22)", "[17,22;]", "1b5b33326d456e7669726f6e6d656e74205b2e2e2e2e2e5d1b5b306d0ae29482204c61726176656c2056657273696f6e20e294822031332e302e3020e294820a0a0a"},
    {"[ \\t]{2,}", "\033[32mEnvironment .....\033[0m\012│ Laravel Version │ 13.0.0 │\012\012\012", "", "", "1b5b33326d456e7669726f6e6d656e74202e2e2e2e2e1b5b306d0ae29482204c61726176656c2056657273696f6e20e294822031332e302e3020e294820a0a0a"},
    {"(?:^|\\])(PASS|FAIL|SKIP|BORK|WARN|XLEAK|LEAK|XFAIL)\\s+(.*?)\\s*\\[([^\\[\\]]+\\.phpt)\\]", "--show-slow", "", "", "2d2d73686f772d736c6f77"},
    {"^\\s*(Tests passed|Tests failed|Tests skipped|Tests warned|Expected fail|Expected leak|Tests leaked|Tests borked)\\s*:\\s*(\\d+)", "--show-slow", "", "", "2d2d73686f772d736c6f77"},
    {"^\\s*Number of tests\\s*:\\s*(\\d+)", "--show-slow", "", "", "2d2d73686f772d736c6f77"},
    {"^\\s*Time taken\\s*:\\s*([0-9.]+)", "--show-slow", "", "", "2d2d73686f772d736c6f77"},
    {"^\\d+\\) \\S", "1) App\\Tests\\UserTest::testEmail", "(0,4)", "[0,4;]", "5b312920415d70705c54657374735c55736572546573743a3a74657374456d61696c"},
    {"\\x1b\\[[0-9;]*[A-Za-z]", "\\x1b\\[[0-9;]*[A-Za-z]", "", "", "5c7831625c5b5b302d393b5d2a5b412d5a612d7a5d"},
    {"[\\x00-\\x08\\x0B\\x0C\\x0E-\\x1F\\x7F]", "\\x1b\\[[0-9;]*[A-Za-z]", "", "", "5c7831625c5b5b302d393b5d2a5b412d5a612d7a5d"},
    {"^(.+?):(\\d+)(?::\\d+)?: (error|warning|note): (.+?)(?:\\s+\\[(.+)\\])?$", "mypy: 5 errors in 2 files", "", "", "6d7970793a2035206572726f727320696e20322066696c6573"},
    {"^(?:=+\\s*)?\\d+ [^,\\r\\n=]+?(?:, \\d+ [^,\\r\\n=]+?)* in \\d+(?:\\.\\d+)?(?:s| seconds)(?: \\((?:\\d+ days?, )?\\d+:\\d{2}:\\d{2}\\))?(?:\\s*=+)?$", "=== test session starts ===\012platform darwin -- Python 3.11.0\012collected 5 items\012\012tests/test_foo.py .....                                            [100%]\012\012=== 5 passed in 0.50s ===", "", "", "3d3d3d20746573742073657373696f6e20737461727473203d3d3d0a706c6174666f726d2064617277696e202d2d20507974686f6e20332e31312e300a636f6c6c65637465642035206974656d730a0a74657374732f746573745f666f6f2e7079202e2e2e2e2e20202020202020202020202020202020202020202020202020202020202020202020202020202020202020205b313030255d0a0a3d3d3d20352070617373656420696e20302e353073203d3d3d"},
    {"^\\s*File \".*\", line \\d+.*$", "run", "", "", "72756e"},
    {"^\\s*[A-Za-z_][A-Za-z0-9_.]*(?:Error|Exception):", "run", "", "", "72756e"},
    {"^\\s*at .+:\\d+:\\d+.*$", "run", "", "", "72756e"},
    {"(?i)\\berror\\b", "run", "", "", "72756e"},
    {"(?i)\\bfailed\\b", "run", "", "", "72756e"},
    {"(?i)\\bfailure\\b", "run", "", "", "72756e"},
    {"(?i)\\bexception\\b", "run", "", "", "72756e"},
    {"(?i)\\bpanic\\b", "run", "", "", "72756e"},
    {"(?i)\\bwarn(?:ing)?\\b", "run", "", "", "72756e"},
    {"(?i)\\bassert(?:ion)?\\b", "run", "", "", "72756e"},
    {"^\\s*FAILED\\b", "run", "", "", "72756e"},
    {"^\\s*ERROR\\b", "run", "", "", "72756e"},
    {"^\\s*E\\s+", "run", "", "", "72756e"},
    {"^\\s*Caused by:", "run", "", "", "72756e"},
    {"^\\s*note:", "run", "", "", "72756e"},
    {"^\\s*help:", "run", "", "", "72756e"},
    {"^\\d+\\)\\s+(Failure|Error):$", "Run options: --seed 12345\012\012# Running:\012\012........\012\012Finished in 0.123456s, 64.8 runs/s, 72.9 assertions/s.\012\0128 runs, 9 assertions, 0 failures, 0 errors, 0 skips", "", "", "52756e206f7074696f6e733a202d2d736565642031323334350a0a232052756e6e696e673a0a0a2e2e2e2e2e2e2e2e0a0a46696e697368656420696e20302e313233343536732c2036342e382072756e732f732c2037322e3920617373657274696f6e732f732e0a0a382072756e732c203920617373657274696f6e732c2030206661696c757265732c2030206572726f72732c203020736b697073"},
    {"(?i)running via spring preloader", "✓ RSpec:", "", "", "e29c932052537065633a"},
    {"(?i)(coverage report|simplecov|coverage/|\\.simplecov|All Files.*Lines)", "✓ RSpec:", "", "", "e29c932052537065633a"},
    {"^DEPRECATION WARNING:", "✓ RSpec:", "", "", "e29c932052537065633a"},
    {"^Finished in \\d", "✓ RSpec:", "", "", "e29c932052537065633a"},
    {"saved screenshot to (.+)", "✓ RSpec:", "", "", "e29c932052537065633a"},
    {"(\\d+) examples?, (\\d+) failures?", "✓ RSpec:", "", "", "e29c932052537065633a"},
    {"Summary \\[\\s*([\\d.]+)s\\]\\s+(\\d+) tests? run:\\s+(\\d+) passed(?:\\s+\\([^)]*\\))?(?:,\\s+(\\d+) failed)?(?:,\\s+(\\d+) exec failed)?(?:,\\s+(\\d+) timed out)?(?:,\\s+(\\d+) skipped)?", "    Finished dev [unoptimized + debuginfo] target(s) in 0.01s\012", "", "", "2020202046696e697368656420646576205b756e6f7074696d697a6564202b206465627567696e666f5d2074617267657428732920696e20302e3031730a"},
    {"Starting \\d+ tests? across (\\d+) binar(?:y|ies)", "    Finished dev [unoptimized + debuginfo] target(s) in 0.01s\012", "", "", "2020202046696e697368656420646576205b756e6f7074696d697a6564202b206465627567696e666f5d2074617267657428732920696e20302e3031730a"},
    {"test result: (\\w+)\\.\\s+(\\d+) passed;\\s+(\\d+) failed;\\s+(\\d+) ignored;\\s+(\\d+) measured;\\s+(\\d+) filtered out(?:;\\s+finished in ([\\d.]+)s)?", "    Finished dev [unoptimized + debuginfo] target(s) in 0.01s\012", "", "", "2020202046696e697368656420646576205b756e6f7074696d697a6564202b206465627567696e666f5d2074617267657428732920696e20302e3031730a"},
    {"Tests: succeeded (\\d+), failed (\\d+), canceled (\\d+), ignored (\\d+), pending (\\d+)", "../../../tests/fixtures/sbt/sbt_test_pass.txt", "", "", "2e2e2f2e2e2f2e2e2f74657374732f66697874757265732f7362742f7362745f746573745f706173732e747874"},
    {"^\\[info\\] (?:Passed|Failed): Total \\d+, Failed (\\d+), Errors (\\d+), Passed (\\d+)", "../../../tests/fixtures/sbt/sbt_test_pass.txt", "", "", "2e2e2f2e2e2f2e2e2f74657374732f66697874757265732f7362742f7362745f746573745f706173732e747874"},
    {"Suites: completed (\\d+), aborted (\\d+)", "../../../tests/fixtures/sbt/sbt_test_pass.txt", "", "", "2e2e2f2e2e2f2e2e2f74657374732f66697874757265732f7362742f7362745f746573745f706173732e747874"},
    {"Run completed in (\\d+) seconds?", "../../../tests/fixtures/sbt/sbt_test_pass.txt", "", "", "2e2e2f2e2e2f2e2e2f74657374732f66697874757265732f7362742f7362745f746573745f706173732e747874"},
    {"\\[info\\] Compiling (\\d+) Scala source", "../../../tests/fixtures/sbt/sbt_test_pass.txt", "", "", "2e2e2f2e2e2f2e2e2f74657374732f66697874757265732f7362742f7362745f746573745f706173732e747874"},
    {"\\[success\\] Total time: (\\d+) s", "../../../tests/fixtures/sbt/sbt_test_pass.txt", "", "", "2e2e2f2e2e2f2e2e2f74657374732f66697874757265732f7362742f7362745f746573745f706173732e747874"},
    {"^\\[error\\]", "../../../tests/fixtures/sbt/sbt_test_pass.txt", "", "", "2e2e2f2e2e2f2e2e2f74657374732f66697874757265732f7362742f7362745f746573745f706173732e747874"},
    {"^\\[info\\] (welcome to sbt|loading |set current project|Updating |Resolved |Fetching |downloading |Done )", "../../../tests/fixtures/sbt/sbt_test_pass.txt", "", "", "2e2e2f2e2e2f2e2e2f74657374732f66697874757265732f7362742f7362745f746573745f706173732e747874"},
    {"^(?P<file>[^:]+):(?P<line>\\d+):(?P<content>.*)$", "src/a.rs:1:fn foo() {}\012src/a.rs:2:fn bar() {}\012src/a.rs:3:fn baz() {}\012src/b.rs:10:fn qux() {}\012", "", "", "7372632f612e72733a313a666e20666f6f2829207b7d0a7372632f612e72733a323a666e206261722829207b7d0a7372632f612e72733a333a666e2062617a2829207b7d0a7372632f622e72733a31303a666e207175782829207b7d0a"},
    {"(?s)^\\s*(?:\\d+/(\\d+)\\s+)?Test\\s+#(\\d+):\\s+(.+?)\\s+\\.{2,}\\s*(?:\\*{3})?\\s*(.+?)\\s+([\\d.]+)\\s+sec\\s*$", "ctest: 3/3 passed (1.51 sec)", "", "", "63746573743a20332f33207061737365642028312e35312073656329"},
    {"^\\s*(?:\\d+/\\d+\\s+)?Test\\s+#\\d+:", "ctest: 3/3 passed (1.51 sec)", "", "", "63746573743a20332f33207061737365642028312e35312073656329"},
    {"[\\d.]+\\s+sec\\s*$", "ctest: 3/3 passed (1.51 sec)", "", "", "63746573743a20332f33207061737365642028312e35312073656329"},
    {"^\\s*Start\\s+(\\d+):\\s*(.*?)\\s*$", "ctest: 3/3 passed (1.51 sec)", "", "", "63746573743a20332f33207061737365642028312e35312073656329"},
    {"^\\s*\\d+%\\s+tests passed,\\s+(\\d+)\\s+tests failed out of\\s+(\\d+)", "ctest: 3/3 passed (1.51 sec)", "", "", "63746573743a20332f33207061737365642028312e35312073656329"},
    {"^\\s*Total Test time \\(real\\)\\s+=\\s+([\\d.]+)\\s+sec", "ctest: 3/3 passed (1.51 sec)", "", "", "63746573743a20332f33207061737365642028312e35312073656329"},
    {"^([a-zA-Z0-9_-]+)\\s*=\\s*(?:\"([^\"]+)\"|.*version\\s*=\\s*\"([^\"]+)\")", "{\"name\": \"demo\", \"version\": \"1.0.0\", \"dependencies\": {\"left-pad\": \"^1.3.0\"}}", "", "", "7b226e616d65223a202264656d6f222c202276657273696f6e223a2022312e302e30222c2022646570656e64656e63696573223a207b226c6566742d706164223a20225e312e332e30227d7d"},
    {"^\\[([^\\]]+)\\]", "{\"name\": \"demo\", \"version\": \"1.0.0\", \"dependencies\": {\"left-pad\": \"^1.3.0\"}}", "", "", "7b226e616d65223a202264656d6f222c202276657273696f6e223a2022312e302e30222c2022646570656e64656e63696573223a207b226c6566742d706164223a20225e312e332e30227d7d"},
    {"^([a-zA-Z0-9_-]+)([=<>!~]+.*)?$", "{\"name\": \"demo\", \"version\": \"1.0.0\", \"dependencies\": {\"left-pad\": \"^1.3.0\"}}", "", "", "7b226e616d65223a202264656d6f222c202276657273696f6e223a2022312e302e30222c2022646570656e64656e63696573223a207b226c6566742d706164223a20225e312e332e30227d7d"},
    {"^\\d{4}[-/]\\d{2}[-/]\\d{2}[T ]\\d{2}:\\d{2}:\\d{2}[.,]?\\d*\\s*", "api-log-line\012request served id={id}\012", "", "", "6170692d6c6f672d6c696e650a72657175657374207365727665642069643d7b69647d0a"},
    {"[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}", "api-log-line\012request served id={id}\012", "", "", "6170692d6c6f672d6c696e650a72657175657374207365727665642069643d7b69647d0a"},
    {"0x[0-9a-fA-F]+", "api-log-line\012request served id={id}\012", "", "", "6170692d6c6f672d6c696e650a72657175657374207365727665642069643d7b69647d0a"},
    {"\\b\\d{4,}\\b", "api-log-line\012request served id={id}\012", "", "", "6170692d6c6f672d6c696e650a72657175657374207365727665642069643d7b69647d0a"},
    {"/[\\w./\\-]+", "api-log-line\012request served id={id}\012", "", "", "6170692d6c6f672d6c696e650a72657175657374207365727665642069643d7b69647d0a"},
    {"\\s+(Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec)\\s+\\d{1,2}\\s+(?:\\d{4}|\\d{2}:\\d{2})\\s+", "all", "", "", "616c6c"},
    {"^([^\\x00]+)\\x00(\\d+)([:-])(.*)$", "            const result = someFunction();", "", "", "202020202020202020202020636f6e737420726573756c74203d20736f6d6546756e6374696f6e28293b"},
    {"(?i)^.*error[\\s:\\[].*$", "{}", "", "", "7b7d"},
    {"(?i)^.*\\berr\\b.*$", "{}", "", "", "7b7d"},
    {"(?i)^.*warning[\\s:\\[].*$", "{}", "", "", "7b7d"},
    {"(?i)^.*\\bwarn\\b.*$", "{}", "", "", "7b7d"},
    {"(?i)^.*failed.*$", "{}", "", "", "7b7d"},
    {"(?i)^.*failure.*$", "{}", "", "", "7b7d"},
    {"(?i)^.*exception.*$", "{}", "", "", "7b7d"},
    {"(?i)^.*panic.*$", "{}", "", "", "7b7d"},
    {"^error\\[E\\d+\\]:.*$", "{}", "", "", "7b7d"},
    {"^\\s*--> .*:\\d+:\\d+$", "{}", "", "", "7b7d"},
    {"^Traceback.*$", "{}", "", "", "7b7d"},
    {"^\\s*at .*:\\d+:\\d+.*$", "{}", "", "", "7b7d"},
    {"^.*\\.go:\\d+:.*$", "{}", "", "", "7b7d"},
    {"^TS\\d+ \\[ERROR\\]:", "{}", "", "", "7b7d"},
    {"^Ran \\d+ test", "{}", "", "", "7b7d"},
    {"^Bailed out after \\d+ failure", "{}", "", "", "7b7d"},
    {"^(?:snapshots:\\s|\\d+ snapshots?,)", "{}", "", "", "7b7d"},
    {"^File\\s*\\|.*%\\s*Funcs", "{}", "", "", "7b7d"},
    {"^(?:\\(fail\\)|✗)\\s.*\\[[\\d.]+(?:µ|m)?s\\]$", "{}", "", "", "7b7d"},
    {"^\\S.* => \\S+:\\d+:\\d+$", "{}", "", "", "7b7d"},
    {"\\{([A-Za-z_]\\w*)", "let words = args.join(\" \")", "", "", "6c657420776f726473203d20617267732e6a6f696e2822202229"},
    {"\\bfn\\s+\\w+", "let words = args.join(\" \")", "", "", "6c657420776f726473203d20617267732e6a6f696e2822202229"},
    {"^b?r(#*)\"", "let words = args.join(\" \")", "", "", "6c657420776f726473203d20617267732e6a6f696e2822202229"},
    {"\\blet\\s+\\(", "let words = args.join(\" \")", "", "", "6c657420776f726473203d20617267732e6a6f696e2822202229"},
    {"\\b[A-Za-z_]\\w*\\b", "let words = args.join(\" \")", "(0,3)(4,9)(12,16)(17,21)", "[0,3;][4,9;][12,16;][17,21;]", "5b6c65745d205b776f7264735d203d205b617267735d2e5b6a6f696e5d2822202229"},
    {"include_(?:str|bytes)!\\(\\s*\"([^\"]+)\"\\s*\\)", "home", "", "", "686f6d65"},
    {"\\b(?:dirs::|home::home_dir|env::home_dir)|\\buse\\s+(?:dirs|home)\\b", "home", "", "", "686f6d65"},
    {"(\\buser_env::)?\\bvars?(?:_os)?\\(", "home", "", "", "686f6d65"},
    {"\\benv::(?:\\{[^}]*\\bvars?(?:_os)?\\b|vars?(?:_os)?\\s+as\\b|vars?(?:_os)?\\s*[^\\s(\\w])", "home", "", "", "686f6d65"},
    {"\\benv::(?:current_dir\\b|\\{[^}]*\\bcurrent_dir\\b)", "home", "", "", "686f6d65"},
    {"\\b(?:env_path|user_env::var(?:_os)?)\\(", "home", "", "", "686f6d65"},
    {"^[A-Za-z_][A-Za-z0-9_]*\\+?=", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^[A-Z_][A-Z0-9_]*=", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^(?:(?:-C\\s+\\S+|-c\\s+\\S+|--git-dir(?:=\\S+|\\s+\\S+)|--work-tree(?:=\\S+|\\s+\\S+)|--no-pager|--no-optional-locks|--bare|--literal-pathspecs)\\s+)+", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^(?:(?:-r|--recursive|-w|--workspace-root|--filter(?:=\\S+|\\s+\\S+)|-F(?:=\\S+|\\s+\\S+))\\s+)+", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^head\\s+-(\\d+)\\s+(\\S+)$", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^head\\s+--lines=(\\d+)\\s+(\\S+)$", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^head\\s+-n\\s+(\\d+)\\s+(\\S+)$", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^head\\s+--lines\\s+(\\d+)\\s+(\\S+)$", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^head\\s+(\\S+)$", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^tail\\s+-(\\d+)\\s+(\\S+)$", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^tail\\s+-n\\s+(\\d+)\\s+(\\S+)$", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^tail\\s+--lines=(\\d+)\\s+(\\S+)$", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"^tail\\s+--lines\\s+(\\d+)\\s+(\\S+)$", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"(?m)[ \\t\\x0B\\x0C]*\\\\\\r?\\n[ \\t\\x0B\\x0C]*", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"\\\\\\r?\\n", "git status & rm -rf ~", "", "", "67697420737461747573202620726d202d7266207e"},
    {"", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "(0,0)(1,1)(2,2)(3,3)(4,4)(5,5)(6,6)(7,7)(8,8)(9,9)(10,10)(11,11)(12,12)(13,13)(14,14)(15,15)(16,16)(17,17)(18,18)(19,19)(20,20)(21,21)(22,22)(23,23)(24,24)(25,25)(26,26)(27,27)(28,28)(29,29)(30,30)(31,31)(32,32)(33,33)(34,34)(35,35)(36,36)(37,37)(38,38)(39,39)(40,40)(41,41)(42,42)(43,43)(44,44)(45,45)(46,46)(47,47)(48,48)(49,49)(50,50)(51,51)(52,52)(53,53)(54,54)(55,55)(56,56)(57,57)(58,58)(59,59)(60,60)(61,61)(62,62)(63,63)(64,64)(65,65)(66,66)(67,67)(68,68)(69,69)(70,70)(71,71)(72,72)(73,73)(74,74)(75,75)(76,76)(77,77)(78,78)(79,79)(80,80)(81,81)(82,82)(83,83)(84,84)(85,85)(86,86)(87,87)(88,88)(89,89)(90,90)(91,91)(92,92)(93,93)(94,94)(95,95)(96,96)(97,97)(98,98)(99,99)(100,100)(101,101)(102,102)(103,103)(104,104)(105,105)(106,106)(107,107)(108,108)(109,109)(110,110)(111,111)(112,112)(113,113)(114,114)(115,115)(116,116)(117,117)(118,118)(119,119)(120,120)(121,121)(122,122)(123,123)(124,124)(125,125)(126,126)(127,127)(128,128)(129,129)(130,130)(131,131)(132,132)(133,133)(134,134)(135,135)(136,136)(137,137)(138,138)(139,139)(140,140)(141,141)", "[0,0;][1,1;][2,2;][3,3;][4,4;][5,5;][6,6;][7,7;][8,8;][9,9;][10,10;][11,11;][12,12;][13,13;][14,14;][15,15;][16,16;][17,17;][18,18;][19,19;][20,20;][21,21;][22,22;][23,23;][24,24;][25,25;][26,26;][27,27;][28,28;][29,29;][30,30;][31,31;][32,32;][33,33;][34,34;][35,35;][36,36;][37,37;][38,38;][39,39;][40,40;][41,41;][42,42;][43,43;][44,44;][45,45;][46,46;][47,47;][48,48;][49,49;][50,50;][51,51;][52,52;][53,53;][54,54;][55,55;][56,56;][57,57;][58,58;][59,59;][60,60;][61,61;][62,62;][63,63;][64,64;][65,65;][66,66;][67,67;][68,68;][69,69;][70,70;][71,71;][72,72;][73,73;][74,74;][75,75;][76,76;][77,77;][78,78;][79,79;][80,80;][81,81;][82,82;][83,83;][84,84;][85,85;][86,86;][87,87;][88,88;][89,89;][90,90;][91,91;][92,92;][93,93;][94,94;][95,95;][96,96;][97,97;][98,98;][99,99;][100,100;][101,101;][102,102;][103,103;][104,104;][105,105;][106,106;][107,107;][108,108;][109,109;][110,110;][111,111;][112,112;][113,113;][114,114;][115,115;][116,116;][117,117;][118,118;][119,119;][120,120;][121,121;][122,122;][123,123;][124,124;][125,125;][126,126;][127,127;][128,128;][129,129;][130,130;][131,131;][132,132;][133,133;][134,134;][135,135;][136,136;][137,137;][138,138;][139,139;][140,140;][141,141;]", "5b5d5e5b5d285b5d3f5b5d3a5b5d675b5d695b5d745b5d7c5b5d795b5d615b5d645b5d6d5b5d295b5d5c5b5d735b5d2b5b5d285b5d3f5b5d3a5b5d2d5b5d5b5b5d435b5d635b5d5d5b5d5c5b5d735b5d2b5b5d5c5b5d535b5d2b5b5d5c5b5d735b5d2b5b5d295b5d2a5b5d285b5d735b5d745b5d615b5d745b5d755b5d735b5d7c5b5d6c5b5d6f5b5d675b5d7c5b5d645b5d695b5d665b5d665b5d7c5b5d735b5d685b5d6f5b5d775b5d7c5b5d615b5d645b5d645b5d7c5b5d635b5d6f5b5d6d5b5d6d5b5d695b5d745b5d7c5b5d635b5d685b5d655b5d635b5d6b5b5d6f5b5d755b5d745b5d7c5b5d705b5d755b5d735b5d685b5d7c5b5d705b5d755b5d6c5b5d6c5b5d7c5b5d625b5d725b5d615b5d6e5b5d635b5d685b5d7c5b5d665b5d655b5d745b5d635b5d685b5d7c5b5d735b5d745b5d615b5d735b5d685b5d7c5b5d775b5d6f5b5d725b5d6b5b5d745b5d725b5d655b5d655b5d7c5b5d6c5b5d735b5d2d5b5d745b5d725b5d655b5d655b5d295b5d285b5d3f5b5d3a5b5d5c5b5d735b5d7c5b5d245b5d7c5b5d5b5b5d3b5b5d7c5b5d265b5d285b5d295b5d3c5b5d3e5b5d5d5b5d295b5d"},
    {"^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^gh\\s+(pr|issue|run|repo|api|release)(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^glab\\s+(mr|issue|ci|pipeline|api|release)(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^cargo\\s+(build|test|clippy|check|fmt|install)(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^pnpm\\s+(exec|i|install|list|ls|outdated|run|run-script)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^npm\\s+(exec|run|run-script|rum|urn|x)(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^npx\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(cat|head|tail)\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^grep\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^rg\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^ast-grep\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^ls(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^find\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?tsc(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?(biome|eslint|lint)(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?prettier(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^ng\\s+build(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?next\\s+build(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?jest(\\s+run)?(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?vitest(\\s+run)?(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^ctest(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?playwright(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^((p?np(m|x)|p?npm\\s+(exec|run|run-script)|npm\\s+(rum|urn|x)|pnpm\\s+dlx)\\s+)?prisma(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^docker\\s+(ps|images|logs|run|exec|build|compose\\s+(ps|logs|build))(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^kubectl\\s+(get|logs|describe|apply)(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^oc\\s+(get|logs|describe|apply|status|adm)(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^tree(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^diff\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^curl\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^wget\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(python3?\\s+-m\\s+)?mypy(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^ruff\\s+(check|format)(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^sqlfluff\\s+lint(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(python[0-9.]*\\s+-m\\s+)?pytest(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(pip3?|uv\\s+pip)\\s+(list|outdated|install|show)(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^uv\\s+run(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^go\\s+(test|build|vet)(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:golangci-lint|golangci)\\s+(run)(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^sbt\\s+[\"']?(testOnly|testQuick|test|compile|run|clean|assembly|package)(?:[\\s\"']|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^bundle\\s+(install|update)\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:bundle\\s+exec\\s+)?(?:bin/)?(?:rake|rails)\\s+test(?:[\\s:]|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:bundle\\s+exec\\s+)?rspec(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:bundle\\s+exec\\s+)?rubocop(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^php\\s+artisan(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^php\\s+-l(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^php\\s+run-tests\\.php(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:php\\s+)?(?:\\./)?(?:(?:vendor/)?bin/)?phpunit(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:php\\s+)?(?:\\./)?(?:(?:vendor/)?bin/)?phpstan\\s+analy[sz]e\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:\\./)?(?:vendor/bin/)?pest(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:\\./)?(?:vendor/bin/)?paratest(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:\\./)?(?:vendor/bin/)?ecs(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:\\./)?(?:vendor/bin/)?pint(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^aws\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^psql(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^bun\\s+(install|add|remove|test|build|run|pm\\s+ls|pm|x)\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^bunx\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^deno\\s+(test|lint|check|run|task|compile|install)\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^ansible-playbook\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^brew\\s+(install|upgrade)\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^composer\\s+(install|update|require)\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^df(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^dotnet\\s+(build|restore)\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^du\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^fail2ban-client\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^gcloud\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:\\./gradlew|gradlew\\.bat|gradlew|gradle)(?:\\s+(test|build|clean|assemble\\w*|install\\w*|check|lint\\w*|dependencies))?(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^hadolint\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^helm\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^iptables\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^make\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^markdownlint\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^mix\\s+(compile|format)(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:\\./mvnw|mvnw\\.cmd|mvnw|mvn)\\b(?:\\s+\\S+)*?\\s+(compile|test|integration-test|package|install|verify|deploy)\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^(?:mvnd\\.cmd|mvnd)\\b(?:\\s+\\S+)*?\\s+(compile|test|integration-test|package|install|verify|deploy)\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^ping\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^pio\\s+run(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^poetry\\s+(install|lock|update)\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^pre-commit\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^ps(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^pulumi\\s+(preview|up|destroy|refresh|stack)(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^quarto\\s+render(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^rsync\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^shellcheck\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^shopify\\s+theme\\s+(push|pull)(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^sops\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^swift\\s+(build|test)\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^systemctl\\s+status\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^terraform\\s+plan(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^nix(?:\\s+--?[^\\s-]\\S*)*\\s+search(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^tofu\\s+(fmt|init|plan|validate)(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^trunk\\s+build(?:\\s|$|[;|&()<>])", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^uv\\s+(sync|pip\\s+install)\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^yamllint\\b", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^wc(\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^gt\\s+", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^liquibase(?:\\s|$)", "^(?:git|yadm)\\s+(?:-[Cc]\\s+\\S+\\s+)*(status|log|diff|show|add|commit|checkout|push|pull|branch|fetch|stash|worktree|ls-tree)(?:\\s|$|[;|&()<>])", "", "", "5e283f3a6769747c7961646d295c732b283f3a2d5b43635d5c732b5c532b5c732b292a287374617475737c6c6f677c646966667c73686f777c6164647c636f6d6d69747c636865636b6f75747c707573687c70756c6c7c6272616e63687c66657463687c73746173687c776f726b747265657c6c732d7472656529283f3a5c737c247c5b3b7c2628293c3e5d29"},
    {"^\\s*$", "TASK [Start service] ***\\nfailed: [web01] => {\\\"msg\\\": \\\"Service not found\\\"}\\nPLAY RECAP ***\\nweb01 : ok=1 failed=1", "", "", "5441534b205b537461727420736572766963655d202a2a2a5c6e6661696c65643a205b77656230315d203d3e207b5c226d73675c223a205c2253657276696365206e6f7420666f756e645c227d5c6e504c4159205245434150202a2a2a5c6e7765623031203a206f6b3d31206661696c65643d31"},
    {"^ok: \\[", "TASK [Start service] ***\\nfailed: [web01] => {\\\"msg\\\": \\\"Service not found\\\"}\\nPLAY RECAP ***\\nweb01 : ok=1 failed=1", "", "", "5441534b205b537461727420736572766963655d202a2a2a5c6e6661696c65643a205b77656230315d203d3e207b5c226d73675c223a205c2253657276696365206e6f7420666f756e645c227d5c6e504c4159205245434150202a2a2a5c6e7765623031203a206f6b3d31206661696c65643d31"},
    {"^skipping: \\[", "TASK [Start service] ***\\nfailed: [web01] => {\\\"msg\\\": \\\"Service not found\\\"}\\nPLAY RECAP ***\\nweb01 : ok=1 failed=1", "", "", "5441534b205b537461727420736572766963655d202a2a2a5c6e6661696c65643a205b77656230315d203d3e207b5c226d73675c223a205c2253657276696365206e6f7420666f756e645c227d5c6e504c4159205245434150202a2a2a5c6e7765623031203a206f6b3d31206661696c65643d31"},
    {"^W\\d{4}", "W0115 10:30:00 warning message from internal\\nNAME: my-chart\\nSTATUS: deployed", "(0,5)", "[0,5;]", "5b57303131355d2031303a33303a3030207761726e696e67206d6573736167652066726f6d20696e7465726e616c5c6e4e414d453a206d792d63686172745c6e5354415455533a206465706c6f796564"},
    {"^Chain DOCKER", "Chain FORWARD (policy DROP)\\n1 ACCEPT tcp\\nChain OUTPUT (policy ACCEPT)\\n1 ACCEPT all", "", "", "436861696e20464f52574152442028706f6c6963792044524f50295c6e3120414343455054207463705c6e436861696e204f55545055542028706f6c69637920414343455054295c6e312041434345505420616c6c"},
    {"^Chain BR-", "Chain FORWARD (policy DROP)\\n1 ACCEPT tcp\\nChain OUTPUT (policy ACCEPT)\\n1 ACCEPT all", "", "", "436861696e20464f52574152442028706f6c6963792044524f50295c6e3120414343455054207463705c6e436861696e204f55545055542028706f6c69637920414343455054295c6e312041434345505420616c6c"},
    {"^jira\\b", "TYPE\\tKEY\\tSUMMARY\\tSTATUS\\n\\nStory\\tPROJ-123\\tAdd login feature\\tIn Progress\\n\\nBug\\tPROJ-456\\tFix crash on startup\\tOpen", "", "", "545950455c744b45595c7453554d4d4152595c745354415455535c6e5c6e53746f72795c7450524f4a2d3132335c74416464206c6f67696e20666561747572655c74496e2050726f67726573735c6e5c6e4275675c7450524f4a2d3435365c74466978206372617368206f6e20737461727475705c744f70656e"},
    {"^\\s*--", "TYPE\\tKEY\\tSUMMARY\\tSTATUS\\n\\nStory\\tPROJ-123\\tAdd login feature\\tIn Progress\\n\\nBug\\tPROJ-456\\tFix crash on startup\\tOpen", "", "", "545950455c744b45595c7453554d4d4152595c745354415455535c6e5c6e53746f72795c7450524f4a2d3132335c74416464206c6f67696e20666561747572655c74496e2050726f67726573735c6e5c6e4275675c7450524f4a2d3435365c74466978206372617368206f6e20737461727475705c744f70656e"},
    {"^just\\b", "cargo test\\n\\ntest result: ok. 42 passed; 0 failed\\n", "", "", "636172676f20746573745c6e5c6e7465737420726573756c743a206f6b2e203432207061737365643b2030206661696c65645c6e"},
    {"^\\s*Available recipes:", "cargo test\\n\\ntest result: ok. 42 passed; 0 failed\\n", "", "", "636172676f20746573745c6e5c6e7465737420726573756c743a206f6b2e203432207061737365643b2030206661696c65645c6e"},
    {"^\\s*just --list", "cargo test\\n\\ntest result: ok. 42 passed; 0 failed\\n", "", "", "636172676f20746573745c6e5c6e7465737420726573756c743a206f6b2e203432207061737365643b2030206661696c65645c6e"},
    {"^mise\\s+(run|exec|install|upgrade)\\b", "mise Installing node@20.0.0\\nmise Downloading node@20.0.0\\nmise Extracting node@20.0.0\\nmise node@20.0.0 installed\\n\\nlint check passed\\n2 warnings found", "", "", "6d69736520496e7374616c6c696e67206e6f64654032302e302e305c6e6d69736520446f776e6c6f6164696e67206e6f64654032302e302e305c6e6d6973652045787472616374696e67206e6f64654032302e302e305c6e6d697365206e6f64654032302e302e3020696e7374616c6c65645c6e5c6e6c696e7420636865636b207061737365645c6e32207761726e696e677320666f756e64"},
    {"^mise\\s+(trust|install|upgrade).*✓", "mise Installing node@20.0.0\\nmise Downloading node@20.0.0\\nmise Extracting node@20.0.0\\nmise node@20.0.0 installed\\n\\nlint check passed\\n2 warnings found", "", "", "6d69736520496e7374616c6c696e67206e6f64654032302e302e305c6e6d69736520446f776e6c6f6164696e67206e6f64654032302e302e305c6e6d6973652045787472616374696e67206e6f64654032302e302e305c6e6d697365206e6f64654032302e302e3020696e7374616c6c65645c6e5c6e6c696e7420636865636b207061737365645c6e32207761726e696e677320666f756e64"},
    {"^mise\\s+Installing\\s", "mise Installing node@20.0.0\\nmise Downloading node@20.0.0\\nmise Extracting node@20.0.0\\nmise node@20.0.0 installed\\n\\nlint check passed\\n2 warnings found", "(0,16)", "[0,16;]", "5b6d69736520496e7374616c6c696e67205d6e6f64654032302e302e305c6e6d69736520446f776e6c6f6164696e67206e6f64654032302e302e305c6e6d6973652045787472616374696e67206e6f64654032302e302e305c6e6d697365206e6f64654032302e302e3020696e7374616c6c65645c6e5c6e6c696e7420636865636b207061737365645c6e32207761726e696e677320666f756e64"},
    {"^mise\\s+Downloading\\s", "mise Installing node@20.0.0\\nmise Downloading node@20.0.0\\nmise Extracting node@20.0.0\\nmise node@20.0.0 installed\\n\\nlint check passed\\n2 warnings found", "", "", "6d69736520496e7374616c6c696e67206e6f64654032302e302e305c6e6d69736520446f776e6c6f6164696e67206e6f64654032302e302e305c6e6d6973652045787472616374696e67206e6f64654032302e302e305c6e6d697365206e6f64654032302e302e3020696e7374616c6c65645c6e5c6e6c696e7420636865636b207061737365645c6e32207761726e696e677320666f756e64"},
    {"^mise\\s+Extracting\\s", "mise Installing node@20.0.0\\nmise Downloading node@20.0.0\\nmise Extracting node@20.0.0\\nmise node@20.0.0 installed\\n\\nlint check passed\\n2 warnings found", "", "", "6d69736520496e7374616c6c696e67206e6f64654032302e302e305c6e6d69736520446f776e6c6f6164696e67206e6f64654032302e302e305c6e6d6973652045787472616374696e67206e6f64654032302e302e305c6e6d697365206e6f64654032302e302e3020696e7374616c6c65645c6e5c6e6c696e7420636865636b207061737365645c6e32207761726e696e677320666f756e64"},
    {"^mix\\s+compile(\\s|$)", "Compiling 3 files (.ex)\\nGenerated my_app app\\n", "", "", "436f6d70696c696e6720332066696c657320282e6578295c6e47656e657261746564206d795f617070206170705c6e"},
    {"^Compiling \\d+ file", "Compiling 3 files (.ex)\\nGenerated my_app app\\n", "(0,16)", "[0,16;]", "5b436f6d70696c696e6720332066696c655d7320282e6578295c6e47656e657261746564206d795f617070206170705c6e"},
    {"^Generated\\s", "Compiling 3 files (.ex)\\nGenerated my_app app\\n", "", "", "436f6d70696c696e6720332066696c657320282e6578295c6e47656e657261746564206d795f617070206170705c6e"},
    {"^mix\\s+format(\\s|$)", "lib/my_app.ex\\ntest/my_app_test.exs", "", "", "6c69622f6d795f6170702e65785c6e746573742f6d795f6170705f746573742e657873"},
    {"^(pnpm\\s+)?nx\\b", "ERROR: Cannot find module '@myapp/shared'\\n\\n   > NX   Running target build for project myapp\\n\\nFailed at step: build", "", "", "4552524f523a2043616e6e6f742066696e64206d6f64756c652027406d796170702f736861726564275c6e5c6e2020203e204e5820202052756e6e696e6720746172676574206275696c6420666f722070726f6a656374206d796170705c6e5c6e4661696c656420617420737465703a206275696c64"},
    {"^\\s*>\\s*NX\\s+Running target", "ERROR: Cannot find module '@myapp/shared'\\n\\n   > NX   Running target build for project myapp\\n\\nFailed at step: build", "", "", "4552524f523a2043616e6e6f742066696e64206d6f64756c652027406d796170702f736861726564275c6e5c6e2020203e204e5820202052756e6e696e6720746172676574206275696c6420666f722070726f6a656374206d796170705c6e5c6e4661696c656420617420737465703a206275696c64"},
    {"^\\s*>\\s*NX\\s+Nx read the output", "ERROR: Cannot find module '@myapp/shared'\\n\\n   > NX   Running target build for project myapp\\n\\nFailed at step: build", "", "", "4552524f523a2043616e6e6f742066696e64206d6f64756c652027406d796170702f736861726564275c6e5c6e2020203e204e5820202052756e6e696e6720746172676574206275696c6420666f722070726f6a656374206d796170705c6e5c6e4661696c656420617420737465703a206275696c64"},
    {"^\\s*>\\s*NX\\s+View logs", "ERROR: Cannot find module '@myapp/shared'\\n\\n   > NX   Running target build for project myapp\\n\\nFailed at step: build", "", "", "4552524f523a2043616e6e6f742066696e64206d6f64756c652027406d796170702f736861726564275c6e5c6e2020203e204e5820202052756e6e696e6720746172676574206275696c6420666f722070726f6a656374206d796170705c6e5c6e4661696c656420617420737465703a206275696c64"},
    {"^———————", "ERROR: Cannot find module '@myapp/shared'\\n\\n   > NX   Running target build for project myapp\\n\\nFailed at step: build", "", "", "4552524f523a2043616e6e6f742066696e64206d6f64756c652027406d796170702f736861726564275c6e5c6e2020203e204e5820202052756e6e696e6720746172676574206275696c6420666f722070726f6a656374206d796170705c6e5c6e4661696c656420617420737465703a206275696c64"},
    {"^—————————", "ERROR: Cannot find module '@myapp/shared'\\n\\n   > NX   Running target build for project myapp\\n\\nFailed at step: build", "", "", "4552524f523a2043616e6e6f742066696e64206d6f64756c652027406d796170702f736861726564275c6e5c6e2020203e204e5820202052756e6e696e6720746172676574206275696c6420666f722070726f6a656374206d796170705c6e5c6e4661696c656420617420737465703a206275696c64"},
    {"^\\s+Nx \\(powered by", "ERROR: Cannot find module '@myapp/shared'\\n\\n   > NX   Running target build for project myapp\\n\\nFailed at step: build", "", "", "4552524f523a2043616e6e6f742066696e64206d6f64756c652027406d796170702f736861726564275c6e5c6e2020203e204e5820202052756e6e696e6720746172676574206275696c6420666f722070726f6a656374206d796170705c6e5c6e4661696c656420617420737465703a206275696c64"},
    {"^ollama\\s+run\\b", "⠋ \\n⠙ \\n⠹ \\nHello! How can I help you today?", "", "", "e2a08b205c6ee2a099205c6ee2a0b9205c6e48656c6c6f2120486f772063616e20492068656c7020796f7520746f6461793f"},
    {"^pulumi\\s+stack(\\s+(ls|output|history|select|init|rm|rename|tag|unselect|change-secrets-provider)\\b|\\s*$)", "No stacks found in the current workspace.\\n", "", "", "4e6f20737461636b7320666f756e6420696e207468652063757272656e7420776f726b73706163652e5c6e"},
    {"^Please choose a stack", "No stacks found in the current workspace.\\n", "", "", "4e6f20737461636b7320666f756e6420696e207468652063757272656e7420776f726b73706163652e5c6e"},
    {"^More information at:", "No stacks found in the current workspace.\\n", "", "", "4e6f20737461636b7320666f756e6420696e207468652063757272656e7420776f726b73706163652e5c6e"},
    {"^Use `pulumi ", "No stacks found in the current workspace.\\n", "", "", "4e6f20737461636b7320666f756e6420696e207468652063757272656e7420776f726b73706163652e5c6e"},
    {"^Current stack outputs \\(0\\):", "No stacks found in the current workspace.\\n", "", "", "4e6f20737461636b7320666f756e6420696e207468652063757272656e7420776f726b73706163652e5c6e"},
    {"^\\s+No output values currently", "No stacks found in the current workspace.\\n", "", "", "4e6f20737461636b7320666f756e6420696e207468652063757272656e7420776f726b73706163652e5c6e"},
    {"^shopify\\s+theme\\s+(push|pull)(\\s|$|[;|&()<>])", "Uploading assets/app.css\\nDownloading assets/base.css\\n", "", "", "55706c6f6164696e67206173736574732f6170702e6373735c6e446f776e6c6f6164696e67206173736574732f626173652e6373735c6e"},
    {"^\\s*Uploading", "Uploading assets/app.css\\nDownloading assets/base.css\\n", "(0,9)", "[0,9;]", "5b55706c6f6164696e675d206173736574732f6170702e6373735c6e446f776e6c6f6164696e67206173736574732f626173652e6373735c6e"},
    {"^\\s*Downloading", "Uploading assets/app.css\\nDownloading assets/base.css\\n", "", "", "55706c6f6164696e67206173736574732f6170702e6373735c6e446f776e6c6f6164696e67206173736574732f626173652e6373735c6e"},
    {"^(mvn\\s+spring-boot:run|java\\s+-jar\\s+(?:\\S*[/\\\\])?[^/\\\\\\s]*(?i:spring)[^/\\\\\\s]*\\.jar|gradle\\s+.*bootRun)", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "", "", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031204552524f52204170706c69636174696f6e2072756e206661696c65645c6e4361757365642062793a206a6176612e6c616e672e4e756c6c506f696e746572457863657074696f6e"},
    {"Started\\s.*\\sin\\s", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "", "", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031204552524f52204170706c69636174696f6e2072756e206661696c65645c6e4361757365642062793a206a6176612e6c616e672e4e756c6c506f696e746572457863657074696f6e"},
    {"Tomcat started on port", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "", "", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031204552524f52204170706c69636174696f6e2072756e206661696c65645c6e4361757365642062793a206a6176612e6c616e672e4e756c6c506f696e746572457863657074696f6e"},
    {"ERROR", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "(79,84)", "[79,84;]", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031205b4552524f525d204170706c69636174696f6e2072756e206661696c65645c6e4361757365642062793a206a6176612e6c616e672e4e756c6c506f696e746572457863657074696f6e"},
    {"WARN", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "", "", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031204552524f52204170706c69636174696f6e2072756e206661696c65645c6e4361757365642062793a206a6176612e6c616e672e4e756c6c506f696e746572457863657074696f6e"},
    {"Exception", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "(141,150)", "[141,150;]", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031204552524f52204170706c69636174696f6e2072756e206661696c65645c6e4361757365642062793a206a6176612e6c616e672e4e756c6c506f696e7465725b457863657074696f6e5d"},
    {"Caused by:", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "(109,119)", "[109,119;]", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031204552524f52204170706c69636174696f6e2072756e206661696c65645c6e5b4361757365642062793a5d206a6176612e6c616e672e4e756c6c506f696e746572457863657074696f6e"},
    {"Application run failed", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "(85,107)", "[85,107;]", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031204552524f52205b4170706c69636174696f6e2072756e206661696c65645d5c6e4361757365642062793a206a6176612e6c616e672e4e756c6c506f696e746572457863657074696f6e"},
    {"BUILD\\s", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "", "", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031204552524f52204170706c69636174696f6e2072756e206661696c65645c6e4361757365642062793a206a6176612e6c616e672e4e756c6c506f696e746572457863657074696f6e"},
    {"Tests run:", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "", "", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031204552524f52204170706c69636174696f6e2072756e206661696c65645c6e4361757365642062793a206a6176612e6c616e672e4e756c6c506f696e746572457863657074696f6e"},
    {"FAILURE", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "", "", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031204552524f52204170706c69636174696f6e2072756e206661696c65645c6e4361757365642062793a206a6176612e6c616e672e4e756c6c506f696e746572457863657074696f6e"},
    {"listening on port", "  :: Spring Boot ::  (v3.2.0)\\n2024-01-01 INFO Initializing Spring\\n2024-01-01 ERROR Application run failed\\nCaused by: java.lang.NullPointerException", "", "", "20203a3a20537072696e6720426f6f74203a3a20202876332e322e30295c6e323032342d30312d303120494e464f20496e697469616c697a696e6720537072696e675c6e323032342d30312d3031204552524f52204170706c69636174696f6e2072756e206661696c65645c6e4361757365642062793a206a6176612e6c616e672e4e756c6c506f696e746572457863657074696f6e"},
    {"^task\\b", "task: [build] go build ./...\\n\\ntask: [test] go test ./...\\nok  myapp 0.5s\\n\\ntask: Task \\\"lint\\\" is up to date", "(0,4)", "[0,4;]", "5b7461736b5d3a205b6275696c645d20676f206275696c64202e2f2e2e2e5c6e5c6e7461736b3a205b746573745d20676f2074657374202e2f2e2e2e5c6e6f6b20206d7961707020302e35735c6e5c6e7461736b3a205461736b205c226c696e745c2220697320757020746f2064617465"},
    {"^terraform\\s+plan(\\s|$|[;|&()<>])", "Refreshing state... [id=vpc-abc]\\nNo changes. Your infrastructure matches the configuration.", "", "", "52656672657368696e672073746174652e2e2e205b69643d7670632d6162635d5c6e4e6f206368616e6765732e20596f757220696e667261737472756374757265206d6174636865732074686520636f6e66696775726174696f6e2e"},
    {"^Refreshing state", "Refreshing state... [id=vpc-abc]\\nNo changes. Your infrastructure matches the configuration.", "(0,16)", "[0,16;]", "5b52656672657368696e672073746174655d2e2e2e205b69643d7670632d6162635d5c6e4e6f206368616e6765732e20596f757220696e667261737472756374757265206d6174636865732074686520636f6e66696775726174696f6e2e"},
    {"^\\s*#.*unchanged", "Refreshing state... [id=vpc-abc]\\nNo changes. Your infrastructure matches the configuration.", "", "", "52656672657368696e672073746174652e2e2e205b69643d7670632d6162635d5c6e4e6f206368616e6765732e20596f757220696e667261737472756374757265206d6174636865732074686520636f6e66696775726174696f6e2e"},
    {"^Acquiring state lock", "Refreshing state... [id=vpc-abc]\\nNo changes. Your infrastructure matches the configuration.", "", "", "52656672657368696e672073746174652e2e2e205b69643d7670632d6162635d5c6e4e6f206368616e6765732e20596f757220696e667261737472756374757265206d6174636865732074686520636f6e66696775726174696f6e2e"},
    {"^Releasing state lock", "Refreshing state... [id=vpc-abc]\\nNo changes. Your infrastructure matches the configuration.", "", "", "52656672657368696e672073746174652e2e2e205b69643d7670632d6162635d5c6e4e6f206368616e6765732e20596f757220696e667261737472756374757265206d6174636865732074686520636f6e66696775726174696f6e2e"},
    {"^tofu\\s+fmt(\\s|$)", "main.tf\\nvariables.tf", "", "", "6d61696e2e74665c6e7661726961626c65732e7466"},
    {"^tofu\\s+plan(\\s|$)", "Refreshing state... [id=vpc-abc]\\nAcquiring state lock. This may take a few moments...\\nReleasing state lock. This may take a few moments...", "", "", "52656672657368696e672073746174652e2e2e205b69643d7670632d6162635d5c6e416371756972696e67207374617465206c6f636b2e2054686973206d61792074616b65206120666577206d6f6d656e74732e2e2e5c6e52656c656173696e67207374617465206c6f636b2e2054686973206d61792074616b65206120666577206d6f6d656e74732e2e2e"},
    {"^tofu\\s+validate(\\s|$)", "Success! The configuration is valid.", "", "", "53756363657373212054686520636f6e66696775726174696f6e2069732076616c69642e"},
    {"^turbo\\b", " cache hit, replaying logs abc123\\n cache miss, executing abc456\\n\\n3 packages in scope\\n\\n> myapp:build\\n\\nCompiled successfully.\\n\\nTasks:    2 successful, 2 total (1 cached)\\nDuration: 3.2s", "", "", "206361636865206869742c207265706c6179696e67206c6f6773206162633132335c6e206361636865206d6973732c20657865637574696e67206162633435365c6e5c6e33207061636b6167657320696e2073636f70655c6e5c6e3e206d796170703a6275696c645c6e5c6e436f6d70696c6564207375636365737366756c6c792e5c6e5c6e5461736b733a2020202032207375636365737366756c2c203220746f74616c20283120636163686564295c6e4475726174696f6e3a20332e3273"},
    {"^\\s*cache (hit|miss|bypass)", " cache hit, replaying logs abc123\\n cache miss, executing abc456\\n\\n3 packages in scope\\n\\n> myapp:build\\n\\nCompiled successfully.\\n\\nTasks:    2 successful, 2 total (1 cached)\\nDuration: 3.2s", "(0,10)", "[0,10;7,10;]", "5b206361636865206869745d2c207265706c6179696e67206c6f6773206162633132335c6e206361636865206d6973732c20657865637574696e67206162633435365c6e5c6e33207061636b6167657320696e2073636f70655c6e5c6e3e206d796170703a6275696c645c6e5c6e436f6d70696c6564207375636365737366756c6c792e5c6e5c6e5461736b733a2020202032207375636365737366756c2c203220746f74616c20283120636163686564295c6e4475726174696f6e3a20332e3273"},
    {"^\\s*\\d+ packages in scope", " cache hit, replaying logs abc123\\n cache miss, executing abc456\\n\\n3 packages in scope\\n\\n> myapp:build\\n\\nCompiled successfully.\\n\\nTasks:    2 successful, 2 total (1 cached)\\nDuration: 3.2s", "", "", "206361636865206869742c207265706c6179696e67206c6f6773206162633132335c6e206361636865206d6973732c20657865637574696e67206162633435365c6e5c6e33207061636b6167657320696e2073636f70655c6e5c6e3e206d796170703a6275696c645c6e5c6e436f6d70696c6564207375636365737366756c6c792e5c6e5c6e5461736b733a2020202032207375636365737366756c2c203220746f74616c20283120636163686564295c6e4475726174696f6e3a20332e3273"},
    {"^\\s*Tasks:\\s+\\d+", " cache hit, replaying logs abc123\\n cache miss, executing abc456\\n\\n3 packages in scope\\n\\n> myapp:build\\n\\nCompiled successfully.\\n\\nTasks:    2 successful, 2 total (1 cached)\\nDuration: 3.2s", "", "", "206361636865206869742c207265706c6179696e67206c6f6773206162633132335c6e206361636865206d6973732c20657865637574696e67206162633435365c6e5c6e33207061636b6167657320696e2073636f70655c6e5c6e3e206d796170703a6275696c645c6e5c6e436f6d70696c6564207375636365737366756c6c792e5c6e5c6e5461736b733a2020202032207375636365737366756c2c203220746f74616c20283120636163686564295c6e4475726174696f6e3a20332e3273"},
    {"^\\s*Duration:\\s+", " cache hit, replaying logs abc123\\n cache miss, executing abc456\\n\\n3 packages in scope\\n\\n> myapp:build\\n\\nCompiled successfully.\\n\\nTasks:    2 successful, 2 total (1 cached)\\nDuration: 3.2s", "", "", "206361636865206869742c207265706c6179696e67206c6f6773206162633132335c6e206361636865206d6973732c20657865637574696e67206162633435365c6e5c6e33207061636b6167657320696e2073636f70655c6e5c6e3e206d796170703a6275696c645c6e5c6e436f6d70696c6564207375636365737366756c6c792e5c6e5c6e5461736b733a2020202032207375636365737366756c2c203220746f74616c20283120636163686564295c6e4475726174696f6e3a20332e3273"},
    {"^\\s*Remote caching (enabled|disabled)", " cache hit, replaying logs abc123\\n cache miss, executing abc456\\n\\n3 packages in scope\\n\\n> myapp:build\\n\\nCompiled successfully.\\n\\nTasks:    2 successful, 2 total (1 cached)\\nDuration: 3.2s", "", "", "206361636865206869742c207265706c6179696e67206c6f6773206162633132335c6e206361636865206d6973732c20657865637574696e67206162633435365c6e5c6e33207061636b6167657320696e2073636f70655c6e5c6e3e206d796170703a6275696c645c6e5c6e436f6d70696c6564207375636365737366756c6c792e5c6e5c6e5461736b733a2020202032207375636365737366756c2c203220746f74616c20283120636163686564295c6e4475726174696f6e3a20332e3273"},
    {"^yadm\\b", "On branch main\\nYour branch is up to date with 'origin/main'.\\n\\n  (use \\\"yadm add\\\" to update what will be committed)\\n\\nChanges not staged for commit:\\n  modified:   .bashrc", "", "", "4f6e206272616e6368206d61696e5c6e596f7572206272616e636820697320757020746f2064617465207769746820276f726967696e2f6d61696e272e5c6e5c6e202028757365205c227961646d206164645c2220746f2075706461746520776861742077696c6c20626520636f6d6d6974746564295c6e5c6e4368616e676573206e6f742073746167656420666f7220636f6d6d69743a5c6e20206d6f6469666965643a2020202e626173687263"},
    {"^\\s*\\(use \"git ", "On branch main\\nYour branch is up to date with 'origin/main'.\\n\\n  (use \\\"yadm add\\\" to update what will be committed)\\n\\nChanges not staged for commit:\\n  modified:   .bashrc", "", "", "4f6e206272616e6368206d61696e5c6e596f7572206272616e636820697320757020746f2064617465207769746820276f726967696e2f6d61696e272e5c6e5c6e202028757365205c227961646d206164645c2220746f2075706461746520776861742077696c6c20626520636f6d6d6974746564295c6e5c6e4368616e676573206e6f742073746167656420666f7220636f6d6d69743a5c6e20206d6f6469666965643a2020202e626173687263"},
    {"^\\s*\\(use \"yadm ", "On branch main\\nYour branch is up to date with 'origin/main'.\\n\\n  (use \\\"yadm add\\\" to update what will be committed)\\n\\nChanges not staged for commit:\\n  modified:   .bashrc", "", "", "4f6e206272616e6368206d61696e5c6e596f7572206272616e636820697320757020746f2064617465207769746820276f726967696e2f6d61696e272e5c6e5c6e202028757365205c227961646d206164645c2220746f2075706461746520776861742077696c6c20626520636f6d6d6974746564295c6e5c6e4368616e676573206e6f742073746167656420666f7220636f6d6d69743a5c6e20206d6f6469666965643a2020202e626173687263"},
};

TEST(Regex, EveryRtkPatternCompiles) {
  ASSERT_GT(sizeof(kRtkPatterns) / sizeof(kRtkPatterns[0]), 400u);
  for (const char* pattern : kRtkPatterns) {
    auto r = rtk::Regex::new_(pattern);
    EXPECT_TRUE(r.is_ok()) << "pattern: " << pattern
                           << "\nerror: " << (r.is_err() ? r.error().to_string() : "");
  }
  // bytes mode shares the translation, so the same list must compile there.
  for (const char* pattern : kRtkPatterns) {
    EXPECT_TRUE(rtk::Regex::new_bytes(pattern).is_ok()) << "pattern: " << pattern;
  }
  EXPECT_GT(sizeof(kRows) / sizeof(kRows[0]), 60u);
}

// ---- generated: find/captures/replace over realistic inputs ------------------

// Each row is a pattern rtk uses, a haystack from that pattern's own test
// module, and the find_iter spans, captures_iter groups and
// replace_all("[$0]") the regex crate returned for them. The replacement is
// hex because its bytes may be any UTF-8.
TEST(Regex, RtkPatternsMatchRust) {
  for (const Row& row : kRows) {
    rtk::Regex re(row.pattern);
    std::string hay = row.haystack;
    EXPECT_EQ(spans(re.find_iter(hay)), row.find_iter) << "find_iter, pattern: " << row.pattern;
    EXPECT_EQ(all_groups(re.captures_iter(hay)), row.caps_iter) << "caps_iter, pattern: " << row.pattern;
    EXPECT_EQ(hex_of(re.replace_all(hay, "[$0]")), row.replace_all)
        << "replace_all, pattern: " << row.pattern;
  }
}
