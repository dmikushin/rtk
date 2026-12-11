// Filters pnpm output — dependency trees, install logs, outdated packages.
//
// Mapping notes:
//  * `pub enum PnpmCommand { List { depth: usize }, Outdated, Install }` has
//    data, so it is a class over `std::variant` with the variant structs named
//    after the Rust variants, as `core::toml_filter::Lossiness` is: the bare
//    `PnpmCommand::Outdated` reads `PnpmCommand{PnpmCommand::Outdated{}}`.
//  * `struct PnpmListParser` / `PnpmOutdatedParser` implement the
//    `parser::OutputParser` concept: `using Output = DependencyState;` plus a
//    static `parse`, so call sites read `PnpmListParser::parse(input)`.
//  * The serde structs the two parsers deserialise into are private in Rust and
//    no test names them, so they stay in pnpm_cmd.cpp.
#pragma once

#include "compat/result.hpp"
#include "core/truncate.hpp"
#include "parser/mod.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::cmds::js::pnpm_cmd {

/// Parser for pnpm list output
struct PnpmListParser {
  using Output = rtk::parser::DependencyState;

  static rtk::parser::ParseResult<Output> parse(std::string_view input);
};

/// Parser for pnpm outdated output
struct PnpmOutdatedParser {
  using Output = rtk::parser::DependencyState;

  static rtk::parser::ParseResult<Output> parse(std::string_view input);
};

// `#[derive(Debug, Clone)]`
class PnpmCommand {
 public:
  struct List {
    size_t depth = 0;
  };

  struct Outdated {};

  struct Install {};

  PnpmCommand(List v) : v_(std::move(v)) {}        // NOLINT: PnpmCommand::List
  PnpmCommand(Outdated v) : v_(std::move(v)) {}    // NOLINT: PnpmCommand::Outdated
  PnpmCommand(Install v) : v_(std::move(v)) {}     // NOLINT: PnpmCommand::Install

  /// The variant, for the `match cmd` in `run`.
  const std::variant<List, Outdated, Install>& value() const { return v_; }

 private:
  std::variant<List, Outdated, Install> v_;
};

rtk::Result<int32_t> run(const PnpmCommand& cmd, const std::vector<std::string>& args,
                         uint8_t verbose);

rtk::Result<int32_t> run_passthrough(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
inline constexpr size_t MAX_LISTING = rtk::core::truncate::CAP_LIST;

// test-visible: private in Rust
/// Tier 2: Extract list info from text output
std::optional<rtk::parser::DependencyState> extract_list_text(std::string_view output);

// test-visible: private in Rust
/// Format a dependency listing with grouped `[prod]`/`[dev]` sections.
/// `cap = true` for plain `pnpm list` (both categories present, may truncate).
/// `cap = false` for `pnpm list --prod` / `pnpm list --dev` (hint targets,
/// must show every package so the LLM can find what was hidden by the cap).
std::string format_dependency_listing(const rtk::parser::DependencyState& state, bool cap);

// test-visible: private in Rust
/// Filter the stdout of a failed pnpm install.
///
/// Unlike `filter_pnpm_install`, which keeps a few summary lines of a green
/// install, this drops only what is known to be noise (progress lines, the
/// `+++` / `---` bar, pnpm's update notifier) and keeps every other line as
/// is: failure reasons come in shapes no keyword list covers (`%2F` in a
/// scoped 404, `ELIFECYCLE`, an indented lockfile mismatch, a script's own
/// output, `│`-prefixed peer-dependency trees and build logs).
std::string filter_pnpm_failure(std::string_view output);

}  // namespace detail

}  // namespace rtk::cmds::js::pnpm_cmd
