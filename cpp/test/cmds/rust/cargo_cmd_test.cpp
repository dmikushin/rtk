// Port of the `#[cfg(test)] mod tests` in src/cmds/rust/cargo_cmd.rs.
#include "cmds/rust/cargo_cmd.hpp"

#include "compat/str.hpp"

#include <fmt/format.h>
#include "core/args_utils.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/stream.hpp"
#include "core/truncate.hpp"
#include "support/fixture.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::rust::cargo_cmd {
namespace {

using detail::CargoBuildHandler;
using detail::CargoTestHandler;
using namespace std::string_view_literals;

constexpr std::string_view TINY_BUILD_SUCCESS_OUTPUT =
    "    Finished dev [unoptimized + debuginfo] target(s) in 0.01s\n";

std::vector<std::string> owned(std::initializer_list<std::string_view> args) {
  std::vector<std::string> out;
  out.reserve(args.size());
  for (std::string_view arg : args) out.emplace_back(arg);
  return out;
}

/// `args_utils::restore_double_dash_with_raw(&args, &raw)` over `Vec<String>`.
std::vector<std::string> restore(std::initializer_list<std::string_view> args,
                                 std::initializer_list<std::string_view> raw) {
  return rtk::core::args_utils::restore_double_dash_with_raw(owned(args), owned(raw));
}

/// `run_block_filter(&mut f, input, exit_code)` from `core::stream::tests`.
std::string run_block(rtk::core::stream::StreamFilter& filter, std::string_view input,
                      int32_t exit_code) {
  return rtk::core::stream::tests::run_block_filter(filter, input, exit_code);
}

TEST(cargo_cmd, test_prefix_grammar_matches_its_table) {
  using rtk::core::arg_tokenizer::TakesValueRow;
  using rtk::core::arg_tokenizer::TokenKind;
  using rtk::core::arg_tokenizer::ValueSpec;
  const TakesValueRow table[] = {
      {TokenKind::Long, {"color", "config"}, ValueSpec::value()},
      {TokenKind::Long, {"frozen", "locked", "offline", "quiet", "verbose"}, std::nullopt},
      {TokenKind::Short, {"C", "Z"}, ValueSpec::value()},
      {TokenKind::Short, {"q", "v"}, std::nullopt},
  };
  EXPECT_NO_THROW(rtk::core::arg_tokenizer::assert_takes_value_table(detail::PREFIX_GRAMMAR,
                                                                     table));
}

/// The command is found past each prefix option, a value-taking one consuming its value.
TEST(cargo_cmd, test_parse_reads_the_command_past_each_prefix_option) {
  struct Row {
    std::vector<std::string> args;
    std::optional<std::pair<std::string_view, size_t>> expected;
  };
  const auto found = [](const std::vector<std::string>& args) {
    const std::optional<std::pair<CargoCommand, size_t>> parsed = CargoCommand::parse(args);
    if (!parsed) return std::optional<std::pair<std::string_view, size_t>>(std::nullopt);
    return std::optional<std::pair<std::string_view, size_t>>(
        std::pair<std::string_view, size_t>(parsed->first.as_str(), parsed->second));
  };
  const Row rows[] = {
      {owned({"build"}), {std::pair<std::string_view, size_t>("build", 0)}},
      {owned({"+nightly", "test"}), {std::pair<std::string_view, size_t>("test", 1)}},
      // Each option that takes a value, spelled apart from it and attached to it.
      {owned({"-C", "dir", "check"}), {std::pair<std::string_view, size_t>("check", 2)}},
      {owned({"-Cdir", "check"}), {std::pair<std::string_view, size_t>("check", 1)}},
      {owned({"--color", "never", "clippy"}), {std::pair<std::string_view, size_t>("clippy", 2)}},
      {owned({"--color=never", "clippy"}), {std::pair<std::string_view, size_t>("clippy", 1)}},
      {owned({"--config", "k=v", "install"}), {std::pair<std::string_view, size_t>("install", 2)}},
      {owned({"--config=k=v", "install"}), {std::pair<std::string_view, size_t>("install", 1)}},
      {owned({"-Z", "unstable-options", "nextest"}),
       {std::pair<std::string_view, size_t>("nextest", 2)}},
      {owned({"-Zunstable-options", "fmt"}), {std::pair<std::string_view, size_t>("fmt", 1)}},
      // A lone `-` is a value, not an option.
      {owned({"-C", "-", "check"}), {std::pair<std::string_view, size_t>("check", 2)}},
      {owned({"--config", "-", "build"}), {std::pair<std::string_view, size_t>("build", 2)}},
      // The options that take none.
      {owned({"--frozen", "build"}), {std::pair<std::string_view, size_t>("build", 1)}},
      {owned({"--locked", "build"}), {std::pair<std::string_view, size_t>("build", 1)}},
      {owned({"--offline", "build"}), {std::pair<std::string_view, size_t>("build", 1)}},
      {owned({"-q", "build"}), {std::pair<std::string_view, size_t>("build", 1)}},
      {owned({"--quiet", "build"}), {std::pair<std::string_view, size_t>("build", 1)}},
      {owned({"-v", "build"}), {std::pair<std::string_view, size_t>("build", 1)}},
      {owned({"--verbose", "build"}), {std::pair<std::string_view, size_t>("build", 1)}},
      // Cargo rejects an option as another option's value: its diagnostic is left alone.
      {owned({"-C", "-x", "check"}), std::nullopt},
      {owned({"--config", "--locked", "build"}), std::nullopt},
      // `-Z help` prints cargo's own help, in any spelling.
      {owned({"-Z", "help", "build"}), std::nullopt},
      {owned({"-Zhelp", "build"}), std::nullopt},
      {owned({"-Z=help", "build"}), std::nullopt},
      {owned({"-Z", "help=x", "build"}), std::nullopt},
      // Root actions, `--` and an unknown option or command leave the call to cargo.
      {owned({"--version"}), std::nullopt},
      {owned({"--list"}), std::nullopt},
      {owned({"--unknown", "build"}), std::nullopt},
      {owned({"--", "build"}), std::nullopt},
      {owned({"b"}), std::nullopt},
      {owned({"publish"}), std::nullopt},
  };
  for (const Row& row : rows) {
    const std::optional<std::pair<std::string_view, size_t>> actual = found(row.args);
    ASSERT_EQ(actual.has_value(), row.expected.has_value()) << row.args[0];
    if (row.expected) {
      EXPECT_EQ(*actual, *row.expected) << row.args[0];
    }
  }
}

TEST(cargo_cmd, test_restore_double_dash_with_separator) {
  // rtk cargo test -- --nocapture → clap gives ["--nocapture"]
  const std::vector<std::string> result =
      restore({"--nocapture"}, {"rtk", "cargo", "test", "--", "--nocapture"});
  EXPECT_EQ(result, owned({"--", "--nocapture"}));
}

TEST(cargo_cmd, test_restore_double_dash_with_test_name) {
  // rtk cargo test my_test -- --nocapture → clap gives ["my_test", "--nocapture"]
  const std::vector<std::string> result =
      restore({"my_test", "--nocapture"}, {"rtk", "cargo", "test", "my_test", "--", "--nocapture"});
  EXPECT_EQ(result, owned({"my_test", "--", "--nocapture"}));
}

TEST(cargo_cmd, test_restore_double_dash_without_separator) {
  // rtk cargo test my_test → no --, args unchanged
  const std::vector<std::string> result =
      restore({"my_test"}, {"rtk", "cargo", "test", "my_test"});
  EXPECT_EQ(result, owned({"my_test"}));
}

TEST(cargo_cmd, test_restore_double_dash_empty_args) {
  const std::vector<std::string> result = restore({}, {"rtk", "cargo", "test"});
  EXPECT_TRUE(result.empty());
}

TEST(cargo_cmd, test_restore_double_dash_clippy) {
  // rtk cargo clippy -- -D warnings → clap gives ["-D", "warnings"]
  const std::vector<std::string> result =
      restore({"-D", "warnings"}, {"rtk", "cargo", "clippy", "--", "-D", "warnings"});
  EXPECT_EQ(result, owned({"--", "-D", "warnings"}));
}

TEST(cargo_cmd, test_restore_double_dash_clippy_with_package_flags) {
  // rtk cargo clippy -p my-service -p my-crate -- -D warnings
  // Clap with trailing_var_arg preserves "--" when args precede it
  // → clap gives ["-p", "my-service", "-p", "my-crate", "--", "-D", "warnings"]
  const std::vector<std::string> parsed =
      owned({"-p", "my-service", "-p", "my-crate", "--", "-D", "warnings"});
  const std::vector<std::string> raw =
      owned({"rtk", "cargo", "clippy", "-p", "my-service", "-p", "my-crate", "--", "-D", "warnings"});
  const std::vector<std::string> result =
      rtk::core::args_utils::restore_double_dash_with_raw(parsed, raw);
  // Should NOT double the "--"
  EXPECT_EQ(result, owned({"-p", "my-service", "-p", "my-crate", "--", "-D", "warnings"}));
  // Verify only one "--" exists
  size_t dashes = 0;
  for (const std::string& a : result) {
    if (a == "--") dashes += 1;
  }
  EXPECT_EQ(dashes, 1u);
}

TEST(cargo_cmd, test_filter_cargo_build_success) {
  const std::string output = R"(   Compiling libc v0.2.153
   Compiling cfg-if v1.0.0
   Compiling rtk v0.5.0
    Finished dev [unoptimized + debuginfo] target(s) in 15.23s
)";
  const std::string result = detail::filter_cargo_build(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo build"));
  EXPECT_TRUE(rtk::str::contains(result, "3 crates compiled"));
}

TEST(cargo_cmd, test_filter_cargo_build_success_uses_raw_when_summary_is_larger) {
  const std::string output(TINY_BUILD_SUCCESS_OUTPUT);
  const std::string result = detail::filter_cargo_build(output);
  EXPECT_EQ(result, output);
}

TEST(cargo_cmd, test_cargo_test_summary_uses_raw_when_summary_is_larger) {
  // A one-line compile failure is already minimal: prefixing it with the
  // "cargo test: N errors, ..." header emits more tokens than the raw
  // output, so the never-worse guard must keep the raw output.
  constexpr int32_t CARGO_COMPILE_FAILURE_EXIT_CODE = 101;
  const std::string raw = "error[E0433]: failed to resolve: use of undeclared type `Foo`\n";

  CargoTestHandler handler = CargoTestHandler::new_();
  for (std::string_view line : rtk::str::lines(raw)) {
    handler.should_skip(line);
  }

  const std::optional<std::string> unguarded = handler.compute_test_summary(raw);
  ASSERT_TRUE(unguarded.has_value()) << "compile failure yields a summary";
  EXPECT_GT(unguarded->size(), raw.size())
      << "expected the compacted summary to be larger than the raw output, got "
      << rtk::str::debug(*unguarded);
  const std::optional<std::string> guarded =
      handler.format_summary(CARGO_COMPILE_FAILURE_EXIT_CODE, raw);
  ASSERT_TRUE(guarded.has_value());
  EXPECT_EQ(*guarded, raw);
}

TEST(cargo_cmd, test_filter_cargo_build_errors) {
  const std::string output = R"(   Compiling rtk v0.5.0
error[E0308]: mismatched types
 --> src/main.rs:10:5
  |
10|     "hello"
  |     ^^^^^^^ expected `i32`, found `&str`

error: aborting due to 1 previous error
)";
  const std::string result = detail::filter_cargo_build(output);
  EXPECT_TRUE(rtk::str::contains(result, "1 errors"));
  EXPECT_TRUE(rtk::str::contains(result, "E0308"));
  EXPECT_TRUE(rtk::str::contains(result, "mismatched types"));
}

