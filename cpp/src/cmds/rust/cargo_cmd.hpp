// Filters cargo output — build errors, test results, clippy warnings.
//
// Port of `src/cmds/rust/cargo_cmd.rs`. Cargo's own prefix options are read to find the
// command (see `CargoCommand::parse`); everything past it is the command's own business and
// is forwarded untouched.
//
// C++ mapping notes
// -----------------
//  * `pub enum CargoCommand` carries an `impl` block, which a C++ `enum class` cannot, so it is
//    a class holding Rust's discriminant as `Tag` — the form `stream::FilterMode` uses for the
//    enums with data — and the variants are its static constants. `CargoCommand::Build` in Rust
//    is `CargoCommand::Build()` here.
//  * `CargoCommand::parse` is generic over `T: AsRef<OsStr>` and so is a template, defined in
//    this header; `OsString` is `std::string`, and `to_string_lossy` on it is
//    `rtk::str::from_utf8_lossy`, as `tracking::args_display` spells it.
//  * The prefix flags and `PREFIX_GRAMMAR` are private in Rust, but the templated `parse` and
//    this module's tests both read them, so they live in `detail` here.
//  * The two stream handlers (`CargoBuildHandler`, `CargoTestHandler`) are private too, but the
//    test module builds `BlockStreamFilter<..>` over them, which needs the complete type.
#pragma once

#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/stream.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::rust::cargo_cmd {

/// Rust: `#[derive(Debug, Clone, Copy)] pub enum CargoCommand { Build, Test, Clippy, Check,
/// Install, Nextest, Fmt }`.
///
/// The variants are the static constants below; `Tag` is the discriminant Rust's variants name.
class CargoCommand {
 public:
  enum class Tag { Build, Test, Clippy, Check, Install, Nextest, Fmt };

  constexpr CargoCommand() = default;
  constexpr CargoCommand(Tag tag) : tag_(tag) {}  // NOLINT: `CargoCommand::Build` in Rust

  static constexpr CargoCommand Build() { return CargoCommand(Tag::Build); }
  static constexpr CargoCommand Test() { return CargoCommand(Tag::Test); }
  static constexpr CargoCommand Clippy() { return CargoCommand(Tag::Clippy); }
  static constexpr CargoCommand Check() { return CargoCommand(Tag::Check); }
  static constexpr CargoCommand Install() { return CargoCommand(Tag::Install); }
  static constexpr CargoCommand Nextest() { return CargoCommand(Tag::Nextest); }
  static constexpr CargoCommand Fmt() { return CargoCommand(Tag::Fmt); }

  Tag tag() const { return tag_; }

  constexpr bool operator==(const CargoCommand& other) const = default;

  std::string_view as_str() const;

  /// Find a supported canonical command and its index, inspecting only Cargo's prefix.
  /// The original OS arguments are kept separately and forwarded without reconstruction.
  template <typename T>
  static std::optional<std::pair<CargoCommand, size_t>> parse(std::span<const T> args);

  /// `CargoCommand::parse(args)` where `args` is a `Vec` or a slice of one.
  template <typename T>
  static std::optional<std::pair<CargoCommand, size_t>> parse(const std::vector<T>& args) {
    return parse(std::span<const T>(args));
  }

 private:
  Tag tag_ = Tag::Build;
};

