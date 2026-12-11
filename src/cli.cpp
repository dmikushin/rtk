// Parsing for lib.rs's `Cli` / `Commands`, and `rtk::entry`.
//
// clap is replaced by hand. The rules are in cpp/PORTING.md's "The CLI layer";
// the shape here follows clap's behaviour where rtk's callers depend on it:
//
//   * a global `-v`/`-vv`/`-vvv` count, recognized only before the subcommand;
//   * `--skip-env` anywhere (`global = true`);
//   * `--help`/`-h` and `--version`/`-V` at the top level;
//   * for a subcommand with options, a non-permuting scan (`+` semantics):
//     the first non-option ends option parsing, so `rtk grep -rn foo` hands
//     `-rn foo` to the filter as clap's trailing_var_arg does;
//   * a rejected command line is a `ParseError`, which `run_cli` turns into
//     `run_fallback` for anything that is not a meta command.

#include "cli.hpp"

#include "compat/args.hpp"
#include "compat/result.hpp"
#include "compat/io.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/constants.hpp"

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rtk::cli {
namespace {

// ---- one option of a subcommand ------------------------------------------------

struct OptSpec {
  char short_name = 0;        // 0 when the option is long-only
  const char* long_name = nullptr;  // nullptr when short-only
  bool takes_value = false;
  /// `value_name`, for the error clap prints when the value is missing.
  const char* value_name = nullptr;
};

/// The result of one subcommand's scan.
struct Scanned {
  /// Every option seen, in order, as they were spelled: {"-C", "dir"} or
  /// {"--depth", "5"}. A flag has an empty value.
  std::vector<std::pair<std::string, std::string>> opts;
  /// `--`-terminated or positionally collected argv, in order.
  std::vector<std::string> positionals;
  /// Set when `--` was seen: everything after it, verbatim.
  std::vector<std::string> after_double_dash;
  bool saw_double_dash = false;
  /// An option the spec does not know, or a missing value: clap's error.
  std::optional<std::string> error;
  /// `-h`/`--help`: clap answers every subcommand that does not disable the
  /// flag with RTK's own usage, so a scanner that meets one stops here instead
  /// of reporting an unknown option.
  bool help = false;
};

/// clap's `<SHELL>` suffix for a value-taking option: its `value_name` when it
/// has one, else the name upper-cased with dashes turned into underscores.
std::string value_placeholder(const OptSpec* o) {
  if (o == nullptr || !o->takes_value) return std::string();
  std::string name;
  if (o->value_name != nullptr) {
    name = o->value_name;
  } else if (o->long_name != nullptr) {
    name = o->long_name;
  } else {
    name = std::string(1, o->short_name);
  }
  for (char& c : name) {
    if (c == '-') c = '_';
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return " <" + name + ">";
}

const OptSpec* find_long(const std::vector<OptSpec>& spec, std::string_view name) {
  for (const auto& o : spec) {
    if (o.long_name != nullptr && name == o.long_name) return &o;
  }
  return nullptr;
}

const OptSpec* find_short(const std::vector<OptSpec>& spec, char c) {
  for (const auto& o : spec) {
    if (o.short_name == c) return &o;
  }
  return nullptr;
}

/// One subcommand's scan. Non-permuting: the first non-option, or `--`, ends
/// option parsing and the rest is positional.
Scanned scan(const std::vector<std::string>& args, const std::vector<OptSpec>& spec,
             bool options_after_positionals = false, bool help_is_ours = true) {
  Scanned out;
  size_t i = 0;
  for (; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a == "--") {
      out.saw_double_dash = true;
      ++i;
      break;
    }
    if (a.size() < 2 || a[0] != '-') {
      if (!options_after_positionals) break;
      out.positionals.push_back(a);
      continue;
    }

    if (a[1] == '-') {
      // --long, --long=value
      const size_t eq = a.find('=');
      const std::string_view name =
          eq == std::string::npos ? std::string_view(a).substr(2) : std::string_view(a).substr(2, eq - 2);
      const OptSpec* o = find_long(spec, name);
      if (o == nullptr) {
        if (name == "help" && help_is_ours) {
          out.help = true;
          return out;
        }
        out.error = fmt::format("unexpected argument '--{}' found", name);
        return out;
      }
      std::string value;
      if (o->takes_value) {
        if (eq != std::string::npos) {
          value = a.substr(eq + 1);
        } else if (i + 1 < args.size()) {
          value = args[++i];
        } else {
          out.error = fmt::format("a value is required for '--{}{}' but none was supplied", name,
                                  value_placeholder(o));
          return out;
        }
      } else if (eq != std::string::npos) {
        out.error = fmt::format("unexpected value '{}' for '--{}' found", a.substr(eq + 1), name);
        return out;
      }
      out.opts.emplace_back("--" + std::string(name), std::move(value));
      continue;
    }

    // -s, -sval, -s val, or a bundle of flags -abc
    for (size_t k = 1; k < a.size(); ++k) {
      const char c = a[k];
      const OptSpec* o = find_short(spec, c);
      if (o == nullptr) {
        if (c == 'h' && help_is_ours) {
          out.help = true;
          return out;
        }
        out.error = fmt::format("unexpected argument '-{}' found", c);
        return out;
      }
      if (o->takes_value) {
        std::string value;
        if (k + 1 < a.size()) {
          value = a.substr(k + 1);  // -Ovalue
        } else if (i + 1 < args.size()) {
          value = args[++i];  // -O value
        } else {
          out.error = fmt::format("a value is required for '-{}{}' but none was supplied", c,
                                  value_placeholder(o));
          return out;
        }
        out.opts.emplace_back(std::string("-") + c, std::move(value));
        break;
      }
      out.opts.emplace_back(std::string("-") + c, std::string());
    }
  }
  for (; i < args.size(); ++i) {
    if (out.saw_double_dash) {
      out.after_double_dash.push_back(args[i]);
    } else {
      out.positionals.push_back(args[i]);
    }
  }
  return out;
}

/// clap's `allow_hyphen_values` on a trailing_var_arg positional: an unknown
/// option-shaped argument is that positional's value, not an error. Used by
/// `grep`, whose own options come first and everything else is grep's argv.
///
/// Unlike [`scan`], this consumes a value-taking option's value from the same
/// list, because an unknown option here ends the scan rather than failing it.
Scanned scan_leading_options(const std::vector<std::string>& args,
                             const std::vector<OptSpec>& spec) {
  Scanned out;
  size_t i = 0;
  for (; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a == "--") {
      out.saw_double_dash = true;
      ++i;
      break;
    }
    if (a.size() < 2 || a[0] != '-') break;  // the wrapped tool's argv starts here

    if (a[1] == '-') {
      const size_t eq = a.find('=');
      const std::string_view name = eq == std::string::npos
                                        ? std::string_view(a).substr(2)
                                        : std::string_view(a).substr(2, eq - 2);
      const OptSpec* o = find_long(spec, name);
      if (o == nullptr) break;  // an unknown long option belongs to the tool
      std::string value;
      if (o->takes_value) {
        if (eq != std::string::npos) {
          value = a.substr(eq + 1);
        } else if (i + 1 < args.size()) {
          value = args[++i];
        } else {
          out.error = fmt::format("a value is required for '--{}{}' but none was supplied", name,
                                  value_placeholder(o));
          return out;
        }
      }
      out.opts.emplace_back("--" + std::string(name), std::move(value));
      continue;
    }

    const OptSpec* o = find_short(spec, a[1]);
    if (o == nullptr) break;  // an unknown short option belongs to the tool
    std::string value;
    if (o->takes_value) {
      if (a.size() > 2) {
        value = a.substr(2);
      } else if (i + 1 < args.size()) {
        value = args[++i];
      } else {
        out.error = fmt::format("a value is required for '-{}' but none was supplied", a[1]);
        return out;
      }
    }
    out.opts.emplace_back(std::string("-") + a[1], std::move(value));
  }
  for (; i < args.size(); ++i) {
    if (out.saw_double_dash) {
      out.after_double_dash.push_back(args[i]);
    } else {
      out.positionals.push_back(args[i]);
    }
  }
  return out;
}

/// Every value recorded for `name`, in order (`Vec<String>` fields).
std::vector<std::string> values_of(const Scanned& s, std::string_view name) {
  std::vector<std::string> out;
  for (const auto& [k, v] : s.opts) {
    if (k == name || (k.size() == 2 && k[0] == '-' && name.size() == 2 && name[0] == '-' &&
                      k.substr(1) == name.substr(1))) {
      out.push_back(v);
    }
  }
  return out;
}

/// True when the flag was given, whether as `-f` or `--flag`.
bool has(const Scanned& s, std::string_view short_or_long, std::string_view long_name = {}) {
  for (const auto& [k, v] : s.opts) {
    (void)v;
    if (k == short_or_long) return true;
    if (!long_name.empty() && k == long_name) return true;
  }
  return false;
}

/// The last value given for an option (`Option<T>` / single-valued fields).
std::optional<std::string> last_of(const Scanned& s, std::string_view a, std::string_view b = {}) {
  std::optional<std::string> out;
  for (const auto& [k, v] : s.opts) {
    if (k == a || (!b.empty() && k == b)) out = v;
  }
  return out;
}

rtk::Result<size_t> parse_size(const std::string& text, const char* what) {
  const std::optional<uint64_t> n = rtk::str::parse<uint64_t>(text);
  if (!n.has_value()) {
    return rtk::Err(rtk::Error::msg(fmt::format("invalid value '{}' for '{}': not a number", text, what)));
  }
  return static_cast<size_t>(*n);
}

ParseError invalid(std::string message, std::string usage) {
  ParseError e;
  e.kind = ParseErrorKind::Invalid;
  e.message = std::move(message);
  e.usage = std::move(usage);
  return e;
}

// ---- nested subcommands -------------------------------------------------------

const std::vector<OptSpec> kNone = {};

rtk::Result<GitCommands> parse_git_command(const std::vector<std::string>& args, ParseError* err) {
  if (args.empty()) {
    *err = invalid("'git' requires a subcommand", "rtk git <COMMAND> [ARGS]...");
    return rtk::Err(rtk::Error::msg("git: no subcommand"));
  }
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "diff") return GitDiff{rest};
  if (name == "log") return GitLog{rest};
  if (name == "status") return GitStatus{rest};
  if (name == "show") return GitShow{rest};
  if (name == "add") return GitAdd{rest};
  if (name == "commit") return GitCommit{rest};
  if (name == "checkout") return GitCheckout{rest};
  if (name == "push") return GitPush{rest};
  if (name == "pull") return GitPull{rest};
  if (name == "branch") return GitBranchCmd{rest};
  if (name == "fetch") return GitFetch{rest};
  if (name == "stash") {
    // subcommand: Option<String>, then the rest verbatim
    if (rest.empty()) return GitStash{std::nullopt, {}};
    return GitStash{rest[0], std::vector<std::string>(rest.begin() + 1, rest.end())};
  }
  if (name == "worktree") return GitWorktree{rest};
  if (name == "ls-tree") return GitLsTree{rest};
  return GitOther{args};
}

