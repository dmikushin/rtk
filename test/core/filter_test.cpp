// Tests for core/filter.cpp, translated from `#[cfg(test)] mod tests` in
// src/core/filter.rs. Inputs, assertions and assertion messages are the Rust
// ones.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/filter.hpp"
#include "text/lib.hpp"

namespace {

using rtk::core::filter::AggressiveFilter;
using rtk::core::filter::FilterLevel;
using rtk::core::filter::Language;
using rtk::core::filter::MinimalFilter;

TEST(filter, language_from_extension_covers_data_formats) {
  EXPECT_EQ(rtk::core::filter::from_extension("rs"), Language::Rust);
  EXPECT_EQ(rtk::core::filter::from_extension("lock"), Language::Data);
  EXPECT_EQ(rtk::core::filter::from_extension("xyz"), Language::Unknown);
}

TEST(filter, test_filter_level_parsing) {
  EXPECT_EQ(rtk::core::filter::from_str("none").unwrap(), FilterLevel::None);
  EXPECT_EQ(rtk::core::filter::from_str("minimal").unwrap(), FilterLevel::Minimal);
  EXPECT_EQ(rtk::core::filter::from_str("aggressive").unwrap(), FilterLevel::Aggressive);
}

TEST(filter, test_language_detection) {
  EXPECT_EQ(rtk::core::filter::from_extension("rs"), Language::Rust);
  EXPECT_EQ(rtk::core::filter::from_extension("py"), Language::Python);
  EXPECT_EQ(rtk::core::filter::from_extension("js"), Language::JavaScript);
}

TEST(filter, test_language_detection_data_formats) {
  EXPECT_EQ(rtk::core::filter::from_extension("json"), Language::Data);
  EXPECT_EQ(rtk::core::filter::from_extension("yaml"), Language::Data);
  EXPECT_EQ(rtk::core::filter::from_extension("yml"), Language::Data);
  EXPECT_EQ(rtk::core::filter::from_extension("toml"), Language::Data);
  EXPECT_EQ(rtk::core::filter::from_extension("xml"), Language::Data);
  EXPECT_EQ(rtk::core::filter::from_extension("csv"), Language::Data);
  EXPECT_EQ(rtk::core::filter::from_extension("md"), Language::Data);
  EXPECT_EQ(rtk::core::filter::from_extension("lock"), Language::Data);
}

TEST(filter, test_json_no_comment_stripping) {
  // Reproduces #464: package.json with "packages/*" was corrupted
  // because /* was treated as block comment start
  const std::string json = R"({
  "workspaces": {
    "packages": [
      "packages/*"
    ]
  },
  "scripts": {
    "build": "bun run --workspaces build"
  },
  "lint-staged": {
    "**/package.json": [
      "sort-package-json"
    ]
  }
})";
  const MinimalFilter filter;
  const std::string result = filter.filter(json, Language::Data);
  // All fields must be preserved — no comment stripping on JSON
  EXPECT_TRUE(rtk::str::contains(result, "packages/*"))
      << "packages/* should not be treated as block comment start";
  EXPECT_TRUE(rtk::str::contains(result, "scripts")) << "scripts section must not be stripped";
  EXPECT_TRUE(rtk::str::contains(result, "lint-staged"))
      << "lint-staged section must not be stripped";
  EXPECT_TRUE(rtk::str::contains(result, "**/package.json"))
      << "**/package.json should not be treated as block comment end";
}

TEST(filter, test_json_aggressive_filter_preserves_structure) {
  const std::string json = R"({
  "name": "my-app",
  "dependencies": {
    "react": "^18.0.0"
  },
  "scripts": {
    "dev": "next dev /* not a comment */"
  }
})";
  const AggressiveFilter filter;
  const std::string result = filter.filter(json, Language::Data);
  EXPECT_TRUE(rtk::str::contains(result, "/* not a comment */"))
      << "Aggressive filter must not strip comment-like patterns in JSON";
}

// --- Python triple-quoted strings in minimal mode ---

