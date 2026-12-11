// Filters git output — log, status, diff, and more — keeping just the essential info.
//
// Translated from `src/cmds/git/git_cmd.rs`, production half (lines 1-5017). The file's
// `#[cfg(test)] mod tests` starts at 5018 and is ported to `cpp/test/cmds/git/git_cmd_test.cpp`
// and `git_cmd_2_test.cpp`; the three `#[cfg(test)]` helpers above it (`real_flag_args`,
// `requests_raw_log_output`, `parse_user_limit`) belong to the production file and are here,
// guarded by `RTK_TEST`.

#include "cmds/git/git_cmd.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "compat/io.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/args_utils.hpp"
#include "core/guard.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"
#include "core/utils.hpp"

namespace rtk::cmds::git::git_cmd {

namespace {

namespace arg = rtk::core::arg_tokenizer;

}  // namespace

std::string_view GitCommand::git_name() const {
  switch (tag_) {
    case Tag::Diff:
      return "diff";
    case Tag::Log:
      return "log";
    case Tag::Status:
      return "status";
    case Tag::Show:
      return "show";
    case Tag::Add:
      return "add";
    case Tag::Commit:
      return "commit";
    case Tag::Checkout:
      return "checkout";
    case Tag::Push:
      return "push";
    case Tag::Pull:
      return "pull";
    case Tag::Branch:
      return "branch";
    case Tag::Fetch:
      return "fetch";
    case Tag::Stash:
      return "stash";
    case Tag::Worktree:
      return "worktree";
    case Tag::LsTree:
      return "ls-tree";
  }
  return "";
}

namespace detail {

namespace {

using rtk::str::sv;

// ── private constants ────────────────────────────────────────────────────────

/// An argument that could name a blob object: the shortest object-name abbreviation git
/// resolves (its `MINIMUM_ABBREV`).
constexpr size_t MIN_ABBREV_LEN = 4;
/// The lowest exit code with which git reports that it refused a command rather than ran it:
/// 128 is a fatal error, 129 a usage error, and 128 + n a death by signal.
constexpr int32_t REFUSAL_EXIT_CODE = 128;
/// The two lengths `%H` can print, one per object format git has.
constexpr size_t SHA1_NAME_LEN = 40;
/// Opens every commit of that format when RTK asks for one commit past its limit, in git's
/// spelling: the control character, the commit's `%m` mark, its full object name and a space.
constexpr std::string_view LOG_ENTRY_START_SPEC = "%x01%m%H ";
/// The limit the filtered path allows a user-chosen format, which is counted in lines.
constexpr size_t COMPACT_LOG_LIMIT = 50;
/// RTK's default `git log` limit, applied whenever the user names none.
constexpr size_t DEFAULT_LOG_LIMIT = 10;
/// The git config key behind `log.showSignature`, lower-cased.
constexpr std::string_view SIGNATURE_KEY = "log.showsignature";
/// What ends a record of git's output: `-z` swaps the newline for a NUL.
constexpr char32_t RECORD_ENDS[2] = {U'\n', U'\0'};
/// The characters `--graph` draws ahead of a line.
constexpr char32_t GRAPH_RAILS[12] = {U' ', U'|', U'*',  U'o', U'\\', U'/',
                                      U'_', U'-', U'.',  U'<', U'>',  U'='};
/// The marks git can put ahead of a commit it prints without `--graph` or `--boundary`.
constexpr char32_t REVISION_MARKS[5] = {U'<', U'>', U'=', U'+', U'^'};
/// The pretty formats git builds in.
constexpr std::string_view BUILTIN_LOG_FORMATS[9] = {
    "oneline", "short", "medium", "full", "fuller", "reference", "email", "mboxrd", "raw",
};
/// The flags that print lines of their own beside a commit's one-line format.
constexpr Flag LINES_BESIDE_A_COMMIT[] = {
    CUMULATIVE, DD,           DIRSTAT,   DIRSTAT_BY_FILE,      LINE_LOG,
    NOTES,      SHOW_NOTES,   SHOW_NOTES_BY_DEFAULT,           STANDARD_NOTES,
    STAT_COUNT, STAT_GRAPH_WIDTH,        STAT_NAME_WIDTH,      STAT_WIDTH,
    NUL_TERMINATED,
};
/// The headers of the file-change blocks — everything relevant to state appears above these in
/// git's output, so they double as a terminator.
constexpr std::string_view STATUS_STOPPERS[] = {
    "Changes to be committed:",
    "Changes not staged for commit:",
    "Untracked files:",
    "Unmerged paths:",
    "no changes added to commit",
    "nothing to commit",
    "nothing added to commit",
};
/// The `git status` state indicators a rebase prints.
constexpr std::string_view REBASE_INDICATORS[] = {
    "rebase in progress",
    "You are currently rebasing",
    "You are currently editing",
    "You are currently splitting",
    "Last command done",
    "Next command to do",
    "No commands remaining",
};
/// The most `GIT_CONFIG_KEY_<n>` variables looked at.
constexpr size_t ENV_KEYS = 256;
/// `git branch`'s remote list cap, as `format!("  remote-only ({}):", ..)` prints it.
constexpr size_t MAX_REMOTE_BRANCHES = rtk::core::truncate::CAP_WARNINGS;

/// `split_inclusive` on any of `ends` (Rust: `split_inclusive(['\n', '\0'])`), which no single
/// `char32_t` overload of `rtk::str::split_inclusive` covers.
inline std::vector<std::string_view> split_inclusive_any(std::string_view s, char32_t a,
                                                         char32_t b) {
  std::vector<std::string_view> out;
  size_t start = 0;
  for (size_t i = 0; i < s.size();) {
    const std::pair<char32_t, size_t> decoded = rtk::str::decode_at(s, i);
    i += decoded.second;
    if (decoded.first == a || decoded.first == b) {
      out.push_back(rtk::str::slice(s, start, i));
      start = i;
    }
  }
  if (start < s.size()) out.push_back(rtk::str::slice(s, start));
  return out;
}

/// True when `c` is one of `set`.
template <size_t N>
bool in(const char32_t (&set)[N], char32_t c) {
  for (size_t i = 0; i < N; i++) {
    if (set[i] == c) return true;
  }
  return false;
}

/// `str::contains(&[char; N], c)` over a `char` slice: whether `record` holds any of `needles`.
template <size_t N>
bool contains_any(std::string_view record, const std::string_view (&needles)[N]) {
  for (size_t i = 0; i < N; i++) {
    if (rtk::str::contains(record, needles[i])) return true;
  }
  return false;
}

}  // namespace

// Declared ahead of their definitions: Rust's item order lets a later item be called from an
// earlier one, C++ does not keep that order. These are private in Rust and are not in the
// header, which carries only what the test module reaches.

bool has_limit_flag(const TokenList& tokens);
bool bounds_the_walk(const TokenList& tokens);
bool wants_graph(const TokenList& tokens);
size_t user_skip(const TokenList& tokens);
bool redirects_output(const TokenList& tokens);
std::optional<bool> walk_exceeds_limit(const std::vector<std::string>& global_args,
                                       const std::vector<std::string>& args,
                                       const TokenList& tokens, size_t limit);
bool selects_by_diff(const TokenList& tokens);
std::vector<std::string> log_probe_args(const std::vector<std::string>& args,
                                        const TokenList& tokens);
bool diffs_merge_commits(const Token& token, const TokenList& tokens);
bool probe_prints_a_patch(const Token& token, const TokenList& tokens, bool keep_merge_diffs);
bool has_trailing_pathspec(const std::vector<std::string>& args);
bool probe_is_blob(const std::vector<std::string>& global_args, std::string_view arg);
rtk::Result<int32_t> emit_raw_bytes_passthrough(
    std::string_view bytes, std::string_view label, std::string_view rtk_label,
    const rtk::core::tracking::TimedExecution& timer, int32_t exit_code);
std::string unescape_path(std::string_view quoted);
std::string unquote_path(std::string_view raw);
std::optional<std::string> same_path_twice(std::string_view rest);
size_t hex_prefix_len(std::string_view s);
std::optional<Opening> opening_in(std::string_view record, bool graph);
std::string without_openings(std::string_view window, bool graph);
LogWindow entries_window(std::string_view stdout_, size_t limit, bool graph);
bool prints_one_line_per_commit(const TokenList& tokens);
bool is_oneline_entry(std::string_view line);
std::optional<LogWindow> oneline_window(std::string_view stdout_, size_t limit);
const Token* chosen_log_format(const TokenList& tokens);
bool newline_closes_each_commit(const TokenList& tokens);
std::optional<size_t> at_most_commits(std::string_view stdout_, const TokenList& tokens);
bool format_certainly_prints(const TokenList& tokens);
std::vector<std::string> format_user_log_lines(std::string_view output, size_t width);
std::string format_status_inner(std::string_view porcelain, const std::string* detached);
std::string_view status_summary(GitStatusState state);
std::optional<GitStatusState> detect_status_state(std::string_view line);
std::optional<std::string> extract_state_header(std::string_view raw);
std::optional<std::string> extract_detached_head(std::string_view raw);
std::string filter_status_with_args(std::string_view output);
std::string filter_branch_output(std::string_view output);
std::vector<std::string> filter_status_hints(std::string_view output);
std::string format_checkout_output(const std::vector<std::string>& args, std::string_view raw,
                                   int32_t exit_code);
std::string format_checkout_success(const std::vector<std::string>& args, std::string_view raw);
std::optional<size_t> checkout_restored_count(const TokenList& tokens);
std::optional<std::string_view> checkout_new_branch_arg(const TokenList& tokens);
std::optional<std::string_view> checkout_reset_branch_arg(const TokenList& tokens);
std::optional<std::string_view> checkout_branch_arg(const TokenList& tokens);
std::optional<std::string_view> quoted_suffix(std::string_view line, std::string_view prefix);
std::string_view pluralize(size_t count, std::string_view singular, std::string_view plural);
std::string filter_checkout_failure(std::string_view raw);
std::string format_stash_message(std::optional<std::string_view> subcommand,
                                 const rtk::core::stream::CaptureResult& result);
std::string filter_stash_list(std::string_view output);
std::string compact_stash_stat(std::string_view raw);
std::string compress_stat_summary(std::string_view summary);
std::pair<std::vector<std::string>, std::string> parse_stash_stat(std::string_view stat);
std::optional<std::string> diffstat_row(std::string_view line);
std::optional<std::string> fold_ls_tree_paths(std::string_view listing);
std::optional<std::string> render_ls_tree(const std::vector<std::string>& args,
                                          std::string_view stdout_, bool success);
std::vector<std::string> shown_user_log_lines(const std::vector<std::string>& lines, size_t limit,
                                              bool user_set_limit);
size_t log_line_width(bool user_set_limit);
std::string truncate_line(std::string_view line, size_t width);
bool log_wants_raw_shape(const Token& token, const TokenList& tokens);
bool show_wants_raw_shape(const Token& token, const TokenList& tokens);
bool diff_wants_raw_shape(const TokenList& tokens);
bool is_numeric_count(const Token& token);
std::optional<size_t> parse_limit_from_tokens(const TokenList& tokens);
bool real_flag_args_defined();

// The command handlers, each reached from `run` only.
rtk::Result<int32_t> run_diff(const std::vector<std::string>& args,
                              std::optional<size_t> max_lines, uint8_t verbose,
                              const std::vector<std::string>& global_args);
rtk::Result<int32_t> run_log(const std::vector<std::string>& args,
                             std::optional<size_t> max_lines, uint8_t verbose,
                             const std::vector<std::string>& global_args);
rtk::Result<int32_t> run_show(const std::vector<std::string>& args,
                              std::optional<size_t> max_lines, uint8_t verbose,
                              const std::vector<std::string>& global_args);
rtk::Result<int32_t> run_add(const std::vector<std::string>& args, uint8_t verbose,
                             const std::vector<std::string>& global_args);
rtk::Result<int32_t> run_commit(const std::vector<std::string>& args, uint8_t verbose,
                                const std::vector<std::string>& global_args);
rtk::Result<int32_t> run_checkout(const std::vector<std::string>& args, uint8_t verbose,
                                  const std::vector<std::string>& global_args);
rtk::Result<int32_t> run_push(const std::vector<std::string>& args, uint8_t verbose,
                              const std::vector<std::string>& global_args);
rtk::Result<int32_t> run_pull(const std::vector<std::string>& args, uint8_t verbose,
                              const std::vector<std::string>& global_args);
rtk::Result<int32_t> run_branch(const std::vector<std::string>& args, uint8_t verbose,
                                const std::vector<std::string>& global_args);
rtk::Result<int32_t> run_fetch(const std::vector<std::string>& args, uint8_t verbose,
                               const std::vector<std::string>& global_args);
rtk::Result<int32_t> run_ls_tree(const std::vector<std::string>& args, uint8_t verbose,
                                 const std::vector<std::string>& global_args);
rtk::Result<int32_t> run_worktree_impl(const std::vector<std::string>& args, uint8_t verbose,
                                       const std::vector<std::string>& global_args);


/// True when the args hold a `-h` flag, alone or in a cluster, which git answers with its usage
/// instead of the walk. A `-h` that is a flag's value (`--grep -h`) or a pathspec (`-- -h`) is
/// not a flag token and runs the walk like any other.
bool asks_for_usage(const TokenList& tokens) {
  for (const Token& t : tokens) {
    if (t.kind == TokenKind::Short && t.text == "h") return true;
  }
  return false;
}

TokenList tokenize_log_args(const std::vector<std::string>& args) {
  return arg::tokenize_grammar(args, LOG_GRAMMAR);
}

TokenList tokenize_diff_args(const std::vector<std::string>& args) {
  return arg::tokenize_grammar(args, DIFF_GRAMMAR);
}

std::vector<std::string> help_passthrough_argv(const GitCommand& cmd,
                                               const std::vector<std::string>& args,
                                               const std::vector<std::string>& global_args) {
  std::vector<std::string> forwarded(global_args.begin(), global_args.end());
  forwarded.emplace_back(cmd.git_name());
  if (cmd.tag() == GitCommand::Tag::Stash && cmd.subcommand()) {
    forwarded.push_back(*cmd.subcommand());
  }
  forwarded.insert(forwarded.end(), args.begin(), args.end());
  return forwarded;
}

rtk::Command git_cmd(const std::vector<std::string>& global_args) {
  rtk::Command cmd = rtk::core::utils::resolved_command("git");
  for (const std::string& a : global_args) {
    cmd.arg(a);
  }
  return cmd;
}

rtk::Command git_cmd_c_locale(const std::vector<std::string>& global_args) {
  rtk::Command cmd = git_cmd(global_args);
  cmd.env("LC_ALL", "C");
  return cmd;
}

bool uses_compact_status_path(const std::vector<std::string>& args) {
  const std::vector<Token> tokens = arg::tokenize_grammar(args, STATUS_GRAMMAR);

  if (tokens.empty()) {
    return true;
  }

  bool saw_branch = false;
  bool saw_flag = false;
  for (const Token& token : tokens) {
    const Flag* flag = token.flag();
    if (token.kind == TokenKind::DashDash) {
      // A `--` with no pathspec after it selects nothing, so `git status -sb --` is
      // `git status -sb`, and a lone `--` is plain `git status`.
      continue;
    }
    if (flag != nullptr && flag->same_declaration(SHOW_BRANCH)) {
      saw_branch = true;
      saw_flag = true;
    } else if (flag != nullptr && flag->same_declaration(SHORT_FORMAT)) {
      saw_flag = true;
    } else {
      return false;
    }
  }

  return saw_branch || !saw_flag;
}

rtk::Command build_status_command(const std::vector<std::string>& args,
                                  const std::vector<std::string>& global_args) {
  rtk::Command cmd = git_cmd(global_args);
  cmd.arg("status");
  if (uses_compact_status_path(args)) {
    cmd.args({"--porcelain", "-b"});
  } else {
    cmd.args(args);
  }
  return cmd;
}

/// Splits a restored `stash` region back into subcommand and remainder, the way clap did
/// before the `--` came back: a leading token that is neither a flag nor the boundary.
std::pair<std::optional<std::string>, std::vector<std::string>> split_stash_region(
    const std::vector<std::string>& region) {
  const std::vector<Token> tokens = arg::tokenize(region);
  if (!tokens.empty() && tokens.front().kind == TokenKind::Positional) {
    return {std::optional<std::string>(region[0]),
            std::vector<std::string>(region.begin() + 1, region.end())};
  }
  return {std::nullopt, region};
}

// ── git diff / git show payload predicates ──────────────────────────────────

/// Whether `git diff`'s arguments ask for no body at all: `-s`/`--no-patch` and `--quiet` leave
/// nothing to compact, and RTK's own `--stat` header would answer a question the user did not
/// ask. On `git show` the suppressors ask for the commit summary, which is exactly what the
/// compact form prints ([`body_is_suppressed`]), so this is not part of
/// [`diff_wants_raw_shape`].
bool suppresses_diff_body(const TokenList& tokens) {
  for (const Token& t : tokens) {
    const Flag* flag = t.flag();
    if (flag != nullptr && (flag->same_declaration(NO_PATCH) || flag->same_declaration(DIFF_QUIET))) return true;
  }
  return false;
}

/// Whether `git show`'s body ends up suppressed once git's own arbitration is applied (git
/// 2.53): `-s`/`--no-patch` and a patch request resolve by last flag wins, and `-q`/`--quiet`
/// suppresses only when no patch request is present.
bool body_is_suppressed(const TokenList& tokens) {
  // `-s`/`--no-patch` and a patch request resolve by last flag wins: `git show -s -p` prints
  // the diff, `git show -p -s` does not (git 2.53).
  bool suppressed = false;
  for (const Token& token : tokens) {
    const Flag* flag = token.flag();
    if (flag != nullptr && flag->same_declaration(NO_PATCH)) {
      suppressed = true;
    } else if (requests_patch_output(token)) {
      suppressed = false;
    }
  }
  // `-q`/`--quiet` does not play that game. In `show` it loses to a patch request from either
  // side -- `-q -p` and `-p -q` both print the diff -- and only suppresses when nothing else
  // asked for output.
  bool quiet = false;
  bool patch_requested = false;
  for (const Token& t : tokens) {
    if (t.is(LOG_QUIET)) quiet = true;
    if (requests_patch_output(t)) patch_requested = true;
  }
  return suppressed || (quiet && !patch_requested);
}

/// True for a token asking git for patch output: `-p`/`-u`/`--patch`, and the context-width
/// flags that imply a patch (`-U3`, `--unified=3`, `-W`/`--function-context`).
bool requests_patch_output(const Token& token) {
  return token.is_one_of(PATCH_REQUESTS);
}

/// `args` with any `--oneline` removed, by the token's own `source_index` so a pathspec of that
/// name past `--` is left alone.
std::vector<std::string> args_without_oneline(const std::vector<std::string>& args,
                                              const TokenList& tokens) {
  std::vector<size_t> dropped;
  for (const Token& t : tokens) {
    if (t.is(ONELINE)) dropped.push_back(t.source_index);
  }
  if (dropped.empty()) {
    return args;
  }
  std::vector<std::string> out;
  out.reserve(args.size());
  for (size_t index = 0; index < args.size(); index++) {
    if (std::find(dropped.begin(), dropped.end(), index) == dropped.end()) {
      out.push_back(args[index]);
    }
  }
  return out;
}

/// `args` with every flag `drop` selects removed. Rebuilt per token rather than per arg:
/// every short flag in a `-xyz` cluster shares one `source_index`, so dropping the whole arg
/// would take its siblings with it -- `-pl 100` lost the `-l` and left `100` behind as a
/// bogus revision.
std::vector<std::string> args_without_flags(
    const std::vector<std::string>& args, const TokenList& tokens,
    const std::function<bool(const Token&)>& drop) {
  std::vector<std::string> out;
  out.reserve(args.size());
  for (size_t index = 0; index < args.size(); index++) {
    std::vector<const Token*> owned;
    for (const Token& t : tokens) {
      if (t.source_index == index && t.kind != TokenKind::Positional) owned.push_back(&t);
    }
    bool any_dropped = false;
    for (const Token* t : owned) {
      if (drop(*t)) any_dropped = true;
    }
    if (owned.empty() || !any_dropped) {
      out.push_back(args[index]);
      continue;
    }
    // A cluster keeps whatever letters were not dropped, with their attached value.
    std::vector<const Token*> kept;
    for (const Token* t : owned) {
      if (t->kind == TokenKind::Short && !drop(*t)) kept.push_back(t);
    }
    if (kept.empty()) {
      continue;
    }
    std::string rebuilt = "-";
    for (const Token* token : kept) {
      rebuilt.append(token->text);
    }
    if (const std::optional<std::string_view> attached = kept.back()->attached) {
      rebuilt.append(*attached);
    }
    out.push_back(rebuilt);
  }
  return out;
}

/// `args` with the patch-shape flags removed, so a stat-only header cannot be outranked by
/// them wherever git would have read them.
std::vector<std::string> args_without_patch_shape(const std::vector<std::string>& args,
                                                  const TokenList& tokens) {
  return args_without_flags(args, tokens,
                            [](const Token& token) { return requests_patch_output(token); });
}

/// True when the user asked `git show` for a commit format of their own, which RTK cannot
/// compact around -- its own `--pretty=format:` would be overridden by theirs.
bool show_wants_format(const TokenList& tokens) {
  for (const Token& t : tokens) {
    const Flag* flag = t.flag();
    if (flag != nullptr && (flag->same_declaration(FORMAT) || flag->same_declaration(PRETTY))) return true;
  }
  return false;
}

/// Whether these args make git emit a word diff rather than a line diff.
bool emits_word_diff(const TokenList& tokens) {
  bool word_diff = false;
  for (const Token& token : tokens) {
    const Flag* flag = token.flag();
    if (flag != nullptr && (flag->same_declaration(COLOR_WORDS) || flag->same_declaration(WORD_DIFF_REGEX))) {
      // `--color-words[=<regex>]` takes a regex rather than a mode, so there is no `none`
      // to honour on that spelling.
      word_diff = true;
    } else if (flag != nullptr && flag->same_declaration(WORD_DIFF)) {
      word_diff = token.attached != std::optional<std::string_view>("none");
    }
  }
  return word_diff;
}

/// An argument that could name a blob object: `<rev>:<path>`, a bare object ID (full SHA-1 /
/// SHA-256, or any abbreviation git accepts), or a peel that can land on a blob
/// (`<rev>^{blob}`, `<rev>^{object}`, `<rev>^{}`).
bool is_blob_show_arg(std::string_view arg) {
  if (rtk::str::starts_with(arg, '-')) {
    return false;
  }

  // Peels that can resolve to a blob: `^{blob}` explicitly, `^{object}` (any object,
  // unpeeled) and `^{}` (a tag peeled to whatever it points at).
  if (rtk::str::ends_with(arg, "^{blob}") || rtk::str::ends_with(arg, "^{object}") ||
      rtk::str::ends_with(arg, "^{}")) {
    return true;
  }

  // Bare hex object ID: full SHA-1/SHA-256 or an abbreviation down to git's minimum of
  // 4 hex digits (`MINIMUM_ABBREV`).
  if (arg.size() >= MIN_ABBREV_LEN && arg.size() <= SHA256_NAME_LEN) {
    bool hex = true;
    for (const char b : arg) {
      if (!rtk::str::is_ascii_hexdigit(static_cast<unsigned char>(b))) hex = false;
    }
    if (hex) return true;
  }

  // Detect `rev:path` style arguments while ignoring flags like `--pretty=format:...`.
  // `:/text` is a commit-message search, not a blob. Magic pathspecs (`:(exclude)…`,
  // `:(top)…`, `:!…`, and `:^…`) also start with `:` but are NOT blobs.
  if (rtk::str::starts_with(arg, ":/") || rtk::str::starts_with(arg, ":(") ||
      rtk::str::starts_with(arg, ":!") || rtk::str::starts_with(arg, ":^")) {
    return false;
  }
  if (!rtk::str::contains(arg, ':')) return false;
  // A colons-only token (`:`, `::`) is never a blob object.
  for (const char32_t c : rtk::str::chars(arg)) {
    if (c != U':') return true;
  }
  return false;
}

/// The positional (non-option) arguments of a `git show` — its objects.
std::vector<const std::string*> show_positionals(const std::vector<std::string>& args,
                                                 const TokenList& tokens) {
  std::vector<const std::string*> out;
  for (const Token& t : arg::before_dashdash(tokens)) {
    if (!t.is_free_positional()) continue;
    if (t.source_index < args.size()) out.push_back(&args[t.source_index]);
  }
  return out;
}

/// The `git show` positionals that could name a blob object — the windowing candidates.
std::vector<const std::string*> blob_candidates(const std::vector<std::string>& args,
                                                const TokenList& tokens) {
  std::vector<const std::string*> out;
  for (const std::string* a : show_positionals(args, tokens)) {
    if (is_blob_show_arg(*a)) out.push_back(a);
  }
  return out;
}

/// Whether a `git show` invocation carries a content-transforming flag
/// ([`CONTENT_TRANSFORMS`]) that rewrites a blob's bytes.
bool has_content_transform_flag(const TokenList& tokens) {
  for (const Token& t : arg::before_dashdash(tokens)) {
    if (t.is_one_of(CONTENT_TRANSFORMS)) return true;
  }
  return false;
}

/// Whether a `-- <pathspec>` with at least one path after it is present.
bool has_trailing_pathspec(const std::vector<std::string>& args) {
  std::optional<size_t> sep;
  for (size_t i = 0; i < args.size(); i++) {
    if (args[i] == "--") {
      sep = i;
      break;
    }
  }
  return sep.has_value() && args.size() > *sep + 1;
}

/// Classify a `git show` invocation. Blob detection wins over --stat/--format because git
/// accepts and silently ignores those flags when the argument resolves to a blob.
ShowRoute show_route(const std::vector<std::string>& args, const TokenList& tokens) {
  if (!blob_candidates(args, tokens).empty()) {
    return ShowRoute::Blob;
  }
  return commit_or_stat_route(tokens);
}

/// Classify a `git show` that is NOT a blob dump: `--stat`/`--format`/word-diff summary
/// passthrough vs. a compacted commit-diff.
ShowRoute commit_or_stat_route(const TokenList& tokens) {
  bool raw_shape = false;
  for (const Token& t : tokens) {
    if (show_wants_raw_shape(t, tokens)) raw_shape = true;
  }
  if (raw_shape || show_wants_format(tokens) || emits_word_diff(tokens)) {
    return ShowRoute::StatOrFormat;
  }
  return ShowRoute::CommitDiff;
}

/// Decide how to window a `git show <rev>:<path>` blob. `Some((head, remaining_lines,
/// tail_offset))` when the blob should be truncated, or `None` to pass it through unchanged.
std::optional<std::tuple<std::string_view, size_t, size_t>> blob_truncation(std::string_view raw,
                                                                           Budget budget) {
  const size_t limit = budget.value;
  // A defensive binary guard: `run_show` only calls this on valid UTF-8, but the pure function
  // stays safe when unit-tested directly.
  if (rtk::str::contains(raw, U'\0') || rtk::str::contains(raw, U'\uFFFD')) {
    return std::nullopt;
  }
  if (raw.size() <= limit) {
    return std::nullopt;
  }
  // Slicing a `&str` at a byte index that is not a UTF-8 char boundary panics, so walk the
  // budget back to the nearest boundary at or below it before cutting.
  size_t end = limit;
  while (end > 0 && !rtk::str::is_char_boundary(raw, end)) {
    end--;
  }
  // Cut at the last line boundary inside the window. No newline means a single line longer
  // than the budget, which tail-based recovery cannot re-window: pass through.
  const std::optional<size_t> nl = rtk::str::rfind(rtk::str::slice(raw, 0, end), U'\n');
  if (!nl.has_value()) return std::nullopt;
  const size_t cut = *nl + 1;
  const std::string_view head = rtk::str::slice(raw, 0, cut);
  const size_t head_lines = rtk::str::lines(head).size();
  const size_t total_lines = rtk::str::lines(raw).size();
  if (total_lines <= head_lines) return std::nullopt;
  const size_t remaining = total_lines - head_lines;
  if (remaining == 0) return std::nullopt;
  // `tail -n +offset` recovers everything from the first un-shown line onward.
  return std::make_tuple(head, remaining, head_lines + 1);
}

/// Window a single blob dump: cap a large text blob and point at the rest with a hint
/// re-derived from the blob arg itself — `git show <rev>:<path> | tail -n +N`.
std::string compact_blob_show(std::string_view raw, std::string_view blob_arg,
                              const std::vector<std::string>& global_args) {
  const std::optional<std::tuple<std::string_view, size_t, size_t>> truncated =
      blob_truncation(raw, MAX_BLOB_BYTES);
  if (!truncated.has_value()) {
    return std::string(raw);
  }
  const auto [head, remaining, offset] = *truncated;
  // Carry the command's global args (`-C <dir>`, `-c k=v`, `--git-dir`, `--work-tree`)
  // into the hint so it is runnable from anywhere, not just the repo root.
  std::string prefix;
  for (const std::string& a : global_args) {
    prefix.append(rtk::core::shell::quote_word(a));
    prefix.push_back(' ');
  }
  // Through `rtk proxy`, like the `diff` hints: a bare `git show` is what RTK's own hook
  // rewrites back into `rtk git show`, which windows the dump a second time.
  const std::string hint = fmt::format("[see remaining: rtk proxy git {}show {} | tail -n +{}]",
                                       prefix, rtk::core::shell::quote_word(blob_arg), offset);
  const std::string out = fmt::format("{}... (+{} lines) {}\n", head, remaining, hint);
  return std::string(rtk::core::guard::never_worse(raw, out));
}

/// Write raw bytes straight to stdout, tracked as a passthrough.
rtk::Result<int32_t> emit_raw_bytes_passthrough(
    std::string_view bytes, std::string_view label, std::string_view rtk_label,
    const rtk::core::tracking::TimedExecution& timer, int32_t exit_code) {
  RTK_TRY_VOID(rtk::io::stdout_write_all(bytes).context("Failed to write blob to stdout"));
  timer.track_passthrough(label, rtk_label);
  return exit_code;
}

// ── unified diff compaction ─────────────────────────────────────────────────

/// Decode the C escapes inside a quoted path.
///
/// The octal escapes spell out the path's bytes one at a time, so a multi-byte character arrives
/// as several of them; they are collected as bytes and decoded once at the end rather than per
/// escape. A path whose bytes are not UTF-8 keeps replacement characters, which is as close as a
/// `String` gets.
std::string unescape_path(std::string_view quoted) {
  const std::string_view bytes = quoted;
  std::vector<unsigned char> out;
  out.reserve(bytes.size());
  size_t i = 0;
  while (i < bytes.size()) {
    if (bytes[i] != '\\' || i + 1 == bytes.size()) {
      out.push_back(static_cast<unsigned char>(bytes[i]));
      i += 1;
      continue;
    }
    const char escape = bytes[i + 1];
    if (rtk::str::is_ascii_digit(static_cast<unsigned char>(escape))) {
      const size_t end = std::min(i + 4, bytes.size());
      std::optional<unsigned char> octal;
      if (rtk::str::is_valid_utf8(rtk::str::slice(bytes, i + 1, end))) {
        unsigned value = 0;
        bool ok = true;
        for (const char c : rtk::str::slice(bytes, i + 1, end)) {
          if (c < '0' || c > '7') {
            ok = false;
            break;
          }
          value = value * 8 + static_cast<unsigned>(c - '0');
        }
        if (ok && value <= 0xff) octal = static_cast<unsigned char>(value);
      }
      if (octal.has_value()) {
        out.push_back(*octal);
        i = end;
      } else {
        // Not an octal escape after all: keep the backslash verbatim.
        out.push_back(static_cast<unsigned char>(bytes[i]));
        i += 1;
      }
      continue;
    }
    unsigned char decoded = 0;
    switch (escape) {
      case 'a':
        decoded = 0x07;
        break;
      case 'b':
        decoded = 0x08;
        break;
      case 't':
        decoded = '\t';
        break;
      case 'n':
        decoded = '\n';
        break;
      case 'v':
        decoded = 0x0b;
        break;
      case 'f':
        decoded = 0x0c;
        break;
      case 'r':
        decoded = '\r';
        break;
      default:
        // `\"` and `\\` stand for themselves.
        decoded = static_cast<unsigned char>(escape);
        break;
    }
    out.push_back(decoded);
    i += 2;
  }
  return rtk::str::from_utf8_lossy(
      std::string_view(reinterpret_cast<const char*>(out.data()), out.size()));
}

/// Undo git's `core.quotepath` quoting: `"a/\303\251.txt"` becomes `a/é.txt`.
std::string unquote_path(std::string_view raw) {
  const std::optional<std::string_view> open = rtk::str::strip_prefix(raw, U'"');
  if (open.has_value()) {
    const std::optional<std::string_view> inner = rtk::str::strip_suffix(*open, U'"');
    if (inner.has_value()) return unescape_path(*inner);
  }
  return std::string(raw);
}

/// The path a `diff --git` header names twice, split at the midpoint.
std::optional<std::string> same_path_twice(std::string_view rest) {
  if (rest.size() % 2 == 0) {  // `rest.len().is_multiple_of(2)`: an even length has no midpoint
    return std::nullopt;
  }
  const size_t mid = rest.size() / 2;
  // A space at the midpoint is a char boundary, so both halves are valid.
  if (rest[mid] != ' ') return std::nullopt;
  const std::string left = unquote_path(rtk::str::slice(rest, 0, mid));
  const std::string right = unquote_path(rtk::str::slice(rest, mid + 1));
  if (left == right) return left;
  const std::optional<std::pair<std::string_view, std::string_view>> left_path =
      rtk::str::split_once(left, U'/');
  const std::optional<std::pair<std::string_view, std::string_view>> right_path =
      rtk::str::split_once(right, U'/');
  if (!left_path.has_value() || !right_path.has_value()) return std::nullopt;
  if (left_path->second == right_path->second) return std::string(right_path->second);
  return std::nullopt;
}

/// Path named by a diff section header.
std::string diff_header_path(std::string_view line) {
  const std::vector<std::string_view> parts = rtk::str::splitn(line, 3, U' ');
  if (parts.size() < 3) {
    return "unknown";
  }
  const std::string_view rest = parts[2];
  if (!rtk::str::starts_with(line, "diff --git ")) {
    return unquote_path(rest);
  }
  if (const std::optional<std::string> path = same_path_twice(rest)) {
    return *path;
  }
  // A rename names two different paths, and the destination is the second.
  const std::vector<std::string_view> quoted_split = rtk::str::split(rest, " \"b/");
  if (quoted_split.size() > 1) {
    if (const std::optional<std::string_view> dst = rtk::str::strip_suffix(quoted_split[1], U'"')) {
      return unescape_path(*dst);
    }
  }
  const std::vector<std::string_view> b_split = rtk::str::split(rest, " b/");
  if (b_split.size() > 1) {
    return std::string(b_split[1]);
  }
  return unquote_path(rest);
}

/// Whether every declared line has been accounted for, which is where the hunk body ends.
bool HunkHeader::exhausted() const {
  if (new_ != 0) return false;
  for (const size_t remaining : parents) {
    if (remaining != 0) return false;
  }
  return true;
}

/// Charge a body line against the budgets it occupies.
void HunkHeader::consume(std::span<const uint8_t> markers) {
  bool is_add = false;
  bool is_del = false;
  for (const uint8_t m : markers) {
    if (m == '+') is_add = true;
    if (m == '-') is_del = true;
  }
  for (size_t i = 0; i < parents.size(); i++) {
    const std::optional<uint8_t> column = i < markers.size() ? std::optional<uint8_t>(markers[i])
                                                            : std::nullopt;
    const bool present = is_del ? (column == std::optional<uint8_t>('-'))
                                : (column != std::optional<uint8_t>('+'));
    if (present) {
      parents[i] = parents[i] > 0 ? parents[i] - 1 : 0;
    }
  }
  // In the result file unless the line is a pure deletion.
  if (is_add || !is_del) {
    new_ = new_ > 0 ? new_ - 1 : 0;
  }
}

/// Parse `@@ -a,b +c,d @@` and the combined `@@@ -a,b -c,d +e,f @@@`.
std::optional<HunkHeader> parse_hunk_header(std::string_view line) {
  const size_t run = line.size() - rtk::str::trim_start_matches(line, U'@').size();
  if (run < 2) {
    return std::nullopt;
  }
  const std::vector<std::string_view> body_split = rtk::str::split(rtk::str::slice(line, run), U'@');
  if (body_split.empty()) return std::nullopt;
  const std::string_view body = body_split.front();

  std::vector<size_t> parents;
  std::optional<size_t> new_count;
  for (const std::string_view group : rtk::str::split_whitespace(body)) {
    std::optional<std::string_view> rest;
    if (rtk::str::starts_with(group, U'-')) {
      rest = rtk::str::strip_prefix(group, U'-');
    } else if (rtk::str::starts_with(group, U'+')) {
      rest = rtk::str::strip_prefix(group, U'+');
    } else {
      continue;
    }
    if (!rest.has_value()) continue;
    size_t count = 1;
    const std::optional<std::pair<std::string_view, std::string_view>> comma =
        rtk::str::split_once(*rest, U',');
    if (comma.has_value()) {
      const std::optional<size_t> parsed = rtk::str::parse<size_t>(comma->second);
      if (!parsed.has_value()) return std::nullopt;
      count = *parsed;
    }
    if (rtk::str::starts_with(group, U'-')) {
      parents.push_back(count);
    } else {
      new_count = count;
    }
  }

  // `@@` has one marker column, `@@@` two, and so on for more parents.
  const size_t prefix_width = run - 1;
  if (parents.size() != prefix_width) {
    parents.resize(prefix_width, SIZE_MAX);
  }

  HunkHeader header;
  header.parents = parents;
  header.new_ = new_count.value_or(0);
  header.prefix_width = prefix_width;
  return header;
}

/// Render the note for change lines dropped past `max_hunk_lines`, split by sign so an anchored
/// `^-` / `^+` audit can tell what it did not see.
std::optional<std::string> hunk_truncation_note(size_t deletions, size_t additions) {
  const auto count = [](size_t n, std::string_view noun) -> std::string {
    if (n == 1) {
      return fmt::format("{} {}", n, noun);
    }
    return fmt::format("{} {}s", n, noun);
  };
  if (deletions == 0 && additions == 0) return std::nullopt;
  if (deletions == 0) {
    return fmt::format("  ... ({} truncated)", count(additions, "addition"));
  }
  if (additions == 0) {
    return fmt::format("  ... ({} truncated)", count(deletions, "deletion"));
  }
  return fmt::format("  ... ({}, {} truncated)", count(deletions, "deletion"),
                     count(additions, "addition"));
}

/// Emit the buffered leading context, charged against the diff-wide budget.
void flush_leading_context(std::vector<std::string>& buffer, std::vector<std::string>& result,
                           size_t& total, size_t cap) {
  const size_t room = cap > total ? cap - total : 0;
  const size_t keep = buffer.size() < room ? buffer.size() : room;
  const size_t skip = buffer.size() - keep;
  for (size_t i = skip; i < buffer.size(); i++) {
    result.push_back(buffer[i]);
  }
  buffer.clear();
  total += keep;
}

}  // namespace detail

std::string compact_diff(std::string_view diff, size_t max_lines) {
  std::vector<std::string> result;
  std::string current_file;
  size_t added = 0;
  size_t removed = 0;
  std::optional<detail::HunkHeader> hunk;
  size_t hunk_shown = 0;
  size_t skipped_add = 0;
  size_t skipped_del = 0;
  std::vector<std::string> leading_context;
  size_t leading_context_total = 0;
  const size_t max_hunk_lines = 100;
  // Context before a hunk's first change, up to three lines per hunk and `max_lines / 10`
  // across the diff. It does not count against `max_lines`, so it cannot displace change lines.
  const size_t max_leading_context = 3;
  const size_t leading_context_cap = max_lines / 10;
  bool was_truncated = false;

  for (const std::string_view line : rtk::str::lines(diff)) {
    // Every diff section header (`--git`, `--cc`, `--combined`) opens a new file and closes any
    // open hunk, so the `---` / `+++` headers that follow it are never read as hunk content.
    if (rtk::str::starts_with(line, "diff --")) {
      detail::flush_leading_context(leading_context, result, leading_context_total,
                                    leading_context_cap);
      if (const std::optional<std::string> note =
              detail::hunk_truncation_note(skipped_del, skipped_add)) {
        result.push_back(*note);
        was_truncated = true;
        skipped_del = 0;
        skipped_add = 0;
      }
      if (!current_file.empty() && (added > 0 || removed > 0)) {
        result.push_back(fmt::format("  +{} -{}", added, removed));
      }
      current_file = detail::diff_header_path(line);
      result.push_back(fmt::format("\n{}", current_file));
      added = 0;
      removed = 0;
      hunk = std::nullopt;
      hunk_shown = 0;
    } else if (std::optional<detail::HunkHeader> header = detail::parse_hunk_header(line)) {
      detail::flush_leading_context(leading_context, result, leading_context_total,
                                    leading_context_cap);
      if (const std::optional<std::string> note =
              detail::hunk_truncation_note(skipped_del, skipped_add)) {
        result.push_back(*note);
        was_truncated = true;
        skipped_del = 0;
        skipped_add = 0;
      }
      hunk = std::move(header);
      hunk_shown = 0;
      // Preserve the full unified diff hunk header, including trailing function / symbol
      // context after the second @@ marker.
      result.push_back(std::string(line));
    } else if (hunk.has_value()) {
      if (hunk->exhausted()) {
        hunk = std::nullopt;
        continue;
      }
      if (rtk::str::starts_with(line, U'\\')) {
        // "\ No newline at end of file" annotates the line above and occupies no line in
        // either file.
        continue;
      }

      // Slice the marker columns as bytes. `prefix_width` counts columns, and the markers are
      // ASCII by construction, but the body content right after them is not.
      const size_t width = hunk->prefix_width < line.size() ? hunk->prefix_width : line.size();
      const std::string_view markers = line.substr(0, width);
      bool is_add = false;
      bool is_del = false;
      for (const char m : markers) {
        if (m == '+') is_add = true;
        if (m == '-') is_del = true;
      }
      hunk->consume(std::span<const uint8_t>(
          reinterpret_cast<const uint8_t*>(markers.data()), markers.size()));

      // Hunk bodies emit at column 0 in git's own unified shape, so `^+` / `^-` anchor.
      if (is_add || is_del) {
        if (is_add) added += 1;
        if (is_del) removed += 1;
        if (hunk_shown < max_hunk_lines) {
          detail::flush_leading_context(leading_context, result, leading_context_total,
                                        leading_context_cap);
          result.push_back(std::string(line));
          hunk_shown += 1;
        } else if (is_del) {
          skipped_del += 1;
        } else {
          skipped_add += 1;
        }
        leading_context.clear();
      } else if (hunk_shown > 0) {
        if (hunk_shown < max_hunk_lines) {
          result.push_back(std::string(line));
          hunk_shown += 1;
        }
      } else if (leading_context_total < leading_context_cap) {
        // Keep the last `max_leading_context` lines rather than the first.
        if (leading_context.size() == max_leading_context) {
          leading_context.erase(leading_context.begin());
        }
        leading_context.push_back(std::string(line));
      }

      if (hunk->exhausted()) {
        hunk = std::nullopt;
        detail::flush_leading_context(leading_context, result, leading_context_total,
                                      leading_context_cap);
      }
    }

    if (result.size() - leading_context_total >= max_lines) {
      result.push_back("\n... (more changes truncated)");
      was_truncated = true;
      break;
    }
  }

  // Flush last hunk
  detail::flush_leading_context(leading_context, result, leading_context_total,
                                leading_context_cap);
  if (const std::optional<std::string> note =
          detail::hunk_truncation_note(skipped_del, skipped_add)) {
    result.push_back(*note);
    was_truncated = true;
  }

  if (!current_file.empty() && (added > 0 || removed > 0)) {
    result.push_back(fmt::format("  +{} -{}", added, removed));
  }

  if (was_truncated) {
    result.push_back("[full diff: rtk git diff --no-compact]");
  }

  return rtk::str::join(result, "\n");
}


namespace detail {

// ── git log: the limit, the window, and the notice ──────────────────────────

/// True when `exit_code` says git refused the command rather than ran it, which owes the user
/// nothing beyond git's own error. A negative code is a git that crashed.
bool refused_by_git(int32_t exit_code) {
  return !(exit_code >= 0 && exit_code < REFUSAL_EXIT_CODE);
}

/// The one wording for a cap RTK applied, so both paths say the same thing and name the same
/// escape.
std::string cap_notice(size_t limit, std::string_view unit) {
  return fmt::format("[rtk] capped at {} {}; pass -n <count> for more", limit, unit);
}

/// `git log <args>` for the raw passthrough, carrying RTK's default limit unless the user named
/// one. The limit goes first, ahead of every user argument.
std::vector<std::string> raw_log_passthrough_args(const std::vector<std::string>& args,
                                                  bool capped) {
  std::vector<std::string> out;
  out.emplace_back("log");
  if (capped) {
    out.emplace_back(DEFAULT_LOG_LIMIT_ARG);
  }
  out.insert(out.end(), args.begin(), args.end());
  return out;
}

/// True when RTK's default limit applies: the user named no limit of their own and did not
/// bound the walk with a revision range.
bool raw_log_is_capped(const TokenList& tokens) {
  return !has_limit_flag(tokens) && !bounds_the_walk(tokens);
}

/// Whether the walk holds more commits than RTK's default limit shows -- the question the
/// truncation notice answers.
std::optional<bool> walk_exceeds_limit(const std::vector<std::string>& global_args,
                                       const std::vector<std::string>& args,
                                       const TokenList& tokens, size_t limit) {
  rtk::Command cmd = git_cmd(global_args);
  cmd.arg("log");
  cmd.args({"--pretty=format:%H"});
  if (wants_graph(tokens)) {
    cmd.arg("--parents");
  }
  const bool counting = selects_by_diff(tokens);
  const size_t skip = user_skip(tokens);
  if (counting) {
    cmd.arg(fmt::format("--max-count={}", limit + 1));
    if (skip > 0) {
      cmd.arg(fmt::format("--skip={}", skip));
    }
  } else {
    cmd.arg("--max-count=1");
    cmd.arg(fmt::format("--skip={}", limit + skip));
  }
  cmd.args(log_probe_args(args, tokens));

  const rtk::Result<rtk::core::stream::CaptureResult> result =
      rtk::core::stream::exec_capture_unguarded(cmd);
  if (result.is_err()) return std::nullopt;
  const rtk::core::stream::CaptureResult& captured = result.value();
  if (!captured.success()) {
    return std::nullopt;
  }
  if (!counting) {
    return !rtk::str::trim(captured.stdout).empty();
  }
  // One record per commit is RTK's own `--pretty` talking, but the user's `--stat`,
  // `--name-only` or `--graph` still add records of their own, so commits are counted by
  // shape. ANSI first: `color.ui=always` puts an escape in front of the rail.
  const std::string plain = rtk::core::utils::strip_ansi(captured.stdout);
  size_t shown = 0;
  // Rust splits on a SET of characters, `split(['\n', '\0'])`; `split` here takes a single
  // pattern string, and passing the two bytes as one matched nothing at all -- every probe
  // counted no commits, so a diff-selected cap was never announced.
  for (const std::string_view record : rtk::str::split_if(
           plain, [](char32_t c) { return c == U'\n' || c == U'\0'; })) {
    if (is_commit_name(record)) shown += 1;
  }
  return shown > limit;
}

/// True for a `--pretty=format:%H` record, which nothing the probe forwards may indent or
/// decorate.
bool is_commit_name(std::string_view record) {
  const std::string_view name = rtk::str::trim_end_matches_if(
      record, [](char32_t c) { return rtk::str::is_whitespace(c); });
  if (name.size() != SHA1_NAME_LEN && name.size() != SHA256_NAME_LEN) return false;
  for (const char32_t c : rtk::str::chars(name)) {
    if (!rtk::str::is_ascii_hexdigit(c)) return false;
  }
  return true;
}

/// True when the walk is narrowed by what the commits changed rather than by where they are.
bool selects_by_diff(const TokenList& tokens) {
  for (const Token& t : arg::before_dashdash(tokens)) {
    const Flag* flag = t.flag();
    if (flag != nullptr &&
        (flag->same_declaration(DIFF_FILTER) || flag->same_declaration(FIND_OBJECT) || flag->same_declaration(PICKAXE_G) ||
         flag->same_declaration(PICKAXE_ALL) || flag->same_declaration(PICKAXE_REGEX) || flag->same_declaration(PICKAXE_S))) {
      return true;
    }
  }
  return false;
}

/// The user arguments [`walk_exceeds_limit`] forwards: everything that bounds the walk, and
/// nothing that decides what git does with it.
std::vector<std::string> log_probe_args(const std::vector<std::string>& args,
                                        const TokenList& tokens) {
  // What the walk selects on has to survive, so the count measures the walk the user ran.
  const bool keep_merge_diffs = selects_by_diff(tokens);
  std::vector<size_t> dropped;
  for (const Token& token : tokens) {
    const Flag* flag = token.flag();
    bool drop = false;
    if (flag != nullptr &&
        (flag->same_declaration(CHECK) || flag->same_declaration(EXIT_CODE) || flag->same_declaration(FORMAT) || flag->same_declaration(GRAPH) ||
         flag->same_declaration(LINE_PREFIX) || flag->same_declaration(ONELINE) || flag->same_declaration(OUTPUT) || flag->same_declaration(PRETTY) ||
         flag->same_declaration(REVERSE) || flag->same_declaration(SKIP))) {
      drop = true;
    } else if (flag != nullptr && flag->same_declaration(DIFF_MERGES)) {
      drop = !keep_merge_diffs && diffs_merge_commits(token, tokens);
    }
    if (!drop) continue;
    dropped.push_back(token.source_index);
    // `--skip 5` spends a second argument on its value; `--skip=5` does not.
    if (token.linked.has_value() && *token.linked < tokens.size()) {
      dropped.push_back(tokens[*token.linked].source_index);
    }
  }
  std::vector<std::string> kept;
  kept.reserve(args.size());
  for (size_t index = 0; index < args.size(); index++) {
    if (std::find(dropped.begin(), dropped.end(), index) == dropped.end()) {
      kept.push_back(args[index]);
    }
  }
  // Re-tokenized, because the drop above shifted every index `tokens` holds.
  const TokenList kept_tokens = tokenize_log_args(kept);
  return args_without_flags(
      kept, kept_tokens,
      [&kept_tokens, keep_merge_diffs](const Token& token) {
        return probe_prints_a_patch(token, kept_tokens, keep_merge_diffs);
      });
}

/// True when `token` gives a merge commit a diff of its own.
bool diffs_merge_commits(const Token& token, const TokenList& tokens) {
  const Flag* flag = token.flag();
  if (flag != nullptr && (flag->same_declaration(COMBINED) || flag->same_declaration(DENSE_COMBINED) || flag->same_declaration(REMERGE_DIFF))) {
    return true;
  }
  if (flag != nullptr && flag->same_declaration(DIFF_MERGES)) {
    // Every `--diff-merges` format but `off`/`none` gives merges a diff.
    const std::optional<std::string_view> value = token.value(tokens);
    if (!value.has_value()) return false;
    if (*value == "none" || *value == "off") return false;
    return true;
  }
  return false;
}

/// The shapes that make the probe print a patch, which is work with no answer in it.
bool probe_prints_a_patch(const Token& token, const TokenList& tokens, bool keep_merge_diffs) {
  if (diffs_merge_commits(token, tokens)) {
    return !keep_merge_diffs;
  }
  return requests_patch_output(token) || token.is(BINARY);
}

/// True when the user asked for `--graph`, whose parent rewriting the probe has to reproduce.
bool wants_graph(const TokenList& tokens) {
  for (const Token& t : arg::before_dashdash(tokens)) {
    if (t.is(GRAPH)) return true;
  }
  return false;
}

/// The user's own `--skip`, which RTK's has to absorb: git takes the last one.
size_t user_skip(const TokenList& tokens) {
  for (size_t i = tokens.size(); i > 0; i--) {
    const Token& t = tokens[i - 1];
    if (!t.is(SKIP)) continue;
    const std::optional<std::string_view> value = t.value(tokens);
    if (!value.has_value()) return 0;
    return rtk::str::parse<size_t>(*value).value_or(0);
  }
  return 0;
}

/// True when the arguments already bound the walk with a revision range.
bool bounds_the_walk(const TokenList& tokens) {
  for (const Token& t : arg::before_dashdash(tokens)) {
    if (t.is_free_positional() && rtk::str::contains(t.text, "..") &&
        !rtk::str::starts_with(t.text, "./") && !rtk::str::starts_with(t.text, "../")) {
      return true;
    }
  }
  return false;
}

/// True when `--output=<file>` sends the walk to a file instead of to RTK.
bool redirects_output(const TokenList& tokens) {
  for (const Token& t : tokens) {
    if (t.is(OUTPUT)) return true;
  }
  return false;
}

/// True when the filtered path can ask git for one commit past its limit and drop it again.
bool fetches_one_past_the_limit(
    const std::vector<std::string>& global_args,
    const std::function<std::optional<std::string>(std::string_view)>& env,
    const TokenList& tokens) {
  if (redirects_output(tokens)) return false;
  if (prints_ahead_of_a_commit(global_args, env, tokens)) return false;
  for (const Token& t : tokens) {
    const Flag* flag = t.flag();
    if (flag != nullptr && (flag->same_declaration(BOUNDARY) || flag->same_declaration(LOG_SIZE) || flag->same_declaration(REVERSE))) {
      return false;
    }
  }
  return true;
}

/// True when the arguments or the environment make git print text ahead of a commit's format
/// output: the verdict on its signature and the bar of `--show-linear-break`.
bool prints_ahead_of_a_commit(
    const std::vector<std::string>& global_args,
    const std::function<std::optional<std::string>(std::string_view)>& env,
    const TokenList& tokens) {
  const auto in_environment = [&env]() -> bool {
    const std::optional<std::string> parameters = env("GIT_CONFIG_PARAMETERS");
    if (parameters.has_value() &&
        rtk::str::contains(rtk::str::to_ascii_lowercase(*parameters), SIGNATURE_KEY)) {
      return true;
    }
    const std::optional<std::string> count = env("GIT_CONFIG_COUNT");
    if (!count.has_value()) return false;
    const std::optional<size_t> parsed = rtk::str::parse<size_t>(*count);
    if (!parsed.has_value()) return false;
    const size_t n = *parsed < ENV_KEYS ? *parsed : ENV_KEYS;
    for (size_t i = 0; i < n; i++) {
      const std::optional<std::string> key = env(fmt::format("GIT_CONFIG_KEY_{}", i));
      if (key.has_value() && rtk::str::eq_ignore_ascii_case(*key, SIGNATURE_KEY)) return true;
    }
    return false;
  };
  for (const Token& t : arg::before_dashdash(tokens)) {
    const Flag* flag = t.flag();
    if (flag != nullptr && (flag->same_declaration(SHOW_LINEAR_BREAK) || flag->same_declaration(SHOW_SIGNATURE))) return true;
  }
  return sets_signature_verdict(global_args, env) || in_environment();
}

/// True for a value git reads as a false boolean, in the spellings RTK recognises: empty,
/// `false`, `no`, `off` in any case, and an integer made of zeros.
bool is_false_boolean(std::string_view value) {
  std::string_view digits = value;
  if (const std::optional<std::string_view> plus = rtk::str::strip_prefix(value, U'+')) {
    digits = *plus;
  } else if (const std::optional<std::string_view> minus = rtk::str::strip_prefix(value, U'-')) {
    digits = *minus;
  }
  if (value.empty() || rtk::str::eq_ignore_ascii_case(value, "false") ||
      rtk::str::eq_ignore_ascii_case(value, "no") || rtk::str::eq_ignore_ascii_case(value, "off")) {
    return true;
  }
  if (digits.empty()) return false;
  for (const char b : digits) {
    if (b != '0') return false;
  }
  return true;
}

/// True when the global options turn `log.showSignature` on: `-c <key>[=<value>]` or
/// `--config-env=<key>=<variable>`, with any value but a false one.
bool sets_signature_verdict(
    const std::vector<std::string>& global_args,
    const std::function<std::optional<std::string>(std::string_view)>& env) {
  const std::vector<Token> tokens = arg::tokenize_grammar(global_args, GLOBAL_GRAMMAR);
  for (const Token& t : tokens) {
    const std::optional<std::string_view> setting = t.value(tokens);
    if (!setting.has_value()) continue;
    std::string_view key = *setting;
    std::optional<std::string_view> source;
    if (const std::optional<std::pair<std::string_view, std::string_view>> split =
            rtk::str::split_once(*setting, U'=')) {
      key = split->first;
      source = split->second;
    }
    if (!rtk::str::eq_ignore_ascii_case(key, SIGNATURE_KEY)) continue;
    const Flag* flag = t.flag();
    if (flag != nullptr && flag->same_declaration(GLOBAL_CONFIG)) {
      // `-c <key>` with no value is a true boolean.
      if (!source.has_value()) return true;
      if (!is_false_boolean(*source)) return true;
      continue;
    }
    if (flag != nullptr && flag->same_declaration(GLOBAL_CONFIG_ENV)) {
      if (!source.has_value()) return true;
      const std::optional<std::string> value = env(*source);
      if (!value.has_value()) return true;
      if (!is_false_boolean(*value)) return true;
    }
  }
  return false;
}

/// True when the user asked for merge commits, so RTK must not add `--no-merges`.
bool log_wants_merges(const TokenList& tokens) {
  for (const Token& t : tokens) {
    const Flag* flag = t.flag();
    if (flag != nullptr && (flag->same_declaration(MERGES) || flag->same_declaration(NO_MERGES))) return true;
    if (flag != nullptr && flag->same_declaration(MIN_PARENTS) && t.attached.has_value()) {
      const std::optional<uint32_t> n = rtk::str::parse<uint32_t>(*t.attached);
      if (n.has_value() && *n >= 2) return true;
    }
  }
  return false;
}

/// The arguments [`walk_exceeds_limit`] is asked about from the filtered path.
std::vector<std::string> filtered_probe_args(const std::vector<std::string>& args,
                                             bool wants_merges) {
  std::vector<std::string> out;
  out.reserve(args.size() + 1);
  if (!wants_merges) {
    out.emplace_back("--no-merges");
  }
  out.insert(out.end(), args.begin(), args.end());
  return out;
}

/// Where a commit opens in `record`: the whole of [`LOG_ENTRY_START_SPEC`] as git renders it, at
/// the start of the line, or behind the rails `--graph` draws when the run has them.
std::optional<Opening> opening_in(std::string_view record, bool graph) {
  const std::optional<size_t> at = rtk::str::find(record, LOG_ENTRY_START);
  if (!at.has_value()) return std::nullopt;
  if (*at > 0) {
    bool rails_only = true;
    const std::string plain = rtk::core::utils::strip_ansi(rtk::str::slice(record, 0, *at));
    for (const char32_t c : rtk::str::chars(plain)) {
      if (!in(GRAPH_RAILS, c)) rails_only = false;
    }
    if (!(graph && rails_only)) return std::nullopt;
  }
  const size_t start_len = rtk::str::len_utf8(LOG_ENTRY_START);
  const std::string_view after = rtk::str::slice(record, *at + start_len);
  const std::optional<char32_t> mark = rtk::str::first_char(after);
  if (!mark.has_value()) return std::nullopt;
  if (!in(OPENING_MARKS, *mark)) return std::nullopt;
  const std::string_view name = rtk::str::slice(after, rtk::str::len_utf8(*mark));
  const size_t name_len = hex_prefix_len(name);
  if (name_len != SHA1_NAME_LEN && name_len != SHA256_NAME_LEN) return std::nullopt;
  if (name.size() <= name_len || name[name_len] != ' ') return std::nullopt;
  Opening opening;
  opening.at = *at;
  opening.len = start_len + rtk::str::len_utf8(*mark) + name_len + 1;
  return opening;
}

/// `window` without the opening of each commit. Only the first opening after a marker (or at
/// the start of the run) is one.
std::string without_openings(std::string_view window, bool graph) {
  std::string out;
  out.reserve(window.size());
  bool between_commits = true;
  for (const std::string_view record : split_inclusive_any(window, RECORD_ENDS[0], RECORD_ENDS[1])) {
    const std::optional<Opening> opening =
        between_commits ? opening_in(record, graph) : std::nullopt;
    if (opening.has_value()) {
      out.append(rtk::str::slice(record, 0, opening->at));
      out.append(rtk::str::slice(record, opening->at + opening->len));
      between_commits = false;
    } else {
      out.append(record);
    }
    if (rtk::str::contains(record, LOG_ENTRY_MARKER)) {
      between_commits = true;
    }
  }
  return out;
}

/// Splits a run in RTK's own format where [`filter_log_output`] stops rendering: after the
/// `limit`-th marker-delimited block.
LogWindow entries_window(std::string_view stdout_, size_t limit, bool graph) {
  size_t markers = 0;
  bool between_commits = true;
  size_t offset = 0;
  for (const std::string_view record : split_inclusive_any(stdout_, RECORD_ENDS[0], RECORD_ENDS[1])) {
    if (between_commits && opening_in(record, graph).has_value()) {
      between_commits = false;
      if (markers >= limit) {
        const std::string_view before = rtk::str::slice(stdout_, 0, offset);
        std::string_view window = before;
        for (const char32_t end : RECORD_ENDS) {
          if (const std::optional<std::string_view> stripped = rtk::str::strip_suffix(before, end)) {
            window = *stripped;
            break;
          }
        }
        LogWindow out;
        out.shown = without_openings(window, graph);
        out.past = true;
        return out;
      }
    }
    const size_t closed = rtk::str::matches_count(record, LOG_ENTRY_MARKER);
    if (closed > 0) {
      markers += closed;
      between_commits = true;
    }
    offset += record.size();
  }
  LogWindow out;
  out.shown = without_openings(stdout_, graph);
  out.past = false;
  return out;
}

/// True when the walk is printed one line to a commit, so that a line past the limit is a
/// commit past it.
bool prints_one_line_per_commit(const TokenList& tokens) {
  const std::span<const Token> before = arg::before_dashdash(tokens);
  const Token* chosen = chosen_log_format(tokens);
  if (chosen == nullptr) return false;
  const std::optional<std::string_view> value = chosen->value(tokens);
  if (!(chosen->is(ONELINE) || (value.has_value() && *value == "oneline"))) return false;
  if (wants_graph(tokens)) return false;
  for (const Token& t : before) {
    if (t.is_one_of(LINES_BESIDE_A_COMMIT)) return false;
  }
  return true;
}

/// How many lowercase hex digits `s` starts with.
size_t hex_prefix_len(std::string_view s) {
  size_t count = 0;
  for (const char b : s) {
    const bool digit = b >= '0' && b <= '9';
    const bool lower = b >= 'a' && b <= 'f';
    if (!digit && !lower) break;
    count += 1;
  }
  return count;
}

/// True when `line` is what `--oneline` prints for a commit: an abbreviated object name, then
/// the rest of the line, behind one of the [`REVISION_MARKS`] and a space.
bool is_oneline_entry(std::string_view line) {
  // `color.ui=always` puts an escape in front of the name.
  const std::string uncoloured =
      rtk::str::contains(line, U'\x1b') ? rtk::core::utils::strip_ansi(line) : std::string(line);
  std::string_view plain = uncoloured;
  for (const char32_t mark : REVISION_MARKS) {
    const std::optional<std::string_view> rest = rtk::str::strip_prefix(plain, mark);
    if (!rest.has_value()) continue;
    if (const std::optional<std::string_view> spaced = rtk::str::strip_prefix(*rest, U' ')) {
      plain = *spaced;
    }
    break;
  }
  const size_t name_len = hex_prefix_len(plain);
  // A NUL ends a commit under `-z`, so a line holding one holds several commits.
  if (rtk::str::contains(plain, U'\0')) return false;
  if (name_len < 4 || name_len > SHA256_NAME_LEN) return false;
  const std::optional<char32_t> next = rtk::str::first_char(rtk::str::slice(plain, name_len));
  if (!next.has_value()) return true;
  return *next == U' ' || *next == U'\t' || *next == U'\n' || *next == U'\r';
}

/// Splits a run printed one line to a commit at its `limit`-th line.
std::optional<LogWindow> oneline_window(std::string_view stdout_, size_t limit) {
  size_t lines = 0;
  size_t window_end = stdout_.size();
  size_t offset = 0;
  for (const std::string_view line : rtk::str::split_inclusive(stdout_, U'\n')) {
    if (!is_oneline_entry(line)) {
      return std::nullopt;
    }
    lines += 1;
    offset += line.size();
    if (lines == limit) {
      window_end = offset;
    }
  }
  LogWindow out;
  out.shown = std::string(rtk::str::slice(stdout_, 0, window_end));
  out.past = lines > limit;
  return out;
}

/// The format flag that decides how the walk is printed: the last one wins, as it does in git.
const Token* chosen_log_format(const TokenList& tokens) {
  for (size_t i = tokens.size(); i > 0; i--) {
    const Token& t = tokens[i - 1];
    const Flag* flag = t.flag();
    if (flag != nullptr && (flag->same_declaration(FORMAT) || flag->same_declaration(ONELINE) || flag->same_declaration(PRETTY))) return &t;
  }
  return nullptr;
}

/// True when the user's format ends every commit with a newline.
bool newline_closes_each_commit(const TokenList& tokens) {
  const Token* chosen = chosen_log_format(tokens);
  if (chosen == nullptr) return false;
  if (chosen->is(ONELINE)) return true;
  const std::optional<std::string_view> value = chosen->value(tokens);
  if (!value.has_value()) return false;
  for (const std::string_view name : BUILTIN_LOG_FORMATS) {
    if (*value == name) return true;
  }
  if (rtk::str::starts_with(*value, "tformat:")) return true;
  return rtk::str::contains(*value, U'%') && !rtk::str::starts_with(*value, "format:");
}

/// An upper bound on the commits git returned, for a shape RTK did not choose.
std::optional<size_t> at_most_commits(std::string_view stdout_, const TokenList& tokens) {
  if (stdout_.empty()) {
    return format_certainly_prints(tokens) ? std::optional<size_t>(0) : std::nullopt;
  }
  std::string_view separated = stdout_;
  if (newline_closes_each_commit(tokens)) {
    if (const std::optional<std::string_view> stripped = rtk::str::strip_suffix(stdout_, U'\n')) {
      separated = *stripped;
    }
  }
  return rtk::str::split(separated, U'\n').size();
}

/// True when the arguments alone show that the user's format renders a commit as at least one
/// byte, which is what lets empty output mean an empty walk.
bool format_certainly_prints(const TokenList& tokens) {
  const Token* chosen = chosen_log_format(tokens);
  if (chosen == nullptr) return false;
  if (chosen->is(ONELINE)) return true;
  const std::optional<std::string_view> value = chosen->value(tokens);
  if (!value.has_value()) return false;
  const bool spelled_out = rtk::str::starts_with(*value, "format:") ||
                           rtk::str::starts_with(*value, "tformat:");
  std::string_view templ = *value;
  if (const std::optional<std::string_view> stripped = rtk::str::strip_prefix(*value, "format:")) {
    templ = *stripped;
  } else if (const std::optional<std::string_view> stripped =
                 rtk::str::strip_prefix(*value, "tformat:")) {
    templ = *stripped;
  }
  return !templ.empty() && (spelled_out || rtk::str::contains(templ, U'%'));
}

/// Whether the history holds commits past the `limit` the filtered path asked git for, which
/// takes a walk of its own.
bool filtered_walk_exceeds(const std::vector<std::string>& global_args,
                           const std::vector<std::string>& args, const TokenList& tokens,
                           size_t limit) {
  const std::vector<std::string> probe_args =
      filtered_probe_args(args, log_wants_merges(tokens));
  const TokenList probe_tokens = tokenize_log_args(probe_args);
  const std::optional<bool> answer =
      walk_exceeds_limit(global_args, probe_args, probe_tokens, limit);
  return answer == std::optional<bool>(true);
}

/// What the filtered path owes a word about, or `None` when the limit it injected took nothing
/// away.
std::optional<LogCut> filtered_log_cut(const std::vector<std::string>& global_args,
                                       const std::vector<std::string>& args,
                                       const TokenList& tokens, std::string_view stdout_,
                                       size_t limit,
                                       const std::optional<std::vector<std::string>>& user_lines,
                                       std::optional<bool> past_window) {
  if (past_window.has_value()) {
    return *past_window ? std::optional<LogCut>(LogCut::Commits{}) : std::nullopt;
  }
  if (user_lines.has_value()) {
    bool past = false;
    for (size_t i = limit; i < user_lines->size(); i++) {
      if (!rtk::str::trim((*user_lines)[i]).empty()) past = true;
    }
    if (past) return LogCut::Lines{};
    // Short of the limit git was given, so git ran out of history before the limit could bite.
    if (!redirects_output(tokens)) {
      const std::optional<size_t> bound = at_most_commits(stdout_, tokens);
      if (bound.has_value() && *bound < limit) return std::nullopt;
    }
    return filtered_walk_exceeds(global_args, args, tokens, limit)
               ? std::optional<LogCut>(LogCut::Commits{})
               : std::nullopt;
  }
  return filtered_walk_exceeds(global_args, args, tokens, limit)
             ? std::optional<LogCut>(LogCut::Commits{})
             : std::nullopt;
}


// ── git diff ────────────────────────────────────────────────────────────────

rtk::Result<int32_t> run_diff(const std::vector<std::string>& args,
                              std::optional<size_t> max_lines, uint8_t verbose,
                              const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();
  const std::string tracked =
      rtk::core::shell::with_args("git diff", rtk::core::shell::display_args(args));

  const TokenList tokens = tokenize_diff_args(args);
  const bool wants_stat = diff_wants_raw_shape(tokens) || suppresses_diff_body(tokens);

  // Compact diff is the default RTK behavior; --no-compact is RTK's own pseudo-flag. The strip
  // below removes the arg this token came from, so detection and removal can't disagree.
  std::vector<size_t> no_compact;
  for (const Token& t : tokens) {
    if (t.kind == TokenKind::Long && t.text == "no-compact") no_compact.push_back(t.source_index);
  }
  const bool wants_compact = no_compact.empty() && !emits_word_diff(tokens);

  if (wants_stat || !wants_compact) {
    // User wants stat or explicitly no compacting - pass through directly
    rtk::Command cmd = git_cmd(global_args);
    cmd.arg("diff");
    for (size_t index = 0; index < args.size(); index++) {
      if (std::find(no_compact.begin(), no_compact.end(), index) != no_compact.end()) {
        continue;  // RTK flag, not a git flag
      }
      cmd.arg(args[index]);
    }

    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git diff"));

    // A non-zero exit does not mean there was nothing to say: `git diff --check` reports every
    // whitespace error on stdout and *then* exits 2. Printed verbatim.
    rtk::io::print("{}", result.stdout);

    if (!result.success()) {
      if (!rtk::str::trim(result.stderr).empty()) {
        rtk::io::eprint("{}", result.stderr);
      }
      timer.track(tracked, rtk::core::tracking::passthrough_label(tracked), result.stdout,
                  result.stdout);
      return result.exit_code;
    }

    timer.track(tracked, rtk::core::tracking::passthrough_label(tracked), result.stdout,
                result.stdout);

    return 0;
  }

  // Default RTK behavior: stat first, then compacted diff. The user's own command runs first,
  // because only it can give git's verdict on what they typed. The stat header below runs with
  // the patch-shape flags stripped, so it answers a *different* command.
  rtk::Command diff_cmd = git_cmd(global_args);
  diff_cmd.arg("diff");
  for (const std::string& arg : args) {
    diff_cmd.arg(arg);
  }

  const rtk::core::stream::CaptureResult diff_result =
      RTK_TRY(rtk::core::stream::exec_capture(diff_cmd).context("Failed to run git diff"));

  if (!diff_result.success()) {
    if (!rtk::str::trim(diff_result.stderr).empty()) {
      rtk::io::eprint("{}", diff_result.stderr);
    }
    timer.track(tracked, fmt::format("rtk {}", tracked), diff_result.stdout, diff_result.stdout);
    return diff_result.exit_code;
  }

  // `--no-patch --stat` forces the header to be stat-only whatever the user asked for. The flags
  // go before the user's own `--`, where git still reads them as options.
  rtk::Command cmd = git_cmd(global_args);
  cmd.args({"diff", "--no-patch", "--stat"});
  for (const std::string& arg : args_without_patch_shape(args, tokens)) {
    cmd.arg(arg);
  }

  const rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git diff"));

  if (verbose > 0) {
    rtk::io::eprintln("Git diff summary:");
  }

  std::string printed;
  if (!diff_result.stdout.empty()) {
    const std::string compacted = compact_diff(rtk::core::utils::strip_ansi(diff_result.stdout),
                                               max_lines.value_or(500));
    printed = fmt::format("{}\n\nChanges:\n{}", rtk::str::trim(result.stdout), compacted);
  } else {
    printed = std::string(rtk::str::trim(result.stdout));
  }

  const std::string raw = fmt::format("{}\n{}", result.stdout, diff_result.stdout);
  const std::string_view shown = rtk::core::guard::never_worse(raw, printed);
  rtk::io::println("{}", shown);

  timer.track(tracked, fmt::format("rtk {}", tracked), raw, shown);

  return 0;
}

// ── git show ────────────────────────────────────────────────────────────────

rtk::Command show_cmd(const std::vector<std::string>& global_args,
                      const std::vector<std::string>& args, const TokenList& tokens,
                      const std::vector<std::string_view>& rtk_flags, bool drop_patch_shape) {
  rtk::Command cmd = git_cmd(global_args);
  cmd.arg("show");
  cmd.args(rtk_flags);
  const std::vector<std::string> forwarded =
      drop_patch_shape ? args_without_patch_shape(args, tokens) : args;
  for (const std::string& arg : forwarded) {
    cmd.arg(arg);
  }
  return cmd;
}

/// Authoritatively decide whether a `git show` argument is a blob, by asking git instead of
/// mirroring its flag grammar. `git cat-file -t <arg>` prints the object type; only an exact
/// `blob` is a windowing target.
bool probe_is_blob(const std::vector<std::string>& global_args, std::string_view arg) {
  rtk::Command cmd = git_cmd(global_args);
  cmd.args({"cat-file", "-t"});
  cmd.arg(std::string(arg));
  const rtk::Result<rtk::core::stream::CaptureResult> result =
      rtk::core::stream::exec_capture_unguarded(cmd);
  if (result.is_err()) return false;
  const rtk::core::stream::CaptureResult& captured = result.value();
  if (!captured.success()) return false;
  return rtk::str::trim(captured.stdout) == "blob";
}

rtk::Result<int32_t> run_show(const std::vector<std::string>& args,
                              std::optional<size_t> max_lines, uint8_t verbose,
                              const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();

  // Re-insert `--` when clap's trailing_var_arg consumed it (issue #1215).
  const std::vector<std::string> restored = rtk::core::args_utils::restore_double_dash(args);
  const std::string tracked =
      rtk::core::shell::with_args("git show", rtk::core::shell::display_args(restored));
  // Every question below about what an argument is reads these tokens.
  const TokenList tokens = tokenize_log_args(restored);

  // Pick one of three handlers for `git show`. `show_route` decides the blob case FIRST: the two
  // branches below are mutually exclusive on `route`.
  const std::vector<const std::string*> positionals = show_positionals(restored, tokens);
  ShowRoute route;
  std::vector<const std::string*> blob_objects;
  const ShowRoute candidate = show_route(restored, tokens);
  if (candidate == ShowRoute::Blob) {
    std::vector<const std::string*> blobs;
    for (const std::string* c : blob_candidates(restored, tokens)) {
      if (probe_is_blob(global_args, *c)) blobs.push_back(c);
    }
    if (blobs.empty()) {
      route = commit_or_stat_route(tokens);
    } else {
      route = ShowRoute::Blob;
      blob_objects = blobs;
    }
  } else {
    route = candidate;
  }

  if (route == ShowRoute::StatOrFormat) {
    rtk::Command cmd = git_cmd(global_args);
    cmd.arg("show");
    for (const std::string& arg : restored) {
      cmd.arg(arg);
    }
    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git show"));
    // Verbatim, and before the exit check: `git show --check` reports on stdout and then exits 2.
    rtk::io::print("{}", result.stdout);
    if (!result.success()) {
      if (!rtk::str::trim(result.stderr).empty()) {
        rtk::io::eprintln("{}", rtk::str::trim(result.stderr));
      }
      return result.exit_code;
    }

    timer.track(tracked, rtk::core::tracking::passthrough_label(tracked), result.stdout,
                result.stdout);

    return 0;
  }

  if (route == ShowRoute::Blob) {
    rtk::Command cmd = git_cmd(global_args);
    cmd.arg("show");
    for (const std::string& arg : restored) {
      cmd.arg(arg);
    }
    // Capture raw bytes: `git show` of an ISO-8859/Latin-1 file is not UTF-8, and we must
    // preserve git's exact bytes for the passthrough path below.
    const rtk::core::stream::CaptureBytes result =
        RTK_TRY(rtk::core::stream::exec_capture_bytes(cmd).context("Failed to run git show"));
    const std::string rtk_label = fmt::format("rtk {}", tracked);
    if (!result.success()) {
      rtk::io::eprint("{}", rtk::core::utils::decode_process_output(result.stderr));
      return result.exit_code;
    }
    // git can warn on stderr (e.g. CRLF / autocrlf notices) while still exiting 0; surface it
    // instead of swallowing it just because the command succeeded.
    if (!result.stderr.empty()) {
      rtk::io::eprint("{}", rtk::core::utils::decode_process_output(result.stderr));
    }
    // Fidelity invariant: "byte-identical unless we successfully windowed." Window ONLY content
    // that is valid UTF-8 recoverable byte-for-byte AND whose flags/pathspec don't perturb the
    // dump.
    if (!rtk::str::is_valid_utf8(result.stdout)) {
      // Latin-1, UTF-16/BOM, or binary: recovery would not be byte-exact, so pass the raw bytes
      // through verbatim, tracked as a passthrough.
      return emit_raw_bytes_passthrough(result.stdout, tracked, rtk_label, timer,
                                       result.exit_code);
    }
    const std::string_view text = result.stdout;
    const bool can_window = positionals.size() == 1 && blob_objects.size() == 1 &&
                            !has_content_transform_flag(tokens) &&
                            !has_trailing_pathspec(restored);
    if (can_window) {
      const std::string shown = compact_blob_show(text, *blob_objects[0], global_args);
      rtk::io::print("{}", shown);
      // Track savings against the bytes git actually wrote (`result.stdout`).
      timer.track_bytes(tracked, rtk_label, result.stdout.size(), shown);
      return 0;
    }
    // Not windowable (multiple concatenated objects, a content-transforming flag, or a trailing
    // pathspec): pass through byte-identical.
    return emit_raw_bytes_passthrough(result.stdout, tracked, rtk_label, timer, result.exit_code);
  }

  // The compacted commit-diff path from here down. `show_route` above already decided the blob
  // and summary cases, so what is left is the one shape RTK renders itself.

  // Get raw output for tracking
  rtk::Command raw_cmd = git_cmd(global_args);
  raw_cmd.arg("show");
  for (const std::string& arg : restored) {
    raw_cmd.arg(arg);
  }
  const rtk::core::stream::CaptureResult raw_result =
      RTK_TRY(rtk::core::stream::exec_capture(raw_cmd).context("Failed to run git show"));
  // git's verdict on the command as the user typed it, before the steps below run it again with
  // RTK's own flags.
  if (!raw_result.success()) {
    if (!rtk::str::trim(raw_result.stderr).empty()) {
      rtk::io::eprint("{}", raw_result.stderr);
    }
    timer.track(tracked, fmt::format("rtk {}", tracked), raw_result.stdout, raw_result.stdout);
    return raw_result.exit_code;
  }
  const std::string raw_output = raw_result.stdout;

  // Step 1: one-line commit summary
  rtk::Command summary_cmd =
      show_cmd(global_args, restored, tokens, {"--no-patch", "--pretty=format:%h %s (%ar) <%an>"},
               true);
  const rtk::core::stream::CaptureResult summary_result =
      RTK_TRY(rtk::core::stream::exec_capture(summary_cmd).context("Failed to run git show"));
  if (!summary_result.success()) {
    rtk::io::eprintln("{}", summary_result.stderr);
    return summary_result.exit_code;
  }
  std::string printed = std::string(rtk::str::trim(summary_result.stdout));

  if (body_is_suppressed(tokens)) {
    // `git show -s` is the commit summary and nothing else, so the stat and diff steps below
    // would print what the user explicitly suppressed.
    const std::string_view shown = rtk::core::guard::never_worse(raw_output, printed);
    rtk::io::println("{}", shown);
    timer.track(tracked, fmt::format("rtk {}", tracked), raw_output, shown);
    return 0;
  }

  // Step 2: --stat summary
  // `--oneline` is dropped, not outranked. Re-tokenized, because dropping `--oneline` shifts every
  // later argument down one and `tokens` still addresses the unshifted args.
  const std::vector<std::string> stat_args = args_without_oneline(restored, tokens);
  const TokenList stat_tokens = tokenize_log_args(stat_args);
  rtk::Command stat_cmd =
      show_cmd(global_args, stat_args, stat_tokens, {"--no-patch", "--stat", "--pretty=format:"},
               true);
  const rtk::core::stream::CaptureResult stat_result =
      RTK_TRY(rtk::core::stream::exec_capture(stat_cmd).context("Failed to run git show --stat"));
  const std::string_view stat_text = rtk::str::trim(stat_result.stdout);
  if (!stat_text.empty()) {
    printed.push_back('\n');
    printed.append(stat_text);
  }

  // Step 3: compacted diff
  // No `--patch` here: a patch is `show`'s default, and forcing it would override a user
  // `-s`/`--no-patch`, whose whole point is that there is no body to print.
  rtk::Command diff_cmd = show_cmd(global_args, restored, tokens, {"--pretty=format:"}, false);
  const rtk::core::stream::CaptureResult diff_result =
      RTK_TRY(rtk::core::stream::exec_capture(diff_cmd).context("Failed to run git show (diff)"));
  const std::string_view diff_text = rtk::str::trim(diff_result.stdout);

  if (!diff_text.empty()) {
    if (verbose > 0) {
      printed.append("\n\nChanges:");
    }
    const std::string compacted =
        compact_diff(rtk::core::utils::strip_ansi(diff_text), max_lines.value_or(500));
    printed.push_back('\n');
    printed.append(compacted);
  }

  const std::string_view shown = rtk::core::guard::never_worse(raw_output, printed);
  rtk::io::println("{}", shown);

  timer.track(tracked, fmt::format("rtk {}", tracked), raw_output, shown);

  return 0;
}

// ── git log ─────────────────────────────────────────────────────────────────

rtk::Result<int32_t> run_log(const std::vector<std::string>& args,
                             std::optional<size_t> /*max_lines*/, uint8_t verbose,
                             const std::vector<std::string>& global_args) {
  const std::string tracked =
      rtk::core::shell::with_args("git log", rtk::core::shell::display_args(args));
  const TokenList tokens = tokenize_log_args(args);

  bool raw_shape = false;
  for (const Token& t : tokens) {
    if (log_wants_raw_shape(t, tokens)) raw_shape = true;
  }
  if (raw_shape) {
    const bool capped = raw_log_is_capped(tokens);
    const std::vector<std::string> passthrough_args = raw_log_passthrough_args(args, capped);
    if (!capped) {
      return rtk::core::runner::run_passthrough("git", passthrough_args, verbose);
    }
    // Capped, so the output is bounded and worth capturing: it is the only way to say whether
    // the limit actually took anything away.
    const rtk::core::tracking::TimedExecution timer =
        rtk::core::tracking::TimedExecution::start();
    rtk::Command cmd = git_cmd(global_args);
    cmd.args(passthrough_args);
    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git log"));
    rtk::io::print("{}", result.stdout);
    if (!rtk::str::trim(result.stderr).empty()) {
      rtk::io::eprint("{}", result.stderr);
    }
    timer.track(tracked, rtk::core::tracking::passthrough_label(tracked), result.stdout,
                result.stdout);
    // Asked whenever git ran the walk, and never skipped on empty output. A walk git refused is
    // owed nothing, and the probe cannot be asked about it. A `-h` ran no walk either.
    if (!refused_by_git(result.exit_code) && !asks_for_usage(tokens)) {
      const std::optional<bool> exceeds =
          walk_exceeds_limit(global_args, args, tokens, DEFAULT_LOG_LIMIT);
      if (exceeds == std::optional<bool>(true)) {
        rtk::io::eprintln("{}", cap_notice(DEFAULT_LOG_LIMIT, "commits"));
      }
    }
    if (!result.success()) {
      return result.exit_code;
    }
    return 0;
  }

  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  // Check if user provided format flags
  const bool has_format_flag = chosen_log_format(tokens) != nullptr;

  // Check if user provided limit flag (-N, -n N, --max-count=N, --max-count N)
  const bool has_limit = has_limit_flag(tokens);

  // Determine limit: respect user's explicit -N flag, use sensible defaults otherwise.
  size_t limit = DEFAULT_LOG_LIMIT;
  bool user_set_limit = false;
  if (has_limit) {
    limit = parse_limit_from_tokens(tokens).value_or(10);
    user_set_limit = true;
  } else if (has_format_flag) {
    // --oneline / --pretty without -N: user wants compact output, allow more
    limit = COMPACT_LOG_LIMIT;
  }

  // One commit more than will be shown, so the run answers for itself whether the cap cut and no
  // second walk of the history is needed to find out.
  const bool reads_lines = prints_one_line_per_commit(tokens);
  const bool overfetch = !has_limit && (!has_format_flag || reads_lines) &&
                         fetches_one_past_the_limit(global_args, rtk::core::user_env::var, tokens);

  const auto log_command = [&](bool overfetched) {
    rtk::Command cmd = git_cmd(global_args);
    cmd.arg("log");
    // Apply RTK defaults only if user didn't specify them. Use %b (body) to preserve first line
    // of commit body for agent context (BREAKING CHANGE, Closes #xxx, design notes).
    if (!has_format_flag) {
      const std::string_view start = overfetched ? LOG_ENTRY_START_SPEC : std::string_view();
      cmd.arg(fmt::format("--pretty=format:{}%h %s (%ar) <%an>%n%b%n{}", start,
                          LOG_ENTRY_MARKER));
    }
    if (!has_limit) {
      cmd.arg(fmt::format("-{}", limit + (overfetched ? 1u : 0u)));
    }
    // Don't add --no-merges if user explicitly requested merges or an exact count (-n N /
    // --max-count).
    if (!log_wants_merges(tokens) && !has_limit) {
      cmd.arg("--no-merges");
    }
    cmd.args(args);
    return cmd;
  };

  rtk::Command overfetched = log_command(overfetch);
  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(overfetched).context("Failed to run git log"));

