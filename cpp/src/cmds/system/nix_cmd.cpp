#include "cmds/system/nix_cmd.hpp"

#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::system::nix_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  const std::optional<std::string_view> operation = detail::nix_operation(args);
  if (!operation || *operation != "search" || detail::passes_through(args)) {
    return rtk::core::runner::run_passthrough("nix", args, verbose);
  }

  rtk::Command cmd = rtk::core::utils::resolved_command("nix");
  rtk::core::utils::child_args(cmd, args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: nix {}", rtk::core::shell::display_args(args));
  }

  // stdin stays the agent's: `nix search -f - …` reads the expression there.
  return rtk::core::runner::run_filtered_with_exit(
      std::move(cmd), "nix", rtk::core::shell::display_args(args), detail::filter_nix_search,
      rtk::core::runner::RunOptions::stdout_only().inherit_stdin().tee("nix"));
}

namespace detail {

/// The nix subcommand, skipping global flags that take values.
///
/// Unknown flags are not assumed to take a value. Misreading one falls through
/// to the real command instead of filtering a build log.
std::optional<std::string_view> nix_operation(const std::vector<std::string>& args) {
  size_t index = 0;
  while (index < args.size()) {
    const std::string_view arg = args[index];
    if (arg == "--") {
      if (index + 1 < args.size()) return args[index + 1];
      return std::nullopt;
    }
    if (std::optional<std::string_view> stripped = rtk::str::strip_prefix(arg, "--")) {
      std::string_view name = *stripped;
      name = rtk::str::split(name, '=').front();
      index += 1;
      if (!rtk::str::contains(arg, '=')) {
        const size_t remaining = args.size() - index;
        index += std::min(flag_values(name), remaining);
      }
      continue;
    }
    if (rtk::str::starts_with(arg, '-') && arg != "-") {
      index += 1;
      continue;
    }
    return arg;
  }
  return std::nullopt;
}

size_t flag_values(std::string_view name) {
  if (name == "option") return 2;
  if (name == "log-format" || name == "store" || name == "file" || name == "expr" ||
      name == "include") {
    return 1;
  }
  return 0;
}

/// Whether the search is left as nix prints it. `--json` is output for a
/// program; `--debugger` is interactive. `-v`, `--debug` and
/// `--log-format internal-json` print a record per attribute on stderr (14 to
/// 24 MB on nixpkgs, nix 2.36), `--trace-function-calls` one per function
/// call: past the runner's 10 MiB capture, which skips lines once full, the
/// error nix prints last can be lost. Any `--log-format` is left alone. Read
/// from tokens, so that a flag's value (`-e --json`) or an argument past `--`
/// is not mistaken for them.
bool passes_through(const std::vector<std::string>& args) {
  const std::vector<rtk::core::arg_tokenizer::Token> tokens =
      rtk::core::arg_tokenizer::tokenize_grammar(args, SEARCH_GRAMMAR);
  const rtk::core::arg_tokenizer::Flag pass_through[] = {DEBUG,     DEBUGGER, JSON,
                                                         LOG_FORMAT, TRACE_FUNCTION_CALLS,
                                                         VERBOSE};
  for (const auto& token : rtk::core::arg_tokenizer::before_dashdash(tokens)) {
    if (token.is_one_of(pass_through)) return true;
  }
  return false;
}

std::string filter_nix_search(std::string_view stdout_, int32_t exit_code) {
  return render_search(
      stdout_, exit_code != 0,
      [](std::string_view entries, size_t first_hidden) {
        return rtk::core::tee::force_tee_tail_hint(entries, "nix-search", first_hidden);
      });
}

std::string render_search(
    std::string_view stdout_, bool failed,
    const std::function<std::optional<std::string>(std::string_view, size_t)>& recovery) {
  std::vector<std::string> entries;
  std::optional<std::string> pending;

  for (std::string_view raw_line : rtk::str::lines(stdout_)) {
    // nix 2.35 colours its output even outside a terminal.
    const std::string line = rtk::core::utils::strip_ansi(raw_line);
    const std::string_view trimmed = rtk::str::trim(line);
    if (std::optional<std::string_view> name = rtk::str::strip_prefix(line, "* ")) {
      if (pending) {
        entries.push_back(std::move(*pending));
        pending.reset();
      }
      pending = normalize_entry_name(*name);
    } else if (pending) {
      std::string entry = std::move(*pending);
      pending.reset();
      if (rtk::str::starts_with(line, ' ')) {
        if (trimmed.empty()) {
          entries.push_back(std::move(entry));
        } else {
          entries.push_back(
              fmt::format("{} - {}", entry, rtk::str::replace(trimmed, '\r', " ")));
        }
      } else if (trimmed.empty()) {
        entries.push_back(std::move(entry));
      } else {
        // The rest of a name holding a newline: nix prints it as is.
        // (A segment that is empty, or starts with a space or `* `,
        // is misread; no nixpkgs name holds a newline at all.)
        pending = fmt::format("{} {}", entry, rtk::str::replace(trimmed, '\r', " "));
      }
    }
    // Left: the blank line before a result, and an indented line with no
    // entry before it, a description whose entry the runner's capture
    // skipped at the cap (it keeps shorter lines after one that no longer
    // fits).
  }
  if (pending) {
    entries.push_back(std::move(*pending));
  }

  if (entries.empty()) {
    // Nothing to compact: stdout as nix printed it.
    return std::string(stdout_);
  }
  const size_t total = entries.size();
  const size_t shown = std::min(total, MAX_SEARCH_RESULTS);
  // The count is a floor when the runner's capture cap dropped the tail, and
  // when nix failed: it stops at the first evaluation error, after printing
  // the results found so far.
  const std::string_view at_least =
      (failed || stdout_.size() + CAPTURE_MARGIN >= rtk::core::stream::RAW_CAP) ? "at least " : "";
  const std::string_view noun = total == 1 ? "result" : "results";
  std::vector<std::string> out = {
      fmt::format("Nix: {}{} {} (showing {})", at_least, total, noun, shown)};
  for (size_t i = 0; i < entries.size() && i < shown; ++i) {
    out.push_back(entries[i]);
  }
  if (total > shown) {
    out.push_back(
        fmt::format("… {}+{} more, refine the query", at_least, total - shown));
    if (std::optional<std::string> hint =
            recovery(rtk::str::join(entries, "\n"), MAX_SEARCH_RESULTS + 1)) {
      out.push_back(std::move(*hint));
    }
  }
  return rtk::str::join(out, "\n");
}

std::string normalize_entry_name(std::string_view entry) {
  const std::string replaced = rtk::str::replace(entry, '\r', " ");
  if (std::optional<std::string_view> rest = rtk::str::strip_prefix(replaced, "legacyPackages.")) {
    if (std::optional<size_t> dot_idx = rtk::str::find(*rest, '.')) {
      return std::string(rtk::str::slice(*rest, *dot_idx + 1));
    }
  }
  return replaced;
}

}  // namespace detail

}  // namespace rtk::cmds::system::nix_cmd
