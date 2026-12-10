// Tests for discover/registry.hpp — the first half of src/discover/registry.rs's
// `#[cfg(test)] mod tests`, from the module's own opening (line 2310) through
// `test_classify_sqlfluff_lint` (line 5756). One TEST(registry, <rust_test_name>)
// per `#[test]`, in the Rust file's order, with the same inputs and the same
// assertions. The two nested modules become TEST(registry_segmenter_consistency,
// ..) and TEST(registry_multiline_blocks, ..). The helper the module's top
// defines (`rewrite_command_no_prefixes`) lives in
// discover/registry_test_helpers.hpp, shared with registry_2_test.cpp.
#include <gtest/gtest.h>

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/path.hpp"
#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/test_isolation.hpp"
#include "discover/lexer.hpp"
#include "discover/registry.hpp"
#include "discover/registry_test_helpers.hpp"
#include "discover/rules.hpp"

namespace rtk::discover::registry {
namespace {

using rtk::discover::lexer::ParsedToken;
using rtk::discover::lexer::TokenKind;
using rtk::discover::rules::RtkRule;
using rtk::discover::rules::RtkStatus;

// `assert_eq!(rewrite_command_no_prefixes(input, excluded), expected)`, where
// `expected` is the Rust `Option<&str>`. Both None, or two equal strings, pass.
bool rewrites_to(std::string_view input, std::optional<std::string_view> expected,
                 const std::vector<std::string>& excluded) {
  const std::optional<std::string> actual = rewrite_command_no_prefixes(input, excluded);
  if (!expected.has_value()) return !actual.has_value();
  return actual.has_value() && *actual == *expected;
}

bool rewrites_to(std::string_view input, std::optional<std::string_view> expected) {
  return rewrites_to(input, expected, {});
}

// `matches!(classify_command(cmd), Classification::Supported { rtk_equivalent: e, .. })`
bool classify_is_supported_with(std::string_view cmd, std::string_view rtk_equivalent) {
  const Classification::Supported* supported = classify_command(cmd).supported();
  return supported != nullptr && supported->rtk_equivalent == rtk_equivalent;
}

// `Classification::Supported { .. }`, converted to the enum as the Rust variant is.
Classification supported_with(std::string_view rtk_equivalent, std::string_view category,
                              double estimated_savings_pct, RtkStatus status) {
  return Classification(Classification::Supported{rtk_equivalent, category,
                                                   estimated_savings_pct, status});
}

// `{:?}` on a Classification, for a failure message.
std::string debug(const Classification& c) { return c.to_string_debug(); }

// The Rust test module's `analyze_test_pipeline`:
//
// ```ignore
// fn analyze_test_pipeline(cmd: &str) -> PipelineAnalysis {
//     let tokens = tokenize(cmd);
//     let first_pipe_offset = tokens
//         .iter()
//         .find(|token| matches!(token.kind, TokenKind::Pipe(_)))
//         .expect("test command must contain a pipe")
//         .offset;
//     analyze_pipeline(cmd, &tokens, 0, first_pipe_offset)
// }
// ```
rtk::discover::registry::detail::PipelineAnalysis analyze_test_pipeline(std::string_view cmd) {
  const std::vector<ParsedToken> tokens = rtk::discover::lexer::tokenize(cmd);
  const ParsedToken* first_pipe = nullptr;
  for (const ParsedToken& token : tokens) {
    if (token.kind.is_pipe()) {
      first_pipe = &token;
      break;
    }
  }
  if (first_pipe == nullptr) rtk::panic("test command must contain a pipe");

  return detail::analyze_pipeline(cmd, tokens, 0, first_pipe->offset);
}

// `status_and_savings`, defined further down in the Rust module (line 5525) and
// used by the passthrough accounting tests below.
std::pair<RtkStatus, double> status_and_savings(std::string_view cmd) {
  const Classification result = classify_command(cmd);
  const Classification::Supported* supported = result.supported();
  if (supported == nullptr) rtk::panic(fmt::format("expected Supported for {}, got {}", cmd,
                                                   debug(result)));
  return {supported->status, supported->estimated_savings_pct};
}

// `assert_eq!(rewrite_command_no_prefixes(&cmd, &[]), None, "{cmd}")` for one
// consumer spelling: the producer must stay raw.
void assert_consumer_flag_blocks_rewrite(std::string_view consumer, std::string_view spelling) {
  const std::string cmd = fmt::format("git log | {} {}", consumer, spelling);
  const std::optional<std::string> actual = rewrite_command_no_prefixes(cmd, {});
  EXPECT_FALSE(actual.has_value()) << cmd;
}

}  // namespace

// ---------------------------------------------------------------------------
// mod segmenter_consistency
// ---------------------------------------------------------------------------

// How the rewrite's token walk segments a compound command: these pin
// today's behaviour for background `&`, subshell grouping, a pipe before
// `&&`, and a redirect inside a segment.

TEST(registry_segmenter_consistency, background_ampersand) {
  const std::string_view cmd = "git status & rm -rf ~";
  // Rewrite: does split on `&` (each side is its own rtk-rewrite
  // candidate), but only "git status" is a known rtk command family —
  // "rm -rf ~" has no rtk equivalent, so it's left unprefixed, not
  // because it wasn't segmented.
  EXPECT_TRUE(rewrites_to(cmd, "rtk git status & rm -rf ~"));
}

TEST(registry_segmenter_consistency, subshell_grouping) {
  const std::string_view cmd = "(git status; cargo build)";
  // Rewrite: same non-splitting-on-parens behavior. The leading `(`
  // glued to "git status" defeats rewrite_segment's own command
  // matching (it no longer starts with "git"), so that side is left
  // unprefixed; the trailing `)` glued after "cargo build" does not
  // defeat matching on that side, so it gets prefixed. This asymmetry
  // is a real, existing quirk of gluing grouping chars to segment
  // text rather than stripping them — pinned here, not fixed here.
  EXPECT_TRUE(rewrites_to(cmd, "(git status; rtk cargo build)"));
}

TEST(registry_segmenter_consistency, pipe_then_and) {
  const std::string_view cmd = "git status | grep x && cargo build";
  // Rewrite: pipelines are handled specially (rewrite_pipeline_final_stage),
  // and clauses after the pipeline are still walked and rewritten.
  EXPECT_TRUE(rewrites_to(cmd, "git status | rtk grep x && rtk cargo build"));
}

TEST(registry_segmenter_consistency, redirect_in_segment) {
  const std::string_view cmd = "git status 2>&1 && cargo build";
  // Rewrite: also keeps the redirect — rewritten output must
  // reproduce the command's actual shape, redirect included.
  EXPECT_TRUE(rewrites_to(cmd, "rtk git status 2>&1 && rtk cargo build"));
}

// ---------------------------------------------------------------------------
// mod multiline_blocks
// ---------------------------------------------------------------------------

TEST(registry_multiline_blocks, test_rewrites_each_line) {
  EXPECT_TRUE(
      rewrites_to("git status\ngit log --oneline -3", "rtk git status\nrtk git log --oneline -3"));
}

TEST(registry_multiline_blocks, test_preserves_blank_lines_comments_and_indentation) {
  EXPECT_TRUE(rewrites_to("git status\n\n# check history\n  git log -3",
                          "rtk git status\n\n# check history\n  rtk git log -3"));
}

TEST(registry_multiline_blocks, test_compound_line_inside_block) {
  EXPECT_TRUE(
      rewrites_to("cd /tmp && git status\ngrep -rn foo src", "cd /tmp && rtk git status\nrtk grep -rn foo src"));
}

TEST(registry_multiline_blocks, test_crlf_separators_preserved) {
  EXPECT_TRUE(rewrites_to("git status\r\ngit log -3", "rtk git status\r\nrtk git log -3"));
}

TEST(registry_multiline_blocks, test_newline_inside_quotes_rewrites_as_one_command) {
  // The quoted body is never treated as a command line of its own;
  // the whole thing is one logical command and gets one prefix.
  EXPECT_TRUE(rewrites_to("git commit -m \"subject\ngit status in body\"",
                          "rtk git commit -m \"subject\ngit status in body\""));
  EXPECT_TRUE(rewrites_to("git commit -m 'multi\nline\nmessage'",
                          "rtk git commit -m 'multi\nline\nmessage'"));
}

TEST(registry_multiline_blocks, test_lone_cr_inside_quotes_rewrites_as_one_command) {
  // A `\r` inside quotes is part of the argument, not a line break,
  // so the block is one logical command with a single prefix.
  EXPECT_TRUE(rewrites_to("git commit -m 'subject\rin body'",
                          "rtk git commit -m 'subject\rin body'"));
}

TEST(registry_multiline_blocks, test_lone_cr_line_gets_a_single_prefix) {
  // A bare `\r` is not a line break: bash keeps `git log` glued to the
  // preceding word, so the whole first line is one command and takes
  // one prefix. Only the `\n` starts a new line.
  EXPECT_TRUE(
      rewrites_to("git status\rgit log\ngit diff", "rtk git status\rgit log\nrtk git diff"));
}

TEST(registry_multiline_blocks, test_quoted_lone_cr_does_not_bail_out_the_block) {
  // The raw-break parity check counts `\n` and the `\r` of a CRLF pair
  // only. Counting a quoted lone `\r` too would make the block look
  // like it hid a line from the lexer and send it through unrewritten.
  EXPECT_TRUE(rewrites_to("echo 'a\rb'\ngit log -3", "echo 'a\rb'\nrtk git log -3"));
}

TEST(registry_multiline_blocks, test_unbalanced_swallowed_newline_passes_through) {
  EXPECT_TRUE(rewrites_to("git commit -m \"subject\ngit status", std::nullopt));
}

TEST(registry_multiline_blocks, test_comment_apostrophe_swallowing_newline_passes_through) {
  // The lexer has no comment state: the apostrophe in `don't` opens
  // a quote that swallows the newline and hides the next line. The
  // block must pass through so native permission handling sees the
  // original command — never a partially rewritten one.
  EXPECT_TRUE(rewrites_to("git status # don't\nrm -rf /tmp/x", std::nullopt));
}

TEST(registry_multiline_blocks, test_comment_apostrophe_hidden_in_later_segment_passes_through) {
  // Same hazard when a clean split point precedes the contaminated
  // line: the swallowed-newline check is global, not per-segment.
  EXPECT_TRUE(rewrites_to("git log -3\ngit status # don't\nrm -rf /tmp/x", std::nullopt));
}

TEST(registry_multiline_blocks, test_comment_with_balanced_quotes_still_rewrites) {
  // Both apostrophes close before the newline, so the split is safe
  // and the trailing comment rides along untouched.
  EXPECT_TRUE(rewrites_to("git status # isn't it what's expected\ngit log -3",
                          "rtk git status # isn't it what's expected\nrtk git log -3"));
}

TEST(registry_multiline_blocks, test_arithmetic_spanning_lines_passes_through) {
  // `(( x = ls ))` is arithmetic evaluation; injecting `rtk` before
  // `ls` would splice a command into arithmetic context.
  EXPECT_TRUE(rewrites_to("(( x =\nls ))", std::nullopt));
}

TEST(registry_multiline_blocks, test_array_assignment_spanning_lines_passes_through) {
  // The inner line is an array element, not a command; rewriting it
  // would mutate the array's contents.
  EXPECT_TRUE(rewrites_to("arr=(one\ngit status\ntwo)", std::nullopt));
}

TEST(registry_multiline_blocks, test_function_definition_spanning_lines_passes_through) {
  EXPECT_TRUE(rewrites_to("foo() {\n  git status\n}", std::nullopt));
}

TEST(registry_multiline_blocks, test_continuation_operator_behind_comment_passes_through) {
  // Bash continues the pipeline across the newline even though the
  // line ends in comment text; the next line is a pipeline stage,
  // not an independent command.
  EXPECT_TRUE(rewrites_to("git log | # keep pipeline\ngrep -f patterns.txt", std::nullopt));
  EXPECT_TRUE(rewrites_to("git status && # continue\ngit log -3", std::nullopt));
}

TEST(registry_multiline_blocks, test_ansi_c_escaped_quote_passes_through) {
  // Inside $'...' bash treats \' as a literal quote that does not
  // close the string, so the second line is string content — the
  // lexer can't see that, so the block forgoes the rewrite.
  EXPECT_TRUE(rewrites_to("x=$'foo\\'\ngit status\n'", std::nullopt));
}

TEST(registry_multiline_blocks, test_ansi_c_without_escaped_quote_still_rewrites) {
  EXPECT_TRUE(rewrites_to("echo $'a\\tb'\ngit status", "echo $'a\\tb'\nrtk git status"));
}

TEST(registry_multiline_blocks, test_balanced_grouping_within_a_line_still_rewrites) {
  // `${HOME}` braces (quoted or not) must not trip the
  // unbalanced-grouping bail.
  EXPECT_TRUE(rewrites_to("echo ${HOME}\ngit status", "echo ${HOME}\nrtk git status"));
  EXPECT_TRUE(rewrites_to("echo \"${HOME}\"\ngit status", "echo \"${HOME}\"\nrtk git status"));
}

TEST(registry_multiline_blocks, test_no_rewritable_line_passes_through) {
  EXPECT_TRUE(rewrites_to("echo one\necho two", std::nullopt));
}

TEST(registry_multiline_blocks, test_already_rtk_lines_count_as_unchanged) {
  EXPECT_TRUE(rewrites_to("rtk git status\necho done", std::nullopt));
}

TEST(registry_multiline_blocks, test_mixed_rtk_and_rewritable_line) {
  EXPECT_TRUE(rewrites_to("rtk git status\ngit log -3", "rtk git status\nrtk git log -3"));
}

TEST(registry_multiline_blocks, test_for_loop_block_passes_through) {
  EXPECT_TRUE(rewrites_to("for f in a b; do\n  grep -n foo $f\ndone", std::nullopt));
}

TEST(registry_multiline_blocks, test_if_block_passes_through) {
  EXPECT_TRUE(rewrites_to("if [ -d src ]; then\n  git status\nfi", std::nullopt));
}

TEST(registry_multiline_blocks, test_cross_line_and_list_joins_and_rewrites) {
  EXPECT_TRUE(rewrites_to("git status &&\ngit log -3", "rtk git status &&\nrtk git log -3"));
}

TEST(registry_multiline_blocks, test_cross_line_pipeline_joins_and_rewrites) {
  EXPECT_TRUE(rewrites_to("git log |\ngrep feat", "git log |\nrtk grep feat"));
  EXPECT_TRUE(rewrites_to("cargo test |&\ngrep FAILED", std::nullopt));
}

TEST(registry_multiline_blocks, test_cross_line_pipeline_unsafe_final_stage_passes_through) {
  EXPECT_TRUE(rewrites_to("git log |\ngrep -f patterns.txt", std::nullopt));
}

TEST(registry_multiline_blocks, test_mixed_independent_and_continued_lines) {
  EXPECT_TRUE(rewrites_to("grep -rn foo src\ngit status &&\ngit log -3",
                          "rtk grep -rn foo src\nrtk git status &&\nrtk git log -3"));
}

TEST(registry_multiline_blocks, test_blank_line_inside_continuation_joins) {
  EXPECT_TRUE(rewrites_to("git status &&\n\ngit log -3", "rtk git status &&\n\nrtk git log -3"));
}

TEST(registry_multiline_blocks, test_comment_line_inside_continuation_passes_through) {
  EXPECT_TRUE(rewrites_to("git status &&\n# note\ngit log -3", std::nullopt));
}

TEST(registry_multiline_blocks, test_comment_directly_after_operator_passes_through) {
  EXPECT_TRUE(rewrites_to("git log |# keep pipeline\ngrep -f patterns.txt", std::nullopt));
}

TEST(registry_multiline_blocks, test_conditional_expression_spanning_lines_passes_through) {
  EXPECT_TRUE(rewrites_to("[[ -f a &&\n-f b ]]\ngit status", std::nullopt));
  EXPECT_TRUE(rewrites_to("git status\n[[\n-f a ]]", std::nullopt));
}

TEST(registry_multiline_blocks, test_balanced_conditional_line_still_rewrites) {
  EXPECT_TRUE(rewrites_to("[[ -x foo ]] &&\ngit status", "[[ -x foo ]] &&\nrtk git status"));
}

TEST(registry_multiline_blocks, test_subshell_spanning_lines_passes_through) {
  EXPECT_TRUE(rewrites_to("(\n  git status\n)", std::nullopt));
}

TEST(registry_multiline_blocks, test_group_spanning_lines_passes_through) {
  EXPECT_TRUE(rewrites_to("{\n  git status\n}", std::nullopt));
}

TEST(registry_multiline_blocks, test_heredoc_block_passes_through) {
  EXPECT_TRUE(rewrites_to("git status\ncat <<EOF\nhello\nEOF", std::nullopt));
}

TEST(registry_multiline_blocks, test_heredoc_split_by_line_continuation_passes_through) {
  EXPECT_TRUE(rewrites_to("cat <\\\n<EOF\ngit status\nEOF", std::nullopt));
}

TEST(registry_multiline_blocks, test_arithmetic_split_by_line_continuation_passes_through) {
  EXPECT_TRUE(rewrites_to("echo $(\\\n(1+2))\ngit status", std::nullopt));
}

TEST(registry, test_analyze_pipeline_finds_final_stage) {
  const std::string cmd = "git log | grep feat | wc -l";
  const detail::PipelineAnalysis analysis = analyze_test_pipeline(cmd);

  EXPECT_EQ(analysis.end_offset, cmd.size());
  EXPECT_EQ(analysis.next_clause_offset, std::nullopt);
  ASSERT_TRUE(analysis.final_stage_start.has_value());
  EXPECT_EQ(rtk::str::trim(std::string_view(cmd).substr(*analysis.final_stage_start,
                                                        analysis.end_offset -
                                                            *analysis.final_stage_start)),
            "wc -l");
}

TEST(registry, test_analyze_pipeline_rejects_stderr_pipe) {
  const detail::PipelineAnalysis analysis = analyze_test_pipeline("cargo test |& grep FAILED");

  EXPECT_EQ(analysis.final_stage_start, std::nullopt);
}

TEST(registry, test_analyze_pipeline_rejects_empty_stage) {
  const detail::PipelineAnalysis analysis = analyze_test_pipeline("cargo test | | grep FAILED");

  EXPECT_EQ(analysis.final_stage_start, std::nullopt);
}

TEST(registry, test_analyze_pipeline_stops_at_next_clause) {
  const std::string cmd = "cargo test | grep FAILED && git status";
  const detail::PipelineAnalysis analysis = analyze_test_pipeline(cmd);
  const size_t next_clause_offset = *rtk::str::find(std::string_view(cmd), "&&");

  EXPECT_EQ(analysis.end_offset, next_clause_offset);
  EXPECT_EQ(analysis.next_clause_offset, std::optional<size_t>(next_clause_offset));
  ASSERT_TRUE(analysis.final_stage_start.has_value());
  EXPECT_EQ(rtk::str::trim(std::string_view(cmd).substr(*analysis.final_stage_start,
                                                        analysis.end_offset -
                                                            *analysis.final_stage_start)),
            "grep FAILED");
}

TEST(registry, test_analyze_pipeline_all_consumers_safe) {
  for (const std::string_view cmd : {"git log | tail -5", "git log | head | cat"}) {
    EXPECT_TRUE(analyze_test_pipeline(cmd).all_consumers_safe) << cmd;
  }
  for (const std::string_view cmd : {
           "git log | wc -l",
           "git log | tail > f",
           "cargo test |& tail",
           "git log | FOO=1 tail",
       }) {
    EXPECT_FALSE(analyze_test_pipeline(cmd).all_consumers_safe) << cmd;
  }
}

TEST(registry, test_pipeline_producer_safe_rule_set) {
  std::vector<std::string_view> safe_rules;
  for (const RtkRule& rule : rtk::discover::rules::RULES) {
    if (rule.pipeline_safety.producer_safe()) safe_rules.push_back(rule.rtk_cmd);
  }
  std::sort(safe_rules.begin(), safe_rules.end());
  safe_rules.erase(std::unique(safe_rules.begin(), safe_rules.end()), safe_rules.end());

  EXPECT_EQ(safe_rules, (std::vector<std::string_view>{
                            "rtk ast-grep",
                            "rtk brew",
                            "rtk bundle",
                            "rtk cargo",
                            "rtk composer",
                            "rtk df",
                            "rtk diff",
                            "rtk dotnet",
                            "rtk du",
                            "rtk ecs",
                            "rtk find",
                            "rtk git",
                            "rtk go",
                            "rtk golangci-lint run",
                            "rtk grep",
                            "rtk hadolint",
                            "rtk helm",
                            "rtk iptables",
                            "rtk lint",
                            "rtk liquibase",
                            "rtk ls",
                            "rtk markdownlint",
                            "rtk mix",
                            "rtk mvn",
                            "rtk mypy",
                            "rtk next",
                            "rtk paratest",
                            "rtk pest",
                            "rtk phpstan",
                            "rtk phpunit",
                            "rtk pint",
                            "rtk pio",
                            "rtk pip",
                            "rtk poetry",
                            "rtk pre-commit",
                            "rtk prettier",
                            "rtk ps",
                            "rtk pytest",
                            "rtk quarto",
                            "rtk rake",
                            "rtk rg",
                            "rtk rspec",
                            "rtk rubocop",
                            "rtk ruff",
                            "rtk shellcheck",
                            "rtk shopify",
                            "rtk swift",
                            "rtk systemctl",
                            "rtk terraform",
                            "rtk tofu",
                            "rtk tree",
                            "rtk trunk",
                            "rtk wc",
                            "rtk yamllint",
                        }));
}

TEST(registry, test_pipeline_final_safe_rule_set) {
  std::vector<std::string_view> safe_rules;
  for (const RtkRule& rule : rtk::discover::rules::RULES) {
    if (rule.pipeline_safety.final_safe()) safe_rules.push_back(rule.rtk_cmd);
  }

  EXPECT_EQ(safe_rules, (std::vector<std::string_view>{"rtk grep", "rtk rg"}));
}

TEST(registry, test_pipeline_final_search_pattern_file_is_unsafe) {
  for (const std::string_view command : {
           "grep -f patterns.txt input.txt",
           "grep -rfpatterns.txt input",
           "grep --file patterns.txt input.txt",
           "grep --file=patterns.txt input.txt",
           "rg -f patterns.txt input.txt",
           "rg --file=patterns.txt input.txt",
       }) {
    EXPECT_TRUE(detail::search_uses_pattern_file(command)) << command;
  }

  EXPECT_FALSE(detail::search_uses_pattern_file("grep -- -f"));
  EXPECT_FALSE(detail::search_uses_pattern_file("grep -F pattern"));
}

TEST(registry, test_classify_git_status) {
  EXPECT_EQ(classify_command("git status"),
            supported_with("rtk git", "Git", 70.0, RtkStatus::Existing));
}

TEST(registry, test_classify_yadm_status) {
  EXPECT_EQ(classify_command("yadm status"),
            supported_with("rtk git", "Git", 70.0, RtkStatus::Existing));
}

TEST(registry, test_classify_yadm_diff) {
  EXPECT_EQ(classify_command("yadm diff"),
            supported_with("rtk git", "Git", 80.0, RtkStatus::Existing));
}

TEST(registry, test_rewrite_yadm_status) {
  EXPECT_TRUE(rewrites_to("yadm status", std::string("rtk git status")));
}

TEST(registry, test_classify_git_diff_cached) {
  EXPECT_EQ(classify_command("git diff --cached"),
            supported_with("rtk git", "Git", 80.0, RtkStatus::Existing));
}

TEST(registry, test_classify_cargo_test_filter) {
  EXPECT_EQ(classify_command("cargo test filter::"),
            supported_with("rtk cargo", "Cargo", 90.0, RtkStatus::Existing));
}

TEST(registry, test_classify_npx_tsc) {
  EXPECT_EQ(classify_command("npx tsc --noEmit"),
            supported_with("rtk tsc", "Build", 83.0, RtkStatus::Existing));
}

TEST(registry, test_classify_cat_file) {
  EXPECT_EQ(classify_command("cat src/main.rs"),
            supported_with("rtk read", "Files", 60.0, RtkStatus::Existing));
}

TEST(registry, test_classify_cat_redirect_not_supported) {
  // cat > file and cat >> file are writes, not reads — should not be classified as supported
  const std::vector<std::string_view> write_commands = {
      "cat > /tmp/output.txt",
      "cat >> /tmp/output.txt",
      "cat file.txt > output.txt",
      "cat -n file.txt >> log.txt",
      "head -10 README.md > output.txt",
      "tail -f app.log > /dev/null",
  };
  for (const std::string_view cmd : write_commands) {
    const Classification result = classify_command(cmd);
    EXPECT_EQ(result.supported(), nullptr)
        << cmd << " should NOT be classified as Supported, got " << debug(result);
    // Unsupported or Ignored is fine
  }
}

TEST(registry, test_classify_cd_ignored) {
  EXPECT_EQ(classify_command("cd /tmp"), Classification(Classification::Ignored{}));
}

TEST(registry, test_classify_rtk_already) {
  EXPECT_EQ(classify_command("rtk git status"), Classification(Classification::Ignored{}));
}

TEST(registry, test_classify_echo_ignored) {
  EXPECT_EQ(classify_command("echo hello world"), Classification(Classification::Ignored{}));
}

TEST(registry, test_classify_htop_unsupported) {
  const Classification result = classify_command("htop -d 10");
  const Classification::Unsupported* unsupported = result.unsupported();
  ASSERT_NE(unsupported, nullptr) << "expected Unsupported, got " << debug(result);
  EXPECT_EQ(unsupported->base_command, "htop");
}

TEST(registry, test_classify_env_prefix_stripped) {
  EXPECT_EQ(classify_command("GIT_SSH_COMMAND=ssh git push"),
            supported_with("rtk git", "Git", 70.0, RtkStatus::Existing));
}

TEST(registry, test_classify_sudo_not_stripped) {
  // sudo is intentionally not stripped: sudo commands stay unclassified so
  // they pass through unchanged rather than rewriting to a broken `sudo rtk`.
  const Classification result = classify_command("sudo docker ps");
  const Classification::Unsupported* unsupported = result.unsupported();
  ASSERT_NE(unsupported, nullptr) << "expected Unsupported, got " << debug(result);
  // sudo is not peeled off, so the command is seen as-is (not `docker`).
  EXPECT_EQ(unsupported->base_command, "sudo docker");
}

TEST(registry, test_classify_cargo_check) {
  EXPECT_EQ(classify_command("cargo check"),
            supported_with("rtk cargo", "Cargo", 80.0, RtkStatus::Existing));
}

TEST(registry, test_classify_cargo_check_all_targets) {
  EXPECT_EQ(classify_command("cargo check --all-targets"),
            supported_with("rtk cargo", "Cargo", 80.0, RtkStatus::Existing));
}

TEST(registry, test_classify_cargo_fmt_passthrough) {
  // Passthrough: `cargo fmt` runs unfiltered, so it saves nothing even
  // though the rule's other subcommands do.
  EXPECT_EQ(classify_command("cargo fmt"),
            supported_with("rtk cargo", "Cargo", 0.0, RtkStatus::Passthrough));
}

TEST(registry, test_classify_cargo_clippy_savings) {
  EXPECT_EQ(classify_command("cargo clippy --all-targets"),
            supported_with("rtk cargo", "Cargo", 80.0, RtkStatus::Existing));
}

TEST(registry, test_registry_covers_all_cargo_subcommands) {
  // Verify that every CargoCommand variant (Build, Test, Clippy, Check, Fmt)
  // except Other has a matching pattern in the registry
  for (const std::string_view subcmd : {"build", "test", "clippy", "check", "fmt"}) {
    const std::string cmd = fmt::format("cargo {}", subcmd);
    const Classification result = classify_command(cmd);
    EXPECT_NE(result.supported(), nullptr)
        << fmt::format("cargo {} should be Supported, got ", subcmd) << debug(result);
  }
}

TEST(registry, test_registry_covers_all_git_subcommands) {
  // Verify that every GitCommand subcommand has a matching pattern
  for (const std::string_view subcmd : {
           "status", "log", "diff", "show", "add", "commit", "push", "pull", "branch", "fetch",
           "stash", "worktree", "ls-tree",
       }) {
    const std::string cmd = fmt::format("git {}", subcmd);
    const Classification result = classify_command(cmd);
    EXPECT_NE(result.supported(), nullptr)
        << fmt::format("git {} should be Supported, got ", subcmd) << debug(result);
  }
}

TEST(registry, test_classify_find_not_blocked_by_fi) {
  // Regression: "fi" in IGNORED_PREFIXES used to shadow "find" commands
  // because "find".starts_with("fi") is true. "fi" should only match exactly.
  EXPECT_EQ(classify_command("find . -name foo"),
            supported_with("rtk find", "Files", 70.0, RtkStatus::Existing));
}

TEST(registry, test_fi_still_ignored_exact) {
  // Bare "fi" (shell keyword) should still be ignored
  EXPECT_EQ(classify_command("fi"), Classification(Classification::Ignored{}));
}

TEST(registry, test_done_still_ignored_exact) {
  // Bare "done" (shell keyword) should still be ignored
  EXPECT_EQ(classify_command("done"), Classification(Classification::Ignored{}));
}

TEST(registry, test_classify_mypy) {
  EXPECT_EQ(classify_command("mypy src/"),
            supported_with("rtk mypy", "Build", 80.0, RtkStatus::Existing));
}

TEST(registry, test_classify_python_m_mypy) {
  EXPECT_EQ(classify_command("python3 -m mypy --strict"),
            supported_with("rtk mypy", "Build", 80.0, RtkStatus::Existing));
}

// --- rewrite_command tests ---

TEST(registry, test_rewrite_git_status) {
  EXPECT_TRUE(rewrites_to("git status", "rtk git status"));
}

TEST(registry, test_rewrite_git_checkout) {
  EXPECT_TRUE(rewrites_to("git checkout main", "rtk git checkout main"));
}

TEST(registry, test_rewrite_git_log) {
  EXPECT_TRUE(rewrites_to("git log -10", "rtk git log -10"));
}

// --- git -C <path> support (#555) ---

TEST(registry, test_rewrite_git_dash_c_status) {
  EXPECT_TRUE(rewrites_to("git -C /path/to/repo status", "rtk git -C /path/to/repo status"));
}

TEST(registry, test_rewrite_git_dash_c_log) {
  EXPECT_TRUE(rewrites_to("git -C /tmp/myrepo log --oneline -5",
                          "rtk git -C /tmp/myrepo log --oneline -5"));
}

TEST(registry, test_rewrite_git_dash_c_diff) {
  EXPECT_TRUE(rewrites_to("git -C /home/user/project diff --name-only",
                          "rtk git -C /home/user/project diff --name-only"));
}

TEST(registry, test_classify_git_dash_c) {
  const Classification result = classify_command("git -C /tmp status");
  const Classification::Supported* supported = result.supported();
  EXPECT_NE(supported, nullptr)
      << "git -C should be classified as supported, got: " << debug(result);
  if (supported != nullptr) EXPECT_EQ(supported->rtk_equivalent, "rtk git");
}

// --- pnpm global option stripping (-r / --filter / -w) ---

TEST(registry, test_rewrite_pnpm_recursive_install) {
  EXPECT_TRUE(rewrites_to("pnpm -r install", "rtk pnpm -r install"));
}

TEST(registry, test_rewrite_pnpm_filter_install) {
  EXPECT_TRUE(rewrites_to("pnpm --filter @app install", "rtk pnpm --filter @app install"));
}

TEST(registry, test_rewrite_pnpm_filter_short_install) {
  EXPECT_TRUE(rewrites_to("pnpm -F @app install", "rtk pnpm -F @app install"));
}

TEST(registry, test_rewrite_pnpm_filter_eq_install) {
  EXPECT_TRUE(rewrites_to("pnpm --filter=@app install", "rtk pnpm --filter=@app install"));
}

TEST(registry, test_rewrite_pnpm_workspace_root_install) {
  EXPECT_TRUE(rewrites_to("pnpm -w install", "rtk pnpm -w install"));
}

TEST(registry, test_rewrite_pnpm_recursive_filter_combo) {
  EXPECT_TRUE(rewrites_to("pnpm -r --filter @app list", "rtk pnpm -r --filter @app list"));
}

// No-regression: bare forms behave exactly as before.
TEST(registry, test_rewrite_pnpm_bare_install_unchanged) {
  EXPECT_TRUE(rewrites_to("pnpm install", "rtk pnpm install"));
}

TEST(registry, test_rewrite_pnpm_run_build_unchanged) {
  EXPECT_TRUE(rewrites_to("pnpm run build", "rtk pnpm run build"));
}

// Bare `pnpm build` is still NOT rewritten: it would only hit the passthrough
// (no output parser), so rewriting it would add false-positive surface for zero
// savings. Stripping global opts must not change this.
TEST(registry, test_rewrite_pnpm_bare_build_none) {
  EXPECT_TRUE(rewrites_to("pnpm build", std::nullopt));
}

// False-positive guards.
TEST(registry, test_rewrite_pnpm_filter_no_subcommand_none) {
  // A filter with no subcommand must not be rewritten.
  EXPECT_TRUE(rewrites_to("pnpm --filter @app", std::nullopt));
}

TEST(registry, test_rewrite_pnpm_unknown_flag_not_stripped) {
  // `-x` is not a known global opt → not stripped → no subcommand → None.
  EXPECT_TRUE(rewrites_to("pnpm -x build", std::nullopt));
  // Load-bearing case for the fixed-set design: `install` IS a routed
  // subcommand, so if `-x` were stripped this would rewrite to
  // `rtk pnpm -x install`, which reaches clap and dies. Only the fixed
  // allowlist keeps it a safe passthrough (None).
  EXPECT_TRUE(rewrites_to("pnpm -x install", std::nullopt));
}

TEST(registry, test_rewrite_pnpm_recursive_lint_safe_noop) {
  // `pnpm lint` classifies as Supported, but the ORIGINAL `pnpm -r lint`
  // matches no lint rewrite-prefix → safe no-op (never a malformed rewrite).
  EXPECT_TRUE(rewrites_to("pnpm -r lint", std::nullopt));
}

TEST(registry, test_classify_pnpm_flag_first_tool_stays_unsupported) {
  // #3275 blocker: the strip must not make a tool rule reachable via
  // `pnpm exec`/`pnpm run` classify as Supported — its rewrite matches the
  // original flag-first text and never fires, so a Supported verdict would
  // advertise savings `rtk discover`/`rtk session` can never deliver. These
  // must classify exactly as on develop: Unsupported(pnpm).
  for (const std::string_view cmd : {
           "pnpm -r lint",
           "pnpm -r exec eslint .",
           "pnpm --filter @app exec vitest run",
           "pnpm -F web exec playwright test",
           "pnpm -r exec tsc --noEmit",
           "pnpm -w exec next build",
       }) {
    const Classification result = classify_command(cmd);
    EXPECT_NE(result.unsupported(), nullptr)
        << fmt::format("{} must stay Unsupported (rewrite can't fire), got: ", cmd)
        << debug(result);
  }
}

TEST(registry, test_classify_pnpm_flag_first_install_still_supported) {
  // The gate keeps everything the PR claims: flag-first forms that route to
  // the `rtk pnpm` rule stay Supported.
  for (const std::string_view cmd : {
           "pnpm -r install",
           "pnpm --filter @app list",
           "pnpm -w install",
           "pnpm -r outdated",
       }) {
    EXPECT_TRUE(classify_is_supported_with(cmd, "rtk pnpm"))
        << fmt::format("{} must classify as rtk pnpm, got: ", cmd)
        << debug(classify_command(cmd));
  }
}

TEST(registry, test_rewrite_pnpm_extra_whitespace) {
  // Extra spaces before the global flag must not skip the strip
  // (`PNPM_GLOBAL_OPT` is `^`-anchored, so the slice is trimmed first).
  EXPECT_TRUE(rewrites_to("pnpm  -r  install", "rtk pnpm -r  install"));
}

TEST(registry, test_pnpm_tab_separator_no_classify_rewrite_divergence) {
  // A non-space separator must NOT be stripped: the rewrite's
  // `strip_word_prefix` only accepts an ASCII space, so classify has to
  // agree and stay Unsupported. If the strip tolerated `\t` (or any other
  // whitespace), classify would say Supported(rtk pnpm) while rewrite
  // returned None — the exact classify/rewrite divergence #3275 closes.
  const std::string_view cmd = "pnpm\t-r install";
  EXPECT_NE(classify_command(cmd).unsupported(), nullptr)
      << "tab-separated pnpm must stay Unsupported, got: " << debug(classify_command(cmd));
  EXPECT_TRUE(rewrites_to(cmd, std::nullopt));
}

TEST(registry, test_rewrite_cargo_test) {
  EXPECT_TRUE(rewrites_to("cargo test", "rtk cargo test"));
}

TEST(registry, test_classify_ctest) {
  EXPECT_EQ(classify_command("ctest -R smoke --output-on-failure"),
            supported_with("rtk ctest", "Tests", 80.0, RtkStatus::Existing));
}

TEST(registry, test_rewrite_ctest) {
  EXPECT_TRUE(
      rewrites_to("ctest -R smoke --output-on-failure", "rtk ctest -R smoke --output-on-failure"));
}

TEST(registry, test_rewrite_dotnet_subcommands) {
  for (const std::string_view sub : {"build", "restore"}) {
    EXPECT_TRUE(rewrites_to(fmt::format("dotnet {}", sub), fmt::format("rtk dotnet {}", sub)))
        << fmt::format("dotnet {} should rewrite", sub);
  }
  // Trailing args are preserved (the \b stops at the subcommand).
  EXPECT_TRUE(rewrites_to("dotnet restore --force", "rtk dotnet restore --force"));
  // `rtk dotnet test` and `rtk dotnet format` change what the native
  // command does (#4603, #4602), so they are not routed until fixed.
  EXPECT_TRUE(rewrites_to("dotnet test", std::nullopt));
  EXPECT_TRUE(rewrites_to("dotnet format", std::nullopt));
  // Subcommands without a proxy must NOT be rewritten.
  EXPECT_TRUE(rewrites_to("dotnet publish", std::nullopt));
  EXPECT_TRUE(rewrites_to("dotnet run", std::nullopt));
  // Word boundary guards against false prefixes.
  EXPECT_TRUE(rewrites_to("dotnet builder", std::nullopt));
}

TEST(registry, test_rewrite_compound_and) {
  EXPECT_TRUE(rewrites_to("git add . && cargo test", "rtk git add . && rtk cargo test"));
}

TEST(registry, test_rewrite_compound_three_segments) {
  EXPECT_TRUE(rewrites_to("cargo fmt --all && cargo clippy --all-targets && cargo test",
                          "rtk cargo fmt --all && rtk cargo clippy --all-targets && rtk cargo "
                          "test"));
}

TEST(registry, test_rewrite_already_rtk) {
  EXPECT_TRUE(rewrites_to("rtk git status", "rtk git status"));
}

TEST(registry, test_rewrite_background_single_amp) {
  EXPECT_TRUE(rewrites_to("cargo test & git status", "rtk cargo test & rtk git status"));
}

TEST(registry, test_rewrite_background_unsupported_right) {
  EXPECT_TRUE(rewrites_to("cargo test & htop", "rtk cargo test & htop"));
}

TEST(registry, test_rewrite_background_does_not_affect_double_amp) {
  // `&&` must still work after adding `&` support
  EXPECT_TRUE(rewrites_to("cargo test && git status", "rtk cargo test && rtk git status"));
}

TEST(registry, test_rewrite_unsupported_returns_none) {
  EXPECT_TRUE(rewrites_to("htop", std::nullopt));
}

TEST(registry, test_rewrite_ignored_cd) {
  EXPECT_TRUE(rewrites_to("cd /tmp", std::nullopt));
}

TEST(registry, test_rewrite_toml_orphan_jj) {
  EXPECT_TRUE(rewrites_to("jj log", "rtk jj log"));
  // #5132: diff-bearing `jj log` flags bypass the 30-line cap and stay unrewritten.
  for (const std::string_view cmd : {
           "jj log -p -r 'all()'",
           "jj log -s -r 'all()'",
           "jj log --stat -r 'all()'",
           "jj log --summary -r 'all()'",
           "jj log --git",
           "jj log --patch",
       }) {
    EXPECT_TRUE(rewrites_to(cmd, std::nullopt)) << rtk::str::debug(cmd);
  }
}

TEST(registry, test_rewrite_toml_orphan_jq) {
  EXPECT_TRUE(rewrites_to("jq .", "rtk jq ."));
}

TEST(registry, test_rewrite_toml_orphan_just) {
  EXPECT_TRUE(rewrites_to("just build", "rtk just build"));
}

TEST(registry, test_rewrite_toml_absolute_path) {
  EXPECT_TRUE(rewrites_to("/usr/bin/jj log", "rtk /usr/bin/jj log"));
}

TEST(registry, test_rewrite_toml_redirect_suffix_preserved) {
  EXPECT_TRUE(rewrites_to("jj log 2>&1", "rtk jj log 2>&1"));
}

TEST(registry, test_rewrite_toml_pipe_rewrites_only_safe_final) {
  EXPECT_TRUE(rewrites_to("jj log | grep change", "jj log | rtk grep change"));
}

TEST(registry, test_rewrite_toml_compound) {
  EXPECT_TRUE(rewrites_to("jj log && jq .", "rtk jj log && rtk jq ."));
  // #5132: the jj filter covers log only, so `jj diff` is left as is.
  EXPECT_TRUE(rewrites_to("jj diff && jq .", "jj diff && rtk jq ."));
}

TEST(registry, test_rewrite_toml_env_prefix) {
  EXPECT_TRUE(rewrites_to("FOO=bar jj log", "FOO=bar rtk jj log"));
}

TEST(registry, test_rewrite_toml_respects_exclude) {
  const std::vector<std::string> excluded = {"jj"};
  EXPECT_TRUE(rewrites_to("jj log", std::nullopt, excluded));
}

TEST(registry, test_rewrite_toml_exclude_matches_absolute_path) {
  const std::vector<std::string> excluded = {"jj"};
  EXPECT_TRUE(rewrites_to("/usr/bin/jj log", std::nullopt, excluded));
}

TEST(registry, test_rewrite_toml_unknown_command_still_none) {
  EXPECT_TRUE(rewrites_to("frobnicate xyz", std::nullopt));
}

TEST(registry, test_rewrite_with_env_prefix) {
  EXPECT_TRUE(rewrites_to("GIT_SSH_COMMAND=ssh git push", "GIT_SSH_COMMAND=ssh rtk git push"));
}

TEST(registry, test_rewrite_tsc) {
  const std::vector<std::string_view> commands = {
      "npm exec tsc",   "npm rum tsc",  "npm run tsc",         "npm run-script tsc",
      "npm urn tsc",    "npm x tsc",    "pnpm dlx tsc",        "pnpm exec tsc",
      "pnpm run tsc",   "pnpm run-script tsc", "npm tsc",      "npx tsc",
      "pnpm tsc",       "pnpx tsc",     "tsc",
  };
  for (const std::string_view command : commands) {
    EXPECT_TRUE(rewrites_to(fmt::format("{} --noEmit", command), "rtk tsc --noEmit"))
        << fmt::format("Failed for command: {}", command);
  }
}

TEST(registry, test_rewrite_cat_file) {
  EXPECT_TRUE(rewrites_to("cat src/main.rs", "rtk read src/main.rs"));
}

TEST(registry, test_rewrite_cat_with_incompatible_flags_skipped) {
  // cat flags with different semantics than rtk read — skip rewrite
  EXPECT_TRUE(rewrites_to("cat -A file.cpp", std::nullopt));
  EXPECT_TRUE(rewrites_to("cat -v file.txt", std::nullopt));
  EXPECT_TRUE(rewrites_to("cat -e file.txt", std::nullopt));
  EXPECT_TRUE(rewrites_to("cat -t file.txt", std::nullopt));
  EXPECT_TRUE(rewrites_to("cat -s file.txt", std::nullopt));
  EXPECT_TRUE(rewrites_to("cat --show-all file.txt", std::nullopt));
}

TEST(registry, test_rewrite_cat_with_compatible_flags) {
  // cat -n (line numbers) maps to rtk read -n — allow rewrite
  EXPECT_TRUE(rewrites_to("cat -n file.txt", "rtk read -n file.txt"));
}

TEST(registry, test_rewrite_rg_pattern) {
  EXPECT_TRUE(rewrites_to("rg \"fn main\"", "rtk rg \"fn main\""));
}

/// `;;`, `;&` and `;;&` terminate a `case` arm. The rewrite rebuilds the
/// text around each operator it splits on, so a terminator that lexes as
/// two operators comes back as `; ;` — which bash rejects — or as `; &`,
/// which runs the arm in the background instead of falling through.
TEST(registry, test_case_terminators_survive_a_rewrite) {
  const std::vector<std::pair<std::string_view, std::string_view>> cases = {
      {"ls /tmp; case x in a) echo 1;; *) echo 2;; esac",
       "rtk ls /tmp; case x in a) echo 1;; *) echo 2;; esac"},
      {"ls /tmp; case x in a) echo 1;& *) echo 2;; esac",
       "rtk ls /tmp; case x in a) echo 1;& *) echo 2;; esac"},
      {"ls /tmp; case x in a) echo 1;;& *) echo 2;; esac",
       "rtk ls /tmp; case x in a) echo 1;;& *) echo 2;; esac"},
  };
  for (const auto& [cmd, expected] : cases) {
    EXPECT_TRUE(rewrites_to(cmd, expected))
        << fmt::format("case terminator was not preserved: {}", cmd);
  }
}

/// A `case` reached through a block keyword is the shape this was reported
/// from, and it is not the shape above: there the rewritable command comes
/// first and the `case` trails it, here the `case` is passed over on the
/// way to the command. Both have to keep their terminators, so both are
/// pinned, and `while`/`until` are here because they broke the same way.
TEST(registry, test_case_terminators_survive_inside_a_block) {
  const std::vector<std::pair<std::string_view, std::string_view>> cases = {
      {"for f in a.mjs b.test.mjs; do case \"$f\" in *.test.mjs) continue;; esac; grep -q x "
       "README.md || echo miss; done",
       "for f in a.mjs b.test.mjs; do case \"$f\" in *.test.mjs) continue;; esac; rtk grep -q x "
       "README.md || echo miss; done"},
      {"case x in x) echo A;; esac; ls /tmp", "case x in x) echo A;; esac; rtk ls /tmp"},
      {"if true; then case x in x) echo a;; esac; ls /tmp; fi",
       "if true; then case x in x) echo a;; esac; rtk ls /tmp; fi"},
      {"while read -r l; do case \"$l\" in a) continue;; esac; ls /tmp; done",
       "while read -r l; do case \"$l\" in a) continue;; esac; rtk ls /tmp; done"},
      {"until false; do case x in a) break;; esac; ls /tmp; done",
       "until false; do case x in a) break;; esac; rtk ls /tmp; done"},
      // A function body is a block too, and `f()` is the one place a
      // `()` pair defines rather than groups.
      {"f() { case x in x) echo a;; esac; }; f; ls /tmp",
       "f() { case x in x) echo a;; esac; }; f; rtk ls /tmp"},
      {"f () { case x in x) echo a;; esac; }; f; ls /tmp",
       "f () { case x in x) echo a;; esac; }; f; rtk ls /tmp"},
  };
  for (const auto& [cmd, expected] : cases) {
    EXPECT_TRUE(rewrites_to(cmd, expected))
        << fmt::format("case terminator was not preserved: {}", cmd);
  }
}

TEST(registry, test_case_terminators_lex_as_one_operator) {
  {
    const std::vector<std::pair<std::string_view, std::string_view>> cases = {
        {";;", ";;"}, {";&", ";&"}, {";;&", ";;&"}, {";", ";"}};
    for (const auto& [input, expected] : cases) {
      const std::vector<ParsedToken> tokens = rtk::discover::lexer::tokenize(input);
      ASSERT_EQ(tokens.size(), 1u) << fmt::format("{} should lex as one token", input);
      EXPECT_EQ(tokens[0].kind, TokenKind::Operator);
      EXPECT_EQ(tokens[0].value, expected);
      EXPECT_EQ(tokens[0].offset, 0u);
    }
  }

  // No gap before `esac` does not glue it into the operator: bash reads
  // `;;esac` as two words, and so must the lexer, or the terminator
  // swallows the keyword that closes the statement.
  {
    const std::vector<ParsedToken> tokens = rtk::discover::lexer::tokenize(";;esac");
    ASSERT_EQ(tokens.size(), 2u) << ";;esac should lex as two tokens";
    EXPECT_EQ(tokens[0].kind, TokenKind::Operator);
    EXPECT_EQ(tokens[0].value, ";;");
    EXPECT_EQ(tokens[1].kind, TokenKind::Arg);
    EXPECT_EQ(tokens[1].value, "esac");
    EXPECT_EQ(tokens[1].offset, 2u);
  }

  // A separator followed by a real background operator is still two
  // tokens, since the `&` is not glued to the `;`.
  {
    const std::vector<ParsedToken> tokens = rtk::discover::lexer::tokenize("a ; & b");
    size_t count = 0;
    for (const ParsedToken& t : tokens) {
      if (t.kind == TokenKind::Operator || t.kind == TokenKind::Shellism) ++count;
    }
    EXPECT_EQ(count, 2u);
  }
}

TEST(registry, test_subcommand_rules_require_token_boundaries) {
  // The pnpm case is covered separately. The sbt rule is included here
  // because it is already boundary-safe and guards the full issue family
  // against future regressions.
  const std::vector<std::string_view> false_positives = {
      "git branchless status",
      "gh prs",
      "glab mrs",
      "cargo builder",
      "prettierish",
      "next builder",
      "playwrighting",
      "prismax",
      "docker psql",
      "kubectl getall",
      "oc status-check",
      "ruff checker",
      "sqlfluff linting",
      "pip installer",
      "uv pip installer",
      "go vetting",
      "sbt tester",
      "rake tester",
      "rails tester",
      "pio runner",
      "quarto renderer",
      "shopify themepark",
      "terraform planner",
      "trunk builder",
  };

  for (const std::string_view command : false_positives) {
    EXPECT_NE(classify_command(command).unsupported(), nullptr)
        << fmt::format("{} must not classify as a supported command", command);
    EXPECT_TRUE(rewrites_to(command, std::nullopt))
        << fmt::format("{} must not be rewritten", command);
  }

  const std::vector<std::pair<std::string_view, std::string_view>> valid_commands = {
      {"git branch status", "rtk git"},
      {"gh pr list", "rtk gh"},
      {"glab mr list", "rtk glab"},
      {"cargo build --release", "rtk cargo"},
      {"prettier --check .", "rtk prettier"},
      {"next build --turbo", "rtk next"},
      {"playwright test", "rtk playwright"},
      {"prisma migrate status", "rtk prisma"},
      {"docker ps", "rtk docker"},
      {"kubectl get pods", "rtk kubectl"},
      {"oc status", "rtk oc"},
      {"ruff check .", "rtk ruff"},
      {"sqlfluff lint .", "rtk sqlfluff"},
      {"pip install flask", "rtk pip"},
      {"uv pip install flask", "rtk uv"},
      {"go test ./...", "rtk go"},
      {"sbt test", "rtk sbt"},
      {"rake test", "rtk rake"},
      {"rake test:unit", "rtk rake"},
      {"rails test:system", "rtk rake"},
      {"bundle exec rake test:models", "rtk rake"},
      {"bin/rails test:integration", "rtk rake"},
      {"pio run", "rtk pio"},
      {"quarto render docs", "rtk quarto"},
      {"shopify theme push", "rtk shopify"},
      {"terraform plan", "rtk terraform"},
      {"trunk build", "rtk trunk"},
  };

  for (const auto& [command, expected_rtk_command] : valid_commands) {
    const Classification result = classify_command(command);
    const Classification::Supported* supported = result.supported();
    if (supported == nullptr) {
      rtk::panic(fmt::format("{} classified as {}", command, debug(result)));
    }
    EXPECT_EQ(supported->rtk_equivalent, expected_rtk_command) << command;
  }
}

/// Only `nix search` is filtered: build, shell and eval output (builder logs,
/// inner commands, error locations) must reach the agent as nix printed it.
TEST(registry, test_rewrite_nix_search_only) {
  for (const std::string_view command : {
           "nix --offline search nixpkgs jq",
           "nix -L search nixpkgs jq",
           "nix search nixpkgs jq",
       }) {
    EXPECT_TRUE(rewrites_to(command, fmt::format("rtk {}", command))) << command;
  }
  for (const std::string_view command : {
           "nix build nixpkgs#hello",
           "nix eval --expr 1",
           "nix flake show",
           "nix searchx",
           "nix -- search nixpkgs jq",
           "nix shell nixpkgs#cargo -c cargo build",
       }) {
    EXPECT_TRUE(rewrites_to(command, std::nullopt))
        << fmt::format("{} must not be rewritten", command);
  }
}

TEST(registry, test_rewrite_playwright) {
  const std::vector<std::string_view> commands = {
      "npm exec playwright",   "npm rum playwright",  "npm run playwright",
      "npm run-script playwright", "npm urn playwright", "npm x playwright",
      "pnpm dlx playwright",   "pnpm exec playwright", "pnpm run playwright",
      "pnpm run-script playwright", "npm playwright",  "npx playwright",
      "pnpm playwright",       "pnpx playwright",      "playwright",
  };
  for (const std::string_view command : commands) {
    EXPECT_TRUE(rewrites_to(fmt::format("{} test", command), "rtk playwright test"))
        << fmt::format("Failed for command: {}", command);
  }
}

TEST(registry, test_rewrite_next_build) {
  const std::vector<std::string_view> commands = {
      "npm exec next build", "npm rum next build",  "npm run next build",
      "npm run-script next build", "npm urn next build", "npm x next build",
      "pnpm dlx next build", "pnpm exec next build", "pnpm run next build",
      "pnpm run-script next build", "npm next build", "npx next build",
      "pnpm next build",     "pnpx next build",     "next build",
  };
  for (const std::string_view command : commands) {
    EXPECT_TRUE(rewrites_to(fmt::format("{} --turbo", command), "rtk next --turbo"))
        << fmt::format("Failed for command: {}", command);
  }
}

TEST(registry, test_rewrite_pipe_final_safe_stage_only) {
  EXPECT_TRUE(rewrites_to("git log -10 | grep feat", "git log -10 | rtk grep feat"));
}

TEST(registry, test_rewrite_find_pipe_skipped) {
  // find in a pipe should NOT be rewritten — rtk find output format
  // is incompatible with pipe consumers like xargs (#439)
  EXPECT_TRUE(rewrites_to("find . -name '*.rs' | xargs grep 'fn run'", std::nullopt));
}

TEST(registry, test_rewrite_find_pipe_wc_stays_raw) {
  EXPECT_TRUE(rewrites_to("find src -type f | wc -l", std::nullopt));
}

TEST(registry, test_rewrite_multi_pipe_with_wc_final_stays_raw) {
  EXPECT_TRUE(rewrites_to("git log | grep feat | wc -l", std::nullopt));
}

TEST(registry, test_rewrite_pipe_unsafe_final_stage_stays_raw) {
  EXPECT_TRUE(rewrites_to("find . | xargs grep TODO", std::nullopt));
  EXPECT_TRUE(rewrites_to("printf 'src/main.rs\\n' | grep -f /dev/null src/main.rs", std::nullopt));
  EXPECT_TRUE(rewrites_to("printf 'src/main.rs\\n' | rg --file=/dev/null src/main.rs", std::nullopt));
}

TEST(registry, test_rewrite_malformed_pipeline_stays_raw) {
  EXPECT_TRUE(rewrites_to("| grep FAILED", std::nullopt));
  EXPECT_TRUE(rewrites_to("cargo test |", std::nullopt));
  EXPECT_TRUE(rewrites_to("cargo test | | grep FAILED", std::nullopt));
}

// --- Safe pipe consumers: producer rewrite ---

TEST(registry, test_rewrite_pipe_safe_consumers_producer_rewritten) {
  EXPECT_TRUE(rewrites_to("git log | tail -5", "rtk git log | tail -5"));
  EXPECT_TRUE(rewrites_to("cargo test | tail -50", "rtk cargo test | tail -50"));
  EXPECT_TRUE(rewrites_to("git diff | cat", "rtk git diff | cat"));
  EXPECT_TRUE(rewrites_to("RUST_BACKTRACE=1 cargo test 2>&1 | tail -50",
                          "RUST_BACKTRACE=1 rtk cargo test 2>&1 | tail -50"));
}

TEST(registry, test_rewrite_git_ls_tree_folds_only_where_nothing_reads_its_lines) {
  const std::vector<std::pair<std::string_view, std::optional<std::string_view>>> cases = {
      {"git ls-tree -r --name-only HEAD", "rtk git ls-tree -r --name-only HEAD"},
      {"git ls-tree HEAD | head -3", "rtk git ls-tree HEAD | head -3"},
      {"git ls-tree -r -z --name-only HEAD | cat", "rtk git ls-tree -r -z --name-only HEAD | cat"},
      {"git ls-tree -r --name-only HEAD | head -5", std::nullopt},
      {"git ls-tree -r --name-only HEAD | cat", std::nullopt},
      {"git ls-tree --name-status HEAD | tail -2", std::nullopt},
      {"git -C src ls-tree -r --name-only HEAD | head -5", std::nullopt},
      {"yadm -C src ls-tree -r --name-only HEAD | head -5", std::nullopt},
      {"yadm -c core.quotePath=false ls-tree -r --name-only HEAD | cat", std::nullopt},
      {"git  -C src ls-tree -r -z --name-only HEAD | head -5",
       "rtk git -C src ls-tree -r -z --name-only HEAD | head -5"},
      {"git  -C src ls-tree -r --name-only HEAD | head -5", std::nullopt},
      {"git  -c core.quotePath=false ls-tree -r --name-only HEAD | cat", std::nullopt},
      {"git show --name-only HEAD | head -5", "rtk git show --name-only HEAD | head -5"},
      {"git diff --name-status HEAD~3 | cat", "rtk git diff --name-status HEAD~3 | cat"},
      {"git\tls-tree -r --name-only HEAD | cat", std::nullopt},
      {"git ls-tree -r --name-only HEAD | while read f; do echo \"$f\"; done", std::nullopt},
  };
  for (const auto& [cmd, expected] : cases) {
    EXPECT_TRUE(rewrites_to(cmd, expected)) << cmd;
  }
}

TEST(registry, test_rewrite_git_ls_tree_globals_preserve_pipeline_lines) {
  for (const std::string_view globals : {
           "-c core.quotePath=false",
           "-C src",
           "--git-dir=.git",
           "--git-dir .git",
           "--work-tree=.",
           "--work-tree .",
           "--no-pager",
           "--no-optional-locks",
           "--bare",
           "--literal-pathspecs",
           "--no-pager -c core.quotePath=false",
       }) {
    for (const std::string_view format : {"--name-only", "--name-status"}) {
      const std::string cmd = fmt::format("git {} ls-tree -r {} HEAD", globals, format);
      EXPECT_TRUE(rewrites_to(cmd, fmt::format("rtk {}", cmd))) << cmd;
      for (const std::string_view consumer : {"head -5", "tail -2", "cat"}) {
        const std::string piped = fmt::format("{} | {}", cmd, consumer);
        EXPECT_TRUE(rewrites_to(piped, std::nullopt)) << piped;
        const std::string raw =
            fmt::format("git {} ls-tree -r -z {} HEAD | {}", globals, format, consumer);
        EXPECT_TRUE(rewrites_to(raw, fmt::format("rtk {}", raw))) << raw;
      }
    }
  }
}

TEST(registry, test_git_ls_tree_declares_measured_savings) {
  const auto [status, savings] = status_and_savings("git ls-tree -r --name-only HEAD");
  EXPECT_EQ(status, RtkStatus::Existing);
  EXPECT_EQ(savings, 37.0);
}

TEST(registry, test_rewrite_multi_pipe_all_safe_consumers) {
  EXPECT_TRUE(rewrites_to("git log | head -20 | tail -5", "rtk git log | head -20 | tail -5"));
}

TEST(registry, test_rewrite_pipe_safe_consumer_with_next_clause) {
  EXPECT_TRUE(
      rewrites_to("git log | tail -5 && git status", "rtk git log | tail -5 && rtk git status"));
}

TEST(registry, test_rewrite_pipe_mixed_consumers_stay_raw) {
  EXPECT_TRUE(rewrites_to("git log | head | wc -l", std::nullopt));
  EXPECT_TRUE(rewrites_to("git log | tail | xargs echo", std::nullopt));
  EXPECT_TRUE(rewrites_to("git log | grep feat | wc -l", std::nullopt));
}

TEST(registry, test_rewrite_pipe_producer_no_rule_or_excluded_stays_raw) {
  EXPECT_TRUE(rewrites_to("unknowncmd | tail -5", std::nullopt));
  EXPECT_TRUE(rewrites_to("git log | tail -5", std::nullopt, {"git log"}));
  EXPECT_TRUE(rewrites_to("rtk git log | tail -5", std::nullopt));
}

TEST(registry, test_rewrite_pipe_consumer_decorations_stay_raw) {
  EXPECT_TRUE(rewrites_to("git log | FOO=1 tail -5", std::nullopt));
  EXPECT_TRUE(rewrites_to("git log | /usr/bin/tail -5", std::nullopt));
  EXPECT_TRUE(rewrites_to("git log |& tail -5", std::nullopt));
}

TEST(registry, test_rewrite_pipe_consumer_fd_dup_redirect_rewritten) {
  EXPECT_TRUE(rewrites_to("git log | tail -5 2>&1", "rtk git log | tail -5 2>&1"));
  EXPECT_TRUE(rewrites_to("git log | tail -5 2>/dev/null", "rtk git log | tail -5 2>/dev/null"));
}

TEST(registry, test_rewrite_pipe_consumer_redirect_stays_raw) {
  EXPECT_TRUE(rewrites_to("git log | tail -5 > out.txt", std::nullopt));
  EXPECT_TRUE(rewrites_to("git log | cat > file.txt", std::nullopt));
}

TEST(registry, test_rewrite_pipe_read_producer_stays_raw) {
  EXPECT_TRUE(rewrites_to("head -20 file.txt | tail -5", std::nullopt));
  EXPECT_TRUE(rewrites_to("cat file.txt | tail -5", std::nullopt));
  EXPECT_TRUE(rewrites_to("tail -20 file.txt | head -5", std::nullopt));
}

/// Every shell spelling of a consumer's unsafe flag must keep the producer raw.
/// Driven off `SAFE_PIPE_CONSUMERS` so a consumer added later is covered on arrival:
/// `getopt_long` accepts any unambiguous prefix of a long option, and the shell strips
/// quotes and backslashes before the flag ever reaches the consumer.
TEST(registry, test_unsafe_consumer_flag_spellings_stay_raw) {
  for (const detail::SafePipeConsumer& consumer : detail::SAFE_PIPE_CONSUMERS) {
    for (const std::string_view flag : consumer.unsafe_flags) {
      const std::optional<std::string_view> name = rtk::str::strip_prefix(flag, "--");
      ASSERT_TRUE(name.has_value()) << "unsafe_flags entries are long options";
      for (size_t len = 1; len <= name->size(); ++len) {
        const std::string_view abbrev = name->substr(0, len);
        for (const std::string_view spelling : {
                 fmt::format("--{}", abbrev),
                 fmt::format("\"--{}\"", abbrev),
                 fmt::format("'--{}'", abbrev),
                 fmt::format("\\-\\-{}", abbrev),
                 fmt::format("--{}=x", abbrev),
             }) {
          assert_consumer_flag_blocks_rewrite(consumer.name, spelling);
        }
      }
    }

    for (const char32_t ch : consumer.unsafe_flag_chars) {
      for (const std::string_view spelling : {
               fmt::format("-{}", rtk::str::from_char(ch)),
               fmt::format("\"-{}\"", rtk::str::from_char(ch)),
               fmt::format("'-{}'", rtk::str::from_char(ch)),
               fmt::format("\\-{}", rtk::str::from_char(ch)),
               fmt::format("-{}q", rtk::str::from_char(ch)),
               fmt::format("-q{}", rtk::str::from_char(ch)),
               fmt::format("-{}n20", rtk::str::from_char(ch)),
           }) {
        assert_consumer_flag_blocks_rewrite(consumer.name, spelling);
      }
    }
  }
}

/// Guards the test above against passing vacuously if the consumer table empties.
TEST(registry, test_safe_consumer_spellings_still_rewrite) {
  for (const std::string_view cmd : {
           "git log | cat",
           "git log | head -20",
           "git log | tail -20",
           "git log | tail -n 20",
       }) {
    EXPECT_TRUE(rewrite_command_no_prefixes(cmd, {}).has_value())
        << fmt::format("{} should rewrite", cmd);
  }
}

TEST(registry, test_rewrite_pipe_following_tail_stays_raw) {
  for (const std::string_view cmd : {
           "git log | tail -f",
           "git log | tail -F",
           "git log | tail --follow",
           "git log | tail --follow=name",
           "git log | tail --foll",
           "git log | tail --f",
           "git log | tail -fn20",
           "git log | tail \"-f\"",
           "git log | tail \\-f",
       }) {
    EXPECT_TRUE(rewrites_to(cmd, std::nullopt)) << cmd;
  }
  EXPECT_TRUE(rewrites_to("git log | tail -n 20", "rtk git log | tail -n 20"));
}

TEST(registry, test_rewrite_pipe_producer_unsafe_rules_stay_raw) {
  EXPECT_TRUE(rewrites_to("ping 127.0.0.1 | head -5", std::nullopt));
  EXPECT_TRUE(rewrites_to("vitest | head", std::nullopt));
  EXPECT_TRUE(rewrites_to("npm run dev | head -5", std::nullopt));
  EXPECT_TRUE(rewrites_to("docker logs app | tail -20", std::nullopt));
}

TEST(registry, test_rewrite_pipe_producer_pattern_file_stays_raw) {
  EXPECT_TRUE(rewrites_to("grep -f patterns.txt input.txt | cat", std::nullopt));
  EXPECT_TRUE(rewrites_to("rg --file=patterns.txt input.txt | cat", std::nullopt));
  EXPECT_TRUE(rewrites_to("grep foo src/main.rs | head -5", "rtk grep foo src/main.rs | head -5"));
}

TEST(registry, test_rewrite_pipe_producer_file_list_stays_raw) {
  // A folded list keeps its prefix in the first line, which `tail` drops.
  for (const std::string_view cmd : {
           "grep -rl foo src | tail -3",
           "grep -rL foo . | head -5",
           "rg -l foo | tail",
           "rg --files src | cat",
       }) {
    EXPECT_TRUE(rewrites_to(cmd, std::nullopt)) << cmd;
  }
  // `-c` with `-l` is not folded, and `-e -l` makes `-l` the pattern.
  EXPECT_TRUE(rewrites_to("grep -rlc foo src | tail -3", "rtk grep -rlc foo src | tail -3"));
  EXPECT_TRUE(rewrites_to("grep -e -l src | tail -3", "rtk grep -e -l src | tail -3"));
}

TEST(registry, test_rewrite_pipe_producer_batch_rules_rewritten) {
  EXPECT_TRUE(rewrites_to("pytest | tail -20", "rtk pytest | tail -20"));
  EXPECT_TRUE(rewrites_to("terraform plan | head -40", "rtk terraform plan | head -40"));
}

TEST(registry, test_rewrite_pipe_final_grep_beats_producer_path) {
  EXPECT_TRUE(rewrites_to("git log | grep feat", "git log | rtk grep feat"));
}

TEST(registry, test_rewrite_find_no_pipe_still_rewritten) {
  // find WITHOUT a pipe should still be rewritten
  EXPECT_TRUE(rewrites_to("find . -name '*.rs'", "rtk find . -name '*.rs'"));
}

TEST(registry, test_rewrite_heredoc_returns_none) {
  EXPECT_TRUE(rewrites_to("cat <<'EOF'\nfoo\nEOF", std::nullopt));
}

TEST(registry, test_rewrite_empty_returns_none) {
  EXPECT_TRUE(rewrites_to("", std::nullopt));
  EXPECT_TRUE(rewrites_to("   ", std::nullopt));
}

TEST(registry, test_rewrite_mixed_compound_partial) {
  // First segment already RTK, second gets rewritten
  EXPECT_TRUE(rewrites_to("rtk git add . && cargo test", "rtk git add . && rtk cargo test"));
}

// --- #345: RTK_DISABLED ---

TEST(registry, test_rewrite_rtk_disabled_curl) {
  EXPECT_TRUE(rewrites_to("RTK_DISABLED=1 curl https://example.com", std::nullopt));
}

TEST(registry, test_rewrite_rtk_disabled_git_status) {
  EXPECT_TRUE(rewrites_to("RTK_DISABLED=1 git status", std::nullopt));
}

TEST(registry, test_rewrite_rtk_disabled_multi_env) {
  EXPECT_TRUE(rewrites_to("FOO=1 RTK_DISABLED=1 git status", std::nullopt));
}

TEST(registry, test_rewrite_rtk_disabled_warns_on_stderr) {
  EXPECT_TRUE(rewrites_to("RTK_DISABLED=1 git status", std::nullopt));
}

TEST(registry, test_rewrite_rtk_disabled_subprocess_warns) {
  if (!rtk::core::test_isolation::rtk_binary_is_built()) {
    return;
  }

  rtk::Command command = rtk::core::test_isolation::rtk_command();
  command.args({"rewrite", "RTK_DISABLED=1 git status"});
  const rtk::Output output = command.output().expect("Failed to run rtk");

  EXPECT_FALSE(output.status.success()) << "Should exit non-zero (no rewrite)";
  const std::string stderr_ = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, "RTK_DISABLED=1 detected"))
      << "Should warn on stderr, got: " << stderr_;
}

