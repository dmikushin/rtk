// Tests for discover/lexer.hpp, translated one for one from the `#[cfg(test)]
// mod tests` block of src/discover/lexer.rs.
#include <gtest/gtest.h>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/str.hpp"
#include "discover/lexer.hpp"

namespace {

using namespace rtk::discover::lexer;

std::vector<std::string> values(const std::vector<ParsedToken>& tokens) {
  std::vector<std::string> out;
  out.reserve(tokens.size());
  for (const ParsedToken& t : tokens) out.push_back(t.value);
  return out;
}

size_t count_kind(const std::vector<ParsedToken>& tokens, TokenKind kind) {
  return static_cast<size_t>(std::count_if(tokens.begin(), tokens.end(), [&](const ParsedToken& t) {
    return t.kind == kind;
  }));
}

size_t count_pipes(const std::vector<ParsedToken>& tokens) {
  return static_cast<size_t>(std::count_if(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind.is_pipe();
  }));
}

bool any_shellism(const std::vector<ParsedToken>& tokens) { return count_kind(tokens, TokenKind::Shellism) > 0; }

}  // namespace

TEST(Lexer, test_coalesce_words_merges_adjacent_tokens) {
  std::string_view cmd = "golangci-lint --config *.yml run";
  std::vector<std::string_view> words;
  for (auto& [w, offset] : detail::coalesce_words(cmd, tokenize(cmd))) {
    (void)offset;
    words.push_back(w);
  }
  EXPECT_EQ(words, (std::vector<std::string_view>{"golangci-lint", "--config", "*.yml", "run"}));
}

TEST(Lexer, test_words_and_spans_keeps_words_unresolved) {
  std::string_view cmd = R"(golangci-lint --config "a path/x.yml" run)";
  auto [words, spans] = words_and_spans(cmd);
  (void)spans;
  EXPECT_EQ(words[2], R"("a path/x.yml")");
  EXPECT_EQ(resolve_word_text(words[2]), "a path/x.yml");

  std::string_view escaped = R"(golangci-lint --config=a\ b run)";
  auto [words2, spans2] = words_and_spans(escaped);
  (void)spans2;
  EXPECT_EQ(words2[1], R"(--config=a\ b)");
  EXPECT_EQ(resolve_word_text(words2[1]), "--config=a b");
}

TEST(Lexer, test_coalesce_words_preserves_offsets) {
  std::string_view cmd = "a *.yml b";
  std::vector<std::pair<std::string_view, size_t>> words = detail::coalesce_words(cmd, tokenize(cmd));
  EXPECT_EQ(words, (std::vector<std::pair<std::string_view, size_t>>{
                       {"a", 0}, {"*.yml", 2}, {"b", 8}}));
}

TEST(Lexer, test_simple_command) {
  std::vector<ParsedToken> tokens = tokenize("git status");
  ASSERT_EQ(tokens.size(), 2u);
  EXPECT_EQ(tokens[0].kind, TokenKind::Arg);
  EXPECT_EQ(tokens[0].value, "git");
  EXPECT_EQ(tokens[1].value, "status");
}

TEST(Lexer, test_command_with_args) {
  std::vector<ParsedToken> tokens = tokenize("git commit -m message");
  ASSERT_EQ(tokens.size(), 4u);
  EXPECT_EQ(tokens[0].value, "git");
  EXPECT_EQ(tokens[1].value, "commit");
  EXPECT_EQ(tokens[2].value, "-m");
  EXPECT_EQ(tokens[3].value, "message");
}

TEST(Lexer, test_quoted_operator_not_split) {
  std::vector<ParsedToken> tokens = tokenize(R"(git commit -m "Fix && Bug")");
  EXPECT_TRUE(std::none_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Operator && t.value == "&&";
  }));
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return rtk::str::contains(t.value, "Fix && Bug");
  }));
}

TEST(Lexer, test_single_quoted_string) {
  std::vector<ParsedToken> tokens = tokenize("echo 'hello world'");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(),
                          [](const ParsedToken& t) { return t.value == "'hello world'"; }));
}

TEST(Lexer, test_double_quoted_string) {
  std::vector<ParsedToken> tokens = tokenize(R"(echo "hello world")");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(),
                          [](const ParsedToken& t) { return t.value == "\"hello world\""; }));
}

