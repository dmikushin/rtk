// Translation of src/core/arg_tokenizer.rs. The header (arg_tokenizer.hpp) holds the
// declarations, the `constexpr` grammar tables and every function a template calls; this file
// holds the rest, in the Rust file's order.
//
// `std::fmt::Debug` has no C++ equivalent, so the places Rust derives it (`Token`, `Flag`,
// `Dialect`, `TokenKind`, `Declared`) spell the printed form out in the `..._debug` helpers
// below, byte for byte as the derive renders it: the assertion messages of this module's tests
// and of `assert_takes_value_table` print them.
#include "core/arg_tokenizer.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "compat/result.hpp"
#include "compat/str.hpp"

namespace rtk::core::arg_tokenizer {

namespace {

// ---- `{:?}` of the types Rust derives `Debug` on --------------------------------
//
// Rust declares these impls after the types they print; C++ needs them before the first use.

/// `{:?}` of an `Option<&str>`: `Some("x")` / `None`.
std::string debug_optional_str(const std::optional<std::string_view>& value) {
  if (!value) return "None";
  return "Some(" + rtk::str::debug(*value) + ")";
}

/// `{:?}` of an `Option<usize>`: `Some(1)` / `None`.
std::string debug_optional_index(const std::optional<size_t>& value) {
  if (!value) return "None";
  return fmt::format("Some({})", *value);
}

/// `{:?}` of `Attachment`.
std::string debug_attachment(const Attachment& attachment) {
  if (const auto* separate =
          std::get_if<Attachment::AttachedOrSeparate>(&attachment.value)) {
    return fmt::format("AttachedOrSeparate {{ solo_only: {} }}", separate->solo_only);
  }
  return "AttachedOnly";
}

/// `{:?}` of `ValueSpec`.
std::string debug_value_spec(const ValueSpec& spec) {
  return fmt::format("ValueSpec {{ attachment: {}, claims_dash_dash: {} }}",
                     debug_attachment(spec.attachment), spec.claims_dash_dash);
}

/// `{:?}` of `Option<ValueSpec>`.
std::string debug_optional_value_spec(const std::optional<ValueSpec>& value) {
  if (!value) return "None";
  return "Some(" + debug_value_spec(*value) + ")";
}

/// `{:?}` of `detail::Spelling`: `Getopt { short: Some("n"), long: None }` /
/// `Atomic(["c", "configuration"])`.
std::string debug_spelling(const detail::Spelling& spelling) {
  if (const auto* getopt =
          std::get_if<detail::Spelling::Getopt>(&spelling.value)) {
    return fmt::format("Getopt {{ short: {}, long: {} }}", debug_optional_str(getopt->short_),
                       debug_optional_str(getopt->long_));
  }
  const auto& atomic = std::get<detail::Spelling::Atomic>(spelling.value);
  std::string names = "[";
  for (size_t index = 0; index < atomic.names.size(); index++) {
    if (index != 0) names += ", ";
    names += rtk::str::debug(atomic.names[index]);
  }
  names += "]";
  return "Atomic(" + names + ")";
}

/// `{:?}` of `SingleDash`.
std::string debug_single_dash(SingleDash value) {
  switch (value) {
    case SingleDash::Cluster:
      return "Cluster";
    case SingleDash::Atomic:
      return "Atomic";
    case SingleDash::AtomicAliasingLong:
      return "AtomicAliasingLong";
  }
  return "";
}

/// `{:?}` of `Attach`.
std::string debug_attach(Attach value) {
  switch (value) {
    case Attach::Equals:
      return "Equals";
    case Attach::EqualsOrColon:
      return "EqualsOrColon";
  }
  return "";
}

/// `{:?}` of `DashDashRole`.
std::string debug_dash_dash_role(DashDashRole value) {
  switch (value) {
    case DashDashRole::EndsOptions:
      return "EndsOptions";
    case DashDashRole::Forwards:
      return "Forwards";
    case DashDashRole::EndsGlobalOptions:
      return "EndsGlobalOptions";
  }
  return "";
}

/// `{:?}` of `NameCase`.
std::string debug_name_case(NameCase value) {
  switch (value) {
    case NameCase::Sensitive:
      return "Sensitive";
    case NameCase::Folded:
      return "Folded";
  }
  return "";
}

/// `{:?}` of `Abbreviation`.
std::string debug_abbreviation(Abbreviation value) {
  switch (value) {
    case Abbreviation::Never:
      return "Never";
    case Abbreviation::UniquePrefix:
      return "UniquePrefix";
  }
  return "";
}

}  // namespace

/// `#[derive(Debug)]` on [`TokenKind`], i.e. `format!("{:?}", kind)`: the bare variant name.
std::string to_string_debug(TokenKind kind) {
  switch (kind) {
    case TokenKind::DashDash:
      return "DashDash";
    case TokenKind::Long:
      return "Long";
    case TokenKind::Positional:
      return "Positional";
    case TokenKind::Short:
      return "Short";
  }
  return "";
}

/// `impl std::fmt::Debug for Declared`: the line `Declared(..)`.
std::string detail::Declared::to_string_debug() const { return "Declared(..)"; }

/// Panics, in a debug build, unless `flag` is declared in these tables exactly as given.
void detail::Declared::assert_declares(const Flag& flag) const {
#ifndef NDEBUG
  bool declared = false;
  for (const FlagTable& table : tables) {
    if (std::find(table.begin(), table.end(), flag) != table.end()) {
      declared = true;
      break;
    }
  }
  if (!declared) {
    rtk::panic(fmt::format(
        "{} is not declared in the grammar these tokens were read with",
        flag.to_string_debug()));
  }
#else
  (void)flag;
#endif
}

/// `#[derive(Debug)]` on [`Token`]. `flag` prints the whole [`Flag`], as the derive does;
/// `declared` prints through its own `Debug`.
std::string Token::to_string_debug() const {
  std::string flag_text;
  if (flag_ptr == nullptr) {
    flag_text = "None";
  } else {
    std::string inner = flag_ptr->to_string_debug();
    flag_text = "Some(" + inner + ")";
  }
  return fmt::format(
      "Token {{ kind: {}, text: {}, attached: {}, linked: {}, source_index: {}, double_dash: "
      "{}, slash: {}, flag: {}, declared: {} }}",
      rtk::core::arg_tokenizer::to_string_debug(kind), rtk::str::debug(text),
      debug_optional_str(attached), debug_optional_index(linked), source_index,
      double_dash, slash, flag_text, declared.to_string_debug());
}

/// This token's value, whether attached (`--flag=value`, `-fvalue`) or consumed as a
/// separate token (`--flag value`, `-f value`). `None` for a boolean flag, an unrecognized
/// flag, or a non-flag token. `tokens` must be the same slice `self` came from.
std::optional<std::string_view> Token::value(std::span<const Token> tokens) const {
  if (kind == TokenKind::Positional) {
    // `linked` points the other way here -- at the flag that consumed this token, whose
    // *name* is not this token's value.
    return std::nullopt;
  }
  if (attached) return attached;
  // Indices address the vec this token came from; a caller holding a slice of it
  // (before_dashdash, `tokens[i + 1..]`) would otherwise index out of bounds, and a
  // panic in a filter is the one thing RTK must never do.
  if (!linked) return std::nullopt;
  if (*linked >= tokens.size()) return std::nullopt;
  return tokens[*linked].text;
}

/// True for a genuine free-standing positional: `Positional` kind, not itself consumed as
/// some preceding flag's separate-token value (`Token::linked`).
bool Token::is_free_positional() const {
  return kind == TokenKind::Positional && !linked.has_value();
}

/// Whether this token is `flag`, as the grammar that read it declares it.
bool Token::is(const Flag& flag) const {
  declared.assert_declares(flag);
  return flag_ptr != nullptr && flag_ptr->same_declaration(flag);
}

/// Whether this token is one of `flags`, as the grammar that read it declares them. Every
/// flag in `flags` must be declared in that grammar, checked as for [`Token::is`].
bool Token::is_one_of(std::span<const Flag> flags) const {
  for (const Flag& flag : flags) {
    declared.assert_declares(flag);
  }
  if (flag_ptr == nullptr) return false;
  for (const Flag& flag : flags) {
    if (flag_ptr->same_declaration(flag)) return true;
  }
  return false;
}

/// True if `text` is a non-empty run of ASCII digits.
bool is_digit_run(std::string_view text) {
  if (text.empty()) return false;
  for (char byte : text) {
    if (!rtk::str::is_ascii_digit(static_cast<unsigned char>(byte))) return false;
  }
  return true;
}

namespace {

/// True if `text` (a `Long` token's name) matches `name` under `dialect`'s [`NameCase`] axis.
bool flag_name_matches(std::string_view text, std::string_view name, const Dialect& dialect) {
  switch (dialect.name_case) {
    case NameCase::Folded:
      return rtk::str::eq_ignore_ascii_case(text, name);
    case NameCase::Sensitive:
      return text == name;
  }
  return false;
}

/// True if `prefix` begins `spelling` under `dialect`'s [`NameCase`] axis.
bool name_begins_with(std::string_view spelling, std::string_view prefix,
                      const Dialect& dialect) {
  const std::optional<std::string_view> head =
      rtk::str::get(spelling, 0, prefix.size());
  return head.has_value() && flag_name_matches(*head, prefix, dialect);
}

}  // namespace

/// Index into `tokens` of the `--` boundary, if one was emitted (see [`TokenKind::DashDash`]).
std::optional<size_t> dashdash_index(std::span<const Token> tokens) {
  for (size_t index = 0; index < tokens.size(); index++) {
    if (tokens[index].kind == TokenKind::DashDash) return index;
  }
  return std::nullopt;
}

/// The tokens before the `--` boundary, or all of them when there is none.
std::span<const Token> before_dashdash(std::span<const Token> tokens) {
  if (const std::optional<size_t> index = dashdash_index(tokens)) {
    return tokens.first(*index);
  }
  return tokens;
}

/// Where RTK's own flags have to be spliced into `args`: before the user's `--`.
size_t injection_point(std::span<const Token> tokens, size_t args_len) {
  if (const std::optional<size_t> index = dashdash_index(tokens)) {
    return tokens[*index].source_index;
  }
  return args_len;
}

/// True if `tokens` has a `--` boundary at all.
bool has_dashdash(std::span<const Token> tokens) { return dashdash_index(tokens).has_value(); }

namespace {

/// Whether `t` is a `Long` token naming `name` under `grammar`'s naming rules (see
/// [`has_flag`]).
bool is_long_named(const Token& t, const Grammar& grammar, std::string_view name) {
  const Dialect& dialect = grammar.dialect;
  // A token the grammar resolved by prefix: its text is no spelling of its flag, and begins
  // `name`, a spelling of it.
  const auto abbreviates = [&]() {
    return dialect.abbreviation == Abbreviation::UniquePrefix && t.flag_ptr != nullptr &&
           !t.flag_ptr->is_spelled(TokenKind::Long, t.text, dialect) &&
           t.flag_ptr->is_spelled(TokenKind::Long, name, dialect) &&
           name_begins_with(name, t.text, dialect);
  };
  return t.kind == TokenKind::Long &&
         (flag_name_matches(t.text, name, dialect) || abbreviates());
}

/// Shared match predicate behind [`has_double_dash_flag`]/[`double_dash_flag_value`]/
/// [`double_dash_flag_values`]: a `Long` token written with a literal `--` prefix, matching
/// `name` per `grammar`'s naming rules.
bool is_double_dash_flag(const Token& t, const Grammar& grammar, std::string_view name) {
  return t.double_dash && is_long_named(t, grammar, name);
}

}  // namespace

/// True if `name` appears as a `Long` token anywhere in `tokens`.
bool has_flag(std::span<const Token> tokens, const Grammar& grammar, std::string_view name) {
  for (const Token& t : tokens) {
    if (is_long_named(t, grammar, name)) return true;
  }
  return false;
}

/// Like [`double_dash_flag_value`], but only reports presence, not the value.
bool has_double_dash_flag(std::span<const Token> tokens, const Grammar& grammar,
                          std::string_view name) {
  for (const Token& t : tokens) {
    if (is_double_dash_flag(t, grammar, name)) return true;
  }
  return false;
}

/// This flag's value, if `name` appears as a `Long` token written with a literal `--` prefix
/// anywhere in `tokens`.
std::optional<std::string_view> double_dash_flag_value(std::span<const Token> tokens,
                                                       const Grammar& grammar,
                                                       std::string_view name) {
  for (const Token& t : tokens) {
    if (is_double_dash_flag(t, grammar, name)) return t.value(tokens);
  }
  return std::nullopt;
}

/// Every value for `name`, in order, for a `--`-prefixed flag that can legitimately repeat.
std::vector<std::string_view> double_dash_flag_values(std::span<const Token> tokens,
                                                      const Grammar& grammar,
                                                      std::string_view name) {
  std::vector<std::string_view> values;
  for (const Token& t : tokens) {
    if (!is_double_dash_flag(t, grammar, name)) continue;
    if (std::optional<std::string_view> value = t.value(tokens)) values.push_back(*value);
  }
  return values;
}

/// `#[derive(Debug)]` on [`Flag`]: `Flag { spelling: Getopt { .. }, short_value: None,
/// long_value: Some(ValueSpec { .. }) }`.
std::string Flag::to_string_debug() const {
  return fmt::format("Flag {{ spelling: {}, short_value: {}, long_value: {} }}",
                     debug_spelling(spelling), debug_optional_value_spec(short_value),
                     debug_optional_value_spec(long_value));
}

/// Whether a `kind` token named `name` is this flag, under `dialect`'s naming rules.
bool Flag::is_spelled(TokenKind kind, std::string_view name, const Dialect& dialect) const {
  const auto* getopt = std::get_if<detail::Spelling::Getopt>(&spelling.value);
  const auto* atomic = std::get_if<detail::Spelling::Atomic>(&spelling.value);
  switch (kind) {
    case TokenKind::Short:
      if (getopt != nullptr) {
        return getopt->short_.has_value() && *getopt->short_ == name;
      }
      return false;
    case TokenKind::Long:
      if (getopt != nullptr) {
        return getopt->long_.has_value() &&
               flag_name_matches(name, *getopt->long_, dialect);
      }
      for (const std::string_view& known : atomic->names) {
        if (flag_name_matches(name, known, dialect)) return true;
      }
      return false;
    case TokenKind::DashDash:
    case TokenKind::Positional:
      return false;
  }
  return false;
}

/// Whether `prefix` begins one of this flag's `Long` spellings under `dialect`'s naming rules.
bool Flag::has_long_prefix(std::string_view prefix, const Dialect& dialect) const {
  if (const auto* getopt = std::get_if<detail::Spelling::Getopt>(&spelling.value)) {
    return getopt->long_.has_value() &&
           name_begins_with(*getopt->long_, prefix, dialect);
  }
  const auto& atomic = std::get<detail::Spelling::Atomic>(spelling.value);
  for (const std::string_view& name : atomic.names) {
    if (name_begins_with(name, prefix, dialect)) return true;
  }
  return false;
}

/// `#[derive(Debug)]` on [`Dialect`], as Rust's derive renders an aggregate.
std::string Dialect::to_string_debug() const {
  return fmt::format(
      "Dialect {{ single_dash: {}, attach: {}, dash_dash: {}, name_case: {}, slash_flags: {}, "
      "abbreviation: {} }}",
      debug_single_dash(single_dash), debug_attach(attach), debug_dash_dash_role(dash_dash),
      debug_name_case(name_case), slash_flags, debug_abbreviation(abbreviation));
}

/// The declared flag that a `kind` token named `name` is, if any.
const Flag* Grammar::flag(TokenKind kind, std::string_view name) const {
  for (const FlagTable& table : flags) {
    for (const Flag& flag : table) {
      if (flag.is_spelled(kind, name, dialect)) return &flag;
    }
  }
  switch (dialect.abbreviation) {
    case Abbreviation::UniquePrefix: {
      // A prefix names a flag only when it begins exactly one; two tables may list the
      // same declaration, which is still one flag.
      if (kind != TokenKind::Long || name.empty()) return nullptr;
      const Flag* first = nullptr;
      for (const FlagTable& table : flags) {
        for (const Flag& flag : table) {
          if (!flag.has_long_prefix(name, dialect)) continue;
          if (first == nullptr) {
            first = &flag;
          } else if (!flag.same_declaration(*first)) {
            return nullptr;
          }
        }
      }
      return first;
    }
    case Abbreviation::Never:
      return nullptr;
  }
  return nullptr;
}

#ifdef RTK_TEST
/// How a `kind` flag named `name` takes its value: that flag's [`Flag::value`] for this
/// spelling, `None` for a boolean or undeclared flag.
std::optional<ValueSpec> Grammar::takes_value(TokenKind kind, std::string_view name) const {
  const Flag* flag = this->flag(kind, name);
  if (flag == nullptr) return std::nullopt;
  return flag->value(kind);
}
#endif

namespace {

/// How a flag was spelled. All three can tokenize as `Long`, but they are not interchangeable:
/// MSBuild's `/flag` attaches its value with `:` and never consumes the next argument, while
/// dotnet's own `-flag`/`--flag` do.
enum class FlagPrefix {
  DashDash,
  Dash,
  Slash,
};

/// Splits `s` into `(name, attached_value)` on the first separator allowed by the dialect's
/// [`Attach`] axis.
std::pair<std::string_view, std::optional<std::string_view>> split_attached(
    std::string_view s, const Dialect& dialect) {
  std::optional<size_t> sep_pos;
  switch (dialect.attach) {
    case Attach::Equals:
      sep_pos = rtk::str::find(s, '=');
      break;
    case Attach::EqualsOrColon: {
      // `s.find(['=', ':'])`: the first '=' or ':', whichever comes first.
      const std::optional<size_t> eq = rtk::str::find(s, '=');
      const std::optional<size_t> colon = rtk::str::find(s, ':');
      if (eq.has_value() && colon.has_value()) sep_pos = std::min(*eq, *colon);
      else if (eq.has_value()) sep_pos = eq;
      else sep_pos = colon;
      break;
    }
  }
  if (!sep_pos) return {s, std::nullopt};
  const size_t pos = *sep_pos;
  return {rtk::str::slice(s, 0, pos), rtk::str::slice(s, pos + 1)};
}

/// Groups the mutable scan state threaded through [`tokenize_grammar`]'s helper methods
/// (`push_atomic_flag`/`link_next_value`), so a future piece of shared state means adding one
/// field instead of a parameter to every helper and every call site.
struct Scanner {
  std::vector<Token> tokens;
  std::span<const std::string_view> args;
  size_t i = 0;
  bool emitted_dash_dash = false;
  const Grammar* grammar = nullptr;