TEST(cargo_cmd, test_filter_cargo_test_all_pass) {
  const std::string output = R"(   Compiling rtk v0.5.0
    Finished test [unoptimized + debuginfo] target(s) in 2.53s
     Running target/debug/deps/rtk-abc123

running 15 tests
test utils::tests::test_truncate_short_string ... ok
test utils::tests::test_truncate_long_string ... ok
test utils::tests::test_strip_ansi_simple ... ok

test result: ok. 15 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.01s
)";
  const std::string result = filter_cargo_test(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo test: 15 passed (1 suite, 0.01s)"))
      << "Expected compact format, got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Compiling"));
  EXPECT_FALSE(rtk::str::contains(result, "test utils"));
}

TEST(cargo_cmd, test_filter_cargo_test_failures) {
  const std::string output = R"(running 5 tests
test foo::test_a ... ok
test foo::test_b ... FAILED
test foo::test_c ... ok

failures:

---- foo::test_b stdout ----
thread 'foo::test_b' panicked at 'assert_eq!(1, 2)'

failures:
    foo::test_b

test result: FAILED. 4 passed; 1 failed; 0 ignored; 0 measured; 0 filtered out
)";
  const std::string result = filter_cargo_test(output);
  EXPECT_TRUE(rtk::str::contains(result, "FAILURES"));
  EXPECT_TRUE(rtk::str::contains(result, "test_b"));
  EXPECT_TRUE(rtk::str::contains(result, "test result:"));
}

TEST(cargo_cmd, test_filter_cargo_test_multi_suite_all_pass) {
  const std::string output = R"(   Compiling rtk v0.5.0
    Finished test [unoptimized + debuginfo] target(s) in 2.53s
     Running unittests src/lib.rs (target/debug/deps/rtk-abc123)

running 50 tests
test result: ok. 50 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.45s

     Running unittests src/main.rs (target/debug/deps/rtk-def456)

running 30 tests
test result: ok. 30 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.30s

     Running tests/integration.rs (target/debug/deps/integration-ghi789)

running 25 tests
test result: ok. 25 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.25s

   Doc-tests rtk

running 32 tests
test result: ok. 32 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.45s
)";
  const std::string result = filter_cargo_test(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo test: 137 passed (4 suites, 1.45s)"))
      << "Expected aggregated format, got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "running"));
}

TEST(cargo_cmd, test_filter_cargo_test_multi_suite_with_failures) {
  const std::string output = R"(     Running unittests src/lib.rs

running 20 tests
test result: ok. 20 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.10s

     Running unittests src/main.rs

running 15 tests
test foo::test_bad ... FAILED

failures:

---- foo::test_bad stdout ----
thread panicked at 'assertion failed'

test result: FAILED. 14 passed; 1 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.05s

     Running tests/integration.rs

running 10 tests
test result: ok. 10 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.02s
)";
  const std::string result = filter_cargo_test(output);
  // Should NOT aggregate when there are failures
  EXPECT_TRUE(rtk::str::contains(result, "FAILURES")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "test_bad")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "test result:")) << "got: " << result;
  // Should show individual summaries
  EXPECT_TRUE(rtk::str::contains(result, "20 passed")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "14 passed")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "10 passed")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_test_all_suites_zero_tests) {
  const std::string output = R"(     Running unittests src/empty1.rs

running 0 tests

test result: ok. 0 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.00s

     Running unittests src/empty2.rs

running 0 tests

test result: ok. 0 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.00s

     Running tests/empty3.rs

running 0 tests

test result: ok. 0 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.00s
)";
  const std::string result = filter_cargo_test(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo test: 0 passed (3 suites, 0.00s)"))
      << "Expected compact format for zero tests, got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_test_with_ignored_and_filtered) {
  const std::string output = R"(     Running unittests src/lib.rs

running 50 tests
test result: ok. 45 passed; 0 failed; 3 ignored; 0 measured; 2 filtered out; finished in 0.50s

     Running tests/integration.rs

running 20 tests
test result: ok. 18 passed; 0 failed; 2 ignored; 0 measured; 0 filtered out; finished in 0.20s
)";
  const std::string result = filter_cargo_test(output);
  EXPECT_TRUE(rtk::str::contains(result,
                                 "cargo test: 63 passed, 5 ignored, 2 filtered out (2 suites, 0.70s)"))
      << "Expected compact format with ignored and filtered, got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_test_single_suite_compact) {
  const std::string output = R"(     Running unittests src/main.rs

running 15 tests
test result: ok. 15 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.01s
)";
  const std::string result = filter_cargo_test(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo test: 15 passed (1 suite, 0.01s)"))
      << "Expected singular 'suite', got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_test_regex_fallback) {
  const std::string output = R"(     Running unittests src/main.rs

running 15 tests
test result: MALFORMED LINE WITHOUT PROPER FORMAT
)";
  const std::string result = filter_cargo_test(output);
  // Should fallback to original behavior (show line without checkmark)
  EXPECT_TRUE(rtk::str::contains(result, "test result: MALFORMED"))
      << "Expected fallback format, got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_test_compile_error_preserves_error_header) {
  const std::string output = R"(   Compiling rtk v0.31.0 (/workspace/projects/rtk)