/// The appending spelling disables like the plain one: the command is left alone.
TEST(registry, test_rewrite_rtk_disabled_append_assignment_skips) {
  EXPECT_TRUE(rewrites_to("RTK_DISABLED+=1 git status", std::nullopt));
}

/// An assignment that is a statement of its own, with nothing after it to skip, only sets a
/// shell variable: the command behind the `;` or `&&` is rewritten as usual. So is a command
/// behind a quoted value that only mentions the variable.
TEST(registry, test_rewrite_rtk_disabled_statement_is_not_a_prefix) {
  const std::vector<std::pair<std::string_view, std::string_view>> cases = {
      {"FOO=1 RTK_DISABLED=1; git status", "FOO=1 RTK_DISABLED=1; rtk git status"},
      {"MSG='use RTK_DISABLED=1' git status", "MSG='use RTK_DISABLED=1' rtk git status"},
      {"MSG='use RTK_DISABLED=1'; git status", "MSG='use RTK_DISABLED=1'; rtk git status"},
      {"RTK_DISABLED=1 && git status", "RTK_DISABLED=1 && rtk git status"},
      {"RTK_DISABLED=1; git status", "RTK_DISABLED=1; rtk git status"},
  };
  for (const auto& [cmd, rewritten] : cases) {
    EXPECT_TRUE(rewrites_to(cmd, rewritten)) << cmd;
  }
  EXPECT_TRUE(rewrites_to("RTK_DISABLED=1", std::nullopt));
}

