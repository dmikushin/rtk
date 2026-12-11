// lib.rs's clap-layer tests: what each command line parses to, ported one to
// one. The Rust tests call `try_parse_cli_from([...])`; this calls
// `rtk::cli::try_parse_cli({...})` with the same argv.
#include "cli.hpp"

#include <gtest/gtest.h>

#include <string>
#include <variant>
#include <vector>

namespace {

using rtk::cli::Cli;

Cli parse(std::vector<std::string> argv) {
  rtk::cli::ParseOutcome out = rtk::cli::try_parse_cli(argv);
  EXPECT_TRUE(out.ok()) << out.error.message;
  return out.ok() ? std::move(*out.cli) : Cli{};
}

TEST(Cli, PnpmSubcommandWithFilter) {
  // The -F/--filter values before the subcommand are pnpm's; the ones after
  // belong to the wrapped tool.
  Cli cli = parse({"rtk", "pnpm", "--filter", "@app1", "--filter", "@app2", "list", "--filter",
                   "@app3", "--filter", "@app4", "--prod"});
  auto* p = std::get_if<rtk::cli::Pnpm>(&cli.command);
  ASSERT_NE(p, nullptr);
  ASSERT_EQ(p->filter.size(), 2u);
  EXPECT_EQ(p->filter[0], "@app1");
  EXPECT_EQ(p->filter[1], "@app2");
  auto* list = std::get_if<rtk::cli::PnpmList>(&p->command);
  ASSERT_NE(list, nullptr);
  EXPECT_EQ(list->depth, "0");
  const std::vector<std::string> want{"--filter", "@app3", "--filter", "@app4", "--prod"};
  EXPECT_EQ(list->args, want);
}

TEST(Cli, PnpmSubcommandWithShortFilter) {
  Cli cli = parse({"rtk", "pnpm", "-F", "@app1", "-F", "@app2", "list"});
  auto* p = std::get_if<rtk::cli::Pnpm>(&cli.command);
  ASSERT_NE(p, nullptr);
  ASSERT_EQ(p->filter.size(), 2u);
  EXPECT_EQ(p->filter[0], "@app1");
  EXPECT_EQ(p->filter[1], "@app2");
}

TEST(Cli, PnpmTypecheckWithoutFilters) {
  // A --filter after the subcommand is not pnpm's: it stays in the command's
  // own argv, so the "filters go before the subcommand" warning stays quiet.
  Cli cli = parse({"rtk", "pnpm", "typecheck", "--filter", "@app3", "--filter", "@app4"});
  auto* p = std::get_if<rtk::cli::Pnpm>(&cli.command);
  ASSERT_NE(p, nullptr);
  EXPECT_TRUE(p->filter.empty());
  auto* tc = std::get_if<rtk::cli::PnpmTypecheck>(&p->command);
  ASSERT_NE(tc, nullptr);
  EXPECT_EQ(tc->args.size(), 4u);
}

TEST(Cli, GitPushUFlagPassesThrough) {
  Cli cli = parse({"rtk", "git", "push", "-u", "origin", "my-branch"});
  auto* g = std::get_if<rtk::cli::Git>(&cli.command);
  ASSERT_NE(g, nullptr);
  auto* push = std::get_if<rtk::cli::GitPush>(&g->command);
  ASSERT_NE(push, nullptr);
  bool found = false;
  for (const auto& a : push->args) found = found || a == "-u";
  EXPECT_TRUE(found) << "-u must be forwarded to git push";
}

TEST(Cli, GitGlobalOptionsAreSeparateFromTheSubcommand) {
  Cli cli = parse({"rtk", "git", "-C", "/tmp", "--no-pager", "status", "--porcelain"});
  auto* g = std::get_if<rtk::cli::Git>(&cli.command);
  ASSERT_NE(g, nullptr);
  ASSERT_EQ(g->directory.size(), 1u);
  EXPECT_EQ(g->directory[0], "/tmp");
  EXPECT_TRUE(g->no_pager);
  auto* st = std::get_if<rtk::cli::GitStatus>(&g->command);
  ASSERT_NE(st, nullptr);
  ASSERT_EQ(st->args.size(), 1u);
  EXPECT_EQ(st->args[0], "--porcelain");
}

TEST(Cli, GrepParseSimplePatternPath) {
  Cli cli = parse({"rtk", "grep", "FOO", "src/"});
  auto* g = std::get_if<rtk::cli::Grep>(&cli.command);
  ASSERT_NE(g, nullptr);
  const std::vector<std::string> want{"FOO", "src/"};
  EXPECT_EQ(g->extra_args, want);
}

TEST(Cli, GrepParseCombinedShortCluster) {
  // `-rn` is a native grep cluster (recursive + line-numbers) and must reach
  // the filter intact rather than being read as rtk's own flags.
  Cli cli = parse({"rtk", "grep", "-rn", "FOO", "src/"});
  auto* g = std::get_if<rtk::cli::Grep>(&cli.command);
  ASSERT_NE(g, nullptr);
  const std::vector<std::string> want{"-rn", "FOO", "src/"};
  EXPECT_EQ(g->extra_args, want);
}

TEST(Cli, GrepParseValueFlagAfterPattern) {
  // `-A 3` (after-context): the value must not be stolen by rtk's parser.
  Cli cli = parse({"rtk", "grep", "-A", "3", "FOO", "file"});
  auto* g = std::get_if<rtk::cli::Grep>(&cli.command);
  ASSERT_NE(g, nullptr);
  const std::vector<std::string> want{"-A", "3", "FOO", "file"};
  EXPECT_EQ(g->extra_args, want);
}

TEST(Cli, GrepParseInvertMatchVNotShadowed) {
  // `-v` (invert match) reaches grep, not rtk's own verbose flag.
  Cli cli = parse({"rtk", "grep", "-v", "FOO", "file"});
  auto* g = std::get_if<rtk::cli::Grep>(&cli.command);
  ASSERT_NE(g, nullptr);
  ASSERT_EQ(g->extra_args.size(), 3u);
  EXPECT_EQ(g->extra_args[0], "-v");
  EXPECT_EQ(cli.verbose, 0u);
}

TEST(Cli, GrepDoubleDashIsConsumed) {
  // clap strips the `--` before populating trailing_var_arg;
  // core::args_utils::restore_double_dash re-inserts it at run time. This pins
  // the premise that helper depends on.
  Cli cli = parse({"rtk", "grep", "--", "-v", "file"});
  auto* g = std::get_if<rtk::cli::Grep>(&cli.command);
  ASSERT_NE(g, nullptr);
  const std::vector<std::string> want{"-v", "file"};
  EXPECT_EQ(g->extra_args, want);
}

TEST(Cli, GrepOwnOptionsBindBeforeThePattern) {
  Cli cli = parse({"rtk", "grep", "--max-len", "40", "--max", "10", "FOO"});
  auto* g = std::get_if<rtk::cli::Grep>(&cli.command);
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->max_len, 40u);
  EXPECT_EQ(g->max, 10u);
  ASSERT_EQ(g->extra_args.size(), 1u);
  EXPECT_EQ(g->extra_args[0], "FOO");
}

