// Port of src/cmds/js/bun_cmd.rs.
#include "cmds/js/bun_cmd.hpp"

#include "cmds/js/npm_cmd.hpp"
#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rtk::cmds::js::bun_cmd {

namespace {

/// JSON structure for `bun pm ls --json` output.
///
/// `version` is required on purpose. Serde ignores unknown keys, so an
/// optional-only struct also accepts a grouped shape like
/// `{"dependencies": {"express": {...}}}` and reports the group names as
/// packages. Requiring it makes that shape fail to parse and fall through to
/// the tree parser instead.
// `#[derive(Debug, Deserialize)]`
struct BunPmPackage {
  std::string version;

  static rtk::Result<BunPmPackage> from_json(const rtk::json::Value& v) {
    BunPmPackage out;
    out.version = RTK_TRY(rtk::json::field<std::string>(v, "version"));
    return out;
  }
};

/// The `HashMap<String, BunPmPackage>` of `filter_bun_pm_ls_json`, kept
/// unordered: Rust's iteration order never reaches the output because the
/// formatted entries are sorted as whole strings (`entries.sort()`), which is
/// not the same order as sorting the names.
using BunPmPackages = std::unordered_map<std::string, BunPmPackage>;

/// The whole of `serde_json::from_str::<HashMap<String, BunPmPackage>>(raw)`:
/// the document must parse, it must be an object (serde's map visitor is the
/// only thing that reads one), and every member must carry a `version`.
rtk::Result<BunPmPackages> parse_bun_pm_packages(std::string_view raw) {
  rtk::json::Value document = RTK_TRY(rtk::json::from_str(raw));
  const rtk::json::Value::object_t* object = rtk::json::as_object(document);
  if (object == nullptr) {
    return rtk::Err(rtk::Error::msg("invalid type: expected a map"));
  }
  BunPmPackages packages;
  for (const auto& [name, member] : *object) {
    packages.insert_or_assign(name, RTK_TRY(BunPmPackage::from_json(member)));
  }
  return packages;
}

}  // namespace

namespace detail {

std::vector<std::string> pkg_argv(std::string_view subcmd, const std::vector<std::string>& args) {
  std::vector<std::string> argv;
  argv.reserve(args.size() + 1);
  argv.push_back(std::string(subcmd));
  for (const auto& arg : args) argv.push_back(arg);
  return argv;
}

std::optional<std::string> filter_bun_pm_ls_tree(std::string_view raw) {
  std::string cleaned = rtk::core::utils::strip_ansi(raw);
  std::vector<std::string> entries;
  for (std::string_view line : rtk::str::lines(cleaned)) {
    // Deeper levels are drawn "│   └── name@version", so the pipe
    // starts an entry just as the tee and elbow do.
    std::string_view trimmed = rtk::str::trim_start(line);
    if (rtk::str::starts_with(trimmed, U'├') || rtk::str::starts_with(trimmed, U'└') ||
        rtk::str::starts_with(trimmed, U'│')) {
      std::string entry = std::string(
          rtk::str::trim_end(rtk::str::trim_start_matches_if(line, [](char32_t c) {
            return c == U'├' || c == U'└' || c == U'│' || c == U'─' || c == U' ';
          })));
      if (!entry.empty()) entries.push_back(std::move(entry));
    }
  }

  if (entries.empty()) {
    return std::nullopt;
  }

  std::sort(entries.begin(), entries.end());
  entries.erase(std::unique(entries.begin(), entries.end()), entries.end());

  std::string result = fmt::format("{} deps\n", entries.size());
  result += rtk::str::join(entries, "\n");
  return result;
}

std::string filter_bun_pm_ls(std::string_view raw) {
  if (std::optional<std::string> json_result = filter_bun_pm_ls_json(raw)) {
    return *json_result;
  }
  if (std::optional<std::string> tree_result = filter_bun_pm_ls_tree(raw)) {
    return *tree_result;
  }
  return filter_bun_pm_ls_text(raw);
}

}  // namespace detail

std::string filter_bun_pkg(std::string_view output) {
  std::string cleaned = rtk::core::utils::strip_ansi(output);
  std::vector<std::string_view> result;

  for (std::string_view line : rtk::str::lines(cleaned)) {
    std::string_view trimmed = rtk::str::trim(line);

    if (trimmed.empty()) {
      continue;
    }

    // Resolution progress. The running counts say nothing the trailing
    // "N packages installed" line does not, and bun only animates them on a
    // TTY, so piped output carries just these two.
    if (trimmed == "Resolving dependencies" || rtk::str::starts_with(trimmed, "Resolved, downloaded")) {
      continue;
    }

    // Skip version headers like "bun install v1.1.0" / "bun add v1.1.0" / "bun remove v1.1.0"
    if ((rtk::str::starts_with(trimmed, "bun install v") || rtk::str::starts_with(trimmed, "bun add v") ||
         rtk::str::starts_with(trimmed, "bun remove v")) &&
        rtk::str::split_whitespace(trimmed).size() <= 4) {
      continue;
    }

    // Push the original line, not `trimmed`: bun indents the frames and
    // hints under each error, and flattening them loses which hint belongs
    // to which package on a multi-error install.
    result.push_back(line);
  }

  return rtk::core::utils::join_or_ok(result);
}