/// `rtk rewrite` warns an agent that a command was skipped, so it stays silent when no
/// command followed the assignment, and when the variable is only mentioned in a quoted value
/// (a commit message). What it prints is pinned in process, by the rewrite tests.
TEST(registry, test_rewrite_rtk_disabled_statement_does_not_warn) {
  if (!rtk::core::test_isolation::rtk_binary_is_built()) {
    return;
  }

  for (const std::string_view cmd : {
           "FOO=1 RTK_DISABLED=1; git status",
           "MSG='use RTK_DISABLED=1' git status",
           "MSG='use RTK_DISABLED=1'; git status",
           "RTK_DISABLED=1",
           "RTK_DISABLED=1 && git status",
           "RTK_DISABLED=1; git status",
       }) {
    rtk::Command command = rtk::core::test_isolation::rtk_command();
    command.args({"rewrite", std::string(cmd)});
    const rtk::Output output = command.output().expect("Failed to run rtk");
    const std::string stderr_ = rtk::str::from_utf8_lossy(output.stderr_);
    EXPECT_FALSE(rtk::str::contains(stderr_, "RTK_DISABLED=1 detected"))
        << fmt::format("no warning for {}, got: {}", rtk::str::debug(cmd), stderr_);
  }
}

TEST(registry, test_rewrite_non_rtk_disabled_env_still_rewrites) {
  EXPECT_TRUE(rewrites_to("SOME_VAR=1 git status", "SOME_VAR=1 rtk git status"));
}

