// Tests for discover/shell_wrapper.hpp, translated one for one from the
// `#[cfg(test)] mod tests` block of src/discover/shell_wrapper.rs.
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/str.hpp"
#include "discover/shell_wrapper.hpp"

namespace {

using rtk::discover::lexer::ShellDialect;
using rtk::discover::shell_wrapper::parse_shell_wrapper;
using rtk::discover::shell_wrapper::ShellWrapper;

std::optional<std::string_view> parsed_script(std::string_view command) {
  std::optional<ShellWrapper> wrapper = parse_shell_wrapper(command);
  if (!wrapper.has_value()) return std::nullopt;
  return wrapper->script(command);
}

}  // namespace

TEST(ShellWrapper, test_parse_shell_wrapper_double_quoted_bash) {
  EXPECT_EQ(parsed_script(R"(bash -c "head foo && grep -R bar .")"),
            std::optional<std::string_view>("head foo && grep -R bar ."));
}

TEST(ShellWrapper, test_parse_shell_wrapper_single_quoted_fish) {
  std::string_view command = "fish -c 'git status; cargo test'";
  std::optional<ShellWrapper> wrapper = parse_shell_wrapper(command);
  ASSERT_TRUE(wrapper.has_value()) << "fish wrapper should parse";
  EXPECT_EQ(wrapper->script(command), std::optional<std::string_view>("git status; cargo test"));
  EXPECT_EQ(wrapper->dialect(), ShellDialect::Fish);
}

TEST(ShellWrapper, test_parse_shell_wrapper_reports_the_posix_dialect) {
  std::string_view command = "/bin/bash -c 'git status'";
  std::optional<ShellWrapper> wrapper = parse_shell_wrapper(command);
  ASSERT_TRUE(wrapper.has_value()) << "bash wrapper should parse";
  EXPECT_EQ(wrapper->dialect(), ShellDialect::Posix);
}

TEST(ShellWrapper, test_parse_shell_wrapper_preserves_unicode_and_suffix) {
  std::string_view command = "/bin/bash -c 'printf \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e' command-name 'a b'";
  std::optional<ShellWrapper> wrapper = parse_shell_wrapper(command);
  ASSERT_TRUE(wrapper.has_value()) << "wrapper should parse";
  EXPECT_EQ(wrapper->script(command),
            std::optional<std::string_view>("printf \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"));
  EXPECT_EQ(wrapper->replace_script(command, "rtk printf \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"),
            std::optional<std::string>(
                "/bin/bash -c 'rtk printf \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e' command-name 'a b'"));
}

TEST(ShellWrapper, test_parse_shell_wrapper_accepts_inner_expansion_in_single_quotes) {
  EXPECT_EQ(parsed_script("bash -c 'printf \"%s\\n\" \"$HOME\"'"),
            std::optional<std::string_view>("printf \"%s\\n\" \"$HOME\""));
}

TEST(ShellWrapper, test_parse_shell_wrapper_rejects_unsupported_shapes) {
  for (std::string_view command : {
           std::string_view("bash -c git status"),
           std::string_view("bash -c ''"),
           std::string_view("bash -c 'git status"),
           std::string_view("bash -c 'git'\" status\""),
           std::string_view("bash -lc 'git status'"),
           std::string_view("bash -e -c 'git status'"),
           std::string_view("python -c 'git status'"),
           std::string_view("command bash -c 'git status'"),
           std::string_view("bash\n-c 'git status'"),
           // "bash -c 'git\0status'": std::string_view carries the embedded NUL
           // explicitly, since a `const char*` would stop at it.
           std::string_view("bash -c 'git\0status'", 20),
       }) {
    EXPECT_FALSE(parse_shell_wrapper(command).has_value())
        << "unsupported wrapper must be rejected: " << rtk::str::debug(command);
  }
}

TEST(ShellWrapper, test_parse_shell_wrapper_spans_are_valid_for_malformed_corpus) {
  const char* corpus[] = {
      "",
      "\xe6\x97\xa5",
      "bash",
      "bash ",
      "bash -",
      "bash -c",
      "bash -c ",
      "bash -c '",
      "bash -c '\xe6\x97\xa5",
      "bash -c '\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e'",
      "bash -c \"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\"",
  };

  for (const char* input : corpus) {
    std::string_view full(input);
    // `input.char_indices().map(|(index, _)| index).chain(once(input.len()))`
    std::vector<size_t> ends;
    for (auto& [index, c] : rtk::str::char_indices(full)) {
      (void)c;
      ends.push_back(index);
    }
    ends.push_back(full.size());
    for (size_t end : ends) {
      std::string_view candidate = rtk::str::slice(full, 0, end);
      std::optional<ShellWrapper> wrapper = parse_shell_wrapper(candidate);
      if (wrapper.has_value()) {
        EXPECT_TRUE(wrapper->script(candidate).has_value());
        EXPECT_TRUE(wrapper->replace_script(candidate, "rtk git status").has_value());
      }
    }
  }

  std::string long_script = "bash -c '";
  for (int i = 0; i < 32768; ++i) long_script += "\xe6\x97\xa5";
  long_script += "'";
  std::optional<ShellWrapper> wrapper = parse_shell_wrapper(long_script);
  ASSERT_TRUE(wrapper.has_value()) << "long script should parse";
  std::optional<std::string_view> script = wrapper->script(long_script);
  EXPECT_EQ(script.has_value() ? std::optional<size_t>(rtk::str::char_count(*script))
                               : std::nullopt,
            std::optional<size_t>(32768));
  EXPECT_TRUE(wrapper->replace_script(long_script, "rtk git status").has_value());
}

TEST(ShellWrapper, test_parse_shell_wrapper_rejects_active_double_quote_expansion) {
  for (const char* command : {
           R"(bash -c "git status $HOME")",
           R"re(bash -c "git status $(whoami)")re",
           "bash -c \"git status \x60whoami\x60\"",
           R"(bash -c "printf \"escaped\"")",
       }) {
    EXPECT_FALSE(parse_shell_wrapper(command).has_value())
        << "active outer expansion must be rejected: " << rtk::str::debug(command);
  }
}