  // The commit past the limit was fetched to answer one question and is not part of the walk the
  // user asked for, so everything downstream works from the run without it.
  std::optional<LogWindow> window;
  if (overfetch && result.success()) {
    window = reads_lines ? oneline_window(result.stdout, limit)
                         : std::optional<LogWindow>(entries_window(result.stdout, limit,
                                                                   wants_graph(tokens)));
    if (!window.has_value()) {
      rtk::Command limited = log_command(false);
      result = RTK_TRY(
          rtk::core::stream::exec_capture(limited).context("Failed to run git log"));
    }
  }

  if (!result.success()) {
    rtk::io::eprintln("{}", result.stderr);
    return result.exit_code;
  }

  if (verbose > 0) {
    rtk::io::eprintln("Git log output:");
  }
  const std::string_view shown_raw =
      window.has_value() ? std::string_view(window->shown) : std::string_view(result.stdout);
  const std::optional<bool> past_window =
      window.has_value() ? std::optional<bool>(window->past) : std::nullopt;

  // A format the user chose is shown line by line, each line cut to width.
  const std::optional<std::vector<std::string>> user_lines =
      has_format_flag ? std::optional<std::vector<std::string>>(
                            format_user_log_lines(shown_raw, log_line_width(user_set_limit)))
                      : std::nullopt;