rtk::Result<PnpmCommands> parse_pnpm_command(const std::vector<std::string>& args, ParseError* err) {
  if (args.empty()) {
    *err = invalid("'pnpm' requires a subcommand", "rtk pnpm <COMMAND> [ARGS]...");
    return rtk::Err(rtk::Error::msg("pnpm: no subcommand"));
  }
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "list" || name == "ls") {
    // `list` carries its own depth option and a trailing argv: everything
    // after the first non-option is pnpm's (`args`), so an unknown `--filter`
    // there is the wrapped tool's flag, not ours.
    const Scanned s = scan_leading_options(rest, {{'D', "depth", true}});
    if (s.error) {
      *err = invalid(*s.error, "rtk pnpm list [OPTIONS] [ARGS]...");
      return rtk::Err(rtk::Error::msg(*s.error));
    }
    std::vector<std::string> extra = s.positionals;
    extra.insert(extra.end(), s.after_double_dash.begin(), s.after_double_dash.end());
    return PnpmList{last_of(s, "-D", "--depth").value_or("0"), std::move(extra)};
  }
  if (name == "outdated") return PnpmOutdated{rest};
  if (name == "install" || name == "i") return PnpmInstall{rest};
  if (name == "typecheck") return PnpmTypecheck{rest};
  return PnpmOther{args};
}