error[E0425]: cannot find value `missing_symbol` in this scope
 --> tests/repro_compile_fail.rs:3:13
  |
3 |     let _ = missing_symbol;
  |             ^^^^^^^^^^^^^^ not found in this scope

For more information about this error, try `rustc --explain E0425`.
error: could not compile `rtk` (test "repro_compile_fail") due to 1 previous error
)";
  const std::string result = filter_cargo_test(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo test: 1 errors, 0 warnings (1 crates)"));
  EXPECT_TRUE(rtk::str::contains(result, "error[E0425]")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "--> tests/repro_compile_fail.rs:3:13")) << "got: " << result;
  EXPECT_FALSE(rtk::str::starts_with(result, U'|')) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_clippy_clean) {
  const std::string output = R"(    Checking rtk v0.5.0
    Finished dev [unoptimized + debuginfo] target(s) in 1.53s
)";
  const std::string result = detail::filter_cargo_clippy(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo clippy: No issues found"));
}

TEST(cargo_cmd, test_filter_cargo_clippy_warnings) {
  const std::string output = R"(    Checking rtk v0.5.0
warning: unused variable: `x` [unused_variables]
 --> src/main.rs:10:9
  |
10|     let x = 5;
  |         ^ help: if this is intentional, prefix it with an underscore: `_x`

warning: this function has too many arguments [clippy::too_many_arguments]
 --> src/git.rs:16:1
  |
16| pub fn run(a: i32, b: i32, c: i32, d: i32, e: i32, f: i32, g: i32, h: i32) {}
  |

warning: `rtk` (bin) generated 2 warnings
    Finished dev [unoptimized + debuginfo] target(s) in 1.53s
)";
  const std::string result = detail::filter_cargo_clippy(output);
  EXPECT_TRUE(rtk::str::contains(result, "0 errors, 2 warnings"));
  EXPECT_TRUE(rtk::str::contains(result, "unused_variables"));
  EXPECT_TRUE(rtk::str::contains(result, "clippy::too_many_arguments"));
}

TEST(cargo_cmd, test_filter_cargo_clippy_includes_error_details) {
  const std::string output = R"(    Checking rtk v0.5.0
error: struct literals are not allowed here
warning: unused variable: `x` [unused_variables]
    Finished dev [unoptimized + debuginfo] target(s) in 1.53s
)";
  const std::string result = detail::filter_cargo_clippy(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo clippy: 1 errors, 1 warnings"));
  EXPECT_TRUE(rtk::str::contains(result, "Errors:"));
  EXPECT_TRUE(rtk::str::contains(result, "struct literals are not allowed here"));
}

TEST(cargo_cmd, test_filter_cargo_clippy_shows_full_error_block) {
  // Full multi-line error block must be shown so the developer can debug
  const std::string output = R"(    Checking rtk v0.5.0
error[E0308]: mismatched types
 --> src/main.rs:10:5
  |
9 |     fn foo() -> i32 {
  |                 --- expected `i32` because of return type
10|     "hello"
  |     ^^^^^^^ expected `i32`, found `&str`

error: aborting due to 1 previous error
)";
  const std::string result = detail::filter_cargo_clippy(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo clippy: 1 errors, 0 warnings")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "error[E0308]: mismatched types")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "src/main.rs:10:5")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "expected `i32`, found `&str`")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_clippy_multiple_errors_show_all_blocks) {
  const std::string output = R"(error[E0308]: mismatched types
 --> src/foo.rs:5:3

error[E0425]: cannot find value `x`
 --> src/bar.rs:12:9

error: aborting due to 2 previous errors
)";
  const std::string result = detail::filter_cargo_clippy(output);
  EXPECT_TRUE(rtk::str::contains(result, "2 errors")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "src/foo.rs:5:3")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "src/bar.rs:12:9")) << "got: " << result;
}


TEST(cargo_cmd, test_filter_cargo_install_success) {
  const std::string output = R"(  Installing rtk v0.11.0
  Downloading crates ...
  Downloaded anyhow v1.0.80
  Downloaded clap v4.5.0
   Compiling libc v0.2.153
   Compiling cfg-if v1.0.0
   Compiling anyhow v1.0.80
   Compiling clap v4.5.0
   Compiling rtk v0.11.0
    Finished `release` profile [optimized] target(s) in 45.23s
  Replacing /Users/user/.cargo/bin/rtk
   Replaced package `rtk v0.9.4` with `rtk v0.11.0` (/Users/user/.cargo/bin/rtk)
)";
  const std::string result = detail::filter_cargo_install(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo install")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "rtk v0.11.0")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "5 deps compiled")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Replaced")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Compiling")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Downloading")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_install_replace) {
  const std::string output = R"(  Installing rtk v0.11.0
   Compiling rtk v0.11.0
    Finished `release` profile [optimized] target(s) in 10.0s
  Replacing /Users/user/.cargo/bin/rtk
   Replaced package `rtk v0.9.4` with `rtk v0.11.0` (/Users/user/.cargo/bin/rtk)
)";
  const std::string result = detail::filter_cargo_install(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo install")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Replacing")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Replaced")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_install_error) {
  const std::string output = R"(  Installing rtk v0.11.0
   Compiling rtk v0.11.0
error[E0308]: mismatched types
 --> src/main.rs:10:5
  |
10|     "hello"
  |     ^^^^^^^ expected `i32`, found `&str`

error: aborting due to 1 previous error
)";
  const std::string result = detail::filter_cargo_install(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo install: 1 error")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "E0308")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "mismatched types")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "aborting")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_install_already_installed) {
  const std::string output = R"(  Ignored package `rtk v0.11.0`, is already installed
)";
  const std::string result = detail::filter_cargo_install(output);
  EXPECT_TRUE(rtk::str::contains(result, "already installed")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "rtk v0.11.0")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_install_up_to_date) {
  const std::string output = R"(  Ignored package `cargo-deb v2.1.0 (/Users/user/cargo-deb)`, is already installed
)";
  const std::string result = detail::filter_cargo_install(output);
  EXPECT_TRUE(rtk::str::contains(result, "already installed")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "cargo-deb v2.1.0")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_install_empty_output) {
  const std::string result = detail::filter_cargo_install("");
  EXPECT_TRUE(rtk::str::contains(result, "cargo install")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "0 deps compiled")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_install_path_warning) {
  const std::string output = R"(  Installing rtk v0.11.0
   Compiling rtk v0.11.0
    Finished `release` profile [optimized] target(s) in 10.0s
  Replacing /Users/user/.cargo/bin/rtk
   Replaced package `rtk v0.9.4` with `rtk v0.11.0` (/Users/user/.cargo/bin/rtk)
warning: be sure to add `/Users/user/.cargo/bin` to your PATH
)";
  const std::string result = detail::filter_cargo_install(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo install")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "be sure to add"))
      << "PATH warning should be kept: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Replaced")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_install_multiple_errors) {
  const std::string output = R"(  Installing rtk v0.11.0
   Compiling rtk v0.11.0
error[E0308]: mismatched types
 --> src/main.rs:10:5
  |
10|     "hello"
  |     ^^^^^^^ expected `i32`, found `&str`

error[E0425]: cannot find value `foo`
 --> src/lib.rs:20:9
  |
20|     foo
  |     ^^^ not found in this scope

error: aborting due to 2 previous errors
)";
  const std::string result = detail::filter_cargo_install(output);
  EXPECT_TRUE(rtk::str::contains(result, "2 errors")) << "should show 2 errors: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "E0308")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "E0425")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "aborting")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_install_forced_color_keeps_errors_and_crate) {
  // CARGO_TERM_COLOR=always wraps the verb and diagnostics in ANSI codes.
  const std::string output =
      "\x1b[1;32m  Installing\x1b[0m rtk-color-repro v0.1.0\n"
      "\x1b[1;32m   Compiling\x1b[0m rtk-color-repro v0.1.0\n"
      "\x1b[1;31merror\x1b[0m\x1b[1m[E0308]\x1b[0m: install diagnostic\n"
      " \x1b[1;34m--> \x1b[0msrc/main.rs:1:1\n"
      "\x1b[1;31merror\x1b[0m: aborting due to 1 previous error\n";
  const std::string result = detail::filter_cargo_install(output);
  EXPECT_TRUE(rtk::str::contains(result, "1 error")) << "should report the error: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "install diagnostic"))
      << "compiler error must survive: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "rtk-color-repro"))
      << "crate name must survive: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "aborting")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, U'\x1b')) << "ANSI codes must be stripped: " << result;
}