namespace detail {

using rtk::core::arg_tokenizer::Dialect;
using rtk::core::arg_tokenizer::Flag;
using rtk::core::arg_tokenizer::FlagTable;
using rtk::core::arg_tokenizer::Grammar;
using rtk::core::arg_tokenizer::ValueSpec;

// test-visible: private in Rust
// Cargo's `-C`, `--color`, `--config` and `-Z` take a value, which decides whether the next
// argument is the command. Command-specific options are still inspected by the runners below.
// https://doc.rust-lang.org/cargo/commands/cargo.html#options
inline constexpr Flag CHANGE_DIR = Flag::short_("C").takes(ValueSpec::value());
// test-visible: private in Rust
inline constexpr Flag COLOR = Flag::long_("color").takes(ValueSpec::value());
// test-visible: private in Rust
inline constexpr Flag CONFIG = Flag::long_("config").takes(ValueSpec::value());
// test-visible: private in Rust
inline constexpr Flag UNSTABLE = Flag::short_("Z").takes(ValueSpec::value());
// test-visible: private in Rust
// The prefix options that take none.
inline constexpr Flag FROZEN = Flag::long_("frozen");
// test-visible: private in Rust
inline constexpr Flag LOCKED = Flag::long_("locked");
// test-visible: private in Rust
inline constexpr Flag OFFLINE = Flag::long_("offline");
// test-visible: private in Rust
inline constexpr Flag QUIET = Flag::pair("q", "quiet");
// test-visible: private in Rust
inline constexpr Flag VERBOSE = Flag::pair("v", "verbose");

// test-visible: private in Rust
/// One named array per `&[..]` of the Rust `&[&[Flag]]`; `std::span` cannot point into a
/// braced list that dies with its initializer.
inline constexpr Flag PREFIX_FLAGS[] = {CHANGE_DIR, COLOR,     CONFIG,  FROZEN, LOCKED,
                                        OFFLINE,    QUIET,     VERBOSE, UNSTABLE};
// test-visible: private in Rust
inline constexpr FlagTable PREFIX_FLAG_TABLES[] = {PREFIX_FLAGS};

/// What precedes Cargo's command, read to find it.
// test-visible: private in Rust
inline constexpr Grammar PREFIX_GRAMMAR = Grammar::new_(Dialect::Posix, PREFIX_FLAG_TABLES);

// test-visible: private in Rust
/// Rust's `struct JsonDiagnostics { errors, warnings }`; the test module builds one.
struct JsonDiagnostics {
  std::vector<std::string> errors;
  std::vector<std::string> warnings;
};

// test-visible: private in Rust
struct CargoBuildHandler : rtk::core::stream::BlockHandler {
  size_t compiled = 0;
  size_t warnings = 0;
  size_t error_count = 0;
  std::optional<std::string> finished_line;
  std::string_view label;

  static CargoBuildHandler with_label(std::string_view label);

  bool should_skip(std::string_view line) override;
  bool is_block_start(std::string_view line) override;
  bool is_block_continuation(std::string_view line,
                             const std::vector<std::string>& block) override;
  std::optional<std::string> format_summary(int32_t exit_code,
                                            std::string_view raw) const override;
};

// test-visible: private in Rust
struct CargoTestHandler : rtk::core::stream::BlockHandler {
  bool in_failure_section = false;
  bool in_failure_names = false;
  std::vector<std::string> summary_lines;
  bool has_compile_errors = false;

  static CargoTestHandler new_();

  /// Compacted `cargo test` summary, before the never-worse guard.
  std::optional<std::string> compute_test_summary(std::string_view raw) const;

  bool should_skip(std::string_view line) override;
  bool is_block_start(std::string_view line) override;
  bool is_block_continuation(std::string_view line,
                             const std::vector<std::string>& block) override;
  std::optional<std::string> format_summary(int32_t exit_code,
                                            std::string_view raw) const override;
};

// test-visible: private in Rust
/// Aggregated test results for compact display
struct AggregatedTestResult {
  size_t passed = 0;
  size_t failed = 0;
  size_t ignored = 0;
  size_t measured = 0;
  size_t filtered_out = 0;
  size_t suites = 0;
  double duration_secs = 0.0;
  bool has_duration = false;

  /// Parse a test result summary line
  /// Format: "test result: ok. 15 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out;
  /// finished in 0.01s"
  static std::optional<AggregatedTestResult> parse_line(std::string_view line);

  /// Merge another test result into this one
  void merge(const AggregatedTestResult& other);

