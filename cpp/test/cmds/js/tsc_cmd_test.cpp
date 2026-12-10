// Tests for cmds/js/tsc_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/js/tsc_cmd.rs. Inputs, assertions and assertion messages are the
// Rust ones; `include_str!` fixtures are `rtk::test::fixture`.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <memory>
#include <optional>
#include <string>

#include "cmds/js/tsc_cmd.hpp"
#include "compat/str.hpp"
#include "core/stream.hpp"
#include "support/fixture.hpp"

namespace {

using rtk::cmds::js::tsc_cmd::detail::TscHandler;
using rtk::cmds::js::tsc_cmd::filter_tsc_output;
using rtk::core::stream::BlockStreamFilter;
using rtk::core::stream::tests::run_block_filter;

TEST(tsc_cmd, test_filter_tsc_output) {
  const std::string output = R"(
src/server/api/auth.ts(12,5): error TS2322: Type 'string' is not assignable to type 'number'.
src/server/api/auth.ts(15,10): error TS2345: Argument of type 'number' is not assignable to parameter of type 'string'.
src/components/Button.tsx(8,3): error TS2339: Property 'onClick' does not exist on type 'ButtonProps'.
src/components/Button.tsx(10,5): error TS2322: Type 'string' is not assignable to type 'number'.

Found 4 errors in 2 files.
)";
  const std::string result = filter_tsc_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "TypeScript: 4 errors in 2 files"));
  EXPECT_TRUE(rtk::str::contains(result, "auth.ts (2 errors)"));
  EXPECT_TRUE(rtk::str::contains(result, "Button.tsx (2 errors)"));
  EXPECT_TRUE(rtk::str::contains(result, "TS2322"));
  EXPECT_FALSE(rtk::str::contains(result, "Found 4 errors"));  // Summary line should be replaced
}

TEST(tsc_cmd, test_filter_tsc_output_pretty_ansi_error) {
  const std::string output = rtk::test::fixture("tests/fixtures/tsc_pretty_raw.txt");
  const std::string result = filter_tsc_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "TypeScript: 3 errors in 1 files"));
  EXPECT_TRUE(rtk::str::contains(result, "src/index.ts (3 errors)"));
  EXPECT_TRUE(rtk::str::contains(result, "L1:"));
  EXPECT_EQ(rtk::str::match_indices(result, "L4:").size(), 2u);
  EXPECT_TRUE(rtk::str::contains(result, "TS2322"));
  EXPECT_FALSE(rtk::str::contains(result, "\x1b["));
}

TEST(tsc_cmd, test_filter_tsc_output_global_error) {
  const std::string result =
      filter_tsc_output("error TS5058: The specified path does not exist: 'tsconfig.json'.");
  EXPECT_TRUE(rtk::str::contains(result, "TS5058"));
  EXPECT_TRUE(rtk::str::contains(result, "global (1 errors)"));
  EXPECT_FALSE(rtk::str::contains(result, "completed"));
}

TEST(tsc_cmd, test_filter_tsc_output_global_error_continuation) {
  const std::string output = rtk::test::fixture("tests/fixtures/tsc_global_config_error_raw.txt");
  const std::string result = filter_tsc_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "TS2688"));
  EXPECT_TRUE(rtk::str::contains(result, "The file is in the program because:"));
  EXPECT_TRUE(rtk::str::contains(result, "global (1 errors)"));
}

TEST(tsc_cmd, test_every_error_message_shown) {
  const std::string output =
      "src/api.ts(10,5): error TS2322: Type 'string' is not assignable to type 'number'.\n"
      "src/api.ts(20,5): error TS2322: Type 'boolean' is not assignable to type 'string'.\n"
      "src/api.ts(30,5): error TS2322: Type 'null' is not assignable to type 'object'.\n";
  const std::string result = filter_tsc_output(output);
  // Each error message must be individually visible, not collapsed
  EXPECT_TRUE(rtk::str::contains(result, "Type 'string' is not assignable to type 'number'"));
  EXPECT_TRUE(rtk::str::contains(result, "Type 'boolean' is not assignable to type 'string'"));
  EXPECT_TRUE(rtk::str::contains(result, "Type 'null' is not assignable to type 'object'"));
  EXPECT_TRUE(rtk::str::contains(result, "L10:"));
  EXPECT_TRUE(rtk::str::contains(result, "L20:"));
  EXPECT_TRUE(rtk::str::contains(result, "L30:"));
}

TEST(tsc_cmd, test_continuation_lines_preserved) {
  const std::string output =
      "src/app.tsx(10,3): error TS2322: Type '{ children: Element; }' is not assignable to type "
      "'Props'.\n"
      "  Property 'children' does not exist on type 'Props'.\n"
      "src/app.tsx(20,5): error TS2345: Argument of type 'number' is not assignable to parameter "
      "of type 'string'.\n";
  const std::string result = filter_tsc_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "Property 'children' does not exist on type 'Props'"));
  EXPECT_TRUE(rtk::str::contains(result, "L10:"));
  EXPECT_TRUE(rtk::str::contains(result, "L20:"));
}

