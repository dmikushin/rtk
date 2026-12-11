// The command line: lib.rs's `Cli`, `Commands` and their sub-enums, and the
// entry point.
//
// clap is gone; cpp/PORTING.md's "The CLI layer" says how the surface is
// parsed (getopt_long in `+:` mode for the subcommands that carry options,
// hand-written dispatch and constraints). The shapes here are lib.rs's, so a
// dispatch arm reads the same as the Rust one it came from:
//
//   Rust                              C++
//   Commands::Ls { args }             auto* c = std::get_if<Ls>(&cmd)
//   GitCommands::Status { args }      std::get_if<GitStatus>(&c->command)
//
// A variant with no fields is a struct with no fields, as in Rust's unit
// variants (`Untrust{}`).
#pragma once

#include "compat/result.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace rtk::cli {

// ---- nested subcommands -------------------------------------------------------

struct GitDiff { std::vector<std::string> args; };
struct GitLog { std::vector<std::string> args; };
struct GitStatus { std::vector<std::string> args; };
struct GitShow { std::vector<std::string> args; };
struct GitAdd { std::vector<std::string> args; };
struct GitCommit { std::vector<std::string> args; };
struct GitCheckout { std::vector<std::string> args; };
struct GitPush { std::vector<std::string> args; };
struct GitPull { std::vector<std::string> args; };
struct GitBranchCmd { std::vector<std::string> args; };
struct GitFetch { std::vector<std::string> args; };
struct GitStash {
  std::optional<std::string> subcommand;
  std::vector<std::string> args;
};
struct GitWorktree { std::vector<std::string> args; };
struct GitLsTree { std::vector<std::string> args; };
struct GitOther { std::vector<std::string> args; };  // Vec<OsString>
using GitCommands = std::variant<GitDiff, GitLog, GitStatus, GitShow, GitAdd, GitCommit, GitCheckout,
                                 GitPush, GitPull, GitBranchCmd, GitFetch, GitStash, GitWorktree,
                                 GitLsTree, GitOther>;

struct PnpmList {
  std::string depth;  // default "0"; -D/--depth
  std::vector<std::string> args;
};
struct PnpmOutdated { std::vector<std::string> args; };
struct PnpmInstall { std::vector<std::string> args; };
struct PnpmTypecheck { std::vector<std::string> args; };
struct PnpmOther { std::vector<std::string> args; };
using PnpmCommands = std::variant<PnpmList, PnpmOutdated, PnpmInstall, PnpmTypecheck, PnpmOther>;

struct ComposePs { bool all = false; };
struct ComposeLogs {
  std::optional<std::string> service;
  std::optional<std::string> tail;
};
struct ComposeBuild { std::optional<std::string> service; };
struct ComposeOther { std::vector<std::string> args; };
using ComposeCommands = std::variant<ComposePs, ComposeLogs, ComposeBuild, ComposeOther>;

struct DockerPs { bool all = false; };
struct DockerImages {};
struct DockerLogs { std::string container; };
struct DockerCompose { ComposeCommands command; };
struct DockerOther { std::vector<std::string> args; };
using DockerCommands = std::variant<DockerPs, DockerImages, DockerLogs, DockerCompose, DockerOther>;

struct KubectlGet { std::vector<std::string> args; };
struct KubectlPods {
  std::optional<std::string> namespace_;
  bool all = false;  // -A/--all-namespaces
  std::vector<std::string> extra;
};
struct KubectlServices {
  std::optional<std::string> namespace_;
  bool all = false;
  std::vector<std::string> extra;
};
struct KubectlLogs {
  std::string pod;
  std::optional<std::string> container;
};
struct KubectlOther { std::vector<std::string> args; };
using KubectlCommands =
    std::variant<KubectlGet, KubectlPods, KubectlServices, KubectlLogs, KubectlOther>;

// `oc` mirrors `kubectl` variant for variant in lib.rs.
using OcGet = KubectlGet;
using OcPods = KubectlPods;
using OcServices = KubectlServices;
using OcLogs = KubectlLogs;
using OcOther = KubectlOther;
using OcCommands = KubectlCommands;

