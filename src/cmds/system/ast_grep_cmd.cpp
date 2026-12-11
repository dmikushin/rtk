#include "cmds/system/ast_grep_cmd.hpp"

#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rtk::cmds::system::ast_grep_cmd {

rtk::Result<int32_t> run(const std::vector<std::string>& args) {
  // Capturing hands the child a closed stdin, so an invocation that reads one has to be
  // streamed instead -- `ast-grep lsp` otherwise served an editor an empty document.
  if (!detail::filters_this_invocation(args)) {
    return rtk::core::runner::run_passthrough("ast-grep", args, 0);
  }

  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  const std::string real_cmd = rtk::core::shell::with_args("ast-grep", rtk::core::shell::display_args(args));

  const bool is_json = detail::requests_json(args);

  rtk::Command cmd = rtk::core::utils::resolved_command("ast-grep");
  cmd.args(args);
  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to execute ast-grep"));

  std::string filtered_owned;
  std::string_view filtered;
  if (is_json) {
    filtered = result.stdout;
  } else {
    Filtered out = detail::filter_ast_grep(result.stdout, DEFAULT_MAX_PER_FILE, DEFAULT_MAX_TOTAL);
    // A count of what was cut is not a way to read it, so the whole output is stored and
    // pointed at, as every other capping filter does.
    if (out.hidden_lines > 0) {
      constexpr std::string_view fallback =
          "  (use --json, narrow the pattern, or rtk proxy ast-grep)\n";
      // The guard below prints the raw output whenever the compacted form comes out
      // larger, and a search landing in that band would leave the archive written,
      // unreferenced, and one rotation slot poorer. Hence the margin check.
      const size_t margin =
          result.stdout.size() > out.text.size() ? result.stdout.size() - out.text.size() : 0;
      std::optional<std::string> hint;
      if (margin > HINT_RESERVE) {
        hint = rtk::core::tee::force_tee_hint(result.stdout, TEE_SLUG);
      }
      if (hint) {
        out.text += *hint;
        out.text.push_back('\n');
      } else {
        // Recovery is off, its directory is unwritable, or the compaction did not save
        // enough to pay for a hint. Name what still works rather than leave a count
        // with no route behind it.
        out.text += fallback;
      }
    }
    filtered_owned = std::move(out.text);
    filtered = filtered_owned;
  }

  const std::string_view shown = rtk::core::guard::never_worse(result.stdout, filtered);
  timer.track(real_cmd, "rtk ast-grep", result.stdout, shown);
  rtk::io::print("{}", shown);

  if (!result.stderr.empty()) {
    rtk::io::eprint("{}", result.stderr);
  }

  return result.exit_code;
}

