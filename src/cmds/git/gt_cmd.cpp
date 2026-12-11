//! Filters Graphite (gt) CLI output for stacking workflows.
//!
//! Translated from src/cmds/git/gt_cmd.rs.

#include "cmds/git/gt_cmd.hpp"

#include <fmt/format.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "core/display_helpers.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

// `cmds::git::git_cmd::{run, GitCommand}` (what gt forwards its known git subcommands to) has
// no C++ header yet. The block takes effect the moment it lands; until then the unknown-command
// branch is kept, and `run_other` says exactly what that changes.
#if __has_include("cmds/git/git_cmd.hpp")
#include "cmds/git/git_cmd.hpp"
#define RTK_GT_HAVE_GIT_CMD 1
#endif

namespace rtk::cmds::git::gt_cmd {

namespace {

using rtk::str::sv;

const rtk::Regex& EMAIL_RE() {
  static const rtk::Regex re(R"(\b[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}\b)");
  return re;
}
const rtk::Regex& BRANCH_NAME_RE() {
  static const rtk::Regex re(
      R"((?:Created|Pushed|pushed|Deleted|deleted)\s+branch\s+[`"']?([a-zA-Z0-9/_.\-+@]+))");
  return re;
}
const rtk::Regex& PR_LINE_RE() {
  static const rtk::Regex re(
      R"((Created|Updated)\s+pull\s+request\s+#(\d+)\s+for\s+([^\s:]+)(?::\s*(\S+))?)");
  return re;
}

using FilterFn = std::string (*)(sv);

rtk::Result<int32_t> passthrough_gt(std::string_view subcommand,
                                    const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_gt_filtered(const std::vector<std::string_view>& subcmd,
                                     const std::vector<std::string>& args, uint8_t verbose,
                                     std::string_view tee_label, FilterFn filter_fn) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::Command cmd = rtk::core::utils::resolved_command("gt");
  for (sv part : subcmd) {
    cmd.arg(std::string(part));
  }
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  const std::string subcmd_str = rtk::core::shell::display_args(subcmd);
  if (verbose > 0) {
    rtk::io::eprintln("Running: gt {} {}", subcmd_str, rtk::str::join(args, " "));
  }

  const rtk::Result<rtk::core::stream::CaptureResult> captured =
      rtk::core::stream::exec_capture(cmd).with_context([&] {
        return fmt::format("Failed to run gt {}. Is gt (Graphite) installed?", subcmd_str);
      });
  RTK_TRY_VOID(captured);
  const rtk::core::stream::CaptureResult& cmd_output = captured.value();

  const std::string raw = fmt::format("{}\n{}", cmd_output.stdout, cmd_output.stderr);

  const std::string clean = rtk::core::utils::strip_ansi(rtk::str::trim(cmd_output.stdout));
  const std::string output = verbose > 0 ? clean : filter_fn(clean);

  const std::optional<std::string> hint =
      rtk::core::tee::tee_and_hint(raw, tee_label, cmd_output.exit_code);
  const std::string shown = rtk::core::runner::emit_guarded(
      output, hint.has_value() ? std::optional<sv>(*hint) : std::nullopt, raw);

  if (!rtk::str::trim(cmd_output.stderr).empty()) {
    rtk::io::eprintln("{}", rtk::str::trim(cmd_output.stderr));
  }

  std::string label;
  if (args.empty()) {
    label = fmt::format("gt {}", subcmd_str);
  } else {
    label = fmt::format("gt {} {}", subcmd_str, rtk::core::shell::display_args(args));
  }
  const std::string rtk_label = fmt::format("rtk {}", label);
  timer.track(label, rtk_label, raw, shown);

  return cmd_output.exit_code;
}

std::string filter_identity(sv input) { return std::string(input); }

rtk::Result<int32_t> passthrough_gt(std::string_view subcommand,
                                    const std::vector<std::string>& args, uint8_t verbose) {
  std::vector<std::string> os_args;
  os_args.reserve(args.size() + 1);
  os_args.emplace_back(subcommand);
  for (const std::string& arg : args) os_args.push_back(arg);
  return rtk::core::runner::run_passthrough("gt", os_args, verbose);
}

}  // namespace

namespace detail {

std::string filter_gt_log_entries(std::string_view input) {
  const sv trimmed = rtk::str::trim(input);
  if (trimmed.empty()) {
    return std::string();
  }

  const std::vector<sv> lines = rtk::str::lines(trimmed);
  std::vector<std::string> result;
  size_t entry_count = 0;

  for (size_t i = 0; i < lines.size(); ++i) {
    const sv line = lines[i];
    if (is_graph_node(line)) {
      ++entry_count;
    }

    const std::string replaced = EMAIL_RE().replace_all(line, "");
    const std::string processed = rtk::core::utils::truncate(rtk::str::trim_end(replaced), 120);
    result.push_back(processed);

    if (entry_count >= MAX_LOG_ENTRIES) {
      size_t remaining = 0;
      for (size_t j = i + 1; j < lines.size(); ++j) {
        if (is_graph_node(lines[j])) ++remaining;
      }
      if (remaining > 0) {
        result.push_back(fmt::format("... +{} more entries", remaining));
      }
      break;
    }
  }

  return rtk::str::join(result, "\n");
}

std::string filter_gt_submit(std::string_view input) {
  const sv trimmed = rtk::str::trim(input);
  if (trimmed.empty()) {
    return std::string();
  }

  std::vector<std::string> pushed;
  std::vector<std::string> prs;

  for (sv line : rtk::str::lines(trimmed)) {
    const sv line_trimmed = rtk::str::trim(line);
    if (line_trimmed.empty()) {
      continue;
    }

    if (rtk::str::contains(line_trimmed, "pushed") ||
        rtk::str::contains(line_trimmed, "Pushed")) {
      pushed.push_back(extract_branch_name(line_trimmed));
    } else if (const std::optional<rtk::Captures> caps = PR_LINE_RE().captures(line_trimmed);
               caps.has_value()) {
      const std::string action = rtk::str::to_lowercase((*caps)[1]);
      const sv num = (*caps)[2];
      const sv branch = (*caps)[3];
      if (const std::optional<rtk::Match> url = caps->get(4); url.has_value()) {
        prs.push_back(fmt::format("{} PR #{} {} {}", action, num, branch, url->as_str()));
      } else {
        prs.push_back(fmt::format("{} PR #{} {}", action, num, branch));
      }
    }
  }

  std::vector<std::string> summary;

  if (!pushed.empty()) {
    std::vector<sv> branch_names;
    for (const std::string& s : pushed) {
      if (!s.empty()) branch_names.push_back(s);
    }
    if (!branch_names.empty()) {
      summary.push_back(fmt::format("pushed {}", rtk::str::join(branch_names, ", ")));
    } else {
      summary.push_back(fmt::format("pushed {} branches", pushed.size()));
    }
  }

  for (const std::string& pr : prs) summary.push_back(pr);

  if (summary.empty()) {
    return rtk::core::utils::truncate(trimmed, 200);
  }

  return rtk::str::join(summary, "\n");
}

std::string filter_gt_sync(std::string_view input) {
  const sv trimmed = rtk::str::trim(input);
  if (trimmed.empty()) {
    return std::string();
  }

  size_t synced = 0;
  size_t deleted = 0;
  std::vector<std::string> deleted_names;

  for (sv line : rtk::str::lines(trimmed)) {
    const sv line_trimmed = rtk::str::trim(line);
    if (line_trimmed.empty()) {
      continue;
    }

    if ((rtk::str::contains(line_trimmed, "Synced") && rtk::str::contains(line_trimmed, "branch")) ||
        rtk::str::starts_with(line_trimmed, "Synced with remote")) {
      ++synced;
    }
    if (rtk::str::contains(line_trimmed, "deleted") ||
        rtk::str::contains(line_trimmed, "Deleted")) {
      ++deleted;
      const std::string name = extract_branch_name(line_trimmed);
      if (!name.empty()) {
        deleted_names.push_back(name);
      }
    }
  }

  std::vector<std::string> parts;

  if (synced > 0) {
    parts.push_back(fmt::format("{} synced", synced));
  }

  if (deleted > 0) {
    if (deleted_names.empty()) {
      parts.push_back(fmt::format("{} deleted", deleted));
    } else {
      parts.push_back(fmt::format("{} deleted ({})", deleted, rtk::str::join(deleted_names, ", ")));
    }
  }

  if (parts.empty()) {
    return rtk::core::utils::ok_confirmation("synced", "");
  }

  return fmt::format("ok sync: {}", rtk::str::join(parts, ", "));
}

std::string filter_gt_restack(std::string_view input) {
  const sv trimmed = rtk::str::trim(input);
  if (trimmed.empty()) {
    return std::string();
  }

  size_t restacked = 0;
  for (sv line : rtk::str::lines(trimmed)) {
    const sv line_trimmed = rtk::str::trim(line);
    if ((rtk::str::contains(line_trimmed, "Restacked") ||
         rtk::str::contains(line_trimmed, "Rebased")) &&
        rtk::str::contains(line_trimmed, "branch")) {
      ++restacked;
    }
  }

  if (restacked > 0) {
    return rtk::core::utils::ok_confirmation("restacked", fmt::format("{} branches", restacked));
  }
  return rtk::core::utils::ok_confirmation("restacked", "");
}

std::string filter_gt_create(std::string_view input) {
  const sv trimmed = rtk::str::trim(input);
  if (trimmed.empty()) {
    return std::string();
  }

  std::string branch_name;
  for (sv line : rtk::str::lines(trimmed)) {
    const sv line_trimmed = rtk::str::trim(line);
    if (rtk::str::contains(line_trimmed, "Created") ||
        rtk::str::contains(line_trimmed, "created")) {
      branch_name = extract_branch_name(line_trimmed);
      break;
    }
  }

  if (branch_name.empty()) {
    const std::vector<sv> lines = rtk::str::lines(trimmed);
    const sv first_line = lines.empty() ? sv() : lines[0];
    return rtk::core::utils::ok_confirmation("created", rtk::str::trim(first_line));
  }
  return rtk::core::utils::ok_confirmation("created", branch_name);
}

bool is_graph_node(std::string_view line) {
  const sv stripped = rtk::str::trim_start(rtk::str::trim_start_matches(
      rtk::str::trim_start_matches(line, U'\u2502'), '|'));
  return rtk::str::starts_with(stripped, U'\u25c9') ||  // ◉
         rtk::str::starts_with(stripped, U'\u25cb') ||  // ○
         rtk::str::starts_with(stripped, U'\u25ef') ||  // ◯
         rtk::str::starts_with(stripped, U'\u25c6') ||  // ◆
         rtk::str::starts_with(stripped, U'\u25cf') ||  // ●
         rtk::str::starts_with(stripped, U'@') ||
         rtk::str::starts_with(stripped, U'*');
}

std::string extract_branch_name(std::string_view line) {
  const std::optional<rtk::Captures> cap = BRANCH_NAME_RE().captures(line);
  if (!cap.has_value()) return std::string();
  const std::optional<rtk::Match> group = cap->get(1);
  if (!group.has_value()) return std::string();
  return std::string(group->as_str());
}

}  // namespace detail

using detail::extract_branch_name;
using detail::filter_gt_create;
using detail::filter_gt_log_entries;
using detail::filter_gt_restack;
using detail::filter_gt_submit;
using detail::filter_gt_sync;
using detail::is_graph_node;

namespace {

rtk::Result<int32_t> run_gt_log(std::vector<std::string_view> subcmd,
                                const std::vector<std::string>& args, uint8_t verbose,
                                std::string_view tee_label, FilterFn filter_fn) {
  return run_gt_filtered(subcmd, args, verbose, tee_label, filter_fn);
}

}  // namespace

rtk::Result<int32_t> run_log(const std::vector<std::string>& args, uint8_t verbose) {
  const std::optional<std::string_view> first =
      args.empty() ? std::nullopt : std::optional<std::string_view>(args[0]);
  if (first == "short") {
    return run_gt_log({"log", "short"}, std::vector<std::string>(args.begin() + 1, args.end()),
                      verbose, "gt_log_short", filter_identity);
  }
  if (first == "long") {
    return run_gt_log({"log", "long"}, std::vector<std::string>(args.begin() + 1, args.end()),
                      verbose, "gt_log_long", filter_gt_log_entries);
  }
  return run_gt_log({"log"}, args, verbose, "gt_log", filter_gt_log_entries);
}

rtk::Result<int32_t> run_submit(const std::vector<std::string>& args, uint8_t verbose) {
  return run_gt_filtered({"submit"}, args, verbose, "gt_submit", filter_gt_submit);
}

rtk::Result<int32_t> run_sync(const std::vector<std::string>& args, uint8_t verbose) {
  return run_gt_filtered({"sync"}, args, verbose, "gt_sync", filter_gt_sync);
}

rtk::Result<int32_t> run_restack(const std::vector<std::string>& args, uint8_t verbose) {
  return run_gt_filtered({"restack"}, args, verbose, "gt_restack", filter_gt_restack);
}

rtk::Result<int32_t> run_create(const std::vector<std::string>& args, uint8_t verbose) {
  return run_gt_filtered({"create"}, args, verbose, "gt_create", filter_gt_create);
}

rtk::Result<int32_t> run_branch(const std::vector<std::string>& args, uint8_t verbose) {
  return run_gt_filtered({"branch"}, args, verbose, "gt_branch", filter_identity);
}

rtk::Result<int32_t> run_other(const std::vector<std::string>& args, uint8_t verbose) {
  if (args.empty()) {
    RTK_BAIL("gt: no subcommand specified");
  }

  const std::string& subcommand = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());