TEST(Lexer, test_empty_quoted_string) {
  std::vector<ParsedToken> tokens = tokenize("echo \"\"");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(),
                          [](const ParsedToken& t) { return t.value == "\"\""; }));
}

TEST(Lexer, test_nested_quotes) {
  std::vector<ParsedToken> tokens = tokenize(R"(echo "outer 'inner' outer")");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return rtk::str::contains(t.value, "'inner'");
  }));
}

TEST(Lexer, test_escaped_space) {
  std::vector<ParsedToken> tokens = tokenize("echo hello\\ world");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(),
                          [](const ParsedToken& t) { return rtk::str::contains(t.value, "hello"); }));
}

TEST(Lexer, test_backslash_in_single_quotes) {
  std::vector<ParsedToken> tokens = tokenize(R"(echo 'hello\nworld')");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(),
                          [](const ParsedToken& t) { return rtk::str::contains(t.value, R"(\n)"); }));
}

TEST(Lexer, test_escaped_quote_in_double) {
  std::vector<ParsedToken> tokens = tokenize(R"(echo "hello\"world")");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(),
                          [](const ParsedToken& t) { return rtk::str::contains(t.value, "hello"); }));
}

TEST(Lexer, test_empty_input) { EXPECT_TRUE(tokenize("").empty()); }

TEST(Lexer, test_whitespace_only) { EXPECT_TRUE(tokenize("   ").empty()); }

TEST(Lexer, test_unclosed_single_quote) { EXPECT_FALSE(tokenize("'unclosed").empty()); }

TEST(Lexer, test_unclosed_double_quote) { EXPECT_FALSE(tokenize("\"unclosed").empty()); }

TEST(Lexer, test_unicode_preservation) {
  std::vector<ParsedToken> tokens = tokenize("echo \"h\xc3\xa9llo w\xc3\xb6rld\"");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(),
                          [](const ParsedToken& t) { return rtk::str::contains(t.value, "h\xc3\xa9llo"); }));
}

TEST(Lexer, test_multiple_spaces) { EXPECT_EQ(tokenize("git   status").size(), 2u); }

TEST(Lexer, test_leading_trailing_spaces) { EXPECT_EQ(tokenize("  git status  ").size(), 2u); }

TEST(Lexer, test_and_operator) {
  std::vector<ParsedToken> tokens = tokenize("cmd1 && cmd2");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Operator && t.value == "&&";
  }));
}

TEST(Lexer, test_or_operator) {
  std::vector<ParsedToken> tokens = tokenize("cmd1 || cmd2");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Operator && t.value == "||";
  }));
}

TEST(Lexer, test_semicolon) {
  std::vector<ParsedToken> tokens = tokenize("cmd1 ; cmd2");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Operator && t.value == ";";
  }));
}

TEST(Lexer, test_multiple_and) { EXPECT_EQ(count_kind(tokenize("a && b && c"), TokenKind::Operator), 2u); }

TEST(Lexer, test_mixed_operators) { EXPECT_EQ(count_kind(tokenize("a && b || c"), TokenKind::Operator), 2u); }

TEST(Lexer, test_operator_at_start) {
  std::vector<ParsedToken> tokens = tokenize("&& cmd");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(),
                          [](const ParsedToken& t) { return t.value == "&&"; }));
}

TEST(Lexer, test_operator_at_end) {
  std::vector<ParsedToken> tokens = tokenize("cmd &&");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(),
                          [](const ParsedToken& t) { return t.value == "&&"; }));
}

TEST(Lexer, test_pipe_detection) {
  std::vector<ParsedToken> tokens = tokenize("cat file | grep pattern");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Pipe(PipeKind::Stdout);
  }));
}

TEST(Lexer, test_quoted_pipe_not_pipe) { EXPECT_EQ(count_pipes(tokenize("\"a|b\"")), 0u); }

TEST(Lexer, test_multiple_pipes) { EXPECT_EQ(count_pipes(tokenize("a | b | c")), 2u); }

TEST(Lexer, test_glob_detection) { EXPECT_TRUE(any_shellism(tokenize("ls *.rs"))); }

TEST(Lexer, test_quoted_glob_not_shellism) { EXPECT_FALSE(any_shellism(tokenize("echo \"*.txt\""))); }

