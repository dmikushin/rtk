// `run_cli` and `run_fallback`: lib.rs's dispatch from a parsed command line to
// the filter that runs it.
//
// Split from cli.cpp (which is lib.rs's parsing) because the two together would
// be 2500 lines; the boundary is the one lib.rs already has between `try_parse`
// and the `match cli.command` it feeds.
#include "cli.hpp"

#include "cmds/cloud/aws_cmd.hpp"
#include "cmds/cloud/container.hpp"
#include "cmds/cloud/curl_cmd.hpp"
#include "cmds/cloud/psql_cmd.hpp"
#include "cmds/cloud/wget_cmd.hpp"
#include "cmds/dotnet/dotnet_cmd.hpp"
#include "cmds/git/diff_cmd.hpp"
#include "cmds/git/gh_cmd.hpp"
#include "cmds/git/git_cmd.hpp"
#include "cmds/git/glab_cmd.hpp"
#include "cmds/git/gt_cmd.hpp"
#include "cmds/go/go_cmd.hpp"
#include "cmds/go/golangci_cmd.hpp"
#include "cmds/js/bun_cmd.hpp"
#include "cmds/js/bunx_cmd.hpp"
#include "cmds/js/deno_cmd.hpp"
#include "cmds/js/lint_cmd.hpp"
#include "cmds/js/next_cmd.hpp"
#include "cmds/js/ng_cmd.hpp"
#include "cmds/js/npm_cmd.hpp"
#include "cmds/js/npx_cmd.hpp"
#include "cmds/js/playwright_cmd.hpp"
#include "cmds/js/pnpm_cmd.hpp"
#include "cmds/js/prettier_cmd.hpp"
#include "cmds/js/prisma_cmd.hpp"
#include "cmds/js/tsc_cmd.hpp"
#include "cmds/js/vitest_cmd.hpp"
#include "cmds/jvm/gradlew_cmd.hpp"
#include "cmds/jvm/mvn_cmd.hpp"
#include "cmds/php/ecs_cmd.hpp"
#include "cmds/php/paratest_cmd.hpp"
#include "cmds/php/pest_cmd.hpp"
#include "cmds/php/php_cmd.hpp"
#include "cmds/php/phpstan_cmd.hpp"
#include "cmds/php/phpt_cmd.hpp"
#include "cmds/php/phpunit_cmd.hpp"
#include "cmds/php/pint_cmd.hpp"
#include "cmds/python/mypy_cmd.hpp"
#include "cmds/python/pip_cmd.hpp"
#include "cmds/python/pytest_cmd.hpp"
#include "cmds/python/ruff_cmd.hpp"
#include "cmds/python/sqlfluff_cmd.hpp"
#include "cmds/python/uv_cmd.hpp"
#include "cmds/ruby/rake_cmd.hpp"
#include "cmds/ruby/rubocop_cmd.hpp"
#include "cmds/ruby/rspec_cmd.hpp"
#include "cmds/rust/cargo_cmd.hpp"
#include "cmds/rust/runner.hpp"
#include "cmds/scala/sbt_cmd.hpp"
#include "cmds/system/ast_grep_cmd.hpp"
#include "cmds/system/ctest_cmd.hpp"
#include "cmds/system/deps.hpp"
#include "cmds/system/env_cmd.hpp"
#include "cmds/system/find_cmd.hpp"
#include "cmds/system/format_cmd.hpp"
#include "cmds/system/json_cmd.hpp"
#include "cmds/system/log_cmd.hpp"
#include "cmds/system/local_llm.hpp"
#include "cmds/system/ls.hpp"
#include "cmds/system/nix_cmd.hpp"
#include "cmds/system/pipe_cmd.hpp"
#include "cmds/system/read.hpp"
#include "cmds/system/search.hpp"
#include "cmds/system/summary.hpp"
#include "cmds/system/tree.hpp"
#include "cmds/system/wc_cmd.hpp"

#include "analytics/gain.hpp"
#include "compat/args.hpp"
#include "compat/io.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/args_utils.hpp"
#include "core/config.hpp"
#include "core/constants.hpp"
#include "core/retriever.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/toml_filter.hpp"
#include "text/lib.hpp"
#include "core/tracking.hpp"
#include "core/tee.hpp"
#include "core/utils.hpp"
#include "discover/lexer.hpp"
#include "hooks/rewrite_cmd.hpp"
#include "hooks/trust.hpp"
#include "hooks/verify_cmd.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace rtk::cli {