TEST(cargo_cmd, test_filter_cargo_install_forced_color_keeps_package_on_success) {
  const std::string output =
      "\x1b[1;32m  Installing\x1b[0m rtk v0.11.0\n"
      "\x1b[1;32m   Compiling\x1b[0m rtk v0.11.0\n"
      "\x1b[1;32m    Finished\x1b[0m `release` profile [optimized] target(s) in 10.0s\n"
      "\x1b[1;32m   Installed\x1b[0m package `rtk v0.11.0`\n"
      "\x1b[1m\x1b[33mwarning\x1b[0m\x1b[1m:\x1b[0m be sure to add `/x/bin` to your PATH\n";
  const std::string result = detail::filter_cargo_install(output);
  EXPECT_TRUE(rtk::str::contains(result, "rtk v0.11.0"))
      << "package name must survive forced color: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "be sure to add `/x/bin` to your PATH"))
      << "actionable colored PATH warning must survive as plain text: " << result;
  EXPECT_FALSE(rtk::str::contains(result, U'\x1b')) << "ANSI codes must be stripped: " << result;
}

TEST(cargo_cmd, test_filter_cargo_install_locking_and_blocking) {
  const std::string output = R"(  Locking 45 packages to latest compatible versions
  Blocking waiting for file lock on package cache
  Downloading crates ...
  Downloaded serde v1.0.200
   Compiling serde v1.0.200
   Compiling rtk v0.11.0
    Finished `release` profile [optimized] target(s) in 30.0s
  Installing rtk v0.11.0
)";
  const std::string result = detail::filter_cargo_install(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo install")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Locking")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Blocking")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Downloading")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_install_from_path) {
  const std::string output = R"(  Installing /Users/user/projects/rtk
   Compiling rtk v0.11.0
    Finished `release` profile [optimized] target(s) in 10.0s
)";
  const std::string result = detail::filter_cargo_install(output);
  // Path-based install: crate info not extracted from path
  EXPECT_TRUE(rtk::str::contains(result, "cargo install")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 deps compiled")) << "got: " << result;
}

TEST(cargo_cmd, test_format_crate_info) {
  EXPECT_EQ(detail::format_crate_info("rtk", "v0.11.0", ""), "rtk v0.11.0");
  EXPECT_EQ(detail::format_crate_info("rtk", "", ""), "rtk");
  EXPECT_EQ(detail::format_crate_info("", "", "package"), "package");
  EXPECT_EQ(detail::format_crate_info("", "v0.1.0", "fallback"), "fallback");
}


TEST(cargo_cmd, test_filter_cargo_nextest_all_pass) {
  const std::string output = R"(   Compiling rtk v0.15.2
    Finished `test` profile [unoptimized + debuginfo] target(s) in 0.04s
────────────────────────────
    Starting 301 tests across 1 binary
        PASS [   0.009s] (1/301) rtk::bin/rtk cargo_cmd::tests::test_one
        PASS [   0.008s] (2/301) rtk::bin/rtk cargo_cmd::tests::test_two
        PASS [   0.007s] (301/301) rtk::bin/rtk cargo_cmd::tests::test_last
────────────────────────────
     Summary [   0.192s] 301 tests run: 301 passed, 0 skipped
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_EQ(result, "cargo nextest: 301 passed (1 binary, 0.192s)") << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_with_failures) {
  const std::string output = R"(    Starting 4 tests across 1 binary (1 test skipped)
        PASS [   0.006s] (1/4) test-proj tests::passing_test
        FAIL [   0.006s] (2/4) test-proj tests::failing_test

  stderr ───

    thread 'tests::failing_test' panicked at src/lib.rs:15:9:
    assertion `left == right` failed
      left: 1
     right: 2

  Cancelling due to test failure: 2 tests still running
        PASS [   0.007s] (3/4) test-proj tests::another_passing
        FAIL [   0.006s] (4/4) test-proj tests::another_failing

  stderr ───

    thread 'tests::another_failing' panicked at src/lib.rs:20:9:
    something went wrong

────────────────────────────
     Summary [   0.007s] 4 tests run: 2 passed, 2 failed, 1 skipped
        FAIL [   0.006s] (2/4) test-proj tests::failing_test
        FAIL [   0.006s] (4/4) test-proj tests::another_failing
error: test run failed
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(rtk::str::contains(result, "tests::failing_test"))
      << "should contain first failure: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "tests::another_failing"))
      << "should contain second failure: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "panicked"))
      << "should contain stderr detail: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "2 passed, 2 failed, 1 skipped"))
      << "should contain summary: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "PASS"))
      << "should not contain PASS lines: " << result;
  // Post-summary FAIL recaps must not create duplicate FAIL header entries
  // (test names may appear in both header and stderr body naturally)
  EXPECT_EQ(rtk::str::matches_count(result, "FAIL ["), 2u)
      << "should have exactly 2 FAIL headers (no post-summary duplicates): " << result;
  EXPECT_FALSE(rtk::str::contains(result, "error: test run failed"))
      << "should not contain post-summary error line: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_with_skipped) {
  const std::string output = R"(    Starting 50 tests across 2 binaries (3 tests skipped)
        PASS [   0.010s] (1/50) rtk::bin/rtk test_one
        PASS [   0.010s] (50/50) rtk::bin/rtk test_last
────────────────────────────
     Summary [   0.500s] 50 tests run: 50 passed, 3 skipped
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_EQ(result, "cargo nextest: 50 passed, 3 skipped (2 binaries, 0.500s)")
      << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_single_failure_detail) {
  const std::string output = R"(    Starting 2 tests across 1 binary
        PASS [   0.005s] (1/2) proj tests::good
        FAIL [   0.005s] (2/2) proj tests::bad

  stderr ───

    thread 'tests::bad' panicked at src/lib.rs:5:9:
    assertion failed: false

────────────────────────────
     Summary [   0.010s] 2 tests run: 1 passed, 1 failed
        FAIL [   0.005s] (2/2) proj tests::bad
error: test run failed
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(rtk::str::contains(result, "assertion failed: false"))
      << "should show panic message: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 passed, 1 failed"))
      << "should show summary: " << result;
  // Post-summary recap must not duplicate FAIL headers
  EXPECT_EQ(rtk::str::matches_count(result, "FAIL ["), 1u)
      << "should have exactly 1 FAIL header (no post-summary duplicate): " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_timeout_is_a_failure) {
  const std::string output = R"(    Starting 2 tests across 1 binary (5 tests skipped)
        PASS [   0.001s] (1/2) fx tests::pass_fast
     TIMEOUT [   2.002s] (2/2) fx tests::hang

  stdout ───

    running 1 test

────────────────────────────
     Summary [   2.004s] 2 tests run: 1 passed, 1 timed out, 5 skipped
     TIMEOUT [   2.002s] (2/2) fx tests::hang
error: test run failed
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(rtk::str::contains(result, "TIMEOUT [   2.002s] (2/2) fx tests::hang"))
      << "should show the timed-out test: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 passed, 1 timed out, 5 skipped"))
      << "should count the timeout: " << result;
  EXPECT_EQ(rtk::str::matches_count(result, "TIMEOUT ["), 1u) << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_retried_failure_keeps_details) {
  const std::string output = R"(    Starting 2 tests across 1 binary (5 tests skipped)
        PASS [   0.001s] (1/2) fx tests::pass_fast
  TRY 1 FAIL [   0.003s] (2/2) fx tests::fail_fast

  stderr ───

    thread 'tests::fail_fast' panicked at src/lib.rs:9:9:
    assertion `left == right` failed
      left: 1
     right: 2

  RETRY 2/3 [         ] (2/2) fx tests::fail_fast
  TRY 3 FAIL [   0.003s] (2/2) fx tests::fail_fast

  stderr ───

    thread 'tests::fail_fast' panicked at src/lib.rs:9:9:
    assertion `left == right` failed
      left: 1
     right: 2

────────────────────────────
     Summary [   0.013s] 2 tests run: 1 passed, 1 failed, 5 skipped
  TRY 3 FAIL [   0.003s] (2/2) fx tests::fail_fast
error: test run failed
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(rtk::str::contains(result, "TRY 3 FAIL [   0.003s] (2/2) fx tests::fail_fast"))
      << "should name the failing test: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "assertion `left == right` failed"))
      << "should keep the panic message: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 passed, 1 failed, 5 skipped"))
      << "should show summary: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_retried_timeout_keeps_name) {
  const std::string output = R"(────────────
    Starting 2 tests across 1 binary (2 tests skipped)
        PASS [   0.005s] (1/2) fx tests::pass_fast
        SLOW [>  1.000s] (───) fx tests::hang