  // Post-process: truncate long messages, cap lines only if RTK set the default
  std::string filtered;
  if (user_lines.has_value()) {
    filtered = rtk::str::join(shown_user_log_lines(*user_lines, limit, user_set_limit), "\n");
  } else {
    filtered = filter_log_output(shown_raw, limit, user_set_limit);
  }
  filtered = std::string(rtk::core::guard::never_worse(shown_raw, filtered));

  std::optional<std::string> notice;
  std::optional<std::string> hint;
  if (!user_set_limit) {
    const std::optional<LogCut> cut =
        filtered_log_cut(global_args, args, tokens, result.stdout, limit, user_lines, past_window);
    if (cut.has_value()) {
      if (std::holds_alternative<LogCut::Commits>(cut->value)) {
        notice = cap_notice(limit, "commits");
      } else {
        // RTK holds the lines it cut and stores them for recall. The hint closes the output,
        // where the agent finds it.
        std::string walk = user_lines.has_value() ? rtk::str::join(*user_lines, "\n")
                                                  : std::string();
        walk.push_back('\n');
        const std::optional<std::string> stored =
            rtk::core::tee::force_tee_tail_hint(walk, "git-log", limit + 1);
        if (stored.has_value()) {
          hint = stored;
          // Commits past the ones git was asked for are not among the lines stored, so those
          // still get the commit notice.
          if (filtered_walk_exceeds(global_args, args, tokens, limit)) {
            notice = cap_notice(limit, "commits");
          }
        } else {
          // Recall is off or could not store the lines, so the only way back to what was cut is
          // git itself.
          notice = cap_notice(limit, "lines");
        }
      }
    }
  }

