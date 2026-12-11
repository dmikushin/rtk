// Port of src/cmds/system/search.rs — the shared search-output filter for `rtk grep` and
// `rtk rg`.
#include "cmds/system/search.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/path.hpp"
#include "compat/str.hpp"
#include "core/args_utils.hpp"
#include "core/config.hpp"
#include "core/guard.hpp"
#include "core/shell.hpp"
#include "core/tee.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rtk::cmds::system::search {

// ---------------------------------------------------------------------------------------
// `impl Engine` — the members that answer with a flag or a grammar, beside the tables.
// ---------------------------------------------------------------------------------------

/// This engine's flag grammar.
const Grammar& grammar(Engine engine) {
  switch (engine) {
    case Engine::Grep:
      return GREP_GRAMMAR;
    case Engine::Rg:
      return RG_GRAMMAR;
  }
  return GREP_GRAMMAR;
}

/// The flags whose every output line is one plain path.
std::span<const Flag> file_lists(Engine engine) {
  switch (engine) {
    case Engine::Grep:
      return GREP_FILE_LISTS;
    case Engine::Rg:
      return RG_FILE_LISTS;
  }
  return GREP_FILE_LISTS;
}

/// The output-shape flags other than the file lists.
std::span<const Flag> shapes(Engine engine) {
  switch (engine) {
    case Engine::Grep:
      return GREP_SHAPES;
    case Engine::Rg:
      return RG_SHAPES;
  }
  return GREP_SHAPES;
}

/// This engine's `--no-filename`: grep's `-h`, rg's `-I`.
const Flag& no_filename(Engine engine) {
  switch (engine) {
    case Engine::Grep:
      return GREP_NO_FILENAME;
    case Engine::Rg:
      return RG_NO_FILENAME;
  }
  return GREP_NO_FILENAME;
}

/// This engine's `-N`/`--no-line-number`, which GNU grep does not have.
const Flag* no_line_number(Engine engine) {
  switch (engine) {
    case Engine::Grep:
      return nullptr;
    case Engine::Rg:
      return &NO_LINE_NUMBER;
  }
  return nullptr;
}

/// This engine's help flag: `-h`/`--help` for rg, `--help` alone for grep.
const Flag& help(Engine engine) {
  switch (engine) {
    case Engine::Grep:
      return GREP_HELP;
    case Engine::Rg:
      return RG_HELP;
  }
  return GREP_HELP;
}

/// `-n -H --null` are parse aids (NUL keeps the regroup unambiguous, #1436);
/// `-I` skips binary noise (`-a` overrides).
std::span<const std::string_view> parse_flags(Engine engine) {
  switch (engine) {
    case Engine::Grep:
      return GREP_PARSE_FLAGS;
    case Engine::Rg:
      return RG_PARSE_FLAGS;
  }
  return GREP_PARSE_FLAGS;
}

namespace detail {

/// True if stdin is something the engine actually reads: a regular file, FIFO or socket --
/// ripgrep's own `is_readable_stdin` rule, and confirmed for both engines (`rg foo < file`
/// searches the file; `rg foo < /dev/null`, a character device, searches the cwd instead).
/// `!is_terminal()` is wider and wrongly matches that `/dev/null` case.
///
/// Rust clones fd 0 into an owned `File` and asks its `metadata()` for the file type; that is
/// one `fstat` of descriptor 0, so the `st_mode` is read directly and classified with the same
/// three predicates `FileTypeExt` uses.
bool stdin_is_readable() {
  struct stat st{};
  if (::fstat(STDIN_FILENO, &st) != 0) return false;
  return S_ISREG(st.st_mode) || S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode);
}

/// rg accepts the attached spellings `-A=1`/`-e=PAT` and strips the `=` itself; GNU grep does
/// not ("invalid context length argument"), so only rg's is unwrapped. Attached only: a
/// separate-token value is the user's own text, and `rg -e '=='` must search for `==`.
std::string_view unwrap_attached_value(Engine engine, std::string_view value) {
  switch (engine) {
    case Engine::Rg:
      return rtk::str::strip_prefix(value, '=').value_or(value);
    case Engine::Grep:
      return value;
  }
  return value;
}

/// Unique, descriptive tee slug for a file's overflow matches. `idx` disambiguates
/// files within one grep; the tee filename's epoch handles separate runs.
std::string grep_slug(size_t idx, std::string_view path) {
  std::string cleaned;
  for (char32_t c : rtk::str::chars(path)) {
    cleaned.push_back(rtk::str::is_ascii_alphanumeric(c) ? static_cast<char>(c) : '_');
  }
  const std::string_view tail =
      rtk::str::slice(cleaned, cleaned.size() - std::min(cleaned.size(), size_t{32}));
  return fmt::format("grep_{}_{}", idx, tail);
}

/// Format a file's matches as `path<sep>line<sep>content`. Tee blocks use the
/// real (un-compacted) `path` so recovered lines stay openable.
std::string match_block(std::string_view path,
                        const std::vector<std::tuple<size_t, bool, std::string>>& entries) {
  std::string s;
  for (const auto& entry : entries) {
    const size_t line_num = std::get<0>(entry);
    const bool is_match = std::get<1>(entry);
    const std::string& content = std::get<2>(entry);
    const char sep = is_match ? ':' : '-';
    s += fmt::format("{}{}{}{}{}\n", path, sep, line_num, sep, content);
  }
  return s;
}

