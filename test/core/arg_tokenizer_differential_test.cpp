// Exhaustive differential test: every arg vector up to four tokens drawn from an alphabet that
// covers each construct the scanner branches on, tokenized by both the current scanner and the
// frozen snapshot, compared token for token.
//
// Presets are the unit of guarantee, so this only covers `Posix` and `Msbuild` — the two that
// existed before the axes and therefore the two that must not have moved.
//
// Translation of src/core/arg_tokenizer/differential.rs. Rust's `Box::leak` has no C++ analogue:
// the grammars this test builds live in `static` vectors of `Flag`, and the `FlagTable` spans
// point into them, so every grammar outlives the tokens it reads.
#include <gtest/gtest.h>

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "support/arg_tokenizer_frozen.hpp"

namespace {

namespace arg = rtk::core::arg_tokenizer;
namespace frozen = rtk::test::arg_tokenizer_frozen;

using arg::Abbreviation;
using arg::Attachment;
using arg::Dialect;
using arg::Flag;
using arg::FlagTable;
using arg::Grammar;
using arg::SingleDash;
using arg::Token;
using arg::TokenKind;
using arg::ValueSpec;

/// `{:?}` of a `&[String]`, as the Rust assertion messages print `{args:?}`.
std::string debug_args(const std::vector<std::string>& args) {
  std::string out = "[";
  for (size_t index = 0; index < args.size(); index++) {
    if (index != 0) out += ", ";
    out += rtk::str::debug(args[index]);
  }
  out += "]";
  return out;
}

/// Names the lookup helpers are queried for, spanning both cases of a name in [`ALPHABET`] —
/// the only way the [`arg::NameCase`] axis is observable.
const std::string_view LOOKUP_NAMES[] = {"grep", "GREP", "logger", "Logger",
                                         "bl",   "BL",   "file",   "n"};

/// Every construct `tokenize_scan` branches on, plus the shapes that have historically broken
/// one: a digit run, a bare `-`, an empty arg, a `/`-prefixed path against a `/`-prefixed
/// switch, and multi-byte chars in both a cluster and a long name.
const std::string_view ALPHABET[] = {
    "",
    "-",
    "--",
    "-n",
    "-rn",
    "-A3",
    "-20",
    "-M",
    "-file",
    "--grep",
    "--grep=x",
    "--logger:trx",
    "/bl:out.binlog",
    "/tmp/results",
    "-é",
    "--café=ü",
    "file.txt",
};

constexpr size_t MAX_LEN = 4;

/// The three grammars worth crossing with every vector: nothing takes a value (what `tokenize`
/// does), a mixed table exercising each [`Attachment`] and `claims_dash_dash`, and everything
/// takes a value (maximum consumption, so every linking path fires).
std::array<std::optional<ValueSpec>, 3> specs(std::string_view name) {
  std::optional<ValueSpec> mixed;
  if (name == "M" || name == "café") {
    mixed = ValueSpec::attached_only();
  } else if (name == "n" || name == "A") {
    mixed = ValueSpec::solo_only();
  } else if (name == "grep" || name == "logger") {
    mixed = ValueSpec::value().claiming_dash_dash();
  } else if (name == "file" || name == "bl" || name == "r" || name == "é") {
    mixed = ValueSpec::value();
  }
  return {std::nullopt, mixed, ValueSpec::value()};
}

/// One `specs` spec as its `Attachment::whole_argument()` form.
ValueSpec whole(ValueSpec spec) {
  return ValueSpec{spec.attachment.whole_argument(), spec.claims_dash_dash};
}

/// The storage one leaked grammar would have: a `Flag` list and a one-table `FlagTable` list.
/// Rust's `Box::leak` hands out `'static` slices; here they live for the whole test binary.
struct GrammarStorage {
  std::vector<Flag> flag_storage;
  std::vector<FlagTable> tables;
  /// One name list per atomic flag, in declaration order (Rust leaks one `Vec<&str>` each).
  std::vector<std::vector<std::string_view>> atomic_names;
};

/// The three grammars of [`specs`], as `dialect` reads them. A grammar declares named flags
/// rather than answering for any name, so this declares every flag name the alphabet can
/// produce under `dialect` — found by tokenizing it with no grammar at all — each with the spec
/// [`specs`] gives it. A getopt dialect gets getopt flags of the kind the name appeared as, an
/// atomic one atomic flags; a spelling that is always the whole argument takes the spec without
/// `solo_only`, as the scanner reads it anyway.
std::array<Grammar, 3> grammars(Dialect dialect, std::vector<GrammarStorage>& storage) {
  const Grammar bare = Grammar::new_(dialect, {});
  std::vector<std::pair<TokenKind, std::string_view>> names;
  for (const std::string_view& arg : ALPHABET) {
    for (const Token& token : arg::tokenize_grammar(std::span<const std::string_view>(&arg, 1),
                                                   bare)) {
      if ((token.kind == TokenKind::Short || token.kind == TokenKind::Long)) {
        const std::pair<TokenKind, std::string_view> entry{token.kind, token.text};
        bool seen = false;
        for (const auto& known : names) {
          if (known == entry) seen = true;
        }
        if (!seen) names.push_back(entry);
      }
    }
  }

  std::array<Grammar, 3> out = {bare, bare, bare};
  for (size_t index = 0; index < 3; index++) {
    GrammarStorage store;
    // `atomic_names` must not reallocate after the spans below point into it.
    store.atomic_names.reserve(names.size());
    for (const auto& [kind, name] : names) {
      const std::optional<ValueSpec> spec = specs(name)[index];
      if (!spec) continue;
      const ValueSpec whole_spec = whole(*spec);
      if (dialect.single_dash == SingleDash::Cluster) {
        if (kind == TokenKind::Short) {
          store.flag_storage.push_back(Flag::short_(name).takes(*spec));
        } else {
          store.flag_storage.push_back(Flag::long_(name).takes(whole_spec));
        }
      } else {
        store.atomic_names.push_back(std::vector<std::string_view>{name});
        store.flag_storage.push_back(
            Flag::atomic(store.atomic_names.back()).takes(whole_spec));
      }
    }
    storage.push_back(std::move(store));
    GrammarStorage& kept = storage.back();
    kept.tables.push_back(FlagTable(kept.flag_storage));
    out[index] = Grammar::new_(dialect, kept.tables);
  }
  return out;
}

frozen::ValueSpec frozen_spec(ValueSpec spec) {
  frozen::ValueSpec out;
  if (spec.attachment == Attachment::AttachedOnly{}) {
    out.attachment = frozen::Attachment::AttachedOnly();
  } else {
    const auto& separate = std::get<Attachment::AttachedOrSeparate>(spec.attachment.value);
    out.attachment = frozen::Attachment::AttachedOrSeparate(separate.solo_only);
  }
  out.claims_dash_dash = spec.claims_dash_dash;
  return out;
}

bool same(const Token& now, const frozen::Token& old) {
  TokenKind kind = TokenKind::DashDash;
  switch (old.kind) {
    case frozen::TokenKind::DashDash:
      kind = TokenKind::DashDash;
      break;
    case frozen::TokenKind::Long:
      kind = TokenKind::Long;
      break;
    case frozen::TokenKind::Positional:
      kind = TokenKind::Positional;
      break;
    case frozen::TokenKind::Short:
      kind = TokenKind::Short;
      break;
  }
  return now.kind == kind && now.text == old.text && now.attached == old.attached &&
         now.linked == old.linked && now.source_index == old.source_index &&
         now.double_dash == old.double_dash && now.slash == old.slash;
}

/// Calls `body` once per arg vector of length 1..=[`MAX_LEN`] over [`ALPHABET`], and returns how
/// many there were.
size_t for_each_vector(const std::function<void(const std::vector<std::string>&)>& body) {
  const size_t alphabet = sizeof(ALPHABET) / sizeof(ALPHABET[0]);
  size_t count = 0;
  std::vector<std::string> vector;
  vector.reserve(MAX_LEN);
  for (size_t len = 1; len <= MAX_LEN; len++) {
    std::vector<size_t> indices(len, 0);
    while (true) {
      vector.clear();
      for (const size_t index : indices) vector.emplace_back(ALPHABET[index]);
      body(vector);
      count += 1;

      size_t position = len;
      while (position > 0) {
        position -= 1;
        indices[position] += 1;
        if (indices[position] < alphabet) break;
        indices[position] = 0;
        if (position == 0) break;
      }
      bool all_zero = true;
      for (const size_t index : indices) {
        if (index != 0) all_zero = false;
      }
      if (all_zero) break;
    }
  }
  return count;
}

/// A Rust `assert_eq!`/`assert!` failure inside `for_each_vector`: it panics, aborting the whole
/// test at the first vector that differs. A googletest `ASSERT_*` inside the scan callback would
/// merely return from the callback and keep scanning, so the mismatch is thrown instead and the
/// test body turns it into one failure.
struct Mismatch {
  std::string message;
};

[[noreturn]] void differ(std::string message) { throw Mismatch{std::move(message)}; }

size_t assert_identical(Dialect dialect, frozen::Dialect frozen_dialect) {
  std::vector<GrammarStorage> storage;
  const std::array<Grammar, 3> grammars_ = grammars(dialect, storage);
  return for_each_vector([&](const std::vector<std::string>& args) {
    for (size_t index = 0; index < grammars_.size(); index++) {
      const Grammar& grammar = grammars_[index];
      const std::vector<Token> now = arg::tokenize_grammar(args, grammar);
      const std::vector<frozen::Token> old = frozen::tokenize_grammar(
          args,
          [&](frozen::TokenKind, std::string_view name) -> std::optional<frozen::ValueSpec> {
            const std::optional<ValueSpec> spec = specs(name)[index];
            if (!spec) return std::nullopt;
            return frozen_spec(*spec);
          },
          frozen_dialect);
      if (now.size() != old.size()) {
        differ(fmt::format("token count differs for {} (grammar {})", debug_args(args), index));
      }
      for (size_t i = 0; i < now.size(); i++) {
        if (!same(now[i], old[i])) {
          differ(fmt::format("token differs for {} (grammar {})", debug_args(args), index));
        }
      }

      for (const std::string_view name : LOOKUP_NAMES) {
        if (arg::has_flag(now, grammar, name) != frozen::has_flag(old, frozen_dialect, name)) {
          differ(fmt::format("has_flag({}) differs for {} (grammar {})", name,
                             debug_args(args), index));
        }
        if (arg::has_double_dash_flag(now, grammar, name) !=
            frozen::has_double_dash_flag(old, frozen_dialect, name)) {
          differ(fmt::format("has_double_dash_flag({}) differs for {} (grammar {})", name,
                             debug_args(args), index));
        }
        if (arg::double_dash_flag_value(now, grammar, name) !=
            frozen::double_dash_flag_value(old, frozen_dialect, name)) {
          differ(fmt::format("double_dash_flag_value({}) differs for {} (grammar {})", name,
                             debug_args(args), index));
        }
      }
    }
  });
}

/// Runs `body`, reporting a [`Mismatch`] as the test's failure (what a Rust `panic` in a
/// `#[test]` becomes).
void expect_no_mismatch(const std::function<void()>& body) {
  try {
    body();
  } catch (const Mismatch& mismatch) {
    ADD_FAILURE() << mismatch.message;
  }
}

}  // namespace