  /// Base constructor for a freshly-scanned token of this scan's grammar: `attached`,
  /// `linked` and `flag_ptr` default to `None`. Every token-construction site builds on this
  /// instead of a full literal.
  Token token(TokenKind kind, std::string_view text, size_t source_index,
              FlagPrefix prefix) const {
    Token t;
    t.kind = kind;
    t.text = text;
    t.attached = std::nullopt;
    t.linked = std::nullopt;
    t.source_index = source_index;
    t.double_dash = prefix == FlagPrefix::DashDash;
    t.slash = prefix == FlagPrefix::Slash;
    t.flag_ptr = nullptr;
    t.declared = detail::Declared{grammar->flags};
    return t;
  }

  Token positional(std::string_view text, size_t source_index) const {
    return token(TokenKind::Positional, text, source_index, FlagPrefix::Dash);
  }

  /// If `args[value_index]` exists and isn't the still-unseen boundary `--`, pushes it as a
  /// `Positional` token linked to `flag_index` (and links `flag_index` back to it). Returns
  /// whether a value was consumed; does *not* itself advance `i`. The still-unseen `--`
  /// is swallowed as a value only when the flag's [`ValueSpec::claims_dash_dash`] says so.
  bool link_next_value(size_t flag_index, size_t value_index, ValueSpec spec) {
    if (value_index >= args.size()) return false;
    const std::string_view next = args[value_index];
    if (next == "--" && !emitted_dash_dash && !spec.claims_dash_dash) return false;
    const size_t token_index = tokens.size();
    Token t = positional(next, value_index);
    t.linked = flag_index;
    tokens.push_back(t);
    tokens[flag_index].linked = token_index;
    return true;
  }