/// Extracts `(patterns, paths, flags, has_format_flag, detected)` from the trailing args'
/// tokens, read with `engine`'s grammar ([`tokenize_search_args`]). `patterns` is the positional
/// pattern plus all `-e`/`--regexp` values (empty → error); `paths` is the remaining
/// positionals (empty → caller defaults to `["."]`); `flags` is everything else forwarded
/// verbatim; `has_format_flag`/`detected` ([`DetectedFlags`]) are computed from this same token
/// pass rather than a second scan over the reconstructed `flags` strings.
std::tuple<std::vector<std::string>, std::vector<std::string>, std::vector<std::string>, bool,
           DetectedFlags>
extract_pattern_path(std::span<const Token> tokens, Engine engine) {
  std::vector<std::string> e_patterns;
  bool patterns_from_file = false;
  std::vector<std::string> positionals;
  std::vector<std::string> flags;
  bool has_format_flag = false;
  // `None` until the user says either way; the last spelling wins, as both engines do.
  std::optional<bool> show_file_flag;
  std::optional<bool> show_line_flag;
  bool recursive = false;
  bool context = false;
  size_t i = 0;

  while (i < tokens.size()) {
    const Token& t = tokens[i];
    switch (t.kind) {
      case TokenKind::Long:
        if (t.is(REGEXP)) {
          if (std::optional<std::string_view> v = t.value(tokens)) {
            e_patterns.emplace_back(*v);
          }
        } else {
          if (t.is(FILE)) {
            patterns_from_file = true;
          }
          if (is_format_flag_token(engine, t)) {
            has_format_flag = true;
          }
          if (is_show_file_token(t)) {
            show_file_flag = true;
          }
          if (recursion_set_by(engine, t, tokens) == std::optional<bool>(true)) {
            recursive = true;
          }
          if (is_show_line_on_token(t)) {
            show_line_flag = true;
          }
          // Neither negation is forwarded: RTK forces `-nH` so it can parse the output,
          // and the user's `--no-filename`/`--no-line-number` would win as the later
          // flag, leaving nothing parseable and forcing a second run of the whole search.
          if (is_show_file_off_token(engine, t)) {
            show_file_flag = false;
            i += 1;
            continue;
          }
          if (is_show_line_off_token(engine, t)) {
            show_line_flag = false;
            i += 1;
            continue;
          }
          if (is_context_token(engine, t)) {
            context = true;
          }
          if (t.attached.has_value()) {
            flags.push_back(fmt::format("--{}={}", t.text, *t.attached));
          } else {
            flags.push_back(fmt::format("--{}", t.text));
            if (std::optional<std::string_view> v = t.value(tokens)) {
              flags.emplace_back(*v);
            }
          }
        }
        break;
      // A value consumed by a preceding flag is handled there instead.
      case TokenKind::Positional:
        if (t.is_free_positional()) {
          positionals.emplace_back(t.text);
        }
        break;
      case TokenKind::Short: {
        // A cluster's boolean prefix (e.g. "r" in "-rA") stays glued into one
        // flag string, matching how the user typed it; only the trailing
        // value-taking char (if any) and its value are their own tokens.
        const size_t source = t.source_index;
        const size_t start = i;
        while (i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Short &&
               tokens[i + 1].source_index == source) {
          i += 1;
        }
        const std::span<const Token> cluster = tokens.subspan(start, i - start + 1);
        bool any_format = false;
        for (const Token& c : cluster) {
          if (is_format_flag_token(engine, c)) any_format = true;
        }
        if (any_format) {
          has_format_flag = true;
        }
        // Letter by letter, so `-hH` and `-Hh` land where the engine lands them: the
        // later spelling wins.
        for (const Token& c : cluster) {
          if (is_show_file_token(c)) {
            show_file_flag = true;
          } else if (is_show_file_off_token(engine, c)) {
            show_file_flag = false;
          }
          if (is_show_line_on_token(c)) {
            show_line_flag = true;
          } else if (is_show_line_off_token(engine, c)) {
            show_line_flag = false;
          }
          if (recursion_set_by(engine, c, tokens) == std::optional<bool>(true)) {
            recursive = true;
          }
        }
        bool any_context = false;
        for (const Token& c : cluster) {
          if (is_context_token(engine, c)) any_context = true;
        }
        if (any_context) {
          context = true;
        }
        // `match cluster.split_last() { Some((last, rest)) if last.value_spec().is_some() =>
        // (rest, Some(last)), _ => (cluster, None) }`
        std::span<const Token> bool_chars = cluster;
        const Token* value_char = nullptr;
        if (!cluster.empty() && cluster.back().value_spec().has_value()) {
          bool_chars = cluster.first(cluster.size() - 1);
          value_char = &cluster.back();
        }

        // `-h` drops out of the cluster for the same reason as its long form: RTK
        // forces `-H` to parse the output and the user's later `-h` would win.
        std::string glued;
        for (const Token& c : bool_chars) {
          if (!is_show_file_off_token(engine, c) && !is_show_line_off_token(engine, c)) {
            glued.append(c.text);
          }
        }
        if (!glued.empty()) {
          flags.push_back(fmt::format("-{}", glued));
        }

        if (value_char != nullptr) {
          const Token& vt = *value_char;
          std::optional<std::string_view> value;
          if (vt.attached.has_value()) {
            value = unwrap_attached_value(engine, *vt.attached);
          } else {
            value = vt.value(tokens);
          }
          if (vt.is(REGEXP)) {
            if (value.has_value()) {
              e_patterns.emplace_back(*value);
            } else {
              flags.emplace_back("-e");
            }
          } else {
            if (vt.is(FILE)) {
              patterns_from_file = true;
            }
            flags.push_back(fmt::format("-{}", vt.text));
            if (value.has_value()) {
              flags.emplace_back(*value);
            }
          }
        }
        break;
      }
      // DashDash itself carries nothing to emit — the `--` boundary is handled by the
      // tokenizer (everything after it already comes back as Positional).
      case TokenKind::DashDash:
        break;
    }
    i += 1;
  }

  // `-e`/`--regexp` and `-f`/`--file` both supply the patterns, so every positional is a
  // path. Taking the first one as the pattern instead left `paths` empty, which made the
  // engine read stdin (a hang under an agent harness) or walk the cwd.
  std::vector<std::string> patterns;
  std::vector<std::string> paths;
  if (!e_patterns.empty() || patterns_from_file) {
    patterns = std::move(e_patterns);
    paths = std::move(positionals);
  } else {
    for (size_t k = 1; k < positionals.size(); k++) paths.push_back(positionals[k]);
    if (!positionals.empty()) patterns.push_back(positionals[0]);
  }

  DetectedFlags detected{show_file_flag, show_line_flag.value_or(false), recursive, context};

  return {std::move(patterns), std::move(paths), std::move(flags), has_format_flag, detected};
}