TEST(Lexer, test_simple_var_is_arg) {
  std::vector<ParsedToken> tokens = tokenize("echo $HOME");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Arg && t.value == "$HOME";
  })) << "Simple $VAR must be Arg — shell expands at execution time";
  EXPECT_FALSE(any_shellism(tokens)) << "No Shellism expected for simple $VAR";
}

TEST(Lexer, test_simple_var_enables_native_routing) {
  EXPECT_FALSE(any_shellism(tokenize("git log $BRANCH"))) << "git log $BRANCH must have no Shellism";
}

TEST(Lexer, test_dollar_subshell_stays_shellism) { EXPECT_TRUE(any_shellism(tokenize("echo $(date)"))); }

TEST(Lexer, test_dollar_brace_stays_shellism) { EXPECT_TRUE(any_shellism(tokenize("echo ${HOME}"))); }

TEST(Lexer, test_dollar_special_vars_stay_shellism) {
  for (const char* s : {"echo $?", "echo $$", "echo $!"}) {
    EXPECT_TRUE(any_shellism(tokenize(s))) << s << " should produce Shellism";
  }
}

TEST(Lexer, test_dollar_digit_stays_shellism) { EXPECT_TRUE(any_shellism(tokenize("echo $1"))); }

TEST(Lexer, test_quoted_variable_not_shellism) { EXPECT_FALSE(any_shellism(tokenize("echo \"$HOME\""))); }

TEST(Lexer, test_backtick_substitution) { EXPECT_TRUE(any_shellism(tokenize("echo `date`"))); }

TEST(Lexer, test_subshell_detection) {
  std::vector<ParsedToken> tokens = tokenize("echo $(date)");
  EXPECT_FALSE(count_kind(tokens, TokenKind::Shellism) == 0);
}

TEST(Lexer, test_brace_expansion) { EXPECT_TRUE(any_shellism(tokenize("echo {a,b}.txt"))); }

TEST(Lexer, test_escaped_glob) {
  std::vector<ParsedToken> tokens = tokenize("echo \\*.txt");
  EXPECT_TRUE(std::none_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Shellism && t.value == "*";
  }));
}

TEST(Lexer, test_redirect_out) {
  EXPECT_FALSE(count_kind(tokenize("cmd > file"), TokenKind::Redirect) == 0);
}

TEST(Lexer, test_redirect_append) {
  std::vector<ParsedToken> tokens = tokenize("cmd >> file");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == ">>";
  }));
}

TEST(Lexer, test_redirect_in) {
  EXPECT_FALSE(count_kind(tokenize("cmd < file"), TokenKind::Redirect) == 0);
}

TEST(Lexer, test_redirect_stderr) {
  std::vector<ParsedToken> tokens = tokenize("cmd 2> file");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && rtk::str::starts_with(t.value, "2>");
  }));
}

TEST(Lexer, test_redirect_stderr_no_space) {
  std::vector<ParsedToken> tokens = tokenize("cmd 2>/dev/null");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == "2>";
  }));
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Arg && t.value == "/dev/null";
  }));
}

TEST(Lexer, test_redirect_dev_null) {
  std::vector<ParsedToken> tokens = tokenize("cmd > /dev/null");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == ">";
  }));
}

TEST(Lexer, test_redirect_2_to_1_single_token) {
  std::vector<ParsedToken> tokens = tokenize("cmd 2>&1");
  ASSERT_EQ(tokens.size(), 2u);
  EXPECT_EQ(tokens[1].kind, TokenKind::Redirect);
  EXPECT_EQ(tokens[1].value, "2>&1");
  EXPECT_TRUE(std::none_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Shellism && t.value == "&";
  }));
}

TEST(Lexer, test_redirect_1_to_2_single_token) {
  std::vector<ParsedToken> tokens = tokenize("cmd 1>&2");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == "1>&2";
  }));
}

TEST(Lexer, test_redirect_fd_close) {
  std::vector<ParsedToken> tokens = tokenize("cmd 2>&-");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == "2>&-";
  }));
}

TEST(Lexer, test_redirect_shorthand_dup) {
  std::vector<ParsedToken> tokens = tokenize("cmd >&2");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == ">&2";
  }));
}

TEST(Lexer, test_redirect_amp_gt) {
  std::vector<ParsedToken> tokens = tokenize("cmd &>/dev/null");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == "&>";
  }));
}