TEST(registry, test_rewrite_env_quoted_value_with_spaces) {
  EXPECT_TRUE(rewrites_to(R"(GIT_SSH_COMMAND="ssh -o StrictHostKeyChecking=no" git push)",
                          R"(GIT_SSH_COMMAND="ssh -o StrictHostKeyChecking=no" rtk git push)"));
}

TEST(registry, test_rewrite_env_single_quoted_value_with_spaces) {
  EXPECT_TRUE(rewrites_to("EDITOR='vim -u NONE' git commit", "EDITOR='vim -u NONE' rtk git commit"));
}

TEST(registry, test_rewrite_env_quoted_plus_unquoted) {
  EXPECT_TRUE(rewrites_to(R"(FOO="bar baz" BAR=1 git status)", R"(FOO="bar baz" BAR=1 rtk git status)"));
}

TEST(registry, test_rewrite_env_concatenated_quoted_and_unquoted_value) {
  EXPECT_TRUE(rewrites_to("FOO='bar baz'qux git status", "FOO='bar baz'qux rtk git status"));
}

TEST(registry, test_rewrite_env_escaped_quotes_in_value) {
  EXPECT_TRUE(rewrites_to(R"(FOO="he said \"hello\"" git status)",
                          R"(FOO="he said \"hello\"" rtk git status)"));
}