size_t unparsed_signal(std::string_view stdout_text) {
  size_t count = 0;
  for (std::string_view line : rtk::str::lines(stdout_text)) {
    const std::string_view trimmed = rtk::str::trim(line);
    if (!trimmed.empty() && trimmed != "--" && !parse_match_line(line).has_value()) {
      count += 1;
    }
  }
  return count;
}

bool is_unsupported_parse_flag_stderr(std::string_view stderr_text) {
  const std::string lower = rtk::str::to_ascii_lowercase(stderr_text);
  return rtk::str::contains(lower, "unrecognized option") ||
         rtk::str::contains(lower, "invalid option") ||
         rtk::str::contains(lower, "illegal option");
}

bool grep_supports_flags(const std::vector<std::string_view>& flags) {
  rtk::Command cmd = rtk::core::utils::resolved_command(bin(Engine::Grep));
  for (std::string_view f : flags) {
    rtk::core::utils::child_arg(cmd, f);
  }
  rtk::core::utils::child_args(cmd, {"-q", ""});
  rtk::Result<rtk::Output> out = cmd.stdin(rtk::Stdio::null()).output();
  if (out.is_err()) {
    return true;
  }
  rtk::Output output = std::move(out).value();
  if (output.status.code() == std::optional<int>(2)) {
    const std::string stderr_text = rtk::str::from_utf8_lossy(output.stderr_);
    if (is_unsupported_parse_flag_stderr(stderr_text)) {
      return false;
    }
  }
  return true;
}

/// Runs the agent's exact engine + flags for the grouping path, appending only the
/// parse aids (see `Engine::parse_flags`).
rtk::Result<rtk::core::stream::CaptureResult> engine_capture(
    Engine engine, const std::vector<std::string>& extra_args,
    const std::vector<std::string>& patterns, const std::vector<std::string>& paths) {
  rtk::Command cmd = engine_command(engine, extra_args, patterns, paths, false);
  return rtk::core::stream::exec_capture_stdin(cmd).context("search failed");
}

rtk::Command engine_command(Engine engine, const std::vector<std::string>& extra_args,
                            const std::vector<std::string>& patterns,
                            const std::vector<std::string>& paths, bool line_buffered) {
  rtk::Command cmd = rtk::core::utils::resolved_command(bin(engine));
  rtk::core::utils::child_args(cmd, parse_flags(engine));
  for (const auto& a : extra_args) {
    rtk::core::utils::child_arg(cmd, a);
  }
  if (line_buffered) {
    // The engine writes through a pipe, so flush each match immediately.
    rtk::core::utils::child_arg(cmd, "--line-buffered");
  }
  for (const auto& p : patterns) {
    rtk::core::utils::child_args(cmd, {"-e", p});
  }
  rtk::core::utils::child_arg(cmd, "--");
  rtk::core::utils::child_args(cmd, paths);
  return cmd;
}

std::optional<std::string> format_match_line(std::string_view line, bool show_file,
                                             bool show_line) {
  std::optional<std::tuple<std::string, size_t, bool, std::string_view>> parsed =
      parse_match_line(line);
  if (!parsed.has_value()) {
    return std::nullopt;
  }
  const std::string& file = std::get<0>(*parsed);
  const size_t line_num = std::get<1>(*parsed);
  const bool is_match = std::get<2>(*parsed);
  const std::string_view content = std::get<3>(*parsed);
  const char sep = is_match ? ':' : '-';
  std::string output;
  if (show_file) {
    output.append(file);
    output.push_back(sep);
  }
  if (show_line) {
    output.append(fmt::format("{}", line_num));
    output.push_back(sep);
  }
  output.append(content);
  output.push_back('\n');
  return output;
}

/// Emits each piped match as it arrives. Buffered search waits for EOF, so
/// `tail -f app.log | rtk grep ERROR` would otherwise show no matches.
SearchStreamFilter::SearchStreamFilter(bool show_file, bool show_line, size_t max_results,
                                       size_t shown, bool cap_reported)
    : show_file(show_file),
      show_line(show_line),
      max_results(max_results),
      shown(shown),
      cap_reported(cap_reported) {}

std::optional<std::string> SearchStreamFilter::feed_line(std::string_view line) {
  std::optional<std::string> output = format_match_line(line, show_file, show_line);
  if (!output.has_value()) {
    if (line == "--" && shown >= max_results) {
      return std::nullopt;
    }
    return fmt::format("{}\n", line);
  }

  if (shown >= max_results) {
    if (cap_reported) {
      return std::nullopt;
    }
    cap_reported = true;
    return fmt::format("[rtk] output capped at {} results\n", max_results);
  }

  shown += 1;
  return output;
}

std::string SearchStreamFilter::flush() { return std::string(); }