TRY 1 TRMNTG [>  2.000s] (───) fx tests::hang
   TRY 1 TMT [   2.003s] (───) fx tests::hang
  stdout ───

    running 1 test
    hang stdout line

    (test timed out)

  TRY 2 SLOW [>  1.000s] (───) fx tests::hang
TRY 2 TRMNTG [>  2.000s] (───) fx tests::hang
   TRY 2 TMT [   2.004s] (2/2) fx tests::hang
  stdout ───

    running 1 test
    hang stdout line

    (test timed out)

────────────
     Summary [   4.010s] 2 tests run: 1 passed, 1 timed out, 2 skipped
   TRY 2 TMT [   2.004s] (2/2) fx tests::hang
error: test run failed
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(rtk::str::contains(result, "TRY 2 TMT [   2.004s] (2/2) fx tests::hang"))
      << "should name the timed-out test: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "(test timed out)"))
      << "should keep the output of the last attempt: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "TRY 1 TMT")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 passed, 1 timed out, 2 skipped"))
      << "should count the timeout: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_passed_on_retry_is_not_a_failure) {
  // The flaky attempt's block is not the open one when `TRY 2 PASS` arrives, fail_fast's is
  const std::string output = R"(────────────
    Starting 2 tests across 1 binary (2 tests skipped)
  TRY 1 FAIL [   0.004s] (───) fx tests::flaky
  stdout ───

    running 1 test
    test tests::flaky ... FAILED

    failures:

    failures:
        tests::flaky

    test result: FAILED. 0 passed; 1 failed; 0 ignored; 0 measured; 3 filtered out; finished in 0.00s

  stderr ───

    thread 'tests::flaky' (229) panicked at src/lib.rs:23:13:
    flaky first attempt
    note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace

  TRY 1 FAIL [   0.004s] (───) fx tests::fail_fast
  stdout ───

    running 1 test
    fail_fast stdout line
    test tests::fail_fast ... FAILED

    failures:

    failures:
        tests::fail_fast

    test result: FAILED. 0 passed; 1 failed; 0 ignored; 0 measured; 3 filtered out; finished in 0.00s

  stderr ───

    thread 'tests::fail_fast' (230) panicked at src/lib.rs:9:9:
    assertion `left == right` failed
      left: 1
     right: 2
    note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace

  TRY 2 PASS [   0.005s] (1/2) fx tests::flaky
  TRY 2 FAIL [   0.005s] (───) fx tests::fail_fast
  stdout ───

    running 1 test
    fail_fast stdout line
    test tests::fail_fast ... FAILED

    failures:

    failures:
        tests::fail_fast

    test result: FAILED. 0 passed; 1 failed; 0 ignored; 0 measured; 3 filtered out; finished in 0.00s

  stderr ───

    thread 'tests::fail_fast' (234) panicked at src/lib.rs:9:9:
    assertion `left == right` failed
      left: 1
     right: 2
    note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace

  TRY 3 FAIL [   0.005s] (2/2) fx tests::fail_fast
  stdout ───

    running 1 test
    fail_fast stdout line
    test tests::fail_fast ... FAILED

    failures:

    failures:
        tests::fail_fast

    test result: FAILED. 0 passed; 1 failed; 0 ignored; 0 measured; 3 filtered out; finished in 0.00s

  stderr ───

    thread 'tests::fail_fast' (236) panicked at src/lib.rs:9:9:
    assertion `left == right` failed
      left: 1
     right: 2
    note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace

────────────
     Summary [   0.017s] 2 tests run: 1 passed (1 flaky), 1 failed, 2 skipped
   FLAKY 2/3 [   0.005s] (1/2) fx tests::flaky
  TRY 3 FAIL [   0.005s] (2/2) fx tests::fail_fast
error: test run failed
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_FALSE(rtk::str::contains(result, "tests::flaky"))
      << "a test that passed on retry is not a failure: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "flaky first attempt")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "TRY 3 FAIL [   0.005s] (2/2) fx tests::fail_fast"))
      << "should keep the test that kept failing: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 passed, 1 failed, 2 skipped"))
      << "should show summary: " << result;
  const double savings =
      100.0 - (static_cast<double>(result.size()) / static_cast<double>(output.size())) * 100.0;
  EXPECT_TRUE(savings >= 20.0) << "savings below 20%: " << savings << "%";
}

TEST(cargo_cmd, test_filter_cargo_nextest_retries_keep_only_the_last_attempt) {
  const std::string output = R"(────────────
    Starting 2 tests across 1 binary (2 tests skipped)
        PASS [   0.005s] (1/2) fx tests::pass_fast
  TRY 1 FAIL [   0.005s] (───) fx tests::fail_fast
  stdout ───

    running 1 test
    fail_fast stdout line
    test tests::fail_fast ... FAILED

    failures:

    failures:
        tests::fail_fast

    test result: FAILED. 0 passed; 1 failed; 0 ignored; 0 measured; 3 filtered out; finished in 0.00s

  stderr ───

    thread 'tests::fail_fast' (152) panicked at src/lib.rs:9:9:
    assertion `left == right` failed
      left: 1
     right: 2
    note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace

  TRY 2 FAIL [   0.005s] (───) fx tests::fail_fast
  stdout ───

    running 1 test
    fail_fast stdout line
    test tests::fail_fast ... FAILED

    failures:

    failures:
        tests::fail_fast

    test result: FAILED. 0 passed; 1 failed; 0 ignored; 0 measured; 3 filtered out; finished in 0.00s

  stderr ───

    thread 'tests::fail_fast' (154) panicked at src/lib.rs:9:9:
    assertion `left == right` failed
      left: 1
     right: 2
    note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace

  TRY 3 FAIL [   0.005s] (2/2) fx tests::fail_fast
  stdout ───

    running 1 test
    fail_fast stdout line
    test tests::fail_fast ... FAILED

    failures:

    failures:
        tests::fail_fast

    test result: FAILED. 0 passed; 1 failed; 0 ignored; 0 measured; 3 filtered out; finished in 0.00s

  stderr ───

    thread 'tests::fail_fast' (156) panicked at src/lib.rs:9:9:
    assertion `left == right` failed
      left: 1
     right: 2
    note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace

────────────
     Summary [   0.017s] 2 tests run: 1 passed, 1 failed, 2 skipped
  TRY 3 FAIL [   0.005s] (2/2) fx tests::fail_fast
error: test run failed
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(rtk::str::contains(result, "TRY 3 FAIL [   0.005s] (2/2) fx tests::fail_fast"))
      << "should name the failing test: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "thread 'tests::fail_fast' (156) panicked"))
      << "should keep the last panic: " << result;
  EXPECT_EQ(rtk::str::matches_count(result, "panicked at"), 1u) << result;
  EXPECT_EQ(rtk::str::matches_count(result, "TRY "), 1u) << result;
  const double savings =
      100.0 - (static_cast<double>(result.size()) / static_cast<double>(output.size())) * 100.0;
  EXPECT_TRUE(savings >= 20.0) << "savings below 20%: " << savings << "%";
}