struct PrismaGenerate { std::vector<std::string> args; };
struct PrismaMigrateDev {
  std::optional<std::string> name;
  std::vector<std::string> args;
};
struct PrismaMigrateStatus { std::vector<std::string> args; };
struct PrismaMigrateDeploy { std::vector<std::string> args; };
using PrismaMigrateCommands =
    std::variant<PrismaMigrateDev, PrismaMigrateStatus, PrismaMigrateDeploy>;
struct PrismaMigrate { PrismaMigrateCommands command; };
struct PrismaDbPush { std::vector<std::string> args; };
using PrismaCommands = std::variant<PrismaGenerate, PrismaMigrate, PrismaDbPush>;

struct DotnetBuildCmd { std::vector<std::string> args; };
struct DotnetTestCmd { std::vector<std::string> args; };
struct DotnetRestoreCmd { std::vector<std::string> args; };
struct DotnetFormatCmd { std::vector<std::string> args; };
struct DotnetOther { std::vector<std::string> args; };
using DotnetCommands =
    std::variant<DotnetBuildCmd, DotnetTestCmd, DotnetRestoreCmd, DotnetFormatCmd, DotnetOther>;

struct GoTestCmd { std::vector<std::string> args; };
struct GoBuildCmd { std::vector<std::string> args; };
struct GoVetCmd { std::vector<std::string> args; };
struct GoOther { std::vector<std::string> args; };
using GoCommands = std::variant<GoTestCmd, GoBuildCmd, GoVetCmd, GoOther>;

struct SbtTestCmd { std::vector<std::string> args; };
struct SbtCompileCmd { std::vector<std::string> args; };
struct SbtRunCmd { std::vector<std::string> args; };
struct SbtOther { std::vector<std::string> args; };
using SbtCommands = std::variant<SbtTestCmd, SbtCompileCmd, SbtRunCmd, SbtOther>;

struct BunInstall { std::vector<std::string> args; };
struct BunRun { std::vector<std::string> args; };
struct BunBuild { std::vector<std::string> args; };
struct BunTest { std::vector<std::string> args; };
struct BunAdd { std::vector<std::string> args; };
struct BunRemove { std::vector<std::string> args; };
struct BunPmLs { std::vector<std::string> args; };
struct BunPmOther { std::vector<std::string> args; };
using BunPmCommands = std::variant<BunPmLs, BunPmOther>;
struct BunPm { BunPmCommands command; };
struct BunX { std::vector<std::string> args; };
struct BunOther { std::vector<std::string> args; };
using BunCommands =
    std::variant<BunInstall, BunRun, BunBuild, BunTest, BunAdd, BunRemove, BunPm, BunX, BunOther>;

struct DenoRun { std::vector<std::string> args; };
struct DenoCheck { std::vector<std::string> args; };
struct DenoLint { std::vector<std::string> args; };
struct DenoTest { std::vector<std::string> args; };
struct DenoTask { std::vector<std::string> args; };
struct DenoCompile { std::vector<std::string> args; };
struct DenoInstall { std::vector<std::string> args; };
struct DenoOther { std::vector<std::string> args; };
using DenoCommands = std::variant<DenoRun, DenoCheck, DenoLint, DenoTest, DenoTask, DenoCompile,
                                  DenoInstall, DenoOther>;

struct GtLog { std::vector<std::string> args; };
struct GtSubmit { std::vector<std::string> args; };
struct GtSync { std::vector<std::string> args; };
struct GtRestack { std::vector<std::string> args; };
struct GtCreate { std::vector<std::string> args; };
struct GtBranchCmd { std::vector<std::string> args; };
struct GtOther { std::vector<std::string> args; };
using GtCommands = std::variant<GtLog, GtSubmit, GtSync, GtRestack, GtCreate, GtBranchCmd, GtOther>;

struct ConfigRecall { std::optional<std::string> mode; };
using ConfigAction = std::variant<ConfigRecall>;

// ---- top-level commands -------------------------------------------------------