/// The default for "should the filename be shown", when the user asked for neither `-H` nor
/// `-h` (`DetectedFlags::show_file`): multiple paths, or a directory among them, or any
/// recursion, however many operands. BSD grep prefixes a lone file operand under `-r`, and GNU
/// grep 3.12 does not; RTK forces `-H` on the engine and cannot tell which grep it runs, so it
/// keeps the prefix, which is never wrong information.
bool wants_show_file(const std::vector<std::string>& paths, bool recursive) {
  if (recursive || paths.size() > 1) {
    return true;
  }
  for (const auto& p : paths) {
    if (rtk::Path(p).is_dir()) return true;
  }
  return false;
}

rtk::Result<int32_t> run_streaming_search(const rtk::core::tracking::TimedExecution& timer,
                                          Engine engine,
                                          const std::vector<std::string>& extra_args,
                                          const std::vector<std::string>& patterns,
                                          const std::vector<std::string>& paths,
                                          size_t max_results, std::string_view real_cmd,
                                          DetectedFlags detected_flags) {
  auto filter = std::make_unique<SearchStreamFilter>(
      detected_flags.show_file.value_or(wants_show_file(paths, detected_flags.recursive)),
      detected_flags.show_line, max_results, 0, false);
  rtk::Command cmd = engine_command(engine, extra_args, patterns, paths, true);
  rtk::core::stream::StreamResult result =
      RTK_TRY(rtk::core::stream::run_streaming(cmd, rtk::core::stream::StdinMode::Inherit(),
                                               rtk::core::stream::FilterMode::Streaming(
                                                   std::move(filter)))
                  .context("search failed"));

  timer.track(real_cmd, fmt::format("rtk {}", label(engine)), result.raw_stdout,
              result.filtered);
  return result.exit_code;
}

/// Runs the agent's command verbatim for forms RTK does not group: format/shape
/// flags and pattern-less modes (`--files`, `--type-list`).
///
/// One exception: a bare file list (`-l`/`-L`/`--files`, see [`is_bare_file_list`]) has its
/// shared directory prefix folded into a header when captured. The streaming form reads
/// stdin, where the only "file" is `(standard input)`, so it has nothing to fold.
rtk::Result<int32_t> passthrough(const rtk::core::tracking::TimedExecution& timer, Engine engine,
                                 const std::vector<std::string>& args, std::string_view real_cmd,
                                 bool stream_stdin, bool fold_file_list) {
  rtk::Command cmd = rtk::core::utils::resolved_command(bin(engine));
  if (stream_stdin && !rtk::io::stdout_is_terminal() &&
      (engine != Engine::Grep || grep_supports_flags({"--line-buffered"}))) {
    // Keep passthrough output live when stdout is piped.
    rtk::core::utils::child_arg(cmd, "--line-buffered");
  }
  for (const auto& a : args) {
    rtk::core::utils::child_arg(cmd, a);
  }

  if (stream_stdin) {
    const int32_t exit_code =
        RTK_TRY(rtk::core::stream::run_streaming(cmd, rtk::core::stream::StdinMode::Inherit(),
                                                 rtk::core::stream::FilterMode::Passthrough())
                    .context("search failed"))
            .exit_code;
    timer.track_passthrough(real_cmd, rtk::core::tracking::passthrough_label(real_cmd));
    return exit_code;
  }

  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture_stdin(cmd).context("search failed"));
  const std::string cleaned = rtk::core::utils::strip_ansi(result.stdout);
  std::optional<std::string> folded;
  if (fold_file_list) {
    std::optional<std::string> candidate = fold_path_prefix(cleaned);
    if (candidate.has_value() &&
        rtk::core::guard::never_worse(cleaned, *candidate) == *candidate) {
      folded = std::move(candidate);
    }
  }
  if (folded.has_value()) {
    rtk::io::print("{}", *folded);
  } else {
    rtk::io::print("{}", cleaned);
  }
  if (!result.stderr.empty()) {
    rtk::io::eprint("{}", result.stderr);
  }

  if (folded.has_value()) {
    // Real sizes, so the fold shows up in `rtk gain`.
    timer.track(real_cmd, fmt::format("rtk {}", label(engine)), cleaned, *folded);
  } else {
    // 0/0 keeps an unchanged passthrough from diluting the savings statistics.
    timer.track_passthrough(real_cmd, rtk::core::tracking::passthrough_label(real_cmd));
  }
  return result.exit_code;
}