TEST(filter, test_minimal_python_keeps_multiline_string_assignment) {
  const std::string code = "QUERY = \"\"\"\n"
                           "SELECT id\n"
                           "FROM users\n"
                           "\"\"\"\n"
                           "import os\n";
  const std::string result = MinimalFilter{}.filter(code, Language::Python);
  EXPECT_TRUE(rtk::str::contains(result, "QUERY = \"\"\""))
      << "the line opening the string was dropped, leaving its body as loose text:\n" << result;
  EXPECT_TRUE(rtk::str::contains(result, "SELECT id")) << "string body lost:\n" << result;
  EXPECT_TRUE(rtk::str::contains(result, "import os")) << "code after string lost:\n" << result;
}

TEST(filter, test_minimal_python_strips_comments_after_oneline_docstring) {
  const std::string code = "\"\"\"Module doc.\"\"\"\n"
                           "import os\n"
                           "# strip me\n"
                           "def go():\n"
                           "    return 1\n";
  const std::string result = MinimalFilter{}.filter(code, Language::Python);
  EXPECT_FALSE(rtk::str::contains(result, "# strip me"))
      << "a one-line docstring left the filter stuck in docstring mode, so no "
         "later comment was stripped:\n"
      << result;
  EXPECT_TRUE(rtk::str::contains(result, "\"\"\"Module doc.\"\"\""))
      << "docstring lost:\n" << result;
  EXPECT_TRUE(rtk::str::contains(result, "def go():")) << "code lost:\n" << result;
}

TEST(filter, test_minimal_python_keeps_hash_inside_docstring) {
  const std::string code = "\"\"\"\n"
                           "# not a comment, it is prose\n"
                           "\"\"\"\n"
                           "x = 1\n";
  const std::string result = MinimalFilter{}.filter(code, Language::Python);
  EXPECT_TRUE(rtk::str::contains(result, "# not a comment, it is prose"))
      << "text inside a docstring was stripped as a comment:\n" << result;
  EXPECT_TRUE(rtk::str::contains(result, "x = 1"));
}

TEST(filter, test_minimal_python_single_quoted_docstring_does_not_close_double) {
  const std::string code = "\"\"\"Doc mentioning ''' inline.\"\"\"\n"
                           "# strip me\n"
                           "x = 1\n";
  const std::string result = MinimalFilter{}.filter(code, Language::Python);
  EXPECT_FALSE(rtk::str::contains(result, "# strip me"))
      << "a ''' inside a \"\"\" string confused the tracker:\n" << result;
  EXPECT_TRUE(rtk::str::contains(result, "x = 1"));
}

TEST(filter, test_minimal_python_still_strips_plain_comments) {
  const std::string code = "# leading comment\n"
                           "import os\n"
                           "x = 1  # trailing comment kept, matching prior behavior\n";
  const std::string result = MinimalFilter{}.filter(code, Language::Python);
  EXPECT_FALSE(rtk::str::contains(result, "# leading comment"));
  EXPECT_TRUE(rtk::str::contains(result, "import os"));
  EXPECT_TRUE(rtk::str::contains(result, "x = 1"));
}

TEST(filter, test_minimal_python_triple_quote_in_one_line_string_opens_nothing) {
  const std::string code = "marker = '\"\"\"'\n"
                           "# strip me\n"
                           "def f():\n"
                           "    \"\"\"\n"
                           "    # prose inside the docstring\n"
                           "    \"\"\"\n"
                           "    return 1\n";
  const std::string result = MinimalFilter{}.filter(code, Language::Python);
  EXPECT_TRUE(rtk::str::contains(result, "marker = '\"\"\"'"));
  EXPECT_FALSE(rtk::str::contains(result, "# strip me"))
      << "a \"\"\" inside a one-line string opened a string:\n" << result;
  EXPECT_TRUE(rtk::str::contains(result, "# prose inside the docstring"))
      << "string state inverted, so docstring text was stripped:\n" << result;
}

TEST(filter, test_minimal_python_triple_quote_in_trailing_comment_opens_nothing) {
  const std::string code = "x = 1  # see \"\"\"\n"
                           "# strip me\n"
                           "SCRIPT = \"\"\"\n"
                           "# shell comment inside the string\n"
                           "\"\"\"\n";
  const std::string result = MinimalFilter{}.filter(code, Language::Python);
  EXPECT_FALSE(rtk::str::contains(result, "# strip me"))
      << "a \"\"\" inside a trailing comment opened a string:\n" << result;
  EXPECT_TRUE(rtk::str::contains(result, "# shell comment inside the string"))
      << "string state inverted, so string text was stripped:\n" << result;
}