TEST(registry, test_classify_env_quoted_value_stripped) {
  EXPECT_EQ(classify_command(R"(GIT_SSH_COMMAND="ssh -o StrictHostKeyChecking=no" git push)"),
            supported_with("rtk git", "Git", 70.0, RtkStatus::Existing));
}

// --- #346: 2>&1 and &> redirect detection ---

TEST(registry, test_rewrite_redirect_2_gt_amp_1_with_pipe) {
  EXPECT_TRUE(rewrites_to("cargo test 2>&1 | grep FAILED", "cargo test 2>&1 | rtk grep FAILED"));
}

TEST(registry, test_rewrite_redirect_2_gt_amp_1_trailing) {
  EXPECT_TRUE(rewrites_to("cargo test 2>&1", "rtk cargo test 2>&1"));
}

TEST(registry, test_rewrite_redirect_plain_2_devnull) {
  // 2>/dev/null has no `&`, never broken — non-regression
  EXPECT_TRUE(rewrites_to("git status 2>/dev/null", "rtk git status 2>/dev/null"));
}

TEST(registry, test_rewrite_redirect_2_gt_amp_1_with_and) {
  EXPECT_TRUE(rewrites_to("cargo test 2>&1 && echo done", "rtk cargo test 2>&1 && echo done"));
}