/// Folds the directory prefix every line of a file list shares into a one-line header, then
/// emits each path's remaining tail in engine order:
///
/// ```text
/// /home/u/proj/src/ (3 files)
/// a/foo.rs
/// a/bar.rs
/// b/baz.rs
/// ```
///
/// Agents search from absolute roots, so `-l` output restates the same long prefix on every
/// line; that prefix is the whole redundancy of the list. The transform is lossless (each path
/// is `prefix + tail`) and needs no cap or tee. `nullopt` when there is nothing to fold: fewer
/// than two lines, a line that is not a plain path (empty, NUL-joined under `-Z`, carrying a
/// `\r` that `lines()` would drop, or an escape such as an rg `--hyperlink-format` OSC 8 link
/// that `strip_ansi` leaves in place), or no shared directory component. The prefix is cut on
/// whole components, never inside one, so `/a/foobar/x` and `/a/foobaz/y` share `/a/`, not
/// `/a/fooba`.
///
/// KNOWN LIMITATION: only `/` separates components, so Windows-style `\` paths never fold.
std::optional<std::string> fold_path_prefix(std::string_view raw) {
  // Checked on the raw text: `lines()` would already have dropped a `\r` before `\n`.
  if (rtk::str::contains(raw, '\0') || rtk::str::contains(raw, '\r') ||
      rtk::str::contains(raw, '\x1b')) {
    return std::nullopt;
  }
  const std::vector<std::string_view> paths = rtk::str::lines(raw);
  bool any_empty = false;
  for (std::string_view p : paths) {
    if (p.empty()) any_empty = true;
  }
  if (paths.size() < 2 || any_empty) {
    return std::nullopt;
  }

  // `fn dirs(path: &str) -> Vec<&str>`
  auto dirs = [](std::string_view path) -> std::vector<std::string_view> {
    const std::optional<std::pair<std::string_view, std::string_view>> split =
        rtk::str::rsplit_once(path, '/');
    if (!split.has_value()) return {};
    return rtk::str::split(split->first, '/');
  };

  const std::vector<std::string_view> first = dirs(paths[0]);
  size_t common = first.size();
  for (size_t index = 1; index < paths.size(); index++) {
    const std::vector<std::string_view> parts = dirs(paths[index]);
    size_t shared = 0;
    while (shared < common && shared < parts.size() && shared < first.size() &&
           parts[shared] == first[shared]) {
      shared += 1;
    }
    common = shared;
    if (common == 0) {
      return std::nullopt;
    }
  }

  // An absolute path splits to a leading empty component, so `/a/b` rejoins with its slash;
  // a bare `/` root is the one prefix that saves nothing.
  std::string prefix = fmt::format("{}/", rtk::str::join(
                                           std::span<const std::string_view>(first.data(), common),
                                           "/"));
  if (prefix.size() <= 1) {
    return std::nullopt;
  }

  std::string out = fmt::format("{} ({} files)\n", prefix, paths.size());
  for (std::string_view path : paths) {
    out.append(rtk::str::strip_prefix(path, std::string_view(prefix)).value_or(path));
    out.push_back('\n');
  }
  return out;
}

/// Parses a single rg/grep match or context line of the form `file\0line_number[:-]content`.
/// Requires `-0`/`--null` so the filename is NUL-separated -- NUL can't appear in file paths,
/// so this stays unambiguous even with `:` in the content or path. The `bool` is `true` for a
/// match line (`:` separator), `false` for context (`-`, from `-A`/`-B`/`-C`).
std::optional<std::tuple<std::string, size_t, bool, std::string_view>> parse_match_line(
    std::string_view line) {
  static const rtk::Regex& MATCH_LINE_RE = *[]() {
    static const rtk::Regex re(R"(^([^\x00]+)\x00(\d+)([:-])(.*)$)");
    return &re;
  }();

  std::optional<rtk::Captures> caps = MATCH_LINE_RE.captures(line);
  if (!caps.has_value()) {
    return std::nullopt;
  }
  std::optional<rtk::Match> file = caps->get(1);
  if (!file.has_value()) return std::nullopt;
  std::optional<rtk::Match> line_num_match = caps->get(2);
  if (!line_num_match.has_value()) return std::nullopt;
  std::optional<size_t> line_num = rtk::str::parse<size_t>(line_num_match->as_str());
  if (!line_num.has_value()) return std::nullopt;
  std::optional<rtk::Match> sep = caps->get(3);
  if (!sep.has_value()) return std::nullopt;
  std::optional<rtk::Match> content = caps->get(4);
  if (!content.has_value()) return std::nullopt;
  const bool is_match = sep->as_str() == ":";
  return std::make_tuple(std::string(file->as_str()), *line_num, is_match,
                         content->as_str());
}

/// True for `--version` and the engine's help flag before the boundary: those pass through to
/// the engine unfiltered. Past `--` they are the pattern, since `rtk grep -- --version`
/// searches *for* that string. `-h` is rg's `--help` and grep's `--no-filename`. `tokens` are
/// read with `engine`'s grammar ([`tokenize_search_args`]).
bool asks_for_help(Engine engine, std::span<const Token> tokens) {
  const Flag help_flags[] = {help(engine), VERSION};
  for (const Token& t : rtk::core::arg_tokenizer::before_dashdash(tokens)) {
    if (t.is_one_of(help_flags)) return true;
  }
  return false;
}

/// Minimal/shape forms the agent already chose (`-c`/`-l`/`--json`/...): a file list or
/// another shape flag, each as its own engine declares it ([`GREP_SHAPES`], [`RG_SHAPES`]).
/// The same letter can mean something unrelated to output shape on the other engine: `-L` is
/// grep's `--files-without-match` but rg's `--follow`, `-z` is grep's `--null-data` but rg's
/// `--search-zip`, and `-T` is grep's `--initial-tab` but rg's value-taking `--type-not`.
/// `token` is read with `engine`'s grammar ([`tokenize_search_args`]).
bool is_format_flag_token(Engine engine, const Token& token) {
  return token.is_one_of(file_lists(engine)) || token.is_one_of(shapes(engine));
}

/// True when the command's only shape flag is a file list -- `-l`/`--files-with-matches`,
/// `--files-without-match` (with grep's `-L`), or rg's `--files` -- so every stdout line is one
/// plain path and [`fold_path_prefix`] applies. Any other shape flag changes the line
/// (`-c` appends `:count`, `-Z`/`--null` joins with NUL, `--json` wraps it) or removes it
/// (`-q`), so the list is left verbatim.
bool tokens_are_bare_file_list(Engine engine, std::span<const Token> tokens) {
  bool file_list = false;
  for (const Token& t : tokens) {
    if (t.is_one_of(file_lists(engine))) {
      file_list = true;
    } else if (t.is_one_of(shapes(engine))) {
      return false;
    }
  }
  return file_list;
}