  // The hint is weighed with the lines it closes.
  std::string shown;
  if (hint.has_value()) {
    shown = rtk::core::runner::emit_guarded(fmt::format("{}\n", filtered), hint, shown_raw);
  } else {
    rtk::io::println("{}", filtered);
    shown = filtered;
  }
  if (notice.has_value()) {
    rtk::io::eprintln("{}", *notice);
  }

  timer.track(tracked, fmt::format("rtk {}", tracked), shown_raw, shown);

  return 0;
}

// ── the remaining `git log` helpers ─────────────────────────────────────────

/// The token kinds `--pretty`/`--format`/`--oneline` are read with.
bool has_limit_flag(const TokenList& tokens) {
  for (const Token& t : tokens) {
    if (is_numeric_count(t)) return true;
    // `-n` only counts if it actually captured a value -- clustered with another short flag (its
    // solo-only spec refuses to link a value there), it's just an inert letter.
    if (t.is(MAX_COUNT) && (t.kind == TokenKind::Long || t.value(tokens).has_value())) {
      return true;
    }
  }
  return false;
}

/// True for the `-N` count shorthand (`-20`), which the tokenizer keeps as one `Short` token.
bool is_numeric_count(const Token& token) {
  return token.kind == TokenKind::Short && arg::is_digit_run(token.text);
}

std::optional<size_t> parse_limit_from_tokens(const TokenList& tokens) {
  for (const Token& token : tokens) {
    std::optional<std::string_view> value;
    if (token.is(MAX_COUNT)) {
      value = token.value(tokens);
    } else if (is_numeric_count(token)) {
      // -20 (combined digit form): the token itself is the count, and no declared flag.
      value = token.text;
    }
    if (value.has_value()) {
      const std::optional<size_t> parsed = rtk::str::parse<size_t>(*value);
      if (parsed.has_value()) return parsed;
    }
  }
  return std::nullopt;
}

/// The width a log line is cut to: wider under a count the user set, so a commit keeps the
/// context an LLM needs.
size_t log_line_width(bool user_set_limit) { return user_set_limit ? 120 : LOG_LINE_WIDTH; }

/// The lines of a user-chosen format as they are shown: each cut to `width`.
std::vector<std::string> format_user_log_lines(std::string_view output, size_t width) {
  std::vector<std::string> out;
  for (const std::string_view line : rtk::str::lines(output)) {
    out.push_back(truncate_line(line, width));
  }
  return out;
}

/// The lines of a user-chosen format that are printed: all of them under a count the user set,
/// the first `limit` otherwise.
std::vector<std::string> shown_user_log_lines(const std::vector<std::string>& lines, size_t limit,
                                              bool user_set_limit) {
  if (user_set_limit) return lines;
  const size_t n = lines.size() < limit ? lines.size() : limit;
  return std::vector<std::string>(lines.begin(), lines.begin() + static_cast<ptrdiff_t>(n));
}

/// Truncate a single line to `width` characters, appending "..." if needed
std::string truncate_line(std::string_view line, size_t width) {
  if (rtk::str::char_count(line) > width) {
    return fmt::format("{}...", rtk::str::take_chars(line, width - 3));
  }
  return std::string(line);
}

bool log_wants_raw_shape(const Token& token, const TokenList& tokens) {
  const Flag* flag = token.flag();
  // Every `--diff-merges` format but `off`/`none` emits a patch (git 2.53), and log's
  // one-line-per-commit compaction cannot represent one.
  if (flag != nullptr && flag->same_declaration(DIFF_MERGES)) {
    const std::optional<std::string_view> value = token.value(tokens);
    if (!value.has_value()) return false;
    return !(*value == "none" || *value == "off");
  }
  return token.is_one_of(LOG_RAW_SHAPES);
}

/// Whether `git diff`'s arguments ask for a raw output shape: `show`'s, plus `--quiet`.
bool diff_wants_raw_shape(const TokenList& tokens) {
  for (const Token& t : tokens) {
    if (t.is(DIFF_QUIET) || show_wants_raw_shape(t, tokens)) return true;
  }
  return false;
}

bool show_wants_raw_shape(const Token& token, const TokenList& tokens) {
  const Flag* flag = token.flag();
  // `-c` stays raw: it is the combined-diff form of `--cc`. `--dd` is a first-parent patch, one
  // marker column, which is the default output with the merge's parent chosen.
  if (flag != nullptr && (flag->same_declaration(DD) || flag->same_declaration(PATCH) || flag->same_declaration(PATCH_U) || flag->same_declaration(UNIFIED))) {
    return false;
  }
  // Only `--diff-merges`' combined formats produce the two marker columns `compact_diff`
  // misreads.
  if (flag != nullptr && flag->same_declaration(DIFF_MERGES)) {
    const std::optional<std::string_view> value = token.value(tokens);
    if (!value.has_value()) return false;
    return *value == "c" || *value == "cc" || *value == "combined" || *value == "dense-combined";
  }
  if (token.is_one_of(SHOW_RAW_SHAPES)) return true;
  return log_wants_raw_shape(token, tokens);
}

// ── `#[cfg(test)]` helpers of the production file ───────────────────────────

#ifdef RTK_TEST
std::vector<std::string> real_flag_args(const std::vector<std::string>& args) {
  std::vector<std::string> out;
  for (const Token& t : tokenize_log_args(args)) {
    if (t.kind == TokenKind::Long || t.kind == TokenKind::Short) out.emplace_back(t.text);
  }
  return out;
}

/// Test-only convenience wrapper.
bool requests_raw_log_output(const std::vector<std::string>& args) {
  const TokenList tokens = tokenize_log_args(args);
  for (const Token& t : tokens) {
    if (log_wants_raw_shape(t, tokens)) return true;
  }
  return false;
}

/// Parse the user-specified limit from git log args. `run_log` shares a single tokenization via
/// [`parse_limit_from_tokens`] instead; this convenience wrapper exists for tests.
std::optional<size_t> parse_user_limit(const std::vector<std::string>& args) {
  return parse_limit_from_tokens(tokenize_log_args(args));
}
#endif

// ── git status ──────────────────────────────────────────────────────────────

}  // namespace detail