  // gt passes unknown subcommands to git, so "gt status" = "git status".
  // Route known git commands to RTK's git filters for token savings.
#ifdef RTK_GT_HAVE_GIT_CMD
  using rtk::cmds::git::git_cmd::GitCommand;
  using rtk::cmds::git::git_cmd::run;
  if (subcommand == "status") return run(GitCommand::Status{}, rest, std::nullopt, verbose, {});
  if (subcommand == "diff") return run(GitCommand::Diff{}, rest, std::nullopt, verbose, {});
  if (subcommand == "show") return run(GitCommand::Show{}, rest, std::nullopt, verbose, {});
  if (subcommand == "add") return run(GitCommand::Add{}, rest, std::nullopt, verbose, {});
  if (subcommand == "push") return run(GitCommand::Push{}, rest, std::nullopt, verbose, {});
  if (subcommand == "pull") return run(GitCommand::Pull{}, rest, std::nullopt, verbose, {});
  if (subcommand == "fetch") return run(GitCommand::Fetch{}, rest, std::nullopt, verbose, {});
  if (subcommand == "stash") {
    const std::optional<std::string> stash_sub = rest.empty() ? std::nullopt
                                                             : std::optional<std::string>(rest[0]);
    const std::vector<std::string> stash_args =
        rest.size() > 1 ? std::vector<std::string>(rest.begin() + 1, rest.end())
                        : std::vector<std::string>();
    return run(GitCommand::Stash{stash_sub}, stash_args, std::nullopt, verbose, {});
  }
  if (subcommand == "worktree") return run(GitCommand::Worktree{}, rest, std::nullopt, verbose, {});
  return passthrough_gt(subcommand, rest, verbose);
#else
  // `cmds::git::git_cmd::{run, GitCommand}` has no C++ translation yet, so the known git
  // subcommands cannot be routed to RTK's git filters and go to `gt` itself instead. gt
  // forwards them to git, so the work happens; only the filtering ("gt status" condensed
  // like "rtk git status") is lost until that header lands.
  return passthrough_gt(subcommand, rest, verbose);
#endif
}

}  // namespace rtk::cmds::git::gt_cmd