TEST(Cli, BunBuildParsesToArgVector) {
  Cli cli = parse({"rtk", "bun", "build", "--outdir", "dist"});
  auto* b = std::get_if<rtk::cli::Bun>(&cli.command);
  ASSERT_NE(b, nullptr);
  auto* build = std::get_if<rtk::cli::BunBuild>(&b->command);
  ASSERT_NE(build, nullptr);
  const std::vector<std::string> want{"--outdir", "dist"};
  EXPECT_EQ(build->args, want);
}

TEST(Cli, BunXParsesToArgVector) {
  Cli cli = parse({"rtk", "bun", "x", "tsc", "--noEmit"});
  auto* b = std::get_if<rtk::cli::Bun>(&cli.command);
  ASSERT_NE(b, nullptr);
  auto* x = std::get_if<rtk::cli::BunX>(&b->command);
  ASSERT_NE(x, nullptr);
  const std::vector<std::string> want{"tsc", "--noEmit"};
  EXPECT_EQ(x->args, want);
}

TEST(Cli, BunPmLsParsesToTypedLs) {
  Cli cli = parse({"rtk", "bun", "pm", "ls", "--json"});
  auto* b = std::get_if<rtk::cli::Bun>(&cli.command);
  ASSERT_NE(b, nullptr);
  auto* pm = std::get_if<rtk::cli::BunPm>(&b->command);
  ASSERT_NE(pm, nullptr);
  auto* ls = std::get_if<rtk::cli::BunPmLs>(&pm->command);
  ASSERT_NE(ls, nullptr);
  ASSERT_EQ(ls->args.size(), 1u);
  EXPECT_EQ(ls->args[0], "--json");
}

TEST(Cli, DenoCompileParsesToArgVector) {
  Cli cli = parse({"rtk", "deno", "compile", "--output", "x"});
  auto* d = std::get_if<rtk::cli::Deno>(&cli.command);
  ASSERT_NE(d, nullptr);
  auto* c = std::get_if<rtk::cli::DenoCompile>(&d->command);
  ASSERT_NE(c, nullptr);
  const std::vector<std::string> want{"--output", "x"};
  EXPECT_EQ(c->args, want);
}

TEST(Cli, VerboseIsCountedBeforeTheSubcommand) {
  Cli cli = parse({"rtk", "-vv", "ls", "-la"});
  EXPECT_EQ(cli.verbose, 2u);
  auto* l = std::get_if<rtk::cli::Ls>(&cli.command);
  ASSERT_NE(l, nullptr);
  ASSERT_EQ(l->args.size(), 1u);
  EXPECT_EQ(l->args[0], "-la");
}

