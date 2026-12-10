// Frozen copy of core/arg_tokenizer as it stood before `Dialect` became a struct of axes, kept
// as the reference oracle for the differential test. Never edit to match new behaviour: a diff
// against it is the only proof that `Posix` and `Msbuild` still tokenize identically.
//
// Translation of src/core/arg_tokenizer/frozen.rs. It is test support, not part of the library:
// the Rust module is `#[cfg(test)] mod frozen`, and this header/.cpp live under test/support so
// the glob in cpp/CMakeLists.txt compiles them into the test binary only.
#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::test::arg_tokenizer_frozen {

enum class TokenKind {
  DashDash,
  Long,
  Positional,
  Short,
};

struct Token {
  TokenKind kind = TokenKind::Positional;
  std::string_view text;
  std::optional<std::string_view> attached;
  std::optional<size_t> linked;
  size_t source_index = 0;
  bool double_dash = false;
  bool slash = false;

  bool operator==(const Token&) const = default;

  std::optional<std::string_view> value(std::span<const Token> tokens) const;
  bool is_free_positional() const;
};

bool is_digit_run(std::string_view text);

enum class Dialect {
  Msbuild,
  Posix,
};

/// `enum Attachment { AttachedOnly, AttachedOrSeparate { solo_only } }`: a tag and, for the
/// second variant, its field. Rust's `Attachment::AttachedOnly` / `Attachment::AttachedOrSeparate
/// { solo_only }` are the two `static` constructors below.
struct Attachment {
  bool attached_only = false;
  bool solo_only = false;  // meaningful only when `attached_only` is false

  bool operator==(const Attachment&) const = default;

  static constexpr Attachment AttachedOnly() { return Attachment{true, false}; }
  static constexpr Attachment AttachedOrSeparate(bool solo_only) {
    return Attachment{false, solo_only};
  }
};

struct ValueSpec {
  Attachment attachment;
  bool claims_dash_dash = false;

  bool operator==(const ValueSpec&) const = default;

  static constexpr ValueSpec value() {
    return ValueSpec{Attachment::AttachedOrSeparate(false), false};
  }
  static constexpr ValueSpec attached_only() {
    return ValueSpec{Attachment::AttachedOnly(), false};
  }
  static constexpr ValueSpec solo_only() {
    return ValueSpec{Attachment::AttachedOrSeparate(true), false};
  }
  constexpr ValueSpec claiming_dash_dash() const { return ValueSpec{attachment, true}; }
};

/// The takes-value callback, Rust's `&dyn Fn(TokenKind, &str) -> Option<ValueSpec>`.
using TakesValue = std::function<std::optional<ValueSpec>(TokenKind, std::string_view)>;

/// The bodies every overload below shares.
std::vector<Token> tokenize_slice(std::span<const std::string_view> args);
std::vector<Token> tokenize_grammar_slice(std::span<const std::string_view> args,
                                          const TakesValue& takes_value, Dialect dialect);

/// `frozen::tokenize(args)`, `T: AsRef<str>`.
template <typename T>
std::vector<Token> tokenize(const std::vector<T>& args) {
  std::vector<std::string_view> views;
  views.reserve(args.size());
  for (const auto& arg : args) views.emplace_back(arg);
  return tokenize_slice(views);
}

/// `frozen::tokenize_grammar(args, takes_value, dialect)`, `T: AsRef<str>`.
template <typename T>
std::vector<Token> tokenize_grammar(const std::vector<T>& args, const TakesValue& takes_value,
                                    Dialect dialect) {
  std::vector<std::string_view> views;
  views.reserve(args.size());
  for (const auto& arg : args) views.emplace_back(arg);
  return tokenize_grammar_slice(views, takes_value, dialect);
}

std::optional<size_t> dashdash_index(std::span<const Token> tokens);

std::span<const Token> before_dashdash(std::span<const Token> tokens);

size_t injection_point(std::span<const Token> tokens, size_t args_len);

bool has_dashdash(std::span<const Token> tokens);

bool has_flag(std::span<const Token> tokens, Dialect dialect, std::string_view name);

bool has_double_dash_flag(std::span<const Token> tokens, Dialect dialect,
                          std::string_view name);

std::optional<std::string_view> double_dash_flag_value(std::span<const Token> tokens,
                                                       Dialect dialect, std::string_view name);

std::vector<std::string_view> double_dash_flag_values(std::span<const Token> tokens,
                                                      Dialect dialect, std::string_view name);

}  // namespace rtk::test::arg_tokenizer_frozen