TEST(tsc_cmd, test_no_file_limit) {
  // 15 files with errors — all must appear
  std::string output;
  for (int i = 1; i <= 15; i++) {
    output += fmt::format("src/file{}.ts({},1): error TS2322: Error in file {}.\n", i, i, i);
  }
  const std::string result = filter_tsc_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "15 errors in 15 files"));
  for (int i = 1; i <= 15; i++) {
    EXPECT_TRUE(rtk::str::contains(result, fmt::format("file{}.ts", i)))
        << "file" << i << ".ts missing from output";
  }
}

TEST(tsc_cmd, test_filter_no_errors) {
  const std::string output = "Found 0 errors. Watching for file changes.";
  const std::string result = filter_tsc_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "No errors found"));
}

TEST(tsc_cmd, test_filter_no_errors_with_ansi) {
  const std::string output = "\x1b[32mFound 0 errors.\x1b[0m Watching for file changes.";
  const std::string result = filter_tsc_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "No errors found"));
}

// --- Streaming handler tests ---

TEST(tsc_cmd, test_tsc_stream_errors) {
  const std::string input =
      "src/server/api/auth.ts(12,5): error TS2322: Type 'string' is not assignable to type "
      "'number'.\n"
      "src/server/api/auth.ts(15,10): error TS2345: Argument of type 'number' is not assignable to "
      "parameter of type 'string'.\n"
      "src/components/Button.tsx(8,3): error TS2339: Property 'onClick' does not exist on type "
      "'ButtonProps'.\n"
      "\n"
      "Found 3 errors in 2 files.\n";
  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 1);
  EXPECT_TRUE(rtk::str::contains(result, "TS2322")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "TS2345")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "3 errors in 2 files")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Found 3")) << "got: " << result;
}

TEST(tsc_cmd, test_tsc_stream_pretty_ansi_errors) {
  const std::string input = rtk::test::fixture("tests/fixtures/tsc_pretty_raw.txt");
  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 2);
  EXPECT_TRUE(rtk::str::contains(result, "src/index.ts:1:7 - error TS2322:"))
      << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "src/index.ts:4:8 - error TS2322:"))
      << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "src/index.ts:4:16 - error TS2322:"))
      << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "3 errors in 1 files")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "Found 3 errors")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "\x1b[")) << "emitted block keeps escapes: " << result;
  // Real pretty output separates code frames with a blank line; the compact filter drops them.
  EXPECT_FALSE(rtk::str::contains(result, "const x: number")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "The expected type comes from")) << "got: " << result;
}

TEST(tsc_cmd, test_tsc_stream_global_error_with_continuation) {
  const std::string input = rtk::test::fixture("tests/fixtures/tsc_global_config_error_raw.txt");
  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 2);
  EXPECT_TRUE(rtk::str::contains(result, "TS2688")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "The file is in the program because:"))
      << "got: " << result;
  const std::vector<std::string_view> result_lines = rtk::str::lines(result);
  EXPECT_EQ(result_lines.empty() ? std::string_view() : result_lines.back(),
            std::string_view("TypeScript: 1 errors"));
  EXPECT_FALSE(rtk::str::contains(result, "parsed no diagnostics")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "No errors found")) << "got: " << result;
}

TEST(tsc_cmd, test_tsc_stream_mixed_global_and_file_errors) {
  const std::string input =
      "error TS5023: Unknown compiler option 'foo'.\n"
      "src/app.ts(1,7): error TS2322: Type 'string' is not assignable to type 'number'.\n";
  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 2);
  EXPECT_TRUE(rtk::str::contains(result, "TS5023")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "TS2322")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "2 errors in 1 files")) << "got: " << result;
}

TEST(tsc_cmd, test_tsc_stream_pretty_global_error) {
  const std::string input =
      "\x1b[91merror\x1b[0m\x1b[90m TS5058: \x1b[0mThe specified path does not exist: "
      "'nope.json'.";
  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 1);
  EXPECT_TRUE(rtk::str::contains(result, "error TS5058:")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "1 errors")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "\x1b[")) << "got: " << result;
}

TEST(tsc_cmd, test_tsc_stream_failed_unparsed_output_keeps_head_and_tail) {
  const std::string padding = rtk::str::repeat("x", 30);
  std::string input;
  for (int i = 1; i <= 30; i++) {
    input += fmt::format("junk line {} {}\n", i, padding);
  }
  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 2);
  EXPECT_TRUE(rtk::str::contains(result, "compiler exited with code 2")) << "got: " << result;
  for (int i = 1; i <= 5; i++) {
    EXPECT_TRUE(rtk::str::contains(result, fmt::format("junk line {} {}\n", i, padding)))
        << "got: " << result;
  }
  EXPECT_TRUE(rtk::str::contains(result, "... +20 more lines")) << "got: " << result;
  for (int i = 26; i <= 30; i++) {
    EXPECT_TRUE(rtk::str::contains(result, fmt::format("junk line {} {}\n", i, padding)))
        << "got: " << result;
  }
  EXPECT_FALSE(rtk::str::contains(result, fmt::format("junk line 6 {}\n", padding)))
      << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, fmt::format("junk line 25 {}\n", padding)))
      << "got: " << result;
  EXPECT_EQ(rtk::str::lines(result).size(), size_t{1 + 5 + 1 + 5});
}