TEST(Lexer, test_redirect_amp_gt_gt) {
  std::vector<ParsedToken> tokens = tokenize("cmd &>>/dev/null");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == "&>>";
  }));
}

TEST(Lexer, test_combined_redirect_chain) {
  std::vector<ParsedToken> tokens = tokenize("cmd > /dev/null 2>&1");
  std::vector<ParsedToken> redirects;
  for (const ParsedToken& t : tokens) {
    if (t.kind == TokenKind::Redirect) redirects.push_back(t);
  }
  ASSERT_EQ(redirects.size(), 2u);
  EXPECT_EQ(redirects[0].value, ">");
  EXPECT_EQ(redirects[1].value, "2>&1");
}

TEST(Lexer, test_redirect_append_to_file) {
  std::vector<ParsedToken> tokens = tokenize("echo hello >> /tmp/output.txt");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == ">>";
  }));
}

TEST(Lexer, test_redirect_heredoc_marker) {
  std::vector<ParsedToken> tokens = tokenize("cat <<EOF");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == "<<";
  }));
}

TEST(Lexer, test_redirect_2_to_1_with_pipe) {
  std::vector<ParsedToken> tokens = tokenize("cargo test 2>&1 | head");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == "2>&1";
  }));
  EXPECT_FALSE(count_pipes(tokens) == 0);
}

TEST(Lexer, test_redirect_2_to_1_with_and) {
  std::vector<ParsedToken> tokens = tokenize("cargo test 2>&1 && echo done");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == "2>&1";
  }));
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Operator && t.value == "&&";
  }));
}

TEST(Lexer, test_exclamation_is_shellism) {
  std::vector<ParsedToken> tokens = tokenize("if ! grep -q pattern file; then echo missing; fi");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Shellism && t.value == "!";
  }));
}

TEST(Lexer, test_background_job_is_shellism) {
  std::vector<ParsedToken> tokens = tokenize("sleep 10 &");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Shellism && t.value == "&";
  }));
}

TEST(Lexer, test_background_not_confused_with_amp_redirect) {
  std::vector<ParsedToken> tokens = tokenize("cargo test &>/dev/null");
  EXPECT_TRUE(std::none_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Shellism && t.value == "&";
  }));
  EXPECT_FALSE(count_kind(tokens, TokenKind::Redirect) == 0);
}

TEST(Lexer, test_semicolon_no_space) {
  std::vector<ParsedToken> tokens = tokenize("git status;cargo test");
  EXPECT_EQ(count_kind(tokens, TokenKind::Operator), 1u);
  EXPECT_EQ(count_kind(tokens, TokenKind::Arg), 4u);
}

TEST(Lexer, test_offset_tracking) {
  std::vector<ParsedToken> tokens = tokenize("a && b");
  EXPECT_EQ(tokens[0].offset, 0u);
  EXPECT_EQ(tokens[1].offset, 2u);
  EXPECT_EQ(tokens[2].offset, 5u);
}

TEST(Lexer, test_offset_segment_extraction) {
  std::string_view cmd = "git add . && cargo test";
  std::vector<ParsedToken> tokens = tokenize(cmd);
  auto it = std::find_if(tokens.begin(), tokens.end(),
                         [](const ParsedToken& t) { return t.kind == TokenKind::Operator; });
  ASSERT_TRUE(it != tokens.end());
  const ParsedToken& op = *it;
  std::string_view left = rtk::str::trim(rtk::str::slice(cmd, 0, op.offset));
  size_t right_start = op.offset + op.value.size();
  std::string_view right = rtk::str::trim(rtk::str::slice(cmd, right_start));
  EXPECT_EQ(left, "git add .");
  EXPECT_EQ(right, "cargo test");
}

TEST(Lexer, test_env_prefix_is_arg) {
  std::vector<ParsedToken> tokens = tokenize("GIT_SSH_COMMAND=ssh git push");
  EXPECT_EQ(tokens[0].kind, TokenKind::Arg);
  EXPECT_EQ(tokens[0].value, "GIT_SSH_COMMAND=ssh");
}