TEST(registry, test_rewrite_redirect_amp_gt_devnull) {
  EXPECT_TRUE(rewrites_to("cargo test &>/dev/null", "rtk cargo test &>/dev/null"));
}

TEST(registry, test_rewrite_redirect_double) {
  // Double redirect: only last one stripped, but full command rewrites correctly
  EXPECT_TRUE(rewrites_to("git status 2>&1 >/dev/null", "rtk git status 2>&1 >/dev/null"));
}

TEST(registry, test_rewrite_redirect_fd_close) {
  // 2>&- (close stderr fd)
  EXPECT_TRUE(rewrites_to("git status 2>&-", "rtk git status 2>&-"));
}

TEST(registry, test_rewrite_redirect_quotes_not_stripped) {
  // Redirect-like chars inside quotes should NOT be stripped
  // Known limitation: apostrophes cause conservative no-strip (safe fallback)
  const std::optional<std::string> result =
      rewrite_command_no_prefixes("git commit -m \"it's fixed\" 2>&1", {});
  EXPECT_TRUE(result.has_value()) << "Should still rewrite even with apostrophe";
}

TEST(registry, test_rewrite_background_amp_non_regression) {
  // background `&` must still work after redirect fix
  EXPECT_TRUE(rewrites_to("cargo test & git status", "rtk cargo test & rtk git status"));
}

// --- P0.2: head -N rewrite ---

TEST(registry, test_head_tail_honour_exclude_commands) {
  // head/tail rewrite to `rtk read`; excluding them must suppress that.
  const std::vector<std::string> excluded = {"head", "tail"};
  EXPECT_TRUE(rewrites_to("head -20 src/main.rs", std::nullopt, excluded));
  EXPECT_TRUE(rewrites_to("tail -20 src/main.rs", std::nullopt, excluded));
  // An env prefix is peeled by strip_disabled_prefix before this branch,
  // so the exclusion still applies to the wrapped head/tail.
  EXPECT_TRUE(rewrites_to("RUST_LOG=debug tail -20 src/main.rs", std::nullopt, excluded));
  // ...and must not affect unrelated commands.
  EXPECT_TRUE(rewrites_to("git status", "rtk git status", excluded));
}