/// True for `-H`/`--with-filename`, an explicit request for the filename prefix (same meaning
/// for both engines).
bool is_show_file_token(const Token& token) { return token.is(WITH_FILENAME); }

/// Whether `token` sets grep's directory action, and if so whether that action is recursion:
/// `-r`/`--recursive` and `-R`/`--dereference-recursive` recurse, and `-d`/`--directories`
/// recurses for `recurse` and not for `read` or `skip`. grep keeps the last one: `-r -d read`
/// reads a directory operand as a file, and `-d read -r` walks it. grep also takes any prefix
/// that names one action alone, so `rec` is `recurse` and `re` is an error.
///
/// Recursion is not a filename request: it only makes the prefix the default, and an explicit
/// `-h` still wins whichever side of it the recursion flag is typed on (see [`wants_show_file`]
/// for when it counts). ripgrep has none of these spellings (`-r` is `--replace` and `-d` is
/// `--max-depth`, see [`RG_FLAGS`]), so an rg token never sets it. `token` is read with
/// `engine`'s grammar ([`tokenize_search_args`]).
std::optional<bool> recursion_set_by(Engine engine, const Token& token,
                                     std::span<const Token> tokens) {
  if (engine == Engine::Rg) {
    return std::nullopt;
  }
  const Flag* flag = token.flag();
  if (flag == nullptr) {
    return std::nullopt;
  }
  if (*flag == DEREFERENCE_RECURSIVE || *flag == RECURSIVE) {
    return true;
  }
  if (*flag == DIRECTORIES) {
    const std::string_view action = token.value(tokens).value_or(std::string_view());
    return action.size() >= std::string_view("rec").size() &&
           rtk::str::starts_with("recurse", action);
  }
  return std::nullopt;
}

/// True for `-n`/`--line-number` (identical meaning for both engines).
bool is_show_line_on_token(const Token& token) { return token.is(LINE_NUMBER); }

/// True for `--no-filename` and its short spelling, grep's `-h` and rg's `-I` (negates
/// [`is_show_file_token`]). RTK forces `-H` so it can parse the output, so the user's request
/// has to be honoured at display time instead -- leaving it in the engine command would defeat
/// RTK's own parse and force a second run. `token` is read with `engine`'s grammar
/// ([`tokenize_search_args`]).
bool is_show_file_off_token(Engine engine, const Token& token) {
  return token.is(no_filename(engine));
}

/// True for `-N`/`--no-line-number` (negates [`is_show_line_on_token`]). ripgrep-only: GNU grep
/// has neither spelling and exits 2 on both, so its grammar does not declare them and
/// recognising them there would swallow a flag the engine itself refuses. `token` is read with
/// `engine`'s grammar ([`tokenize_search_args`]).
bool is_show_line_off_token(Engine engine, const Token& token) {
  const Flag* flag = no_line_number(engine);
  return flag != nullptr && token.is(*flag);
}

/// True for a context-window flag: `-A`/`-B`/`-C`, their long forms, or -- grep only -- the
/// `-NUM` shorthand for `--context=NUM` (the tokenizer keeps that digit run as one `Short`
/// token). ripgrep has no `-NUM`; its `-0` is `--null`, so reading a digit as context there
/// changes the output shape for a flag that has nothing to do with context.
bool is_context_token(Engine engine, const Token& token) {
  const Flag* flag = token.flag();
  if (flag != nullptr &&
      (*flag == AFTER_CONTEXT || *flag == BEFORE_CONTEXT || *flag == CONTEXT)) {
    return true;
  }
  return token.kind == TokenKind::Short && engine == Engine::Grep &&
         rtk::core::arg_tokenizer::is_digit_run(token.text);
}

std::string clean_line(std::string_view line, size_t max_len, const rtk::Regex* context_re,
                       std::string_view pattern) {
  const std::string_view trimmed = rtk::str::trim(line);

  if (context_re != nullptr) {
    std::optional<rtk::Match> found = context_re->find(trimmed);
    if (found.has_value()) {
      const std::string_view matched = found->as_str();
      if (matched.size() <= max_len) {
        return std::string(matched);
      }
    }
  }

  if (trimmed.size() <= max_len) {
    return std::string(trimmed);
  }
  const std::string lower = rtk::str::to_lowercase(trimmed);
  const std::string pattern_lower = rtk::str::to_lowercase(pattern);

  std::optional<size_t> pos = rtk::str::find(lower, pattern_lower);
  if (pos.has_value()) {
    const size_t char_pos = rtk::str::char_count(rtk::str::slice(lower, 0, *pos));
    const std::vector<char32_t> chars = rtk::str::chars(trimmed);
    const size_t char_len = chars.size();

    size_t start = char_pos >= max_len / 3 ? char_pos - max_len / 3 : 0;
    size_t end = std::min(start + max_len, char_len);
    start = end == char_len ? (end >= max_len ? end - max_len : 0) : start;

    std::string slice_out;
    for (size_t k = start; k < end; k++) slice_out.append(rtk::str::from_char(chars[k]));
    if (start > 0 && end < char_len) {
      return fmt::format("...{}...", slice_out);
    }
    if (start > 0) {
      return fmt::format("...{}", slice_out);
    }
    return fmt::format("{}...", slice_out);
  }
  const std::string t = rtk::str::take_chars(trimmed, max_len - 3);
  return fmt::format("{}...", t);
}

std::string compact_path(std::string_view path) {
  if (path.size() <= 50) {
    return std::string(path);
  }

  const std::vector<std::string_view> parts = rtk::str::split(path, '/');
  if (parts.size() <= 3) {
    return std::string(path);
  }

  return fmt::format("{}/.../{}/{}", parts[0], parts[parts.size() - 2], parts[parts.size() - 1]);
}

}  // namespace detail