TEST(Lexer, test_complex_compound) {
  std::vector<ParsedToken> tokens = tokenize("cargo fmt --all && cargo clippy --all-targets && cargo test");
  std::vector<ParsedToken> operators;
  for (const ParsedToken& t : tokens) {
    if (t.kind == TokenKind::Operator) operators.push_back(t);
  }
  ASSERT_EQ(operators.size(), 2u);
  EXPECT_TRUE(std::all_of(operators.begin(), operators.end(),
                          [](const ParsedToken& t) { return t.value == "&&"; }));
}

TEST(Lexer, test_find_pipe_xargs) {
  std::vector<ParsedToken> tokens = tokenize("find . -name '*.rs' | xargs grep 'fn run'");
  auto it = std::find_if(tokens.begin(), tokens.end(),
                         [](const ParsedToken& t) { return t.kind.is_pipe(); });
  ASSERT_TRUE(it != tokens.end());
  size_t pipe_idx = static_cast<size_t>(it - tokens.begin());
  EXPECT_TRUE(pipe_idx > 0);
  bool found = false;
  for (size_t i = 0; i < pipe_idx; ++i) {
    if (tokens[i].kind == TokenKind::Arg && tokens[i].value == "find") found = true;
  }
  EXPECT_TRUE(found);
}

TEST(Lexer, test_fd_redirect_needs_adjacent_digit) {
  std::vector<ParsedToken> tokens = tokenize("echo 2 > file");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Arg && t.value == "2";
  }));
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == ">";
  }));
}

TEST(Lexer, test_fd_redirect_no_space) {
  std::vector<ParsedToken> tokens = tokenize("echo 2>file");
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Redirect && t.value == "2>";
  }));
  EXPECT_TRUE(std::any_of(tokens.begin(), tokens.end(), [](const ParsedToken& t) {
    return t.kind == TokenKind::Arg && t.value == "file";
  }));
}

TEST(Lexer, test_shell_split_simple) {
  EXPECT_EQ(shell_split("head -50 file.php"),
            (std::vector<std::string>{"head", "-50", "file.php"}));
}

TEST(Lexer, test_shell_split_double_quotes) {
  EXPECT_EQ(shell_split(R"(git log --format="%H %s")"),
            (std::vector<std::string>{"git", "log", "--format=%H %s"}));
}

TEST(Lexer, test_shell_split_single_quotes) {
  EXPECT_EQ(shell_split("grep -r 'hello world' ."),
            (std::vector<std::string>{"grep", "-r", "hello world", "."}));
}

TEST(Lexer, test_shell_split_single_word) {
  EXPECT_EQ(shell_split("ls"), (std::vector<std::string>{"ls"}));
}

TEST(Lexer, test_shell_split_empty) {
  std::vector<std::string> result = shell_split("");
  EXPECT_TRUE(result.empty());
}

TEST(Lexer, test_shell_split_backslash_escape) {
  EXPECT_EQ(shell_split(R"(echo hello\ world)"),
            (std::vector<std::string>{"echo", "hello world"}));
}

TEST(Lexer, test_shell_split_keeps_backslash_in_double_quotes) {
  EXPECT_EQ(shell_split(R"("C:\Program Files\rtk.exe" hook codex)"),
            (std::vector<std::string>{R"(C:\Program Files\rtk.exe)", "hook", "codex"}));
}

TEST(Lexer, test_shell_split_double_quote_escapes_only_bash_specials) {
  EXPECT_EQ(shell_split(R"(echo "a\$b" "a\"b" "a\\b" "a\nb")"),
            (std::vector<std::string>{"echo", "a$b", "a\"b", R"(a\b)", R"(a\nb)"}));
}

TEST(Lexer, test_shell_split_unclosed_quote) {
  EXPECT_EQ(shell_split("echo 'hello"), (std::vector<std::string>{"echo", "hello"}));
}