TEST(cargo_cmd, test_filter_cargo_nextest_retries_keep_each_failing_test) {
  const std::string output = R"(    Starting 2 tests across 1 binary (3 tests skipped)
  TRY 1 FAIL [   0.004s] (───) fx tests::fail_fast
  stderr ───

    fail_fast attempt 1

  TRY 1 FAIL [   0.004s] (───) fx tests::fail_other
  stderr ───

    fail_other attempt 1

  TRY 2 FAIL [   0.004s] (1/2) fx tests::fail_other
  stderr ───

    fail_other attempt 2

  TRY 2 FAIL [   0.005s] (2/2) fx tests::fail_fast
  stderr ───

    fail_fast attempt 2

────────────
     Summary [   0.017s] 2 tests run: 0 passed, 2 failed, 3 skipped
  TRY 2 FAIL [   0.004s] (1/2) fx tests::fail_other
  TRY 2 FAIL [   0.005s] (2/2) fx tests::fail_fast
error: test run failed
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(rtk::str::contains(result, "fail_other attempt 2")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "fail_fast attempt 2")) << result;
  EXPECT_FALSE(rtk::str::contains(result, "attempt 1")) << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_exec_failed_is_a_failure) {
  // the summary line alone decides the verdict; its order is nextest's own
  const std::string output = R"(    Starting 1 test across 1 binary
────────────────────────────
     Summary [   0.005s] 1 test run: 0 passed, 1 exec failed
error: test run failed
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(rtk::str::contains(result, "0 passed, 1 exec failed"))
      << "should count the exec failure instead of reporting a green run: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_multiple_binaries) {
  const std::string output = R"(    Starting 100 tests across 5 binaries
        PASS [   0.010s] (100/100) test_last
────────────────────────────
     Summary [   1.234s] 100 tests run: 100 passed, 0 skipped
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_EQ(result, "cargo nextest: 100 passed (5 binaries, 1.234s)") << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_compilation_stripped) {
  const std::string output = R"(   Compiling serde v1.0.200
   Compiling rtk v0.15.2
   Downloading crates ...
    Finished `test` profile [unoptimized + debuginfo] target(s) in 5.00s
────────────────────────────
    Starting 10 tests across 1 binary
        PASS [   0.010s] (10/10) test_last
────────────────────────────
     Summary [   0.050s] 10 tests run: 10 passed, 0 skipped
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_FALSE(rtk::str::contains(result, "Compiling"))
      << "should strip Compiling: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Downloading"))
      << "should strip Downloading: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Finished")) << "should strip Finished: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "cargo nextest: 10 passed")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_empty) {
  const std::string result = detail::filter_cargo_nextest("");
  EXPECT_TRUE(result.empty()) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_cancellation_notice) {
  const std::string output = R"(    Starting 3 tests across 1 binary
        FAIL [   0.005s] (1/3) proj tests::bad

  stderr ───

    thread panicked at 'oops'

  Cancelling due to test failure: 2 tests still running
────────────────────────────
     Summary [   0.010s] 3 tests run: 2 passed, 1 failed
        FAIL [   0.005s] (1/3) proj tests::bad
error: test run failed
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(rtk::str::contains(result, "Cancelling due to test failure"))
      << "should include cancel notice: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 failed"))
      << "should show failure count: " << result;
  // Post-summary recap must not duplicate FAIL headers
  EXPECT_EQ(rtk::str::matches_count(result, "FAIL ["), 1u)
      << "should have exactly 1 FAIL header (no post-summary duplicate): " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_slow_annotation_keeps_failed_and_skipped) {
  // cargo-nextest 0.9.143 puts `(N slow)` directly after `passed` (#4420)
  const std::string output = R"(    Starting 3 tests across 1 binary (1 test skipped)
        PASS [   0.004s] (1/3) scratch tests::passing
        FAIL [   0.005s] (2/3) scratch tests::failing

  stderr ───

    thread 'tests::failing' panicked at src/lib.rs:14:9:
    assertion `left == right` failed
      left: 1
     right: 2

        SLOW [>  1.000s] (───────) scratch tests::slow
        PASS [   2.502s] (3/3) scratch tests::slow
────────────
     Summary [   2.503s] 3 tests run: 2 passed (1 slow), 1 failed, 1 skipped
        FAIL [   0.005s] (2/3) scratch tests::failing
error: test run failed
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(rtk::str::contains(result, "cargo nextest: 2 passed, 1 failed, 1 skipped"))
      << "should keep failed and skipped counts: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "FAIL [   0.005s] (2/3) scratch tests::failing"))
      << "should keep the failure block: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "panicked"))
      << "should keep failure stderr: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_slow_annotation_all_pass) {
  const std::string output = R"(    Starting 2 tests across 1 binary
        PASS [   0.004s] (1/2) scratch tests::passing
        PASS [   2.502s] (2/2) scratch tests::slow
────────────
     Summary [   2.503s] 2 tests run: 2 passed (1 slow), 0 skipped
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_EQ(result, "cargo nextest: 2 passed (1 binary, 2.503s)") << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_combined_annotation_keeps_failed_and_skipped) {
  // cargo-nextest 0.9.143 with retries: `(1 slow, 1 flaky)` after `passed`
  const std::string output =
      rtk::test::fixture("tests/fixtures/cargo_nextest_slow_flaky_failed_raw.txt");
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(
      rtk::str::contains(result, "cargo nextest: 2 passed, 1 failed, 4 skipped (1 binary, 1.503s)"))
      << "should keep failed and skipped counts: " << result;
}

TEST(cargo_cmd, test_filter_cargo_nextest_summary_regex_fallback) {
  const std::string output = R"(    Starting 5 tests across 1 binary
        PASS [   0.005s] (5/5) test_last
────────────────────────────
     Summary MALFORMED LINE
)";
  const std::string result = detail::filter_cargo_nextest(output);
  EXPECT_TRUE(rtk::str::contains(result, "Summary MALFORMED"))
      << "should fall back to raw summary: " << result;
}

// --- Streaming handler tests ---

TEST(cargo_cmd, test_cargo_build_stream_success) {
  const std::string input =
      "   Compiling libc v0.2.153\n   Compiling cfg-if v1.0.0\n   Compiling rtk v0.5.0\n    Finished dev [unoptimized + debuginfo] target(s) in 15.23s\n";
  rtk::core::stream::BlockStreamFilter<CargoBuildHandler> f(
      CargoBuildHandler::with_label("build"));
  const std::string result = run_block(f, input, 0);
  EXPECT_TRUE(rtk::str::contains(result, "3 crates compiled")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Finished")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Compiling")) << "got: " << result;
}

TEST(cargo_cmd, test_cargo_build_stream_success_uses_raw_when_summary_is_larger) {
  const std::string input(TINY_BUILD_SUCCESS_OUTPUT);
  rtk::core::stream::BlockStreamFilter<CargoBuildHandler> f(
      CargoBuildHandler::with_label("build"));
  const std::string result = run_block(f, input, 0);
  EXPECT_EQ(result, input);
}

TEST(cargo_cmd, test_cargo_build_stream_json_success) {
  const std::string input =
      "   Compiling demo v0.1.0 (/tmp/demo)\n"
      R"({"reason":"compiler-artifact","package_id":"demo 0.1.0","target":{"name":"demo"},"executable":"/tmp/demo/target/debug/demo"})"
      "\n"
      "    Finished `dev` profile [unoptimized + debuginfo] target(s) in 0.39s\n"
      R"({"reason":"build-finished","success":true})"
      "\n";
  rtk::core::stream::BlockStreamFilter<CargoBuildHandler> f(
      CargoBuildHandler::with_label("build"));
  const std::string result = run_block(f, input, 0);
  EXPECT_TRUE(rtk::str::contains(result, "1 crates compiled")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Finished")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "error")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Compiling")) << "got: " << result;
}

TEST(cargo_cmd, test_cargo_build_stream_errors) {
  const std::string input = R"(   Compiling rtk v0.5.0
error[E0308]: mismatched types
 --> src/main.rs:10:5
  |
10|     "hello"
  |     ^^^^^^^ expected `i32`, found `&str`

error: aborting due to 1 previous error
)";
  rtk::core::stream::BlockStreamFilter<CargoBuildHandler> f(
      CargoBuildHandler::with_label("build"));
  const std::string result = run_block(f, input, 1);
  EXPECT_TRUE(rtk::str::contains(result, "E0308")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "mismatched types")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 errors")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "aborting")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_build_json_warning_rendered) {
  const std::string input =
      "   Compiling v_cargo v0.1.0 (/tmp/v_cargo)\n"
      R"({"reason":"compiler-message","package_id":"v_cargo 0.1.0","message":{"level":"warning","message":"unused variable: `x`","rendered":"warning: unused variable: `x`\n --> src/main.rs:2:9"}})"
      "\n"
      R"({"reason":"build-finished","success":true})"
      "\n";
  const std::string result = detail::filter_cargo_build_labeled(input, "build", 0);
  EXPECT_TRUE(rtk::str::contains(result, "unused variable")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 warnings")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "crates compiled")) << "got: " << result;
}