TEST(registry, test_routable_wrapper_honours_exclude_commands) {
  // `uv run` is a routable wrapper: when the inner rewrite is dropped it
  // falls through and re-tests `uv run <cmd>` as a `uv` invocation. That
  // fall-through must not resurrect a command the user excluded.
  const std::vector<std::string> excluded = {"head", "tail"};
  EXPECT_TRUE(rewrites_to("uv run head -20 src/main.rs", std::nullopt, excluded));
  EXPECT_TRUE(rewrites_to("uv run cat src/main.rs", std::nullopt, {"cat"}));
  // A non-excluded inner command still rewrites through the wrapper.
  EXPECT_TRUE(rewrites_to("uv run head -20 src/main.rs", "uv run rtk read src/main.rs --head-lines 20",
                          {"cat"}));
}

TEST(registry, test_routable_wrapper_honours_opt_outs_inside_shell_script) {
  // #4704: a quoted script that holds an excluded command or an
  // `RTK_DISABLED=` prefix must not be routed whole through `rtk uv run`.
  const std::vector<std::string> excluded = {"pytest"};
  EXPECT_TRUE(rewrites_to("uv run bash -c 'pytest'", std::nullopt, excluded));
  EXPECT_TRUE(rewrites_to("uv run bash -c 'timeout 5 pytest -q'", std::nullopt, excluded));
  EXPECT_TRUE(rewrites_to("uv run bash -c 'RTK_DISABLED=1 git status'", std::nullopt));
  EXPECT_TRUE(rewrites_to("uv run sh -c \"FOO=1 RTK_DISABLED=1 git status\"", std::nullopt));
  // The exclusion is matched past an env prefix.
  EXPECT_TRUE(rewrites_to("uv run bash -c 'FOO=1 pytest'", std::nullopt, excluded));
  // Every segment of the script is read, not only the first, and past a
  // pipe in an earlier segment.
  EXPECT_TRUE(rewrites_to("uv run bash -c 'echo hi; pytest'", std::nullopt, excluded));
  EXPECT_TRUE(rewrites_to("uv run bash -c 'echo hi | head -1; pytest'", std::nullopt, excluded));
  // The script's other commands are still rewritten in place.
  EXPECT_TRUE(rewrites_to("uv run bash -c 'pytest && git status'",
                          "uv run bash -c 'pytest && rtk git status'", excluded));
  // A nested quoted shell is inspected too.
  EXPECT_TRUE(rewrites_to("uv run bash -c 'bash -c \"pytest\"'", std::nullopt, excluded));
  EXPECT_TRUE(
      rewrites_to("uv run bash -c 'bash -c \"RTK_DISABLED=1 git status\"'", std::nullopt));
  // A script with nothing opted out keeps the existing fall-through.
  EXPECT_TRUE(rewrites_to("uv run bash -c 'pytest'", "uv run bash -c 'rtk pytest'"));
  EXPECT_TRUE(rewrites_to("uv run bash -c 'python script.py'",
                          "rtk uv run bash -c 'python script.py'", excluded));
}

TEST(registry, test_head_tail_rewrite_when_not_excluded) {
  EXPECT_TRUE(rewrites_to("head -20 src/main.rs", "rtk read src/main.rs --head-lines 20", {"cat"}));
}

TEST(registry, test_rewrite_head_numeric_flag) {
  // head -20 file → rtk read file --head-lines 20 (not rtk read -20 file)
  EXPECT_TRUE(rewrites_to("head -20 src/main.rs", "rtk read src/main.rs --head-lines 20"));
}

/// A single token that the shell expands into several operands must stay
/// native: `rtk read` concatenates files, losing `head`'s `==> name <==`
/// banners. Covers the newly added `-n N` / `--lines N` routes, which had
/// no matcher at all before and so were native by accident.
TEST(registry, test_rewrite_head_expanding_operand_stays_native) {
  for (const std::string_view cmd : {
           "head src/core/*.rs",
           "head -1 src/core/*.rs",
           "head -n 1 src/core/*.rs",
           "head --lines 1 src/core/*.rs",
           "head --lines=1 src/core/*.rs",
           "head -n 1 src/core/{a,b}.rs",
           "head -n 1 $FILES",
           "head -n 1 src/core/?.rs",
       }) {
    EXPECT_TRUE(rewrites_to(cmd, std::nullopt))
        << fmt::format("expanding operand must stay native: {}", cmd);
  }
}

/// `head -n 1 --help` must reach `head`, not print `rtk read`'s help. The
/// quoted and escaped spellings matter as much as the bare one: the matcher
/// sees shell source, so `'--'` and `\--help` slip past a leading-`-` test
/// while still reaching the tool as options.
TEST(registry, test_rewrite_head_option_operand_stays_native) {
  for (const std::string_view cmd : {
           "head -n 1 --help",
           "head --lines 1 --version",
           "head --help",
           "head -n 1 '--'",
           "head -n 1 \"--\"",
           "head -n 1 '--help'",
           "head -n 1 \"--help\"",
           "head -n 1 \\--help",
           "head '--'",
           "head -n 1 #comment",
           "head #comment",
           "head -n 1 a|b",
           "head -n 1 (x)",
       }) {
    EXPECT_TRUE(rewrites_to(cmd, std::nullopt))
        << fmt::format("option-like operand must stay native: {}", cmd);
  }
}

/// The same expansion hazard applied to `tail`, which shared the code path.
TEST(registry, test_rewrite_tail_expanding_operand_stays_native) {
  for (const std::string_view cmd : {
           "tail -20 src/core/*.rs",
           "tail -n 20 src/core/*.rs",
           "tail --lines 20 $FILES",
           "tail -n 1 '--'",
           "tail -n 1 \\--help",
           "tail -n 1 #comment",
       }) {
    EXPECT_TRUE(rewrites_to(cmd, std::nullopt))
        << fmt::format("expanding operand must stay native: {}", cmd);
  }
}

/// `;` and `&` are operators the lexer splits on before the operand is ever
/// examined, so the trailing text is a separate command and the real operand
/// is just `f`. These rewrite, and should: the allowlist only has to judge
/// characters that survive segmentation.
TEST(registry, test_rewrite_head_operand_after_operator_split) {
  EXPECT_TRUE(rewrites_to("head -n 1 f;rm", "rtk read f --head-lines 1;rm"));
  EXPECT_TRUE(rewrites_to("head -n 1 a&b", "rtk read a --head-lines 1&b"));
}

/// The rewrite replaces commands, so everything that is not a command must
/// come through untouched. Removing each inserted `rtk ` has to give back
/// the input exactly — no operator respaced, no newline collapsed, no
/// separator invented.
///
/// Stated as a property because what it catches is spacing, and nobody
/// writes a case for the spacing they did not think of.
TEST(registry, test_rewrite_changes_commands_and_nothing_else) {
  const std::vector<std::string_view> COMMANDS = {"ls", "ls -la", "cargo build", "echo hi",
                                                  "nosuchtool x"};
  const std::vector<std::string_view> GAPS = {"", " ", "  ", "\t"};
  const std::vector<std::string_view> JOINERS = {
      " && ", "&&",  "  &&  ", " || ", "||", "; ", ";",   "  ;  ", " & ", "&",  " | ",
      "|",    " ;; ", ";;",    ";&",   ";;&", "\n", " \n ", "\n\n",  "\t&&\t",
  };

  std::vector<std::string> corpus;
  for (const std::string_view left : COMMANDS) {
    for (const std::string_view joiner : JOINERS) {
      for (const std::string_view right : COMMANDS) {
        corpus.push_back(fmt::format("{}{}{}", left, joiner, right));
      }
    }
  }
  // Derived from the tables the production code reads, not listed by
  // hand: a wrapper or consumer added later is covered without anyone
  // remembering to add it here. Every one of these rejoins text around
  // a command, and every one of them collapsed the gap at some point.
  std::vector<std::pair<std::string, std::vector<std::string>>> groups;

  std::vector<std::string> wrapped;
  std::vector<std::string_view> wrappers;
  for (const std::string_view w : detail::ROUTABLE_WRAPPER_PREFIXES) wrappers.push_back(w);
  for (const std::string_view w : detail::SHELL_KEYWORD_PREFIXES) wrappers.push_back(w);
  for (const detail::ProcessWrapper& w : detail::PROCESS_WRAPPERS) wrappers.push_back(w.name);
  for (const std::string_view wrapper : wrappers) {
    // `timeout`/`time` take a duration before the command they wrap.
    bool is_process_wrapper = false;
    for (const detail::ProcessWrapper& w : detail::PROCESS_WRAPPERS) {
      if (w.name == wrapper) is_process_wrapper = true;
    }
    const std::string_view operand = is_process_wrapper ? "5 " : "";
    for (const std::string_view gap : GAPS) {
      wrapped.push_back(fmt::format("{} {}{}ls -la", wrapper, operand, gap));
      wrapped.push_back(fmt::format("{} {}{}ls -la && ls", wrapper, operand, gap));
    }
  }
  groups.emplace_back("wrapper prefixes", wrapped);

  std::vector<std::string> piped;
  for (const detail::SafePipeConsumer& consumer : detail::SAFE_PIPE_CONSUMERS) {
    for (const std::string_view gap : GAPS) {
      for (const std::string_view pipe_gap : GAPS) {
        piped.push_back(fmt::format("ls -la{}|{}{} -3", gap, pipe_gap, consumer.name));
      }
    }
  }
  groups.emplace_back("safe pipe consumers", piped);

  // A `case` arm's terminator may sit flush against `esac`. The
  // terminator is one operator and `esac` the word after it, so the gap
  // between them — including no gap at all — is text the emitter has
  // to leave exactly as written, or `;;esac` comes back as `;; esac`.
  std::vector<std::string> cased;
  for (const std::string_view terminator : {";;", ";&", ";;&"}) {
    for (const std::string_view gap : GAPS) {
      cased.push_back(fmt::format("case x in x) echo 1{}{}esac; ls -la", terminator, gap));
      cased.push_back(fmt::format("ls -la; case x in x) echo 1{}{}esac", terminator, gap));
    }
  }
  groups.emplace_back("case terminators against esac", cased);

  for (const auto& [label, group] : groups) {
    size_t rewritten = 0;
    for (const std::string& c : group) {
      if (rewrite_command_no_prefixes(c, {}).has_value()) ++rewritten;
    }
    // A group that stops rewriting asserts nothing. That is how the
    // pipe cases sat here proving nothing while a real bug lived
    // behind them.
    EXPECT_TRUE(rewritten * 2 >= group.size())
        << fmt::format("{}: only {} of {} inputs rewrite, so this group no longer exercises the "
                       "emitter",
                       label, rewritten, group.size());
    corpus.insert(corpus.end(), group.begin(), group.end());
  }

  for (const std::string& cmd : corpus) {
    const std::optional<std::string> out = rewrite_command_no_prefixes(cmd, {});
    if (!out.has_value()) continue;
    // The whole command is trimmed on the way in, which is separate
    // from what the emitter owns: the text between one command and
    // the next.
    const std::string restored = rtk::str::replace(*out, "rtk ", "");
    EXPECT_EQ(restored, rtk::str::replace(rtk::str::trim(cmd), "rtk ", ""))
        << fmt::format("rewrite altered text outside a command\n  in:  {}\n  out: {}",
                       rtk::str::debug(cmd), rtk::str::debug(*out));
  }
}

/// A trailing redirect is stripped before the operand is judged, so `a>b`
/// rewrites with operand `a` — but the suffix must not fuse onto the numeric
/// flag value, or the shell reads `1>b` as an fd-1 redirect and
/// `--head-lines` loses its argument.
TEST(registry, test_rewrite_head_redirect_suffix_keeps_flag_value) {
  EXPECT_TRUE(rewrites_to("head -n 1 a>b", "rtk read a --head-lines 1 >b"));
  EXPECT_TRUE(rewrites_to("tail -n 1 a>b", "rtk read a --tail-lines 1 >b"));
  // An already-spaced suffix must not gain a second space.
  EXPECT_TRUE(rewrites_to("head -n 1 a > b", "rtk read a --head-lines 1 > b"));
}

/// Shapes the allowlist must keep accepting, including a non-ASCII name.
TEST(registry, test_rewrite_head_accepts_ordinary_paths) {
  const std::vector<std::pair<std::string_view, std::string_view>> cases = {
      {"head -10 /tmp/seq.txt", "rtk read /tmp/seq.txt --head-lines 10"},
      {"head ./a-b_c.txt", "rtk read ./a-b_c.txt --head-lines 10"},
      {"head ~/x.txt", "rtk read ~/x.txt --head-lines 10"},
      {"head /tmp/a.b.c-d_e.txt", "rtk read /tmp/a.b.c-d_e.txt --head-lines 10"},
      {"head src/日本語.rs", "rtk read src/日本語.rs --head-lines 10"},
  };
  for (const auto& [cmd, want] : cases) {
    EXPECT_TRUE(rewrites_to(cmd, want)) << fmt::format("must still rewrite: {}", cmd);
  }
}

TEST(registry, test_rewrite_tail_plain_operand_still_rewrites) {
  EXPECT_TRUE(rewrites_to("tail -20 src/main.rs", "rtk read src/main.rs --tail-lines 20"));
}