  /// Pushes one atomic (non-clustering) `Long` flag token — `--flag` in every dialect, and
  /// `-flag`/`/flag` where the dialect's axes say so. `rest` is the flag text with its prefix
  /// already stripped; `prefix` records which one it was. The value attaches after one of the
  /// dialect's [`Attach`] separators (`--flag=v`, `/flag:v`) or, failing that, is the next
  /// argument. Only the `/flag` spelling is barred from consuming a separate value: an
  /// MSBuild switch attaches its value with `:` (`/bl:x.binlog`), so `/r` (MSBuild's
  /// `restore`) must not swallow the token after it the way dotnet's own `-r <rid>` does.
  void push_atomic_flag(std::string_view rest, FlagPrefix prefix) {
    const auto [name, attached] = split_attached(rest, grammar->dialect);
    const size_t flag_index = tokens.size();
    const size_t source_index = i;
    const Flag* flag = grammar->flag(TokenKind::Long, name);
    Token t = token(TokenKind::Long, name, source_index, prefix);
    t.attached = attached;
    t.flag_ptr = flag;
    tokens.push_back(t);
    i += 1;

    // `solo_only` cannot apply here: an atomic flag is always the whole argument.
    if (!attached.has_value() && prefix != FlagPrefix::Slash && flag != nullptr) {
      if (const std::optional<ValueSpec> spec = flag->value(TokenKind::Long)) {
        if (spec->attachment != Attachment::AttachedOnly{} &&
            link_next_value(flag_index, i, *spec)) {
          i += 1;
        }
      }
    }
  }
};

}  // namespace

/// Tokenizes `args` structurally for `detail::tokenize_slice` (the body of [`tokenize`]).
std::vector<Token> detail::tokenize_slice(std::span<const std::string_view> args) {
  return tokenize_grammar_slice(args, STRUCTURAL);
}

/// Tokenizes `args` under one tool's [`Grammar`]. Never panics: a value-taking flag with
/// nothing left to consume simply gets `attached: None, linked: None`.
std::vector<Token> detail::tokenize_grammar_slice(std::span<const std::string_view> args,
                                                  const Grammar& grammar) {
  Scanner scanner;
  scanner.tokens.reserve(args.size());
  scanner.args = args;
  scanner.i = 0;
  scanner.emitted_dash_dash = false;
  scanner.grammar = &grammar;

  while (scanner.i < scanner.args.size()) {
    const std::string_view arg = scanner.args[scanner.i];

    if (scanner.emitted_dash_dash && !scanner.grammar->dialect.classifies_past_dash_dash()) {
      scanner.tokens.push_back(scanner.positional(arg, scanner.i));
      scanner.i += 1;
      continue;
    }

    if (arg == "--") {
      if (scanner.emitted_dash_dash) {
        // A second (or later) literal "--" is never itself the boundary — it's just
        // ordinary text at this point, under every dialect.
        scanner.tokens.push_back(scanner.positional(arg, scanner.i));
      } else {
        scanner.tokens.push_back(
            scanner.token(TokenKind::DashDash, "", scanner.i, FlagPrefix::Dash));
        scanner.emitted_dash_dash = true;
      }
      scanner.i += 1;
      continue;
    }

    if (const std::optional<std::string_view> rest = rtk::str::strip_prefix(arg, "--")) {
      scanner.push_atomic_flag(*rest, FlagPrefix::DashDash);
      continue;
    }

    if (scanner.grammar->dialect.slash_flags) {
      if (const std::optional<std::string_view> rest = rtk::str::strip_prefix(arg, '/')) {
        // A real MSBuild switch name never contains another '/' -- without this guard,
        // an absolute Unix path would misclassify as a Long flag (e.g. "tmp/results").
        // KNOWN LIMITATION: a single-segment path (`/app`) is indistinguishable from a
        // genuine switch by structure alone; this pure function has no I/O to resolve it the
        // way real MSBuild does (a filesystem check), but the impact is narrow --
        // only the loose flag lookup ([`has_flag`]) is affected.
        const std::string_view name_part =
            split_attached(*rest, scanner.grammar->dialect).first;
        if (!rest->empty() && rtk::str::find(name_part, '/') == std::nullopt) {
          scanner.push_atomic_flag(*rest, FlagPrefix::Slash);
          continue;
        }
      }
    }

    if (arg.size() > 1 && arg.front() == '-') {
      if (scanner.grammar->dialect.single_dash_is_one_word()) {
        // Under `AtomicAliasingLong` the single-dash spelling *is* the `--` flag, so it
        // has to answer to `has_double_dash_flag` as well.
        const FlagPrefix prefix = [&]() {
          switch (scanner.grammar->dialect.single_dash) {
            case SingleDash::AtomicAliasingLong:
              return FlagPrefix::DashDash;
            case SingleDash::Cluster:
            case SingleDash::Atomic:
              return FlagPrefix::Dash;
          }
          return FlagPrefix::Dash;
        }();
        scanner.push_atomic_flag(rtk::str::slice(arg, 1), prefix);
        continue;
      }

      const std::string_view cluster = rtk::str::slice(arg, 1);

      if (is_digit_run(cluster)) {
        Token t = scanner.token(TokenKind::Short, cluster, scanner.i, FlagPrefix::Dash);
        t.flag_ptr = scanner.grammar->flag(TokenKind::Short, cluster);
        scanner.tokens.push_back(t);
        scanner.i += 1;
        continue;
      }

      bool consumed_next = false;
      const size_t source_index = scanner.i;

      for (const auto& [offset, ch] : rtk::str::char_indices(cluster)) {
        const size_t char_len = rtk::str::len_utf8(ch);
        const std::string_view char_text = rtk::str::slice(cluster, offset, offset + char_len);
        const size_t flag_index = scanner.tokens.size();
        const Flag* flag = scanner.grammar->flag(TokenKind::Short, char_text);
        Token t = scanner.token(TokenKind::Short, char_text, source_index, FlagPrefix::Dash);
        t.flag_ptr = flag;
        scanner.tokens.push_back(t);

        if (flag != nullptr) {
          if (const std::optional<ValueSpec> spec = flag->value(TokenKind::Short)) {
            const std::string_view remainder = rtk::str::slice(cluster, offset + char_len);
            if (!remainder.empty()) {
              scanner.tokens[flag_index].attached = remainder;
            } else {
              // is_solo: offset == 0 with an empty remainder means this char is the
              // *entire* cluster (the arg was e.g. just "-n"); a later offset, or any
              // remainder, means it's genuinely clustered with something else.
              const bool is_solo = offset == 0;
              // `match spec.attachment { Attachment::AttachedOnly => false,
              // Attachment::AttachedOrSeparate { solo_only } => !solo_only || is_solo }`.
              bool takes_separate = false;
              if (const auto* separate =
                      std::get_if<Attachment::AttachedOrSeparate>(&spec->attachment.value)) {
                takes_separate = !separate->solo_only || is_solo;
              }
              if (takes_separate) {
                consumed_next =
                    scanner.link_next_value(flag_index, source_index + 1, *spec);
              }
            }
            break;
          }
        }
      }

      scanner.i += consumed_next ? 2 : 1;
      continue;
    }

    scanner.tokens.push_back(scanner.positional(arg, scanner.i));
    scanner.i += 1;
  }

  return scanner.tokens;
}

#ifdef RTK_TEST

namespace detail {

/// The first `(kind, name)` in `spellings` that names the same flag as an earlier one under
/// `dialect`'s naming rules.
std::optional<std::pair<TokenKind, std::string_view>> spelling_declared_twice(
    const Dialect& dialect,
    std::span<const std::pair<TokenKind, std::string_view>> spellings) {
  for (size_t index = 0; index < spellings.size(); index++) {
    const auto [kind, name] = spellings[index];
    for (size_t earlier = 0; earlier < index; earlier++) {
      const auto [k, n] = spellings[earlier];
      if (k == kind && flag_name_matches(name, n, dialect)) {
        return std::pair<TokenKind, std::string_view>{kind, name};
      }
    }
  }
  return std::nullopt;
}

}  // namespace detail

/// Asserts that `grammar` answers [`Grammar::flag`] and [`Grammar::takes_value`] exactly as
/// `table` says.
void assert_takes_value_table(const Grammar& grammar, std::span<const TakesValueRow> table) {
  // `Some(spec)` for a listed name, `None` for one the table does not list.
  const auto row = [&](TokenKind kind, std::string_view name) -> std::optional<std::optional<ValueSpec>> {
    for (const TakesValueRow& takes_value_row : table) {
      if (takes_value_row.kind != kind) continue;
      if (std::find(takes_value_row.names.begin(), takes_value_row.names.end(), name) ==
          takes_value_row.names.end()) {
        continue;
      }
      return std::optional<std::optional<ValueSpec>>(takes_value_row.spec);
    }
    return std::nullopt;
  };
  const std::string_view unknown[] = {"", "-", "20", "unknown-flag", "x", "zz"};
  std::vector<std::string_view> names;
  for (const TakesValueRow& takes_value_row : table) {
    for (const std::string_view& name : takes_value_row.names) names.push_back(name);
  }
  for (const std::string_view& name : unknown) names.push_back(name);
  for (const std::string_view& name : names) {
    for (const TokenKind kind :
         {TokenKind::Short, TokenKind::Long, TokenKind::Positional, TokenKind::DashDash}) {
      const Flag* found = grammar.flag(kind, name);
      const std::optional<std::optional<ValueSpec>> spec = row(kind, name);
      if (spec.has_value()) {
        if (found == nullptr) {
          rtk::panic(fmt::format("{} {} declared", to_string_debug(kind), rtk::str::debug(name)));
        }
        const std::optional<ValueSpec> takes = grammar.takes_value(kind, name);
        if (!(takes == *spec)) {
          rtk::panic(fmt::format("{} {}", to_string_debug(kind), rtk::str::debug(name)));
        }
      } else {
        const bool ok = found == nullptr ||
                        (grammar.dialect.abbreviation == Abbreviation::UniquePrefix &&
                         kind == TokenKind::Long &&
                         !found->is_spelled(kind, name, grammar.dialect));
        if (!ok) {
          rtk::panic(fmt::format("{} {} is declared but not in the table",
                                 to_string_debug(kind), rtk::str::debug(name)));
        }
      }
    }
  }
  std::vector<std::pair<TokenKind, std::string_view>> spellings;
  for (const FlagTable& flag_table : grammar.flags) {
    for (const Flag& flag : flag_table) {
      // Every name an atomic flag answers to is a `Long` spelling of it.
      std::vector<std::pair<TokenKind, std::string_view>> declared;
      if (const auto* getopt = std::get_if<detail::Spelling::Getopt>(&flag.spelling.value)) {
        if (getopt->short_.has_value()) declared.emplace_back(TokenKind::Short, *getopt->short_);
        if (getopt->long_.has_value()) declared.emplace_back(TokenKind::Long, *getopt->long_);
      } else {
        const auto& atomic = std::get<detail::Spelling::Atomic>(flag.spelling.value);
        for (const std::string_view& name : atomic.names) {
          declared.emplace_back(TokenKind::Long, name);
        }
      }
      for (const auto& [kind, name] : declared) {
        const std::string_view dashes = kind == TokenKind::Short ? "-" : "--";
        if (!row(kind, name).has_value()) {
          rtk::panic(fmt::format("{}{} is declared but not in the table", dashes, name));
        }
        spellings.emplace_back(kind, name);
      }
    }
  }
  if (const auto twice = detail::spelling_declared_twice(grammar.dialect, spellings)) {
    rtk::panic(fmt::format("{} {} is declared twice", to_string_debug(twice->first),
                           rtk::str::debug(twice->second)));
  }
}

#endif

}  // namespace rtk::core::arg_tokenizer