TEST(cargo_cmd, test_cargo_check_stream_success_label) {
  const std::string input =
      "   Checking demo v0.1.0 (/tmp/demo)\n    Finished dev [unoptimized + debuginfo] target(s) in 0.42s\n";
  rtk::core::stream::BlockStreamFilter<CargoBuildHandler> f(
      CargoBuildHandler::with_label("check"));
  const std::string result = run_block(f, input, 0);
  EXPECT_TRUE(rtk::str::contains(result, "cargo check")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "cargo build")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_build_labeled_clippy_json_not_clean) {
  const std::string input =
      "    Checking demo v0.1.0 (/tmp/demo)\n"
      R"({"reason":"compiler-message","message":{"code":{"code":"E0308"},"level":"error","message":"mismatched types","rendered":"error[E0308]: mismatched types\n --> src/main.rs:2:18"}})"
      "\n"
      R"({"reason":"build-finished","success":false})"
      "\n";
  const std::string result = detail::filter_cargo_build_labeled(input, "clippy", 1);
  EXPECT_TRUE(rtk::str::contains(result, "cargo clippy:")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 errors")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "No issues found"))
      << "json clippy errors must not be swallowed: " << result;
}

TEST(cargo_cmd, test_filter_cargo_clippy_json_clean) {
  const std::string input =
      "    Checking demo v0.1.0 (/tmp/demo)\n"
      R"({"reason":"compiler-artifact","package_id":"demo 0.1.0","target":{"name":"demo"}})"
      "\n"
      R"({"reason":"build-finished","success":true})"
      "\n";
  EXPECT_EQ(detail::filter_cargo_clippy_json(input, 0), "cargo clippy: No issues found");
}

TEST(cargo_cmd, test_filter_cargo_clippy_json_warnings) {
  const std::string input =
      "    Checking demo v0.1.0 (/tmp/demo)\n"
      R"({"reason":"compiler-message","message":{"level":"warning","message":"unused variable: `x`","rendered":"warning: unused variable: `x`\n --> src/main.rs:2:9"}})"
      "\n"
      R"({"reason":"build-finished","success":true})"
      "\n";
  const std::string result = detail::filter_cargo_clippy_json(input, 0);
  EXPECT_TRUE(rtk::str::contains(result, "unused variable")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "cargo clippy: 0 errors, 1 warnings")) << "got: " << result;
}

TEST(cargo_cmd, test_batch_filter_nonzero_exit_without_diagnostics_is_not_compiled) {
  // build-script failure: exit 101, no compiler-message diagnostics parsed.
  const std::string input =
      "   Compiling demo v0.1.0 (/tmp/demo)\n"
      R"({"reason":"build-finished","success":false})"
      "\n";
  const std::string result = detail::filter_cargo_build_labeled(input, "build", 101);
  EXPECT_FALSE(rtk::str::contains(result, "crates compiled"))
      << "a failed build must not be reported as compiled: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "cargo build: failed (exit 101)")) << "got: " << result;
}

TEST(cargo_cmd, test_failure_summary_line_is_first) {
  detail::JsonDiagnostics json;
  json.errors = {"error[E0308]: mismatched types"};
  const std::string out = detail::cargo_build_failure_summary(1, 1, 0, json, "build", 101);
  EXPECT_TRUE(rtk::str::starts_with(out, "cargo build: 1 errors"))
      << "summary line must come first: " << out;
}

TEST(cargo_cmd, test_filter_cargo_build_labeled_check) {
  const std::string input =
      R"({"reason":"compiler-message","message":{"level":"error","message":"mismatched types","rendered":"error[E0308]: mismatched types\n --> src/main.rs:2:18"}})"
      "\n"
      R"({"reason":"build-finished","success":false})"
      "\n";
  const std::string result = detail::filter_cargo_build_labeled(input, "check", 1);
  EXPECT_TRUE(rtk::str::contains(result, "cargo check:")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "cargo build:")) << "got: " << result;
}