TEST(registry, test_rewrite_head_n_space_flag) {
  EXPECT_TRUE(rewrites_to("head -n 50 src/lib.rs", "rtk read src/lib.rs --head-lines 50"));
}

TEST(registry, test_rewrite_head_lines_space_flag) {
  EXPECT_TRUE(rewrites_to("head --lines 50 src/lib.rs", "rtk read src/lib.rs --head-lines 50"));
}

/// Multi-file and optioned bare forms stay native: the rewrite emits one
/// path (see `is_single_file_operand`), and `head` prints `==> name <==`
/// banners for several files, which a concatenated read cannot reproduce.
TEST(registry, test_rewrite_head_bare_multifile_stays_native) {
  EXPECT_TRUE(rewrites_to("head a.txt b.txt", std::nullopt));
}

TEST(registry, test_rewrite_head_unsupported_option_stays_native) {
  EXPECT_TRUE(rewrites_to("head -c 10 f.bin", std::nullopt));
}

TEST(registry, test_rewrite_head_lines_long_flag) {
  EXPECT_TRUE(rewrites_to("head --lines=50 src/lib.rs", "rtk read src/lib.rs --head-lines 50"));
}

TEST(registry, test_rewrite_head_no_flag_still_rewrites) {
  // plain `head file` means ten lines, so the rewrite must bound the read
  // rather than dumping the whole file.
  EXPECT_TRUE(rewrites_to("head src/main.rs", "rtk read src/main.rs --head-lines 10"));
}

TEST(registry, test_rewrite_head_other_flag_skipped) {
  // head -c 100 file: unsupported flag, skip rewriting
  EXPECT_TRUE(rewrites_to("head -c 100 src/main.rs", std::nullopt));
}

TEST(registry, test_rewrite_tail_numeric_flag) {
  EXPECT_TRUE(rewrites_to("tail -20 src/main.rs", "rtk read src/main.rs --tail-lines 20"));
}

TEST(registry, test_rewrite_tail_n_space_flag) {
  EXPECT_TRUE(rewrites_to("tail -n 12 src/lib.rs", "rtk read src/lib.rs --tail-lines 12"));
}

TEST(registry, test_rewrite_tail_lines_long_flag) {
  EXPECT_TRUE(rewrites_to("tail --lines=7 src/lib.rs", "rtk read src/lib.rs --tail-lines 7"));
}

TEST(registry, test_rewrite_tail_lines_space_flag) {
  EXPECT_TRUE(rewrites_to("tail --lines 7 src/lib.rs", "rtk read src/lib.rs --tail-lines 7"));
}

TEST(registry, test_rewrite_tail_other_flag_skipped) {
  EXPECT_TRUE(rewrites_to("tail -c 100 src/main.rs", std::nullopt));
}

TEST(registry, test_rewrite_tail_plain_file_skipped) {
  EXPECT_TRUE(rewrites_to("tail src/main.rs", std::nullopt));
}

// --- Issue #1362: head/tail with multiple files falls back to native command ---
//
// The head/tail rewrite emits a single positional path (see
// `is_single_file_operand`), even though `rtk read` itself accepts several, in
// a shape that maps cleanly to `head -N`. Rewriting `head -N a b c` to
// `rtk read a b c --max-lines N` previously produced a command where `rtk read`
// would concatenate the files without the `==> name <==` banners that native
// `head` emits, so the fix is to skip the rewrite and let the shell run the
// real `head`/`tail` binary.

TEST(registry, test_rewrite_head_numeric_flag_multi_file_skipped) {
  EXPECT_TRUE(rewrites_to("head -3 /tmp/a /tmp/b /tmp/c", std::nullopt));
}

TEST(registry, test_rewrite_head_lines_long_flag_multi_file_skipped) {
  EXPECT_TRUE(rewrites_to("head --lines=50 src/main.rs src/lib.rs", std::nullopt));
}

TEST(registry, test_rewrite_tail_numeric_flag_multi_file_skipped) {
  EXPECT_TRUE(rewrites_to("tail -20 a.log b.log", std::nullopt));
}

TEST(registry, test_rewrite_tail_n_space_flag_multi_file_skipped) {
  EXPECT_TRUE(rewrites_to("tail -n 12 a.log b.log c.log", std::nullopt));
}

TEST(registry, test_rewrite_tail_lines_eq_multi_file_skipped) {
  EXPECT_TRUE(rewrites_to("tail --lines=7 a.log b.log", std::nullopt));
}

TEST(registry, test_rewrite_tail_lines_space_multi_file_skipped) {
  EXPECT_TRUE(rewrites_to("tail --lines 7 a.log b.log", std::nullopt));
}

// --- New registry entries ---

TEST(registry, test_classify_gh_release) {
  EXPECT_TRUE(classify_is_supported_with("gh release list", "rtk gh"));
}

TEST(registry, test_classify_glab_mr) {
  EXPECT_TRUE(classify_is_supported_with("glab mr list", "rtk glab"));
}

TEST(registry, test_classify_glab_ci) {
  EXPECT_TRUE(classify_is_supported_with("glab ci list", "rtk glab"));
}

TEST(registry, test_classify_glab_release) {
  EXPECT_TRUE(classify_is_supported_with("glab release list", "rtk glab"));
}

TEST(registry, test_rewrite_glab_mr_list) {
  EXPECT_TRUE(rewrites_to("glab mr list", "rtk glab mr list"));
}

TEST(registry, test_rewrite_glab_ci_status) {
  EXPECT_TRUE(rewrites_to("glab ci status", "rtk glab ci status"));
}

TEST(registry, test_classify_cargo_install) {
  EXPECT_TRUE(classify_is_supported_with("cargo install rtk", "rtk cargo"));
}

TEST(registry, test_classify_docker_run) {
  EXPECT_TRUE(classify_is_supported_with("docker run --rm ubuntu bash", "rtk docker"));
}

TEST(registry, test_classify_docker_exec) {
  EXPECT_TRUE(classify_is_supported_with("docker exec -it mycontainer bash", "rtk docker"));
}

TEST(registry, test_classify_docker_build) {
  EXPECT_TRUE(classify_is_supported_with("docker build -t myimage .", "rtk docker"));
}

TEST(registry, test_classify_kubectl_describe) {
  EXPECT_TRUE(classify_is_supported_with("kubectl describe pod mypod", "rtk kubectl"));
}

TEST(registry, test_classify_kubectl_apply) {
  EXPECT_TRUE(classify_is_supported_with("kubectl apply -f deploy.yaml", "rtk kubectl"));
}

TEST(registry, test_classify_tree) {
  EXPECT_TRUE(classify_is_supported_with("tree src/", "rtk tree"));
}

TEST(registry, test_classify_diff) {
  EXPECT_TRUE(classify_is_supported_with("diff file1.txt file2.txt", "rtk diff"));
}

TEST(registry, test_rewrite_tree) {
  EXPECT_TRUE(rewrites_to("tree src/", "rtk tree src/"));
}

TEST(registry, test_rewrite_diff) {
  EXPECT_TRUE(rewrites_to("diff file1.txt file2.txt", "rtk diff file1.txt file2.txt"));
}

TEST(registry, test_rewrite_gh_release) {
  EXPECT_TRUE(rewrites_to("gh release list", "rtk gh release list"));
}

TEST(registry, test_rewrite_cargo_install) {
  EXPECT_TRUE(rewrites_to("cargo install rtk", "rtk cargo install rtk"));
}

TEST(registry, test_rewrite_kubectl_describe) {
  EXPECT_TRUE(rewrites_to("kubectl describe pod mypod", "rtk kubectl describe pod mypod"));
}

TEST(registry, test_rewrite_docker_run) {
  EXPECT_TRUE(rewrites_to("docker run --rm ubuntu bash", "rtk docker run --rm ubuntu bash"));
}

TEST(registry, test_rewrite_bun_x_space_form) {
  EXPECT_TRUE(rewrites_to("bun x tsc --noEmit", "rtk bun x tsc --noEmit"));
}

TEST(registry, test_deno_pattern_does_not_match_subcommand_prefixes) {
  // Without a trailing \b, "deno taskfoo" matches the "task" alternative.
  EXPECT_TRUE(rewrites_to("deno taskfoo", std::nullopt));
  EXPECT_TRUE(rewrites_to("deno testify", std::nullopt));
  EXPECT_TRUE(rewrites_to("deno task build", "rtk deno task build"));
}

TEST(registry, test_passthrough_subcommands_claim_no_savings) {
  // These run unfiltered, so discover must not credit them with the
  // rule's headline savings. Asserting the percentage matters as much as
  // the status: the two are separate fields and only the percentage
  // reaches the projection.
  for (const std::string_view cmd : {
           "deno install npm:cowsay",
           "deno run main.ts",
           "deno task build",
           "bun pm cache rm",
           "bun run dev",
           "bun build ./index.ts",
           "deno compile m.ts",
           "cargo fmt",
       }) {
    const auto [status, savings] = status_and_savings(cmd);
    EXPECT_EQ(status, RtkStatus::Passthrough) << cmd;
    EXPECT_EQ(savings, 0.0) << cmd;
  }

  // The filtered forms are still credited.
  {
    const auto [status, savings] = status_and_savings("bun pm ls");
    EXPECT_EQ(status, RtkStatus::Existing);
    EXPECT_EQ(savings, 70.0);
  }
  {
    const auto [status, savings] = status_and_savings("deno test");
    EXPECT_EQ(status, RtkStatus::Existing);
    EXPECT_EQ(savings, 90.0);
  }
}

TEST(registry, test_rewrite_bun_unknown_subcommand_untouched) {
  EXPECT_TRUE(rewrites_to("bun xtask build", std::nullopt));
}

TEST(registry, test_classify_swift_test) {
  const Classification result = classify_command("swift test");
  const Classification::Supported* supported = result.supported();
  ASSERT_NE(supported, nullptr);
  EXPECT_EQ(supported->rtk_equivalent, "rtk swift");
  EXPECT_EQ(supported->category, "Build");
  EXPECT_EQ(supported->estimated_savings_pct, 90.0);
  EXPECT_EQ(supported->status, RtkStatus::Existing);
}

TEST(registry, test_rewrite_swift_test) {
  EXPECT_TRUE(rewrites_to("swift test --parallel", "rtk swift test --parallel"));
}

// --- #336: docker compose supported subcommands rewritten, unsupported skipped ---

TEST(registry, test_rewrite_docker_compose_ps) {
  EXPECT_TRUE(rewrites_to("docker compose ps", "rtk docker compose ps"));
}

TEST(registry, test_rewrite_docker_compose_logs) {
  EXPECT_TRUE(rewrites_to("docker compose logs web", "rtk docker compose logs web"));
}

TEST(registry, test_rewrite_docker_compose_build) {
  EXPECT_TRUE(rewrites_to("docker compose build", "rtk docker compose build"));
}

TEST(registry, test_rewrite_docker_compose_up_skipped) {
  EXPECT_TRUE(rewrites_to("docker compose up -d", std::nullopt));
}

TEST(registry, test_rewrite_docker_compose_down_skipped) {
  EXPECT_TRUE(rewrites_to("docker compose down", std::nullopt));
}

TEST(registry, test_rewrite_docker_compose_config_skipped) {
  EXPECT_TRUE(rewrites_to("docker compose -f foo.yaml config --services", std::nullopt));
}

// --- AWS / psql (PR #216) ---

TEST(registry, test_classify_aws) {
  EXPECT_TRUE(classify_is_supported_with("aws s3 ls", "rtk aws"));
}

TEST(registry, test_classify_aws_ec2) {
  EXPECT_TRUE(classify_is_supported_with("aws ec2 describe-instances", "rtk aws"));
}

TEST(registry, test_classify_psql) {
  EXPECT_TRUE(classify_is_supported_with("psql -U postgres", "rtk psql"));
}

TEST(registry, test_classify_psql_url) {
  EXPECT_TRUE(classify_is_supported_with("psql postgres://localhost/mydb", "rtk psql"));
}

TEST(registry, test_rewrite_aws) {
  EXPECT_TRUE(rewrites_to("aws s3 ls", "rtk aws s3 ls"));
}

TEST(registry, test_rewrite_aws_ec2) {
  EXPECT_TRUE(rewrites_to("aws ec2 describe-instances --region us-east-1",
                          "rtk aws ec2 describe-instances --region us-east-1"));
}

TEST(registry, test_rewrite_psql) {
  EXPECT_TRUE(rewrites_to("psql -U postgres -d mydb", "rtk psql -U postgres -d mydb"));
}

// --- Python tooling ---

TEST(registry, test_classify_ruff_check) {
  EXPECT_TRUE(classify_is_supported_with("ruff check .", "rtk ruff"));
}

TEST(registry, test_classify_ruff_format) {
  EXPECT_TRUE(classify_is_supported_with("ruff format src/", "rtk ruff"));
}

TEST(registry, test_classify_sqlfluff_lint) {
  EXPECT_TRUE(classify_is_supported_with("sqlfluff lint models/", "rtk sqlfluff"));
}
}  // namespace rtk::discover::registry