TEST(Cli, SkipEnvIsGlobal) {
  Cli cli = parse({"rtk", "--skip-env", "npm", "test"});
  EXPECT_TRUE(cli.skip_env);
  auto* n = std::get_if<rtk::cli::Npm>(&cli.command);
  ASSERT_NE(n, nullptr);
  ASSERT_EQ(n->args.size(), 1u);
  EXPECT_EQ(n->args[0], "test");
}

TEST(Cli, GainFlagsAndTheirConstraints) {
  Cli cli = parse({"rtk", "gain", "-a", "--format", "json"});
  auto* g = std::get_if<rtk::cli::Gain>(&cli.command);
  ASSERT_NE(g, nullptr);
  EXPECT_TRUE(g->all);
  EXPECT_EQ(g->format, "json");

  // `--tier` requires `--quota`, and `--yes` requires `--reset`.
  EXPECT_FALSE(rtk::cli::try_parse_cli({"rtk", "gain", "--tier", "pro"}).ok());
  EXPECT_FALSE(rtk::cli::try_parse_cli({"rtk", "gain", "--yes"}).ok());
  EXPECT_TRUE(rtk::cli::try_parse_cli({"rtk", "gain", "--quota", "--tier", "pro"}).ok());
}

TEST(Cli, RunRejectsCommandWithPositionals) {
  EXPECT_FALSE(rtk::cli::try_parse_cli({"rtk", "run", "-c", "echo hi", "extra"}).ok());
  EXPECT_TRUE(rtk::cli::try_parse_cli({"rtk", "run", "-c", "echo hi", "--shell", "bash"}).ok());
  EXPECT_FALSE(rtk::cli::try_parse_cli({"rtk", "run", "--shell", "bash"}).ok());
}

TEST(Cli, ReadTakesItsOwnOptionsAndTheFiles) {
  Cli cli = parse({"rtk", "read", "a.rs", "-m", "20", "-n", "b.rs"});
  auto* r = std::get_if<rtk::cli::Read>(&cli.command);
  ASSERT_NE(r, nullptr);
  ASSERT_TRUE(r->max_lines.has_value());
  EXPECT_EQ(*r->max_lines, 20u);
  EXPECT_TRUE(r->line_numbers);
  ASSERT_EQ(r->files.size(), 2u);
  EXPECT_EQ(r->files[0], "a.rs");
  EXPECT_EQ(r->files[1], "b.rs");
}

TEST(Cli, ReadWindowsAreMutuallyExclusive) {
  for (const std::string first : {"--max-lines", "--head-lines", "--tail-lines"}) {
    for (const std::string second : {"--max-lines", "--head-lines", "--tail-lines"}) {
      if (first == second) continue;
      EXPECT_FALSE(rtk::cli::try_parse_cli({"rtk", "read", first, "2", second, "3", "a.rs"}).ok());
    }
  }
}

TEST(Cli, ReadHelpDoesNotConsumeAnEscapedFileName) {
  const auto help = rtk::cli::try_parse_cli({"rtk", "read", "--help"});
  ASSERT_FALSE(help.ok());
  EXPECT_EQ(help.error.kind, rtk::cli::ParseErrorKind::Help);
  const auto cli = parse({"rtk", "read", "--", "--help"});
  ASSERT_TRUE(std::holds_alternative<rtk::cli::Read>(cli.command));
  EXPECT_EQ(std::get<rtk::cli::Read>(cli.command).files, (std::vector<std::string>{"--help"}));
}

TEST(Cli, RewriteHelpMustBeEscapedToBecomeAQuery) {
  for (const std::string flag : {"--help", "-h"}) {
    const auto help = rtk::cli::try_parse_cli({"rtk", "rewrite", flag});
    ASSERT_FALSE(help.ok());
    EXPECT_EQ(help.error.kind, rtk::cli::ParseErrorKind::Help);
    const auto cli = parse({"rtk", "rewrite", "--", flag});
    ASSERT_TRUE(std::holds_alternative<rtk::cli::Rewrite>(cli.command));
    EXPECT_EQ(std::get<rtk::cli::Rewrite>(cli.command).args, (std::vector<std::string>{flag}));
  }
}

TEST(Cli, UnknownSubcommandIsAnError) {
  rtk::cli::ParseOutcome out = rtk::cli::try_parse_cli({"rtk", "definitely-not-a-command"});
  EXPECT_FALSE(out.ok());
  EXPECT_NE(out.error.message.find("unrecognized subcommand"), std::string::npos);
}

TEST(Cli, HelpAndVersionAreNotErrors) {
  rtk::cli::ParseOutcome help = rtk::cli::try_parse_cli({"rtk", "--help"});
  EXPECT_FALSE(help.ok());
  EXPECT_EQ(help.error.kind, rtk::cli::ParseErrorKind::Help);
  rtk::cli::ParseOutcome version = rtk::cli::try_parse_cli({"rtk", "-V"});
  EXPECT_FALSE(version.ok());
  EXPECT_EQ(version.error.kind, rtk::cli::ParseErrorKind::Version);
}

}  // namespace