TEST(filter, test_minimal_python_fstring_field_reusing_quote_opens_nothing) {
  const std::string code = "v = f\"{\"\"\"x\"\"\"}\"\n"
                           "# strip me\n"
                           "w = f\"{'\"'}\" + \"\"\"\n"
                           "# inside the string\n"
                           "\"\"\"\n"
                           "if\"{\" == v:\n"
                           "    pass\n"
                           "# strip me too\n";
  const std::string result = MinimalFilter{}.filter(code, Language::Python);
  EXPECT_FALSE(rtk::str::contains(result, "# strip me"))
      << "a quote inside an f-string field ended the string:\n" << result;
  EXPECT_TRUE(rtk::str::contains(result, "# inside the string"))
      << "string state inverted, so string text was stripped:\n" << result;
}

TEST(filter, test_minimal_python_escaped_quote_does_not_close_string) {
  const std::string code = "s = r\"\"\"a\\\"\"\"\n"
                           "# still inside the string\n"
                           "\"\"\"\n"
                           "# strip me\n";
  const std::string result = MinimalFilter{}.filter(code, Language::Python);
  EXPECT_TRUE(rtk::str::contains(result, "# still inside the string"))
      << "an escaped quote closed the string early:\n" << result;
  EXPECT_FALSE(rtk::str::contains(result, "# strip me"));
}

TEST(filter, test_minimal_filter_removes_comments) {
  const std::string code = "\n"
                           "// This is a comment\n"
                           "fn main() {\n"
                           "    println!(\"Hello\");\n"
                           "}\n";
  const MinimalFilter filter;
  const std::string result = filter.filter(code, Language::Rust);
  EXPECT_FALSE(rtk::str::contains(result, "// This is a comment"));
  EXPECT_TRUE(rtk::str::contains(result, "fn main()"));
}

// --- block comment detection (#2385) ---

TEST(filter, test_minimal_keeps_code_with_inline_block_marker) {
  const std::string code = "let glob = \"src/*.rs\";\nfn bar() {}\nfn baz() {}";
  const MinimalFilter filter;
  const std::string result = filter.filter(code, Language::Rust);
  EXPECT_TRUE(rtk::str::contains(result, "let glob = \"src/*.rs\";"))
      << "line with /* in string literal must be kept, got:\n" << result;
  EXPECT_TRUE(rtk::str::contains(result, "fn bar()") && rtk::str::contains(result, "fn baz()"))
      << "block-comment state must not leak past a non-comment line, got:\n" << result;
}

TEST(filter, test_minimal_same_line_block_comment_no_state_leak) {
  const std::string code = "/* inline comment */\nfn foo() {}";
  const MinimalFilter filter;
  const std::string result = filter.filter(code, Language::Rust);
  EXPECT_FALSE(rtk::str::contains(result, "inline comment")) << "comment-only line is dropped";
  EXPECT_TRUE(rtk::str::contains(result, "fn foo()"))
      << "code after same-line block comment must be kept, got:\n" << result;
}

TEST(filter, test_minimal_still_drops_multiline_block_comment) {
  const std::string code = "/* start\nstill comment\n*/\nfn after() {}";
  const MinimalFilter filter;
  const std::string result = filter.filter(code, Language::Rust);
  EXPECT_FALSE(rtk::str::contains(result, "still comment"));
  EXPECT_TRUE(rtk::str::contains(result, "fn after()"));
}

TEST(filter, test_minimal_keeps_python_inline_triple_quote_assignment) {
  const std::string code = "x = \"\"\"inline\"\"\"\ndef f():\n    pass";
  const MinimalFilter filter;
  const std::string result = filter.filter(code, Language::Python);
  EXPECT_TRUE(rtk::str::contains(result, "x = "))
      << "assignment with inline triple-quote must be kept, got:\n" << result;
  EXPECT_TRUE(rtk::str::contains(result, "def f():"));
}