rtk::Result<ComposeCommands> parse_compose_command(const std::vector<std::string>& args,
                                                   ParseError* err) {
  if (args.empty()) {
    *err = invalid("'docker compose' requires a subcommand", "rtk docker compose <COMMAND> [ARGS]...");
    return rtk::Err(rtk::Error::msg("docker compose: no subcommand"));
  }
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "ps") {
    const Scanned s = scan(rest, {{'a', "all", false}});
    if (s.error) {
      *err = invalid(*s.error, "rtk docker compose ps [OPTIONS]");
      return rtk::Err(rtk::Error::msg(*s.error));
    }
    return ComposePs{has(s, "-a", "--all")};
  }
  if (name == "logs") {
    const Scanned s = scan(rest, {{'n', "tail", true}});
    if (s.error) {
      *err = invalid(*s.error, "rtk docker compose logs [OPTIONS] [SERVICE]");
      return rtk::Err(rtk::Error::msg(*s.error));
    }
    std::optional<std::string> service;
    if (!s.positionals.empty()) service = s.positionals[0];
    return ComposeLogs{service, last_of(s, "-n", "--tail")};
  }
  if (name == "build") {
    std::optional<std::string> service;
    if (!rest.empty()) service = rest[0];
    return ComposeBuild{service};
  }
  return ComposeOther{args};
}

rtk::Result<DockerCommands> parse_docker_command(const std::vector<std::string>& args,
                                                 ParseError* err) {
  if (args.empty()) {
    *err = invalid("'docker' requires a subcommand", "rtk docker <COMMAND> [ARGS]...");
    return rtk::Err(rtk::Error::msg("docker: no subcommand"));
  }
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "ps") {
    const Scanned s = scan(rest, {{'a', "all", false}});
    if (s.error) {
      *err = invalid(*s.error, "rtk docker ps [OPTIONS]");
      return rtk::Err(rtk::Error::msg(*s.error));
    }
    return DockerPs{has(s, "-a", "--all")};
  }
  if (name == "images") return DockerImages{};
  if (name == "logs") {
    if (rest.empty()) {
      *err = invalid("the following required arguments were not provided: <CONTAINER>",
                     "rtk docker logs <CONTAINER>");
      return rtk::Err(rtk::Error::msg("docker logs: no container"));
    }
    return DockerLogs{rest[0]};
  }
  if (name == "compose") {
    ParseError sub;
    auto c = parse_compose_command(rest, &sub);
    if (c.is_err()) {
      *err = sub;
      return rtk::Err(c.error());
    }
    return DockerCompose{std::move(c.value())};
  }
  return DockerOther{args};
}

rtk::Result<KubectlCommands> parse_kubectl_command(const std::vector<std::string>& args,
                                                   ParseError* err, const char* tool) {
  if (args.empty()) {
    *err = invalid(fmt::format("'{}' requires a subcommand", tool),
                   fmt::format("rtk {} <COMMAND> [ARGS]...", tool));
    return rtk::Err(rtk::Error::msg(fmt::format("{}: no subcommand", tool)));
  }
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "get") return KubectlGet{rest};
  if (name == "pods" || name == "services") {
    // `extra` is a trailing var-arg (`allow_hyphen_values`), so `--help` and
    // anything else option-shaped belongs to kubectl, not to rtk.
    const Scanned s =
        scan_leading_options(rest, {{'n', "namespace", true}, {'A', "all-namespaces", false}});
    if (s.error) {
      *err = invalid(*s.error, fmt::format("rtk {} {} [OPTIONS]", tool, name));
      return rtk::Err(rtk::Error::msg(*s.error));
    }
    std::vector<std::string> extra = s.positionals;
    extra.insert(extra.end(), s.after_double_dash.begin(), s.after_double_dash.end());
    const bool all_ns = has(s, "-A", "--all-namespaces");
    const auto ns = last_of(s, "-n", "--namespace");
    if (name == "pods") return KubectlPods{ns, all_ns, std::move(extra)};
    return KubectlServices{ns, all_ns, std::move(extra)};
  }
  if (name == "logs") {
    const Scanned s = scan(rest, {{'c', "container", true}});
    if (s.error) {
      *err = invalid(*s.error, fmt::format("rtk {} logs [OPTIONS] <POD>", tool));
      return rtk::Err(rtk::Error::msg(*s.error));
    }
    if (s.positionals.empty()) {
      *err = invalid("the following required arguments were not provided: <POD>",
                     fmt::format("rtk {} logs <POD>", tool));
      return rtk::Err(rtk::Error::msg("kubectl logs: no pod"));
    }
    return KubectlLogs{s.positionals[0], last_of(s, "-c", "--container")};
  }
  return KubectlOther{args};
}

rtk::Result<PrismaCommands> parse_prisma_command(const std::vector<std::string>& args,
                                                 ParseError* err) {
  if (args.empty()) {
    *err = invalid("'prisma' requires a subcommand", "rtk prisma <COMMAND> [ARGS]...");
    return rtk::Err(rtk::Error::msg("prisma: no subcommand"));
  }
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "generate") return PrismaGenerate{rest};
  if (name == "db" && !rest.empty() && rest[0] == "push") {
    return PrismaDbPush{std::vector<std::string>(rest.begin() + 1, rest.end())};
  }
  if (name == "migrate") {
    if (rest.empty()) {
      *err = invalid("'prisma migrate' requires a subcommand",
                     "rtk prisma migrate <COMMAND> [ARGS]...");
      return rtk::Err(rtk::Error::msg("prisma migrate: no subcommand"));
    }
    const std::string& sub = rest[0];
    const std::vector<std::string> subrest(rest.begin() + 1, rest.end());
    if (sub == "dev") {
      const Scanned s = scan_leading_options(subrest, {{'n', "name", true}});
      if (s.error) {
        *err = invalid(*s.error, "rtk prisma migrate dev [OPTIONS]");
        return rtk::Err(rtk::Error::msg(*s.error));
      }
      std::vector<std::string> extra = s.positionals;
      extra.insert(extra.end(), s.after_double_dash.begin(), s.after_double_dash.end());
      return PrismaMigrate{PrismaMigrateDev{last_of(s, "-n", "--name"), extra}};
    }
    if (sub == "status") return PrismaMigrate{PrismaMigrateStatus{subrest}};
    if (sub == "deploy") return PrismaMigrate{PrismaMigrateDeploy{subrest}};
    *err = invalid(fmt::format("unrecognized subcommand '{}'", sub),
                   "rtk prisma migrate <dev|status|deploy> [ARGS]...");
    return rtk::Err(rtk::Error::msg("prisma migrate: unknown subcommand"));
  }
  return PrismaGenerate{args};  // prisma's Other arm routes like generate's passthrough
}