std::string format_status_output(std::string_view porcelain) {
  return detail::format_status_inner(porcelain, nullptr);
}

std::string format_status_output_detached(std::string_view porcelain,
                                          std::string_view detached_ref) {
  const std::string detached(detached_ref);
  return detail::format_status_inner(porcelain, &detached);
}

/// Compacted `git log` output for RTK's injected `---END---` format.
std::string filter_log_output(std::string_view output, size_t limit, bool user_set_limit) {
  const size_t truncate_width = detail::log_line_width(user_set_limit);

  // RTK injected format: split output into commit blocks separated by ---END---
  const std::vector<std::string_view> commits = rtk::str::split(output, detail::LOG_ENTRY_MARKER);
  const size_t max_commits = user_set_limit ? commits.size() : limit;

  std::vector<std::string> result;
  for (size_t i = 0; i < commits.size() && i < max_commits; i++) {
    const std::string_view block = rtk::str::trim(commits[i]);
    if (block.empty()) {
      continue;
    }
    const std::vector<std::string_view> block_lines = rtk::str::lines(block);
    // First line is the header: hash subject (date) <author>
    if (block_lines.empty()) {
      continue;
    }
    const std::string header = detail::truncate_line(rtk::str::trim(block_lines.front()),
                                                     truncate_width);
    // Remaining lines are the body — keep up to 3 non-empty, non-trailer lines
    std::vector<std::string_view> all_body_lines;
    for (size_t line = 1; line < block_lines.size(); line++) {
      const std::string_view trimmed = rtk::str::trim(block_lines[line]);
      if (trimmed.empty() || rtk::str::starts_with(trimmed, "Signed-off-by:") ||
          rtk::str::starts_with(trimmed, "Co-authored-by:")) {
        continue;
      }
      all_body_lines.push_back(trimmed);
    }
    const size_t body_omitted =
        all_body_lines.size() > 3 ? all_body_lines.size() - 3 : 0;
    const size_t shown = all_body_lines.size() < 3 ? all_body_lines.size() : 3;

    if (shown == 0) {
      result.push_back(header);
    } else {
      std::string entry = header;
      for (size_t line = 0; line < shown; line++) {
        entry.append(
            fmt::format("\n  {}", detail::truncate_line(all_body_lines[line], truncate_width)));
      }
      if (body_omitted > 0) {
        entry.append(fmt::format("\n  [+{} lines omitted]", body_omitted));
      }
      result.push_back(entry);
    }
  }

  return std::string(rtk::str::trim(rtk::str::join(result, "\n")));
}