TEST(filter, test_minimal_keeps_url_with_trailing_line_comment) {
  const std::string code = "const API: &str = \"http://example.com/v1\";  // endpoint\nfn foo() {}";
  const MinimalFilter filter;
  const std::string result = filter.filter(code, Language::Rust);
  EXPECT_TRUE(rtk::str::contains(result, "http://example.com/v1"))
      << "URL line must be kept, got:\n" << result;
}

// --- truncation accuracy ---

TEST(filter, test_smart_truncate_overflow_count_exact) {
  // 200 plain-text lines (no function signatures/imports) with max_lines=20.
  // Smart selection keeps up to max_lines/2=10 non-important lines then stops.
  // The overflow message "[N more lines]" must satisfy:
  //   kept_count + N == total_lines
  const size_t total_lines = 200;
  const size_t max_lines = 20;
  std::vector<std::string> parts;
  parts.reserve(total_lines);
  for (size_t i = 0; i < total_lines; ++i) {
    parts.push_back(fmt::format("plain text line number {}", i));
  }
  const std::string content = rtk::str::join(parts, "\n");

  const std::string output = rtk::text::smart_truncate(content, max_lines);

  // Extract the overflow message
  std::optional<std::string_view> overflow_line;
  for (std::string_view l : rtk::str::lines(output)) {
    if (rtk::str::contains(l, "more lines")) {
      overflow_line = l;
      break;
    }
  }
  ASSERT_TRUE(overflow_line.has_value()) << "No overflow message found in:\n" << output;

  // Parse "[N more lines]"
  const std::string_view trimmed = rtk::str::trim(*overflow_line);
  const std::optional<std::string_view> stripped = rtk::str::strip_prefix(trimmed, '[');
  std::optional<size_t> reported_more;
  if (stripped.has_value()) {
    const std::vector<std::string_view> words = rtk::str::split_whitespace(*stripped);
    if (!words.empty()) {
      reported_more = rtk::str::parse<size_t>(words.front());
    }
  }
  ASSERT_TRUE(reported_more.has_value())
      << "Could not parse overflow count from: " << *overflow_line;

  size_t kept_count = 0;
  for (std::string_view l : rtk::str::lines(output)) {
    if (!rtk::str::contains(l, "more lines") && !rtk::str::contains(l, "omitted")) {
      kept_count += 1;
    }
  }

  EXPECT_EQ(kept_count + *reported_more, total_lines)
      << "kept (" << kept_count << ") + reported_more (" << *reported_more << ") must equal total ("
      << total_lines << ")";
}

TEST(filter, test_smart_truncate_no_annotations) {
  // 10 plain-text lines, max_lines=3: smart logic keeps first max_lines/2=1 line.
  // (None of the lines match FUNC_SIGNATURE or IMPORT_PATTERN patterns.)
  const std::string input =
      "line1\nline2\nline3\nline4\nline5\nline6\nline7\nline8\nline9\nline10\n";
  const std::string output = rtk::text::smart_truncate(input, 3);
  // Must NOT contain old-style "// ... N lines omitted" annotations
  EXPECT_FALSE(rtk::str::contains(output, "// ..."))
      << "smart_truncate must not insert synthetic comment annotations";
  // Must contain clean end-of-output marker (1 kept + 9 omitted = 10 total)
  EXPECT_TRUE(rtk::str::contains(output, "[9 more lines]"));
  // Only the first line is kept (plain-text, no important signatures)
  EXPECT_TRUE(rtk::str::starts_with(output, "line1\n"));
}

TEST(filter, test_smart_truncate_no_truncation_when_under_limit) {
  const std::string input = "a\nb\nc\n";
  const std::string output = rtk::text::smart_truncate(input, 10);
  EXPECT_EQ(output, input);
  EXPECT_FALSE(rtk::str::contains(output, "more lines"));
}

TEST(filter, test_smart_truncate_exact_limit) {
  const std::string input = "a\nb\nc";
  const std::string output = rtk::text::smart_truncate(input, 3);
  EXPECT_EQ(output, input);
}

}  // namespace
