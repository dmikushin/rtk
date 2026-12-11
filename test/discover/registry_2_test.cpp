// Tests for discover/registry.hpp — the second half of src/discover/registry.rs's
// `#[cfg(test)] mod tests`, from `test_classify_pytest` (line 5757) to the end of
// the module. One TEST(registry, <rust_test_name>) per `#[test]`, in the Rust
// file's order, with the same inputs and the same assertions. The helpers the
// module's top defines (`rewrite_command_no_prefixes`) live in
// discover/registry_test_helpers.hpp, shared with registry_test.cpp.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/path.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "discover/registry.hpp"
#include "discover/registry_test_helpers.hpp"
#include "discover/rules.hpp"

namespace rtk::discover::registry {
namespace {

using rtk::discover::rules::RtkRule;
using rtk::discover::rules::RtkStatus;

// `format!("{:?}", Option::<&str>)`: `None` or `Some("…")`.
std::string debug_opt(std::optional<std::string_view> v) {
  if (!v.has_value()) return "None";
  return fmt::format("Some({})", rtk::str::debug(*v));
}

// `assert_eq!(rewrite_command_no_prefixes(input, excluded), expected)` — and, with
// `transparent_prefixes` given, `assert_eq!(rewrite_command(input, excluded, prefixes),
// expected)`. The outcome is an AssertionResult so that a failure prints both sides the
// way Rust's `assert_eq!` does, at the call site's line.
::testing::AssertionResult expect_rewrites(
    std::string_view input, std::optional<std::string_view> expected,
    const std::vector<std::string>& excluded = {},
    const std::vector<std::string>& transparent_prefixes = {}) {
  const std::optional<std::string> actual =
      transparent_prefixes.empty() ? rewrite_command_no_prefixes(input, excluded)
                                   : rewrite_command(input, excluded, transparent_prefixes);
  const bool equal =
      actual.has_value() == expected.has_value() && (!actual.has_value() || *actual == *expected);
  if (equal) return ::testing::AssertionSuccess();
  const std::optional<std::string_view> actual_view =
      actual.has_value() ? std::optional<std::string_view>(*actual) : std::nullopt;
  return ::testing::AssertionFailure()
         << "rewrite of " << rtk::str::debug(input) << "\n  actual: " << debug_opt(actual_view)
         << "\nexpected: " << debug_opt(expected);
}

// `matches!(classification, Classification::Supported { rtk_equivalent: e, .. })`: the
// variant and the one named field, as `matches!` checks only those.
bool supported_with_equivalent(const Classification& classification,
                               std::string_view rtk_equivalent) {
  const Classification::Supported* supported = classification.supported();
  return supported != nullptr && supported->rtk_equivalent == rtk_equivalent;
}

// `assert!(matches!(classify_command(cmd), Classification::Supported { rtk_equivalent:
// e, .. }))`
::testing::AssertionResult expect_supported_with(std::string_view cmd,
                                                 std::string_view rtk_equivalent) {
  const Classification classification = classify_command(cmd);
  if (supported_with_equivalent(classification, rtk_equivalent)) {
    return ::testing::AssertionSuccess();
  }
  return ::testing::AssertionFailure()
         << "classify of " << rtk::str::debug(cmd)
         << "\n  actual: " << classification.to_string_debug()
         << "\nexpected: Supported { rtk_equivalent: " << rtk::str::debug(rtk_equivalent)
         << ", .. }";
}

// The `matches!` forms used in `assert!`/`assert_ne!` position rather than `assert_eq!`.
bool is_supported(std::string_view cmd) { return classify_command(cmd).supported() != nullptr; }

bool is_supported_with(std::string_view cmd, std::string_view rtk_equivalent) {
  return supported_with_equivalent(classify_command(cmd), rtk_equivalent);
}

// `assert_eq!(classify_command(cmd), Classification::Supported { .. })`, the whole value.
::testing::AssertionResult expect_classify(std::string_view cmd, const Classification& expected) {
  const Classification actual = classify_command(cmd);
  if (actual == expected) return ::testing::AssertionSuccess();
  return ::testing::AssertionFailure()
         << "classify of " << rtk::str::debug(cmd) << "\n  actual: " << actual.to_string_debug()
         << "\nexpected: " << expected.to_string_debug();
}

// `Classification::Supported { .. }`, converted to the enum as the Rust variant is.
Classification supported_with(std::string_view rtk_equivalent, std::string_view category,
                              double estimated_savings_pct, RtkStatus status) {
  return Classification(
      Classification::Supported{rtk_equivalent, category, estimated_savings_pct, status});
}

// The `(prefix, command)` pair `split_env_prefix` and `strip_disabled_prefix` return.
std::pair<std::string_view, std::string_view> split_pair(std::string_view prefix,
                                                         std::string_view rest) {
  return {prefix, rest};
}

}  // namespace

TEST(registry, test_classify_pytest) {
  ASSERT_TRUE(expect_supported_with("pytest tests/", "rtk pytest"));
}

TEST(registry, test_classify_python_m_pytest) {
  ASSERT_TRUE(expect_supported_with("python -m pytest tests/", "rtk pytest"));
}

TEST(registry, test_classify_pip_list) {
  ASSERT_TRUE(expect_supported_with("pip list", "rtk pip"));
}

TEST(registry, test_classify_uv_pip_list) {
  ASSERT_TRUE(expect_supported_with("uv pip list", "rtk pip"));
}

TEST(registry, test_rewrite_ruff_check) {
  ASSERT_TRUE(expect_rewrites("ruff check .", "rtk ruff check ."));
}

TEST(registry, test_rewrite_ruff_format) {
  ASSERT_TRUE(expect_rewrites("ruff format src/", "rtk ruff format src/"));
}

TEST(registry, test_rewrite_sqlfluff_lint) {
  ASSERT_TRUE(expect_rewrites("sqlfluff lint models/", "rtk sqlfluff lint models/"));
}

TEST(registry, test_rewrite_pytest) {
  ASSERT_TRUE(expect_rewrites("pytest tests/", "rtk pytest tests/"));
}

TEST(registry, test_rewrite_python_m_pytest) {
  ASSERT_TRUE(expect_rewrites("python -m pytest -x tests/", "rtk pytest -x tests/"));
}

TEST(registry, test_rewrite_uv_run_pytest) {
  ASSERT_TRUE(expect_rewrites("uv run pytest tests/", "uv run rtk pytest tests/"));
}

TEST(registry, test_rewrite_env_uv_run_pytest) {
  EXPECT_TRUE(expect_rewrites("PYTHONPATH=. uv run pytest tests/",
                              "PYTHONPATH=. uv run rtk pytest tests/"));
}

TEST(registry, test_rewrite_uv_run_python_m_pytest) {
  ASSERT_TRUE(expect_rewrites("uv run python -m pytest -q", "uv run rtk pytest -q"));
}

TEST(registry, test_rewrite_uv_run_supported_inner_command) {
  ASSERT_TRUE(expect_rewrites("uv run ruff check .", "uv run rtk ruff check ."));
}

TEST(registry, test_rewrite_uv_run_options_are_passed_through) {
  ASSERT_TRUE(
      expect_rewrites("uv run --unknown pytest tests/", "rtk uv run --unknown pytest tests/"));
  ASSERT_TRUE(expect_rewrites("uv run -m pytest -q", "rtk uv run -m pytest -q"));
  ASSERT_TRUE(expect_rewrites("uv run --module pytest -q", "rtk uv run --module pytest -q"));
}

TEST(registry, test_rewrite_pip_list) {
  ASSERT_TRUE(expect_rewrites("pip list", "rtk pip list"));
}

TEST(registry, test_rewrite_pip_outdated) {
  ASSERT_TRUE(expect_rewrites("pip outdated", "rtk pip outdated"));
}

TEST(registry, test_rewrite_uv_pip_list) {
  ASSERT_TRUE(expect_rewrites("uv pip list", "rtk pip list"));
}

TEST(registry, test_classify_uv_run) {
  const std::vector<std::string> commands = {
      "uv run python script.py",
      "uv run pytest",
      "uv run ruff check",
      "uv run --project backend --extra dev python script.py",
  };

  for (const std::string& command : commands) {
    EXPECT_TRUE(expect_supported_with(command, "rtk uv")) << "Failed for command: " << command;
  }
}

TEST(registry, test_shell_keyword_prefix_does_not_fall_through_to_whole_string) {
  // `rtk exec date` would be unspawnable, so an unfiltered inner command
  // must drop the rewrite rather than re-test the prefixed string.
  for (const char* cmd : {
           "exec somethingunfiltered",
           "noglob somethingunfiltered",
           "command somethingunfiltered",
           "builtin somethingunfiltered",
           "nocorrect somethingunfiltered",
       }) {
    EXPECT_TRUE(expect_rewrites(cmd, std::nullopt)) << "Failed for command: " << cmd;
  }
}

TEST(registry, test_rewrite_uv_run) {
  const std::vector<std::pair<std::string_view, std::string_view>> cases = {
      {"uv run pytest", "uv run rtk pytest"},
      {"uv run ruff check", "uv run rtk ruff check"},
      {"uv run python script.py", "rtk uv run python script.py"},
      {
          "uv run --project backend --extra dev python script.py",
          "rtk uv run --project backend --extra dev python script.py",
      },
  };

  for (const auto& [command, expected] : cases) {
    EXPECT_TRUE(expect_rewrites(command, expected)) << "Failed for command: " << command;
  }
}

// --- Go tooling ---

TEST(registry, test_classify_go_test) {
  ASSERT_TRUE(expect_supported_with("go test ./...", "rtk go"));
}

TEST(registry, test_classify_go_build) {
  ASSERT_TRUE(expect_supported_with("go build ./...", "rtk go"));
}

TEST(registry, test_classify_go_vet) {
  ASSERT_TRUE(expect_supported_with("go vet ./...", "rtk go"));
}

TEST(registry, test_golangci_global_grammar_matches_its_table) {
  using rtk::core::arg_tokenizer::assert_takes_value_table;
  using rtk::core::arg_tokenizer::TakesValueRow;
  using rtk::core::arg_tokenizer::TokenKind;
  using rtk::core::arg_tokenizer::ValueSpec;
  const TakesValueRow table[] = {
      {
          TokenKind::Long,
          {"color", "config", "cpu-profile-path", "mem-profile-path", "trace-path"},
          ValueSpec::value().claiming_dash_dash(),
      },
      {
          TokenKind::Short,
          {"c"},
          ValueSpec::solo_only().claiming_dash_dash(),
      },
  };
  assert_takes_value_table(detail::GOLANGCI_GLOBAL_GRAMMAR(), table);
}

// The full grammar of `parse_golangci_run_parts`, pinned case by case: what the
// hand-rolled scan this function replaced produced for each of these inputs.
TEST(registry, test_golangci_run_parts_grammar) {
  struct RunPartsCase {
    std::string_view cmd;
    std::optional<std::pair<std::string_view, std::string_view>> expected;
  };
  const RunPartsCase cases[] = {
      {"golangci-lint run", split_pair("", "run")},
      {"golangci-lint run ./...", split_pair("", "run ./...")},
      {"golangci run ./...", split_pair("", "run ./...")},
      {"golangci-lint -v run ./...", split_pair("-v", "run ./...")},
      {
          "golangci-lint --color never run ./...",
          split_pair("--color never", "run ./..."),
      },
      {
          "golangci-lint --color=never run ./...",
          split_pair("--color=never", "run ./..."),
      },
      {
          "golangci-lint --config=foo.yml run ./...",
          split_pair("--config=foo.yml", "run ./..."),
      },
      {
          "golangci-lint --config= run ./...",
          split_pair("--config=", "run ./..."),
      },
      {
          "golangci-lint -c a.yml run ./...",
          split_pair("-c a.yml", "run ./..."),
      },
      // Quoted value with a space, and an unquoted glob: both stay one word.
      {
          R"(golangci-lint --config "a path/x.yml" run ./...)",
          split_pair(R"(--config "a path/x.yml")", "run ./..."),
      },
      {
          "golangci-lint --config *.yml run ./...",
          split_pair("--config *.yml", "run ./..."),
      },
      // Cobra rejects a value-taking shorthand inside a cluster, so `-vc` does not
      // swallow a.yml -- which then reads as the subcommand and isn't `run`.
      {"golangci-lint -vc a.yml run ./...", std::nullopt},
      {
          "golangci-lint -cfoo.yml run ./...",
          split_pair("-cfoo.yml", "run ./..."),
      },
      {
          "golangci-lint --trace-path p run",
          split_pair("--trace-path p", "run"),
      },
      {
          "golangci-lint --mem-profile-path p --cpu-profile-path q run ./...",
          split_pair("--mem-profile-path p --cpu-profile-path q", "run ./..."),
      },
      {
          "golangci-lint -v -c a.yml run ./... --fix",
          split_pair("-v -c a.yml", "run ./... --fix"),
      },
      // pflag reads the `--` as --config's value, not as an end-of-options boundary.
      {
          "golangci-lint --config -- run ./...",
          split_pair("--config --", "run ./..."),
      },
      // A bare "-" is flag-like, not a subcommand.
      {"golangci-lint - run ./...", split_pair("-", "run ./...")},
      {"golangci-lint -- run ./...", std::nullopt},
      {"golangci-lint --unknown value run ./...", std::nullopt},
      {"golangci-lint --config", std::nullopt},
      {"golangci-lint --config a.yml version", std::nullopt},
      {"golangci-lint version", std::nullopt},
      {"golangci-lint fmt", std::nullopt},
      {"golangci-lint", std::nullopt},
      {"go build ./...", std::nullopt},
  };

  for (const RunPartsCase& c : cases) {
    const std::optional<detail::GolangciRunParts> parts = detail::parse_golangci_run_parts(c.cmd);
    std::optional<std::pair<std::string_view, std::string_view>> actual;
    if (parts.has_value()) actual = split_pair(parts->global_segment, parts->run_segment);
    EXPECT_EQ(actual, c.expected) << "parse of " << rtk::str::debug(c.cmd);
  }
}

TEST(registry, test_classify_golangci_lint) {
  ASSERT_TRUE(expect_supported_with("golangci-lint run", "rtk golangci-lint run"));
}

TEST(registry, test_classify_golangci_lint_with_flag_before_run) {
  ASSERT_TRUE(expect_supported_with("golangci-lint -v run ./...", "rtk golangci-lint run"));
}

TEST(registry, test_classify_golangci_lint_with_value_flag_before_run) {
  EXPECT_TRUE(
      expect_supported_with("golangci-lint --color never run ./...", "rtk golangci-lint run"));
}

TEST(registry, test_classify_golangci_lint_with_inline_value_flag_before_run) {
  EXPECT_TRUE(
      expect_supported_with("golangci-lint --color=never run ./...", "rtk golangci-lint run"));
}

TEST(registry, test_classify_golangci_lint_with_quoted_value_flag_before_run) {
  // A quoted global-flag value containing a space (`--config "a path/x.yml"`)
  // must not be split at the space inside the quotes: a whitespace-only,
  // quote-blind split yields "\"a" and "path/x.yml\"", which makes
  // parse_golangci_run_parts miss `run` entirely.
  EXPECT_TRUE(expect_supported_with(R"(golangci-lint --config "a path/x.yml" run ./...)",
                                    "rtk golangci-lint run"));
}

TEST(registry, test_classify_golangci_lint_quoted_subcommand_is_not_rewritten) {
  // The lexer's words keep their quotes, so a quoted `run` never equals the
  // keyword. Passthrough (unfiltered but correct), not a misrewrite.
  EXPECT_FALSE(is_supported(R"(golangci-lint "run" ./...)"));
}

TEST(registry, test_classify_golangci_lint_with_unquoted_glob_value_flag_before_run) {
  // An UNQUOTED global-flag value containing a shell metacharacter
  // (`--config *.yml`) must also stay one word. Routing this through the
  // full shell tokenize() (rather than a quote-aware but syntax-blind
  // word splitter) regressed this: tokenize() treats `*` as its own
  // Shellism token even outside quotes, splitting "*.yml" into "*" and
  // ".yml" and desyncing the flag-value-skip loop, which then reads
  // ".yml" where it expects "run" and misclassifies the whole command as
  // Unsupported.
  EXPECT_TRUE(
      expect_supported_with("golangci-lint --config *.yml run ./...", "rtk golangci-lint run"));
}

TEST(registry, test_classify_golangci_lint_with_inline_config_flag_before_run) {
  EXPECT_TRUE(
      expect_supported_with("golangci-lint --config=foo.yml run ./...", "rtk golangci-lint run"));
}

TEST(registry, test_classify_golangci_lint_bare_is_not_compact_wrapper) {
  EXPECT_FALSE(is_supported_with("golangci-lint", "rtk golangci-lint run"));
}

TEST(registry, test_classify_golangci_lint_other_subcommand_is_not_compact_wrapper) {
  EXPECT_FALSE(is_supported_with("golangci-lint version", "rtk golangci-lint run"));
}

TEST(registry, test_rewrite_go_test) {
  ASSERT_TRUE(expect_rewrites("go test ./...", "rtk go test ./..."));
}

TEST(registry, test_rewrite_go_build) {
  ASSERT_TRUE(expect_rewrites("go build ./...", "rtk go build ./..."));
}

TEST(registry, test_rewrite_go_vet) {
  ASSERT_TRUE(expect_rewrites("go vet ./...", "rtk go vet ./..."));
}

TEST(registry, test_rewrite_golangci_lint) {
  ASSERT_TRUE(expect_rewrites("golangci-lint run ./...", "rtk golangci-lint run ./..."));
}

TEST(registry, test_rewrite_golangci_lint_keeps_trailing_redirects) {
  // The redirect belongs to the shell, not to golangci-lint: dropping it
  // sends output meant for a file or /dev/null to the terminal.
  struct RedirectCase {
    std::string_view input;
    std::string_view expected;
  };
  for (const RedirectCase& c : {
           RedirectCase{"golangci-lint run 2>&1", "rtk golangci-lint run 2>&1"},
           RedirectCase{
               "golangci-lint run ./... >/dev/null",
               "rtk golangci-lint run ./... >/dev/null",
           },
           RedirectCase{
               "golangci-lint run 2>/dev/null",
               "rtk golangci-lint run 2>/dev/null",
           },
           RedirectCase{
               "golangci-lint run &>/dev/null",
               "rtk golangci-lint run &>/dev/null",
           },
           RedirectCase{
               "FOO=1 golangci-lint run 2>&1",
               "FOO=1 rtk golangci-lint run 2>&1",
           },
           RedirectCase{
               "golangci-lint --color never run ./... 2>&1",
               "rtk golangci-lint --color never run ./... 2>&1",
           },
           RedirectCase{
               "golangci-lint run ./... 2>&1 | tail -5",
               "rtk golangci-lint run ./... 2>&1 | tail -5",
           },
           // No space before the redirect: the boundary is kept exactly as
           // typed, so a word ending in digits is not turned into a
           // descriptor number and vice versa.
           RedirectCase{
               "golangci-lint run -c x.yml>/dev/null",
               "rtk golangci-lint run -c x.yml>/dev/null",
           },
           RedirectCase{
               "golangci-lint run ${PKG}2>/dev/null",
               "rtk golangci-lint run ${PKG}2>/dev/null",
           },
       }) {
    EXPECT_TRUE(expect_rewrites(c.input, c.expected)) << c.input;
  }
}

TEST(registry, test_rewrite_supported_commands_reattach_redirects_as_typed) {
  struct RedirectCase {
    std::string_view input;
    std::optional<std::string_view> expected;
  };
  for (const RedirectCase& c : {
           RedirectCase{
               "git status ${PKG}2>/dev/null",
               "rtk git status ${PKG}2>/dev/null",
           },
           RedirectCase{"git status 2>&1", "rtk git status 2>&1"},
           // gh's structured-output flags still skip the rewrite with a redirect.
           RedirectCase{"gh pr list --json number 2>&1", std::nullopt},
           RedirectCase{
               "vendor/bin/phpunit tests 2>&1",
               "rtk phpunit tests 2>&1",
           },
       }) {
    EXPECT_TRUE(expect_rewrites(c.input, c.expected)) << c.input;
  }
}

TEST(registry, test_rewrite_golangci_lint_with_flag_before_run) {
  ASSERT_TRUE(expect_rewrites("golangci-lint -v run ./...", "rtk golangci-lint -v run ./..."));
}

TEST(registry, test_rewrite_golangci_lint_with_value_flag_before_run) {
  EXPECT_TRUE(expect_rewrites("golangci-lint --color never run ./...",
                              "rtk golangci-lint --color never run ./..."));
}

TEST(registry, test_rewrite_golangci_lint_with_inline_value_flag_before_run) {
  EXPECT_TRUE(expect_rewrites("golangci-lint --color=never run ./...",
                              "rtk golangci-lint --color=never run ./..."));
}

TEST(registry, test_rewrite_golangci_lint_with_inline_config_flag_before_run) {
  EXPECT_TRUE(expect_rewrites("golangci-lint --config=foo.yml run ./...",
                              "rtk golangci-lint --config=foo.yml run ./..."));
}

TEST(registry, test_rewrite_env_prefixed_golangci_lint_with_value_flag_before_run) {
  EXPECT_TRUE(expect_rewrites("FOO=1 golangci-lint --color never run ./...",
                              "FOO=1 rtk golangci-lint --color never run ./..."));
}

TEST(registry, test_rewrite_env_prefixed_golangci_lint_with_inline_value_flag_before_run) {
  EXPECT_TRUE(expect_rewrites("FOO=1 golangci-lint --color=never run ./...",
                              "FOO=1 rtk golangci-lint --color=never run ./..."));
}

TEST(registry, test_rewrite_bare_golangci_lint_skips_compact_wrapper) {
  ASSERT_TRUE(expect_rewrites("golangci-lint", std::nullopt));
}

TEST(registry, test_rewrite_other_golangci_lint_subcommand_skips_compact_wrapper) {
  ASSERT_TRUE(expect_rewrites("golangci-lint version", std::nullopt));
}

// --- JS/TS tooling ---

TEST(registry, test_classify_lint) {
  const std::vector<std::string> commands = {
      "npm exec biome",
      "npm exec eslint",
      "npm rum biome",
      "npm rum eslint",
      "npm rum lint",
      "npm run biome",
      "npm run eslint",
      "npm run lint",
      "npm run-script biome",
      "npm run-script eslint",
      "npm run-script lint",
      "npm urn biome",
      "npm urn eslint",
      "npm urn lint",
      "npm x biome",
      "npm x eslint",
      "pnpm dlx biome",
      "pnpm dlx eslint",
      "pnpm exec biome",
      "pnpm exec eslint",
      "pnpm run biome",
      "pnpm run eslint",
      "pnpm run lint",
      "pnpm run-script biome",
      "pnpm run-script eslint",
      "pnpm run-script lint",
      "npm biome",
      "npm eslint",
      "npm lint",
      "npx biome",
      "npx eslint",
      "npx lint",
      "pnpm biome",
      "pnpm eslint",
      "pnpm lint",
      "pnpx biome",
      "pnpx eslint",
      "pnpx lint",
      "biome",
      "eslint",
      "lint",
  };
  for (const std::string& command : commands) {
    EXPECT_TRUE(expect_supported_with(command, "rtk lint")) << "Failed for command: " << command;
  }
}

TEST(registry, test_rewrite_lint) {
  const std::vector<std::string> commands = {
      "npm exec biome",
      "npm exec eslint",
      "npm rum biome",
      "npm rum eslint",
      "npm rum lint",
      "npm run biome",
      "npm run eslint",
      "npm run lint",
      "npm run-script biome",
      "npm run-script eslint",
      "npm run-script lint",
      "npm urn biome",
      "npm urn eslint",
      "npm urn lint",
      "npm x biome",
      "npm x eslint",
      "pnpm dlx biome",
      "pnpm dlx eslint",
      "pnpm exec biome",
      "pnpm exec eslint",
      "pnpm run biome",
      "pnpm run eslint",
      "pnpm run lint",
      "pnpm run-script biome",
      "pnpm run-script eslint",
      "pnpm run-script lint",
      "npm biome",
      "npm eslint",
      "npm lint",
      "npx biome",
      "npx eslint",
      "npx lint",
      "pnpm biome",
      "pnpm eslint",
      "pnpm lint",
      "pnpx biome",
      "pnpx eslint",
      "pnpx lint",
      "biome",
      "eslint",
      "lint",
  };
  for (const std::string& command : commands) {
    EXPECT_TRUE(expect_rewrites(command, "rtk lint")) << "Failed for command: " << command;
  }
}

TEST(registry, test_classify_jest) {
  const std::vector<std::string> commands = {
      "jest run",
      "jest",
      "npm exec jest run",
      "npm exec jest",
      "npm jest run",
      "npm jest",
      "npm rum jest run",
      "npm rum jest",
      "npm run jest run",
      "npm run jest",
      "npm run-script jest run",
      "npm run-script jest",
      "npm urn jest run",
      "npm urn jest",
      "npm x jest run",
      "npm x jest",
      "npx jest run",
      "npx jest",
      "pnpm dlx jest run",
      "pnpm dlx jest",
      "pnpm exec jest run",
      "pnpm exec jest",
      "pnpm jest run",
      "pnpm jest",
      "pnpm run jest run",
      "pnpm run jest",
      "pnpm run-script jest run",
      "pnpm run-script jest",
      "pnpx jest run",
      "pnpx jest",
  };
  for (const std::string& command : commands) {
    EXPECT_TRUE(expect_supported_with(command, "rtk jest")) << "Failed for command: " << command;
  }
}

TEST(registry, test_rewrite_jest) {
  const std::vector<std::string> commands = {
      "jest run",
      "jest",
      "npm exec jest run",
      "npm exec jest",
      "npm jest run",
      "npm jest",
      "npm rum jest run",
      "npm rum jest",
      "npm run jest run",
      "npm run jest",
      "npm run-script jest run",
      "npm run-script jest",
      "npm urn jest run",
      "npm urn jest",
      "npm x jest run",
      "npm x jest",
      "npx jest run",
      "npx jest",
      "pnpm dlx jest run",
      "pnpm dlx jest",
      "pnpm exec jest run",
      "pnpm exec jest",
      "pnpm jest run",
      "pnpm jest",
      "pnpm run jest run",
      "pnpm run jest",
      "pnpm run-script jest run",
      "pnpm run-script jest",
      "pnpx jest run",
      "pnpx jest",
  };
  for (const std::string& command : commands) {
    EXPECT_TRUE(expect_rewrites(command, "rtk jest")) << "Failed for command: " << command;
  }
}

TEST(registry, test_classify_vitest) {
  const std::vector<std::string> commands = {
      "npm exec vitest run",
      "npm exec vitest",
      "npm rum vitest run",
      "npm rum vitest",
      "npm run vitest run",
      "npm run vitest",
      "npm run-script vitest run",
      "npm run-script vitest",
      "npm urn vitest run",
      "npm urn vitest",
      "npm vitest run",
      "npm vitest",
      "npm x vitest run",
      "npm x vitest",
      "npx vitest run",
      "npx vitest",
      "pnpm dlx vitest run",
      "pnpm dlx vitest",
      "pnpm exec vitest run",
      "pnpm exec vitest",
      "pnpm run vitest run",
      "pnpm run vitest",
      "pnpm run-script vitest run",
      "pnpm run-script vitest",
      "pnpm vitest run",
      "pnpm vitest",
      "pnpx vitest run",
      "pnpx vitest",
      "vitest run",
      "vitest",
  };
  for (const std::string& command : commands) {
    EXPECT_TRUE(expect_supported_with(command, "rtk vitest")) << "Failed for command: " << command;
  }
}

TEST(registry, test_rewrite_vitest) {
  const std::vector<std::string> commands = {
      "npm exec vitest run",
      "npm exec vitest",
      "npm rum vitest run",
      "npm rum vitest",
      "npm run vitest run",
      "npm run vitest",
      "npm run-script vitest run",
      "npm run-script vitest",
      "npm urn vitest run",
      "npm urn vitest",
      "npm vitest run",
      "npm vitest",
      "npm x vitest run",
      "npm x vitest",
      "npx vitest run",
      "npx vitest",
      "pnpm dlx vitest run",
      "pnpm dlx vitest",
      "pnpm exec vitest run",
      "pnpm exec vitest",
      "pnpm run vitest run",
      "pnpm run vitest",
      "pnpm run-script vitest run",
      "pnpm run-script vitest",
      "pnpm vitest run",
      "pnpm vitest",
      "pnpx vitest run",
      "pnpx vitest",
      "vitest run",
      "vitest",
  };
  for (const std::string& command : commands) {
    EXPECT_TRUE(expect_rewrites(command, "rtk vitest")) << "Failed for command: " << command;
  }
}

TEST(registry, test_classify_prisma) {
  const std::vector<std::string> commands = {
      "npm exec prisma", "npm rum prisma",
      "npm run prisma",  "npm run-script prisma",
      "npm urn prisma",  "npm x prisma",
      "pnpm dlx prisma", "pnpm exec prisma",
      "pnpm run prisma", "pnpm run-script prisma",
      "npm prisma",      "npx prisma",
      "pnpm prisma",     "pnpx prisma",
      "prisma",
  };
  for (const std::string& command : commands) {
    EXPECT_TRUE(expect_supported_with(fmt::format("{} migrate dev", command), "rtk prisma"))
        << "Failed for command: " << command;
  }
}

TEST(registry, test_rewrite_prisma) {
  const std::vector<std::string> commands = {
      "npm exec prisma", "npm rum prisma",
      "npm run prisma",  "npm run-script prisma",
      "npm urn prisma",  "npm x prisma",
      "pnpm dlx prisma", "pnpm exec prisma",
      "pnpm run prisma", "pnpm run-script prisma",
      "npm prisma",      "npx prisma",
      "pnpm prisma",     "pnpx prisma",
      "prisma",
  };
  for (const std::string& command : commands) {
    EXPECT_TRUE(expect_rewrites(fmt::format("{} migrate dev", command), "rtk prisma migrate dev"))
        << "Failed for command: " << command;
  }
}

TEST(registry, test_rewrite_prettier) {
  const std::vector<std::string> commands = {
      "npm exec prettier", "npm rum prettier",
      "npm run prettier",  "npm run-script prettier",
      "npm urn prettier",  "npm x prettier",
      "pnpm dlx prettier", "pnpm exec prettier",
      "pnpm run prettier", "pnpm run-script prettier",
      "npm prettier",      "npx prettier",
      "pnpm prettier",     "pnpx prettier",
      "prettier",
  };
  for (const std::string& command : commands) {
    EXPECT_TRUE(
        expect_rewrites(fmt::format("{} --check src/", command), "rtk prettier --check src/"))
        << "Failed for command: " << command;
  }
}

TEST(registry, test_rewrite_pnpm_command) {
  const std::vector<std::string> commands = {
      "exec", "i", "install", "list", "ls", "outdated", "run", "run-script",
  };
  for (const std::string& command : commands) {
    EXPECT_TRUE(
        expect_rewrites(fmt::format("pnpm {}", command), fmt::format("rtk pnpm {}", command)))
        << "Failed for command: pnpm " << command;
  }
}

TEST(registry, test_rewrite_npm_bare_subcommand) {
  const std::vector<std::string> commands = {"exec", "run", "run-script", "x"};
  for (const std::string& command : commands) {
    EXPECT_TRUE(expect_rewrites(fmt::format("npm {}", command), fmt::format("rtk npm {}", command)))
        << "Failed for bare command: npm " << command;
  }
}

TEST(registry, test_rewrite_npm_with_args) {
  ASSERT_TRUE(expect_rewrites("npm run test", "rtk npm run test"));
  ASSERT_TRUE(expect_rewrites("npm exec vitest", "rtk vitest"));
}

TEST(registry, test_rewrite_npx) {
  ASSERT_TRUE(expect_rewrites("npx svgo", "rtk npx svgo"));
}

// --- Gradle ---

TEST(registry, test_classify_gradlew) {
  ASSERT_TRUE(expect_supported_with("./gradlew assembleDebug", "rtk gradlew"));
}

TEST(registry, test_classify_gradlew_no_dot_slash) {
  ASSERT_TRUE(expect_supported_with("gradlew build", "rtk gradlew"));
}

TEST(registry, test_classify_gradlew_bat) {
  ASSERT_TRUE(expect_supported_with("gradlew.bat clean", "rtk gradlew"));
}

TEST(registry, test_classify_gradle) {
  ASSERT_TRUE(expect_supported_with("gradle build", "rtk gradlew"));
}

TEST(registry, test_rewrite_gradlew) {
  ASSERT_TRUE(expect_rewrites("./gradlew assembleDebug", "rtk gradlew assembleDebug"));
}

TEST(registry, test_rewrite_gradlew_no_dot_slash) {
  ASSERT_TRUE(expect_rewrites("gradlew build", "rtk gradlew build"));
}

TEST(registry, test_rewrite_gradlew_bat) {
  ASSERT_TRUE(expect_rewrites("gradlew.bat clean", "rtk gradlew clean"));
}

TEST(registry, test_rewrite_gradle) {
  ASSERT_TRUE(expect_rewrites("gradle build", "rtk gradlew build"));
}

TEST(registry, test_rewrite_gradlew_test_savings) {
  EXPECT_TRUE(expect_classify("./gradlew test",
                              supported_with("rtk gradlew", "Build", 90.0, RtkStatus::Existing)));
}

TEST(registry, test_rewrite_sbt_test_only) {
  ASSERT_TRUE(
      expect_rewrites("sbt testOnly com.example.MySpec", "rtk sbt testOnly com.example.MySpec"));
  EXPECT_TRUE(expect_rewrites(R"(sbt "testOnly com.example.MySpec")",
                              R"(rtk sbt "testOnly com.example.MySpec")"));
  EXPECT_TRUE(expect_rewrites(R"(sbt "testOnly *MySpec -- -z foo")",
                              R"(rtk sbt "testOnly *MySpec -- -z foo")"));
  ASSERT_TRUE(expect_rewrites("sbt testQuick", "rtk sbt testQuick"));
}

TEST(registry, test_rewrite_sbt_does_not_match_unrelated_tasks) {
  ASSERT_TRUE(expect_rewrites("sbt testify", std::nullopt));
  ASSERT_TRUE(expect_rewrites(R"(sbt "test:compile")", std::nullopt));
}

// --- Maven ---

TEST(registry, test_classify_mvn_test) {
  ASSERT_TRUE(expect_supported_with("mvn test", "rtk mvn"));
}

TEST(registry, test_classify_mvn_integration_test) {
  ASSERT_TRUE(expect_supported_with("mvn integration-test", "rtk mvn"));
}

TEST(registry, test_classify_mvn_flags_before_goal) {
  ASSERT_TRUE(expect_supported_with("mvn -B -DskipTests=false clean install", "rtk mvn"));
}

TEST(registry, test_classify_mvnw_wrapper) {
  ASSERT_TRUE(expect_supported_with("./mvnw verify", "rtk mvn"));
}

TEST(registry, test_classify_mvnw_cmd_wrapper) {
  ASSERT_TRUE(expect_supported_with("mvnw.cmd package", "rtk mvn"));
}

TEST(registry, test_classify_mvn_clean_bypassed) {
  // `clean` deliberately excluded from the alternation to avoid 0-overhead fork.
  EXPECT_FALSE(is_supported_with("mvn clean", "rtk mvn"));
}

TEST(registry, test_classify_mvn_site_bypassed) {
  EXPECT_FALSE(is_supported_with("mvn site", "rtk mvn"));
}

TEST(registry, test_classify_mvn_plugin_goal_bypassed) {
  EXPECT_FALSE(is_supported_with("mvn dependency:tree", "rtk mvn"));
}

TEST(registry, test_classify_mvn_bare_bypassed) {
  EXPECT_FALSE(is_supported_with("mvn", "rtk mvn"));
}

TEST(registry, test_classify_mvn_version_bypassed) {
  EXPECT_FALSE(is_supported_with("mvn --version", "rtk mvn"));
}

TEST(registry, test_rewrite_mvn_clean_install) {
  ASSERT_TRUE(expect_rewrites("mvn -B clean install", "rtk mvn -B clean install"));
}

TEST(registry, test_rewrite_mvnw_test) {
  ASSERT_TRUE(expect_rewrites("./mvnw test", "rtk mvn test"));
}

// rtk-ai/rtk#3184 — `mvnd` must route to `rtk mvnd`, never `rtk mvn`,
// so the daemon binary is the one that actually runs.
TEST(registry, test_rewrite_mvnd_clean_install) {
  ASSERT_TRUE(expect_rewrites("mvnd clean install", "rtk mvnd clean install"));
}

TEST(registry, test_classify_mvnd_test) {
  ASSERT_TRUE(expect_supported_with("mvnd test", "rtk mvnd"));
}

// Upstream PR #3199 review, finding 5 — `mvnd.cmd` (mvnd's Windows
// wrapper) must classify and rewrite to `rtk mvnd`, mirroring how the
// mvn rule handles `mvnw.cmd`. `^mvnd\b` alone matches the `.` boundary
// but can't then reach `\s+(compile|...)`, so it silently classified
// as unsupported before `mvnd.cmd` was added to the pattern.
TEST(registry, test_classify_mvnd_cmd_wrapper) {
  ASSERT_TRUE(expect_supported_with("mvnd.cmd package", "rtk mvnd"));
}

TEST(registry, test_rewrite_mvnd_cmd_clean_install) {
  ASSERT_TRUE(expect_rewrites("mvnd.cmd clean install", "rtk mvnd clean install"));
}

// --- Compound operator edge cases ---

TEST(registry, test_rewrite_compound_or) {
  // `||` fallback: left rewritten, right rewritten
  ASSERT_TRUE(expect_rewrites("cargo test || cargo build", "rtk cargo test || rtk cargo build"));
}

TEST(registry, test_rewrite_compound_semicolon) {
  ASSERT_TRUE(expect_rewrites("git status; cargo test", "rtk git status; rtk cargo test"));
}

TEST(registry, test_rewrite_compound_preserves_quoted_assignment_data) {
  const std::string_view command =
      R"(D='# shellcheck disable=SC2034  # comment'; for f in hooks/*.sh; do sed -i '' -e "s|^TS_BACKUP=|${D}\nTS_BACKUP=|" "$f"; done)";

  ASSERT_TRUE(expect_rewrites(command, std::nullopt)) << command;
}

TEST(registry, test_rewrite_compound_only_rewrites_commands_outside_assignment_quotes) {
  const std::string_view command = "D='# shellcheck | git status; $(whoami)' ; cargo test";

  ASSERT_TRUE(expect_rewrites(command, "D='# shellcheck | git status; $(whoami)' ; rtk cargo test"))
      << command;
}

TEST(registry, test_rewrite_compound_preserves_double_quoted_assignment_data) {
  const std::string_view command = R"(D="run shellcheck later"; git status)";

  ASSERT_TRUE(expect_rewrites(command, R"(D="run shellcheck later"; rtk git status)")) << command;
}

TEST(registry, test_rewrite_compound_preserves_double_quoted_prose_assignment) {
  const std::string_view command =
      R"(T="chore(skills): make every Pocock skill model-invocable"; echo "len=${#T}")";

  ASSERT_TRUE(expect_rewrites(command, std::nullopt)) << command;
}

TEST(registry, test_rewrite_compound_preserves_single_quoted_prose_assignment) {
  const std::string_view command = R"(T='please make a cake'; printf '%s' "$T")";

  ASSERT_TRUE(expect_rewrites(command, std::nullopt)) << command;
}

TEST(registry, test_rewrite_compound_preserves_quoted_git_diff_with_argument) {
  const std::string_view command = "X='git diff --stat'; cargo test";

  ASSERT_TRUE(expect_rewrites(command, "X='git diff --stat'; rtk cargo test")) << command;
}

TEST(registry, test_rewrite_compound_preserves_embedded_quoted_git_diff) {
  const std::string_view command = "X='a git diff --stat b'; echo hi";

  ASSERT_TRUE(expect_rewrites(command, std::nullopt)) << command;
}

TEST(registry, test_rewrite_compound_preserves_bare_quoted_git_diff) {
  const std::string_view command = "X='git diff'; echo hi";

  ASSERT_TRUE(expect_rewrites(command, std::nullopt)) << command;
}

TEST(registry, test_rewrite_single_preserves_inline_title_prose) {
  const std::string_view command =
      R"(gh pr edit 1476 --title "chore(skills): make every Pocock skill model-invocable")";

  EXPECT_TRUE(expect_rewrites(
      command,
      R"(rtk gh pr edit 1476 --title "chore(skills): make every Pocock skill model-invocable")"));
}

TEST(registry, test_rewrite_compound_preserves_title_before_gh_edit) {
  const std::string_view command =
      R"(T="chore(skills): make every Pocock skill model-invocable"; echo "len=${#T}"; [ ${#T} -le 100 ] && gh pr edit 1476 --title "$T")";

  EXPECT_TRUE(expect_rewrites(
      command,
      R"(T="chore(skills): make every Pocock skill model-invocable"; echo "len=${#T}"; [ ${#T} -le 100 ] && rtk gh pr edit 1476 --title "$T")"));
}

TEST(registry, test_rewrite_compound_pipe_raw_filter) {
  // Producers stay raw; only a pipeline-safe final stage is rewritten.
  ASSERT_TRUE(expect_rewrites("cargo test | grep FAILED", "cargo test | rtk grep FAILED"));
}

TEST(registry, test_rewrite_compound_pipe_git_grep) {
  ASSERT_TRUE(expect_rewrites("git log -10 | grep feat", "git log -10 | rtk grep feat"));
}

TEST(registry, test_rewrite_compound_four_segments) {
  EXPECT_TRUE(expect_rewrites(
      "cargo fmt --all && cargo clippy && cargo test && git status",
      "rtk cargo fmt --all && rtk cargo clippy && rtk cargo test && rtk git status"));
}

TEST(registry, test_rewrite_compound_mixed_supported_unsupported) {
  // unsupported segments stay raw
  ASSERT_TRUE(expect_rewrites("cargo test && htop", "rtk cargo test && htop"));
}

TEST(registry, test_rewrite_compound_all_unsupported_returns_none) {
  // No rewrite at all: returns None
  ASSERT_TRUE(expect_rewrites("htop && top", std::nullopt));
}

// --- sudo / env prefix + rewrite ---

TEST(registry, test_rewrite_sudo_passthrough) {
  // sudo commands are not rewritten (#146): `sudo rtk …` would fail under
  // root's secure_path / run rtk as root. They pass through unchanged.
  ASSERT_TRUE(expect_rewrites("sudo docker ps", std::nullopt));
  ASSERT_TRUE(expect_rewrites("sudo -u root docker ps", std::nullopt));
  ASSERT_TRUE(expect_rewrites("sudo git status", std::nullopt));
  // The passthrough must also survive an env prefix in front of sudo, a bare
  // `sudo`, and must not catch `sudoedit` (#3569's motivating cases).
  ASSERT_TRUE(expect_rewrites("FOO=1 sudo docker ps", std::nullopt));
  ASSERT_TRUE(expect_rewrites("env FOO=1 sudo docker ps", std::nullopt));
  ASSERT_TRUE(expect_rewrites("sudo", std::nullopt));
  ASSERT_TRUE(expect_rewrites("sudoedit /etc/hosts", std::nullopt));
}

TEST(registry, test_rewrite_env_var_prefix) {
  EXPECT_TRUE(expect_rewrites("GIT_SSH_COMMAND=ssh git push origin main",
                              "GIT_SSH_COMMAND=ssh rtk git push origin main"));
}

// --- find with native flags ---

TEST(registry, test_rewrite_find_with_flags) {
  ASSERT_TRUE(expect_rewrites("find . -name '*.rs' -type f", "rtk find . -name '*.rs' -type f"));
}

TEST(registry, test_all_rules_are_complete) {
  for (const RtkRule& rule : rtk::discover::rules::RULES) {
    EXPECT_FALSE(rule.pattern.empty()) << "Rule '" << rule.rtk_cmd << "' has empty pattern";
    EXPECT_FALSE(rule.rtk_cmd.empty()) << "Rule with empty rtk_cmd found";
    EXPECT_TRUE(rule.rtk_cmd.starts_with("rtk "))
        << "rtk_cmd '" << rule.rtk_cmd << "' must start with 'rtk '";
    EXPECT_FALSE(rule.rewrite_prefixes.empty())
        << "Rule '" << rule.rtk_cmd << "' has no rewrite_prefixes";
  }
}

// --- exclude_commands (#243) ---

TEST(registry, test_rewrite_excludes_curl) {
  const std::vector<std::string> excluded = {"curl"};
  ASSERT_TRUE(expect_rewrites("curl https://api.example.com/health", std::nullopt, excluded));
}

TEST(registry, test_rewrite_exclude_does_not_affect_other_commands) {
  const std::vector<std::string> excluded = {"curl"};
  ASSERT_TRUE(expect_rewrites("git status", "rtk git status", excluded));
}

TEST(registry, test_rewrite_empty_excludes_rewrites_curl) {
  const std::vector<std::string> excluded = {};
  EXPECT_TRUE(rewrite_command_no_prefixes("curl https://api.example.com", excluded).has_value());
}

TEST(registry, test_rewrite_compound_partial_exclude) {
  // curl excluded but git still rewrites
  const std::vector<std::string> excluded = {"curl"};
  EXPECT_TRUE(expect_rewrites("git status && curl https://api.example.com",
                              "rtk git status && curl https://api.example.com", excluded));
}

TEST(registry, test_exclude_env_prefixed_command) {
  const std::vector<std::string> excluded = {"psql"};
  ASSERT_TRUE(expect_rewrites("PGPASSWORD=postgres psql -h localhost", std::nullopt, excluded));
}

TEST(registry, test_exclude_subcommand_pattern) {
  const std::vector<std::string> excluded = {"git push"};
  ASSERT_TRUE(expect_rewrites("git push origin main", std::nullopt, excluded));
}

TEST(registry, test_exclude_cargo_command_covers_toolchain_and_global_prefixes) {
  for (const char* command : {
           "cargo test",
           "cargo +stable test",
           "cargo --locked test",
           R"(cargo --config 'build.rustflags=["--cfg", "demo"]' test --lib)",
           "cargo +nightly -Zunstable-options -C 'some path' test",
           "cargo\t+stable\ttest --lib",
           "cargo +stable 'te'\"st\" --lib",
           "RUSTUP_TOOLCHAIN=nightly cargo +stable test",
       }) {
    EXPECT_TRUE(expect_rewrites(command, std::nullopt, {"cargo test"})) << command;
  }
  for (const char* command : {"cargo +stable check", "cargo --config test check"}) {
    EXPECT_TRUE(expect_rewrites(command, fmt::format("rtk {}", command), {"cargo test"}))
        << command;
  }
  ASSERT_TRUE(expect_rewrites("cargo +stable test", std::nullopt, {"cargo +stable test"}));
}

TEST(registry, test_exclude_cargo_arguments_keep_their_raw_spelling) {
  struct CargoCase {
    std::string_view pattern;
    std::string_view command;
    bool excluded;
  };
  for (const CargoCase& c : {
           CargoCase{"^cargo test$", "cargo +stable test", true},
           CargoCase{"^cargo test$", "cargo +stable test --lib", false},
           CargoCase{"cargo test --lib", "cargo --locked test --lib", true},
           CargoCase{"cargo test --lib", "cargo --locked test --bins", false},
           CargoCase{"^cargo test  --lib$", "cargo +stable test  --lib", true},
           CargoCase{
               "^cargo test --package 'some package'$",
               "cargo --locked test --package 'some package'",
               true,
           },
           CargoCase{
               "^cargo test --package 'some package'$",
               R"(cargo --locked test --package "some package")",
               false,
           },
           CargoCase{
               "^cargo test$",
               "cargo +nightly -Zunstable-options -C 'some path' test",
               true,
           },
       }) {
    const std::optional<std::string> expected =
        !c.excluded ? std::optional<std::string>(fmt::format("rtk {}", c.command)) : std::nullopt;
    EXPECT_EQ(rewrite_command_no_prefixes(c.command, {std::string(c.pattern)}), expected)
        << "exclude pattern `" << c.pattern << "`, command " << rtk::str::debug(c.command);
  }
}

TEST(registry, test_exclude_regex_pattern) {
  const std::vector<std::string> excluded = {"^curl"};
  ASSERT_TRUE(expect_rewrites("curl http://example.com", std::nullopt, excluded));
}

TEST(registry, test_exclude_invalid_regex_fallback) {
  const std::vector<std::string> excluded = {"curl["};
  EXPECT_TRUE(rewrite_command_no_prefixes("curl http://example.com", excluded).has_value());
}

TEST(registry, test_exclude_covers_php_wrapper_forms) {
  // The rewrite path normalizes `php` + ini flags, `./`, and vendor/composer
  // bin dirs; the exclusion must see the same canonical form.
  struct PhpCase {
    std::string_view pattern;
    std::string_view cmd;
  };
  for (const PhpCase& c : {
           PhpCase{"phpunit", "vendor/bin/phpunit tests/"},
           PhpCase{"phpunit", "php vendor/bin/phpunit tests/"},
           PhpCase{"phpunit", "php bin/phpunit"},
           PhpCase{"phpstan", "php vendor/bin/phpstan analyse src"},
       }) {
    EXPECT_TRUE(expect_rewrites(c.cmd, std::nullopt, {std::string(c.pattern)}))
        << "expected `" << c.cmd << "` to be excluded by `" << c.pattern << "`";
  }
  // A different PHP tool is untouched.
  EXPECT_TRUE(
      rewrite_command_no_prefixes("php vendor/bin/phpstan analyse src", {"phpunit"}).has_value());
}

TEST(registry, test_exclude_matches_wrapper_invoked_form) {
  // #243: the README example, across every form that reaches `rtk playwright`.
  const std::vector<std::string> excluded = {"playwright"};
  for (const char* cmd : {
           "playwright test",
           "npx playwright test",
           "pnpm exec playwright test",
           "pnpm dlx playwright test",
       }) {
    EXPECT_TRUE(expect_rewrites(cmd, std::nullopt, excluded))
        << "expected `" << cmd << "` to be excluded";
  }
}

TEST(registry, test_exclude_covers_interpreter_and_path_forms) {
  // #3035: the interpreter form, and the path forms noted in #1053.
  struct FormCase {
    std::string_view pattern;
    std::string_view cmd;
  };
  for (const FormCase& c : {
           FormCase{"pytest", "python3 -m pytest tests/ -q"},
           FormCase{"pytest", "python -m pytest tests/"},
           FormCase{"mypy", "python -m mypy ."},
           FormCase{"gradlew", "./gradlew assembleDebug"},
           FormCase{"phpunit", "vendor/bin/phpunit tests/"},
           FormCase{"rspec", "bundle exec rspec"},
       }) {
    EXPECT_TRUE(expect_rewrites(c.cmd, std::nullopt, {std::string(c.pattern)}))
        << "expected `" << c.cmd << "` to be excluded by `" << c.pattern << "`";
  }
}

TEST(registry, test_exclude_covers_wrapper_when_tool_name_differs_from_target) {
  // `eslint` and `biome` both resolve to `rtk lint`, so matching the resolved
  // target instead of the peeled command would miss the wrapper form entirely.
  const std::vector<std::string> excluded = {"eslint"};
  ASSERT_TRUE(expect_rewrites("eslint .", std::nullopt, excluded));
  ASSERT_TRUE(expect_rewrites("npx eslint .", std::nullopt, excluded));
  // ...and does not reach the other tool sharing that target.
  EXPECT_TRUE(rewrite_command_no_prefixes("npx biome check .", excluded).has_value());
}

TEST(registry, test_exclude_keeps_arguments_so_anchored_regex_still_narrows) {
  // An end-anchored entry exists to exclude the bare invocation only. Peeling
  // must not drop the arguments, or `^ls$` would swallow every `ls`.
  {
    const std::vector<std::string> excluded = {"^ls$"};
    EXPECT_TRUE(expect_rewrites("ls", std::nullopt, excluded));
    EXPECT_TRUE(rewrite_command_no_prefixes("ls -la", excluded).has_value());
  }

  // The same anchoring works through a wrapper.
  {
    const std::vector<std::string> excluded = {"^pytest "};
    EXPECT_TRUE(expect_rewrites("python3 -m pytest tests/", std::nullopt, excluded));
  }
}

TEST(registry, test_exclude_does_not_widen_across_tools_sharing_a_target) {
  // Entries name the tool the user types, not rtk's internal command, so an
  // entry must not leak to every tool routed to the same filter.
  struct WidenCase {
    std::string_view pattern;
    std::string_view cmd;
  };
  for (const WidenCase& c : {
           WidenCase{"read", "cat foo.txt"},
           WidenCase{"lint", "eslint ."},
           WidenCase{"lint", "biome check ."},
           WidenCase{"git", "yadm status"},
       }) {
    EXPECT_TRUE(rewrite_command_no_prefixes(c.cmd, {std::string(c.pattern)}).has_value())
        << "`" << c.cmd << "` must not be excluded by `" << c.pattern << "`";
  }
}

TEST(registry, test_exclude_peeled_form_is_exact_token) {
  const std::vector<std::string> excluded = {"go"};
  EXPECT_TRUE(rewrite_command_no_prefixes("golangci-lint run ./...", excluded).has_value());
  ASSERT_TRUE(expect_rewrites("go build ./...", std::nullopt, excluded));
  // A rule whose prefix carries a subcommand keeps it, so `golangci-lint run`
  // does not collapse to `run`.
  ASSERT_TRUE(expect_rewrites("golangci-lint run ./...", std::nullopt, {"golangci-lint"}));
}

TEST(registry, test_exclude_subcommand_pattern_stays_narrow) {
  const std::vector<std::string> excluded = {"git push"};
  ASSERT_TRUE(expect_rewrites("git push origin main", std::nullopt, excluded));
  ASSERT_TRUE(expect_rewrites("git status", "rtk git status", excluded));
}

TEST(registry, test_exclude_does_not_substring_match) {
  const std::vector<std::string> excluded = {"go"};
  EXPECT_TRUE(rewrite_command_no_prefixes("golangci-lint run ./...", excluded).has_value());
}

TEST(registry, test_exclude_does_not_match_hyphenated_command) {
  const std::vector<std::string> excluded = {"golangci"};
  EXPECT_TRUE(rewrite_command_no_prefixes("golangci-lint run ./...", excluded).has_value());
}

TEST(registry, test_exclude_empty_pattern_ignored) {
  const std::vector<std::string> excluded = {""};
  EXPECT_TRUE(rewrite_command_no_prefixes("git status", excluded).has_value());
}

TEST(registry, test_exclude_bare_anchor_ignored) {
  const std::vector<std::string> excluded = {"^"};
  EXPECT_TRUE(rewrite_command_no_prefixes("git status", excluded).has_value());
}

TEST(registry, test_all_patterns_are_valid_regex) {
  for (size_t i = 0; i < rtk::discover::rules::RULES.size(); ++i) {
    const RtkRule& rule = rtk::discover::rules::RULES[i];
    EXPECT_TRUE(rtk::Regex::new_(rule.pattern).is_ok())
        << "RULES[" << i << "] (" << rule.rtk_cmd << ") has invalid pattern '" << rule.pattern
        << "'";
  }
}

// --- #196: gh --json/--jq/--template passthrough ---

TEST(registry, test_rewrite_gh_json_skipped) {
  ASSERT_TRUE(expect_rewrites("gh pr list --json number,title", std::nullopt));
}

TEST(registry, test_rewrite_gh_jq_skipped) {
  ASSERT_TRUE(expect_rewrites("gh pr list --json number --jq '.[].number'", std::nullopt));
}

TEST(registry, test_rewrite_gh_template_skipped) {
  ASSERT_TRUE(expect_rewrites("gh pr view 42 --template '{{.title}}'", std::nullopt));
}

TEST(registry, test_rewrite_gh_api_json_skipped) {
  ASSERT_TRUE(expect_rewrites("gh api repos/owner/repo --jq '.name'", std::nullopt));
}

TEST(registry, test_rewrite_gh_without_json_still_works) {
  ASSERT_TRUE(expect_rewrites("gh pr list", "rtk gh pr list"));
}

// --- #508: RTK_DISABLED detection helpers ---

// The variable is an assignment word of the prefix, not text anywhere in it: a quoted
// value that mentions it, or a name that merely ends with it, disables nothing.
TEST(registry, test_prefix_contains_rtk_disabled_reads_words) {
  for (const char* prefix : {
           "env RTK_DISABLED=1 ",
           "FOO='a b' RTK_DISABLED=1 ",
           "FOO=1 RTK_DISABLED=1 ",
           "RTK_DISABLED+=1 ",
           "RTK_DISABLED= ",
           "RTK_DISABLED='1 2' ",
           "RTK_DISABLED=1 ",
           "RTK_DISABLED=1\\ 2 ",
       }) {
    EXPECT_TRUE(prefix_contains_rtk_disabled(prefix)) << rtk::str::debug(prefix);
  }
  for (const char* prefix : {
           "",
           "\"RTK_DISABLED=1\" ",
           R"(MSG="use RTK_DISABLED=1" FOO=1 )",
           "MSG='use RTK_DISABLED=1'",
           "MSG='use RTK_DISABLED=1' ",
           "MSG=use\\ RTK_DISABLED=1 ",
           "NOT_RTK_DISABLED=1 ",
       }) {
    EXPECT_FALSE(prefix_contains_rtk_disabled(prefix)) << rtk::str::debug(prefix);
  }
}

TEST(registry, test_strip_disabled_prefix) {
  EXPECT_EQ(strip_disabled_prefix("RTK_DISABLED=1 git status"),
            split_pair("RTK_DISABLED=1 ", "git status"));
  EXPECT_EQ(strip_disabled_prefix("FOO=1 RTK_DISABLED=1 cargo test"),
            split_pair("FOO=1 RTK_DISABLED=1 ", "cargo test"));
  EXPECT_EQ(strip_disabled_prefix("git status"), split_pair("", "git status"));
  // Rewrite helper still does not strip sudo (see `split_env_prefix` / #146).
  EXPECT_EQ(strip_disabled_prefix("sudo RTK_DISABLED=1 docker ps"),
            split_pair("", "sudo RTK_DISABLED=1 docker ps"));
}

// An array, a substitution and an expansion hold blanks the way a quote does, and reading
// them is the lexer's job. For a name this change adds the rewrite does not guess where the
// value ends: it finds no assignment, and leaves the line alone rather than edit inside it.
TEST(registry, test_the_rewrite_leaves_an_array_or_expansion_value_alone) {
  for (const char* cmd : {
           "a+=(git diff --stat)",
           "a=$(case x in a) git status;; esac) git diff",
           "a=${X} git status",
           "a=(git diff --stat)",
           "x=$(git diff --stat) git status",
           "x=${y:-git diff x}",
           "x=`git diff --stat`",
       }) {
    EXPECT_EQ(split_env_prefix(cmd), split_pair("", cmd)) << cmd;
    EXPECT_TRUE(expect_rewrites(cmd, std::nullopt)) << cmd;
  }
  ASSERT_TRUE(expect_rewrites(R"(cmd=(git diff --stat); "${cmd[@]}")", std::nullopt));
}

// For the names the pattern this replaced knew, a value the scan cannot read is read as that
// pattern read it, at the first blank: a line it rewrote is still rewritten, and an
// `RTK_DISABLED=` after such a value still disables the rewrite. An escaped or doubled `$`
// opens nothing, so the `{` after it is an ordinary character and the value ends at its
// blank.
TEST(registry, test_an_unreadable_value_is_read_as_before_for_an_uppercase_name) {
  struct ValueCase {
    std::string_view cmd;
    std::string_view rewritten;
  };
  for (const ValueCase& c : {
           ValueCase{"A=$${ git status", "A=$${ rtk git status"},
           ValueCase{"A=${X:-d} git status", "A=${X:-d} rtk git status"},
           ValueCase{"A=\\${ git status", "A=\\${ rtk git status"},
           ValueCase{
               R"(FLAGS=${FLAGS:-"-v"} cargo test)",
               R"(FLAGS=${FLAGS:-"-v"} rtk cargo test)",
           },
           ValueCase{
               "GIT_DIR=${PWD}/.git git log",
               "GIT_DIR=${PWD}/.git rtk git log",
           },
           ValueCase{
               "OUT=${OUT:-$PWD/out} cargo test",
               "OUT=${OUT:-$PWD/out} rtk cargo test",
           },
           ValueCase{
               "RUST_LOG=${LEVEL} cargo test",
               "RUST_LOG=${LEVEL} rtk cargo test",
           },
       }) {
    EXPECT_TRUE(expect_rewrites(c.cmd, c.rewritten)) << c.cmd;
  }
  EXPECT_TRUE(classify_command("FOO=${X} git status").supported() != nullptr);
  for (const char* cmd : {
           "A=${arr[0]} RTK_DISABLED=1 git status",
           "RTK_DISABLED=1 A=${X:-$Y} git status",
       }) {
    EXPECT_TRUE(expect_rewrites(cmd, std::nullopt)) << cmd;
  }
}

// A newline ends an assignment as a blank does, so the command on the next line is the
// command: a line that holds a heredoc or `$((` reaches this splitter whole.
TEST(registry, test_env_prefix_ends_at_a_newline) {
  EXPECT_EQ(split_env_prefix("FOO=1\ngit status"), split_pair("FOO=1\n", "git status"));
  EXPECT_EQ(split_env_prefix("A=1 B=2\r\ngit status"), split_pair("A=1 B=2\r\n", "git status"));
}

// A quoted value is one word however many blanks it holds. Reading it with
// a pattern let the value alternation backtrack into the quotes whenever
// the quoted form was not followed by a blank — at the end of a line, or
// before a `;` — so `D='# shellcheck disable=SC2034'` was read as the
// assignment `D='# ` and a command `shellcheck`, and the rewrite edited
// inside the literal (#3262).
TEST(registry, test_a_quoted_value_is_one_word) {
  struct WordCase {
    std::string_view cmd;
    std::string_view prefix;
    std::string_view rest;
  };
  for (const WordCase& c : {
           // The three shapes of the same backtrack: before a `;`, at the end
           // of the line, either quote. Nothing follows the assignment, so it is a
           // statement of its own and the line has no prefix.
           WordCase{
               "D='# shellcheck disable=SC2034'",
               "",
               "D='# shellcheck disable=SC2034'",
           },
           WordCase{"D=\"x y\"", "", "D=\"x y\""},
           WordCase{"D='no trailing space'", "", "D='no trailing space'"},
           // The same holds when the last word is `env`, which has nothing behind it either.
           WordCase{"FOO=1 env", "", "FOO=1 env"},
           WordCase{"env", "", "env"},
           // And the forms that always worked, which must keep working.
           WordCase{"FOO=bar git status", "FOO=bar ", "git status"},
           WordCase{
               "GIT_SSH_COMMAND='ssh -o X=no' git push",
               "GIT_SSH_COMMAND='ssh -o X=no' ",
               "git push",
           },
           WordCase{"env FOO=1 cargo test", "env FOO=1 ", "cargo test"},
           WordCase{"FOO=a\\ b git status", "FOO=a\\ b ", "git status"},
           // A backslash escapes inside double quotes, not inside single ones.
           WordCase{
               "FOO=\"he said \\\"hi\\\"\" git status",
               "FOO=\"he said \\\"hi\\\"\" ",
               "git status",
           },
           // An assignment is bash's: any case, `+=`, and a quoted value
           // that ends the line is still one word.
           WordCase{"foo=bar git status", "foo=bar ", "git status"},
           WordCase{"Foo_1=bar git status", "Foo_1=bar ", "git status"},
           WordCase{"_x=1 git status", "_x=1 ", "git status"},
           WordCase{"foo+=x git status", "foo+=x ", "git status"},
           WordCase{"a=1 B=2 git status", "a=1 B=2 ", "git status"},
           WordCase{"env foo=1 cargo test", "env foo=1 ", "cargo test"},
           WordCase{
               "d='# shellcheck disable=SC2034'",
               "",
               "d='# shellcheck disable=SC2034'",
           },
           // And what bash runs as a command rather than assigning.
           WordCase{"1a=b git status", "", "1a=b git status"},
           WordCase{"=x git status", "", "=x git status"},
           WordCase{"foo-bar=x git status", "", "foo-bar=x git status"},
           WordCase{"\"foo\"=x git status", "", "\"foo\"=x git status"},
           // `sudo` is never stripped (#146).
           WordCase{"sudo docker ps", "", "sudo docker ps"},
       }) {
    EXPECT_EQ(split_env_prefix(c.cmd), split_pair(c.prefix, c.rest)) << c.cmd;
  }
}

// The value belongs to the assignment, so a command inside it is not a
// command — but the real one after it still is.
TEST(registry, test_a_command_after_a_quoted_assignment_is_still_rewritten) {
  EXPECT_TRUE(expect_rewrites("D='# shellcheck disable=SC2034'; git status",
                              "D='# shellcheck disable=SC2034'; rtk git status"));
  EXPECT_TRUE(expect_rewrites("D='x shellcheck y'; echo hi", std::nullopt))
      << "nothing here is a command RTK handles";
  // The same holds for a lowercase name, which bash assigns just the same.
  EXPECT_TRUE(expect_rewrites("d='# shellcheck disable=SC2034'; git status",
                              "d='# shellcheck disable=SC2034'; rtk git status"));
}

// An assignment prefix is bash's, whatever the case of its name: the
// command after it is the command, and the assignment is carried over
// byte for byte. A word bash runs rather than assigns is left alone.
TEST(registry, test_any_assignment_bash_accepts_is_looked_past) {
  struct AssignmentCase {
    std::string_view cmd;
    std::optional<std::string_view> expected;
  };
  for (const AssignmentCase& c : {
           AssignmentCase{"foo=bar git status", "foo=bar rtk git status"},
           AssignmentCase{"foo+=x git status", "foo+=x rtk git status"},
           AssignmentCase{"a=1 B=2 git status", "a=1 B=2 rtk git status"},
           AssignmentCase{"foo='a b' git status", "foo='a b' rtk git status"},
           AssignmentCase{"1a=b git status", std::nullopt},
           AssignmentCase{"foo-bar=x git status", std::nullopt},
       }) {
    EXPECT_TRUE(expect_rewrites(c.cmd, c.expected)) << c.cmd;
  }
}

// --- #485: absolute path normalization ---

TEST(registry, test_classify_absolute_path_grep) {
  EXPECT_TRUE(expect_classify("/usr/bin/grep -rni pattern",
                              supported_with("rtk grep", "Files", 75.0, RtkStatus::Existing)));
}

TEST(registry, test_classify_absolute_path_ls) {
  EXPECT_TRUE(
      expect_classify("/bin/ls -la", supported_with("rtk ls", "Files", 65.0, RtkStatus::Existing)));
}

TEST(registry, test_classify_absolute_path_git) {
  EXPECT_TRUE(expect_classify("/usr/local/bin/git status",
                              supported_with("rtk git", "Git", 70.0, RtkStatus::Existing)));
}

TEST(registry, test_classify_absolute_path_no_args) {
  // /usr/bin/find alone → still classified
  EXPECT_TRUE(expect_classify("/usr/bin/find .",
                              supported_with("rtk find", "Files", 70.0, RtkStatus::Existing)));
}

TEST(registry, test_strip_absolute_path_helper) {
  EXPECT_EQ(detail::strip_absolute_path("/usr/bin/grep -rn foo"), "grep -rn foo");
  EXPECT_EQ(detail::strip_absolute_path("/bin/ls -la"), "ls -la");
  EXPECT_EQ(detail::strip_absolute_path("grep -rn foo"), "grep -rn foo");
  EXPECT_EQ(detail::strip_absolute_path("/usr/local/bin/git"), "git");
}

// --- #163: git global options ---

TEST(registry, test_classify_git_with_dash_c_path) {
  EXPECT_TRUE(expect_classify("git -C /tmp status",
                              supported_with("rtk git", "Git", 70.0, RtkStatus::Existing)));
}

TEST(registry, test_classify_git_no_pager_log) {
  EXPECT_TRUE(expect_classify("git --no-pager log -5",
                              supported_with("rtk git", "Git", 70.0, RtkStatus::Existing)));
}

TEST(registry, test_classify_git_git_dir) {
  EXPECT_TRUE(expect_classify("git --git-dir /tmp/.git status",
                              supported_with("rtk git", "Git", 70.0, RtkStatus::Existing)));
}

TEST(registry, test_rewrite_git_dash_c) {
  ASSERT_TRUE(expect_rewrites("git -C /tmp status", "rtk git -C /tmp status"));
}

TEST(registry, test_rewrite_git_no_pager) {
  ASSERT_TRUE(expect_rewrites("git --no-pager log -5", "rtk git --no-pager log -5"));
}

TEST(registry, test_strip_git_global_opts_helper) {
  EXPECT_EQ(detail::strip_git_global_opts("git -C /tmp status"), "git status");
  EXPECT_EQ(detail::strip_git_global_opts("git --no-pager log"), "git log");
  EXPECT_EQ(detail::strip_git_global_opts("git status"), "git status");
  EXPECT_EQ(detail::strip_git_global_opts("cargo test"), "cargo test");
}

TEST(registry, test_strip_golangci_global_opts_helper) {
  EXPECT_EQ(detail::strip_golangci_global_opts("golangci-lint -v run ./..."),
            "golangci-lint run ./...");
  EXPECT_EQ(detail::strip_golangci_global_opts("golangci-lint --color never run ./..."),
            "golangci-lint run ./...");
  EXPECT_EQ(detail::strip_golangci_global_opts("golangci-lint --color=never run ./..."),
            "golangci-lint run ./...");
  EXPECT_EQ(detail::strip_golangci_global_opts("golangci-lint --config=foo.yml run ./..."),
            "golangci-lint run ./...");
  EXPECT_EQ(detail::strip_golangci_global_opts("golangci-lint version"), "golangci-lint version");
  EXPECT_EQ(detail::strip_golangci_global_opts("cargo test"), "cargo test");
}

// --- #wc: wc filter was silently ignored by the hook ---

TEST(registry, test_classify_wc_supported) {
  // BUG: "wc " was in IGNORED_PREFIXES despite wc_cmd.rs having a full filter.
  // This test documents the bug: it must FAIL before the fix and PASS after.
  EXPECT_TRUE(expect_classify("wc -l src/main.rs",
                              supported_with("rtk wc", "Files", 60.0, RtkStatus::Existing)));
}

TEST(registry, test_classify_wc_multi_file) {
  EXPECT_TRUE(
      expect_classify("wc src/*.rs", supported_with("rtk wc", "Files", 60.0, RtkStatus::Existing)));
}

TEST(registry, test_rewrite_wc) {
  ASSERT_TRUE(expect_rewrites("wc -l src/main.rs", "rtk wc -l src/main.rs"));
}

TEST(registry, test_rewrite_wc_multi_file) {
  ASSERT_TRUE(expect_rewrites("wc src/*.rs", "rtk wc src/*.rs"));
}

TEST(registry, test_classify_command_substitution_passthrough) {
  EXPECT_TRUE(expect_classify("git log $(git rev-parse HEAD~1)",
                              supported_with("rtk git", "Git", 70.0, RtkStatus::Existing)));
}

TEST(registry, test_rewrite_command_substitution_passthrough) {
  ASSERT_TRUE(
      expect_rewrites("git log $(git rev-parse HEAD~1)", "rtk git log $(git rev-parse HEAD~1)"));
}

TEST(registry, test_shell_prefix_noglob) {
  ASSERT_TRUE(expect_rewrites("noglob git status", "noglob rtk git status"));
}

TEST(registry, test_shell_prefix_command) {
  ASSERT_TRUE(expect_rewrites("command git status", "command rtk git status"));
}

TEST(registry, test_shell_prefix_builtin_exec_nocorrect) {
  ASSERT_TRUE(expect_rewrites("builtin git status", "builtin rtk git status"));
  ASSERT_TRUE(expect_rewrites("exec git status", "exec rtk git status"));
  ASSERT_TRUE(expect_rewrites("nocorrect git status", "nocorrect rtk git status"));
}

TEST(registry, test_shell_prefix_unknown_inner) {
  ASSERT_TRUE(expect_rewrites("noglob unknown_cmd --flag", std::nullopt));
}

// --- transparent_prefixes tests ---

TEST(registry, test_transparent_prefix_strips_and_reprepends) {
  const std::vector<std::string> prefixes = {"shadowenv exec --"};
  EXPECT_TRUE(expect_rewrites("shadowenv exec -- git status", "shadowenv exec -- rtk git status",
                              {}, prefixes));
}

TEST(registry, test_transparent_prefix_with_test_runner) {
  const std::vector<std::string> prefixes = {"shadowenv exec --"};
  EXPECT_TRUE(expect_rewrites("shadowenv exec -- cargo test", "shadowenv exec -- rtk cargo test",
                              {}, prefixes));
}

TEST(registry, test_transparent_prefix_unknown_inner_returns_none) {
  const std::vector<std::string> prefixes = {"shadowenv exec --"};
  ASSERT_TRUE(expect_rewrites("shadowenv exec -- htop", std::nullopt, {}, prefixes));
}

TEST(registry, test_transparent_prefix_not_matched_is_passthrough) {
  // Without the prefix configured, the wrapper breaks routing.
  ASSERT_TRUE(expect_rewrites("shadowenv exec -- git status", std::nullopt));
}

TEST(registry, test_transparent_prefix_composed_with_builtin) {
  // `noglob shadowenv exec -- git status` — builtin layer strips noglob,
  // user layer strips shadowenv exec --, inner `git status` routes.
  const std::vector<std::string> prefixes = {"shadowenv exec --"};
  EXPECT_TRUE(expect_rewrites("noglob shadowenv exec -- git status",
                              "noglob shadowenv exec -- rtk git status", {}, prefixes));
}

TEST(registry, test_transparent_prefix_composed_with_env_prefix) {
  const std::vector<std::string> prefixes = {"bundle exec"};
  EXPECT_TRUE(expect_rewrites("RAILS_ENV=test bundle exec git status",
                              "RAILS_ENV=test bundle exec rtk git status", {}, prefixes));
}

TEST(registry, test_env_prefix_composed_with_builtin) {
  ASSERT_TRUE(expect_rewrites("FOO=bar noglob git status", "FOO=bar noglob rtk git status"));
}

TEST(registry, test_sudo_with_builtin_not_rewritten) {
  // A leading sudo blocks the rewrite even when a transparent builtin follows.
  ASSERT_TRUE(expect_rewrites("sudo noglob git status", std::nullopt));
}

TEST(registry, test_process_wrapper_rewrites_inner_command) {
  struct WrapperCase {
    std::string_view input;
    std::string_view expected;
  };
  for (const WrapperCase& c : {
           WrapperCase{"timeout 300 cargo test", "timeout 300 rtk cargo test"},
           WrapperCase{"time cargo build", "time rtk cargo build"},
           WrapperCase{"nice -n 10 cargo test", "nice -n 10 rtk cargo test"},
           WrapperCase{"nohup cargo build", "nohup rtk cargo build"},
           WrapperCase{
               "/usr/bin/timeout 300 cargo test",
               "/usr/bin/timeout 300 rtk cargo test",
           },
       }) {
    EXPECT_TRUE(expect_rewrites(c.input, c.expected)) << c.input;
  }
}

TEST(registry, test_process_wrapper_option_forms) {
  struct OptionCase {
    std::string_view input;
    std::string_view expected;
  };
  for (const OptionCase& c : {
           OptionCase{
               "timeout -k 5s 300 cargo test",
               "timeout -k 5s 300 rtk cargo test",
           },
           OptionCase{
               "timeout -k5s 300 cargo test",
               "timeout -k5s 300 rtk cargo test",
           },
           OptionCase{
               "timeout --kill-after=5s 300 cargo test",
               "timeout --kill-after=5s 300 rtk cargo test",
           },
           OptionCase{
               "timeout --preserve-status 300 cargo test",
               "timeout --preserve-status 300 rtk cargo test",
           },
           OptionCase{"timeout -- 300 cargo test", "timeout -- 300 rtk cargo test"},
           OptionCase{"timeout 300 -- cargo test", "timeout 300 -- rtk cargo test"},
           OptionCase{"time -p cargo build", "time -p rtk cargo build"},
           OptionCase{"time -f %e cargo build", "time -f %e rtk cargo build"},
           OptionCase{"nice -n10 cargo test", "nice -n10 rtk cargo test"},
           OptionCase{"nice -10 cargo test", "nice -10 rtk cargo test"},
           OptionCase{"nice +5 cargo test", "nice +5 rtk cargo test"},
       }) {
    EXPECT_TRUE(expect_rewrites(c.input, c.expected)) << c.input;
  }
}

TEST(registry, test_process_wrapper_unknown_option_is_passthrough) {
  ASSERT_TRUE(expect_rewrites("timeout --unknown 300 cargo test", std::nullopt));
  ASSERT_TRUE(expect_rewrites("nice --unknown cargo test", std::nullopt));
}

TEST(registry, test_process_wrapper_with_unsupported_inner_command_is_passthrough) {
  ASSERT_TRUE(expect_rewrites("timeout 300 mycustombinary --flag", std::nullopt));
}

TEST(registry, test_process_wrapper_never_doubles_rtk) {
  ASSERT_TRUE(expect_rewrites("timeout rtk cargo test", std::nullopt));
}

TEST(registry, test_process_wrapper_without_inner_command_is_passthrough) {
  ASSERT_TRUE(expect_rewrites("timeout 300", std::nullopt));
  ASSERT_TRUE(expect_rewrites("time", std::nullopt));
  ASSERT_TRUE(expect_rewrites("timeout -k 5s", std::nullopt));
}

TEST(registry, test_process_wrapper_refuses_shell_syntax) {
  for (const char* input : {
           "time (cargo build)",
           "timeout 300 >out.log cargo test",
           "timeout 300 $(which cargo) test",
           "timeout 300 */bin/cargo test",
       }) {
    EXPECT_TRUE(expect_rewrites(input, std::nullopt)) << input;
  }
}

TEST(registry, test_stdbuf_is_not_a_process_wrapper) {
  ASSERT_TRUE(expect_rewrites("stdbuf -oL cargo test", std::nullopt));
}

// The gate reads past `xargs`; the rewrite never does, since `xargs rtk
// git status` would run rtk once per input item.
TEST(registry, test_xargs_is_not_a_process_wrapper) {
  ASSERT_TRUE(expect_rewrites("xargs git status", std::nullopt));
}

TEST(registry, test_process_wrapper_composes_with_prefixes_and_compounds) {
  ASSERT_TRUE(expect_rewrites("CI=1 timeout 300 cargo test", "CI=1 timeout 300 rtk cargo test"));
  EXPECT_TRUE(expect_rewrites("nice -n 10 timeout 300 cargo test",
                              "nice -n 10 timeout 300 rtk cargo test"));
  EXPECT_TRUE(expect_rewrites("timeout 300 cargo test && time git status",
                              "timeout 300 rtk cargo test && time rtk git status"));
  ASSERT_TRUE(
      expect_rewrites("command timeout 300 git status", "command timeout 300 rtk git status"));
}

TEST(registry, test_process_wrapper_rewrite_is_idempotent) {
  ASSERT_TRUE(expect_rewrites("timeout 300 rtk cargo test", std::nullopt));
}

TEST(registry, test_process_wrapper_keeps_pipeline_context) {
  ASSERT_TRUE(
      expect_rewrites("timeout 300 git log | head -5", "timeout 300 rtk git log | head -5"));
  ASSERT_TRUE(expect_rewrites("cargo test | timeout 5 grep error",
                              "cargo test | timeout 5 rtk grep error"));
}

TEST(registry, test_process_wrapper_respects_exclusions) {
  ASSERT_TRUE(expect_rewrites("timeout 300 cargo test", std::nullopt, {"cargo test"}));
}

TEST(registry, test_transparent_prefix_multiple_configured) {
  const std::vector<std::string> prefixes = {"shadowenv exec --", "direnv exec ."};
  EXPECT_TRUE(
      expect_rewrites("direnv exec . git status", "direnv exec . rtk git status", {}, prefixes));
}

TEST(registry, test_transparent_prefixes_normalize_once) {
  const std::vector<std::string> prefixes = {
      "  docker exec mycontainer  ",
      "",
      "docker",
      "docker exec mycontainer",
  };
  EXPECT_EQ(normalize_transparent_prefixes(prefixes),
            (std::vector<std::string>{"docker exec mycontainer", "docker"}));
}

TEST(registry, test_transparent_prefix_overlapping_entries_use_longest_match) {
  const std::vector<std::string> prefixes = {"docker", "docker exec app"};
  EXPECT_TRUE(expect_rewrites("docker exec app git status", "docker exec app rtk git status", {},
                              prefixes));
}

TEST(registry, test_transparent_prefix_whole_word_matching) {
  // A prefix `"foo"` must NOT match `"foobar git status"`.
  const std::vector<std::string> prefixes = {"foo"};
  ASSERT_TRUE(expect_rewrites("foobar git status", std::nullopt, {}, prefixes));
}

TEST(registry, test_transparent_prefix_empty_rest_returns_none) {
  const std::vector<std::string> prefixes = {"shadowenv exec --"};
  ASSERT_TRUE(expect_rewrites("shadowenv exec --", std::nullopt, {}, prefixes));
}

TEST(registry, test_transparent_prefix_empty_entry_is_skipped) {
  // A blank entry in the config should not cause spurious matches or panics.
  const std::vector<std::string> prefixes = {"", "   "};
  ASSERT_TRUE(expect_rewrites("git status", "rtk git status", {}, prefixes));
}

TEST(registry, test_transparent_prefix_inside_compound) {
  // Each segment of `&&` / `;` should independently get prefix-stripped.
  const std::vector<std::string> prefixes = {"shadowenv exec --"};
  EXPECT_TRUE(expect_rewrites(
      "shadowenv exec -- git status && shadowenv exec -- cargo test",
      "shadowenv exec -- rtk git status && shadowenv exec -- rtk cargo test", {}, prefixes));
}

TEST(registry, test_transparent_prefix_respects_excluded) {
  // An excluded inner command should still produce no rewrite even behind
  // a transparent prefix.
  const std::vector<std::string> prefixes = {"shadowenv exec --"};
  const std::vector<std::string> excluded = {"git"};
  ASSERT_TRUE(expect_rewrites("shadowenv exec -- git status", std::nullopt, excluded, prefixes));
}

TEST(registry, test_transparent_prefix_recursion_bounded) {
  // A prefix that could recurse forever (e.g. one that maps to itself)
  // must terminate once MAX_PREFIX_DEPTH is reached.
  const std::vector<std::string> prefixes = {"wrap"};
  std::string cmd;
  for (size_t i = 0; i < detail::MAX_PREFIX_DEPTH + 2; ++i) {
    cmd += "wrap ";
  }
  cmd += "git status";
  // Doesn't matter exactly what it returns — just that it doesn't stack-
  // overflow or loop forever. Exercise the code path.
  const std::optional<std::string> ignored = rewrite_command(cmd, {}, prefixes);
  (void)ignored;
}

TEST(registry, test_python3_m_pytest) {
  ASSERT_TRUE(expect_rewrites("python3 -m pytest tests/", "rtk pytest tests/"));
}

TEST(registry, test_pip_show) {
  ASSERT_TRUE(expect_rewrites("pip show flask", "rtk pip show flask"));
}

TEST(registry, test_gt_graphite) {
  ASSERT_TRUE(expect_rewrites("gt log", "rtk gt log"));
}

TEST(registry, test_command_no_longer_ignored) {
  EXPECT_NE(classify_command("command git status"), Classification(Classification::Ignored{}));
}

// --- Pipe + operator rewrite ---

TEST(registry, test_rewrite_pipe_then_and) {
  ASSERT_TRUE(
      expect_rewrites("git log | head -5 && git stash", "rtk git log | head -5 && rtk git stash"));
}

TEST(registry, test_rewrite_pipe_then_semicolon) {
  ASSERT_TRUE(
      expect_rewrites("cargo test | head; git status", "rtk cargo test | head; rtk git status"));
}

TEST(registry, test_rewrite_pipe_then_or) {
  EXPECT_TRUE(expect_rewrites("cargo test | grep FAIL || git stash",
                              "cargo test | rtk grep FAIL || rtk git stash"));
}

TEST(registry, test_rewrite_env_pipe_then_and) {
  EXPECT_TRUE(
      expect_rewrites("RUST_BACKTRACE=1 cargo test 2>&1 | grep FAILED && git stash",
                      "RUST_BACKTRACE=1 cargo test 2>&1 | rtk grep FAILED && rtk git stash"));
}

TEST(registry, test_rewrite_and_then_pipe) {
  EXPECT_TRUE(expect_rewrites("git status && cargo test | grep FAIL",
                              "rtk git status && cargo test | rtk grep FAIL"));
}

TEST(registry, test_rewrite_multi_pipe_then_and) {
  EXPECT_TRUE(expect_rewrites("git log | head | tail && git status",
                              "rtk git log | head | tail && rtk git status"));
}

TEST(registry, test_rewrite_pipeline_final_normalizes_prefixes) {
  EXPECT_TRUE(expect_rewrites("cargo test | FOO=1 command grep FAILED",
                              "cargo test | FOO=1 command rtk grep FAILED"));
  EXPECT_TRUE(expect_rewrites("cargo test | docker exec tools grep FAILED",
                              "cargo test | docker exec tools rtk grep FAILED", {},
                              {"docker exec tools"}));
}

TEST(registry, test_rewrite_opaque_grouped_pipeline_stays_raw) {
  ASSERT_TRUE(expect_rewrites("echo x | { cat; git log; } | grep feat", std::nullopt));
}

TEST(registry, test_rewrite_stderr_pipe_stays_raw) {
  ASSERT_TRUE(expect_rewrites("cargo test |& grep FAILED", std::nullopt));
  ASSERT_TRUE(expect_rewrites("cargo test | grep FAILED |& wc -l", std::nullopt));
  EXPECT_TRUE(expect_rewrites("cargo test |& grep FAILED && git status",
                              "cargo test |& grep FAILED && rtk git status"));
}

// --- line-continuation handling (issue #1564) ---

TEST(registry, test_rewrite_leading_backslash_newline) {
  // The exact reproduction from #1564: a leading `\<NL>` made
  // the matcher see `\` as the command and bail out.
  ASSERT_TRUE(expect_rewrites("\\\ngit diff HEAD~1", "rtk git diff HEAD~1"));
}

TEST(registry, test_rewrite_leading_backslash_crlf) {
  // CRLF line ending — same shape, Windows shells / Git Bash.
  ASSERT_TRUE(expect_rewrites("\\\r\ngit diff HEAD~1", "rtk git diff HEAD~1"));
}

TEST(registry, test_rewrite_internal_backslash_newline) {
  // Embedded line continuation between subcommand and args:
  // `git diff \<NL>HEAD~1` is exactly equivalent to
  // `git diff HEAD~1` per bash semantics.
  ASSERT_TRUE(expect_rewrites("git diff \\\nHEAD~1", "rtk git diff HEAD~1"));
}

TEST(registry, test_rewrite_backslash_newline_with_indent) {
  // Continuation followed by indentation — also collapsed.
  ASSERT_TRUE(expect_rewrites("git \\\n    diff HEAD~1", "rtk git diff HEAD~1"));
}

TEST(registry, test_rewrite_no_line_continuation_unchanged) {
  // Sanity check: a command without any `\<NL>` should match
  // unchanged. This pins that the normalization step does not
  // regress the no-op fast path.
  ASSERT_TRUE(expect_rewrites("git diff HEAD~1", "rtk git diff HEAD~1"));
}

TEST(registry, test_collapse_line_continuations_no_op) {
  // Helper-level: no continuations → returns Borrowed (no
  // allocation). We can only spot-check the equality here, but
  // the `Cow::Borrowed` variant is implied by `replace_all`
  // when no replacement occurs.
  EXPECT_EQ(collapse_line_continuations("git diff HEAD~1"), "git diff HEAD~1");
}

// --- PHP tooling ---

TEST(registry, test_classify_phpunit) {
  ASSERT_TRUE(expect_supported_with("phpunit tests/", "rtk phpunit"));
}

TEST(registry, test_classify_vendor_bin_phpunit) {
  ASSERT_TRUE(expect_supported_with("vendor/bin/phpunit --filter EmailTest", "rtk phpunit"));
}

TEST(registry, test_classify_php_vendor_bin_phpunit) {
  ASSERT_TRUE(expect_supported_with("php vendor/bin/phpunit tests/", "rtk phpunit"));
}

TEST(registry, test_rewrite_phpunit) {
  ASSERT_TRUE(expect_rewrites("phpunit tests/", "rtk phpunit tests/"));
}

TEST(registry, test_rewrite_vendor_bin_phpunit) {
  ASSERT_TRUE(
      expect_rewrites("vendor/bin/phpunit --filter EmailTest", "rtk phpunit --filter EmailTest"));
}

TEST(registry, test_rewrite_dotslash_vendor_bin) {
  // `./vendor/bin/<tool>` is the common Laravel invocation form. classify
  // normalizes the leading `./`, but the rewrite strips literal prefixes,
  // so the `./vendor/bin/<tool>` prefix must be present or rewrite no-ops.
  ASSERT_TRUE(expect_rewrites("./vendor/bin/pint --test", "rtk pint --test"));
  ASSERT_TRUE(expect_rewrites("./vendor/bin/pest tests/", "rtk pest tests/"));
  ASSERT_TRUE(expect_rewrites("./vendor/bin/paratest", "rtk paratest"));
  ASSERT_TRUE(expect_rewrites("./vendor/bin/ecs check", "rtk ecs check"));
  EXPECT_TRUE(
      expect_rewrites("./vendor/bin/phpunit --filter EmailTest", "rtk phpunit --filter EmailTest"));
}

TEST(registry, test_rewrite_php_tool_invocation_forms) {
  // phpunit carries the full matrix: php wrapper, ./, plain bin/, vendor/bin.
  // rewrite_segment_inner normalizes each to the same canonical rewrite.
  for (const char* cmd : {
           "phpunit tests/",
           "vendor/bin/phpunit tests/",
           "./vendor/bin/phpunit tests/",
           "bin/phpunit tests/",
           "./bin/phpunit tests/",
           "php vendor/bin/phpunit tests/",
           "php phpunit tests/",
       }) {
    EXPECT_TRUE(expect_rewrites(cmd, "rtk phpunit tests/")) << "form: " << cmd;
  }

  // pest/pint/ecs/paratest use the simpler variant: ./ and vendor/bin only.
  for (const char* cmd : {"pint", "vendor/bin/pint", "./vendor/bin/pint", "./pint"}) {
    EXPECT_TRUE(expect_rewrites(cmd, "rtk pint")) << "form: " << cmd;
  }
  // Forms the simpler variant intentionally does not accept (no php
  // wrapper, no plain bin/) — must not rewrite rather than misfire.
  ASSERT_TRUE(expect_rewrites("php vendor/bin/pint", std::nullopt));
  ASSERT_TRUE(expect_rewrites("bin/pint", std::nullopt));
}

TEST(registry, test_classify_phpstan) {
  ASSERT_TRUE(expect_supported_with("vendor/bin/phpstan analyse src/", "rtk phpstan"));
}

TEST(registry, test_classify_phpstan_direct) {
  ASSERT_TRUE(expect_supported_with("phpstan analyse --level=9", "rtk phpstan"));
}

TEST(registry, test_rewrite_phpstan_vendor_bin) {
  ASSERT_TRUE(expect_rewrites("vendor/bin/phpstan analyse src/", "rtk phpstan analyse src/"));
}

TEST(registry, test_rewrite_phpstan_php_prefix) {
  ASSERT_TRUE(expect_rewrites("php vendor/bin/phpstan analyse", "rtk phpstan analyse"));
}

TEST(registry, test_rewrite_phpstan_version_not_rewritten) {
  ASSERT_TRUE(expect_rewrites("phpstan --version", std::nullopt));
  ASSERT_TRUE(expect_rewrites("phpstan list", std::nullopt));
  ASSERT_TRUE(expect_rewrites("phpstan clear-result-cache", std::nullopt));
}

TEST(registry, test_classify_pest) {
  ASSERT_TRUE(expect_supported_with("vendor/bin/pest tests/", "rtk pest"));
}

TEST(registry, test_classify_pint) {
  ASSERT_TRUE(expect_supported_with("vendor/bin/pint --test", "rtk pint"));
}

TEST(registry, test_php_artisan_rewrites) {
  ASSERT_TRUE(expect_supported_with("php artisan migrate", "rtk php"));
}

TEST(registry, test_classify_phpt_run_tests) {
  ASSERT_TRUE(expect_supported_with("php run-tests.php Zend/tests/", "rtk phpt"));
}

TEST(registry, test_rewrite_phpt_run_tests) {
  ASSERT_TRUE(
      expect_rewrites("php run-tests.php Zend/tests/67468.phpt", "rtk phpt Zend/tests/67468.phpt"));
  ASSERT_TRUE(expect_rewrites("php run-tests.php", "rtk phpt"));
}

TEST(registry, test_normalize_php_tool_command_custom_bin_dir) {
  const std::vector<rtk::PathBuf> dirs = {rtk::PathBuf("tools/bin"), rtk::PathBuf("vendor/bin")};
  EXPECT_EQ(detail::normalize_php_tool_command_with_dirs("tools/bin/phpunit tests/", dirs),
            "phpunit tests/");
  EXPECT_EQ(detail::normalize_php_tool_command_with_dirs("./tools/bin/pest", dirs), "pest");
}

// `jj` is covered only by a TOML filter, never by the native RULES table,
// so the bare case pins the TOML branch of the rewrite path and keeps the
// wrapper assertions below from passing vacuously when TOML is disabled.
// #2375: wrappers are peeled before matching; `is_fully_anchored` in
// `core::toml_filter` is what keeps a filter off the wrapper itself.
TEST(registry, test_toml_filter_rewrites_bare_and_wrapped_invocations) {
  ASSERT_TRUE(expect_rewrites("jj log", "rtk jj log"));
  ASSERT_TRUE(expect_rewrites("timeout 5 /usr/bin/jj log", "timeout 5 rtk /usr/bin/jj log"));
  ASSERT_TRUE(expect_rewrites("nohup /opt/tools/jj log", "nohup rtk /opt/tools/jj log"));
}

TEST(registry, test_path_qualified_liquibase_is_not_rewritten) {
  // #3757 originally requested path-qualified rewriting, but registry
  // normalization currently classifies the basename without rewriting
  // the original argv[0]. Pin that existing behavior explicitly.
  ASSERT_TRUE(expect_rewrites("/usr/bin/liquibase update", std::nullopt));
}

// --- quoted shell wrapper tests ---

TEST(registry, test_shell_wrapper_rewrites_bash_command_string) {
  EXPECT_TRUE(expect_rewrites(R"(bash -c "head foo && grep -R bar .")",
                              R"(bash -c "rtk read foo --head-lines 10 && rtk grep -R bar .")"));
}

TEST(registry, test_shell_wrapper_rewrites_fish_portable_command_string) {
  ASSERT_TRUE(expect_rewrites("fish -c 'git status; cargo test'",
                              "fish -c 'rtk git status; rtk cargo test'"));
}

TEST(registry, test_shell_wrapper_defers_fish_specific_scripts) {
  // `(cmd)` is substitution and `and`/`if`/`end` are control flow in the
  // script's own shell, so the wrapper hands them back untouched.
  for (const char* command : {
           "fish -c 'git status; and cargo test'",
           "fish -c 'git status (pwd)'",
           "fish -c 'if test -d src; git status; end'",
           "fish -c 'not git status'",
           "fish -c 'git status &| cargo test'",
       }) {
    EXPECT_TRUE(expect_rewrites(command, std::nullopt))
        << "fish-specific script must pass through: " << rtk::str::debug(command);
  }
}

TEST(registry, test_fish_rules_do_not_reach_bash_commands) {
  // The same shapes outside a fish wrapper are ordinary bash, and stay
  // rewritable: a subshell, a keyword block, and both inside a POSIX
  // wrapper's script.
  struct BashCase {
    std::string_view command;
    std::string_view expected;
  };
  for (const BashCase& c : {
           BashCase{
               "git log -20 && (cd www && npm test)",
               "rtk git log -20 && (cd www && npm test)",
           },
           BashCase{"(cd sub && git status)", "(cd sub && rtk git status)"},
           BashCase{
               "git status; if true; then echo x; fi",
               "rtk git status; if true; then echo x; fi",
           },
           BashCase{
               // In bash `and` is just a command name, so only `git status`
               // rewrites — but the script is still attested and rewritten.
               "bash -c 'git status; and cargo test'",
               "bash -c 'rtk git status; and cargo test'",
           },
       }) {
    EXPECT_TRUE(expect_rewrites(c.command, c.expected))
        << "bash command must still rewrite: " << rtk::str::debug(c.command);
  }
}

TEST(registry, test_shell_wrapper_preserves_path_quotes_and_suffix_arguments) {
  EXPECT_TRUE(expect_rewrites("/bin/bash -c 'git status' command-name 'a b'",
                              "/bin/bash -c 'rtk git status' command-name 'a b'"));
}

TEST(registry, test_shell_wrapper_supports_sh_zsh_and_horizontal_spacing) {
  ASSERT_TRUE(expect_rewrites("sh\t-c\t'git status'\tname", "sh\t-c\t'rtk git status'\tname"));
  ASSERT_TRUE(expect_rewrites("zsh -c 'cargo test'", "zsh -c 'rtk cargo test'"));
}

TEST(registry, test_shell_wrapper_rewrites_inside_outer_compound_command) {
  EXPECT_TRUE(expect_rewrites(R"(bash -c "git status && cargo test" || git status)",
                              R"(bash -c "rtk git status && rtk cargo test" || rtk git status)"));
}

TEST(registry, test_shell_wrapper_applies_inner_exclusions) {
  const std::vector<std::string> excluded = {"git"};
  EXPECT_TRUE(expect_rewrites("bash -c 'git status; cargo test'",
                              "bash -c 'git status; rtk cargo test'", excluded));
}

TEST(registry, test_shell_wrapper_preserves_fd_redirect) {
  ASSERT_TRUE(expect_rewrites("bash -c 'git status' 2>&1", "bash -c 'rtk git status' 2>&1"));
}

TEST(registry, test_shell_wrapper_rejects_unsafe_or_unsupported_scripts) {
  for (const char* command : {
           "bash -c 'git status $(whoami)'",
           "bash -c 'git status > /tmp/out'",
           "bash -c 'git status\ncargo test'",
           "fish -c 'git status; and cargo test'",
           "bash -lc 'git status'",
           R"(bash -c "git status $HOME")",
       }) {
    EXPECT_TRUE(expect_rewrites(command, std::nullopt))
        << "unsafe or unsupported wrapper must pass through: " << rtk::str::debug(command);
  }
}

TEST(registry, test_shell_wrapper_rewrites_behind_a_strippable_prefix) {
  ASSERT_TRUE(expect_rewrites("command bash -c 'git status'", "command bash -c 'rtk git status'"));
}

TEST(registry, test_shell_wrapper_behind_sudo_is_not_rewritten) {
  // The inner `rtk` would run as root, where it is off secure_path — the
  // same reason a bare `sudo docker ps` is left alone. See #146.
  ASSERT_TRUE(expect_rewrites("sudo bash -c 'git status'", std::nullopt));
}

TEST(registry, test_shell_wrapper_rewrites_behind_a_transparent_prefix) {
  const std::vector<std::string> prefixes = {"direnv exec .", "devenv shell --"};
  EXPECT_TRUE(expect_rewrites("direnv exec . bash -c 'git status'",
                              "direnv exec . bash -c 'rtk git status'", {}, prefixes));
  EXPECT_TRUE(expect_rewrites("devenv shell -- bash -c 'cargo test; git status'",
                              "devenv shell -- bash -c 'rtk cargo test; rtk git status'", {},
                              prefixes));
}

TEST(registry, test_shell_wrapper_does_not_rewrite_nested_wrapper) {
  ASSERT_TRUE(expect_rewrites(R"(bash -c 'bash -c "git status"')", std::nullopt));
  EXPECT_TRUE(expect_rewrites(R"(bash -c 'git status && bash -c "cargo test"')",
                              R"(bash -c 'rtk git status && bash -c "cargo test"')"));
}

}  // namespace rtk::discover::registry