TEST(tsc_cmd, test_tsc_stream_failed_unparsed_output_ignores_escape_only_lines) {
  const std::string padding = rtk::str::repeat("x", 30);
  std::string input = "\x1b[0m\n\x1b[32m\x1b[0m\n\x1b[0m\n";
  for (int i = 1; i <= 30; i++) {
    input += fmt::format("real line {} {}\n", i, padding);
  }

  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 2);
  for (int i = 1; i <= 5; i++) {
    EXPECT_TRUE(rtk::str::contains(result, fmt::format("real line {} {}\n", i, padding)))
        << "got: " << result;
  }
  EXPECT_TRUE(rtk::str::contains(result, "... +20 more lines")) << "got: " << result;
  for (int i = 26; i <= 30; i++) {
    EXPECT_TRUE(rtk::str::contains(result, fmt::format("real line {} {}\n", i, padding)))
        << "got: " << result;
  }
  EXPECT_FALSE(rtk::str::contains(result, "\n\n")) << "got: " << result;
  EXPECT_EQ(rtk::str::lines(result).size(), size_t{1 + 5 + 1 + 5});
}

TEST(tsc_cmd, test_tsc_stream_failed_unparsed_output_under_tee_floor_is_complete) {
  std::string input;
  for (int i = 1; i <= 15; i++) {
    input += fmt::format("short {}\n", i);
  }
  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 1);

  for (int i = 1; i <= 15; i++) {
    EXPECT_TRUE(rtk::str::contains(result, fmt::format("short {}\n", i))) << "got: " << result;
  }
  EXPECT_FALSE(rtk::str::contains(result, "... +")) << "got: " << result;
}

TEST(tsc_cmd, test_tsc_stream_failed_unparsed_output_caps_line_width) {
  const std::string long_line = rtk::str::repeat("z", 300);
  const std::string padding = rtk::str::repeat("x", 30);
  std::string input = fmt::format("{}\n", long_line);
  for (int i = 1; i <= 10; i++) {
    input += fmt::format("padding line {} {}\n", i, padding);
  }

  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 1);
  const std::vector<std::string_view> lines = rtk::str::lines(result);
  ASSERT_GT(lines.size(), 1u) << "long line should be emitted";
  const std::string_view emitted_long_line = lines[1];
  EXPECT_LE(rtk::str::char_count(emitted_long_line), 120u) << "got: " << result;
  EXPECT_TRUE(rtk::str::ends_with(emitted_long_line, "...")) << "got: " << result;
}

TEST(tsc_cmd, test_tsc_stream_failed_without_project_keeps_cause) {
  const std::string input = rtk::test::fixture("tests/fixtures/tsc_no_project_raw.txt");
  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 1);
  EXPECT_TRUE(rtk::str::contains(result, "compiler exited with code 1")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "Version 6.0.3")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "tsc: The TypeScript Compiler")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "... +")) << "got: " << result;
}

TEST(tsc_cmd, test_tsc_stream_failed_unparsed_output_not_success) {
  const std::string input =
      "\x1b[31mThis is not the tsc command you are looking for\x1b[0m\n"
      "Use npm install typescript before using npx\n";
  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 1);
  EXPECT_TRUE(rtk::str::contains(result, "compiler exited with code 1")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "This is not the tsc command you are looking for"))
      << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "No errors found")) << "got: " << result;
  EXPECT_FALSE(rtk::str::contains(result, "\x1b[")) << "got: " << result;
}

TEST(tsc_cmd, test_tsc_stream_no_errors) {
  const std::string input = "Found 0 errors. Watching for file changes.\n";
  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 0);
  EXPECT_TRUE(rtk::str::contains(result, "No errors found")) << "got: " << result;
}

TEST(tsc_cmd, test_tsc_stream_continuation_lines) {
  const std::string input =
      "src/app.tsx(10,3): error TS2322: Type '{ children: Element; }' is not assignable to type "
      "'Props'.\n"
      "  Property 'children' does not exist on type 'Props'.\n"
      "src/app.tsx(20,5): error TS2345: Argument of type 'number' is not assignable.\n";
  BlockStreamFilter<TscHandler> f(TscHandler::new_());
  const std::string result = run_block_filter(f, input, 1);
  EXPECT_TRUE(rtk::str::contains(result, "Property 'children' does not exist"))
      << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "TS2322")) << "got: " << result;
  EXPECT_TRUE(rtk::str::contains(result, "TS2345")) << "got: " << result;
}

}  // namespace
