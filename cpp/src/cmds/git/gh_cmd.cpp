//! GitHub CLI (gh) command output compression.
//!
//! Translated from src/cmds/git/gh_cmd.rs.

#include "cmds/git/gh_cmd.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/json.hpp"
#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/args_utils.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/tee.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

// `cmds::git::git_cmd::compact_diff` (the unified-diff compactor `gh pr diff` reuses) has no
// C++ header yet. The block takes effect the moment it lands; until then the raw diff is
// shown, and the one call site says exactly what that changes.
#if __has_include("cmds/git/git_cmd.hpp")
#include "cmds/git/git_cmd.hpp"
#define RTK_GH_HAVE_GIT_CMD 1
#endif

namespace rtk::cmds::git::gh_cmd {

namespace {

using rtk::str::sv;

// The Regex statics Rust declares at the top of the file; a function-local `static` is the
// C++ `LazyLock`.
const rtk::Regex& HTML_COMMENT_RE() {
  static const rtk::Regex re(R"((?s)<!--.*?-->)");
  return re;
}
const rtk::Regex& BADGE_LINE_RE() {
  static const rtk::Regex re(R"((?m)^\s*\[!\[[^\]]*\]\([^)]*\)\]\([^)]*\)\s*$)");
  return re;
}
const rtk::Regex& IMAGE_ONLY_LINE_RE() {
  static const rtk::Regex re(R"((?m)^\s*!\[[^\]]*\]\([^)]*\)\s*$)");
  return re;
}
const rtk::Regex& HORIZONTAL_RULE_RE() {
  static const rtk::Regex re(R"((?m)^\s*(?:---+|\*\*\*+|___+)\s*$)");
  return re;
}
const rtk::Regex& MULTI_BLANK_RE() {
  static const rtk::Regex re(R"(\n{3,})");
  return re;
}

/// `value[key]` for serde_json's `Index<&str>`: a miss, or a non-object, reads as `Null`
/// rather than throwing. nlohmann's non-const `operator[]` inserts and its const one throws
/// on a non-object, so every lookup goes through this.
const rtk::json::Value& index(const rtk::json::Value& value, std::string_view key) {
  static const rtk::json::Value null_value;
  const rtk::json::Value* found = rtk::json::get(value, key);
  return found != nullptr ? *found : null_value;
}

/// `json["a"]["b"]`.
const rtk::json::Value& index(const rtk::json::Value& value, std::string_view key,
                             std::string_view nested) {
  return index(index(value, key), nested);
}

/// `&args[i..]`, for the dispatch chain: every handler below takes the remainder after the
/// word that selected it.
std::vector<std::string> tail(const std::vector<std::string>& args, size_t from) {
  if (from >= args.size()) return {};
  return std::vector<std::string>(args.begin() + static_cast<std::ptrdiff_t>(from), args.end());
}

/// Filter a markdown segment that is NOT inside a code block.
std::string filter_markdown_segment(sv text) {
  std::string s = HTML_COMMENT_RE().replace_all(text, "");
  s = BADGE_LINE_RE().replace_all(s, "");
  s = IMAGE_ONLY_LINE_RE().replace_all(s, "");
  s = HORIZONTAL_RULE_RE().replace_all(s, "");
  s = MULTI_BLANK_RE().replace_all(s, "\n\n");
  return s;
}

/// `state_icon`.
std::string_view state_icon(sv state) {
  if (state == "OPEN") return "[open]";
  if (state == "MERGED") return "[merged]";
  if (state == "CLOSED") return "[closed]";
  return "[unknown]";
}

template <typename F>
rtk::Result<int32_t> run_gh_json(rtk::Command cmd, sv label, F filter_fn) {
  const std::function<std::string(sv)> filter = [filter_fn = std::move(filter_fn)](sv stdout_) {
    rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(stdout_);
    if (parsed.is_ok()) return filter_fn(parsed.value());
    return std::string(stdout_);
  };
  return rtk::core::runner::run_filtered(
      std::move(cmd), "gh", label, filter,
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure().no_trailing_newline());
}

// The JSON formatters below are declared in `detail` (the header, where the test module
// reaches them): `format_pr_list`, `format_pr_status`, `format_pr_view`, `format_pr_checks`,
// `format_issue_list`, `format_issue_view`, `format_run_list`, `format_run_view`,
// `format_repo_view`.

rtk::Result<int32_t> run_pr(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> run_issue(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> run_workflow(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> run_repo(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> run_api(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> list_prs(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> view_pr(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> pr_checks(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> pr_status(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> pr_create(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> pr_merge(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> pr_diff(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> pr_action(std::string_view action, const std::vector<std::string>& args,
                               uint8_t verbose,
                               const rtk::core::arg_tokenizer::Grammar& grammar);

rtk::Result<int32_t> list_issues(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> view_issue(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> list_runs(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> view_run(const std::vector<std::string>& args, uint8_t verbose);

// Edge case: error context is now "Failed to run {cmd}" (loses subcommand detail)
rtk::Result<int32_t> run_passthrough_with_extra(sv cmd,
                                                const std::vector<std::string_view>& base_args,
                                                const std::vector<std::string>& extra_args) {
  std::vector<std::string> os_args;
  os_args.reserve(base_args.size() + extra_args.size());
  for (sv word : base_args) os_args.emplace_back(word);
  for (const std::string& arg : extra_args) os_args.push_back(arg);
  return rtk::core::runner::run_passthrough(cmd, os_args, 0);
}

rtk::Result<int32_t> run_passthrough(sv cmd, sv subcommand,
                                     const std::vector<std::string>& args) {
  std::vector<std::string> os_args;
  os_args.reserve(args.size() + 1);
  os_args.emplace_back(subcommand);
  for (const std::string& arg : args) os_args.push_back(arg);
  return rtk::core::runner::run_passthrough(cmd, os_args, 0);
}

}  // namespace

namespace detail {

/// Filter markdown body to remove noise while preserving meaningful content.
/// Removes HTML comments, badge lines, image-only lines, horizontal rules,
/// and collapses excessive blank lines. Preserves code blocks untouched.
std::string filter_markdown_body(std::string_view body) {
  if (body.empty()) {
    return std::string();
  }

  // Split into code blocks and non-code segments
  std::string result;
  sv remaining = body;

  while (true) {
    // Find next code block opening (``` or ~~~)
    std::optional<size_t> fence_pos = rtk::str::find(remaining, "```");
    if (!fence_pos.has_value()) fence_pos = rtk::str::find(remaining, "~~~");
    sv fence;
    if (fence_pos.has_value()) {
      fence = remaining.substr(*fence_pos).starts_with("```") ? sv("```") : sv("~~~");
    }

    if (fence_pos.has_value()) {
      const size_t start = *fence_pos;
      // Filter the text before the code block
      const sv before = remaining.substr(0, start);
      result += filter_markdown_segment(before);

      // Find the closing fence
      const size_t after_open = start + fence.size();
      // Skip past the opening fence line
      const std::optional<size_t> newline = rtk::str::find(remaining.substr(after_open), '\n');
      const size_t code_start = newline.has_value() ? after_open + *newline + 1 : remaining.size();

      const std::optional<size_t> close =
          rtk::str::find(remaining.substr(code_start), fence);
      const std::optional<size_t> close_pos =
          close.has_value() ? std::optional<size_t>(code_start + *close + fence.size())
                            : std::nullopt;

      if (close_pos.has_value()) {
        const size_t end = *close_pos;
        // Preserve the entire code block as-is
        result += remaining.substr(start, end - start);
        // Include the rest of the closing fence line
        const std::optional<size_t> after = rtk::str::find(remaining.substr(end), '\n');
        const size_t after_close = after.has_value() ? end + *after + 1 : remaining.size();
        result += remaining.substr(end, after_close - end);
        remaining = remaining.substr(after_close);
      } else {
        // Unclosed code block — preserve everything
        result += remaining.substr(start);
        remaining = sv();
      }
    } else {
      // No more code blocks, filter the rest
      result += filter_markdown_segment(remaining);
      break;
    }
  }

  // Final cleanup: trim trailing whitespace
  return std::string(rtk::str::trim(result));
}

/// Check if args contain --json flag (user wants specific JSON fields, not RTK filtering)
bool has_json_flag(const std::vector<std::string>& args) {
  return std::any_of(args.begin(), args.end(),
                     [](const std::string& a) { return a == "--json"; });
}

/// Splits `args` into the PR/issue/run identifier — the first free positional under
/// `grammar` — and everything else, verbatim and in order. `gh` keeps reading positionals
/// past `--` (`gh pr view -- 42` views PR 42), so the search reaches past the boundary, but only
/// while the boundary escapes a lone token that is not itself flag-shaped.
std::pair<std::optional<std::string>, std::vector<std::string>> split_identifier(
    const std::vector<std::string>& args, const Grammar& grammar) {
  const std::vector<rtk::core::arg_tokenizer::Token> tokens =
      rtk::core::arg_tokenizer::tokenize_grammar(args, grammar);

  // Whether `escaped`, the tokens behind a `--`, is a single argument that stays a positional
  // once the boundary no longer shields it.
  const auto escapes_a_bare_positional = [](const std::vector<std::string>& all_args,
                                            const std::vector<rtk::core::arg_tokenizer::Token>&
                                                escaped) {
    if (escaped.size() != 1) return false;
    const size_t i = escaped[0].source_index;
    const std::vector<std::string> one(all_args.begin() + static_cast<std::ptrdiff_t>(i),
                                       all_args.begin() + static_cast<std::ptrdiff_t>(i) + 1);
    const std::vector<rtk::core::arg_tokenizer::Token> single =
        rtk::core::arg_tokenizer::tokenize(one);
    return !single.empty() &&
           single[0].kind == rtk::core::arg_tokenizer::TokenKind::Positional;
  };

  // Re-emitting the identifier in front of the `--` unescapes it along with whatever else
  // trailed it, so reach past the boundary only where that is a no-op: one token, still read as
  // a positional once unescaped. Anything else gh rejects on arity whatever rtk sends.
  std::vector<rtk::core::arg_tokenizer::Token> searchable_tokens;
  const std::optional<size_t> boundary = rtk::core::arg_tokenizer::dashdash_index(tokens);
  if (boundary.has_value() &&
      !escapes_a_bare_positional(args, std::vector<rtk::core::arg_tokenizer::Token>(
                                          tokens.begin() +
                                              static_cast<std::ptrdiff_t>(*boundary) + 1,
                                          tokens.end()))) {
    searchable_tokens.assign(tokens.begin(), tokens.begin() + static_cast<std::ptrdiff_t>(*boundary));
  } else {
    searchable_tokens = tokens;
  }

  std::optional<size_t> id_index;
  for (const rtk::core::arg_tokenizer::Token& token : searchable_tokens) {
    if (token.is_free_positional()) {
      id_index = token.source_index;
      break;
    }
  }

  std::vector<std::string> extra;
  for (size_t i = 0; i < args.size(); ++i) {
    if (!id_index.has_value() || *id_index != i) extra.push_back(args[i]);
  }
  std::optional<std::string> id;
  if (id_index.has_value()) id = args[*id_index];
  return {id, extra};
}

/// The `#<number>` detail of a `gh pr comment`/`gh pr edit` confirmation line. Empty when the
/// user gave no identifier and let gh resolve the current branch's PR.
std::string action_target(const std::vector<std::string>& args, const Grammar& grammar) {
  const std::optional<std::string> id = split_identifier(args, grammar).first;
  if (id.has_value()) return fmt::format("#{}", *id);
  return std::string();
}

/// Check if run view args should bypass filtering and pass through directly.
/// Flags like --log-failed, --log, and --json produce output that the filter
/// would incorrectly strip.
bool should_passthrough_run_view(const std::vector<std::string>& extra_args) {
  return std::any_of(extra_args.begin(), extra_args.end(), [](const std::string& a) {
    return a == "--log-failed" || a == "--log" || a == "--json";
  });
}

bool should_passthrough_pr_view(const std::vector<std::string>& extra_args) {
  return std::any_of(extra_args.begin(), extra_args.end(), [](const std::string& a) {
    return a == "--json" || a == "--jq" || a == "--web" || a == "--comments";
  });
}

bool should_passthrough_issue_view(const std::vector<std::string>& extra_args) {
  return std::any_of(extra_args.begin(), extra_args.end(), [](const std::string& a) {
    return a == "--json" || a == "--jq" || a == "--web" || a == "--comments";
  });
}

bool should_passthrough_pr_status(const std::vector<std::string>& args) {
  return std::any_of(args.begin(), args.end(), [](const std::string& a) {
    return a == "--help" || a == "-h" || a == "--web" || a == "--jq" || a == "--template";
  });
}

std::string_view pr_status_json_fields() { return "number,title,reviewDecision,statusCheckRollup"; }

/// Flags that change `gh pr diff` output from unified diff to a different format.
/// When present, compact_diff would produce empty output since it expects diff headers.
///
/// `--patch` is here because GitHub's `.patch` is an mbox of `format-patch`
/// output, not a unified diff: each patch carries a commit message, a bare
/// `---` before the diffstat, and a `-- ` signature. Someone asking for a patch
/// wants one that applies, so it passes through whole.
bool has_non_diff_format_flag(const std::vector<std::string>& args) {
  return std::any_of(args.begin(), args.end(), [](const std::string& a) {
    return a == "--name-only" || a == "--name-status" || a == "--stat" || a == "--numstat" ||
           a == "--shortstat" || a == "--patch";
  });
}

}  // namespace detail

using detail::action_target;
using detail::format_issue_list;
using detail::format_issue_view;
using detail::format_pr_checks;
using detail::format_pr_list;
using detail::format_pr_status;
using detail::format_pr_view;
using detail::format_repo_view;
using detail::format_run_list;
using detail::format_run_view;
using detail::filter_markdown_body;
using detail::has_json_flag;
using detail::has_non_diff_format_flag;
using detail::pr_status_json_fields;
using detail::should_passthrough_issue_view;
using detail::should_passthrough_pr_view;
using detail::should_passthrough_pr_status;
using detail::should_passthrough_run_view;
using detail::split_identifier;

namespace {

using rtk::cmds::git::gh_cmd::detail::INHERITED_FLAGS;
using rtk::cmds::git::gh_cmd::detail::PR_CHECKS_GRAMMAR;
using rtk::cmds::git::gh_cmd::detail::PR_COMMENT_GRAMMAR;
using rtk::cmds::git::gh_cmd::detail::PR_EDIT_GRAMMAR;
using rtk::cmds::git::gh_cmd::detail::RUN_VIEW_GRAMMAR;
using rtk::cmds::git::gh_cmd::detail::VIEW_GRAMMAR;

/// Splits a restored `gh` region back into subcommand and remainder, the way clap did before the
/// `--` came back: a leading token that is neither a flag nor the boundary.
std::optional<std::pair<std::string, std::vector<std::string>>> split_gh_region(
    const std::vector<std::string>& region) {
  const std::vector<rtk::core::arg_tokenizer::Token> tokens =
      rtk::core::arg_tokenizer::tokenize(region);
  if (!tokens.empty() && tokens[0].kind == rtk::core::arg_tokenizer::TokenKind::Positional) {
    return std::make_pair(region[0], tail(region, 1));
  }
  return std::nullopt;
}

}  // namespace
namespace detail {

std::string format_pr_list(const rtk::json::Value& json) {
  const rtk::json::Value::array_t* prs = rtk::json::as_array(json);
  if (prs == nullptr) {
    return std::string();
  }
  if (prs->empty()) {
    return "No Pull Requests\n";
  }
  std::string out;
  out += "Pull Requests\n";
  std::vector<std::string> all_lines;
  all_lines.reserve(prs->size());
  for (const rtk::json::Value& pr : *prs) {
    const int64_t number = rtk::json::as_i64(index(pr, "number")).value_or(0);
    const sv title = rtk::json::as_str(index(pr, "title")).value_or("???");
    const sv state = rtk::json::as_str(index(pr, "state")).value_or("???");
    const sv author = rtk::json::as_str(index(pr, "author", "login")).value_or("???");
    const sv icon = state_icon(state);
    all_lines.push_back(
        fmt::format("  {} #{} {} ({})", icon, number, rtk::core::utils::truncate(title, 60), author));
  }
  constexpr size_t MAX_LIST = rtk::core::truncate::CAP_LIST;
  for (size_t i = 0; i < all_lines.size() && i < MAX_LIST; ++i) {
    out += fmt::format("{}\n", all_lines[i]);
  }
  if (all_lines.size() > MAX_LIST) {
    out += fmt::format("  … +{} more\n", all_lines.size() - MAX_LIST);
    const std::string all_text = rtk::str::join(all_lines, "\n");
    const std::optional<std::string> hint =
        rtk::core::tee::force_tee_tail_hint(all_text, "gh-prs", MAX_LIST + 1);
    if (hint.has_value()) {
      out += fmt::format("  {}\n", *hint);
    }
  }
  return out;
}

std::string format_pr_view(const rtk::json::Value& json) {
  std::string out;
  const int64_t number = rtk::json::as_i64(index(json, "number")).value_or(0);
  const sv title = rtk::json::as_str(index(json, "title")).value_or("???");
  const sv state = rtk::json::as_str(index(json, "state")).value_or("???");
  const sv author = rtk::json::as_str(index(json, "author", "login")).value_or("???");
  const sv url = rtk::json::as_str(index(json, "url")).value_or("");
  const sv mergeable = rtk::json::as_str(index(json, "mergeable")).value_or("UNKNOWN");

  const sv icon = state_icon(state);
  out += fmt::format("{} PR #{}: {}\n", icon, number, title);
  out += fmt::format("  {}\n", author);

  const sv mergeable_str = mergeable == "MERGEABLE" ? sv("[ok]")
                            : mergeable == "CONFLICTING" ? sv("[x]")
                                                         : sv("?");
  out += fmt::format("  {} | {}\n", state, mergeable_str);

  if (const rtk::json::Value::array_t* reviews =
          rtk::json::as_array(index(index(json, "reviews"), "nodes"))) {
    size_t approved = 0;
    size_t changes = 0;
    for (const rtk::json::Value& r : *reviews) {
      const std::optional<sv> review_state = rtk::json::as_str(index(r, "state"));
      if (review_state == "APPROVED") ++approved;
      if (review_state == "CHANGES_REQUESTED") ++changes;
    }
    if (approved > 0 || changes > 0) {
      out += fmt::format("  Reviews: {} approved, {} changes requested\n", approved, changes);
    }
  }

  if (const rtk::json::Value::array_t* checks =
          rtk::json::as_array(index(json, "statusCheckRollup"))) {
    const size_t total = checks->size();
    size_t passed = 0;
    size_t failed = 0;
    for (const rtk::json::Value& c : *checks) {
      if (rtk::json::as_str(index(c, "conclusion")) == "SUCCESS" ||
          rtk::json::as_str(index(c, "state")) == "SUCCESS") {
        ++passed;
      }
      if (rtk::json::as_str(index(c, "conclusion")) == "FAILURE" ||
          rtk::json::as_str(index(c, "state")) == "FAILURE") {
        ++failed;
      }
    }
    out += fmt::format("  Checks: {}/{} passed\n", passed, total);
    if (failed > 0) {
      out += fmt::format("  [warn] {} checks failed\n", failed);
    }
  }

  out += fmt::format("  {}\n", url);

  if (const std::optional<sv> body = rtk::json::as_str(index(json, "body"));
      body.has_value() && !body->empty()) {
    const std::string body_filtered = filter_markdown_body(*body);
    if (!body_filtered.empty()) {
      out.push_back('\n');
      for (sv line : rtk::str::lines(body_filtered)) {
        out += fmt::format("  {}\n", line);
      }
    } else {
      out += "\n  (body contained only badges/images/comments)\n";
    }
  }

  return out;
}

std::string format_pr_status_entry(const rtk::json::Value& pr) {
  if (rtk::json::is_null(pr)) {
    return std::string();
  }

  const int64_t number = rtk::json::as_i64(index(pr, "number")).value_or(0);
  const sv title = rtk::json::as_str(index(pr, "title")).value_or("???");
  const sv reviews = rtk::json::as_str(index(pr, "reviewDecision")).value_or("PENDING");
  std::string out =
      fmt::format("  #{} {} [{}]", number, rtk::core::utils::truncate(title, 50), reviews);

  if (const rtk::json::Value::array_t* checks =
          rtk::json::as_array(index(pr, "statusCheckRollup"))) {
    const size_t total = checks->size();
    if (total > 0) {
      size_t passed = 0;
      size_t failed = 0;
      for (const rtk::json::Value& c : *checks) {
        if (rtk::json::as_str(index(c, "conclusion")) == "SUCCESS" ||
            rtk::json::as_str(index(c, "state")) == "SUCCESS") {
          ++passed;
        }
        if (rtk::json::as_str(index(c, "conclusion")) == "FAILURE" ||
            rtk::json::as_str(index(c, "state")) == "FAILURE") {
          ++failed;
        }
      }

      out += fmt::format(" checks {}/{}", passed, total);
      if (failed > 0) {
        out += fmt::format(" fail {}", failed);
      }
    }
  }

  out.push_back('\n');
  return out;
}

std::string format_pr_status(const rtk::json::Value& json) {
  std::string out;

  if (!rtk::json::is_null(index(json, "currentBranch"))) {
    const std::string current_branch = format_pr_status_entry(index(json, "currentBranch"));
    if (!current_branch.empty()) {
      out += "Current Branch\n";
      out += current_branch;
      out.push_back('\n');
    }
  }

  if (const rtk::json::Value::array_t* created_by = rtk::json::as_array(index(json, "createdBy"))) {
    out += fmt::format("Your PRs ({}):\n", created_by->size());
    for (size_t i = 0; i < created_by->size() && i < 5; ++i) {
      const std::string entry = format_pr_status_entry((*created_by)[i]);
      if (!entry.empty()) {
        out += entry;
      }
    }
  }
  return out;
}

/// `#[derive(Clone, Copy, PartialEq, Eq)] enum PrCheckStatus`.
enum class PrCheckStatus {
  Passed,
  Failed,
  Pending,
  Other,
};

std::optional<std::tuple<std::string_view, std::string_view, PrCheckStatus>> parse_pr_check_line(
    sv line) {
  const std::vector<sv> fields = rtk::str::split(line, '\t');
  if (fields.size() < 2) return std::nullopt;
  const sv name = rtk::str::trim(fields[0]);
  sv status_field = rtk::str::trim(fields[1]);
  PrCheckStatus status;
  if (status_field == "pass") {
    status = PrCheckStatus::Passed;
  } else if (status_field == "fail") {
    status = PrCheckStatus::Failed;
  } else if (status_field == "pending" || status_field == "*") {
    status = PrCheckStatus::Pending;
  } else {
    // skipping, cancelled, and whatever a later gh adds. Counted rather than
    // dropped, so the totals add up to the checks gh listed and a cancelled
    // run cannot read as "nothing wrong".
    status = PrCheckStatus::Other;
  }
  const sv link = fields.size() > 3 ? rtk::str::trim(fields[3]) : sv();

  if (name.empty()) return std::nullopt;
  return std::make_tuple(name, link, status);
}

std::string format_pr_checks(std::string_view stdout_) {
  // `gh pr checks --watch` appends each poll's table when stdout is not a TTY.
  // Keep the latest row for each check so status transitions are reflected
  // without inflating the summary.
  struct Check {
    std::string name;
    std::string link;
    PrCheckStatus status = PrCheckStatus::Other;
    std::string line;
  };
  std::vector<Check> checks;
  for (sv line : rtk::str::lines(stdout_)) {
    const std::optional<std::tuple<sv, sv, PrCheckStatus>> parsed = parse_pr_check_line(line);
    if (!parsed.has_value()) {
      continue;
    }
    const auto& [name, link, status] = *parsed;

    auto existing = std::find_if(checks.begin(), checks.end(), [&](const Check& check) {
      return check.name == name && check.link == link;
    });
    if (existing != checks.end()) {
      existing->status = status;
      existing->line = std::string(rtk::str::trim(line));
    } else {
      checks.push_back(Check{std::string(name), std::string(link), status,
                             std::string(rtk::str::trim(line))});
    }
  }

  size_t passed = 0;
  size_t failed = 0;
  size_t pending = 0;
  for (const Check& check : checks) {
    if (check.status == PrCheckStatus::Passed) ++passed;
    if (check.status == PrCheckStatus::Failed) ++failed;
    if (check.status == PrCheckStatus::Pending) ++pending;
  }

  size_t other = 0;
  for (const Check& check : checks) {
    if (check.status == PrCheckStatus::Other) ++other;
  }

  std::string out;
  out += "CI Checks Summary:\n";
  out += fmt::format("  [ok] Passed: {}\n", passed);
  out += fmt::format("  [FAIL] Failed: {}\n", failed);
  if (pending > 0) {
    out += fmt::format("  [pending] Pending: {}\n", pending);
  }
  if (other > 0) {
    out += fmt::format("  [skip] Skipped/cancelled: {}\n", other);
  }
  if (failed > 0) {
    out += "\n  Failed checks:\n";
    for (const Check& check : checks) {
      if (check.status != PrCheckStatus::Failed) continue;
      out += fmt::format("    {}\n", check.line);
    }
  }
  return out;
}

std::string format_issue_list(const rtk::json::Value& json) {
  const rtk::json::Value::array_t* issues = rtk::json::as_array(json);
  if (issues == nullptr) {
    return std::string();
  }
  if (issues->empty()) {
    return "No Issues\n";
  }
  std::string out;
  out += "Issues\n";
  std::vector<std::string> all_lines;
  all_lines.reserve(issues->size());
  for (const rtk::json::Value& issue : *issues) {
    const int64_t number = rtk::json::as_i64(index(issue, "number")).value_or(0);
    const sv title = rtk::json::as_str(index(issue, "title")).value_or("???");
    const sv state = rtk::json::as_str(index(issue, "state")).value_or("???");
    const sv icon = state == "OPEN" ? sv("[open]") : sv("[closed]");
    all_lines.push_back(
        fmt::format("  {} #{} {}", icon, number, rtk::core::utils::truncate(title, 60)));
  }
  constexpr size_t MAX_LIST = rtk::core::truncate::CAP_LIST;
  for (size_t i = 0; i < all_lines.size() && i < MAX_LIST; ++i) {
    out += fmt::format("{}\n", all_lines[i]);
  }
  if (all_lines.size() > MAX_LIST) {
    out += fmt::format("  … +{} more\n", all_lines.size() - MAX_LIST);
    const std::string all_text = rtk::str::join(all_lines, "\n");
    const std::optional<std::string> hint =
        rtk::core::tee::force_tee_tail_hint(all_text, "gh-issues", MAX_LIST + 1);
    if (hint.has_value()) {
      out += fmt::format("  {}\n", *hint);
    }
  }
  return out;
}

std::string format_issue_view(const rtk::json::Value& json) {
  std::string out;
  const int64_t number = rtk::json::as_i64(index(json, "number")).value_or(0);
  const sv title = rtk::json::as_str(index(json, "title")).value_or("???");
  const sv state = rtk::json::as_str(index(json, "state")).value_or("???");
  const sv author = rtk::json::as_str(index(json, "author", "login")).value_or("???");
  const sv url = rtk::json::as_str(index(json, "url")).value_or("");

  const sv icon = state == "OPEN" ? sv("[open]") : sv("[closed]");
  out += fmt::format("{} Issue #{}: {}\n", icon, number, title);
  out += fmt::format("  Author: @{}\n", author);
  out += fmt::format("  Status: {}\n", state);
  out += fmt::format("  URL: {}\n", url);

  if (const std::optional<sv> body = rtk::json::as_str(index(json, "body"));
      body.has_value() && !body->empty()) {
    const std::string body_filtered = filter_markdown_body(*body);
    if (!body_filtered.empty()) {
      out += "\n  Description:\n";
      for (sv line : rtk::str::lines(body_filtered)) {
        out += fmt::format("    {}\n", line);
      }
    } else {
      out += "\n  Description: (body contained only badges/images/comments)\n";
    }
  }
  return out;
}

std::string format_run_list(const rtk::json::Value& json) {
  const rtk::json::Value::array_t* runs = rtk::json::as_array(json);
  if (runs == nullptr) {
    return std::string();
  }
  std::string out;
  out += "Workflow Runs\n";
  for (const rtk::json::Value& run : *runs) {
    const int64_t id = rtk::json::as_i64(index(run, "databaseId")).value_or(0);
    const sv name = rtk::json::as_str(index(run, "name")).value_or("???");
    const sv status = rtk::json::as_str(index(run, "status")).value_or("???");
    const sv conclusion = rtk::json::as_str(index(run, "conclusion")).value_or("");
    sv icon;
    if (conclusion == "success") {
      icon = "[ok]";
    } else if (conclusion == "failure") {
      icon = "[FAIL]";
    } else if (conclusion == "cancelled") {
      icon = "[X]";
    } else if (status == "in_progress") {
      icon = "[time]";
    } else {
      icon = "[pending]";
    }
    out += fmt::format("  {} {} [{}]\n", icon, rtk::core::utils::truncate(name, 50), id);
  }
  return out;
}

std::string format_run_view(std::string_view stdout_, std::string_view run_id) {
  std::string out;
  bool in_jobs = false;

  if (run_id.empty()) {
    out += "Workflow Run\n";
  } else {
    out += fmt::format("Workflow Run #{}\n", run_id);
  }
  for (sv line : rtk::str::lines(stdout_)) {
    if (rtk::str::contains(line, "JOBS")) {
      in_jobs = true;
    }
    if (in_jobs) {
      if (rtk::str::contains(line, U'\u2713') || rtk::str::contains(line, "success")) {
        continue;
      }
      if (rtk::str::contains(line, "[x]") || rtk::str::contains(line, "fail")) {
        out += fmt::format("  [FAIL] {}\n", rtk::str::trim(line));
      }
    } else if (rtk::str::contains(line, "Status:") || rtk::str::contains(line, "Conclusion:")) {
      out += fmt::format("  {}\n", rtk::str::trim(line));
    }
  }
  return out;
}

std::string format_repo_view(const rtk::json::Value& json) {
  std::string out;
  const sv name = rtk::json::as_str(index(json, "name")).value_or("???");
  const sv owner = rtk::json::as_str(index(json, "owner", "login")).value_or("???");
  const sv description = rtk::json::as_str(index(json, "description")).value_or("");
  const sv url = rtk::json::as_str(index(json, "url")).value_or("");
  const int64_t stars = rtk::json::as_i64(index(json, "stargazerCount")).value_or(0);
  const int64_t forks = rtk::json::as_i64(index(json, "forkCount")).value_or(0);
  const bool is_private = rtk::json::as_bool(index(json, "isPrivate")).value_or(false);
  const sv visibility = is_private ? sv("[private]") : sv("[public]");

  out += fmt::format("{}/{}\n", owner, name);
  out += fmt::format("  {}\n", visibility);
  if (!description.empty()) {
    out += fmt::format("  {}\n", rtk::core::utils::truncate(description, 80));
  }
  out += fmt::format("  {} stars | {} forks\n", stars, forks);
  out += fmt::format("  {}\n", url);
  return out;
}

}  // namespace detail

namespace {

rtk::Result<int32_t> list_prs(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.args({"pr", "list", "--json", "number,title,state,author,updatedAt"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return run_gh_json(std::move(cmd), "pr list", format_pr_list);
}

rtk::Result<int32_t> view_pr(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  // `gh pr view` without an identifier defaults to the PR for the current branch.
  auto [pr_number_opt, extra_args] = split_identifier(args, VIEW_GRAMMAR);
  if (should_passthrough_pr_view(extra_args)) {
    std::vector<std::string_view> base{"pr", "view"};
    if (pr_number_opt.has_value()) {
      base.push_back(*pr_number_opt);
    }
    return run_passthrough_with_extra("gh", base, extra_args);
  }
  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.args({"pr", "view"});
  if (pr_number_opt.has_value()) {
    cmd.arg(*pr_number_opt);
  }
  cmd.args({"--json", "number,title,state,author,body,url,mergeable,reviews,statusCheckRollup"});
  for (const std::string& arg : extra_args) {
    cmd.arg(arg);
  }
  std::string label;
  if (pr_number_opt.has_value()) {
    label = fmt::format("pr view {}", rtk::core::shell::quote_word(*pr_number_opt));
  } else {
    label = "pr view";
  }
  return run_gh_json(std::move(cmd), label, format_pr_view);
}

rtk::Result<int32_t> pr_checks(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  // `gh pr checks` without an identifier defaults to the PR for the current branch.
  auto [pr_number_opt, extra_args] = split_identifier(args, PR_CHECKS_GRAMMAR);
  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.args({"pr", "checks"});
  if (pr_number_opt.has_value()) {
    cmd.arg(*pr_number_opt);
  }
  for (const std::string& arg : extra_args) {
    cmd.arg(arg);
  }
  std::string label;
  if (pr_number_opt.has_value()) {
    label = fmt::format("pr checks {}", rtk::core::shell::quote_word(*pr_number_opt));
  } else {
    label = "pr checks";
  }
  return rtk::core::runner::run_filtered(
      std::move(cmd), "gh", label, [](sv stdout_) { return format_pr_checks(stdout_); },
      rtk::core::runner::RunOptions::stdout_only().no_trailing_newline());
}

rtk::Result<int32_t> pr_status(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  if (should_passthrough_pr_status(args)) {
    std::vector<std::string> passthrough_args;
    passthrough_args.reserve(args.size() + 1);
    passthrough_args.emplace_back("status");
    for (const std::string& arg : args) passthrough_args.push_back(arg);
    return run_passthrough("gh", "pr", passthrough_args);
  }

  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.args({"pr", "status", "--json", pr_status_json_fields()});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return run_gh_json(std::move(cmd), "pr status", format_pr_status);
}

rtk::Result<int32_t> pr_create(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.args({"pr", "create"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return rtk::core::runner::run_filtered(
      std::move(cmd), "gh", "pr create",
      [](sv stdout_) {
        const sv url = rtk::str::trim(stdout_);
        const std::vector<sv> pieces = rtk::str::rsplit(url, '/');
        const sv pr_num = pieces.empty() ? sv() : pieces[0];
        bool all_digits = !pr_num.empty();
        for (char32_t c : rtk::str::chars(pr_num)) {
          if (!rtk::str::is_ascii_digit(c)) {
            all_digits = false;
            break;
          }
        }
        std::string detail;
        if (all_digits) {
          detail = fmt::format("#{} {}", pr_num, url);
        } else {
          detail = std::string(url);
        }
        return rtk::core::utils::ok_confirmation("created", detail);
      },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure());
}

rtk::Result<int32_t> pr_merge(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  // gh pr merge is a destructive action — pass through the real output
  // so the user (or AI agent) sees exactly what happened.
  std::vector<std::string> merged;
  merged.reserve(args.size() + 1);
  merged.emplace_back("merge");
  for (const std::string& arg : args) merged.push_back(arg);
  return run_passthrough("gh", "pr", merged);
}

rtk::Result<int32_t> pr_diff(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  const bool no_compact = std::any_of(args.begin(), args.end(),
                                      [](const std::string& a) { return a == "--no-compact"; });
  std::vector<std::string> gh_args;
  gh_args.reserve(args.size());
  for (const std::string& a : args) {
    if (a != "--no-compact") gh_args.push_back(a);
  }
  if (no_compact || has_non_diff_format_flag(gh_args)) {
    return run_passthrough_with_extra("gh", {"pr", "diff"}, gh_args);
  }
  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.args({"pr", "diff"});
  for (const std::string& arg : gh_args) {
    cmd.arg(arg);
  }
  return rtk::core::runner::run_filtered(
      std::move(cmd), "gh", "pr diff",
      [](sv raw) {
        if (rtk::str::trim(raw).empty()) {
          return std::string("No diff");
        }
#ifdef RTK_GH_HAVE_GIT_CMD
        return rtk::cmds::git::git_cmd::compact_diff(raw, 500);
#else
        // `cmds::git::git_cmd::compact_diff` has no C++ translation yet, so the diff is
        // shown whole where Rust would fold it to its headers and changed lines. The moment
        // that header lands this branch compiles the Rust call instead.
        return std::string(raw);
#endif
      },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure());
}

rtk::Result<int32_t> pr_action(std::string_view action, const std::vector<std::string>& args,
                               uint8_t /*verbose*/,
                               const rtk::core::arg_tokenizer::Grammar& grammar) {
  const std::string& subcmd = args[0];
  const std::string pr_num = action_target(tail(args, 1), grammar);
  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.arg("pr");
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  const std::string action_owned(action);
  return rtk::core::runner::run_filtered(
      std::move(cmd), "gh", fmt::format("pr {}", subcmd),
      [action_owned, pr_num](sv /*stdout_*/) {
        return rtk::core::utils::ok_confirmation(action_owned, pr_num);
      },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure());
}

rtk::Result<int32_t> run_api(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  // gh api is an explicit/advanced command — the user knows what they asked for.
  // Converting JSON to a schema destroys all values and forces Claude to re-fetch.
  // Passthrough preserves the full response and tracks metrics at 0% savings.
  return run_passthrough("gh", "api", args);
}

rtk::Result<int32_t> run_pr(const std::vector<std::string>& args, uint8_t verbose) {
  if (args.empty()) {
    return run_passthrough("gh", "pr", args);
  }

  const std::string& verb = args[0];
  if (verb == "list") return list_prs(tail(args, 1), verbose);
  if (verb == "view") return view_pr(tail(args, 1), verbose);
  if (verb == "checks") return pr_checks(tail(args, 1), verbose);
  if (verb == "status") return pr_status(tail(args, 1), verbose);
  if (verb == "create") return pr_create(tail(args, 1), verbose);
  if (verb == "merge") return pr_merge(tail(args, 1), verbose);
  if (verb == "diff") return pr_diff(tail(args, 1), verbose);
  if (verb == "comment") return pr_action("commented", args, verbose, PR_COMMENT_GRAMMAR);
  if (verb == "edit") return pr_action("edited", args, verbose, PR_EDIT_GRAMMAR);
  return run_passthrough("gh", "pr", args);
}

rtk::Result<int32_t> list_issues(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.args({"issue", "list", "--json", "number,title,state,author"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return run_gh_json(std::move(cmd), "issue list", format_issue_list);
}

rtk::Result<int32_t> view_issue(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  // Let gh emit its own error message when the identifier is missing rather than pre-rejecting.
  auto [issue_number_opt, extra_args] = split_identifier(args, VIEW_GRAMMAR);
  if (should_passthrough_issue_view(extra_args)) {
    std::vector<std::string_view> base{"issue", "view"};
    if (issue_number_opt.has_value()) {
      base.push_back(*issue_number_opt);
    }
    return run_passthrough_with_extra("gh", base, extra_args);
  }
  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.args({"issue", "view"});
  if (issue_number_opt.has_value()) {
    cmd.arg(*issue_number_opt);
  }
  cmd.args({"--json", "number,title,state,author,body,url"});
  for (const std::string& arg : extra_args) {
    cmd.arg(arg);
  }
  std::string label;
  if (issue_number_opt.has_value()) {
    label = fmt::format("issue view {}", rtk::core::shell::quote_word(*issue_number_opt));
  } else {
    label = "issue view";
  }
  return run_gh_json(std::move(cmd), label, format_issue_view);
}

rtk::Result<int32_t> run_issue(const std::vector<std::string>& args, uint8_t verbose) {
  if (args.empty()) {
    return run_passthrough("gh", "issue", args);
  }

  const std::string& verb = args[0];
  if (verb == "list") return list_issues(tail(args, 1), verbose);
  if (verb == "view") return view_issue(tail(args, 1), verbose);
  return run_passthrough("gh", "issue", args);
}

rtk::Result<int32_t> list_runs(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.args({"run", "list", "--json", "databaseId,name,status,conclusion,createdAt"});
  cmd.arg("--limit").arg("10");
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return run_gh_json(std::move(cmd), "run list", format_run_list);
}

rtk::Result<int32_t> view_run(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  // `gh run view` without an identifier opens an interactive picker — defer to gh.
  auto [run_id_opt, extra_args] = split_identifier(args, RUN_VIEW_GRAMMAR);
  if (should_passthrough_run_view(extra_args)) {
    std::vector<std::string_view> base{"run", "view"};
    if (run_id_opt.has_value()) {
      base.push_back(*run_id_opt);
    }
    return run_passthrough_with_extra("gh", base, extra_args);
  }
  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.args({"run", "view"});
  if (run_id_opt.has_value()) {
    cmd.arg(*run_id_opt);
  }
  for (const std::string& arg : extra_args) {
    cmd.arg(arg);
  }
  std::string label;
  if (run_id_opt.has_value()) {
    label = fmt::format("run view {}", rtk::core::shell::quote_word(*run_id_opt));
  } else {
    label = "run view";
  }
  const std::string run_id_owned = run_id_opt.value_or(std::string());
  return rtk::core::runner::run_filtered(
      std::move(cmd), "gh", label,
      [run_id_owned](sv stdout_) { return format_run_view(stdout_, run_id_owned); },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure().no_trailing_newline());
}

rtk::Result<int32_t> run_workflow(const std::vector<std::string>& args, uint8_t verbose) {
  if (args.empty()) {
    return run_passthrough("gh", "run", args);
  }

  const std::string& verb = args[0];
  if (verb == "list") return list_runs(tail(args, 1), verbose);
  if (verb == "view") return view_run(tail(args, 1), verbose);
  return run_passthrough("gh", "run", args);
}

rtk::Result<int32_t> run_repo(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  std::string_view subcommand = "view";
  std::vector<std::string> rest_args = args;
  if (!args.empty()) {
    subcommand = args[0];
    rest_args = tail(args, 1);
  }
  if (subcommand != "view") {
    return run_passthrough("gh", "repo", args);
  }
  rtk::Command cmd = rtk::core::utils::resolved_command("gh");
  cmd.arg("repo").arg("view");
  for (const std::string& arg : rest_args) {
    cmd.arg(arg);
  }
  cmd.args({"--json", "name,owner,description,url,stargazerCount,forkCount,isPrivate"});
  return run_gh_json(std::move(cmd), "repo view", format_repo_view);
}

}  // namespace

rtk::Result<int32_t> run(std::string_view subcommand, const std::vector<std::string>& args,
                         uint8_t verbose) {
  // clap carves `subcommand` out of the same trailing region as `args`, so the stripped `--`
  // has to be restored over the whole region — over `args` alone it lands one token off.
  std::vector<std::string> region;
  region.reserve(args.size() + 1);
  region.emplace_back(subcommand);
  for (const std::string& arg : args) region.push_back(arg);
  region = rtk::core::args_utils::restore_double_dash(region);

  // Only rtk's own terminator reaches the head of that region — trailing_var_arg keeps every
  // later `--` — and gh rejects one it never got: `gh -- pr view` and `gh api -- r --jq .n`.
  std::optional<size_t> rtk_terminator;
  for (const rtk::core::arg_tokenizer::Token& t : rtk::core::arg_tokenizer::tokenize(region)) {
    if (t.kind == rtk::core::arg_tokenizer::TokenKind::DashDash && t.source_index <= 1) {
      rtk_terminator = t.source_index;
      break;
    }
  }
  if (rtk_terminator.has_value()) {
    region.erase(region.begin() + static_cast<std::ptrdiff_t>(*rtk_terminator));
  }

  // A second `--` still ahead of the subcommand leaves nothing to dispatch on: forward the
  // region verbatim and let gh answer.
  const std::optional<std::pair<std::string, std::vector<std::string>>> split =
      split_gh_region(region);
  if (!split.has_value()) {
    return run_passthrough_with_extra("gh", {}, region);
  }
  const std::string& head = split->first;
  const std::vector<std::string>& rest = split->second;

  // When user explicitly passes --json, they want raw gh JSON output, not RTK filtering
  if (has_json_flag(rest)) {
    return run_passthrough("gh", head, rest);
  }

  if (head == "pr") return run_pr(rest, verbose);
  if (head == "issue") return run_issue(rest, verbose);
  if (head == "run") return run_workflow(rest, verbose);
  if (head == "repo") return run_repo(rest, verbose);
  if (head == "api") return run_api(rest, verbose);
  // Unknown subcommand, pass through
  return run_passthrough("gh", head, rest);
}

}  // namespace rtk::cmds::git::gh_cmd