struct Ls { std::vector<std::string> args; };
struct Tree { std::vector<std::string> args; };
struct Read {
  std::vector<std::string> files;
  std::string level = "none";
  std::optional<size_t> max_lines;
  std::optional<size_t> head_lines;
  std::optional<size_t> tail_lines;
  bool line_numbers = false;
};
struct Smart {
  std::string file;
  std::string model = "heuristic";
  bool force_download = false;
};
struct Git {
  std::vector<std::string> directory;        // -C, repeatable
  std::vector<std::string> config_override;  // -c, repeatable
  std::optional<std::string> git_dir;
  std::optional<std::string> work_tree;
  bool no_pager = false;
  bool no_optional_locks = false;
  bool bare = false;
  bool literal_pathspecs = false;
  GitCommands command;
};
struct Gh {
  std::string subcommand;
  std::vector<std::string> args;
};
struct Glab {
  std::optional<std::string> repo;
  std::optional<std::string> group;
  std::string subcommand;
  std::vector<std::string> args;
};
struct Aws {
  std::string subcommand;
  std::vector<std::string> args;
};
struct Psql { std::vector<std::string> args; };
struct Pnpm {
  std::vector<std::string> filter;  // -F, repeatable
  bool recursive = false;
  bool workspace_root = false;
  PnpmCommands command;
};
struct Err {
  std::optional<std::string> shell;
  std::vector<std::string> command;
};
struct Test {
  std::optional<std::string> shell;
  std::vector<std::string> command;
};
struct JsonCmd {
  std::string file;
  size_t depth = 5;
  bool keys_only = false;
};
struct Deps { std::string path = "."; };
struct Env { std::optional<std::string> filter; };
struct Find { std::vector<std::string> args; };
struct Diff {
  std::string file1;
  std::optional<std::string> file2;
};
struct Log { std::optional<std::string> file; };
struct Dotnet { DotnetCommands command; };
struct Docker { DockerCommands command; };
struct Kubectl { KubectlCommands command; };
struct Oc { OcCommands command; };
struct Summary {
  std::optional<std::string> shell;
  std::vector<std::string> command;
};
struct Grep {
  size_t max_len = 80;
  size_t max = 200;
  bool context_only = false;
  std::vector<std::string> extra_args;
};
struct Rg { std::vector<std::string> extra_args; };
struct AstGrep { std::vector<std::string> extra_args; };
struct Wget {
  std::string url;
  std::optional<std::string> output;
  std::vector<std::string> args;
};
struct Wc { std::vector<std::string> args; };
struct Config {
  bool create = false;
  std::optional<ConfigAction> action;
};
struct Jest { std::vector<std::string> args; };
struct Vitest { std::vector<std::string> args; };
struct Ctest { std::vector<std::string> args; };
struct Prisma { PrismaCommands command; };
struct Tsc { std::vector<std::string> args; };
struct Ng { std::vector<std::string> args; };
struct Next { std::vector<std::string> args; };
struct Nix { std::vector<std::string> args; };
struct Lint { std::vector<std::string> args; };
struct Prettier { std::vector<std::string> args; };
struct Format { std::vector<std::string> args; };
struct Playwright { std::vector<std::string> args; };
struct Cargo { std::vector<std::string> args; };
struct Npm { std::vector<std::string> args; };
struct Npx { std::vector<std::string> args; };
struct Bun { BunCommands command; };
struct Bunx { std::vector<std::string> args; };
struct Curl { std::vector<std::string> args; };
struct Run {
  std::optional<std::string> command;
  std::optional<std::string> shell;
  std::vector<std::string> args;
};
struct Bypass { std::vector<std::string> args; };  // Vec<OsString>
struct Recall {
  std::optional<std::string> hash;
  bool full = false;
  std::optional<size_t> from;
  std::optional<size_t> lines;
  std::optional<std::string> grep;
  bool list = false;
};
struct Pipe {
  std::optional<std::string> filter;
  bool passthrough = false;
};
struct Trust {
  bool list = false;
  bool yes = false;
};
struct Untrust {};
struct Verify {
  std::optional<std::string> filter;
  bool require_all = false;
};
struct Ruff { std::vector<std::string> args; };
struct Sqlfluff { std::vector<std::string> args; };
struct Pytest { std::vector<std::string> args; };
struct Mypy { std::vector<std::string> args; };
struct Php { std::vector<std::string> args; };
struct Phpunit { std::vector<std::string> args; };
struct Phpstan { std::vector<std::string> args; };
struct Pest { std::vector<std::string> args; };
struct Paratest { std::vector<std::string> args; };
struct Ecs { std::vector<std::string> args; };
struct Pint { std::vector<std::string> args; };
struct Phpt { std::vector<std::string> args; };
struct Rake { std::vector<std::string> args; };
struct Rubocop { std::vector<std::string> args; };
struct Rspec { std::vector<std::string> args; };
struct Pip { std::vector<std::string> args; };
struct Uv { std::vector<std::string> args; };
struct Deno { DenoCommands command; };
struct Go { GoCommands command; };
struct Sbt { SbtCommands command; };
struct Gt { GtCommands command; };
struct GolangciLint { std::vector<std::string> args; };
struct Gradlew { std::vector<std::string> args; };
struct Mvn { std::vector<std::string> args; };
struct Mvnd { std::vector<std::string> args; };
struct Rewrite { std::vector<std::string> args; };