rtk::Result<DotnetCommands> parse_dotnet_command(const std::vector<std::string>& args) {
  if (args.empty()) return DotnetOther{args};
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "build") return DotnetBuildCmd{rest};
  if (name == "test") return DotnetTestCmd{rest};
  if (name == "restore") return DotnetRestoreCmd{rest};
  if (name == "format") return DotnetFormatCmd{rest};
  return DotnetOther{args};
}

rtk::Result<GoCommands> parse_go_command(const std::vector<std::string>& args) {
  if (args.empty()) return GoOther{args};
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "test") return GoTestCmd{rest};
  if (name == "build") return GoBuildCmd{rest};
  if (name == "vet") return GoVetCmd{rest};
  return GoOther{args};
}

rtk::Result<SbtCommands> parse_sbt_command(const std::vector<std::string>& args) {
  if (args.empty()) return SbtOther{args};
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "test") return SbtTestCmd{rest};
  if (name == "compile") return SbtCompileCmd{rest};
  if (name == "run") return SbtRunCmd{rest};
  return SbtOther{args};
}

rtk::Result<BunCommands> parse_bun_command(const std::vector<std::string>& args) {
  if (args.empty()) return BunOther{args};
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "install" || name == "i") return BunInstall{rest};
  if (name == "run") return BunRun{rest};
  if (name == "build") return BunBuild{rest};
  if (name == "test") return BunTest{rest};
  if (name == "add") return BunAdd{rest};
  if (name == "remove" || name == "rm") return BunRemove{rest};
  if (name == "pm") {
    if (!rest.empty() && (rest[0] == "ls" || rest[0] == "list")) {
      return BunPm{BunPmLs{std::vector<std::string>(rest.begin() + 1, rest.end())}};
    }
    return BunPm{BunPmOther{rest}};
  }
  if (name == "x") return BunX{rest};
  return BunOther{args};
}

rtk::Result<DenoCommands> parse_deno_command(const std::vector<std::string>& args) {
  if (args.empty()) return DenoOther{args};
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "run") return DenoRun{rest};
  if (name == "check") return DenoCheck{rest};
  if (name == "lint") return DenoLint{rest};
  if (name == "test") return DenoTest{rest};
  if (name == "task") return DenoTask{rest};
  if (name == "compile") return DenoCompile{rest};
  if (name == "install") return DenoInstall{rest};
  return DenoOther{args};
}

rtk::Result<GtCommands> parse_gt_command(const std::vector<std::string>& args) {
  if (args.empty()) return GtOther{args};
  const std::string& name = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (name == "log") return GtLog{rest};
  if (name == "submit") return GtSubmit{rest};
  if (name == "sync") return GtSync{rest};
  if (name == "restack") return GtRestack{rest};
  if (name == "create") return GtCreate{rest};
  if (name == "branch") return GtBranchCmd{rest};
  return GtOther{args};
}

}  // namespace

void print_error_and_exit(const ParseError& error) {
  // clap's block: `error: …`, the usage line, and the hint.
  rtk::io::eprint("error: {}", error.message);
  if (!error.usage.empty()) {
    rtk::io::eprint("\n\n{}", error.usage);
  }
  rtk::io::eprint("\n\nFor more information, try '--help'.\n");
  rtk::process_exit(2);
}

