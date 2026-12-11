// The `regex` crate's API and semantics over PCRE2.
//
//   Rust                                         C++
//   static RE: LazyLock<Regex> = ..new(r"..")    static const rtk::Regex& re() { static const rtk::Regex r(R"(..)"); return r; }
//   Regex::new(p)  (fallible)                    rtk::Regex::new_(p)  -> rtk::Result<rtk::Regex>
//   Regex::new(p).unwrap()                       rtk::Regex(p)        (panics on a bad pattern)
//   re.is_match(s)                               re.is_match(s)
//   re.find(s) -> Option<Match>                  re.find(s) -> std::optional<rtk::Match>
//   m.as_str() / m.start() / m.end()             m.as_str() / m.start() / m.end()
//   re.captures(s) -> Option<Captures>           re.captures(s) -> std::optional<rtk::Captures>
//   caps.get(i) / caps.name("n")                 caps.get(i) / caps.name("n")  -> std::optional<Match>
//   &caps[1] / &caps["n"]                        caps[1] / caps["n"]           (panics when absent)
//   re.find_iter(s) / re.captures_iter(s)        re.find_iter(s) / re.captures_iter(s)  -> std::vector
//   re.replace_all(s, "$1") / re.replace(..)     re.replace_all(s, "$1") / re.replace(s, ..)  -> std::string
//   re.replace_all(s, |c: &Captures| ..)         re.replace_all_fn(s, [](const Captures& c){ return std::string(..); })
//   re.replace_all(s, NoExpand(t))               re.replace_all_literal(s, t)
//   re.split(s) / re.splitn(s, n)                re.split(s) / re.splitn(s, n)   -> std::vector<std::string_view>
//   RegexSet::new([..]) / set.matches(s)         rtk::RegexSet(..) / set.matches(s) -> std::vector<size_t> (ascending)
//   regex::escape(s)                             rtk::regex_escape(s)
//   regex::bytes::Regex                          rtk::Regex (std::string holds bytes; compiled without UTF mode)
//
// Semantics are the regex crate's, which PCRE2 reproduces under these options:
//   * Unicode: UTF + UCP, so \d \w \s \b and case folding are Unicode-aware, as in Rust.
//   * `$` matches only at the very end (DOLLAR_ENDONLY) unless (?m) is set; Rust's
//     `$` does not match before a final "\n".
//   * Leftmost-first alternation (both engines).
//   * Iteration over matches (find_iter, captures_iter, replace_all, split)
//     follows Rust: after an empty match the search resumes one char later, and an
//     empty match directly after the previous match's end is skipped.
//   * Replacement strings use Rust's syntax: `$1`, `${1}`, `$name`, `${name}`, `$$`;
//     `$name` takes the longest run of [_0-9A-Za-z] as the name, and an unknown
//     group expands to "".
//   * Patterns are checked for Rust syntax PCRE2 does not have (class set
//     operations `&&`, `--`, `~~`); a pattern using them fails to compile rather than
//     matching differently.
#pragma once

#include "compat/result.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk {

/// regex::Match: a span of the searched text (which must outlive it).
class Match {
 public:
  Match(std::string_view haystack, size_t start, size_t end) : h_(haystack), s_(start), e_(end) {}
  size_t start() const { return s_; }
  size_t end() const { return e_; }
  std::pair<size_t, size_t> range() const { return {s_, e_}; }
  std::string_view as_str() const { return h_.substr(s_, e_ - s_); }
  size_t len() const { return e_ - s_; }
  bool is_empty() const { return e_ == s_; }

 private:
  std::string_view h_;
  size_t s_, e_;
};

class Regex;

/// regex::Captures.
class Captures {
 public:
  /// Group i, or nullopt when it did not participate.
  std::optional<Match> get(size_t i) const;
  /// Named group, or nullopt when it did not participate or does not exist.
  std::optional<Match> name(std::string_view n) const;
  /// `&caps[i]` / `&caps["n"]`: panics when the group did not participate.
  std::string_view operator[](size_t i) const;
  std::string_view operator[](std::string_view n) const;
  /// Number of groups including group 0 (`caps.len()`).
  size_t len() const { return spans_.size(); }
  /// Expand a Rust replacement template against these captures (`caps.expand`).
  std::string expand(std::string_view replacement) const;

 private:
  friend class Regex;
  std::string_view h_;
  std::vector<std::optional<std::pair<size_t, size_t>>> spans_;
  std::shared_ptr<const std::vector<std::pair<std::string, size_t>>> names_;
};

class Regex {
 public:
  /// Compile, panicking on an invalid pattern (`Regex::new(p).unwrap()`).
  explicit Regex(std::string_view pattern);
  /// Fallible compile (`Regex::new(p)`); the error message is PCRE2's.
  static Result<Regex> new_(std::string_view pattern);
  /// regex::bytes::Regex: matches arbitrary bytes, no UTF validity required.
  static Result<Regex> new_bytes(std::string_view pattern);

  Regex(const Regex&) = default;
  Regex(Regex&&) noexcept = default;
  Regex& operator=(const Regex&) = default;
  Regex& operator=(Regex&&) noexcept = default;
  ~Regex();

  const std::string& as_str() const { return pattern_; }
  /// Number of groups including group 0 (`captures_len`).
  size_t captures_len() const;

  bool is_match(std::string_view s) const;
  std::optional<Match> find(std::string_view s) const;
  /// `find_at(s, start)`: search from byte offset `start`, with look-behind context.
  std::optional<Match> find_at(std::string_view s, size_t start) const;
  std::vector<Match> find_iter(std::string_view s) const;
  std::optional<Captures> captures(std::string_view s) const;
  std::vector<Captures> captures_iter(std::string_view s) const;

  std::string replace(std::string_view s, std::string_view rep) const;
  std::string replace_all(std::string_view s, std::string_view rep) const;
  std::string replacen(std::string_view s, size_t limit, std::string_view rep) const;  // limit 0 = all
  std::string replace_all_fn(std::string_view s, const std::function<std::string(const Captures&)>& f) const;
  std::string replace_fn(std::string_view s, const std::function<std::string(const Captures&)>& f) const;
  std::string replace_all_literal(std::string_view s, std::string_view rep) const;

  std::vector<std::string_view> split(std::string_view s) const;
  std::vector<std::string_view> splitn(std::string_view s, size_t limit) const;

 private:
  Regex() = default;
  struct Impl;
  std::shared_ptr<const Impl> impl_;
  std::string pattern_;
  friend class RegexSet;
};

/// regex::RegexSet.
class RegexSet {
 public:
  explicit RegexSet(const std::vector<std::string>& patterns);  // panics on a bad pattern
  static Result<RegexSet> new_(const std::vector<std::string>& patterns);
  bool is_match(std::string_view s) const;
  /// Indices of every pattern that matches, ascending (`set.matches(s).into_iter()`).
  std::vector<size_t> matches(std::string_view s) const;
  size_t len() const { return regexes_.size(); }
  const std::vector<std::string>& patterns() const { return patterns_; }

 private:
  RegexSet() = default;
  std::vector<Regex> regexes_;
  std::vector<std::string> patterns_;
};

/// regex::escape
std::string regex_escape(std::string_view s);

}  // namespace rtk