std::optional<std::string> filter_bun_pm_ls_json(std::string_view raw) {
  std::optional<BunPmPackages> parsed = parse_bun_pm_packages(raw).ok();
  if (!parsed) return std::nullopt;
  BunPmPackages packages = std::move(*parsed);

  if (packages.empty()) {
    return std::nullopt;
  }

  std::vector<std::string> entries;
  entries.reserve(packages.size());
  for (const auto& [name, pkg] : packages) {
    entries.push_back(fmt::format("{}@{}", name, pkg.version));
  }

  std::sort(entries.begin(), entries.end());

  size_t count = entries.size();
  std::string result = fmt::format("{} deps\n", count);
  result += rtk::str::join(entries, "\n");

  return result;
}

std::string filter_bun_pm_ls_text(std::string_view raw) {
  // Strip first, like the JSON and tree paths: this is the path error output
  // takes, bun colorizes it, and the 500-char budget would otherwise be spent
  // on escape sequences and could cut one in half.
  std::string cleaned = rtk::core::utils::strip_ansi(raw);
  std::vector<std::string_view> lines;
  for (std::string_view l : rtk::str::lines(cleaned)) {
    if (!rtk::str::trim(l).empty()) lines.push_back(l);
  }

  return rtk::core::utils::truncate(rtk::core::utils::join_or_ok(lines), 500);
}

rtk::Result<int32_t> run_pkg(std::string_view subcmd, const std::vector<std::string>& args,
                             uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command("bun");
  cmd.args(detail::pkg_argv(subcmd, args));

  if (verbose > 0) {
    rtk::io::eprintln("Running: bun {} {}", subcmd, rtk::str::join(args, " "));
  }

  std::string display = fmt::format("{} {}", subcmd, rtk::core::shell::display_args(args));
  std::string tee_label = fmt::format("bun_{}", subcmd);
  return rtk::core::runner::run_filtered(cmd, "bun", rtk::str::trim_end(display), filter_bun_pkg,
                                         rtk::core::runner::RunOptions::with_tee(tee_label));
}

rtk::Result<int32_t> run_pm_ls(const std::vector<std::string>& args, uint8_t verbose) {
  // No --json injection: bun 1.x ignores the flag, `filter_bun_pm_ls` selects
  // its parser from the output's shape, and a bun that rejected an unknown
  // flag would make rtk fail a command that succeeds on its own.
  rtk::Command cmd = rtk::core::utils::resolved_command("bun");
  cmd.arg("pm").arg("ls");
  for (const auto& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: bun pm ls {}", rtk::str::join(args, " "));
  }

  std::string display = fmt::format("pm ls {}", rtk::core::shell::display_args(args));
  return rtk::core::runner::run_filtered(cmd, "bun", rtk::str::trim_end(display),
                                         detail::filter_bun_pm_ls,
                                         rtk::core::runner::RunOptions::with_tee("bun_pm_ls"));
}

rtk::Result<int32_t> run_build(const std::vector<std::string>& args, uint8_t verbose) {
  // Unfiltered: without an output flag the bundle goes to stdout, and with
  // one the summary naming the emitted files is the whole point of the run.
  // The errors-only filter kept neither, and the output is a few lines.
  std::vector<std::string> passthrough;
  passthrough.reserve(args.size() + 1);
  passthrough.push_back("build");
  for (const auto& arg : args) passthrough.push_back(arg);
  return rtk::core::runner::run_passthrough("bun", passthrough, verbose);
}

rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose) {
  if (rtk::core::runner::is_watch_mode(args)) {
    std::vector<std::string> passthrough;
    passthrough.reserve(args.size() + 1);
    passthrough.push_back("test");
    for (const auto& arg : args) passthrough.push_back(arg);
    return rtk::core::runner::run_passthrough("bun", passthrough, verbose);
  }

  rtk::Command cmd = rtk::core::utils::resolved_command("bun");
  cmd.arg("test").args(args);
  std::string display = fmt::format("test {}", rtk::core::shell::display_args(args));
  return rtk::core::runner::run_test_cmd(cmd, "bun", rtk::str::trim_end(display), "bun_test",
                                         rtk::core::runner::TestEcosystem::Bun, verbose, false);
}

rtk::Result<int32_t> run_bunx(const std::vector<std::string>& args, uint8_t verbose,
                              bool skip_env) {
  if (rtk::core::runner::is_watch_mode(args)) {
    std::vector<std::string> passthrough;
    passthrough.reserve(args.size());
    for (const auto& arg : args) passthrough.push_back(arg);
    return rtk::core::runner::run_passthrough("bunx", passthrough, verbose);
  }

  return rtk::cmds::js::npm_cmd::exec_with("bunx", args, verbose, skip_env);
}

rtk::Result<int32_t> run_passthrough(const std::vector<std::string>& args, uint8_t verbose) {
  return rtk::core::runner::run_passthrough("bun", args, verbose);
}

}  // namespace rtk::cmds::js::bun_cmd