TEST(arg_tokenizer_differential, posix_preset_is_token_for_token_identical_to_the_frozen_dialect) {
  size_t vectors = 0;
  expect_no_mismatch([&] { vectors = assert_identical(Dialect::Posix, frozen::Dialect::Posix); });
  EXPECT_EQ(vectors, 88740u);
}

TEST(arg_tokenizer_differential, msbuild_preset_is_token_for_token_identical_to_the_frozen_dialect) {
  size_t vectors = 0;
  expect_no_mismatch(
      [&] { vectors = assert_identical(Dialect::Msbuild, frozen::Dialect::Msbuild); });
  EXPECT_EQ(vectors, 88740u);
}

TEST(arg_tokenizer_differential, tokenize_is_identical_to_the_frozen_structural_entry_point) {
  expect_no_mismatch([] {
    for_each_vector([](const std::vector<std::string>& args) {
      const std::vector<Token> now = arg::tokenize(args);
      const std::vector<frozen::Token> old = frozen::tokenize(args);
      if (now.size() != old.size()) {
        differ(fmt::format("token count differs for {}", debug_args(args)));
      }
      for (size_t i = 0; i < now.size(); i++) {
        if (!same(now[i], old[i])) {
          differ(fmt::format("token differs for {}", debug_args(args)));
        }
      }
    });
  });
}