namespace detail {

std::string format_status_inner(std::string_view porcelain, const std::string* detached) {
  std::vector<std::string_view> lines;
  for (const std::string_view line : rtk::str::lines(porcelain)) {
    if (!rtk::str::trim(line).empty()) lines.push_back(line);
  }

  if (lines.empty()) {
    return "Clean working tree";
  }

  std::vector<std::string> output;

  const std::string_view branch_line = lines.front();
  if (rtk::str::starts_with(branch_line, "##")) {
    const std::string_view branch = rtk::str::trim_start_matches(branch_line, "## ");
    const std::string display = detached != nullptr ? *detached : std::string(branch);
    output.push_back(fmt::format("* {}", display));
  } else {
    output.push_back(std::string(branch_line));
  }

  for (size_t i = 1; i < lines.size(); i++) {
    output.emplace_back(lines[i]);
  }

  if (lines.size() == 1 && rtk::str::starts_with(lines[0], "##")) {
    output.push_back("clean — nothing to commit");
  }

  return rtk::str::join(output, "\n");
}

/// `GitStatusState::summary`: the one line each in-progress state renders as.
std::string_view status_summary(GitStatusState state) {
  switch (state) {
    case GitStatusState::Rebase:
      return "rebase in progress";
    case GitStatusState::MergeConflicts:
      return "merge in progress. unresolved conflicts";
    case GitStatusState::MergeReadyToCommit:
      return "merge in progress. no conflicts";
    case GitStatusState::CherryPick:
      return "cherry-pick in progress";
    case GitStatusState::Revert:
      return "revert in progress";
    case GitStatusState::Bisect:
      return "bisect in progress";
    case GitStatusState::Am:
      return "am session in progress";
    case GitStatusState::SparseCheckout:
      return "sparse checkout enabled";
  }
  return "";
}

std::optional<GitStatusState> detect_status_state(std::string_view line) {
  if (rtk::str::contains(line, "All conflicts fixed but you are still merging")) {
    return GitStatusState::MergeReadyToCommit;
  }
  if (rtk::str::contains(line, "You have unmerged paths")) {
    return GitStatusState::MergeConflicts;
  }
  if (rtk::str::contains(line, "You are currently cherry-picking")) {
    return GitStatusState::CherryPick;
  }
  if (rtk::str::contains(line, "You are currently reverting")) {
    return GitStatusState::Revert;
  }
  if (rtk::str::contains(line, "You are currently bisecting")) {
    return GitStatusState::Bisect;
  }
  if (rtk::str::contains(line, "You are in the middle of an am session")) {
    return GitStatusState::Am;
  }
  if (rtk::str::contains(line, "You are in a sparse checkout")) {
    return GitStatusState::SparseCheckout;
  }
  if (contains_any(line, REBASE_INDICATORS)) {
    return GitStatusState::Rebase;
  }
  return std::nullopt;
}

/// `git status --porcelain -b` (compact mode) omits the state header for rebase/merge/
/// cherry-pick/etc, so an in-progress rebase can look like a clean status. Extracts a compact
/// summary of that state from plain `git status` output instead.
std::optional<std::string> extract_state_header(std::string_view raw) {
  for (const std::string_view line : rtk::str::lines(raw)) {
    const std::string_view stripped = rtk::str::trim(line);

    bool stopper = false;
    for (const std::string_view s : STATUS_STOPPERS) {
      if (rtk::str::starts_with(stripped, s)) stopper = true;
    }
    if (stopper) break;

    if (const std::optional<GitStatusState> state = detect_status_state(stripped)) {
      return std::string(status_summary(*state));
    }
  }

  return std::nullopt;
}

/// Porcelain `-b` collapses a detached HEAD to the opaque `## HEAD (no branch)`, which can be
/// misread as a branch literally named `HEAD`.
std::optional<std::string> extract_detached_head(std::string_view raw) {
  for (const std::string_view line : rtk::str::lines(raw)) {
    const std::string_view trimmed = rtk::str::trim(line);
    if (rtk::str::starts_with(trimmed, "HEAD detached ")) return std::string(trimmed);
  }
  return std::nullopt;
}

/// Minimal filtering for git status with user-provided args
std::string filter_status_with_args(std::string_view output) {
  std::vector<std::string> result;

  for (const std::string_view line : rtk::str::lines(output)) {
    const std::string_view trimmed = rtk::str::trim(line);

    // Skip empty lines
    if (trimmed.empty()) {
      continue;
    }

    // Skip git hints - can appear at start or within line
    if (rtk::str::starts_with(trimmed, "(use \"git") ||
        rtk::str::starts_with(trimmed, "(create/copy files") ||
        rtk::str::contains(trimmed, "(use \"git add") ||
        rtk::str::contains(trimmed, "(use \"git restore")) {
      continue;
    }

    result.emplace_back(line);
  }

  if (result.empty()) {
    return "ok";
  }
  return rtk::str::join(result, "\n");
}

rtk::Result<int32_t> run_status(const std::vector<std::string>& args, uint8_t verbose,
                                const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();
  const std::string tracked =
      rtk::core::shell::with_args("git status", rtk::core::shell::display_args(args));

  // Keep a narrow compact path for no-arg status and branch/short-only flags. More complex
  // explicit args still use the existing minimal-filter path.
  if (!uses_compact_status_path(args)) {
    rtk::Command cmd = build_status_command(args, global_args);
    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git status"));

    if (!result.success()) {
      if (!rtk::str::trim(result.stderr).empty()) {
        rtk::io::eprint("{}", result.stderr);
      }
      timer.track(tracked, fmt::format("rtk {}", tracked), result.stdout, result.stdout);
      return result.exit_code;
    }

    if (verbose > 0 || !result.stderr.empty()) {
      rtk::io::eprint("{}", result.stderr);
    }

    // Apply minimal filtering: strip ANSI, remove hints, empty lines
    std::string filtered = filter_status_with_args(result.stdout);
    filtered = std::string(rtk::core::guard::never_worse(result.stdout, filtered));
    rtk::io::print("{}", filtered);

    timer.track(tracked, fmt::format("rtk {}", tracked), result.stdout, filtered);

    return 0;
  }

  rtk::Command raw_cmd = git_cmd_c_locale(global_args);
  raw_cmd.arg("status");
  raw_cmd.args(args);
  const rtk::Result<rtk::core::stream::CaptureResult> raw_captured =
      rtk::core::stream::exec_capture(raw_cmd);
  const std::string raw_output = raw_captured.is_ok() ? raw_captured.value().stdout : std::string();

  rtk::Command cmd = build_status_command(args, global_args);
  const rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git status"));

  if (!result.success()) {
    const std::string message = rtk::str::contains(result.stderr, "not a git repository")
                                    ? std::string("Not a git repository")
                                    : std::string(rtk::str::trim(result.stderr));
    if (!message.empty()) {
      rtk::io::eprintln("{}", message);
    }
    const std::string_view shown = rtk::core::guard::never_worse(raw_output, message);
    timer.track(tracked, fmt::format("rtk {}", tracked), raw_output, shown);
    return result.exit_code;
  }

  std::string formatted;
  if (const std::optional<std::string> detached_ref = extract_detached_head(raw_output)) {
    formatted = format_status_output_detached(result.stdout, *detached_ref);
  } else {
    formatted = format_status_output(result.stdout);
  }

  // Surface in-progress state (rebase/merge/cherry-pick/bisect/am) from the plain-status output
  // we already captured for tracking. Porcelain omits it and hiding it misleads the user.
  std::string final_output;
  if (const std::optional<std::string> state = extract_state_header(raw_output)) {
    final_output = fmt::format("{}\n{}", *state, formatted);
  } else {
    final_output = formatted;
  }

  const std::string_view shown = rtk::core::guard::never_worse(raw_output, final_output);
  rtk::io::println("{}", shown);

  timer.track(tracked, fmt::format("rtk {}", tracked), raw_output, shown);

  return 0;
}

// ── git add ────────────────────────────────────────────────────────────────

rtk::Result<int32_t> run_add(const std::vector<std::string>& args, uint8_t verbose,
                             const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();

  rtk::Command cmd = git_cmd(global_args);
  cmd.arg("add");

  // Pass all arguments directly to git (flags like -A, -p, --all, etc.)
  if (args.empty()) {
    cmd.arg(".");
  } else {
    for (const std::string& arg : args) {
      cmd.arg(arg);
    }
  }

  const rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git add"));

  if (verbose > 0) {
    rtk::io::eprintln("git add executed");
  }

  const std::string raw_output = fmt::format("{}\n{}", result.stdout, result.stderr);

  if (result.success()) {
    // Count what was added
    rtk::Command stat_cmd = git_cmd(global_args);
    stat_cmd.args({"diff", "--cached", "--stat", "--shortstat"});
    const rtk::core::stream::CaptureResult stat_result =
        RTK_TRY(rtk::core::stream::exec_capture(stat_cmd)
                    .context("Failed to check staged files"));

    // Mirror git's own behaviour: a no-op `git add` is silent. Emitting a generic "ok" here is
    // misleading -- an agent can't tell "staged N files" from "staged nothing" when both print
    // "ok".
    std::string compact;
    if (rtk::str::trim(stat_result.stdout).empty()) {
      compact = std::string();
    } else {
      // Parse "1 file changed, 5 insertions(+)" format
      const std::vector<std::string_view> stat_lines = rtk::str::lines(stat_result.stdout);
      const std::string_view short_line =
          stat_lines.empty() ? std::string_view() : rtk::str::trim(stat_lines.back());
      compact = short_line.empty() ? std::string("ok") : fmt::format("ok {}", short_line);
    }

    if (!compact.empty()) {
      rtk::io::println("{}", compact);
    } else if (!rtk::str::trim(result.stderr).empty()) {
      // Nothing staged, but git had something to say about why (`git add --` answers "Nothing
      // specified, nothing added" with a hint). Printing neither leaves the agent unable to tell
      // that from a crash.
      rtk::io::eprintln("{}", rtk::str::trim(result.stderr));
    }

    const std::string add_tracked =
        rtk::core::shell::with_args("git add", rtk::core::shell::display_args(args));
    timer.track(add_tracked, fmt::format("rtk {}", add_tracked), raw_output, compact);
  } else {
    rtk::io::eprintln("FAILED: git add");
    if (!rtk::str::trim(result.stderr).empty()) {
      rtk::io::eprintln("{}", result.stderr);
    }
    if (!rtk::str::trim(result.stdout).empty()) {
      rtk::io::eprintln("{}", result.stdout);
    }
    return result.exit_code;
  }

  return 0;
}

// ── git commit ─────────────────────────────────────────────────────────────

rtk::Command build_commit_command(const std::vector<std::string>& args,
                                  const std::vector<std::string>& global_args) {
  rtk::Command cmd = git_cmd(global_args);
  cmd.arg("commit");
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }
  return cmd;
}

/// Parse the first line of `git commit` success output and return a compact token.
std::string parse_commit_output(std::string_view line) {
  // Locate the brackets rather than assume the line starts with '[': git prints hook output
  // first, and slicing from byte 1 would panic on a multi-byte leading character.
  const std::optional<size_t> open = rtk::str::find(line, U'[');
  const std::optional<size_t> bracket_end = rtk::str::find(line, U']');
  if (!open.has_value() || !bracket_end.has_value()) {
    return "ok";
  }
  if (*open >= *bracket_end) {
    return "ok";
  }

  const std::string_view bracket_content = rtk::str::slice(line, *open + 1, *bracket_end);
  const std::vector<std::string_view> words = rtk::str::split_whitespace(bracket_content);
  const std::string_view hash = words.empty() ? std::string_view() : words.back();
  if (rtk::str::char_count(hash) >= 7) {
    return fmt::format("ok {}", rtk::str::take_chars(hash, 7));
  }
  return "ok";
}

/// Classify a `git commit` result.
CommitOutcome classify_commit_outcome(bool success, std::string_view stdout_, int32_t exit_code) {
  if (success) {
    // Extract commit hash from output
    const std::vector<std::string_view> lines = rtk::str::lines(stdout_);
    const std::string compact =
        lines.empty() ? std::string("ok") : parse_commit_output(lines.front());
    return CommitOutcomeVariants::Ok{compact};
  }
  return CommitOutcomeVariants::Failed{exit_code};
}

rtk::Result<int32_t> run_commit(const std::vector<std::string>& args, uint8_t verbose,
                                const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();

  const std::string original_cmd =
      rtk::core::shell::with_args("git commit", rtk::core::shell::display_args(args));

  if (verbose > 0) {
    rtk::io::eprintln("{}", original_cmd);
  }

  // stdin is inherited so an interactive editor, GPG passphrase prompt or credential helper
  // still reaches the terminal.
  rtk::Command cmd = build_commit_command(args, global_args);
  const rtk::core::stream::CaptureResult captured =
      RTK_TRY(rtk::core::stream::exec_capture_stdin(cmd).context("Failed to run git commit"));
  const std::string& stdout_ = captured.stdout;
  const std::string& stderr_ = captured.stderr;
  const int32_t exit_code = captured.exit_code;
  const std::string raw_output = fmt::format("{}\n{}", stdout_, stderr_);

  const CommitOutcome outcome = classify_commit_outcome(exit_code == 0, stdout_, exit_code);
  if (std::holds_alternative<CommitOutcomeVariants::Ok>(outcome)) {
    const std::string& compact = std::get<CommitOutcomeVariants::Ok>(outcome).value;
    rtk::io::println("{}", compact);
    timer.track(original_cmd, "rtk git commit", raw_output, compact);
    return 0;
  }
  const int32_t code = std::get<CommitOutcomeVariants::Failed>(outcome).code;
  if (!rtk::str::trim(stderr_).empty()) {
    rtk::io::eprint("{}", stderr_);
  }
  if (!rtk::str::trim(stdout_).empty()) {
    rtk::io::eprint("{}", stdout_);
  }
  timer.track(original_cmd, "rtk git commit", raw_output, raw_output);
  return code;
}

// ── git checkout ───────────────────────────────────────────────────────────

rtk::Result<int32_t> run_checkout(const std::vector<std::string>& args, uint8_t verbose,
                                  const std::vector<std::string>& global_args) {
  if (verbose > 0) {
    rtk::io::eprintln("git checkout");
  }

  // The user's locale, per git_cmd_c_locale's own contract: this child's stderr is shown verbatim
  // on failure. When the English "Switched to branch ..." scan misses, the args-based fallback
  // below still names the branch.
  rtk::Command cmd = git_cmd(global_args);
  cmd.arg("checkout");
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  const std::string args_display = rtk::core::shell::display_args(args);
  const std::vector<std::string> args_for_filter = args;
  return rtk::core::runner::run_filtered_with_exit(
      cmd, "git checkout", args_display,
      [args_for_filter](std::string_view raw, int32_t exit_code) {
        return format_checkout_output(args_for_filter, raw, exit_code);
      },
      rtk::core::runner::RunOptions::with_tee("git_checkout"));
}

std::string format_checkout_output(const std::vector<std::string>& args, std::string_view raw,
                                   int32_t exit_code) {
  if (exit_code == 0) {
    return format_checkout_success(args, raw);
  }
  return filter_checkout_failure(raw);
}

std::string format_checkout_success(const std::vector<std::string>& args, std::string_view raw) {
  const std::vector<Token> tokens = arg::tokenize_grammar(args, CHECKOUT_GRAMMAR);

  if (const std::optional<size_t> restored = checkout_restored_count(tokens)) {
    return fmt::format("ok {} {}", *restored,
                       pluralize(*restored, "file restored", "files restored"));
  }
  for (const std::string_view untrimmed : rtk::str::lines(raw)) {
    const std::string_view line = rtk::str::trim(untrimmed);
    if (const std::optional<std::string_view> branch =
            quoted_suffix(line, "Switched to a new branch ")) {
      return fmt::format("ok {} (new)", *branch);
    }
    if (const std::optional<std::string_view> branch = quoted_suffix(line, "Switched to branch ")) {
      return fmt::format("ok {}", *branch);
    }
    if (const std::optional<std::string_view> branch = quoted_suffix(line, "Already on ")) {
      return fmt::format("ok {}", *branch);
    }
    if (const std::optional<std::string_view> rest = rtk::str::strip_prefix(line, "HEAD is now at ")) {
      const std::vector<std::string_view> words = rtk::str::split_whitespace(*rest);
      const std::string_view hash = words.empty() ? std::string_view("HEAD") : words.front();
      return fmt::format("ok HEAD {}", hash);
    }
    if (rtk::str::starts_with(line, "Updated ") && rtk::str::contains(line, " path")) {
      return fmt::format("ok {}", rtk::str::to_ascii_lowercase(line));
    }
  }

  // Both of these are the fallback for when the scan above misses, never a short-circuit past it:
  // `-B` creates *or* resets, and only git knows which happened.
  if (const std::optional<std::string_view> branch = checkout_new_branch_arg(tokens)) {
    return fmt::format("ok {} (new)", *branch);
  }
  if (const std::optional<std::string_view> branch = checkout_reset_branch_arg(tokens)) {
    return fmt::format("ok {}", *branch);
  }
  if (const std::optional<std::string_view> branch = checkout_branch_arg(tokens)) {
    return fmt::format("ok {}", *branch);
  }

  return "ok";
}

std::optional<size_t> checkout_restored_count(const TokenList& tokens) {
  const std::optional<size_t> separator = arg::dashdash_index(tokens);
  if (!separator.has_value()) return std::nullopt;
  size_t count = 0;
  for (size_t i = *separator + 1; i < tokens.size(); i++) {
    if (!tokens[i].text.empty()) count += 1;
  }
  if (count > 0) return count;
  return std::nullopt;
}

std::optional<std::string_view> checkout_new_branch_arg(const TokenList& tokens) {
  for (const Token& t : tokens) {
    const Flag* flag = t.flag();
    if (flag != nullptr && (flag->same_declaration(NEW_BRANCH) || flag->same_declaration(ORPHAN))) return t.value(tokens);
  }
  return std::nullopt;
}

std::optional<std::string_view> checkout_reset_branch_arg(const TokenList& tokens) {
  for (const Token& t : tokens) {
    if (t.is(RESET_BRANCH)) return t.value(tokens);
  }
  return std::nullopt;
}

std::optional<std::string_view> checkout_branch_arg(const TokenList& tokens) {
  if (arg::has_dashdash(tokens)) {
    return std::nullopt;
  }
  for (const Token& t : tokens) {
    // A bare `-` is git's "the branch I was on before", not a branch name to echo back.
    if (t.is_free_positional() && t.text != "-") return t.text;
  }
  return std::nullopt;
}