ParseOutcome try_parse_cli(const std::vector<std::string>& argv) {
  Cli cli;
  std::vector<std::string> args(argv.begin() + (argv.empty() ? 0 : 1), argv.end());

  // Global flags, recognized before the subcommand only (except --skip-env,
  // which clap marks global).
  size_t i = 0;
  for (; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a == "--skip-env") {
      cli.skip_env = true;
      args.erase(args.begin() + static_cast<long>(i));
      --i;
      continue;
    }
    if (a == "--help" || a == "-h") {
      ParseOutcome out;
      out.error.kind = ParseErrorKind::Help;
      out.error.usage = "Usage: rtk [OPTIONS] <COMMAND>";
      return out;
    }
    if (a == "--version" || a == "-V") {
      ParseOutcome out;
      out.error.kind = ParseErrorKind::Version;
      out.error.message = "rtk 1.3.0";
      return out;
    }
    if (a == "-v" || a == "--verbose") {
      // clap's Count saturates at 255 rather than wrapping.
      cli.verbose = static_cast<uint8_t>(std::min<unsigned>(255u, cli.verbose + 1u));
      args.erase(args.begin() + static_cast<long>(i));
      --i;
      continue;
    }
    if (a.size() >= 2 && a[0] == '-' && a[1] == 'v' && a.find_first_not_of('v', 1) == std::string::npos) {
      const size_t n = a.size() - 1;
      cli.verbose = static_cast<uint8_t>(std::min<size_t>(255, cli.verbose + n));
      args.erase(args.begin() + static_cast<long>(i));
      --i;
      continue;
    }
    break;
  }
  if (i >= args.size()) {
    ParseOutcome out;
    out.error = invalid("the following required arguments were not provided: <COMMAND>",
                        "rtk [OPTIONS] <COMMAND>");
    return out;
  }

  if (args[i].size() > 1 && args[i][0] == '-') {
    ParseOutcome out;
    out.error = invalid(fmt::format("unexpected argument '{}' found", args[i]),
                        "Usage: rtk [OPTIONS] <COMMAND>");
    return out;
  }
  const std::string name = args[i];
  std::vector<std::string> rest(args.begin() + static_cast<long>(i) + 1, args.end());
  ParseError err;
  auto fail = [&](const std::string& msg, const std::string& usage) {
    ParseOutcome out;
    out.error = invalid(msg, usage);
    return out;
  };
  auto help_for = [&](const std::string& usage) {
    ParseOutcome out;
    out.error.kind = ParseErrorKind::Help;
    out.error.usage =
        rtk::str::starts_with(usage, "Usage: ") ? usage : "Usage: " + usage;
    return out;
  };
  auto done = [&](Command cmd) {
    cli.command = std::move(cmd);
    ParseOutcome out;
    out.cli = std::move(cli);
    return out;
  };

  // ---- the subcommands that take no options: argv verbatim -------------------
  auto passthrough = [&](auto tag) { return done(tag(rest)); };
  if (name == "ls") return passthrough([](auto a) { return Ls{a}; });
  if (name == "tree") return passthrough([](auto a) { return Tree{a}; });
  if (name == "find") return passthrough([](auto a) { return Find{a}; });
  if (name == "psql") return passthrough([](auto a) { return Psql{a}; });
  if (name == "jest") return passthrough([](auto a) { return Jest{a}; });
  if (name == "vitest") return passthrough([](auto a) { return Vitest{a}; });
  if (name == "ctest") return passthrough([](auto a) { return Ctest{a}; });
  if (name == "tsc") return passthrough([](auto a) { return Tsc{a}; });
  if (name == "ng") return passthrough([](auto a) { return Ng{a}; });
  if (name == "next") return passthrough([](auto a) { return Next{a}; });
  if (name == "nix") return passthrough([](auto a) { return Nix{a}; });
  if (name == "lint") return passthrough([](auto a) { return Lint{a}; });
  if (name == "prettier") return passthrough([](auto a) { return Prettier{a}; });
  if (name == "format") return passthrough([](auto a) { return Format{a}; });
  if (name == "playwright") return passthrough([](auto a) { return Playwright{a}; });
  if (name == "cargo") return passthrough([](auto a) { return Cargo{a}; });
  if (name == "npm") return passthrough([](auto a) { return Npm{a}; });
  if (name == "npx") return passthrough([](auto a) { return Npx{a}; });
  if (name == "bunx") return passthrough([](auto a) { return Bunx{a}; });
  if (name == "curl") return passthrough([](auto a) { return Curl{a}; });
  if (name == "bypass" || name == "proxy") {
    // clap intercepts its own help flag here, as it does for every subcommand
    // that does not disable it — `rtk proxy -h` prints rtk's usage rather than
    // trying to run a program called `-h`.
    if (!rest.empty() && (rest.front() == "-h" || rest.front() == "--help")) {
      ParseOutcome out;
      out.error.kind = ParseErrorKind::Help;
      out.error.usage = fmt::format("Usage: rtk {} [ARGS]...", name);
      return out;
    }
    return passthrough([](auto a) { return Bypass{a}; });
  }
  if (name == "wc") return passthrough([](auto a) { return Wc{a}; });
  if (name == "rg") return passthrough([](auto a) { return Rg{a}; });
  if (name == "ast-grep") return passthrough([](auto a) { return AstGrep{a}; });
  if (name == "ruff") return passthrough([](auto a) { return Ruff{a}; });
  if (name == "sqlfluff") return passthrough([](auto a) { return Sqlfluff{a}; });
  if (name == "pytest") return passthrough([](auto a) { return Pytest{a}; });
  if (name == "mypy") return passthrough([](auto a) { return Mypy{a}; });
  if (name == "php") return passthrough([](auto a) { return Php{a}; });
  if (name == "phpunit") return passthrough([](auto a) { return Phpunit{a}; });
  if (name == "phpstan") return passthrough([](auto a) { return Phpstan{a}; });
  if (name == "pest") return passthrough([](auto a) { return Pest{a}; });
  if (name == "paratest") return passthrough([](auto a) { return Paratest{a}; });
  if (name == "ecs") return passthrough([](auto a) { return Ecs{a}; });
  if (name == "pint") return passthrough([](auto a) { return Pint{a}; });
  if (name == "phpt") return passthrough([](auto a) { return Phpt{a}; });
  if (name == "rake") return passthrough([](auto a) { return Rake{a}; });
  if (name == "rubocop") return passthrough([](auto a) { return Rubocop{a}; });
  if (name == "rspec") return passthrough([](auto a) { return Rspec{a}; });
  if (name == "pip") return passthrough([](auto a) { return Pip{a}; });
  if (name == "uv") return passthrough([](auto a) { return Uv{a}; });
  if (name == "golangci-lint") return passthrough([](auto a) { return GolangciLint{a}; });
  if (name == "gradlew") return passthrough([](auto a) { return Gradlew{a}; });
  if (name == "mvn") return passthrough([](auto a) { return Mvn{a}; });
  if (name == "mvnd") return passthrough([](auto a) { return Mvnd{a}; });
  if (name == "rewrite") {
    if (!rest.empty() && (rest.front() == "--help" || rest.front() == "-h")) {
      ParseOutcome out;
      out.error.kind = ParseErrorKind::Help;
      out.error.usage = "Rewrite a raw command to its RTK equivalent\n\n"
                        "Usage: rtk rewrite [ARGS]...\n\n"
                        "0 - prints the rewritten command.\n"
                        "1 - no rewrite; run the original command unchanged.\n\n"
                        "Use `rtk rewrite -- \"$CMD\"` to pass a command that starts with a dash.";
      return out;
    }
    if (!rest.empty() && rest.front() == "--") rest.erase(rest.begin());
    return done(Rewrite{std::move(rest)});
  }
  if (name == "untrust") return done(Untrust{});
  if (name == "help") {
    // clap's own `help` subcommand: `rtk help` prints the usage, `rtk help <cmd>`
    // that subcommand's.
    ParseOutcome out;
    out.error.kind = ParseErrorKind::Help;
    if (rest.empty()) {
      out.error.usage = "Usage: rtk [OPTIONS] <COMMAND>";
    } else {
      out.error.usage = fmt::format("Usage: rtk {} [OPTIONS]", rest.front());
    }
    return out;
  }

  // clap answers a subcommand's own help flag itself, before any nested parse:
  // `rtk kubectl --help` is RTK's usage, while `rtk kubectl pods --help` hands
  // the flag to kubectl, as a trailing var-arg must.
  // `--help` reaches RTK here for the subcommands that take options as a flat
  // list; the rest are left alone. A nested dispatcher hands the flag to the
  // tool below (`rtk git --help` is git's), `grep`/`rg`/`ast-grep`/`wget` do the
  // same through their trailing var-arg, and a name RTK does not know is a
  // TOML-routed tool (`df -h` is df's human-readable flag) that the fallback
  // must run untouched.
  const bool flat_with_options =
      name == "read" || name == "smart" || name == "err" || name == "test" ||
      name == "json" || name == "deps" || name == "env" || name == "diff" ||
      name == "log" || name == "summary" || name == "config" || name == "recall" ||
      name == "pipe" || name == "trust" || name == "verify" || name == "run" ||
      name == "gain";
  if (flat_with_options && !rest.empty() &&
      (rest.front() == "-h" || rest.front() == "--help")) {
    return help_for(fmt::format("rtk {} [OPTIONS]", name));
  }

  // ---- subcommands whose first word picks a nested command -------------------
  if (name == "git") {
    // `--help` belongs to git, which prints its own usage for it.
    const Scanned s = scan(rest, {{'C', nullptr, true}, {'c', nullptr, true},
                                  {0, "git-dir", true},     {0, "work-tree", true},
                                  {0, "no-pager", false},   {0, "no-optional-locks", false},
                                  {0, "bare", false},       {0, "literal-pathspecs", false}},
                                 false, /*help_is_ours=*/false);
    if (s.help) return help_for("rtk git [OPTIONS] <COMMAND> [ARGS]...");
    if (s.error) return fail(*s.error, "rtk git [OPTIONS] <COMMAND> [ARGS]...");
    Git g;
    for (const auto& [k, v] : s.opts) {
      if (k == "-C") g.directory.push_back(v);
      else if (k == "-c") g.config_override.push_back(v);
      else if (k == "--git-dir") g.git_dir = v;
      else if (k == "--work-tree") g.work_tree = v;
      else if (k == "--no-pager") g.no_pager = true;
      else if (k == "--no-optional-locks") g.no_optional_locks = true;
      else if (k == "--bare") g.bare = true;
      else if (k == "--literal-pathspecs") g.literal_pathspecs = true;
    }
    auto sub = parse_git_command(s.positionals, &err);
    if (sub.is_err()) return fail(err.message, err.usage);
    g.command = std::move(sub.value());
    return done(std::move(g));
  }
  if (name == "gh" || name == "aws") {
    if (rest.empty()) return fail(fmt::format("'{}' requires a subcommand", name),
                                  fmt::format("rtk {} <SUBCOMMAND> [ARGS]...", name));
    const std::string sub = rest[0];
    std::vector<std::string> tail(rest.begin() + 1, rest.end());
    if (name == "gh") return done(Gh{sub, std::move(tail)});
    return done(Aws{sub, std::move(tail)});
  }
  if (name == "glab") {
    const Scanned s = scan(rest, {{'R', "repo", true}, {'g', "group", true}});
    if (s.help) return help_for("rtk glab [OPTIONS] <SUBCOMMAND> [ARGS]...");
    if (s.error) return fail(*s.error, "rtk glab [OPTIONS] <SUBCOMMAND> [ARGS]...");
    std::vector<std::string> words = s.positionals;
    words.insert(words.end(), s.after_double_dash.begin(), s.after_double_dash.end());
    if (words.empty()) return fail("'glab' requires a subcommand",
                                   "rtk glab <SUBCOMMAND> [ARGS]...");
    Glab g;
    g.repo = last_of(s, "-R", "--repo");
    g.group = last_of(s, "-g", "--group");
    g.subcommand = words[0];
    g.args.assign(words.begin() + 1, words.end());
    return done(std::move(g));
  }
  if (name == "pnpm") {
    const Scanned s = scan(rest, {{'F', "filter", true}, {'r', "recursive", false},
                                  {'w', "workspace-root", false}});
    if (s.help) return help_for("rtk pnpm [OPTIONS] <COMMAND> [ARGS]...");
    if (s.error) return fail(*s.error, "rtk pnpm [OPTIONS] <COMMAND> [ARGS]...");
    Pnpm p;
    p.filter = values_of(s, "--filter");
    for (const auto& [k, v] : s.opts) {
      (void)v;
      if (k == "-F") p.filter.push_back(v);
    }
    p.recursive = has(s, "-r", "--recursive");
    p.workspace_root = has(s, "-w", "--workspace-root");
    auto sub = parse_pnpm_command(s.positionals, &err);
    if (sub.is_err()) return fail(err.message, err.usage);
    p.command = std::move(sub.value());
    return done(std::move(p));
  }
  if (name == "docker") {
    auto sub = parse_docker_command(rest, &err);
    if (sub.is_err()) return fail(err.message, err.usage);
    return done(Docker{std::move(sub.value())});
  }
  if (name == "kubectl" || name == "oc") {
    auto sub = parse_kubectl_command(rest, &err, name.c_str());
    if (sub.is_err()) return fail(err.message, err.usage);
    if (name == "kubectl") return done(Kubectl{std::move(sub.value())});
    return done(Oc{std::move(sub.value())});
  }
  if (name == "prisma") {
    auto sub = parse_prisma_command(rest, &err);
    if (sub.is_err()) return fail(err.message, err.usage);
    return done(Prisma{std::move(sub.value())});
  }
  if (name == "dotnet") return done(Dotnet{parse_dotnet_command(rest).value()});
  if (name == "go") return done(Go{parse_go_command(rest).value()});
  if (name == "sbt") return done(Sbt{parse_sbt_command(rest).value()});
  if (name == "bun") return done(Bun{parse_bun_command(rest).value()});
  if (name == "deno") return done(Deno{parse_deno_command(rest).value()});
  if (name == "gt") return done(Gt{parse_gt_command(rest).value()});

  // ---- subcommands with their own options ------------------------------------
  if (name == "read") {
    const Scanned s = scan(rest, {{'l', "level", true}, {'m', "max-lines", true},
                                  {0, "head-lines", true}, {0, "tail-lines", true},
                                  {'n', "line-numbers", false}, {'h', "help", false}}, true);
    if (s.help) return help_for("rtk read [OPTIONS] <FILES>...");
    if (s.error) return fail(*s.error, "rtk read [OPTIONS] <FILES>...");
    if (has(s, "-h", "--help")) {
      ParseOutcome out;
      out.error.kind = ParseErrorKind::Help;
      out.error.usage = "Read file with intelligent filtering\n\n"
                        "Usage: rtk read [OPTIONS] <FILES>...\n\n"
                        "  -l, --level <LEVEL>\n"
                        "  -m, --max-lines <MAX_LINES>\n"
                        "      --head-lines <HEAD_LINES>\n"
                        "      --tail-lines <TAIL_LINES>\n"
                        "  -n, --line-numbers\n"
                        "  -h, --help";
      return out;
    }
    if (s.positionals.empty() && s.after_double_dash.empty()) {
      return fail("the following required arguments were not provided: <FILES>...",
                  "rtk read [OPTIONS] <FILES>...");
    }
    Read r;
    r.files = s.positionals;
    r.files.insert(r.files.end(), s.after_double_dash.begin(), s.after_double_dash.end());
    if (auto v = last_of(s, "-l", "--level")) r.level = *v;
    if (auto v = last_of(s, "-m", "--max-lines")) {
      auto n = parse_size(*v, "--max-lines");
      if (n.is_err()) return fail(n.error().to_string(), "rtk read [OPTIONS] <FILES>...");
      r.max_lines = n.value();
    }
    if (auto v = last_of(s, "--head-lines")) {
      auto n = parse_size(*v, "--head-lines");
      if (n.is_err()) return fail(n.error().to_string(), "rtk read [OPTIONS] <FILES>...");
      r.head_lines = n.value();
    }
    if (auto v = last_of(s, "--tail-lines")) {
      auto n = parse_size(*v, "--tail-lines");
      if (n.is_err()) return fail(n.error().to_string(), "rtk read [OPTIONS] <FILES>...");
      r.tail_lines = n.value();
    }
    if (static_cast<int>(r.max_lines.has_value()) + r.head_lines.has_value() +
            r.tail_lines.has_value() > 1) {
      return fail("--max-lines, --head-lines and --tail-lines are mutually exclusive",
                  "rtk read [OPTIONS] <FILES>...");
    }
    r.line_numbers = has(s, "-n", "--line-numbers");
    return done(std::move(r));
  }
  if (name == "smart") {
    const Scanned s = scan(rest, {{'m', "model", true}, {0, "force-download", false}});
    if (s.help) return help_for("rtk smart [OPTIONS] <FILE>");
    if (s.error) return fail(*s.error, "rtk smart [OPTIONS] <FILE>");
    if (s.positionals.empty()) {
      return fail("the following required arguments were not provided: <FILE>",
                  "rtk smart [OPTIONS] <FILE>");
    }
    Smart sm;
    sm.file = s.positionals[0];
    if (auto v = last_of(s, "-m", "--model")) sm.model = *v;
    sm.force_download = has(s, "--force-download");
    return done(std::move(sm));
  }
  if (name == "err" || name == "test" || name == "summary") {
    // `--shell VALUE`, then the command verbatim (required for err/summary).
    // The command is a trailing var-arg: `rtk test -e adir` hands `-e adir`
    // to the tool, so only leading `--shell` is ours.
    const Scanned s = scan_leading_options(rest, {{0, "shell", true, "SHELL"}});
    if (s.error) return fail(*s.error, fmt::format("rtk {} [OPTIONS] <COMMAND>...", name));
    if (name != "test" && s.positionals.empty() && s.after_double_dash.empty()) {
      return fail("the following required arguments were not provided: <COMMAND>...",
                  fmt::format("rtk {} [OPTIONS] <COMMAND>...", name));
    }
    std::vector<std::string> cmd = s.positionals;
    cmd.insert(cmd.end(), s.after_double_dash.begin(), s.after_double_dash.end());
    const auto shell = last_of(s, "--shell");
    if (name == "err") return done(Err{shell, cmd});
    if (name == "test") return done(Test{shell, cmd});
    return done(Summary{shell, cmd});
  }
  if (name == "json") {
    const Scanned s = scan(rest, {{'d', "depth", true}, {0, "keys-only", false}});
    if (s.help) return help_for("rtk json [OPTIONS] <FILE>");
    if (s.error) return fail(*s.error, "rtk json [OPTIONS] <FILE>");
    if (s.positionals.empty()) {
      return fail("the following required arguments were not provided: <FILE>",
                  "rtk json [OPTIONS] <FILE>");
    }
    JsonCmd j;
    j.file = s.positionals[0];
    if (auto v = last_of(s, "-d", "--depth")) {
      auto n = parse_size(*v, "--depth");
      if (n.is_err()) return fail(n.error().to_string(), "rtk json [OPTIONS] <FILE>");
      j.depth = n.value();
    }
    j.keys_only = has(s, "--keys-only");
    return done(std::move(j));
  }
  if (name == "deps") {
    if (!rest.empty()) return fail("unexpected argument", "rtk deps [PATH]");
    return done(Deps{"."});
  }
  if (name == "deps") return done(Deps{"."});
  if (name == "env") {
    const Scanned s = scan(rest, {{'f', "filter", true}});
    if (s.help) return help_for("rtk env [OPTIONS]");
    if (s.error) return fail(*s.error, "rtk env [OPTIONS]");
    return done(Env{last_of(s, "-f", "--filter")});
  }
  if (name == "diff") {
    const Scanned s = scan(rest, {});
    if (s.help) return help_for("rtk diff <FILE1> [FILE2]");
    if (s.error) return fail(*s.error, "rtk diff <FILE1> [FILE2]");
    if (s.positionals.empty()) {
      return fail("the following required arguments were not provided: <FILE1>",
                  "rtk diff <FILE1> [FILE2]");
    }
    Diff d;
    d.file1 = s.positionals[0];
    if (s.positionals.size() > 1) d.file2 = s.positionals[1];
    return done(std::move(d));
  }
  if (name == "log") {
    const Scanned s = scan(rest, {});
    if (s.help) return help_for("rtk log [FILE]");
    if (s.error) return fail(*s.error, "rtk log [FILE]");
    Log l;
    if (!s.positionals.empty()) l.file = s.positionals[0];
    return done(std::move(l));
  }
  if (name == "grep") {
    // Own options first; everything else is grep's argv (allow_hyphen_values).
    const Scanned s = scan_leading_options(
        rest, {{0, "max-len", true}, {0, "max", true}, {0, "context-only", false}});
    if (s.help) return help_for("rtk grep [OPTIONS] [ARGS]...");
    if (s.error) return fail(*s.error, "rtk grep [OPTIONS] [ARGS]...");
    Grep g;
    if (auto v = last_of(s, "--max-len")) {
      auto n = parse_size(*v, "--max-len");
      if (n.is_err()) return fail(n.error().to_string(), "rtk grep [OPTIONS] [ARGS]...");
      g.max_len = n.value();
    }
    if (auto v = last_of(s, "--max")) {
      auto n = parse_size(*v, "--max");
      if (n.is_err()) return fail(n.error().to_string(), "rtk grep [OPTIONS] [ARGS]...");
      g.max = n.value();
    }
    g.context_only = has(s, "--context-only");
    g.extra_args = s.positionals;
    g.extra_args.insert(g.extra_args.end(), s.after_double_dash.begin(), s.after_double_dash.end());
    return done(std::move(g));
  }
  if (name == "wget") {
    // `--help` is wget's own.
    const Scanned s = scan(rest, {{'O', "output-document", true}}, false, /*help_is_ours=*/false);
    if (s.help) return help_for("rtk wget [OPTIONS] <URL> [ARGS]...");
    if (s.error) return fail(*s.error, "rtk wget [OPTIONS] <URL> [ARGS]...");
    if (s.positionals.empty()) {
      return fail("the following required arguments were not provided: <URL>",
                  "rtk wget [OPTIONS] <URL> [ARGS]...");
    }
    Wget w;
    w.url = s.positionals[0];
    w.output = last_of(s, "-O", "--output-document");
    w.args.assign(s.positionals.begin() + 1, s.positionals.end());
    w.args.insert(w.args.end(), s.after_double_dash.begin(), s.after_double_dash.end());
    return done(std::move(w));
  }
  if (name == "config") {
    if (!rest.empty() && rest[0] == "recall") {
      Config c;
      if (rest.size() > 1) c.action = ConfigAction{ConfigRecall{rest[1]}};
      else c.action = ConfigAction{ConfigRecall{std::nullopt}};
      return done(std::move(c));
    }
    const Scanned s = scan(rest, {{0, "create", false}});
    if (s.help) return help_for("rtk config [OPTIONS]");
    if (s.error) return fail(*s.error, "rtk config [OPTIONS]");
    Config c;
    c.create = has(s, "--create");
    return done(std::move(c));
  }
  if (name == "recall") {
    // clap permutes for `Recall`: `hash` is a plain positional, without
    // `trailing_var_arg` or `allow_hyphen_values` (lib.rs), so
    // `rtk recall abc123 --lines 1` sets both and the flags may follow the
    // hash. A non-permuting scan would stop at `abc123` and drop every flag
    // that follows it.
    const Scanned s = scan(rest, {{0, "full", false}, {0, "from", true}, {0, "lines", true},
                                  {0, "grep", true}, {0, "list", false}},
                           /*options_after_positionals=*/true);
    if (s.help) return help_for("rtk recall [OPTIONS] [HASH]");
    if (s.error) return fail(*s.error, "rtk recall [OPTIONS] [HASH]");
    Recall r;
    if (!s.positionals.empty()) r.hash = s.positionals[0];
    r.full = has(s, "--full");
    if (auto v = last_of(s, "--from")) {
      auto n = parse_size(*v, "--from");
      if (n.is_err()) return fail(n.error().to_string(), "rtk recall [OPTIONS] [HASH]");
      r.from = n.value();
    }
    if (auto v = last_of(s, "--lines")) {
      auto n = parse_size(*v, "--lines");
      if (n.is_err()) return fail(n.error().to_string(), "rtk recall [OPTIONS] [HASH]");
      r.lines = n.value();
    }
    r.grep = last_of(s, "--grep");
    r.list = has(s, "--list");
    return done(std::move(r));
  }
  if (name == "pipe") {
    const Scanned s = scan(rest, {{'f', "filter", true}, {0, "passthrough", false}});
    if (s.help) return help_for("rtk pipe [OPTIONS]");
    if (s.error) return fail(*s.error, "rtk pipe [OPTIONS]");
    Pipe p;
    p.filter = last_of(s, "-f", "--filter");
    p.passthrough = has(s, "--passthrough");
    return done(std::move(p));
  }
  if (name == "trust") {
    const Scanned s = scan(rest, {{0, "list", false}, {'y', "yes", false}});
    if (s.help) return help_for("rtk trust [OPTIONS]");
    if (s.error) return fail(*s.error, "rtk trust [OPTIONS]");
    return done(Trust{has(s, "--list"), has(s, "-y", "--yes")});
  }
  if (name == "verify") {
    const Scanned s = scan(rest, {{0, "filter", true}, {0, "require-all", false}});
    if (s.help) return help_for("rtk verify [OPTIONS]");
    if (s.error) return fail(*s.error, "rtk verify [OPTIONS]");
    return done(Verify{last_of(s, "--filter"), has(s, "--require-all")});
  }
  if (name == "run") {
    // -c/--command conflicts with the positional args; --shell requires -c.
    const Scanned s = scan(rest, {{'c', "command", true}, {0, "shell", true, "SHELL"}});
    if (s.help) return help_for("rtk run [OPTIONS] [ARGS]...");
    if (s.error) return fail(*s.error, "rtk run [OPTIONS] [ARGS]...");
    Run r;
    r.command = last_of(s, "-c", "--command");
    r.shell = last_of(s, "--shell");
    r.args = s.positionals;
    r.args.insert(r.args.end(), s.after_double_dash.begin(), s.after_double_dash.end());
    if (r.command.has_value() && !r.args.empty()) {
      return fail("the argument '--command <COMMAND>' cannot be used with '[ARGS]...'",
                  "rtk run [OPTIONS] [ARGS]...");
    }
    if (r.shell.has_value() && !r.command.has_value()) {
      return fail("the argument '--shell <SHELL>' requires '--command <COMMAND>'",
                  "rtk run [OPTIONS] [ARGS]...");
    }
    return done(std::move(r));
  }
  if (name == "gain") {
    const Scanned s = scan(rest, {{'p', "project", false}, {'g', "graph", false},
                                  {'H', "history", false}, {'q', "quota", false},
                                  {'t', "tier", true},      {'d', "daily", false},
                                  {'w', "weekly", false},   {'m', "monthly", false},
                                  {'a', "all", false},      {'f', "format", true},
                                  {'F', "failures", false}, {0, "recalls", false},
                                  {0, "reset", false},      {0, "yes", false},
                                  {0, "watch", false}});
    if (s.help) return help_for("rtk gain [OPTIONS]");
    if (s.error) return fail(*s.error, "rtk gain [OPTIONS]");
    Gain g;
    g.project = has(s, "-p", "--project");
    g.graph = has(s, "-g", "--graph");
    g.history = has(s, "-H", "--history");
    g.quota = has(s, "-q", "--quota");
    if (auto v = last_of(s, "-t", "--tier")) g.tier = *v;
    g.daily = has(s, "-d", "--daily");
    g.weekly = has(s, "-w", "--weekly");
    g.monthly = has(s, "-m", "--monthly");
    g.all = has(s, "-a", "--all");
    if (auto v = last_of(s, "-f", "--format")) g.format = *v;
    g.failures = has(s, "-F", "--failures");
    g.recalls = has(s, "--recalls");
    g.reset = has(s, "--reset");
    g.yes = has(s, "--yes");
    g.watch = has(s, "--watch");
    if (g.yes && !g.reset) {
      return fail("the argument '--yes' requires '--reset'", "rtk gain [OPTIONS]");
    }
    if (!g.quota && last_of(s, "-t", "--tier").has_value()) {
      // clap: tier requires quota.
      return fail("the argument '--tier <TIER>' requires '--quota'", "rtk gain [OPTIONS]");
    }
    return done(std::move(g));
  }
  return fail(fmt::format("unrecognized subcommand '{}'", name), "rtk [OPTIONS] <COMMAND>");
}

}  // namespace rtk::cli