/// `GainArgs`: `rtk gain`'s twenty flags. `Gain(Box<GainArgs>)` in Rust, where
/// the box only keeps the enum small; the fields are the same.
struct Gain {
  bool project = false;
  bool graph = false;
  bool history = false;  // -H
  bool quota = false;
  std::string tier = "20x";  // requires quota
  bool daily = false;
  bool weekly = false;
  bool monthly = false;
  bool all = false;
  std::string format = "text";
  bool failures = false;  // -F
  bool recalls = false;
  bool reset = false;
  bool yes = false;  // requires reset
  bool watch = false;
};

using Command =
    std::variant<Ls, Tree, Read, Smart, Git, Gh, Glab, Aws, Psql, Pnpm, Err, Test, JsonCmd, Deps,
                 Env, Find, Diff, Log, Dotnet, Docker, Kubectl, Oc, Summary, Grep, Rg, AstGrep, Wget,
                 Wc, Config, Jest, Vitest, Ctest, Prisma, Tsc, Ng, Next, Nix, Lint, Prettier, Format,
                 Playwright, Cargo, Npm, Npx, Bun, Bunx, Curl, Run, Bypass, Recall, Pipe, Trust,
                 Untrust, Verify, Ruff, Sqlfluff, Pytest, Mypy, Php, Phpunit, Phpstan, Pest,
                 Paratest, Ecs, Pint, Phpt, Rake, Rubocop, Rspec, Pip, Uv, Deno, Go, Sbt, Gt,
                 GolangciLint, Gradlew, Mvn, Mvnd, Rewrite, Gain>;

/// `Cli`: the global flags and the subcommand that was asked for.
struct Cli {
  /// `verbose: u8` in Rust (`ArgAction::Count`): -v, -vv, -vvv before the
  /// subcommand. This is also the `verbose` argument every filter takes.
  uint8_t verbose = 0;
  bool skip_env = false;
  Command command;
};

/// How clap's parse result reaches the caller: a help/version request exits 0,
/// a rejected command line exits 2 — except that `run_cli` takes the fallback
/// path for anything that is not a meta command (lib.rs `run_cli`).
enum class ParseErrorKind { Help, Version, Invalid };

struct ParseError {
  ParseErrorKind kind = ParseErrorKind::Invalid;
  std::string message;  // rendered as clap's `error: …` block
  std::string usage;    // the usage line, when clap would print one
};

/// `try_parse_cli_from`'s answer: the parsed command line, or the error clap
/// would have raised. Two outcomes rather than a Result because a help or
/// version request is not a failure — it exits 0 — and `run_cli` must tell the
/// three apart.
struct ParseOutcome {
  std::optional<Cli> cli;
  ParseError error;
  bool ok() const { return cli.has_value(); }
};

/// Prints a rejected command line the way clap does: the error, the usage, and
/// the hint. Exits 2 — the status clap's `Error::exit()` uses.
[[noreturn]] void print_error_and_exit(const ParseError& error);

/// `try_parse_cli_from`: `argv[0]` is the program name.
ParseOutcome try_parse_cli(const std::vector<std::string>& argv);

/// `rtk::entry()`: reset SIGPIPE, run, and turn an error into Rust's
/// `rtk: {:#}` line and exit code 1. `main.cpp` calls it.
int entry();

/// `run_cli()`: dispatch, returning the exit code.
rtk::Result<int32_t> run_cli();

/// The fallback path for a command line clap rejected (lib.rs `run_fallback`).
rtk::Result<int32_t> run_fallback(const ParseError& error);

}  // namespace rtk::cli