std::optional<std::string_view> quoted_suffix(std::string_view line, std::string_view prefix) {
  const std::optional<std::string_view> rest = rtk::str::strip_prefix(line, prefix);
  if (!rest.has_value()) return std::nullopt;
  const std::optional<std::string_view> opened = rtk::str::strip_prefix(*rest, U'\'');
  if (!opened.has_value()) return std::nullopt;
  return rtk::str::strip_suffix(*opened, U'\'');
}

std::string_view pluralize(size_t count, std::string_view singular, std::string_view plural) {
  return count == 1 ? singular : plural;
}

std::string filter_checkout_failure(std::string_view raw) {
  std::vector<std::string> important;
  bool in_file_list = false;

  for (const std::string_view untrimmed : rtk::str::lines(raw)) {
    const std::string_view trimmed = rtk::str::trim(untrimmed);
    if (trimmed.empty()) {
      continue;
    }

    const bool is_header = rtk::str::starts_with(trimmed, "error:") ||
                           rtk::str::starts_with(trimmed, "fatal:") ||
                           rtk::str::starts_with(trimmed, "CONFLICT");

    if (is_header) {
      in_file_list = rtk::str::contains(trimmed, "following") &&
                     rtk::str::contains(trimmed, "files") && rtk::str::ends_with(trimmed, U':');
      important.emplace_back(trimmed);
      continue;
    }

    if (in_file_list) {
      if (rtk::str::starts_with(trimmed, "Please ") || rtk::str::starts_with(trimmed, "Aborting")) {
        in_file_list = false;
      } else if (rtk::str::starts_with(untrimmed, U' ') ||
                 rtk::str::starts_with(untrimmed, U'\t')) {
        // `line.starts_with(char::is_whitespace)`
        important.emplace_back(untrimmed);
        continue;
      }
    }

    if (rtk::str::starts_with(trimmed, "Aborting")) {
      important.emplace_back(trimmed);
    }
  }

  if (important.empty()) {
    return std::string(rtk::str::trim(raw));
  }
  return rtk::str::join(important, "\n");
}

// ── git push ───────────────────────────────────────────────────────────────

bool GitPushLineHandler::should_skip(std::string_view line) {
  if (line.empty()) {
    return true;
  }
  const std::string_view trimmed = rtk::str::trim_start(line);
  for (const std::string_view p : GIT_PUSH_NOISE_PREFIXES) {
    if (rtk::str::starts_with(trimmed, p)) return true;
  }
  return false;
}

void GitPushLineHandler::observe_line(std::string_view line) {
  if (rtk::str::contains(line, "Everything up-to-date")) {
    up_to_date = true;
  }
  if (!pushed_ref.has_value()) {
    if (const std::optional<size_t> idx = rtk::str::find(line, " -> ")) {
      const std::string_view after = rtk::str::slice(line, *idx + 4);
      const std::vector<std::string_view> words = rtk::str::split_whitespace(after);
      if (!words.empty()) pushed_ref = std::string(words.front());
    }
  }
}

std::optional<std::string> GitPushLineHandler::format_summary(int32_t exit_code,
                                                             std::string_view /*raw*/) const {
  if (exit_code != 0) {
    return std::nullopt;
  }
  std::string summary;
  if (up_to_date) {
    summary = "ok (up-to-date)";
  } else if (pushed_ref.has_value()) {
    summary = fmt::format("ok {}", *pushed_ref);
  } else {
    summary = "ok";
  }
  return fmt::format("{}\n", summary);
}

rtk::Result<int32_t> run_push(const std::vector<std::string>& args, uint8_t verbose,
                              const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("git push");
  }

  rtk::Command cmd = git_cmd(global_args);
  cmd.arg("push");
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  const std::string cmd_label =
      rtk::core::shell::with_args("git push", rtk::core::shell::display_args(args));
  std::unique_ptr<rtk::core::stream::StreamFilter> filter =
      std::make_unique<rtk::core::stream::LineStreamFilter<GitPushLineHandler>>(
          GitPushLineHandler());
  const rtk::core::stream::StreamResult result = RTK_TRY(
      rtk::core::stream::run_streaming(cmd, rtk::core::stream::StdinMode::Inherit(),
                                       rtk::core::stream::FilterMode::Streaming(std::move(filter)))
          .context("Failed to run git push"));

  timer.track(cmd_label, fmt::format("rtk {}", cmd_label), result.raw, result.filtered);

  return result.exit_code;
}

// ── git pull ───────────────────────────────────────────────────────────────

rtk::Result<int32_t> run_pull(const std::vector<std::string>& args, uint8_t verbose,
                              const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("git pull");
  }

  rtk::Command cmd = git_cmd(global_args);
  cmd.arg("pull");
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  const rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git pull"));

  const std::string raw_output = fmt::format("{}\n{}", result.stdout, result.stderr);

  if (result.success()) {
    std::string compact;
    if (rtk::str::contains(result.stdout, "Already up to date") ||
        rtk::str::contains(result.stdout, "Already up-to-date")) {
      compact = "ok (up-to-date)";
    } else {
      // Count files changed
      long files = 0;
      long insertions = 0;
      long deletions = 0;

      for (const std::string_view line : rtk::str::lines(result.stdout)) {
        if (rtk::str::contains(line, "file") && rtk::str::contains(line, "changed")) {
          // Parse "3 files changed, 10 insertions(+), 2 deletions(-)"
          for (const std::string_view piece : rtk::str::split(line, U',')) {
            const std::string_view part = rtk::str::trim(piece);
            if (rtk::str::contains(part, "file")) {
              const std::vector<std::string_view> words = rtk::str::split_whitespace(part);
              if (!words.empty()) files = rtk::str::parse<long>(words.front()).value_or(0);
            } else if (rtk::str::contains(part, "insertion")) {
              const std::vector<std::string_view> words = rtk::str::split_whitespace(part);
              if (!words.empty()) insertions = rtk::str::parse<long>(words.front()).value_or(0);
            } else if (rtk::str::contains(part, "deletion")) {
              const std::vector<std::string_view> words = rtk::str::split_whitespace(part);
              if (!words.empty()) deletions = rtk::str::parse<long>(words.front()).value_or(0);
            }
          }
        }
      }

      if (files > 0) {
        compact = fmt::format("ok {} files +{} -{}", files, insertions, deletions);
      } else {
        compact = "ok";
      }
    }

    rtk::io::println("{}", compact);

    const std::string tracked =
        rtk::core::shell::with_args("git pull", rtk::core::shell::display_args(args));
    timer.track(tracked, fmt::format("rtk {}", tracked), raw_output, compact);
  } else {
    rtk::io::eprintln("FAILED: git pull");
    if (!rtk::str::trim(result.stderr).empty()) {
      rtk::io::eprintln("{}", result.stderr);
    }
    if (!rtk::str::trim(result.stdout).empty()) {
      rtk::io::eprintln("{}", result.stdout);
    }
    return result.exit_code;
  }

  return 0;
}

// ── git branch ─────────────────────────────────────────────────────────────

rtk::Result<int32_t> run_branch(const std::vector<std::string>& args, uint8_t verbose,
                                const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();
  const std::string tracked =
      rtk::core::shell::with_args("git branch", rtk::core::shell::display_args(args));

  if (verbose > 0) {
    rtk::io::eprintln("git branch");
  }

  const std::vector<Token> tokens = arg::tokenize_grammar(args, BRANCH_GRAMMAR);

  // Detect write operations: delete, rename, copy, upstream tracking
  bool has_action_flag = false;
  bool has_show_flag = false;
  bool has_list_flag = false;
  bool has_positional_arg = false;
  for (const Token& t : tokens) {
    if (t.is_one_of(BRANCH_ACTIONS)) has_action_flag = true;
    if (t.is(SHOW_CURRENT)) has_show_flag = true;
    if (t.is_one_of(BRANCH_LIST_MODES)) has_list_flag = true;
    // A value consumed by a preceding flag (e.g. -u/--set-upstream-to's upstream ref) is that
    // flag's value, not an independent positional branch name.
    if (t.is_free_positional()) has_positional_arg = true;
  }

  // --show-current: passthrough with raw stdout (not "ok")
  if (has_show_flag) {
    rtk::Command cmd = git_cmd(global_args);
    cmd.arg("branch");
    for (const std::string& arg : args) {
      cmd.arg(arg);
    }
    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git branch"));
    const std::string combined = result.combined();

    const std::string_view trimmed = rtk::str::trim(result.stdout);
    timer.track(tracked, fmt::format("rtk {}", tracked), combined, trimmed);

    if (result.success()) {
      rtk::io::println("{}", trimmed);
    } else {
      rtk::io::eprintln("FAILED: git branch {}", rtk::str::join(args, " "));
      if (!rtk::str::trim(result.stderr).empty()) {
        rtk::io::eprintln("{}", result.stderr);
      }
      return result.exit_code;
    }
    return 0;
  }

  // Write operation: action flags, or positional args without list flags (= branch creation)
  if (has_action_flag || (has_positional_arg && !has_list_flag)) {
    rtk::Command cmd = git_cmd(global_args);
    cmd.arg("branch");
    for (const std::string& arg : args) {
      cmd.arg(arg);
    }
    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git branch"));
    const std::string combined = result.combined();

    const std::string msg = result.success() ? std::string("ok") : combined;

    timer.track(tracked, fmt::format("rtk {}", tracked), combined, msg);

    if (result.success()) {
      rtk::io::println("ok");
    } else {
      rtk::io::eprintln("FAILED: git branch {}", rtk::str::join(args, " "));
      if (!rtk::str::trim(result.stderr).empty()) {
        rtk::io::eprintln("{}", result.stderr);
      }
      if (!rtk::str::trim(result.stdout).empty()) {
        rtk::io::eprintln("{}", result.stdout);
      }
      return result.exit_code;
    }
    return 0;
  }

  // List mode: show compact branch list
  rtk::Command cmd = branch_list_cmd(args, global_args);

  const rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git branch"));

  if (!result.success()) {
    if (!rtk::str::trim(result.stderr).empty()) {
      rtk::io::eprint("{}", rtk::core::utils::sanitize_for_terminal(result.stderr));
    }
    timer.track(tracked, fmt::format("rtk {}", tracked), result.stdout, result.stdout);
    return result.exit_code;
  }

  bool has_format = false;
  for (const Token& t : tokens) {
    if (t.is(BRANCH_FORMAT)) has_format = true;
  }

  std::string_view filtered;
  std::string compact;
  if (has_format) {
    filtered = result.stdout;
  } else {
    compact = filter_branch_output(result.stdout);
    filtered = rtk::core::guard::never_worse(result.stdout, compact);
  }
  rtk::io::print("{}", filtered);

  timer.track(tracked, fmt::format("rtk {}", tracked), result.stdout, filtered);

  return 0;
}

/// Plain `git branch` lists local branches only, so `-a` is never added for the user.
rtk::Command branch_list_cmd(const std::vector<std::string>& args,
                            const std::vector<std::string>& global_args) {
  rtk::Command cmd = git_cmd(global_args);
  cmd.arg("branch").arg("--no-color");
  cmd.args(args);
  return cmd;
}

/// Compacts a `git branch` listing, one newline-terminated line per entry.
std::string filter_branch_output(std::string_view output) {
  std::string current;
  std::vector<std::string> local;
  std::vector<std::string> remote;
  std::unordered_set<std::string> seen_remote;

  for (const std::string_view untrimmed : rtk::str::lines(output)) {
    const std::string_view line = rtk::str::trim(untrimmed);
    if (line.empty()) {
      continue;
    }

    if (const std::optional<std::string_view> branch = rtk::str::strip_prefix(line, "* ")) {
      current = std::string(*branch);
    } else if (const std::optional<std::string_view> rest =
                   rtk::str::strip_prefix(line, "remotes/")) {
      if (const std::optional<size_t> slash_pos = rtk::str::find(*rest, U'/')) {
        const std::string_view branch = rtk::str::slice(*rest, *slash_pos + 1);
        if (rtk::str::starts_with(branch, "HEAD ")) {
          continue;
        }
        if (seen_remote.insert(std::string(branch)).second) {
          remote.emplace_back(branch);
        }
      }
    } else {
      local.emplace_back(line);
    }
  }

  std::vector<std::string> result;
  // A filtered list (`--list 'feat*'`, `--merged X`) can leave the current branch out, and git
  // then prints no `* ` line either.
  if (!current.empty()) {
    result.push_back(fmt::format("* {}", current));
  }

  for (const std::string& b : local) {
    result.push_back(fmt::format("  {}", b));
  }

  if (!remote.empty()) {
    std::vector<std::string> remote_only;
    for (const std::string& r : remote) {
      if (r != current &&
          std::find(local.begin(), local.end(), r) == local.end()) {
        remote_only.push_back(r);
      }
    }
    if (!remote_only.empty()) {
      result.push_back(fmt::format("  remote-only ({}):", remote_only.size()));
      for (size_t i = 0; i < remote_only.size() && i < MAX_REMOTE_BRANCHES; i++) {
        result.push_back(fmt::format("    {}", remote_only[i]));
      }
      if (remote_only.size() > MAX_REMOTE_BRANCHES) {
        result.push_back(fmt::format("    ... +{} more", remote_only.size() - MAX_REMOTE_BRANCHES));
      }
    }
  }

  if (result.empty()) {
    return std::string(output);
  }
  std::string joined;
  for (const std::string& line : result) {
    joined.append(fmt::format("{}\n", line));
  }
  return joined;
}

// ── git fetch ──────────────────────────────────────────────────────────────

rtk::Result<int32_t> run_fetch(const std::vector<std::string>& args, uint8_t verbose,
                               const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("git fetch");
  }

  rtk::Command cmd = git_cmd(global_args);
  cmd.arg("fetch");
  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  const rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git fetch"));
  const std::string raw = result.combined();

  if (!result.success()) {
    rtk::io::eprintln("FAILED: git fetch");
    if (!rtk::str::trim(result.stderr).empty()) {
      rtk::io::eprintln("{}", result.stderr);
    }
    return result.exit_code;
  }

  // Count new refs from stderr (git fetch outputs to stderr)
  size_t new_refs = 0;
  for (const std::string_view l : rtk::str::lines(result.stderr)) {
    if (rtk::str::contains(l, "->") || rtk::str::contains(l, "[new")) new_refs += 1;
  }

  const std::string msg = new_refs > 0 ? fmt::format("ok fetched ({} new refs)", new_refs)
                                       : std::string("ok fetched");

  rtk::io::println("{}", msg);
  timer.track("git fetch", "rtk git fetch", raw, msg);

  return 0;
}

// ── git stash ──────────────────────────────────────────────────────────────

/// Format status message for stash operations.
std::string format_stash_message(std::optional<std::string_view> subcommand,
                                 const rtk::core::stream::CaptureResult& result) {
  if (!subcommand.has_value() || *subcommand == "push" || *subcommand == "save") {
    // A successful stash collapses to "ok stashed" (the WIP ref/sha git prints isn't needed to
    // `git stash pop`). But a no-op must NOT look like success.
    if (rtk::str::contains(result.combined(), "No local changes")) {
      return "No local changes to save";
    }
    return "ok stashed";
  }
  return fmt::format("ok stash {}", *subcommand);
}

/// `git stash show`'s arguments, read with [`STASH_SHOW_GRAMMAR`].
TokenList tokenize_stash_show_args(const std::vector<std::string>& args) {
  return arg::tokenize_grammar(args, STASH_SHOW_GRAMMAR);
}

/// True if `-p`/`--patch` is one of `git stash show`'s options.
bool stash_show_wants_patch(const TokenList& tokens) {
  for (const Token& t : tokens) {
    if (t.is(PATCH)) return true;
  }
  return false;
}

rtk::Result<int32_t> run_stash(std::optional<std::string_view> subcommand,
                               const std::vector<std::string>& args, uint8_t verbose,
                               const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("git stash {}", rtk::str::debug(subcommand.value_or("")));
  }

  if (subcommand.has_value() && *subcommand == "list") {
    rtk::Command cmd = git_cmd(global_args);
    cmd.args({"stash", "list"});
    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git stash list"));

    if (rtk::str::trim(result.stdout).empty()) {
      if (!result.success() && !rtk::str::trim(result.stderr).empty()) {
        rtk::io::eprintln("{}", rtk::str::trim(result.stderr));
      }
      timer.track("git stash list", "rtk git stash list", result.stdout, "");
      return result.exit_code;
    }

    std::string filtered = filter_stash_list(result.stdout);
    filtered = std::string(rtk::core::guard::never_worse(result.stdout, filtered));
    rtk::io::println("{}", filtered);
    timer.track("git stash list", "rtk git stash list", result.stdout, filtered);
  } else if (subcommand.has_value() && *subcommand == "show") {
    const TokenList tokens = tokenize_stash_show_args(args);
    const bool asked_for_patch = stash_show_wants_patch(tokens);

    rtk::Command cmd = git_cmd(global_args);
    cmd.args({"stash", "show"});
    for (const std::string& arg : args) {
      cmd.arg(arg);
    }
    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git stash show"));

    if (rtk::str::trim(result.stdout).empty()) {
      if (!result.success() && !rtk::str::trim(result.stderr).empty()) {
        rtk::io::eprintln("{}", rtk::str::trim(result.stderr));
      }
      timer.track("git stash show", "rtk git stash show", result.stdout, "");
      return result.exit_code;
    }

    // What git actually produced settles it, not what the flags predicted: `git stash show --`
    // (or any other extra argument) flips git to diff output, and running the stat filter over
    // patch text yields nothing at all.
    bool produced_patch = false;
    for (const std::string_view line : rtk::str::lines(result.stdout)) {
      if (rtk::str::starts_with(line, "diff --git ") || rtk::str::starts_with(line, "diff --cc ")) {
        produced_patch = true;
      }
    }
    const bool patch_mode = asked_for_patch || produced_patch;

    std::string filtered;
    if (patch_mode && !emits_word_diff(tokens)) {
      filtered = compact_diff(result.stdout, 100);
    } else if (patch_mode) {
      filtered = result.stdout;
    } else {
      filtered = compact_stash_stat(result.stdout);
    }
    const std::string shown = rtk::core::runner::emit_guarded(filtered, std::nullopt,
                                                              result.stdout);
    timer.track("git stash show", "rtk git stash show", result.stdout, shown);
  } else if (subcommand.has_value() &&
             (*subcommand == "apply" || *subcommand == "branch" || *subcommand == "clear" ||
              *subcommand == "create" || *subcommand == "drop" || *subcommand == "export" ||
              *subcommand == "import" || *subcommand == "pop" || *subcommand == "store")) {
    const std::string sub(*subcommand);
    rtk::Command cmd = git_cmd(global_args);
    cmd.args({"stash", sub});
    for (const std::string& arg : args) {
      cmd.arg(arg);
    }
    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git stash"));
    const std::string combined = result.combined();

    std::string msg;
    if (result.success()) {
      msg = format_stash_message(subcommand, result);
      rtk::io::println("{}", msg);
    } else {
      rtk::io::eprintln("FAILED: git stash {}", sub);
      if (!rtk::str::trim(result.stderr).empty()) {
        rtk::io::eprintln("{}", result.stderr);
      }
      msg = combined;
    }

    timer.track(fmt::format("git stash {}", sub), fmt::format("rtk git stash {}", sub), combined,
                msg);

    if (!result.success()) {
      return result.exit_code;
    }
  } else {
    // Default: "git stash [push] [--] [<pathspec>...]" or "git stash save [<message>]"
    std::string sub;
    std::optional<std::string> arg;
    if (subcommand.has_value() && *subcommand == "save") {
      sub = "save";
    } else if (subcommand.has_value() && *subcommand == "push") {
      sub = "push";
    } else {
      sub = "push";
      if (subcommand.has_value()) arg = std::string(*subcommand);
    }
    rtk::Command cmd = git_cmd(global_args);
    cmd.args({"stash", sub});
    if (arg.has_value()) {
      cmd.arg(*arg);
    }
    for (const std::string& a : args) {
      cmd.arg(a);
    }
    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git stash"));
    const std::string combined = result.combined();

    std::string msg;
    if (result.success()) {
      msg = format_stash_message(subcommand, result);
      rtk::io::println("{}", msg);
    } else {
      rtk::io::eprintln("FAILED: git stash {}", sub);
      if (!rtk::str::trim(result.stderr).empty()) {
        rtk::io::eprintln("{}", result.stderr);
      }
      msg = combined;
    }

    timer.track(fmt::format("git stash {}", sub), fmt::format("rtk git stash {}", sub), combined,
                msg);

    if (!result.success()) {
      return result.exit_code;
    }
  }

  return 0;
}