TEST(Lexer, test_shell_split_mixed_quotes) {
  EXPECT_EQ(shell_split(R"(echo "it's" 'a "test"')"),
            (std::vector<std::string>{"echo", "it's", "a \"test\""}));
}

TEST(Lexer, test_shell_split_tabs) {
  EXPECT_EQ(shell_split("a\tb\tc"), (std::vector<std::string>{"a", "b", "c"}));
}

TEST(Lexer, test_shell_split_multiple_spaces) {
  EXPECT_EQ(shell_split("a   b   c"), (std::vector<std::string>{"a", "b", "c"}));
}

TEST(Lexer, test_shell_split_coalesces_unquoted_glob_next_to_quoted_segment) {
  // An unquoted metacharacter directly adjacent to a quoted segment
  // (no space between them) must stay one word — the token-coalescing gap
  // `coalesce_words` closes, here through shell_split's output shape
  // (quotes stripped).
  EXPECT_EQ(shell_split(R"(echo *.yml"quoted end")"),
            (std::vector<std::string>{"echo", "*.ymlquoted end"}));
}

TEST(Lexer, test_shell_split_splits_on_embedded_newline) {
  // Bash's default $IFS is space/tab/newline, so an embedded unquoted
  // `\n` is a word boundary, same as space or tab.
  EXPECT_EQ(shell_split("a\nb"), (std::vector<std::string>{"a", "b"}));
}

TEST(Lexer, test_shell_split_does_not_split_on_nbsp) {
  // U+00A0 (NBSP) has Unicode `White_Space = Y` despite not being part
  // of bash's $IFS — char::is_whitespace() would wrongly treat it as a
  // word boundary. `a\u{a0}b` must stay one word, matching real bash.
  EXPECT_EQ(shell_split("a\xc2\xa0" "b"), (std::vector<std::string>{"a\xc2\xa0" "b"}));
}

TEST(Lexer, test_strip_quotes_double) { EXPECT_EQ(strip_quotes("\"hello\""), "hello"); }

TEST(Lexer, test_strip_quotes_single) { EXPECT_EQ(strip_quotes("'hello'"), "hello"); }

TEST(Lexer, test_strip_quotes_none) { EXPECT_EQ(strip_quotes("hello"), "hello"); }

TEST(Lexer, test_strip_quotes_mismatched) { EXPECT_EQ(strip_quotes("\"hello'"), "\"hello'"); }

TEST(Lexer, test_split_on_operators_stop_at_pipe) {
  EXPECT_EQ(split_on_operators("a | b | c", true), (std::vector<std::string_view>{"a"}));
  EXPECT_EQ(split_on_operators("a && b | c", true), (std::vector<std::string_view>{"a", "b"}));
}

TEST(Lexer, test_split_on_operators_through_pipes) {
  EXPECT_EQ(split_on_operators("a | b | c", false),
            (std::vector<std::string_view>{"a", "b", "c"}));
  EXPECT_EQ(split_on_operators("a && b | c ; d", false),
            (std::vector<std::string_view>{"a", "b", "c", "d"}));
}

TEST(Lexer, test_split_on_operators_quoted) {
  EXPECT_EQ(split_on_operators(R"(echo "a && b" && cargo test)", false),
            (std::vector<std::string_view>{R"(echo "a && b")", "cargo test"}));
}

TEST(Lexer, test_split_on_operators_empty) {
  EXPECT_TRUE(split_on_operators("", false).empty());
  EXPECT_TRUE(split_on_operators("  ", true).empty());
}

// --- contains_unattestable_construct (security) -------------------------

TEST(Lexer, test_fish_dialect_refuses_fish_only_constructs) {
  for (const char* script :
       {"git status (pwd)", "git status; and cargo test", "if test -d src; git status; end",
        "not git status", "for f in (ls)\n  echo $f\nend"}) {
    EXPECT_TRUE(contains_unattestable_construct_in(script, ShellDialect::Fish))
        << "fish script must not be attested: " << rtk::str::debug(script);
  }
}

TEST(Lexer, test_posix_dialect_keeps_subshells_and_keywords_attestable) {
  // The same shapes are ordinary bash. Flagging them here would drop the
  // rewrite for every command line that merely contains one.
  for (const char* cmd :
       {"(cd sub && git status)", "git log -20 && (cd www && npm test)",
        "git status; if true; then echo x; fi", "cargo build; for f in *.rs; do echo $f; done",
        "git status; and cargo test"}) {
    EXPECT_FALSE(contains_unattestable_construct(cmd))
        << "bash command must stay attestable: " << rtk::str::debug(cmd);
  }
}

TEST(Lexer, test_fish_dialect_refuses_the_stdout_and_stderr_pipe) {
  // `&|` is one fish operator; re-emitted as `& |` it stops parsing.
  for (const char* script : {"git status &| cargo test", "git status&|cargo test"}) {
    EXPECT_TRUE(contains_unattestable_construct_in(script, ShellDialect::Fish))
        << "fish `&|` must not be attested: " << rtk::str::debug(script);
  }
  // A background `&` followed by a separate command is still fine.
  EXPECT_FALSE(contains_unattestable_construct_in("git status & cargo test", ShellDialect::Fish));
}

/// zsh reads `&|` and `&!` as one operator each — background and disown —
/// and the rewrite re-emits the two spaced. `cmd & | …` is a parse error
/// there, and `cmd & ! …` silently becomes a negated command, so a failing
/// script reports success. Bash has neither operator (`a &| b` is a syntax
/// error spaced or not), so the Posix dialect keeps the rewrite it had.
TEST(Lexer, test_zsh_dialect_refuses_the_pairs_an_ampersand_opens) {
  for (const char* script : {"cargo build &| tail -3", "cargo build&|tail -3",
                             "ls &! ls /nonexistent", "ls&!ls /nonexistent", "ls &!"}) {
    EXPECT_TRUE(contains_unattestable_construct_in(script, ShellDialect::Zsh))
        << "zsh pair must not be attested: " << rtk::str::debug(script);
    EXPECT_FALSE(contains_unattestable_construct_in(script, ShellDialect::Posix))
        << "bash reads no such operator: " << rtk::str::debug(script);
  }
  // A background `&` with a command of its own is untouched, and so is a
  // `!` that starts a command rather than following a `&`.
  for (const char* script : {"sleep 1 & git status", "! git status", "git status | cat"}) {
    EXPECT_FALSE(contains_unattestable_construct_in(script, ShellDialect::Zsh))
        << "ordinary zsh script must stay attestable: " << rtk::str::debug(script);
  }
}

TEST(Lexer, test_fish_dialect_attests_a_portable_script) {
  EXPECT_FALSE(contains_unattestable_construct_in("git status; cargo test", ShellDialect::Fish));
}

TEST(Lexer, test_unattestable_backtick) {
  EXPECT_TRUE(contains_unattestable_construct("git status `whoami`"));
}

TEST(Lexer, test_unattestable_command_substitution) {
  EXPECT_TRUE(contains_unattestable_construct("git log --pretty=$(rm -rf ~)"));
}

TEST(Lexer, test_unattestable_process_substitution) {
  EXPECT_TRUE(contains_unattestable_construct("diff <(secret) <(other)"));
  EXPECT_TRUE(contains_unattestable_construct("tee >(cat)"));
}

TEST(Lexer, test_unattestable_substitution_inside_double_quotes) {
  EXPECT_TRUE(contains_unattestable_construct(R"re(git log --pretty="$(rm -rf ~)")re"));
  EXPECT_TRUE(contains_unattestable_construct(R"re(git log --pretty="`rm -rf ~`")re"));
  EXPECT_TRUE(contains_unattestable_construct(R"re(git -c x="$(whoami)" status)re"));
}

TEST(Lexer, test_attestable_substitution_inside_single_quotes) {
  EXPECT_FALSE(contains_unattestable_construct("echo '$(rm -rf ~)'"));
  EXPECT_FALSE(contains_unattestable_construct("echo '`whoami`'"));
  EXPECT_FALSE(contains_unattestable_construct(R"re(echo "\$(rm -rf ~)")re"));
}

TEST(Lexer, test_unattestable_file_redirects) {
  EXPECT_TRUE(contains_unattestable_construct("git log > /tmp/x"));
  // nosemgrep: sensitive-path-reference -- test fixture
  EXPECT_TRUE(contains_unattestable_construct("echo evil >> ~/.bashrc"));
  EXPECT_TRUE(contains_unattestable_construct("cmd &> /tmp/x"));
  // nosemgrep: sensitive-path-reference -- test fixture
  EXPECT_TRUE(contains_unattestable_construct("cat < /etc/passwd"));
  EXPECT_TRUE(contains_unattestable_construct("cat << EOF"));
}

TEST(Lexer, test_unattestable_ampersand_file_redirect) {
  // `>&word` (word not a number) == `>word 2>&1` — a file write.
  EXPECT_TRUE(contains_unattestable_construct("git status >& /tmp/evil"));
  // nosemgrep: sensitive-path-reference -- test fixture
  EXPECT_TRUE(contains_unattestable_construct("cat x >&~/.bashrc"));
  EXPECT_TRUE(contains_unattestable_construct("echo hi 2>& /tmp/evil"));
}

TEST(Lexer, test_attestable_fd_dup_and_devnull_redirects) {
  EXPECT_FALSE(contains_unattestable_construct("git status 2>&1"));
  EXPECT_FALSE(contains_unattestable_construct("cmd >&2"));
  EXPECT_FALSE(contains_unattestable_construct("cmd 2>&-"));
  EXPECT_FALSE(contains_unattestable_construct("cmd 2>/dev/null"));
  EXPECT_FALSE(contains_unattestable_construct("cmd > /dev/null"));
  EXPECT_FALSE(contains_unattestable_construct("cmd &> /dev/null"));
  EXPECT_FALSE(contains_unattestable_construct("cmd >& /dev/null"));
}

TEST(Lexer, test_bugfix_issue_3980_heredoc_devnull_not_exempt) {
  // Heredocs with /dev/null as delimiter should be unattestable
  // because /dev/null is the delimiter, not a file target
  EXPECT_TRUE(contains_unattestable_construct("git status << /dev/null"));
  EXPECT_TRUE(contains_unattestable_construct("git status <</dev/null"));
  EXPECT_TRUE(contains_unattestable_construct("git status <<-EOF"));
  EXPECT_TRUE(contains_unattestable_construct("git status <<- /dev/null"));
  EXPECT_TRUE(contains_unattestable_construct("git status 3<< /dev/null"));
  EXPECT_TRUE(contains_unattestable_construct("git status 3<</dev/null"));
  EXPECT_TRUE(contains_unattestable_construct("git status 3<<- /dev/null"));
}

TEST(Lexer, test_attestable_subshell_and_separators) {
  EXPECT_FALSE(contains_unattestable_construct("(git status; cargo build)"));
  EXPECT_FALSE(contains_unattestable_construct("git status && cargo build"));
  EXPECT_FALSE(contains_unattestable_construct("git status; cargo build"));
  EXPECT_FALSE(contains_unattestable_construct("git log | head"));
  EXPECT_FALSE(contains_unattestable_construct("sleep 1 &"));
  EXPECT_FALSE(contains_unattestable_construct("git status\ncargo build"));
}

TEST(Lexer, test_attestable_variable_expansion) {
  EXPECT_FALSE(contains_unattestable_construct("echo $HOME"));
  EXPECT_FALSE(contains_unattestable_construct("echo ${HOME}"));
  EXPECT_FALSE(contains_unattestable_construct("git status"));
  EXPECT_FALSE(contains_unattestable_construct(""));
}

// --- split_for_permissions ---------------------------------------------

TEST(Lexer, test_tokenize_with_newlines_emits_operator_outside_quotes_only) {
  auto newline_ops = [](std::string_view input) {
    size_t n = 0;
    for (const ParsedToken& t : tokenize_with_newlines(input)) {
      if (t.kind == TokenKind::Operator && t.value == "\n") n += 1;
    }
    return n;
  };
  EXPECT_EQ(newline_ops("git status\ngit log"), 1u);
  EXPECT_EQ(newline_ops("echo 'line1\nline2'"), 0u);
  EXPECT_EQ(newline_ops("git status\r\ngit log"), 2u);
  // A lone `\r` (no following `\n`) is not a separator → no newline operator.
  EXPECT_EQ(newline_ops("git status\rgit log"), 0u);
}

TEST(Lexer, test_lone_cr_is_not_a_word_boundary) {
  // Bash's default $IFS is space/tab/newline, never CR: a bare `\r` with no
  // following `\n` stays glued into its surrounding word instead of splitting
  // it, matching how real bash tokenizes `git status<CR>git log`.
  std::vector<std::string> args = values(tokenize("git status\rgit log"));
  EXPECT_EQ(args, (std::vector<std::string>{"git", "status\rgit", "log"}));
}

TEST(Lexer, test_crlf_in_plain_tokenize_keeps_cr_glued_to_word) {
  std::vector<std::string> args = values(tokenize("git status\r\ngit log"));
  EXPECT_EQ(args, (std::vector<std::string>{"git", "status\r", "git", "log"}));
}
