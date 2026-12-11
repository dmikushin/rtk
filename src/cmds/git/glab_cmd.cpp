//! GitLab CLI (glab) command output compression.
//!
//! Translated from src/cmds/git/glab_cmd.rs.

#include "cmds/git/glab_cmd.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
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

// `cmds::git::git_cmd::compact_diff` (`glab mr diff`'s compactor) has no C++ header yet; the
// block takes effect the moment it lands, and the call site says what is shown until then.
#if __has_include("cmds/git/git_cmd.hpp")
#include "cmds/git/git_cmd.hpp"
#define RTK_GLAB_HAVE_GIT_CMD 1
#endif

namespace rtk::cmds::git::glab_cmd {

namespace {

using rtk::str::sv;

// The Regex statics Rust declares at the top of the file (`LazyLock<Regex>`).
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
const rtk::Regex& MR_URL_RE() {
  static const rtk::Regex re(R"(/-/merge_requests/(\d+))");
  return re;
}
/// Match GitLab CI section markers: section_start/end:timestamp:name[0K
const rtk::Regex& SECTION_MARKER_RE() {
  static const rtk::Regex re(R"(section_(?:start|end):\d+:[a-z0-9_]+(?:\x1b\[0K|\[0K)*)");
  return re;
}
/// Match bare bracket ANSI-like codes without ESC prefix: [0K, [0;m, [36;1m, etc.
const rtk::Regex& BARE_ANSI_RE() {
  static const rtk::Regex re(R"(\[[\d;]+[A-Za-z])");
  return re;
}

/// `value[key]` for serde_json's `Index<&str>`: a miss, or a non-object, reads as `Null`
/// rather than throwing.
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

/// `&args[i..]`: every handler below takes the remainder after the word that selected it.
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

template <typename F>
rtk::Result<int32_t> run_glab_json(rtk::Command cmd, sv label, F filter_fn) {
  /// Run a glab command that emits JSON and filter through `filter_fn`.
  /// On JSON parse failure (glab returns plain text for empty results),
  /// fall back to the raw stdout.
  const std::function<std::string(sv)> filter = [filter_fn = std::move(filter_fn)](sv stdout_) {
    rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(stdout_);
    if (parsed.is_ok()) return filter_fn(parsed.value());
    return std::string(stdout_);
  };
  return rtk::core::runner::run_filtered(
      std::move(cmd), "glab", label, filter,
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure().no_trailing_newline());
}

rtk::Result<int32_t> run_mr(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> run_issue(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> run_ci(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> run_release(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> run_api(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> mr_list(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> mr_view(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> mr_create(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> mr_diff(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> mr_action(std::string_view subcmd, std::string_view label,
                               const std::vector<std::string>& args, uint8_t verbose,
                               const rtk::core::arg_tokenizer::Grammar& grammar);

rtk::Result<int32_t> issue_list(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> issue_view(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> ci_list(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> ci_status(const std::vector<std::string>& args, uint8_t verbose);
rtk::Result<int32_t> ci_trace(const std::vector<std::string>& args);

rtk::Result<int32_t> release_list(const std::vector<std::string>& args);
rtk::Result<int32_t> release_view(const std::vector<std::string>& args);

rtk::Result<int32_t> run_passthrough(sv cmd, sv subcommand,
                                     const std::vector<std::string>& args) {
  std::vector<std::string> os_args;
  os_args.reserve(args.size() + 1);
  os_args.emplace_back(subcommand);
  for (const std::string& arg : args) os_args.push_back(arg);
  return rtk::core::runner::run_passthrough(cmd, os_args, 0);
}

rtk::Result<int32_t> run_passthrough_with_extra(sv cmd,
                                                const std::vector<std::string_view>& base_args,
                                                const std::vector<std::string>& extra_args) {
  std::vector<std::string> os_args;
  os_args.reserve(base_args.size() + extra_args.size());
  for (sv word : base_args) os_args.emplace_back(word);
  for (const std::string& arg : extra_args) os_args.push_back(arg);
  return rtk::core::runner::run_passthrough(cmd, os_args, 0);
}

}  // namespace

namespace detail {

/// Splits a restored `glab` region back into subcommand and remainder, the way clap did before
/// the `--` came back: a leading token that is neither a flag nor the boundary.
std::optional<std::pair<std::string, std::vector<std::string>>> split_glab_region(
    const std::vector<std::string>& region) {
  const std::vector<rtk::core::arg_tokenizer::Token> tokens =
      rtk::core::arg_tokenizer::tokenize(region);
  if (!tokens.empty() && tokens[0].kind == rtk::core::arg_tokenizer::TokenKind::Positional) {
    return std::make_pair(region[0], tail(region, 1));
  }
  return std::nullopt;
}

/// Filter markdown body to remove noise while preserving meaningful content.
/// Removes HTML comments, badge lines, image-only lines, horizontal rules,
/// and collapses excessive blank lines. Preserves code blocks untouched.
std::string filter_markdown_body(std::string_view body) {
  if (body.empty()) {
    return std::string();
  }

  std::string result;
  sv remaining = body;

  while (true) {
    std::optional<size_t> fence_pos = rtk::str::find(remaining, "```");
    if (!fence_pos.has_value()) fence_pos = rtk::str::find(remaining, "~~~");
    sv fence;
    if (fence_pos.has_value()) {
      fence = remaining.substr(*fence_pos).starts_with("```") ? sv("```") : sv("~~~");
    }

    if (fence_pos.has_value()) {
      const size_t start = *fence_pos;
      const sv before = remaining.substr(0, start);
      result += filter_markdown_segment(before);

      const size_t after_open = start + fence.size();
      const std::optional<size_t> newline = rtk::str::find(remaining.substr(after_open), '\n');
      const size_t code_start = newline.has_value() ? after_open + *newline + 1 : remaining.size();

      const std::optional<size_t> close = rtk::str::find(remaining.substr(code_start), fence);
      const std::optional<size_t> close_pos =
          close.has_value() ? std::optional<size_t>(code_start + *close + fence.size())
                            : std::nullopt;

      if (close_pos.has_value()) {
        const size_t end = *close_pos;
        result += remaining.substr(start, end - start);
        const std::optional<size_t> after = rtk::str::find(remaining.substr(end), '\n');
        const size_t after_close = after.has_value() ? end + *after + 1 : remaining.size();
        result += remaining.substr(end, after_close - end);
        remaining = remaining.substr(after_close);
      } else {
        result += remaining.substr(start);
        remaining = sv();
      }
    } else {
      result += filter_markdown_segment(remaining);
      break;
    }
  }

  return std::string(rtk::str::trim(result));
}

/// State icon for MR/issue states (glab uses lowercase).
std::string_view state_icon(std::string_view state) {
  if (state == "opened") return "[open]";
  if (state == "merged") return "[merged]";
  if (state == "closed") return "[closed]";
  return "?";
}

/// Pipeline status icon: text tags for parity with `gh_cmd.rs` (avoids
/// multi-byte terminal rendering quirks; aligns with the rest of the codebase).
std::string_view pipeline_icon(std::string_view status) {
  if (status == "success") return "[ok]";
  if (status == "failed") return "[fail]";
  if (status == "canceled" || status == "cancelled") return "[cancel]";
  if (status == "running") return "[run]";
  if (status == "pending") return "[pend]";
  if (status == "skipped") return "[skip]";
  return "?";
}

/// Extract MR number from glab output URL or text.
std::optional<std::string> extract_mr_number(std::string_view text) {
  const std::optional<rtk::Captures> caps = MR_URL_RE().captures(text);
  if (!caps.has_value()) return std::nullopt;
  const std::optional<rtk::Match> group = caps->get(1);
  if (!group.has_value()) return std::nullopt;
  return std::string(group->as_str());
}

/// Check if user explicitly requested JSON/custom output format.
/// When present, passthrough to avoid double JSON injection. `--jq` counts: its result is the
/// user's own projection, and reformatting it as an MR would print a summary of fields the
/// projection does not have.
bool has_output_flag(const std::vector<std::string>& args) {
  return std::any_of(args.begin(), args.end(), [](const std::string& a) {
    return a == "--output" || a == "-F" || a == "--json" || a == "--jq";
  });
}

/// Check if view subcommand should passthrough (--web, --comments, etc.).
bool should_passthrough_view(const std::vector<std::string>& extra_args) {
  return std::any_of(extra_args.begin(), extra_args.end(), [](const std::string& a) {
    return a == "--web" || a == "--comments" || a == "--output" || a == "-F";
  });
}

/// Splits `args` into the MR/issue identifier — the first free positional under `grammar` —
/// and everything else, verbatim and in order. glab keeps reading positionals past `--`
/// (`glab mr view -- 42` views MR 42), so the search reaches past the boundary, but only while
/// the boundary escapes a lone token that is not itself flag-shaped.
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
  // trailed it, so reach past the boundary only where that is a no-op: one token, still read
  // as a positional once unescaped. Anything else glab rejects on arity whatever rtk sends.
  std::vector<rtk::core::arg_tokenizer::Token> searchable;
  const std::optional<size_t> boundary = rtk::core::arg_tokenizer::dashdash_index(tokens);
  if (boundary.has_value() &&
      !escapes_a_bare_positional(
          args, std::vector<rtk::core::arg_tokenizer::Token>(
                    tokens.begin() + static_cast<std::ptrdiff_t>(*boundary) + 1, tokens.end()))) {
    searchable.assign(tokens.begin(), tokens.begin() + static_cast<std::ptrdiff_t>(*boundary));
  } else {
    searchable = tokens;
  }

  std::optional<size_t> id_index;
  for (const rtk::core::arg_tokenizer::Token& token : searchable) {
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

/// Format MR list JSON into compact output (pure function, testable).
std::string format_mr_list(const rtk::json::Value& json) {
  const rtk::json::Value::array_t* mrs = rtk::json::as_array(json);
  if (mrs == nullptr) {
    return std::string();
  }
  if (mrs->empty()) {
    return "No Merge Requests\n";
  }

  std::string filtered;
  filtered += "Merge Requests\n";

  std::vector<std::string> all_lines;
  all_lines.reserve(mrs->size());
  for (const rtk::json::Value& mr : *mrs) {
    const int64_t iid = rtk::json::as_i64(index(mr, "iid")).value_or(0);
    const sv title = rtk::json::as_str(index(mr, "title")).value_or("???");
    const sv state = rtk::json::as_str(index(mr, "state")).value_or("???");
    const sv author = rtk::json::as_str(index(mr, "author", "username")).value_or("???");
    const sv icon = state_icon(state);
    all_lines.push_back(fmt::format("  {} !{} {} ({})", icon, iid,
                                    rtk::core::utils::truncate(title, 60), author));
  }
  constexpr size_t MAX_LIST = rtk::core::truncate::CAP_LIST;
  for (size_t i = 0; i < all_lines.size() && i < MAX_LIST; ++i) {
    filtered += fmt::format("{}\n", all_lines[i]);
  }
  if (all_lines.size() > MAX_LIST) {
    filtered += fmt::format("  … +{} more\n", all_lines.size() - MAX_LIST);
    const std::string all_text = rtk::str::join(all_lines, "\n");
    const std::optional<std::string> hint =
        rtk::core::tee::force_tee_tail_hint(all_text, "glab-mrs", MAX_LIST + 1);
    if (hint.has_value()) {
      filtered += fmt::format("  {}\n", *hint);
    }
  }

  return filtered;
}

/// Format MR view JSON into compact output (pure function, testable).
std::string format_mr_view(const rtk::json::Value& json) {
  const int64_t iid = rtk::json::as_i64(index(json, "iid")).value_or(0);
  const sv title = rtk::json::as_str(index(json, "title")).value_or("???");
  const sv state = rtk::json::as_str(index(json, "state")).value_or("???");
  const sv author = rtk::json::as_str(index(json, "author", "username")).value_or("???");
  const sv web_url = rtk::json::as_str(index(json, "web_url")).value_or("");
  const sv merge_status = rtk::json::as_str(index(json, "merge_status")).value_or("unknown");
  const sv source_branch = rtk::json::as_str(index(json, "source_branch")).value_or("???");
  const sv target_branch = rtk::json::as_str(index(json, "target_branch")).value_or("???");

  const sv icon = state_icon(state);

  std::string filtered;
  filtered += fmt::format("{} MR !{}: {}\n", icon, iid, title);
  filtered += fmt::format("  {}\n", author);

  const sv mergeable_str = merge_status == "can_be_merged" ? sv("[ok]")
                            : merge_status == "cannot_be_merged" ? sv("[conflict]")
                                                                 : sv("[?]");
  filtered += fmt::format("  {} | {}\n", state, mergeable_str);
  filtered += fmt::format("  {} -> {}\n", source_branch, target_branch);

  if (const rtk::json::Value::array_t* labels = rtk::json::as_array(index(json, "labels"))) {
    std::vector<sv> joined;
    for (const rtk::json::Value& v : *labels) {
      const std::optional<sv> text = rtk::json::as_str(v);
      if (text.has_value()) joined.push_back(*text);
    }
    if (!joined.empty()) {
      filtered += fmt::format("  Labels: {}\n", rtk::str::join(joined, ", "));
    }
  }

  if (const rtk::json::Value::array_t* reviewers = rtk::json::as_array(index(json, "reviewers"))) {
    std::vector<std::string> names;
    for (const rtk::json::Value& r : *reviewers) {
      const std::optional<sv> username = rtk::json::as_str(index(r, "username"));
      if (username.has_value()) names.push_back(fmt::format("@{}", *username));
    }
    if (!names.empty()) {
      filtered += fmt::format("  Reviewers: {}\n", rtk::str::join(names, ", "));
    }
  }

  const rtk::json::Value* pipeline = rtk::json::get(json, "head_pipeline");
  if (pipeline != nullptr && !rtk::json::is_null(*pipeline)) {
    const sv pipeline_status = rtk::json::as_str(index(*pipeline, "status")).value_or("unknown");
    const sv p_icon = pipeline_icon(pipeline_status);
    filtered += fmt::format("  Pipeline: {} {}\n", p_icon, pipeline_status);
  }

  filtered += fmt::format("  {}\n", web_url);

  if (const std::optional<sv> desc = rtk::json::as_str(index(json, "description"));
      desc.has_value() && !desc->empty()) {
    const std::string desc_filtered = filter_markdown_body(*desc);
    if (!desc_filtered.empty()) {
      filtered.push_back('\n');
      for (sv line : rtk::str::lines(desc_filtered)) {
        filtered += fmt::format("  {}\n", line);
      }
    }
  }

  return filtered;
}

/// Format issue list JSON into compact output (pure function, testable).
std::string format_issue_list(const rtk::json::Value& json) {
  const rtk::json::Value::array_t* issues = rtk::json::as_array(json);
  if (issues == nullptr) {
    return std::string();
  }
  if (issues->empty()) {
    return "No Issues\n";
  }

  std::string filtered;
  filtered += "Issues\n";

  std::vector<std::string> all_lines;
  all_lines.reserve(issues->size());
  for (const rtk::json::Value& issue : *issues) {
    const int64_t iid = rtk::json::as_i64(index(issue, "iid")).value_or(0);
    const sv title = rtk::json::as_str(index(issue, "title")).value_or("???");
    const sv state = rtk::json::as_str(index(issue, "state")).value_or("???");
    const sv icon = state == "opened" ? sv("[open]") : sv("[closed]");
    all_lines.push_back(
        fmt::format("  {} #{} {}", icon, iid, rtk::core::utils::truncate(title, 60)));
  }
  constexpr size_t MAX_LIST = rtk::core::truncate::CAP_LIST;
  for (size_t i = 0; i < all_lines.size() && i < MAX_LIST; ++i) {
    filtered += fmt::format("{}\n", all_lines[i]);
  }
  if (all_lines.size() > MAX_LIST) {
    filtered += fmt::format("  … +{} more\n", all_lines.size() - MAX_LIST);
    const std::string all_text = rtk::str::join(all_lines, "\n");
    const std::optional<std::string> hint =
        rtk::core::tee::force_tee_tail_hint(all_text, "glab-issues", MAX_LIST + 1);
    if (hint.has_value()) {
      filtered += fmt::format("  {}\n", *hint);
    }
  }

  return filtered;
}

/// Format issue view JSON into compact output (pure function, testable).
std::string format_issue_view(const rtk::json::Value& json) {
  const int64_t iid = rtk::json::as_i64(index(json, "iid")).value_or(0);
  const sv title = rtk::json::as_str(index(json, "title")).value_or("???");
  const sv state = rtk::json::as_str(index(json, "state")).value_or("???");
  const sv author = rtk::json::as_str(index(json, "author", "username")).value_or("???");
  const sv web_url = rtk::json::as_str(index(json, "web_url")).value_or("");

  const sv icon = state == "opened" ? sv("[open]") : sv("[closed]");

  std::string filtered;
  filtered += fmt::format("{} Issue #{}: {}\n", icon, iid, title);
  filtered += fmt::format("  Author: @{}\n", author);
  filtered += fmt::format("  Status: {}\n", state);
  filtered += fmt::format("  URL: {}\n", web_url);

  if (const std::optional<sv> desc = rtk::json::as_str(index(json, "description"));
      desc.has_value() && !desc->empty()) {
    const std::string desc_filtered = filter_markdown_body(*desc);
    if (!desc_filtered.empty()) {
      filtered += "\n  Description:\n";
      for (sv line : rtk::str::lines(desc_filtered)) {
        filtered += fmt::format("    {}\n", line);
      }
    }
  }

  return filtered;
}

/// Format CI list JSON into compact output (pure function, testable).
std::string format_ci_list(const rtk::json::Value& json) {
  const rtk::json::Value::array_t* pipelines = rtk::json::as_array(json);
  if (pipelines == nullptr) {
    return std::string();
  }
  if (pipelines->empty()) {
    return "No Pipelines\n";
  }

  std::string filtered;
  filtered += "Pipelines\n";
  std::vector<std::string> all_lines;
  all_lines.reserve(pipelines->size());
  for (const rtk::json::Value& pipeline : *pipelines) {
    const int64_t id = rtk::json::as_i64(index(pipeline, "id")).value_or(0);
    const sv status = rtk::json::as_str(index(pipeline, "status")).value_or("???");
    const sv ref_name = rtk::json::as_str(index(pipeline, "ref")).value_or("???");
    const sv icon = pipeline_icon(status);
    all_lines.push_back(fmt::format("  {} #{} {} ({})", icon, id, status, ref_name));
  }
  constexpr size_t MAX_CI_LIST = rtk::core::truncate::CAP_WARNINGS;
  for (size_t i = 0; i < all_lines.size() && i < MAX_CI_LIST; ++i) {
    filtered += fmt::format("{}\n", all_lines[i]);
  }
  if (all_lines.size() > MAX_CI_LIST) {
    filtered += fmt::format("  … +{} more\n", all_lines.size() - MAX_CI_LIST);
    const std::string all_text = rtk::str::join(all_lines, "\n");
    const std::optional<std::string> hint =
        rtk::core::tee::force_tee_tail_hint(all_text, "glab-pipelines", MAX_CI_LIST + 1);
    if (hint.has_value()) {
      filtered += fmt::format("  {}\n", *hint);
    }
  }
  return filtered;
}

/// Format `glab ci status` text output (English keyword parsing, raw fallback).
/// Returns the raw input when no status keyword is recognized on any line
/// (e.g. non-English locale).
std::string format_ci_status(std::string_view raw) {
  std::string filtered;
  bool any_keyword_matched = false;
  for (sv line : rtk::str::lines(raw)) {
    const sv trimmed = rtk::str::trim(line);
    if (trimmed.empty()) {
      continue;
    }
    sv icon;
    if (rtk::str::contains(trimmed, "passed") || rtk::str::contains(trimmed, "success")) {
      icon = pipeline_icon("success");
    } else if (rtk::str::contains(trimmed, "failed")) {
      icon = pipeline_icon("failed");
    } else if (rtk::str::contains(trimmed, "running")) {
      icon = pipeline_icon("running");
    } else if (rtk::str::contains(trimmed, "pending")) {
      icon = pipeline_icon("pending");
    } else if (rtk::str::contains(trimmed, "canceled") || rtk::str::contains(trimmed, "cancelled")) {
      icon = pipeline_icon("canceled");
    } else {
      icon = sv();
    }

    if (!icon.empty()) {
      any_keyword_matched = true;
      filtered += fmt::format("{} {}\n", icon, trimmed);
    } else {
      filtered += fmt::format("  {}\n", trimmed);
    }
  }

  if (!any_keyword_matched) {
    // Non-English locale or unrecognized format — preserve raw output verbatim.
    return std::string(raw);
  }
  return filtered;
}

/// Filter CI job trace output: strip ANSI codes, section markers, and runner
/// boilerplate. Keep warnings, errors, and build output.
std::string filter_ci_trace(std::string_view raw) {
  const std::string stripped = rtk::core::utils::strip_ansi(raw);
  const std::string cleaned = BARE_ANSI_RE().replace_all(stripped, "");
  const std::string marked = SECTION_MARKER_RE().replace_all(cleaned, "");

  std::string filtered;

  for (sv line : rtk::str::lines(marked)) {
    const sv trimmed = rtk::str::trim(line);

    if (trimmed.empty()) {
      continue;
    }

    // Skip runner boilerplate
    if (rtk::str::starts_with(trimmed, "Running with gitlab-runner") ||
        (rtk::str::starts_with(trimmed, "on ") && rtk::str::contains(trimmed, "system ID:")) ||
        rtk::str::starts_with(trimmed, "Using Docker executor") ||
        rtk::str::starts_with(trimmed, "Using Shell") ||
        rtk::str::starts_with(trimmed, "Running on runner-") ||
        rtk::str::starts_with(trimmed, "Running on ") ||
        rtk::str::starts_with(trimmed, "Preparing the") ||
        rtk::str::starts_with(trimmed, "Preparing environment") ||
        rtk::str::starts_with(trimmed, "Getting source from") ||
        rtk::str::starts_with(trimmed, "Resolving secrets") ||
        rtk::str::starts_with(trimmed, "Cleaning up") ||
        rtk::str::starts_with(trimmed, "Uploading artifacts") ||
        rtk::str::starts_with(trimmed, "Downloading artifacts") ||
        rtk::str::starts_with(trimmed, "Runtime platform")) {
      continue;
    }

    // Skip git fetch / checkout boilerplate
    if (rtk::str::starts_with(trimmed, "Fetching changes with git") ||
        rtk::str::starts_with(trimmed, "Initialized empty Git") ||
        rtk::str::starts_with(trimmed, "Created fresh repository") ||
        rtk::str::starts_with(trimmed, "Checking out ") ||
        rtk::str::starts_with(trimmed, "Skipping Git submodules")) {
      continue;
    }

    filtered += trimmed;
    filtered.push_back('\n');
  }

  return filtered;
}

/// Format `glab release list` tab-separated output into compact form.
/// Input format: "Name\tTag\tCreated\n" header + data rows.
std::optional<std::string> format_release_list(std::string_view raw) {
  const std::vector<sv> lines = rtk::str::lines(raw);
  size_t next = 0;
  std::string filtered;

  // Skip "Showing N releases..." preamble and blank lines
  while (next < lines.size()) {
    const sv trimmed = rtk::str::trim(lines[next]);
    if (rtk::str::starts_with(trimmed, "Name\t") || rtk::str::starts_with(trimmed, "NAME\t")) {
      ++next;  // consume header
      break;
    }
    ++next;
  }

  filtered += "Releases\n";

  size_t count = 0;
  for (; next < lines.size(); ++next) {
    const sv trimmed = rtk::str::trim(lines[next]);
    if (trimmed.empty()) {
      continue;
    }

    const std::vector<sv> parts = rtk::str::split(trimmed, '\t');
    if (parts.size() < 3) {
      continue;
    }

    const sv name = rtk::str::trim(parts[0]);
    const sv tag = rtk::str::trim(parts[1]);
    const sv created = rtk::str::trim(parts[2]);

    if (name == tag) {
      filtered += fmt::format("  {} ({})\n", name, created);
    } else {
      filtered += fmt::format("  {} [{}] ({})\n", name, tag, created);
    }

    ++count;
    if (count >= 20) {
      break;
    }
  }

  if (count == 0) {
    return std::nullopt;
  }

  return filtered;
}

/// Filter release view output: strip SOURCES block, image lines, HTML comments,
/// horizontal rules, and collapse blank lines.
std::string filter_release_view(std::string_view raw) {
  std::string filtered;
  bool in_sources = false;

  for (sv line : rtk::str::lines(raw)) {
    const sv trimmed = rtk::str::trim(line);

    // Skip SOURCES section (archive download URLs)
    if (trimmed == "SOURCES") {
      in_sources = true;
      continue;
    }
    if (in_sources) {
      if (rtk::str::starts_with(trimmed, "http://") ||
          rtk::str::starts_with(trimmed, "https://")) {
        continue;
      }
      in_sources = false;
    }

    // Strip image-only lines
    if (rtk::str::starts_with(trimmed, "![") && rtk::str::ends_with(trimmed, ")") &&
        rtk::str::contains(trimmed, "](")) {
      continue;
    }
    // Strip glab's "Image: name → url" rendering
    if (rtk::str::starts_with(trimmed, "Image:") && rtk::str::contains(trimmed, U'\u2192')) {
      continue;
    }

    // Strip HTML comments
    if (rtk::str::starts_with(trimmed, "<!--") && rtk::str::ends_with(trimmed, "-->")) {
      continue;
    }

    // Strip horizontal rules (--- rendered as --------)
    bool all_hyphen = true;
    for (char32_t c : rtk::str::chars(trimmed)) {
      if (c != '-') {
        all_hyphen = false;
        break;
      }
    }
    if (all_hyphen && trimmed.size() >= 3) {
      continue;
    }

    filtered += line;
    filtered.push_back('\n');
  }

  // Collapse multiple blank lines
  return MULTI_BLANK_RE().replace_all(filtered, "\n\n");
}

}  // namespace detail

using detail::extract_mr_number;
using detail::filter_ci_trace;
using detail::filter_markdown_body;
using detail::filter_release_view;
using detail::format_ci_list;
using detail::format_ci_status;
using detail::format_issue_list;
using detail::format_issue_view;
using detail::format_mr_list;
using detail::format_mr_view;
using detail::format_release_list;
using detail::has_output_flag;
using detail::pipeline_icon;
using detail::should_passthrough_view;
using detail::split_glab_region;
using detail::split_identifier;
using detail::state_icon;

namespace {

using rtk::cmds::git::glab_cmd::detail::MR_APPROVE_GRAMMAR;
using rtk::cmds::git::glab_cmd::detail::MR_MERGE_GRAMMAR;
using rtk::cmds::git::glab_cmd::detail::MR_NOTE_GRAMMAR;
using rtk::cmds::git::glab_cmd::detail::MR_UPDATE_GRAMMAR;
using rtk::cmds::git::glab_cmd::detail::VIEW_GRAMMAR;

rtk::Result<int32_t> mr_list(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"mr", "list", "-F", "json"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return run_glab_json(std::move(cmd), "mr list", format_mr_list);
}

rtk::Result<int32_t> mr_view(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  // `glab mr view` without an identifier defaults to the MR for the current branch.
  auto [mr_number_opt, extra_args] = split_identifier(args, VIEW_GRAMMAR);

  // Passthrough for --web, --comments, or explicit output format
  if (should_passthrough_view(extra_args)) {
    std::vector<std::string_view> base{"mr", "view"};
    if (mr_number_opt.has_value()) {
      base.push_back(*mr_number_opt);
    }
    return run_passthrough_with_extra("glab", base, extra_args);
  }

  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"mr", "view"});
  if (mr_number_opt.has_value()) {
    cmd.arg(*mr_number_opt);
  }
  cmd.args({"-F", "json"});
  for (const std::string& arg : extra_args) {
    cmd.arg(arg);
  }
  std::string label;
  if (mr_number_opt.has_value()) {
    label = fmt::format("mr view {}", rtk::core::shell::quote_word(*mr_number_opt));
  } else {
    label = "mr view";
  }
  return run_glab_json(std::move(cmd), label, format_mr_view);
}

rtk::Result<int32_t> mr_create(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"mr", "create"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return rtk::core::runner::run_filtered(
      std::move(cmd), "glab", "mr create",
      [](sv stdout_) {
        // glab mr create outputs the URL on success
        const sv url = rtk::str::trim(stdout_);
        const std::string mr_num = extract_mr_number(url).value_or(std::string());
        std::string detail;
        if (!mr_num.empty()) {
          detail = fmt::format("!{} {}", mr_num, url);
        } else {
          detail = std::string(url);
        }
        return rtk::core::utils::ok_confirmation("created", detail);
      },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure());
}

rtk::Result<int32_t> mr_diff(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"mr", "diff"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return rtk::core::runner::run_filtered(
      std::move(cmd), "glab", "mr diff",
      [](sv stdout_) {
        if (rtk::str::trim(stdout_).empty()) {
          return std::string("No diff\n");
        }
#ifdef RTK_GLAB_HAVE_GIT_CMD
        return rtk::cmds::git::git_cmd::compact_diff(stdout_, 500);
#else
        // `cmds::git::git_cmd::compact_diff` has no C++ translation yet, so the diff is shown
        // whole where Rust would fold it to its headers and changed lines.
        return std::string(stdout_);
#endif
      },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure());
}

/// Generic MR action handler for merge/approve/note/update. Each takes its own grammar: the
/// MR number is only reported, but reading it out of a flag's value would put a
/// commit message or a label in the confirmation line.
rtk::Result<int32_t> mr_action(std::string_view subcmd, std::string_view label,
                               const std::vector<std::string>& args, uint8_t /*verbose*/,
                               const rtk::core::arg_tokenizer::Grammar& grammar) {
  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"mr", subcmd});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  const std::optional<std::string> id = split_identifier(args, grammar).first;
  const std::string mr_num = id.has_value() ? fmt::format("!{}", *id) : std::string();
  const std::string label_owned(label);
  return rtk::core::runner::run_filtered(
      std::move(cmd), "glab", fmt::format("mr {}", subcmd),
      [label_owned, mr_num](sv /*stdout_*/) {
        return rtk::core::utils::ok_confirmation(label_owned, mr_num);
      },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure());
}

rtk::Result<int32_t> run_mr(const std::vector<std::string>& args, uint8_t verbose) {
  if (args.empty()) {
    return run_passthrough("glab", "mr", args);
  }

  const std::string& verb = args[0];
  if (verb == "list") return mr_list(tail(args, 1), verbose);
  if (verb == "view") return mr_view(tail(args, 1), verbose);
  if (verb == "create") return mr_create(tail(args, 1), verbose);
  if (verb == "merge") return mr_action("merge", "merged", tail(args, 1), verbose, MR_MERGE_GRAMMAR);
  if (verb == "approve") {
    return mr_action("approve", "approved", tail(args, 1), verbose, MR_APPROVE_GRAMMAR);
  }
  if (verb == "diff") return mr_diff(tail(args, 1), verbose);
  if (verb == "note") return mr_action("note", "noted", tail(args, 1), verbose, MR_NOTE_GRAMMAR);
  if (verb == "update") {
    return mr_action("update", "updated", tail(args, 1), verbose, MR_UPDATE_GRAMMAR);
  }
  return run_passthrough("glab", "mr", args);
}

rtk::Result<int32_t> issue_list(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"issue", "list", "-F", "json"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return run_glab_json(std::move(cmd), "issue list", format_issue_list);
}

rtk::Result<int32_t> issue_view(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  // Let glab emit its own error message when the identifier is missing rather than pre-rejecting.
  auto [issue_number_opt, extra_args] = split_identifier(args, VIEW_GRAMMAR);

  if (should_passthrough_view(extra_args)) {
    std::vector<std::string_view> base{"issue", "view"};
    if (issue_number_opt.has_value()) {
      base.push_back(*issue_number_opt);
    }
    return run_passthrough_with_extra("glab", base, extra_args);
  }

  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"issue", "view"});
  if (issue_number_opt.has_value()) {
    cmd.arg(*issue_number_opt);
  }
  cmd.args({"-F", "json"});
  for (const std::string& arg : extra_args) {
    cmd.arg(arg);
  }
  std::string label;
  if (issue_number_opt.has_value()) {
    label = fmt::format("issue view {}", rtk::core::shell::quote_word(*issue_number_opt));
  } else {
    label = "issue view";
  }
  return run_glab_json(std::move(cmd), label, format_issue_view);
}

rtk::Result<int32_t> run_issue(const std::vector<std::string>& args, uint8_t verbose) {
  if (args.empty()) {
    return run_passthrough("glab", "issue", args);
  }

  const std::string& verb = args[0];
  if (verb == "list") return issue_list(tail(args, 1), verbose);
  if (verb == "view") return issue_view(tail(args, 1), verbose);
  return run_passthrough("glab", "issue", args);
}

rtk::Result<int32_t> ci_list(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"ci", "list", "-F", "json"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return run_glab_json(std::move(cmd), "ci list", format_ci_list);
}

rtk::Result<int32_t> ci_status(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  // glab ci status does not support -F json — text parsing with raw fallback
  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"ci", "status"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return rtk::core::runner::run_filtered(
      std::move(cmd), "glab", "ci status", [](sv stdout_) { return format_ci_status(stdout_); },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure());
}

rtk::Result<int32_t> ci_trace(const std::vector<std::string>& args) {
  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"ci", "trace"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return rtk::core::runner::run_filtered(
      std::move(cmd), "glab", "ci trace", [](sv stdout_) { return filter_ci_trace(stdout_); },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure());
}

rtk::Result<int32_t> run_ci(const std::vector<std::string>& args, uint8_t verbose) {
  if (args.empty()) {
    return run_passthrough("glab", "ci", args);
  }

  const std::string& verb = args[0];
  if (verb == "list") return ci_list(tail(args, 1), verbose);
  if (verb == "status") return ci_status(tail(args, 1), verbose);
  if (verb == "trace") return ci_trace(tail(args, 1));
  // "ci view" is an interactive TUI (tcell) — must run with inherited stdio
  return run_passthrough("glab", "ci", args);
}

rtk::Result<int32_t> release_list(const std::vector<std::string>& args) {
  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"release", "list"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return rtk::core::runner::run_filtered(
      std::move(cmd), "glab", "release list",
      [](sv stdout_) {
        const std::optional<std::string> filtered = format_release_list(stdout_);
        return filtered.value_or(std::string(stdout_));
      },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure());
}

rtk::Result<int32_t> release_view(const std::vector<std::string>& args) {
  rtk::Command cmd = rtk::core::utils::resolved_command("glab");
  cmd.args({"release", "view"});
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return rtk::core::runner::run_filtered(
      std::move(cmd), "glab", "release view",
      [](sv stdout_) { return filter_release_view(stdout_); },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure());
}

rtk::Result<int32_t> run_release(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  if (args.empty()) {
    return run_passthrough("glab", "release", args);
  }

  const std::string& verb = args[0];
  if (verb == "list") return release_list(tail(args, 1));
  if (verb == "view") return release_view(tail(args, 1));
  return run_passthrough("glab", "release", args);
}

rtk::Result<int32_t> run_api(const std::vector<std::string>& args, uint8_t /*verbose*/) {
  // glab api is an explicit/advanced command — the user knows what they asked for.
  // Converting JSON to a schema destroys all values and forces Claude to re-fetch.
  // Passthrough preserves the full response and tracks metrics at 0% savings.
  return run_passthrough("glab", "api", args);
}

}  // namespace

rtk::Result<int32_t> run(std::string_view subcommand, const std::vector<std::string>& args,
                         std::optional<std::string_view> repo, std::optional<std::string_view> group,
                         uint8_t verbose) {
  // clap carves `subcommand` out of the same trailing region as `args`, so the stripped `--`
  // has to be restored over the whole region — over `args` alone it lands one token off.
  std::vector<std::string> region;
  region.reserve(args.size() + 1);
  region.emplace_back(subcommand);
  for (const std::string& arg : args) region.push_back(arg);
  region = rtk::core::args_utils::restore_double_dash(region);

  // Only rtk's own terminator reaches the head of that region — trailing_var_arg keeps every
  // later `--` — and glab never saw it: `glab mr -- view 42` prints the `mr` help instead of
  // dispatching, and `glab api -- projects/1 --paginate` is `Accepts 1 arg(s), received 2`.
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

  // glab reads everything past `--` as a positional, so -R/-g go in ahead of the boundary.
  std::vector<std::string> injected;
  if (repo.has_value()) {
    injected.push_back("-R");
    injected.emplace_back(*repo);
  }
  if (group.has_value()) {
    injected.push_back("-g");
    injected.emplace_back(*group);
  }
  if (!injected.empty()) {
    // Grammar-less: the sub-subcommand that picks a grammar is only known after
    // the split below, so a `--` that is some flag's own value reads as the boundary here.
    const size_t at = rtk::core::arg_tokenizer::injection_point(
        rtk::core::arg_tokenizer::tokenize(region), region.size());
    region.insert(region.begin() + static_cast<std::ptrdiff_t>(at), injected.begin(),
                  injected.end());
  }

  // Nothing to dispatch on — forward the region verbatim and let glab answer.
  const std::optional<std::pair<std::string, std::vector<std::string>>> split =
      split_glab_region(region);
  if (!split.has_value()) {
    return run_passthrough_with_extra("glab", {}, region);
  }
  const std::string& head = split->first;
  const std::vector<std::string>& rest = split->second;

  // If the user explicitly requests a specific output format, passthrough unchanged.
  if (has_output_flag(rest)) {
    return run_passthrough("glab", head, rest);
  }

  if (head == "mr") return run_mr(rest, verbose);
  if (head == "issue") return run_issue(rest, verbose);
  if (head == "ci" || head == "pipeline") return run_ci(rest, verbose);
  if (head == "release") return run_release(rest, verbose);
  if (head == "api") return run_api(rest, verbose);
  return run_passthrough("glab", head, rest);
}

}  // namespace rtk::cmds::git::glab_cmd