std::string filter_stash_list(std::string_view output) {
  // Format: "stash@{0}: WIP on main: abc1234 commit message"
  std::vector<std::string> result;
  for (const std::string_view line : rtk::str::lines(output)) {
    const std::optional<size_t> colon_pos = rtk::str::find(line, ": ");
    if (colon_pos.has_value()) {
      const std::string_view index = rtk::str::slice(line, 0, *colon_pos);
      const std::string_view rest = rtk::str::slice(line, *colon_pos + 2);
      // Compact: strip "WIP on branch:" prefix if present
      std::string_view message = rest;
      if (const std::optional<size_t> second_colon = rtk::str::find(rest, ": ")) {
        message = rtk::str::slice(rest, *second_colon + 2);
      }
      result.push_back(fmt::format("{}: {}", index, rtk::str::trim(message)));
    } else {
      result.emplace_back(line);
    }
  }
  return rtk::str::join(result, "\n");
}

std::string compact_stash_stat(std::string_view raw) {
  const std::pair<std::vector<std::string>, std::string> parsed = parse_stash_stat(raw);
  if (parsed.first.empty()) {
    return std::string(rtk::str::trim_end(raw));
  }
  const size_t total = parsed.first.size();
  const size_t shown = total < rtk::core::truncate::CAP_LIST ? total : rtk::core::truncate::CAP_LIST;
  std::string out = rtk::core::utils::join_with_overflow(
      std::vector<std::string>(parsed.first.begin(),
                               parsed.first.begin() + static_cast<ptrdiff_t>(shown)),
      total, rtk::core::truncate::CAP_LIST, "files");
  if (total > rtk::core::truncate::CAP_LIST) {
    if (const std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
            rtk::str::join(parsed.first, "\n"), "git-stash-show", rtk::core::truncate::CAP_LIST + 1)) {
      out.push_back(' ');
      out.append(*hint);
    }
  }
  if (!parsed.second.empty()) {
    out.push_back('\n');
    out.append(compress_stat_summary(parsed.second));
  }
  return out;
}

std::string compress_stat_summary(std::string_view summary) {
  std::string out = rtk::str::replace(summary, "insertions(+)", "+");
  out = rtk::str::replace(out, "insertion(+)", "+");
  out = rtk::str::replace(out, "deletions(-)", "-");
  out = rtk::str::replace(out, "deletion(-)", "-");
  out = rtk::str::replace(out, "files changed", "changed");
  out = rtk::str::replace(out, "file changed", "changed");
  out = rtk::str::replace(out, ",", "");
  return out;
}

std::pair<std::vector<std::string>, std::string> parse_stash_stat(std::string_view stat) {
  const std::string plain = rtk::core::utils::strip_ansi(stat);
  std::vector<std::string> files;
  std::string summary;

  for (const std::string_view untrimmed : rtk::str::lines(plain)) {
    const std::string_view line = rtk::str::trim(untrimmed);
    if (line.empty()) {
      continue;
    }
    if (const std::optional<std::string> row = diffstat_row(line)) {
      files.push_back(*row);
    } else {
      summary = std::string(line);
    }
  }

  return {files, summary};
}

std::optional<std::string> diffstat_row(std::string_view line) {
  const std::optional<size_t> bar = rtk::str::rfind(line, U'|');
  if (!bar.has_value()) return std::nullopt;
  const std::string_view path = rtk::str::trim(rtk::str::slice(line, 0, *bar));
  const std::string_view rhs = rtk::str::trim(rtk::str::slice(line, *bar + 1));
  const bool is_diffstat_row = rtk::str::starts_with(rhs, "Bin") ||
                               (!rhs.empty() && rtk::str::is_ascii_digit(
                                                    static_cast<unsigned char>(rhs[0])));
  if (path.empty() || !is_diffstat_row) {
    return std::nullopt;
  }
  if (rtk::str::starts_with(rhs, "Bin")) {
    return fmt::format("{} (binary)", path);
  }
  const std::vector<std::string_view> words = rtk::str::split_whitespace(rhs);
  const std::string_view count = words.empty() ? std::string_view() : words.front();
  const bool plus = rtk::str::contains(rhs, U'+');
  const bool minus = rtk::str::contains(rhs, U'-');
  std::string_view sign;
  if (plus && minus) {
    sign = " +-";
  } else if (plus) {
    sign = " +";
  } else if (minus) {
    sign = " -";
  }
  return fmt::format("{} {}{}", path, count, sign);
}

// ── git worktree ───────────────────────────────────────────────────────────

/// True when a `git worktree` write action was asked to report what it did: `prune --dry-run`
/// names every worktree it would remove and that list is the whole point of the command, while
/// `git worktree add`'s progress lines are exactly what RTK's "ok" replaces.
bool worktree_asked_for_report(const TokenList& tokens) {
  for (const Token& t : arg::before_dashdash(tokens)) {
    const Flag* flag = t.flag();
    if (flag != nullptr && (flag->same_declaration(DRY_RUN) || flag->same_declaration(VERBOSE))) return true;
  }
  return false;
}

rtk::Result<int32_t> run_worktree(const std::vector<std::string>& args, uint8_t verbose,
                                 const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();
  const std::string tracked =
      rtk::core::shell::with_args("git worktree", rtk::core::shell::display_args(args));

  if (verbose > 0) {
    rtk::io::eprintln("git worktree list");
  }

  // The subcommand is the first positional, not any arg that happens to spell one (a worktree
  // path named "move", say).
  const std::vector<Token> tokens = arg::tokenize_grammar(args, WORKTREE_GRAMMAR);
  std::optional<std::string_view> subcommand;
  for (const Token& t : arg::before_dashdash(tokens)) {
    if (t.is_free_positional()) {
      subcommand = t.text;
      break;
    }
  }

  // Only a bare listing is RTK's to compact. A write action gets the terse "ok"; everything else
  // passes through verbatim, since RTK cannot know what its output means.
  const bool compact_list = tokens.empty() || (subcommand == std::optional<std::string_view>("list") &&
                                               tokens.size() == 1);
  const bool write_action =
      subcommand == std::optional<std::string_view>("add") ||
      subcommand == std::optional<std::string_view>("remove") ||
      subcommand == std::optional<std::string_view>("prune") ||
      subcommand == std::optional<std::string_view>("lock") ||
      subcommand == std::optional<std::string_view>("unlock") ||
      subcommand == std::optional<std::string_view>("move") ||
      subcommand == std::optional<std::string_view>("repair");
  const bool asked_for_report = worktree_asked_for_report(tokens);

  if (!compact_list && !write_action) {
    rtk::Command cmd = git_cmd(global_args);
    cmd.arg("worktree");
    for (const std::string& arg : args) {
      cmd.arg(arg);
    }
    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git worktree"));
    rtk::io::print("{}", result.stdout);
    if (!rtk::str::trim(result.stderr).empty()) {
      rtk::io::eprintln("{}", rtk::str::trim(result.stderr));
    }
    timer.track(tracked, rtk::core::tracking::passthrough_label(tracked), result.stdout,
                result.stdout);
    return result.exit_code;
  }

  if (write_action) {
    rtk::Command cmd = git_cmd(global_args);
    cmd.arg("worktree");
    for (const std::string& arg : args) {
      cmd.arg(arg);
    }
    const rtk::core::stream::CaptureResult result =
        RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git worktree"));
    const std::string combined = result.combined();

    const std::string_view said = asked_for_report ? std::string_view(rtk::str::trim(combined))
                                                   : std::string_view();
    // Track what RTK prints, not what git said: on success that is the report or "ok".
    std::string msg;
    if (!result.success()) {
      msg = combined;
    } else if (said.empty()) {
      msg = "ok";
    } else {
      msg = std::string(said);
    }

    timer.track(tracked, fmt::format("rtk {}", tracked), combined, msg);

    if (result.success()) {
      if (said.empty()) {
        rtk::io::println("ok");
      } else {
        rtk::io::println("{}", said);
      }
    } else {
      rtk::io::eprintln("FAILED: git worktree {}", rtk::str::join(args, " "));
      if (!rtk::str::trim(result.stderr).empty()) {
        rtk::io::eprintln("{}", result.stderr);
      }
      return result.exit_code;
    }
    return 0;
  }

  // Default: list mode
  rtk::Command cmd = git_cmd(global_args);
  cmd.args({"worktree", "list"});
  const rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run git worktree list"));

  if (!result.success()) {
    if (!rtk::str::trim(result.stderr).empty()) {
      rtk::io::eprintln("{}", result.stderr);
    }
    timer.track("git worktree list", "rtk git worktree", result.stdout, result.stderr);
    return result.exit_code;
  }

  std::string filtered = filter_worktree_list(result.stdout);
  filtered = std::string(rtk::core::guard::never_worse(result.stdout, filtered));
  rtk::io::println("{}", filtered);
  timer.track("git worktree list", "rtk git worktree", result.stdout, filtered);

  return 0;
}

std::string filter_worktree_list(std::string_view output) {
  std::string home;
  if (const std::optional<rtk::PathBuf> h = rtk::core::user_dirs::home()) {
    home = h->to_string_lossy();
  }

  std::vector<std::string> result;
  for (const std::string_view line : rtk::str::lines(output)) {
    if (rtk::str::trim(line).empty()) {
      continue;
    }
    // Format: "/path/to/worktree  abc1234 [branch]"
    const std::vector<std::string_view> parts = rtk::str::split_whitespace(line);
    if (parts.size() >= 3) {
      std::string path(parts[0]);
      if (!home.empty() && rtk::str::starts_with(path, home)) {
        path = fmt::format("~{}", rtk::str::slice(path, home.size()));
      }
      const std::string_view hash = parts[1];
      std::vector<std::string_view> branch_parts(parts.begin() + 2, parts.end());
      result.push_back(fmt::format("{} {} {}", path, hash, rtk::str::join(branch_parts, " ")));
    } else {
      result.emplace_back(line);
    }
  }
  return rtk::str::join(result, "\n");
}

// ── git ls-tree ────────────────────────────────────────────────────────────

/// Folds a `git ls-tree --name-only` listing into one line per run of paths that share a
/// directory, with `./` standing for no directory part.
std::optional<std::string> fold_ls_tree_paths(std::string_view listing) {
  const std::optional<std::string_view> stripped = rtk::str::strip_suffix(listing, U'\n');
  if (!stripped.has_value()) return std::nullopt;
  const std::string_view body = *stripped;
  std::string out;
  out.reserve(listing.size());
  std::optional<std::string_view> run_dir;
  size_t paths = 0;
  for (const std::string_view path : rtk::str::split(body, U'\n')) {
    if (path.empty() || rtk::str::ends_with(path, U'/')) {
      return std::nullopt;
    }
    paths += 1;
    if (rtk::str::starts_with(path, U'"') || rtk::str::contains(path, U' ')) {
      if (run_dir.has_value()) {
        out.push_back('\n');
        run_dir = std::nullopt;
      }
      if (rtk::str::starts_with(path, U'"')) {
        out.append(path);
      } else {
        out.push_back('"');
        out.append(path);
        out.push_back('"');
      }
      out.push_back('\n');
      continue;
    }
    std::string_view dir;
    std::string_view name;
    if (const std::optional<size_t> slash = rtk::str::rfind(path, U'/')) {
      const std::pair<std::string_view, std::string_view> halves = rtk::str::split_at(path, *slash + 1);
      dir = halves.first;
      name = halves.second;
    } else {
      dir = "./";
      name = path;
    }
    if (!run_dir.has_value() || *run_dir != dir) {
      if (run_dir.has_value()) {
        out.push_back('\n');
      }
      out.append(dir);
      run_dir = dir;
    }
    out.push_back(' ');
    out.append(name);
  }
  if (run_dir.has_value()) {
    out.push_back('\n');
  }
  if (paths >= 2 && out.size() < listing.size()) {
    return out;
  }
  return std::nullopt;
}

/// What rtk prints for a `git ls-tree` run that produced `stdout`: the folded listing when `args`
/// ask for a plain path list, git succeeded, and folding makes it smaller; `None` means git's
/// bytes go out unchanged.
std::optional<std::string> render_ls_tree(const std::vector<std::string>& args,
                                          std::string_view stdout_, bool success) {
  if (!success || !rtk::cmds::git::git_cmd::ls_tree_folds(args)) {
    return std::nullopt;
  }
  if (!rtk::str::is_valid_utf8(stdout_)) {
    return std::nullopt;
  }
  return fold_ls_tree_paths(stdout_);
}

rtk::Result<int32_t> run_ls_tree(const std::vector<std::string>& args, uint8_t verbose,
                                 const std::vector<std::string>& global_args) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();
  const std::string tracked =
      rtk::core::shell::with_args("git ls-tree", rtk::core::shell::display_args(args));
  const std::string passthrough = rtk::core::tracking::passthrough_label(tracked);

  if (!rtk::cmds::git::git_cmd::ls_tree_folds(args)) {
    if (verbose > 0) {
      rtk::io::eprintln("git ls-tree passthrough: {}", rtk::str::debug(rtk::str::join(args, " ")));
    }
    rtk::Command cmd = git_cmd(global_args);
    cmd.arg("ls-tree");
    cmd.args(args);
    const rtk::ExitStatus status =
        RTK_TRY(cmd.status().context("Failed to run git ls-tree"));
    timer.track_passthrough(tracked, passthrough);
    return rtk::core::utils::exit_code_from_status(status, "git ls-tree");
  }

  if (verbose > 0) {
    rtk::io::eprintln("git ls-tree (paths folded by directory)");
  }
  rtk::Command cmd = git_cmd(global_args);
  cmd.arg("ls-tree");
  cmd.args(args);
  const rtk::core::stream::CaptureBytes result =
      RTK_TRY(rtk::core::stream::exec_capture_bytes(cmd).context("Failed to run git ls-tree"));
  RTK_TRY_VOID(rtk::io::stderr_write_all(result.stderr).context("Failed to write git ls-tree stderr"));

  const std::optional<std::string> folded = render_ls_tree(args, result.stdout, result.success());
  if (folded.has_value()) {
    RTK_TRY_VOID(rtk::io::stdout_write_all(*folded).context("Failed to write git ls-tree output"));
    const std::string raw = rtk::str::from_utf8_lossy(result.stdout);
    timer.track(tracked, fmt::format("rtk {}", tracked), raw, *folded);
    return result.exit_code;
  }
  return emit_raw_bytes_passthrough(result.stdout, tracked, passthrough, timer, result.exit_code);
}

}  // namespace detail

/// Runs an unsupported git subcommand by passing it through directly
/// The one entry point `lib.rs` calls: the command clap parsed, its arguments,
/// and git's global options.
///
/// Centralized here, once, rather than ad hoc per handler. `stash` needs the
/// region put back together first: clap carves its subcommand positional out of
/// the same trailing args, and restore_double_dash requires the whole region
/// (fed only the remainder it slices one token short, which turned
/// `git stash -- -p` into an interactive `stash push -p`).
rtk::Result<int32_t> run(GitCommand cmd, const std::vector<std::string>& args,
                         std::optional<size_t> max_lines, uint8_t verbose,
                         const std::vector<std::string>& global_args) {
  std::vector<std::string> restored;
  if (cmd.tag() == GitCommand::Tag::Stash) {
    std::vector<std::string> region;
    if (cmd.subcommand().has_value()) region.push_back(*cmd.subcommand());
    region.insert(region.end(), args.begin(), args.end());
    region = rtk::core::args_utils::restore_double_dash(region);
    auto [subcommand, rest] = detail::split_stash_region(region);
    GitCommand stashed = GitCommand::Stash{subcommand};
    restored = std::move(rest);
    cmd = stashed;
  } else {
    restored = rtk::core::args_utils::restore_double_dash(args);
  }

  // Forwarded clean rather than left to the guard in stream::capture: by then
  // RTK has injected its own globals, and `--no-pager` turns git's man page
  // into a one-screen usage (#4198).
  if (rtk::core::runner::requests_help_args("git", restored)) {
    const std::vector<std::string> forwarded = detail::help_passthrough_argv(cmd, restored, global_args);
    return rtk::core::runner::run_passthrough("git", forwarded, verbose);
  }

  switch (cmd.tag()) {
    case GitCommand::Tag::Diff:
      return detail::run_diff(restored, max_lines, verbose, global_args);
    case GitCommand::Tag::Log:
      return detail::run_log(restored, max_lines, verbose, global_args);
    case GitCommand::Tag::Status:
      return detail::run_status(restored, verbose, global_args);
    case GitCommand::Tag::Show:
      return detail::run_show(restored, max_lines, verbose, global_args);
    case GitCommand::Tag::Add:
      return detail::run_add(restored, verbose, global_args);
    case GitCommand::Tag::Commit:
      return detail::run_commit(restored, verbose, global_args);
    case GitCommand::Tag::Checkout:
      return detail::run_checkout(restored, verbose, global_args);
    case GitCommand::Tag::Push:
      return detail::run_push(restored, verbose, global_args);
    case GitCommand::Tag::Pull:
      return detail::run_pull(restored, verbose, global_args);
    case GitCommand::Tag::Branch:
      return detail::run_branch(restored, verbose, global_args);
    case GitCommand::Tag::Fetch:
      return detail::run_fetch(restored, verbose, global_args);
    case GitCommand::Tag::Stash: {
      std::optional<std::string_view> subcommand;
      if (cmd.subcommand().has_value()) subcommand = std::string_view(*cmd.subcommand());
      return detail::run_stash(subcommand, restored, verbose, global_args);
    }
    case GitCommand::Tag::Worktree:
      return detail::run_worktree(restored, verbose, global_args);
    case GitCommand::Tag::LsTree:
      return detail::run_ls_tree(restored, verbose, global_args);
  }
  rtk::panic("internal error: entered unreachable code");
}

rtk::Result<int32_t> run_passthrough(const std::vector<std::string>& args,
                                     const std::vector<std::string>& global_args, uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer =
      rtk::core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("git passthrough: {}", rtk::str::debug(rtk::str::join(args, " ")));
  }
  rtk::Command cmd = detail::git_cmd(global_args);
  cmd.args(args);
  const rtk::ExitStatus status = RTK_TRY(cmd.status().context("Failed to run git"));

  const std::string tracked =
      rtk::core::shell::with_args("git", rtk::core::tracking::args_display(args));
  timer.track_passthrough(tracked, rtk::core::tracking::passthrough_label(tracked));

  if (!status.success()) {
    return rtk::core::utils::exit_code_from_status(status, "git");
  }
  return 0;
}

}  // namespace rtk::cmds::git::git_cmd