/// True when the command's only shape flag is a file list -- `-l`/`--files-with-matches`,
/// `--files-without-match` (with grep's `-L`), or rg's `--files` -- so every stdout line is one
/// plain path and [`detail::fold_path_prefix`] applies. Any other shape flag changes the line
/// (`-c` appends `:count`, `-Z`/`--null` joins with NUL, `--json` wraps it) or removes it
/// (`-q`), so the list is left verbatim.
bool is_bare_file_list(Engine engine, const std::vector<std::string>& args) {
  const std::vector<Token> tokens =
      detail::tokenize_search_args(std::span<const std::string>(args), engine);
  return detail::tokens_are_bare_file_list(engine, tokens);
}

rtk::Result<int32_t> run(Engine engine, size_t max_line_len, size_t max_results, bool context_only,
                         const std::vector<std::string>& args, uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  // Restored first: every check below classifies these args, and clap ate the boundary.
  const std::vector<std::string> restored = rtk::core::args_utils::restore_double_dash(args);
  const std::vector<std::string>& args_ref = restored;

  const std::vector<Token> tokens =
      detail::tokenize_search_args(std::span<const std::string>(args_ref), engine);
  const bool asks_for_help_ = detail::asks_for_help(engine, tokens);
  bool dangling_value_flag = false;
  for (const Token& t : tokens) {
    if (t.value_spec().has_value() && !t.value(tokens).has_value()) dangling_value_flag = true;
  }
  if (dangling_value_flag) {
    const std::string real_cmd =
        rtk::core::shell::with_args(bin(engine), rtk::core::shell::display_args(args_ref));
    return detail::passthrough(timer, engine, args_ref, real_cmd, false, false);
  }

  if (asks_for_help_) {
    rtk::Command cmd = rtk::core::utils::resolved_command(bin(engine));
    rtk::core::utils::child_args(cmd, args_ref);
    rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture_unguarded(cmd).context("search failed"));
    rtk::io::print("{}", result.stdout);
    if (!result.stderr.empty()) {
      rtk::io::eprint("{}", result.stderr);
    }
    return result.exit_code;
  }

  const std::string real_cmd =
      rtk::core::shell::with_args(label(engine), rtk::core::shell::display_args(args_ref));
  const std::string rtk_label = fmt::format("rtk {}", label(engine));

  auto [patterns, paths, extra_args, extra_args_has_format_flag, detected_flags] =
      detail::extract_pattern_path(tokens, engine);

  if (patterns.empty()) {
    // `rg --files` lists paths without a pattern; fold it like `-l`.
    const bool fold = detail::tokens_are_bare_file_list(engine, tokens);
    return detail::passthrough(timer, engine, args_ref, real_cmd, false, fold);
  }

  const std::string pattern_display =
      patterns.size() == 1 ? patterns[0] : rtk::str::join(patterns, "|");

  const std::string path_display = rtk::str::join(paths, " ");

  if (verbose > 0) {
    rtk::io::eprintln("grep: '{}' in {}", pattern_display, path_display);
  }

  bool sees_dash_path = false;
  for (const auto& path : paths) {
    if (path == "-") sees_dash_path = true;
  }
  const bool reads_piped_stdin = detail::stdin_is_readable() && (paths.empty() || sees_dash_path);

  // format/shape flags (-c/-l/-o/...): already-minimal native output, passthrough.
  if (extra_args_has_format_flag) {
    const bool fold = detail::tokens_are_bare_file_list(engine, tokens);
    return detail::passthrough(timer, engine, args_ref, real_cmd, reads_piped_stdin, fold);
  }

  if (reads_piped_stdin) {
    std::vector<std::string_view> parse_and_line_buffered;
    for (std::string_view f : parse_flags(engine)) parse_and_line_buffered.push_back(f);
    parse_and_line_buffered.push_back("--line-buffered");
    if (engine == Engine::Grep && !detail::grep_supports_flags(parse_and_line_buffered)) {
      return detail::passthrough(timer, engine, args_ref, real_cmd, true, false);
    }
    return detail::run_streaming_search(timer, engine, extra_args, patterns, paths, max_results,
                                        real_cmd, detected_flags);
  }

  rtk::core::stream::CaptureResult result =
      RTK_TRY(detail::engine_capture(engine, extra_args, patterns, paths));

  const int32_t exit_code = result.exit_code;
  const std::string raw_output = result.stdout;

  // Unparseable shape re-runs verbatim below (with its own stderr), so handle it
  // before surfacing this run's stderr (#2333).
  if (detail::unparsed_signal(raw_output) > 0) {
    return detail::passthrough(timer, engine, args_ref, real_cmd, false, false);
  }

  // BusyBox/non-GNU grep rejects RTK's injected parse aids (BusyBox: `--null`) with
  // exit 2 and no stdout; fall back to the agent's original command verbatim (#5192).
  if (engine == Engine::Grep && exit_code == 2 && rtk::str::trim(raw_output).empty() &&
      detail::is_unsupported_parse_flag_stderr(result.stderr)) {
    return detail::passthrough(timer, engine, args_ref, real_cmd, false, false);
  }

  if (!result.stderr.empty()) {
    rtk::io::eprint("{}", result.stderr);
  }

  if (rtk::str::trim(result.stdout).empty()) {
    timer.track(real_cmd, rtk_label, raw_output, "");
    return exit_code;
  }

  std::optional<rtk::Regex> context_re;
  if (context_only) {
    // `Regex::new(..).ok()`: an invalid pattern leaves no regex rather than panicking.
    rtk::Result<rtk::Regex> built = rtk::Regex::new_(
        fmt::format("(?i).{{0,20}}{}.*", rtk::regex_escape(pattern_display)));
    if (built.is_ok()) context_re = std::move(built).value();
  }

  std::unordered_map<std::string, std::vector<std::tuple<size_t, bool, std::string>>> by_file;
  for (std::string_view line : rtk::str::lines(raw_output)) {
    std::optional<std::tuple<std::string, size_t, bool, std::string_view>> parsed =
        detail::parse_match_line(line);
    if (!parsed.has_value()) {
      continue;
    }
    const std::string& file = std::get<0>(*parsed);
    const size_t line_num = std::get<1>(*parsed);
    const bool is_match = std::get<2>(*parsed);
    const std::string_view content = std::get<3>(*parsed);
    const std::string cleaned =
        detail::clean_line(content, max_line_len, context_re ? &*context_re : nullptr,
                           pattern_display);
    by_file[file].emplace_back(line_num, is_match, cleaned);
  }

  size_t total_matches = 0;
  for (const auto& [file, entries] : by_file) {
    for (const auto& entry : entries) {
      if (std::get<1>(entry)) total_matches += 1;
    }
  }

  // Mirror what the real command prints: the filename only when grep/rg would
  // show one (multiple files, a directory, any recursion, or -H), the
  // line number only with -n. We force -nH --null for robust parsing, then drop what the
  // engine itself would not have shown.
  // With no path given, rg walks the cwd, and there the filename is the only way to tell
  // matches apart -- real rg prints it even when a single file matched. grep with no path
  // reads stdin instead (whatever stdin is), where a filename would be `(standard input)`,
  // so the same reasoning does not carry over.
  const bool walks_cwd = engine == Engine::Rg && paths.empty();
  const bool show_file =
      detected_flags.show_file.value_or(by_file.size() > 1 || walks_cwd ||
                                        detail::wants_show_file(paths, detected_flags.recursive));
  const bool show_line = detected_flags.show_line;

  // Faithful baseline: exactly what the real command prints, full content.
  std::string plain;
  for (std::string_view line : rtk::str::lines(raw_output)) {
    std::optional<std::string> output = detail::format_match_line(line, show_file, show_line);
    if (!output.has_value()) {
      if (line == "--") {
        plain.append("--\n");
      }
      continue;
    }
    plain.append(*output);
  }

  const bool has_context = detected_flags.context;

  const size_t per_file = rtk::core::config::limits().grep_max_per_file;
  std::vector<std::pair<const std::string*, const std::vector<std::tuple<size_t, bool, std::string>>*>>
      files;
  for (const auto& entry : by_file) files.emplace_back(&entry.first, &entry.second);
  std::sort(files.begin(), files.end(),
            [](const auto& a, const auto& b) { return *a.first < *b.first; });

  std::string body;
  size_t shown = 0;
  size_t skipped_files = 0;
  std::string skipped_block;
  for (size_t idx = 0; idx < files.size(); idx++) {
    const std::string& file = *files[idx].first;
    const std::vector<std::tuple<size_t, bool, std::string>>& entries = *files[idx].second;
    if (shown >= max_results) {
      skipped_files += 1;
      skipped_block.append(detail::match_block(file, entries));
      continue;
    }

    const std::string file_display = detail::compact_path(file);
    size_t file_shown = 0;
    size_t prev_line = 0;
    const size_t take = std::min(per_file, entries.size());
    for (size_t k = 0; k < take; k++) {
      const size_t line_num = std::get<0>(entries[k]);
      const bool is_match = std::get<1>(entries[k]);
      const std::string& content = std::get<2>(entries[k]);
      if (shown >= max_results) {
        break;
      }
      if (has_context && prev_line > 0 && line_num > prev_line + 1) {
        body.append("--\n");
      }
      prev_line = line_num;
      const char sep = is_match ? ':' : '-';
      if (show_file) {
        body.append(file_display);
        body.push_back(sep);
      }
      if (show_line) {
        body.append(fmt::format("{}", line_num));
        body.push_back(sep);
      }
      body.append(content);
      body.push_back('\n');
      shown += 1;
      file_shown += 1;
    }

    const size_t remaining = entries.size() - file_shown;
    if (remaining == 0) {
      continue;
    }
    // Tee the file's full matches (real path) so the tail hint recovers them
    // openably, skipping the lines already shown.
    const std::string full_block = detail::match_block(file, entries);
    std::optional<std::string> hint =
        rtk::core::tee::force_tee_tail_hint(full_block, detail::grep_slug(idx, file),
                                            file_shown + 1);
    if (hint.has_value()) {
      body.append(fmt::format("  +{} more in {} {}\n", remaining, file_display, *hint));
    } else {
      body.append(fmt::format("  +{} more in {}\n", remaining, file_display));
    }
  }

  if (skipped_files > 0) {
    std::optional<std::string> hint =
        rtk::core::tee::force_tee_tail_hint(skipped_block, "grep_skipped", 1);
    const std::string hint_suffix =
        hint.has_value() ? fmt::format(" {}", *hint) : std::string();
    body.append(fmt::format("+{} more files{}\n", skipped_files, hint_suffix));
  }

  // Switch to the grouped form only when capping actually shrank the output;
  // otherwise emit the faithful baseline, so RTK never exceeds the real command.
  const bool capped = shown < total_matches || skipped_files > 0;
  const std::string rtk_output =
      capped ? fmt::format("{} matches in {} files:\n\n{}", total_matches, by_file.size(), body)
             : body;

  const std::string output = capped && rtk_output.size() < plain.size() ? rtk_output : plain;

  rtk::io::print("{}", output);
  timer.track(real_cmd, rtk_label, raw_output, output);

  return exit_code;
}

}  // namespace rtk::cmds::system::search