TEST(cargo_cmd, test_extract_json_diagnostics_strips_ansi) {
  const std::string output =
      R"({"reason":"compiler-message","message":{"level":"error","message":"mismatched types","rendered":"\u001b[1m\u001b[31merror[E0308]\u001b[0m: mismatched types"}})"
      "\n"
      R"({"reason":"build-finished","success":false})"
      "\n";
  const detail::JsonDiagnostics json = detail::extract_json_diagnostics(output);
  EXPECT_EQ(json.errors.size(), 1u);
  EXPECT_FALSE(rtk::str::contains(json.errors[0], U'\u001b'))
      << "ansi escapes must be stripped: " << rtk::str::debug(json.errors[0]);
  EXPECT_TRUE(rtk::str::contains(json.errors[0], "error[E0308]"))
      << "got: " << rtk::str::debug(json.errors[0]);
}

TEST(cargo_cmd, test_extract_json_diagnostics_skips_generated_summary) {
  const std::string output =
      R"({"reason":"compiler-message","message":{"level":"warning","message":"unused variable: `x`","rendered":"warning: unused variable: `x`"}})"
      "\n"
      R"({"reason":"compiler-message","message":{"level":"warning","message":"`demo` (bin \"demo\") generated 1 warning","rendered":"warning: `demo` (bin \"demo\") generated 1 warning"}})"
      "\n"
      R"({"reason":"build-finished","success":true})"
      "\n";
  const detail::JsonDiagnostics json = detail::extract_json_diagnostics(output);
  EXPECT_EQ(json.warnings.size(), 1u) << "generated summary must not inflate the count";
  bool any_generated = false;
  for (const std::string& w : json.warnings) {
    if (rtk::str::contains(w, "generated")) any_generated = true;
  }
  EXPECT_FALSE(any_generated) << "the generated summary line must not appear in the output";
}

TEST(cargo_cmd, test_extract_json_diagnostics_counts_ice_as_error) {
  const std::string output =
      R"({"reason":"compiler-message","message":{"level":"error: internal compiler error","message":"unexpected panic","rendered":"error: internal compiler error: unexpected panic"}})"
      "\n"
      R"({"reason":"build-finished","success":false})"
      "\n";
  const detail::JsonDiagnostics json = detail::extract_json_diagnostics(output);
  EXPECT_EQ(json.errors.size(), 1u) << "an ICE must count as an error";
  EXPECT_TRUE(rtk::str::contains(json.errors[0], "internal compiler error"))
      << "got: " << rtk::str::debug(json.errors[0]);
}

TEST(cargo_cmd, test_json_format_inline_eq) {
  EXPECT_TRUE(detail::has_json_message_format(owned({"--message-format=json"})));
}

TEST(cargo_cmd, test_json_format_space_separated) {
  EXPECT_TRUE(detail::has_json_message_format(owned({"--message-format", "json"})));
}

TEST(cargo_cmd, test_json_format_rendered_ansi) {
  EXPECT_TRUE(
      detail::has_json_message_format(owned({"--message-format=json-diagnostic-rendered-ansi"})));
}

TEST(cargo_cmd, test_json_format_render_diagnostics) {
  EXPECT_TRUE(
      detail::has_json_message_format(owned({"--message-format=json-render-diagnostics"})));
}

TEST(cargo_cmd, test_json_format_space_rendered) {
  EXPECT_TRUE(detail::has_json_message_format(
      owned({"--message-format", "json-diagnostic-rendered-ansi"})));
}

TEST(cargo_cmd, test_non_json_format_not_detected) {
  EXPECT_FALSE(detail::has_json_message_format(owned({"--message-format=human"})));
}

TEST(cargo_cmd, test_no_format_flag) {
  EXPECT_FALSE(detail::has_json_message_format(owned({"--release", "-p", "my-crate"})));
}

TEST(cargo_cmd, test_json_format_among_other_args) {
  EXPECT_TRUE(detail::has_json_message_format(
      owned({"--release", "-p", "my-crate", "--message-format=json"})));
}

TEST(cargo_cmd, test_json_format_trailing_message_format_no_value) {
  EXPECT_FALSE(detail::has_json_message_format(owned({"--message-format"})));
}

TEST(cargo_cmd, test_json_format_last_occurrence_wins) {
  EXPECT_FALSE(detail::has_json_message_format(
      owned({"--message-format=json", "--message-format=human"})));
  EXPECT_TRUE(detail::has_json_message_format(
      owned({"--message-format=human", "--message-format=json"})));
}

TEST(cargo_cmd, test_filter_cargo_build_json_failure_not_compiled) {
  const std::string output =
      R"({"reason":"compiler-message","message":{"rendered":"error[E0277]: the trait bound is not satisfied","level":"error","message":"trait bound"}})"
      "\n"
      R"({"reason":"build-finished","success":false})"
      "\n";
  const std::string result = detail::filter_cargo_build(output);
  EXPECT_TRUE(rtk::str::contains(result, "E0277")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 errors")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "crates compiled")) << "got: " << result;
}

TEST(cargo_cmd, test_filter_cargo_build_json_errors_capped) {
  const size_t total = rtk::core::truncate::CAP_ERRORS + 5;
  std::string output;
  for (size_t i = 0; i < total; i++) {
    output += fmt::format(
        R"re({{"reason":"compiler-message","message":{{"code":{{"code":"E0308"}},"level":"error","message":"mismatched types","rendered":"error[E0308]: mismatched types ({})"}}}})re",
        i);
    output.push_back('\n');
  }
  output += R"({"reason":"build-finished","success":false})";
  output.push_back('\n');

  const std::string result = detail::filter_cargo_build(output);
  const size_t rendered = rtk::str::matches_count(result, "error[E0308]");
  EXPECT_EQ(rendered, rtk::core::truncate::CAP_ERRORS) << "json errors must be capped: " << result;
  EXPECT_TRUE(rtk::str::contains(
      result, fmt::format("… +{} more errors", total - rtk::core::truncate::CAP_ERRORS)))
      << "expected overflow hint: " << result;
  EXPECT_TRUE(rtk::str::contains(result, fmt::format("{} errors", total)))
      << "summary must report the real total: " << result;
}

TEST(cargo_cmd, test_filter_cargo_build_json_savings) {
  // Real --message-format=json lines carry a verbose envelope (spans,
  // children, code, message) around the human `rendered` text. The filter
  // keeps only `rendered` and caps the list, so savings come from both
  // dropping the envelope and capping a large failing build.
  const std::string template_ =
      R"re({"reason":"compiler-message","package_id":"demo 0.1.0 (path+file:///tmp/demo)","manifest_path":"/tmp/demo/Cargo.toml","target":{"kind":["bin"],"crate_types":["bin"],"name":"demo","src_path":"/tmp/demo/src/main.rs","edition":"2021","doc":true,"doctest":false,"test":true},"message":{"rendered":"error[E0308]: mismatched types\n  --> src/main.rs:IDX:18\n   |\nIDX |     let _xIDX: i32 = \"errIDX\";\n   |               ---   ^^^^^^^ expected `i32`, found `&str`\n   |               |\n   |               expected due to this\n\n","$message_type":"diagnostic","children":[{"children":[],"code":null,"level":"note","message":"expected due to the type annotation here","rendered":null,"spans":[]}],"code":{"code":"E0308","explanation":null},"level":"error","message":"mismatched types","spans":[{"byte_end":40,"byte_start":33,"column_end":25,"column_start":18,"expansion":null,"file_name":"src/main.rs","is_primary":true,"label":"expected `i32`, found `&str`","line_end":IDX,"line_start":IDX,"suggested_replacement":null,"suggestion_applicability":null,"text":[{"highlight_end":25,"highlight_start":18,"text":"    let _xIDX: i32 = \"errIDX\";"}]}]}})re";

  const size_t total = rtk::core::truncate::CAP_ERRORS + 30;
  std::string input;
  for (size_t i = 0; i < total; i++) {
    input += rtk::str::replace(template_, "IDX", fmt::format("{}", i));
    input.push_back('\n');
  }
  input += R"({"reason":"build-finished","success":false})";
  input.push_back('\n');

  const std::string result = detail::filter_cargo_build(input);

  // The cap is what bounds the output, so assert it holds here too.
  const size_t rendered = rtk::str::matches_count(result, "error[E0308]");
  EXPECT_EQ(rendered, rtk::core::truncate::CAP_ERRORS) << "json errors must be capped: " << result;
  EXPECT_TRUE(rtk::str::contains(
      result, fmt::format("… +{} more errors", total - rtk::core::truncate::CAP_ERRORS)))
      << "expected overflow hint: " << result;

  const size_t raw = rtk::str::split_whitespace(input).size();
  const size_t out = rtk::str::split_whitespace(result).size();
  const double savings = 100.0 - (static_cast<double>(out) / static_cast<double>(raw)) * 100.0;
  EXPECT_TRUE(savings >= 60.0) << "token savings dropped below 60%: " << savings << "%";
}

TEST(cargo_cmd, test_cargo_test_stream_all_pass) {
  const std::string input = R"(   Compiling rtk v0.5.0
    Finished test [unoptimized + debuginfo] target(s) in 2.53s
     Running target/debug/deps/rtk-abc123

running 15 tests
test utils::tests::test_truncate_short_string ... ok
test utils::tests::test_truncate_long_string ... ok
test utils::tests::test_strip_ansi_simple ... ok

test result: ok. 15 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.01s
)";
  rtk::core::stream::BlockStreamFilter<CargoTestHandler> f(CargoTestHandler::new_());
  const std::string result = run_block(f, input, 0);
  EXPECT_TRUE(rtk::str::contains(result, "cargo test: 15 passed (1 suite, 0.01s)")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Compiling")) << "got: " << result;
}

TEST(cargo_cmd, test_cargo_test_stream_failures) {
  const std::string input = R"(running 5 tests
test foo::test_a ... ok
test foo::test_b ... FAILED
test foo::test_c ... ok

failures:

---- foo::test_b stdout ----
thread 'foo::test_b' panicked at 'assert_eq!(1, 2)'

failures:
    foo::test_b

test result: FAILED. 4 passed; 1 failed; 0 ignored; 0 measured; 0 filtered out
)";
  rtk::core::stream::BlockStreamFilter<CargoTestHandler> f(CargoTestHandler::new_());
  const std::string result = run_block(f, input, 1);
  EXPECT_TRUE(rtk::str::contains(result, "test_b")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "panicked")) << "got: " << result;
}

TEST(cargo_cmd, test_cargo_test_stream_multi_suite) {
  const std::string input = R"(     Running unittests src/lib.rs (target/debug/deps/rtk-abc123)

running 50 tests
test result: ok. 50 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.45s

     Running unittests src/main.rs (target/debug/deps/rtk-def456)

running 30 tests
test result: ok. 30 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.30s
)";
  rtk::core::stream::BlockStreamFilter<CargoTestHandler> f(CargoTestHandler::new_());
  const std::string result = run_block(f, input, 0);
  EXPECT_TRUE(rtk::str::contains(result, "cargo test: 80 passed (2 suites, 0.75s)")) << "got: " << result;
}

TEST(cargo_cmd, test_cargo_test_stream_compile_error) {
  const std::string input = R"(   Compiling rtk v0.31.0 (/workspace/projects/rtk)
error[E0425]: cannot find value `missing_symbol` in this scope
 --> tests/repro_compile_fail.rs:3:13
  |
3 |     let _ = missing_symbol;
  |             ^^^^^^^^^^^^^^ not found in this scope

For more information about this error, try `rustc --explain E0425`.
error: could not compile `rtk` (test "repro_compile_fail") due to 1 previous error
)";
  rtk::core::stream::BlockStreamFilter<CargoTestHandler> f(CargoTestHandler::new_());
  const std::string result = run_block(f, input, 1);
  EXPECT_TRUE(rtk::str::contains(result, "cargo test:")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 errors")) << "got: " << result;
}

TEST(cargo_cmd, test_cargo_test_stream_json_compile_error) {
  const std::string input =
      "   Compiling v_cargo v0.1.0 (/tmp/v_cargo)\n"
      R"({"reason":"compiler-message","package_id":"v_cargo 0.1.0","message":{"code":{"code":"E0425"},"level":"error","message":"cannot find value `missing_symbol` in this scope","rendered":"error[E0425]: cannot find value `missing_symbol` in this scope\n --> tests/repro.rs:3:13"}})"
      "\n"
      R"({"reason":"build-finished","success":false})"
      "\n";
  rtk::core::stream::BlockStreamFilter<CargoTestHandler> f(CargoTestHandler::new_());
  const std::string result = run_block(f, input, 101);
  EXPECT_FALSE(rtk::str::trim(result).empty()) << "json compile error must not be silent";
  EXPECT_TRUE(rtk::str::contains(result, "cargo test:")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 errors")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "E0425")) << "diagnostic must be surfaced: " << result;
}

TEST(cargo_cmd, test_cargo_test_stream_no_diagnostic_falls_back_to_raw) {
  // "could not compile" sets has_compile_errors but is skipped by the build
  // re-scan, so the reused filter yields a success-shaped line. We must not
  // trust it — fall back to the raw tail instead of a bogus "compiled".
  const std::string input =
      "   Compiling foo v0.1.0 (/tmp/foo)\n"
      "error: could not compile `foo` (test \"bar\") due to previous error\n";
  rtk::core::stream::BlockStreamFilter<CargoTestHandler> f(CargoTestHandler::new_());
  const std::string result = run_block(f, input, 101);
  EXPECT_FALSE(rtk::str::contains(result, "crates compiled"))
      << "must not report a failed test run as compiled: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "could not compile")) << "got: " << result;
}

}  // namespace
}  // namespace rtk::cmds::rust::cargo_cmd