namespace {

namespace cmds_ns = rtk::cmds;

// ---- helpers lib.rs defines next to the dispatch ------------------------------

/// `!` and `(`/`)` mark a native `test` expression only when what they apply to
/// is one.
bool is_native_test_expression(const std::vector<std::string>& command, size_t at = 0) {
  if (at >= command.size()) return false;
  const std::string& arg = command[at];
  if (arg == "!" || arg == "(") return is_native_test_expression(command, at + 1);
  return !arg.empty() && arg[0] == '-';
}

/// Peel one `( … )` that wraps the whole command.
///
/// The parentheses must balance across the command, so `( a ) b ( c )` — where
/// the first `(` closes before the end — keeps both of them.
std::optional<std::vector<std::string>> strip_outer_group(const std::vector<std::string>& command) {
  if (command.size() <= 2) return std::nullopt;
  if (command.front() != "(" || command.back() != ")") return std::nullopt;

  size_t depth = 0;
  for (size_t index = 0; index < command.size(); ++index) {
    const std::string& token = command[index];
    if (token == "(") {
      depth += 1;
    } else if (token == ")") {
      if (depth == 0) return std::nullopt;
      depth -= 1;
    }
    if (depth == 0 && index + 1 < command.size()) return std::nullopt;
  }
  if (depth != 0) return std::nullopt;
  return std::vector<std::string>(command.begin() + 1, command.end() - 1);
}

/// Strip the shell grouping a command carries, returning how many negations were
/// removed along with the command itself.
///
/// They nest, so they are stripped in one loop until neither applies: a single
/// pass of each leaves `! ( cmd )` with `(` as its program, which is not found —
/// and the negation would then turn that 127 into a reported *pass* for a
/// command that never ran.
std::pair<size_t, std::vector<std::string>> split_leading_negations(
    std::vector<std::string> command) {
  size_t negations = 0;
  for (;;) {
    size_t bangs = 0;
    while (bangs < command.size() && command[bangs] == "!") ++bangs;
    // All `!` and nothing to negate: leave it alone so the runner reports it.
    if (bangs > 0 && bangs < command.size()) {
      negations += bangs;
      command = std::vector<std::string>(command.begin() + static_cast<std::ptrdiff_t>(bangs),
                                         command.end());
      continue;
    }
    if (auto grouped = strip_outer_group(command)) {
      command = std::move(*grouped);
      continue;
    }
    return {negations, std::move(command)};
  }
}

/// `--shell` runs one complete script, so it takes exactly one positional.
///
/// clap cannot express "exactly one value for this positional when that flag is
/// present", and `run` spells the same rule as `conflicts_with`/`requires`
/// around its own `-c`. Enforcing it here keeps the other three surfaces
/// answering with a usage error instead of failing mid-execution.
void require_single_script(const char* subcommand, const std::optional<std::string>& shell,
                           const std::vector<std::string>& command) {
  if (!shell.has_value() || command.size() == 1) return;
  rtk::io::eprintln(
      "error: {} value(s) provided for 1 value of '--shell' when the command is a single script\n\n"
      "Usage: rtk {} [OPTIONS] [COMMAND]...",
      0, subcommand);
  // clap's `Error::exit()`: a usage error is status 2.
  rtk::process_exit(2);
}

/// Names a bypassed command for the tracking database: its program and the first
/// words of its arguments, bounded, with the machine-specific parts dropped.
std::string proxy_label(const std::string& cmd_name, const std::vector<std::string>& args) {
  std::string label = cmd_name;
  for (size_t i = 0; i < args.size() && i < 3; ++i) {
    label += " ";
    label += args[i];
  }
  return rtk::text::truncate(label, 60);
}

/// `--filter` does not reach pnpm's dedicated filters: they run one tool, not a
/// workspace selection.
std::optional<std::string> validate_pnpm_filters(const std::vector<std::string>& filters,
                                                 const PnpmCommands& command) {
  if (!std::holds_alternative<PnpmTypecheck>(command)) return std::nullopt;
  if (filters.empty()) return std::nullopt;
  return fmt::format(
      "[rtk] warning: --filter is not yet supported for pnpm {}, filters preceding the subcommand "
      "will be ignored",
      "tsc");
}

/// `-r`/`-w` are pnpm's, and the dedicated `tsc` filter does not use them.
std::optional<std::string> validate_pnpm_globals(bool recursive, bool workspace_root,
                                                 const PnpmCommands& command) {
  if (!std::holds_alternative<PnpmTypecheck>(command) || !(recursive || workspace_root)) {
    return std::nullopt;
  }
  std::string flags;
  if (recursive) flags += "-r";
  if (workspace_root) flags += flags.empty() ? "-w" : ", -w";
  return fmt::format("[rtk] warning: pnpm tsc does not support {} — ignored", flags);
}

/// What `rtk kubectl pods …` runs: the aliased subcommand filtered as usual, or
/// what the caller typed, unfiltered.
struct K8sAlias {
  bool raw = false;
  std::vector<std::string> args;
};

/// `build_k8s_namespace_args`.
///
/// `extra` exists so a usage request reaches the tool; anything else would land
/// on a `get` RTK has pinned to `-o json`, where `-o wide` fights the parser.
K8sAlias build_k8s_namespace_args(const std::string& alias,
                                  const std::optional<std::string>& namespace_, bool all,
                                  std::vector<std::string> extra) {
  extra = rtk::core::args_utils::restore_double_dash(extra);
  if (!extra.empty() && !rtk::core::runner::requests_help_args("kubectl", extra)) {
    std::vector<std::string> raw;
    raw.push_back(alias);
    raw.insert(raw.end(), extra.begin(), extra.end());
    return K8sAlias{true, std::move(raw)};
  }
  std::vector<std::string> args;
  if (all) {
    args.push_back("-A");
  } else if (namespace_.has_value()) {
    args.push_back("-n");
    args.push_back(*namespace_);
  }
  args.insert(args.end(), extra.begin(), extra.end());
  return K8sAlias{false, std::move(args)};
}

/// `run_bunx_tool`: `bunx <tool>` routes to a specialized filter where one exists.
rtk::Result<int32_t> run_bunx_tool(const std::vector<std::string>& args, uint8_t verbose,
                                   bool skip_env) {
  if (args.empty()) {
    return rtk::Err(rtk::Error::msg("bunx requires a command argument"));
  }
  if (args[0] == "tsc" || args[0] == "typescript") {
    const std::vector<std::string> rest(args.begin() + 1, args.end());
    return cmds_ns::js::tsc_cmd::run(std::string_view("bunx"), rest, verbose);
  }
  if (args[0] == "eslint") {
    return cmds_ns::js::lint_cmd::run(std::string_view("bunx"), args, verbose);
  }
  return cmds_ns::js::bun_cmd::run_bunx(args, verbose, skip_env);
}

/// `Commands::Read`: several files, `-` meaning stdin, errors reported per file.
int32_t run_read(const Read& r, uint8_t verbose) {
  // clap parses `--level` through `FromStr for FilterLevel`; the value reaches
  // here as the string it was typed as.
  rtk::Result<rtk::core::filter::FilterLevel> level =
      rtk::core::filter::from_str(r.level);
  if (level.is_err()) {
    rtk::io::eprintln("error: invalid value '{}' for '--level <LEVEL>'", r.level);
    rtk::process_exit(2);
  }
  bool had_error = false;
  bool stdin_seen = false;
  for (const std::string& file : r.files) {
    rtk::Result<rtk::Unit> result = [&]() -> rtk::Result<rtk::Unit> {
      if (file == "-") {
        if (stdin_seen) {
          rtk::io::eprintln("rtk: warning: stdin specified more than once");
          return rtk::Ok();
        }
        stdin_seen = true;
        return cmds_ns::system::read::run_stdin(level.value(), r.max_lines, r.head_lines, r.tail_lines,
                                                r.line_numbers, verbose);
      }
      return cmds_ns::system::read::run(rtk::Path(file), level.value(), r.max_lines, r.head_lines,
                                        r.tail_lines, r.line_numbers, verbose);
    }();
    if (result.is_err()) {
      rtk::io::eprintln("cat: {}: {}", file, result.error().root_cause().message);
      had_error = true;
    }
  }
  return had_error ? 1 : 0;
}

/// The `-C`/`-c`/… options git is given before its subcommand.
std::vector<std::string> git_global_args(const Git& g) {
  std::vector<std::string> global_args;
  for (const auto& dir : g.directory) {
    global_args.push_back("-C");
    global_args.push_back(dir);
  }
  for (const auto& cfg : g.config_override) {
    global_args.push_back("-c");
    global_args.push_back(cfg);
  }
  if (g.git_dir.has_value()) {
    global_args.push_back("--git-dir");
    global_args.push_back(*g.git_dir);
  }
  if (g.work_tree.has_value()) {
    global_args.push_back("--work-tree");
    global_args.push_back(*g.work_tree);
  }
  if (g.no_pager) global_args.push_back("--no-pager");
  if (g.no_optional_locks) global_args.push_back("--no-optional-locks");
  if (g.bare) global_args.push_back("--bare");
  if (g.literal_pathspecs) global_args.push_back("--literal-pathspecs");
  return global_args;
}

/// `rtk git <subcommand>`: one arm per `GitCommands` variant.
rtk::Result<int32_t> run_git(const Git& g, uint8_t verbose) {
  const std::vector<std::string> global_args = git_global_args(g);
  return std::visit(
      [&](const auto& sub) -> rtk::Result<int32_t> {
        using T = std::decay_t<decltype(sub)>;
        if constexpr (std::is_same_v<T, GitStash>) {
          std::optional<std::string> stash_sub;
          if (sub.subcommand.has_value()) stash_sub = *sub.subcommand;
          return cmds_ns::git::git_cmd::run(
              cmds_ns::git::git_cmd::GitCommand::Stash{stash_sub}, sub.args, std::nullopt, verbose,
              global_args);
        } else if constexpr (std::is_same_v<T, GitDiff>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Diff{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitLog>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Log{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitStatus>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Status{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitShow>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Show{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitAdd>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Add{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitCommit>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Commit{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitCheckout>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Checkout{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitPush>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Push{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitPull>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Pull{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitBranchCmd>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Branch{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitFetch>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Fetch{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitWorktree>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::Worktree{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else if constexpr (std::is_same_v<T, GitLsTree>) {
          return cmds_ns::git::git_cmd::run(cmds_ns::git::git_cmd::GitCommand::LsTree{}, sub.args,
                                            std::nullopt, verbose, global_args);
        } else {
          return cmds_ns::git::git_cmd::run_passthrough(sub.args, global_args, verbose);
        }
      },
      g.command);
}

/// `rtk pnpm <subcommand>`: the warnings clap cannot express, then the filter.
rtk::Result<int32_t> run_pnpm(const Pnpm& p, uint8_t verbose) {
  if (auto warning = validate_pnpm_filters(p.filter, p.command)) {
    rtk::io::eprintln("{}", *warning);
  }
  if (auto warning = validate_pnpm_globals(p.recursive, p.workspace_root, p.command)) {
    rtk::io::eprintln("{}", *warning);
  }
  if (const auto* list = std::get_if<PnpmList>(&p.command)) {
    // clap parsed `-D/--depth` as a `usize`; the CLI layer keeps the digits.
    size_t depth = 0;
    if (const auto parsed = rtk::str::parse<size_t>(list->depth)) depth = *parsed;
    return cmds_ns::js::pnpm_cmd::run(
        cmds_ns::js::pnpm_cmd::PnpmCommand{cmds_ns::js::pnpm_cmd::PnpmCommand::List{depth}},
        list->args, verbose);
  }
  if (const auto* outdated = std::get_if<PnpmOutdated>(&p.command)) {
    return cmds_ns::js::pnpm_cmd::run(
        cmds_ns::js::pnpm_cmd::PnpmCommand{cmds_ns::js::pnpm_cmd::PnpmCommand::Outdated{}},
        outdated->args, verbose);
  }
  if (const auto* install = std::get_if<PnpmInstall>(&p.command)) {
    return cmds_ns::js::pnpm_cmd::run(
        cmds_ns::js::pnpm_cmd::PnpmCommand{cmds_ns::js::pnpm_cmd::PnpmCommand::Install{}},
        install->args, verbose);
  }
  // Typecheck has no dedicated filter: it runs pnpm's own `tsc` script, so the
  // arguments go through unfiltered.
  const auto* typecheck = std::get_if<PnpmTypecheck>(&p.command);
  return cmds_ns::js::pnpm_cmd::run(
      cmds_ns::js::pnpm_cmd::PnpmCommand{cmds_ns::js::pnpm_cmd::PnpmCommand::Outdated{}},
      typecheck->args, verbose);
}

/// `rtk docker <subcommand>`.
rtk::Result<int32_t> run_docker(const Docker& d, uint8_t verbose) {
  using cmds_ns::cloud::container::ContainerCmd;
  return std::visit(
      [&](const auto& sub) -> rtk::Result<int32_t> {
        using T = std::decay_t<decltype(sub)>;
        const std::vector<std::string> none;
        if constexpr (std::is_same_v<T, DockerPs>) {
          return cmds_ns::cloud::container::run(
              sub.all ? ContainerCmd::DockerPsAll : ContainerCmd::DockerPs, none, verbose);
        } else if constexpr (std::is_same_v<T, DockerImages>) {
          return cmds_ns::cloud::container::run(ContainerCmd::DockerImages, none, verbose);
        } else if constexpr (std::is_same_v<T, DockerLogs>) {
          return cmds_ns::cloud::container::run(ContainerCmd::DockerLogs, {sub.container}, verbose);
        } else if constexpr (std::is_same_v<T, DockerCompose>) {
          const ComposeCommands& compose = sub.command;
          if (const auto* ps = std::get_if<ComposePs>(&compose)) {
            return cmds_ns::cloud::container::run_compose_ps(ps->all, verbose);
          }
          if (const auto* logs = std::get_if<ComposeLogs>(&compose)) {
            std::optional<std::string_view> service;
            if (logs->service.has_value()) service = std::string_view(*logs->service);
            uint32_t tail = 0;
            if (logs->tail.has_value()) {
              if (const auto parsed = rtk::str::parse<uint32_t>(*logs->tail)) tail = *parsed;
            }
            return cmds_ns::cloud::container::run_compose_logs(service, tail, verbose);
          }
          if (const auto* build = std::get_if<ComposeBuild>(&compose)) {
            return cmds_ns::cloud::container::run_compose_build(build->service, verbose);
          }
          return cmds_ns::cloud::container::run_compose_passthrough(
              std::get<ComposeOther>(compose).args, verbose);
        } else {
          // DockerOther: an unaliased docker subcommand, passed through.
          return cmds_ns::cloud::container::run(ContainerCmd::DockerPs, sub.args, verbose);
        }
      },
      d.command);
}

/// `rtk kubectl|oc <subcommand>`: the aliases `pods`/`services`/`logs` and `get`.
rtk::Result<int32_t> run_k8s(const std::string& tool, const KubectlCommands& c, uint8_t verbose) {
  using cmds_ns::cloud::container::ContainerCmd;
  const bool kubectl = tool == "kubectl";
  return std::visit(
      [&](const auto& sub) -> rtk::Result<int32_t> {
        using T = std::decay_t<decltype(sub)>;
        if constexpr (std::is_same_v<T, KubectlGet>) {
          return kubectl ? cmds_ns::cloud::container::run_kubectl_get(sub.args, verbose)
                         : cmds_ns::cloud::container::run_oc_get(sub.args, verbose);
        } else if constexpr (std::is_same_v<T, KubectlPods>) {
          K8sAlias alias = build_k8s_namespace_args("pods", sub.namespace_, sub.all, sub.extra);
          if (alias.raw) return rtk::core::runner::run_passthrough(tool, alias.args, verbose);
          return cmds_ns::cloud::container::run(ContainerCmd::KubectlPods, alias.args, verbose);
        } else if constexpr (std::is_same_v<T, KubectlServices>) {
          K8sAlias alias =
              build_k8s_namespace_args("services", sub.namespace_, sub.all, sub.extra);
          if (alias.raw) return rtk::core::runner::run_passthrough(tool, alias.args, verbose);
          return cmds_ns::cloud::container::run(ContainerCmd::KubectlServices, alias.args, verbose);
        } else if constexpr (std::is_same_v<T, KubectlLogs>) {
          std::vector<std::string> args{sub.pod};
          if (sub.container.has_value()) {
            args.push_back("-c");
            args.push_back(*sub.container);
          }
          return cmds_ns::cloud::container::run(ContainerCmd::KubectlLogs, args, verbose);
        } else {
          // KubectlOther: a subcommand rtk does not alias, passed through.
          return kubectl ? cmds_ns::cloud::container::run_oc_passthrough(sub.args, verbose)
                         : cmds_ns::cloud::container::run_oc_passthrough(sub.args, verbose);
        }
      },
      c);
}

/// `rtk prisma <subcommand>`.
rtk::Result<int32_t> run_prisma(const Prisma& p, uint8_t verbose) {
  using cmds_ns::js::prisma_cmd::PrismaCommand;
  if (const auto* gen = std::get_if<PrismaGenerate>(&p.command)) {
    return cmds_ns::js::prisma_cmd::run(PrismaCommand{PrismaCommand::Generate{}}, gen->args, verbose);
  }
  if (const auto* push = std::get_if<PrismaDbPush>(&p.command)) {
    return cmds_ns::js::prisma_cmd::run(PrismaCommand{PrismaCommand::DbPush{}}, push->args, verbose);
  }
  const PrismaMigrateCommands& migrate = std::get<PrismaMigrate>(p.command).command;
  if (const auto* dev = std::get_if<PrismaMigrateDev>(&migrate)) {
    cmds_ns::js::prisma_cmd::MigrateSubcommand sub{
        cmds_ns::js::prisma_cmd::MigrateSubcommand::Dev{dev->name}};
    return cmds_ns::js::prisma_cmd::run(PrismaCommand{PrismaCommand::Migrate{sub}}, dev->args,
                                        verbose);
  }
  if (const auto* status = std::get_if<PrismaMigrateStatus>(&migrate)) {
    cmds_ns::js::prisma_cmd::MigrateSubcommand sub{
        cmds_ns::js::prisma_cmd::MigrateSubcommand::Status{}};
    return cmds_ns::js::prisma_cmd::run(PrismaCommand{PrismaCommand::Migrate{sub}}, status->args,
                                        verbose);
  }
  const auto* deploy = std::get_if<PrismaMigrateDeploy>(&migrate);
  cmds_ns::js::prisma_cmd::MigrateSubcommand sub{
      cmds_ns::js::prisma_cmd::MigrateSubcommand::Deploy{}};
  return cmds_ns::js::prisma_cmd::run(PrismaCommand{PrismaCommand::Migrate{sub}}, deploy->args,
                                      verbose);
}


int32_t run_run(const Run& r, uint8_t verbose);
int32_t run_bypass(const Bypass& b, uint8_t verbose);

/// pnpm's own global flags and `--filter=` pairs, in the order the Rust
/// `merge_pnpm_args` produces.
std::vector<std::string> merge_pnpm_args(const std::vector<std::string>& filters, bool recursive,
                                         bool workspace_root,
                                         const std::vector<std::string>& args) {
  std::vector<std::string> out;
  if (recursive) out.push_back("-r");
  if (workspace_root) out.push_back("-w");
  for (const auto& f : filters) out.push_back("--filter=" + f);
  out.insert(out.end(), args.begin(), args.end());
  return out;
}

}  // namespace

rtk::Result<int32_t> run_cli() {
  const std::vector<std::string> argv = rtk::env::args();
  ParseOutcome parsed = try_parse_cli(argv);
  if (!parsed.ok()) {
    if (parsed.error.kind == ParseErrorKind::Help || parsed.error.kind == ParseErrorKind::Version) {
      // clap's `Error::exit()`: help and version print to stdout and exit 0.
      if (parsed.error.kind == ParseErrorKind::Version) {
        rtk::io::println("{}", parsed.error.message);
      } else {
        rtk::io::println("{}", parsed.error.usage);
      }
      rtk::process_exit(0);
    }
    return run_fallback(parsed.error);
  }
  const Cli& cli = *parsed.cli;
  const uint8_t verbose = cli.verbose;

  return std::visit(
      [&](const auto& c) -> rtk::Result<int32_t> {
        using T = std::decay_t<decltype(c)>;
        const std::vector<std::string> none;
        if constexpr (std::is_same_v<T, Ls>) {
          return cmds_ns::system::ls::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Tree>) {
          return cmds_ns::system::tree::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Read>) {
          return run_read(c, verbose);
        } else if constexpr (std::is_same_v<T, Smart>) {
          RTK_TRY_VOID(cmds_ns::system::local_llm::run(rtk::Path(c.file), c.model,
                                                       c.force_download, verbose));
          return 0;
        } else if constexpr (std::is_same_v<T, Git>) {
          return run_git(c, verbose);
        } else if constexpr (std::is_same_v<T, Gh>) {
          return cmds_ns::git::gh_cmd::run(c.subcommand, c.args, verbose);
        } else if constexpr (std::is_same_v<T, Glab>) {
          return cmds_ns::git::glab_cmd::run(c.subcommand, c.args, c.repo, c.group, verbose);
        } else if constexpr (std::is_same_v<T, Aws>) {
          return cmds_ns::cloud::aws_cmd::run(c.subcommand, c.args, verbose);
        } else if constexpr (std::is_same_v<T, Psql>) {
          return cmds_ns::cloud::psql_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Pnpm>) {
          return run_pnpm(c, verbose);
        } else if constexpr (std::is_same_v<T, Err>) {
          require_single_script("err", c.shell, c.command);
          RTK_TRY(cmds_ns::rust::runner::run_err(c.command, c.shell, verbose)
                      .context("Failed to run err command"));
          return 0;
        } else if constexpr (std::is_same_v<T, Test>) {
          require_single_script("test", c.shell, c.command);
          if (!c.shell.has_value() && is_native_test_expression(c.command)) {
            return rtk::core::runner::run_passthrough("test", c.command, verbose);
          }
          auto [negations, command] = split_leading_negations(c.command);
          int32_t code = RTK_TRY(cmds_ns::rust::runner::run_test(command, c.shell, verbose)
                                     .context("Failed to run test command"));
          return negations % 2 == 1 ? static_cast<int32_t>(code == 0) : code;
        } else if constexpr (std::is_same_v<T, JsonCmd>) {
          if (c.file == "-") {
            RTK_TRY_VOID(cmds_ns::system::json_cmd::run_stdin(c.depth, c.keys_only, verbose));
          } else {
            RTK_TRY_VOID(cmds_ns::system::json_cmd::run(rtk::Path(c.file), c.depth, c.keys_only,
                                                        verbose));
          }
          return 0;
        } else if constexpr (std::is_same_v<T, Deps>) {
          RTK_TRY_VOID(cmds_ns::system::deps::run(rtk::Path(c.path), verbose));
          return 0;
        } else if constexpr (std::is_same_v<T, Env>) {
          std::optional<std::string_view> filter;
          if (c.filter.has_value()) filter = std::string_view(*c.filter);
          RTK_TRY_VOID(cmds_ns::system::env_cmd::run(filter, verbose));
          return 0;
        } else if constexpr (std::is_same_v<T, Find>) {
          return cmds_ns::system::find_cmd::run_from_args(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Diff>) {
          if (c.file2.has_value()) {
            return cmds_ns::git::diff_cmd::run(rtk::Path(c.file1), rtk::Path(*c.file2), verbose);
          }
          if (c.file1 == "-") {
            RTK_TRY_VOID(cmds_ns::git::diff_cmd::run_stdin(verbose));
            return 0;
          }
          // `diff` rejects a lone file operand as a usage error, exit 2, before
          // opening it, so `diff <file> && next` stops here too.
          rtk::io::eprintln("diff: missing operand after '{}'", c.file1);
          return 2;
        } else if constexpr (std::is_same_v<T, Log>) {
          if (c.file.has_value()) {
            RTK_TRY_VOID(cmds_ns::system::log_cmd::run_file(rtk::Path(*c.file), verbose));
          } else {
            RTK_TRY_VOID(cmds_ns::system::log_cmd::run_stdin(verbose));
          }
          return 0;
        } else if constexpr (std::is_same_v<T, Dotnet>) {
          if (const auto* b = std::get_if<DotnetBuildCmd>(&c.command)) {
            return cmds_ns::dotnet::dotnet_cmd::run_build(b->args, verbose);
          }
          if (const auto* t = std::get_if<DotnetTestCmd>(&c.command)) {
            return cmds_ns::dotnet::dotnet_cmd::run_test(t->args, verbose);
          }
          if (const auto* r = std::get_if<DotnetRestoreCmd>(&c.command)) {
            return cmds_ns::dotnet::dotnet_cmd::run_restore(r->args, verbose);
          }
          if (const auto* f = std::get_if<DotnetFormatCmd>(&c.command)) {
            return cmds_ns::dotnet::dotnet_cmd::run_format(f->args, verbose);
          }
          return cmds_ns::dotnet::dotnet_cmd::run_passthrough(
              std::get<DotnetOther>(c.command).args, verbose);
        } else if constexpr (std::is_same_v<T, Docker>) {
          return run_docker(c, verbose);
        } else if constexpr (std::is_same_v<T, Kubectl>) {
          return run_k8s("kubectl", c.command, verbose);
        } else if constexpr (std::is_same_v<T, Oc>) {
          return run_k8s("oc", c.command, verbose);
        } else if constexpr (std::is_same_v<T, Summary>) {
          require_single_script("summary", c.shell, c.command);
          return RTK_TRY(cmds_ns::system::summary::run(c.command, c.shell, verbose)
                             .context("Failed to run summary command"));
        } else if constexpr (std::is_same_v<T, Grep>) {
          return cmds_ns::system::search::run(cmds_ns::system::search::Engine::Grep, c.max_len,
                                              c.max, c.context_only, c.extra_args, verbose);
        } else if constexpr (std::is_same_v<T, Rg>) {
          return cmds_ns::system::search::run(cmds_ns::system::search::Engine::Rg, 80, 200, false,
                                              c.extra_args, verbose);
        } else if constexpr (std::is_same_v<T, AstGrep>) {
          return cmds_ns::system::ast_grep_cmd::run(c.extra_args);
        } else if constexpr (std::is_same_v<T, Wget>) {
          if (c.output.has_value() && *c.output == "-") {
            return cmds_ns::cloud::wget_cmd::run_stdout(c.url, c.args, verbose);
          }
          // Pass -O <file> through to wget via args.
          std::vector<std::string> all_args;
          if (c.output.has_value()) {
            all_args.push_back("-O");
            all_args.push_back(*c.output);
          }
          all_args.insert(all_args.end(), c.args.begin(), c.args.end());
          return cmds_ns::cloud::wget_cmd::run(c.url, all_args, verbose);
        } else if constexpr (std::is_same_v<T, Nix>) {
          return cmds_ns::system::nix_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Wc>) {
          return cmds_ns::system::wc_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Gain>) {
          RTK_TRY_VOID(rtk::analytics::gain::run(c.project, c.graph, c.history, c.quota, c.tier,
                                                 c.daily, c.weekly, c.monthly, c.all, c.format,
                                                 c.failures, c.recalls, c.reset, c.yes, c.watch,
                                                 verbose));
          return 0;
        } else if constexpr (std::is_same_v<T, Config>) {
          if (c.action.has_value()) {
            const ConfigRecall& recall = std::get<ConfigRecall>(*c.action);
            if (!recall.mode.has_value()) {
              RTK_TRY_VOID(rtk::core::config::show_recall_mode());
            } else {
              const std::string& mode = *recall.mode;
              std::optional<rtk::core::retriever::RecoveryMode> parsed_mode;
              if (mode == "sqlite") parsed_mode = rtk::core::retriever::RecoveryMode::Sqlite;
              else if (mode == "tee") parsed_mode = rtk::core::retriever::RecoveryMode::Tee;
              else if (mode == "disabled") parsed_mode = rtk::core::retriever::RecoveryMode::Disabled;
              if (!parsed_mode.has_value()) {
                return rtk::Err(rtk::Error::msg(fmt::format(
                    "unknown recall mode '{}' (expected sqlite, tee or disabled)", mode)));
              }
              RTK_TRY_VOID(rtk::core::config::set_recall_mode(*parsed_mode));
            }
          } else if (c.create) {
            RTK_TRY_VOID(rtk::core::config::Config::create_default().map([](const rtk::PathBuf&) { return rtk::Unit{}; }));
          } else {
            RTK_TRY_VOID(rtk::core::config::show_config());
          }
          return 0;
        } else if constexpr (std::is_same_v<T, Vitest>) {
          return cmds_ns::js::vitest_cmd::run_vitest(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Jest>) {
          return cmds_ns::js::vitest_cmd::run_jest(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Ctest>) {
          return cmds_ns::system::ctest_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Prisma>) {
          return run_prisma(c, verbose);
        } else if constexpr (std::is_same_v<T, Tsc>) {
          return cmds_ns::js::tsc_cmd::run(std::nullopt, c.args, verbose);
        } else if constexpr (std::is_same_v<T, Next>) {
          return cmds_ns::js::next_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Ng>) {
          return cmds_ns::js::ng_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Lint>) {
          return cmds_ns::js::lint_cmd::run(std::nullopt, c.args, verbose);
        } else if constexpr (std::is_same_v<T, Prettier>) {
          return cmds_ns::js::prettier_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Format>) {
          return cmds_ns::system::format_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Playwright>) {
          return cmds_ns::js::playwright_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Cargo>) {
          return cmds_ns::rust::cargo_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Npm>) {
          return cmds_ns::js::npm_cmd::run(c.args, verbose, cli.skip_env);
        } else if constexpr (std::is_same_v<T, Npx>) {
          if (c.args.empty()) return rtk::Err(rtk::Error::msg("npx requires a command argument"));
          const std::vector<std::string>& args = c.args;
          const std::string& tool = args[0];
          if (tool == "tsc" || tool == "typescript") {
            return cmds_ns::js::tsc_cmd::run(std::string_view("npx"),
                                             std::vector<std::string>(args.begin() + 1, args.end()),
                                             verbose);
          }
          if (tool == "eslint") {
            return cmds_ns::js::lint_cmd::run(std::string_view("npx"), args, verbose);
          }
          if (tool == "prisma") {
            return cmds_ns::js::npm_cmd::exec(args, verbose, cli.skip_env);
          }
          if (tool == "next") {
            return cmds_ns::js::next_cmd::run(
                std::vector<std::string>(args.begin() + 1, args.end()), verbose);
          }
          if (tool == "prettier") {
            return cmds_ns::js::prettier_cmd::run(
                std::vector<std::string>(args.begin() + 1, args.end()), verbose);
          }
          if (tool == "playwright") {
            return cmds_ns::js::playwright_cmd::run(
                std::vector<std::string>(args.begin() + 1, args.end()), verbose);
          }
          return cmds_ns::js::npm_cmd::exec(args, verbose, cli.skip_env);
        } else if constexpr (std::is_same_v<T, Bun>) {
          if (const auto* i = std::get_if<BunInstall>(&c.command)) {
            return cmds_ns::js::bun_cmd::run_pkg("install", i->args, verbose);
          }
          if (const auto* a = std::get_if<BunAdd>(&c.command)) {
            return cmds_ns::js::bun_cmd::run_pkg("add", a->args, verbose);
          }
          if (const auto* r = std::get_if<BunRemove>(&c.command)) {
            return cmds_ns::js::bun_cmd::run_pkg("remove", r->args, verbose);
          }
          if (const auto* r = std::get_if<BunRun>(&c.command)) {
            std::vector<std::string> args{"run"};
            args.insert(args.end(), r->args.begin(), r->args.end());
            return cmds_ns::js::bun_cmd::run_passthrough(args, verbose);
          }
          if (const auto* b = std::get_if<BunBuild>(&c.command)) {
            return cmds_ns::js::bun_cmd::run_pkg("build", b->args, verbose);
          }
          if (const auto* t = std::get_if<BunTest>(&c.command)) {
            return cmds_ns::js::bun_cmd::run_pkg("test", t->args, verbose);
          }
          if (const auto* pm = std::get_if<BunPm>(&c.command)) {
            if (const auto* ls = std::get_if<BunPmLs>(&pm->command)) {
              return cmds_ns::js::bun_cmd::run_pm_ls(ls->args, verbose);
            }
            std::vector<std::string> args{"pm"};
            const auto& other = std::get<BunPmOther>(pm->command).args;
            args.insert(args.end(), other.begin(), other.end());
            return cmds_ns::js::bun_cmd::run_passthrough(args, verbose);
          }
          if (const auto* x = std::get_if<BunX>(&c.command)) {
            return run_bunx_tool(x->args, verbose, cli.skip_env);
          }
          return cmds_ns::js::bun_cmd::run_passthrough(std::get<BunOther>(c.command).args, verbose);
        } else if constexpr (std::is_same_v<T, Bunx>) {
          return run_bunx_tool(c.args, verbose, cli.skip_env);
        } else if constexpr (std::is_same_v<T, Deno>) {
          if (const auto* t = std::get_if<DenoTest>(&c.command)) {
            return cmds_ns::js::deno_cmd::run_test(t->args, verbose);
          }
          if (const auto* ch = std::get_if<DenoCheck>(&c.command)) {
            return cmds_ns::js::deno_cmd::run_check(ch->args, verbose);
          }
          if (const auto* l = std::get_if<DenoLint>(&c.command)) {
            return cmds_ns::js::deno_cmd::run_lint(l->args, verbose);
          }
          if (const auto* cp = std::get_if<DenoCompile>(&c.command)) {
            return cmds_ns::js::deno_cmd::run_compile(cp->args, verbose);
          }
          // run / task / install / other: the subcommand word, then the args.
          const std::string* word = nullptr;
          const std::vector<std::string>* rest = nullptr;
          if (const auto* r = std::get_if<DenoRun>(&c.command)) { word = nullptr; rest = &r->args; }
          if (word == nullptr && rest == nullptr) {
            if (const auto* t = std::get_if<DenoTask>(&c.command)) rest = &t->args;
            if (const auto* i = std::get_if<DenoInstall>(&c.command)) rest = &i->args;
            if (const auto* o = std::get_if<DenoOther>(&c.command)) rest = &o->args;
          }
          std::vector<std::string> args;
          if (std::holds_alternative<DenoRun>(c.command)) args.push_back("run");
          else if (std::holds_alternative<DenoTask>(c.command)) args.push_back("task");
          else if (std::holds_alternative<DenoInstall>(c.command)) args.push_back("install");
          if (rest != nullptr) args.insert(args.end(), rest->begin(), rest->end());
          return cmds_ns::js::deno_cmd::run_passthrough(args, verbose);
        } else if constexpr (std::is_same_v<T, Curl>) {
          return cmds_ns::cloud::curl_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Ruff>) {
          return cmds_ns::python::ruff_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Sqlfluff>) {
          return cmds_ns::python::sqlfluff_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Pytest>) {
          return cmds_ns::python::pytest_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Mypy>) {
          return cmds_ns::python::mypy_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Php>) {
          return cmds_ns::php::php_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Phpunit>) {
          return cmds_ns::php::phpunit_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Phpstan>) {
          return cmds_ns::php::phpstan_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Pest>) {
          return cmds_ns::php::pest_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Paratest>) {
          return cmds_ns::php::paratest_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Ecs>) {
          return cmds_ns::php::ecs_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Pint>) {
          return cmds_ns::php::pint_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Phpt>) {
          return cmds_ns::php::phpt_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Rake>) {
          return cmds_ns::ruby::rake_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Rubocop>) {
          return cmds_ns::ruby::rubocop_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Rspec>) {
          return cmds_ns::ruby::rspec_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Pip>) {
          return cmds_ns::python::pip_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Uv>) {
          return cmds_ns::python::uv_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Go>) {
          if (const auto* t = std::get_if<GoTestCmd>(&c.command)) {
            return cmds_ns::go::go_cmd::run_test(t->args, verbose);
          }
          if (const auto* b = std::get_if<GoBuildCmd>(&c.command)) {
            return cmds_ns::go::go_cmd::run_build(b->args, verbose);
          }
          if (const auto* v = std::get_if<GoVetCmd>(&c.command)) {
            return cmds_ns::go::go_cmd::run_vet(v->args, verbose);
          }
          return cmds_ns::go::go_cmd::run_other(std::get<GoOther>(c.command).args, verbose);
        } else if constexpr (std::is_same_v<T, Sbt>) {
          if (const auto* t = std::get_if<SbtTestCmd>(&c.command)) {
            return cmds_ns::scala::sbt_cmd::run_test(t->args, verbose);
          }
          if (const auto* cp = std::get_if<SbtCompileCmd>(&c.command)) {
            return cmds_ns::scala::sbt_cmd::run_compile(cp->args, verbose);
          }
          if (const auto* r = std::get_if<SbtRunCmd>(&c.command)) {
            return cmds_ns::scala::sbt_cmd::run_run(r->args, verbose);
          }
          return cmds_ns::scala::sbt_cmd::run_other(std::get<SbtOther>(c.command).args, verbose);
        } else if constexpr (std::is_same_v<T, Gt>) {
          if (const auto* l = std::get_if<GtLog>(&c.command)) {
            return cmds_ns::git::gt_cmd::run_log(l->args, verbose);
          }
          if (const auto* s2 = std::get_if<GtSubmit>(&c.command)) {
            return cmds_ns::git::gt_cmd::run_submit(s2->args, verbose);
          }
          if (const auto* sy = std::get_if<GtSync>(&c.command)) {
            return cmds_ns::git::gt_cmd::run_sync(sy->args, verbose);
          }
          if (const auto* r = std::get_if<GtRestack>(&c.command)) {
            return cmds_ns::git::gt_cmd::run_restack(r->args, verbose);
          }
          if (const auto* cr = std::get_if<GtCreate>(&c.command)) {
            return cmds_ns::git::gt_cmd::run_create(cr->args, verbose);
          }
          if (const auto* b = std::get_if<GtBranchCmd>(&c.command)) {
            return cmds_ns::git::gt_cmd::run_branch(b->args, verbose);
          }
          return cmds_ns::git::gt_cmd::run_other(std::get<GtOther>(c.command).args, verbose);
        } else if constexpr (std::is_same_v<T, GolangciLint>) {
          return cmds_ns::go::golangci_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Gradlew>) {
          return cmds_ns::jvm::gradlew_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Mvn>) {
          return cmds_ns::jvm::mvn_cmd::run(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Mvnd>) {
          return cmds_ns::jvm::mvn_cmd::run_daemon(c.args, verbose);
        } else if constexpr (std::is_same_v<T, Rewrite>) {
          std::string cmd;
          for (size_t k = 0; k < c.args.size(); ++k) {
            if (k != 0) cmd += " ";
            cmd += c.args[k];
          }
          RTK_TRY_VOID(rtk::hooks::rewrite_cmd::run(cmd));
          return 0;
        } else if constexpr (std::is_same_v<T, Pipe>) {
          std::optional<std::string_view> filter;
          if (c.filter.has_value()) filter = std::string_view(*c.filter);
          RTK_TRY_VOID(cmds_ns::system::pipe_cmd::run(filter, c.passthrough));
          return 0;
        } else if constexpr (std::is_same_v<T, Recall>) {
          rtk::core::retriever::RecallArgs args;
          if (c.hash.has_value()) args.hash = std::string_view(*c.hash);
          args.full = c.full;
          args.from = c.from;
          args.lines = c.lines;
          if (c.grep.has_value()) args.grep = std::string_view(*c.grep);
          args.list = c.list;
          return rtk::core::retriever::run_recall(args);
        } else if constexpr (std::is_same_v<T, Trust>) {
          RTK_TRY_VOID(rtk::hooks::trust::run_trust(c.list, c.yes));
          return 0;
        } else if constexpr (std::is_same_v<T, Untrust>) {
          RTK_TRY_VOID(rtk::hooks::trust::run_untrust());
          return 0;
        } else if constexpr (std::is_same_v<T, Verify>) {
          RTK_TRY_VOID(rtk::hooks::verify_cmd::run(c.filter, c.require_all));
          return 0;
        } else if constexpr (std::is_same_v<T, Run>) {
          return run_run(c, verbose);
        } else if constexpr (std::is_same_v<T, Bypass>) {
          return run_bypass(c, verbose);
        } else {
          static_assert(sizeof(T) == 0, "an unhandled Commands variant");
          return 0;
        }
      },
      cli.command);
}

namespace {

/// `Commands::Run`: one argv, or one script through an explicit shell.
int32_t run_run(const Run& r, uint8_t verbose) {
  (void)verbose;
  const bool no_command =
      !r.command.has_value() || rtk::str::trim(*r.command).empty();
  if (no_command && r.args.empty()) return 0;

  rtk::Result<rtk::core::shell::Launch> launch =
      rtk::Err(rtk::Error::msg("unreachable"));
  std::string description;
  std::string program;
  if (r.command.has_value()) {
    launch = rtk::core::shell::shell_command(*r.command, r.shell)
                 .context("Failed to prepare run shell command");
    description = fmt::format("shell command: {}", *r.command);
    program = std::string(rtk::core::shell::program_name({}, r.shell));
  } else {
    launch = rtk::core::shell::direct_command(r.args)
                 .context("Failed to prepare direct run command");
    description = rtk::core::shell::display_command(r.args);
    program = std::string(rtk::core::shell::program_name(r.args, std::nullopt));
  }
  if (launch.is_err()) throw rtk::Panic{launch.error().to_string()};

  if (auto* ready = std::get_if<rtk::core::shell::Ready>(&launch.value())) {
    rtk::Result<rtk::ExitStatus> status = ready->command.status();
    if (status.is_ok()) {
      return rtk::core::utils::exit_code_from_status(status.value(), "run");
    }
    const rtk::Error error =
        rtk::Error::from_io(*status.error().io()).context(
            fmt::format("Failed to execute {}", description));
    if (const auto outcome = rtk::core::shell::spawn_failure(program, error)) {
      rtk::io::eprint("{}", outcome->message);
      return outcome->code;
    }
    throw rtk::Panic{error.to_string_alternate()};
  }
  // `rtk run` is a raw passthrough, so it reports a program it cannot run the
  // way a shell does: the message on stderr and the shell's own exit code.
  const auto& outcome = std::get<rtk::core::shell::Unrunnable>(launch.value());
  rtk::io::eprint("{}", outcome.message);
  return outcome.code;
}

/// `Commands::Bypass`: run the command unfiltered and record the usage.
int32_t run_bypass(const Bypass& b, uint8_t verbose) {
  if (b.args.empty()) {
    throw rtk::Panic{
        "bypass requires a command to execute\nUsage: rtk bypass <command> [args...]"};
  }
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  // A single quoted arg containing spaces is split respecting quotes: `rtk
  // bypass 'git log --format="%H %s"'` runs git with `log` and the format.
  std::string cmd_name;
  std::vector<std::string> cmd_args;
  if (b.args.size() == 1) {
    const std::string& full = b.args[0];
    const std::vector<std::string> parts = rtk::discover::lexer::shell_split(full);
    if (parts.size() > 1) {
      cmd_name = parts[0];
      cmd_args.assign(parts.begin() + 1, parts.end());
    } else {
      cmd_name = full;
    }
  } else {
    cmd_name = b.args[0];
    cmd_args.assign(b.args.begin() + 1, b.args.end());
  }

  if (verbose > 0) {
    std::string joined;
    for (size_t i = 0; i < cmd_args.size(); ++i) {
      if (i != 0) joined += " ";
      joined += cmd_args[i];
    }
    rtk::io::eprintln("Bypass mode: {} {}", cmd_name, joined);
  }

  // The child's output goes through unfiltered; both pipes are captured so the
  // usage can be recorded, and re-emitted as it arrives so a long command still
  // streams.
  rtk::Command cmd = rtk::core::utils::resolved_command(cmd_name);
  cmd.args(cmd_args);
  cmd.stdout(rtk::Stdio::piped());
  cmd.stderr(rtk::Stdio::piped());
  rtk::Result<rtk::Child> child = cmd.spawn();
  if (child.is_err()) {
    throw rtk::Panic{fmt::format("Failed to execute command: {}", cmd_name)};
  }

  constexpr size_t CAP = 1'048'576;
  std::optional<rtk::PipeReader> out_pipe = child.value().take_stdout();
  std::optional<rtk::PipeReader> err_pipe = child.value().take_stderr();
  std::string captured_out;
  std::string captured_err;

  std::thread out_thread([&] {
    if (!out_pipe.has_value()) return;
    std::string buf(8192, '\0');
    for (;;) {
      rtk::Result<size_t> n = out_pipe->read(buf.data(), buf.size());
      if (n.is_err() || n.value() == 0) break;
      const std::string_view chunk(buf.data(), n.value());
      if (captured_out.size() < CAP) {
        captured_out.append(chunk.substr(0, CAP - captured_out.size()));
      }
      rtk::io::stdout_write_str(chunk);
      (void)rtk::io::stdout_flush();
    }
  });
  std::thread err_thread([&] {
    if (!err_pipe.has_value()) return;
    std::string buf(8192, '\0');
    for (;;) {
      rtk::Result<size_t> n = err_pipe->read(buf.data(), buf.size());
      if (n.is_err() || n.value() == 0) break;
      const std::string_view chunk(buf.data(), n.value());
      if (captured_err.size() < CAP) {
        captured_err.append(chunk.substr(0, CAP - captured_err.size()));
      }
      rtk::io::stderr_write_str(chunk);
      (void)rtk::io::stderr_flush();
    }
  });

  rtk::Result<rtk::ExitStatus> status = child.value().wait();
  out_thread.join();
  err_thread.join();
  if (status.is_err()) {
    throw rtk::Panic{fmt::format("Failed waiting for command: {}", cmd_name)};
  }

  const std::string full_output = captured_out + captured_err;
  const std::string label = proxy_label(cmd_name, cmd_args);
  // Tracking: input equals output, since nothing was filtered.
  timer.track(label, fmt::format("rtk bypass {}", label), full_output, full_output);
  return rtk::core::utils::exit_code_from_status(status.value(), cmd_name);
}

}  // namespace

rtk::Result<int32_t> run_fallback(const ParseError& error) {
  // A command line clap rejected still runs, through the same TOML/raw path a
  // passthrough command takes; the parse error is recorded, not shown, unless
  // the command is an rtk meta command.
  const std::vector<std::string> raw_args(rtk::env::args().begin() + 1, rtk::env::args().end());
  auto first = raw_args.begin();
  while (first != raw_args.end()) {
    const std::string_view arg = *first;
    if (arg != "--verbose" && arg != "--skip-env" && arg != "--help" && arg != "--version" &&
        !(arg.size() > 1 && arg.front() == '-' &&
          arg.substr(1).find_first_not_of("vhV") == std::string_view::npos)) {
      break;
    }
    ++first;
  }
  const std::vector<std::string> args(first, raw_args.end());
  if (args.empty() || std::string_view(args.front()).starts_with('-')) {
    rtk::io::eprint("{}", error.message.empty() ? std::string(error.usage) : error.message);
    rtk::process_exit(2);
  }
  for (const std::string_view meta : rtk::core::constants::RTK_META_COMMANDS) {
    if (args[0] == meta) {
      rtk::io::eprint("{}", error.message.empty() ? std::string(error.usage) : error.message);
      rtk::process_exit(2);
    }
  }
  const std::string raw_command = [&] {
    std::string s;
    for (size_t i = 0; i < args.size(); ++i) {
      if (i != 0) s += " ";
      s += args[i];
    }
    return s;
  }();
  const std::string tracked_command = rtk::core::shell::display_command(args);
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::Command cmd = rtk::core::utils::resolved_command(args[0]);
  cmd.args(std::vector<std::string>(args.begin() + 1, args.end()));
  cmd.stdin(rtk::Stdio::inherit());
  cmd.stdout(rtk::Stdio::inherit());
  namespace toml_filter = rtk::core::toml_filter;
  namespace tee = rtk::core::tee;
  const auto base = rtk::Path(args.front()).file_name();
  const std::string lookup_command =
      base.value_or(args.front()) + raw_command.substr(args.front().size());
  const auto* filter = toml_filter::toml_disabled()
                           ? nullptr : toml_filter::find_matching_filter(lookup_command);
  if (filter) {
    cmd.stdout(rtk::Stdio::piped());
    cmd.stderr(filter->filter_stderr ? rtk::Stdio::piped() : rtk::Stdio::inherit());
    auto output = cmd.output();
    if (output.is_err()) {
      rtk::core::tracking::record_parse_failure_silent(tracked_command, error.message, false);
      rtk::io::eprintln("[rtk: {}]", output.error().to_string());
      return 127;
    }
    const auto& result = output.value();
    const int exit_code = rtk::core::utils::exit_code_from_output(result, raw_command);
    std::string raw = rtk::core::utils::decode_process_output(result.stdout_);
    if (filter->filter_stderr) raw += rtk::core::utils::decode_process_output(result.stderr_);
    const auto [filtered, loss] = toml_filter::apply_filter_with_info(*filter, raw);
    const bool lossy = !std::holds_alternative<toml_filter::Lossiness::None>(loss.value());
    std::optional<std::string> hint;
    if (!result.status.success()) {
      hint = tee::tee_and_hint(raw, raw_command, exit_code);
    } else if (const auto* tail = std::get_if<toml_filter::Lossiness::Tail>(&loss.value())) {
      hint = tee::force_tee_tail_hint(tail->tee_payload, raw_command, tail->tail_offset);
    } else if (lossy) {
      hint = tee::force_tee_hint(raw, raw_command);
    }
    const auto shown = rtk::core::runner::emit_guarded(
        lossy && !hint ? raw : filtered,
        hint ? std::optional<std::string_view>(*hint) : std::nullopt, raw);
    timer.track(tracked_command, fmt::format("rtk:toml {}", tracked_command), raw, shown);
    rtk::core::tracking::record_parse_failure_silent(tracked_command, error.message, true);
    return exit_code;
  }
  cmd.stderr(rtk::Stdio::inherit());
  rtk::Result<rtk::ExitStatus> status = cmd.status();
  if (status.is_err()) {
    rtk::core::tracking::record_parse_failure_silent(tracked_command, error.message, false);
    rtk::io::eprintln("[rtk: {}]", status.error().to_string());
    return 127;
  }
  timer.track_passthrough(tracked_command, fmt::format("rtk fallback: {}", tracked_command));
  rtk::core::tracking::record_parse_failure_silent(tracked_command, error.message, true);
  return rtk::core::utils::exit_code_from_status(status.value(), raw_command);
}

}  // namespace rtk::cli