namespace detail {

bool is_other_subcommand(std::string_view name) {
  for (std::string_view candidate : OTHER_SUBCOMMANDS) {
    if (candidate == name) return true;
  }
  return false;
}

const rtk::Regex& MATCH_LINE_RE() {
  static const rtk::Regex re(R"(^(?P<file>[^:]+):(?P<line>\d+):(?P<content>.*)$)");
  return re;
}

/// Whether this invocation is one whose output the filter understands.
///
/// Read in two passes, because which options take a value depends on the subcommand that has
/// not been identified yet. The first pass knows only the options that may precede a
/// subcommand, so the first free positional it finds is the subcommand whenever the line names
/// one. Once that positional is `run`, the rest of the line is `run`'s own grammar and a second
/// pass reads it: without that, `run -p scan src/` took its pattern for the `scan` subcommand
/// and gave up the filter entirely.
///
/// Short of that first positional being `run`, the line is not identified -- an option this
/// module does not know may have claimed the real subcommand's place -- and any of the other
/// names then disqualifies it, wherever it sits among the free positionals before `--`. That
/// costs a pattern or a path spelled like a subcommand, which is compression; reading `lsp` as
/// a `run` hands an editor a closed stdin, which is correctness, and RTK's priority order
/// picks correctness.
bool filters_this_invocation(const std::vector<std::string>& args) {
  const std::vector<rtk::core::arg_tokenizer::Token> global_tokens =
      rtk::core::arg_tokenizer::tokenize_grammar(args, GLOBAL_GRAMMAR);
  std::vector<std::string_view> positionals;
  for (const auto& token : rtk::core::arg_tokenizer::before_dashdash(global_tokens)) {
    if (token.is_free_positional()) positionals.push_back(token.text);
  }

  const bool identified_as_run = !positionals.empty() && positionals[0] == "run";
  if (!identified_as_run) {
    for (std::string_view name : positionals) {
      if (is_other_subcommand(name)) return false;
    }
  }

  // Two runs have to reach the terminal as they happen. `--stdin` reads the source from the
  // pipe that capturing closes. `-i` drives a full-screen session -- one prompt per match
  // with a rewrite, a match browser without one -- that it writes to stdout while reading
  // the answers from /dev/tty: capture swallows the whole session, prompt included, and
  // ast-grep goes on waiting for an answer to a question nothing has displayed.
  const std::vector<rtk::core::arg_tokenizer::Token> run_tokens =
      rtk::core::arg_tokenizer::tokenize_grammar(args, RUN_GRAMMAR);
  for (const auto& token : rtk::core::arg_tokenizer::before_dashdash(run_tokens)) {
    const rtk::core::arg_tokenizer::Flag* flag = token.flag();
    if (flag != nullptr && (*flag == INTERACTIVE || *flag == STDIN)) return false;
  }
  return true;
}

/// Whether the user asked for JSON, which passes through as an explicit structured-output
/// request. Read from tokens, not raw argv: past `--` a `--json` is a path, and every other
/// argument check in this module already respects that boundary.
bool requests_json(const std::vector<std::string>& args) {
  const std::vector<rtk::core::arg_tokenizer::Token> tokens =
      rtk::core::arg_tokenizer::tokenize_grammar(args, RUN_GRAMMAR);
  for (const auto& token : rtk::core::arg_tokenizer::before_dashdash(tokens)) {
    if (token.is(JSON)) return true;
  }
  return false;
}

/// Counts non-blank lines that are not `path:line:content`.
///
/// Plain `ast-grep run` output is made up entirely of that shape. Other modes
/// are not: in an `ast-grep scan` diagnostic only the `  ┌─ a.rs:2:13` locator
/// parses, while the rule id, severity, message and source line do not, and
/// `--heading` mode and Windows drive-letter paths (`C:\src\a.rs`, which
/// `[^:]+` cannot match) fail to parse the same way. Grouping such a shape
/// would keep whichever lines happen to parse and discard the rest, so any
/// non-zero count leaves the output alone. `search.rs::unparsed_signal` guards
/// grep/rg with the same rule.
size_t unparsed_signal(std::string_view raw) {
  size_t count = 0;
  for (std::string_view line : rtk::str::lines(raw)) {
    if (!rtk::str::trim(line).empty() && !MATCH_LINE_RE().is_match(line)) count += 1;
  }
  return count;
}

/// Groups raw `ast-grep run` plain output by file, keeping at most
/// `max_per_file` lines per file and `max_total` lines overall. Every line the
/// caps hold back is counted in a hint, so nothing disappears silently; any
/// other output shape is returned unchanged.
Filtered filter_ast_grep(std::string_view raw, size_t max_per_file, size_t max_total) {
  if (unparsed_signal(raw) > 0) {
    return Filtered{std::string(raw), 0};
  }

  // Rust: `HashMap<&str, Vec<(usize, &str)>>` plus a separate `order` vector, so
  // `by_file`'s iteration order never reaches output.
  std::unordered_map<std::string_view, std::vector<std::pair<size_t, std::string_view>>> by_file;
  std::vector<std::string_view> order;

  for (std::string_view line : rtk::str::lines(raw)) {
    const std::optional<rtk::Captures> caps = MATCH_LINE_RE().captures(line);
    if (!caps) continue;
    const std::string_view file = caps->name("file")->as_str();
    const std::string_view line_text = caps->name("line")->as_str();
    const size_t line_num = rtk::str::parse<size_t>(line_text).value_or(0);
    const std::string_view content = caps->name("content")->as_str();
    if (by_file.find(file) == by_file.end()) {
      order.push_back(file);
    }
    by_file[file].emplace_back(line_num, content);
  }

  if (order.empty()) {
    return Filtered{std::string(raw), 0};
  }

  std::string out;
  size_t shown_total = 0;
  size_t skipped_files = 0;
  size_t skipped_lines = 0;
  size_t hidden_lines = 0;

  for (std::string_view file : order) {
    const std::vector<std::pair<size_t, std::string_view>>& entries = by_file[file];
    if (shown_total >= max_total) {
      skipped_files += 1;
      skipped_lines += entries.size();
      hidden_lines += entries.size();
      continue;
    }
    size_t shown_here = 0;
    for (size_t i = 0; i < entries.size() && i < max_per_file; ++i) {
      if (shown_total >= max_total) break;
      out += file;
      out.push_back(':');
      out += fmt::format("{}", entries[i].first);
      out.push_back(':');
      out += entries[i].second;
      out.push_back('\n');
      shown_total += 1;
      shown_here += 1;
    }
    // `shown_here`, not `max_per_file`: `max_total` can cut a file short of
    // its own cap, and the hint has to cover every line this loop skipped.
    // ast-grep prints one line per matched source line and a structural
    // match spans several, so the unit is lines rather than matches.
    if (entries.size() > shown_here) {
      hidden_lines += entries.size() - shown_here;
      out += fmt::format("  … {} more match line(s) in {}\n", entries.size() - shown_here, file);
    }
  }

  // Lines, not just files: a file the total cap skips outright carries match lines too, and
  // counting only the files left them out of every tally the output carried -- 255 of 387
  // lines on the module's own fixture, with nothing saying they existed.
  if (skipped_files > 0) {
    out += fmt::format("… {} more match line(s) in {} more file(s) not shown\n", skipped_lines,
                       skipped_files);
  }

  return Filtered{std::move(out), hidden_lines};
}

}  // namespace detail

}  // namespace rtk::cmds::system::ast_grep_cmd