  /// Format as compact single line
  std::string format_compact() const;
};

/// Format crate name + version into a display string
// test-visible: private in Rust
std::string format_crate_info(std::string_view name, std::string_view version,
                              std::string_view fallback);

/// Filter cargo install output - strip dep compilation, keep installed/replaced/errors
// test-visible: private in Rust
std::string filter_cargo_install(std::string_view output);

/// Filter cargo nextest output - show failures + compact summary
// test-visible: private in Rust
std::string filter_cargo_nextest(std::string_view output);

// test-visible: private in Rust
JsonDiagnostics extract_json_diagnostics(std::string_view raw);

// test-visible: private in Rust
std::pair<size_t, size_t> merge_diag_counts(size_t error_count, size_t warnings,
                                           const JsonDiagnostics& json);

// test-visible: private in Rust
std::string cargo_build_success_line(size_t compiled, std::optional<std::string_view> finished,
                                     std::string_view label);

// test-visible: private in Rust
std::string cargo_build_failure_summary(size_t compiled, size_t errors, size_t warnings,
                                        const JsonDiagnostics& json, std::string_view label,
                                        int32_t exit_code);

#ifdef RTK_TEST
// test-visible: private in Rust (`#[cfg(test)]`)
std::string filter_cargo_build(std::string_view output);
#endif

// test-visible: private in Rust
std::string filter_cargo_build_labeled(std::string_view output, std::string_view label,
                                       int32_t exit_code);

/// Filter cargo clippy output - show full error blocks, group warnings by lint rule
// test-visible: private in Rust
std::string filter_cargo_clippy(std::string_view output);

// test-visible: private in Rust
std::string filter_cargo_clippy_json(std::string_view output, int32_t exit_code);

// test-visible: private in Rust
bool has_json_message_format(const std::vector<std::string>& args);

}  // namespace detail

std::string filter_cargo_test(std::string_view output);

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

template <typename T>
std::optional<std::pair<CargoCommand, size_t>> CargoCommand::parse(std::span<const T> args) {
  namespace at = rtk::core::arg_tokenizer;
  std::vector<std::string> words;
  words.reserve(args.size());
  for (const T& arg : args) words.push_back(rtk::str::from_utf8_lossy(std::string_view(arg)));
  // Rustup recognizes +toolchain only as the first argument.
  // https://rust-lang.github.io/rustup/overrides.html#toolchain-override-shorthand
  const size_t start =
      (!words.empty() && rtk::str::starts_with(std::string_view(words.front()), U'+')) ? 1 : 0;
  const std::vector<at::Token> tokens = at::tokenize_grammar(
      std::span<const std::string>(words).subspan(start), detail::PREFIX_GRAMMAR);
  for (const at::Token& token : tokens) {
    if (token.kind == at::TokenKind::Positional) {
      if (!token.is_free_positional()) {
        continue;
      }
      // Configurable aliases (including b/c/t) cannot safely select a filter.
      // https://doc.rust-lang.org/cargo/reference/config.html#alias
      for (const CargoCommand command :
           {Build(), Test(), Clippy(), Check(), Install(), Nextest(), Fmt()}) {
        if (command.as_str() == token.text) {
          return std::pair<CargoCommand, size_t>(command, start + token.source_index);
        }
      }
      return std::nullopt;
    }
    // Rust's `match token.flag() { Some(&CHANGE_DIR) => .. }` compares the whole `Flag` it is
    // given against the pattern, not an address: the token's flag is the grammar table's copy.
    const at::Flag* flag = token.flag();
    const bool is_value_flag =
        flag != nullptr && (*flag == detail::CHANGE_DIR || *flag == detail::COLOR ||
                            *flag == detail::CONFIG || *flag == detail::UNSTABLE);
    const bool is_bare_flag =
        flag != nullptr && (*flag == detail::FROZEN || *flag == detail::LOCKED ||
                            *flag == detail::OFFLINE || *flag == detail::QUIET ||
                            *flag == detail::VERBOSE);
    if (is_value_flag) {
      const std::optional<std::string_view> value = token.value(tokens);
      if (!value) {
        return std::nullopt;
      }
      // The existing POSIX tokenizer can consume a separate option as a value.
      // Cargo's prefix options reject that form; leave its diagnostic untouched.
      // https://docs.rs/clap/latest/clap/struct.Arg.html#method.allow_hyphen_values
      if (token.linked.has_value() && rtk::str::starts_with(*value, U'-') && *value != "-") {
        return std::nullopt;
      }
      if (token.is(detail::UNSTABLE) &&
          rtk::str::split(rtk::str::trim_start_matches(*value, U'='), U'=').front() == "help") {
        return std::nullopt;
      }
    } else if (is_bare_flag) {
      // The prefix options that take none.
    } else {
      // Root actions (--help/--version/--list/--explain), -- and unknown
      // options leave the whole invocation to Cargo. Guessing an unknown
      // option's arity could mistake its value for the command.
      return std::nullopt;
    }
  }
  return std::nullopt;
}

}  // namespace rtk::cmds::rust::cargo_cmd
