// Gitignore-aware directory walk for `cmds/system/find_cmd` — see find_walk.hpp.
//
// Translated from the crates `find_cmd.rs` walks with, so the reader can check one rule at a
// time against its source:
//
//   ignore 0.4.34  src/gitignore.rs  GitignoreBuilder::add_line, Gitignore::matched*
//                  src/dir.rs       Ignore::matched / matched_dir_entry / add_child /
//                                   add_parents, create_gitignore, resolve_git_commondir
//                  src/pathutil.rs  strip_prefix, file_name, is_hidden_path_only
//                  src/walk.rs      Walk::next, WalkBuilder::build
//   globset 0.4.18 src/glob.rs      Parser, tokens_to_regex, GlobSet
//   walkdir 2.5.1  src/lib.rs       the depth-first iterator and its ordering
//
// Every string comparison is byte-wise, as Rust's OsStr comparisons are.

#include "cmds/system/find_walk.hpp"

#include "compat/fs.hpp"
#include "compat/str.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"

#include <algorithm>

namespace rtk::cmds::system::find_cmd::detail::walk {

namespace {

// ---- gitignore glob syntax ------------------------------------------------------------

bool is_separator(char c) { return c == '/'; }

/// `pathutil::strip_prefix` on Unix bytes: `path` with the leading bytes `prefix` removed.
std::optional<std::string_view> strip_bytes(std::string_view prefix, std::string_view path) {
  if (prefix.size() > path.size() || path.substr(0, prefix.size()) != prefix) {
    return std::nullopt;
  }
  return path.substr(prefix.size());
}

/// `pathutil::is_file_name`: no `/` anywhere.
bool is_file_name(std::string_view path) { return path.find('/') == std::string_view::npos; }

}  // namespace

std::optional<std::string_view> file_name(std::string_view path) {
  if (path.empty()) {
    return std::nullopt;
  }
  size_t last_slash =
      path.rfind('/') == std::string_view::npos ? 0 : path.rfind('/') + 1;
  std::string_view name = path.substr(last_slash);
  // Only a final component that is exactly `.` or `..` has no file name. A real name that
  // merely ends in a `.`, like `.foo.`, does.
  if (name == "." || name == "..") {
    return std::nullopt;
  }
  return name;
}

bool is_hidden_path(std::string_view path) {
  std::optional<std::string_view> name = file_name(path);
  return name.has_value() && rtk::str::starts_with(*name, ".");
}

namespace {

// globset's `Token`, without the `Alternates` variant: `{a,b}` is the one piece of glob
// syntax no `.gitignore` needs, and supporting it would mean carrying globset's alternation
// stack through the parser for nothing. A `{` is a literal, as it is in a gitignore glob that
// globset would reject; see the report.
enum class TokenKind {
  Literal,
  Any,
  ZeroOrMore,
  RecursivePrefix,
  RecursiveSuffix,
  RecursiveZeroOrMore,
  Class,
};

struct Token {
  TokenKind kind = TokenKind::Literal;
  char32_t literal = 0;
  bool negated = false;
  std::vector<std::pair<char32_t, char32_t>> ranges;

  static Token lit(char32_t c) {
    Token t;
    t.kind = TokenKind::Literal;
    t.literal = c;
    return t;
  }
  static Token simple(TokenKind kind) {
    Token t;
    t.kind = kind;
    return t;
  }
};

/// globset's `Parser`, minus alternation. `backslash_escape` and `allow_unclosed_class` are
/// the two options gitignore sets; `literal_separator` only affects the regex, below.
class GlobParser {
 public:
  GlobParser(std::string_view glob, bool allow_unclosed_class)
      : glob_(glob), allow_unclosed_class_(allow_unclosed_class) {}

  std::optional<std::vector<Token>> parse() {
    while (true) {
      std::optional<char32_t> c = bump();
      if (!c.has_value()) break;
      switch (*c) {
        case '?':
          tokens_.push_back(Token::simple(TokenKind::Any));
          break;
        case '*':
          if (!parse_star()) return std::nullopt;
          break;
        case '[':
          if (!found_unclosed_class_) {
            if (!parse_class()) return std::nullopt;
          } else {
            tokens_.push_back(Token::lit('['));
          }
          break;
        default:
          // `\\` is the escape, handled before this switch: it is not a literal here.
          if (*c == '\\') {
            std::optional<char32_t> escaped = bump();
            if (!escaped.has_value()) return std::nullopt;  // DanglingEscape
            tokens_.push_back(Token::lit(*escaped));
          } else {
            tokens_.push_back(Token::lit(*c));
          }
          break;
      }
    }
    return tokens_;
  }

 private:
  /// `Parser::peek`
  std::optional<char32_t> peek() const {
    if (index_ >= chars_.size()) return std::nullopt;
    return chars_[index_];
  }
  /// `Parser::bump`: `prev` lags one behind `cur`, so when the parser handles a char, `prev`
  /// is the input character before it -- which is what `parse_star`'s look-behind reads.
  std::optional<char32_t> bump() {
    prev_ = cur_;
    cur_ = peek();
    if (index_ < chars_.size()) index_ += 1;
    return cur_;
  }

  bool parse_star() {
    std::optional<char32_t> prev = prev_;
    if (peek() != std::optional<char32_t>(U'*')) {
      tokens_.push_back(Token::simple(TokenKind::ZeroOrMore));
      return true;
    }
    bump();
    if (tokens_.empty()) {
      std::optional<char32_t> next = peek();
      if (next.has_value() && !is_separator(static_cast<char>(*next))) {
        tokens_.push_back(Token::simple(TokenKind::ZeroOrMore));
        tokens_.push_back(Token::simple(TokenKind::ZeroOrMore));
      } else {
        tokens_.push_back(Token::simple(TokenKind::RecursivePrefix));
        std::optional<char32_t> sep = bump();
        (void)sep;
      }
      return true;
    }

    bool prev_is_sep = prev.has_value() && is_separator(static_cast<char>(*prev));
    if (!prev_is_sep) {
      tokens_.push_back(Token::simple(TokenKind::ZeroOrMore));
      tokens_.push_back(Token::simple(TokenKind::ZeroOrMore));
      return true;
    }
    std::optional<char32_t> next = peek();
    bool is_suffix = false;
    if (!next.has_value()) {
      bump();
      is_suffix = true;
    } else if (is_separator(static_cast<char>(*next))) {
      bump();
      is_suffix = false;
    } else {
      tokens_.push_back(Token::simple(TokenKind::ZeroOrMore));
      tokens_.push_back(Token::simple(TokenKind::ZeroOrMore));
      return true;
    }
    Token last = tokens_.back();
    tokens_.pop_back();
    if (last.kind == TokenKind::RecursivePrefix) {
      tokens_.push_back(Token::simple(TokenKind::RecursivePrefix));
    } else if (last.kind == TokenKind::RecursiveSuffix) {
      tokens_.push_back(Token::simple(TokenKind::RecursiveSuffix));
    } else {
      tokens_.push_back(Token::simple(is_suffix ? TokenKind::RecursiveSuffix
                                                : TokenKind::RecursiveZeroOrMore));
    }
    return true;
  }

  bool parse_class() {
    size_t saved_index = index_;
    std::optional<char32_t> saved_prev = prev_;
    std::optional<char32_t> saved_cur = cur_;
    std::vector<Token> saved_tokens = tokens_;

    std::vector<std::pair<char32_t, char32_t>> ranges;
    bool negated = false;
    std::optional<char32_t> first_char = peek();
    if (first_char.has_value() && (*first_char == U'!' || *first_char == U'^')) {
      bump();
      negated = true;
    }
    bool first = true;
    std::pair<char32_t, char32_t>* current_range = nullptr;
    while (true) {
      std::optional<char32_t> c = bump();
      if (!c.has_value()) {
        if (allow_unclosed_class_) {
          index_ = saved_index;
          prev_ = saved_prev;
          cur_ = saved_cur;
          tokens_ = saved_tokens;
          found_unclosed_class_ = true;
          tokens_.push_back(Token::lit('['));
          return true;
        }
        return false;  // UnclosedClass
      }
      if (*c == U']' && !first) {
        break;
      }
      if (*c == U'-' && !first && !ranges.empty()) {
        std::optional<char32_t> end = bump();
        if (!end.has_value()) return false;
        if (*end == U']') {
          // `a-]`: the `-` is a literal and the class closes.
          ranges.push_back({U'-', U'-'});
          break;
        }
        current_range = &ranges.back();
        current_range->second = *end;
        if (current_range->second < current_range->first) return false;  // InvalidRange
        current_range = nullptr;
        continue;
      }
      ranges.push_back({*c, *c});
      current_range = nullptr;
      first = false;
    }
    Token token;
    token.kind = TokenKind::Class;
    token.negated = negated;
    token.ranges = ranges;
    tokens_.push_back(token);
    return true;
  }

  std::string_view glob_;
  std::vector<char32_t> chars_ = rtk::str::chars(glob_);
  size_t index_ = 0;
  std::optional<char32_t> prev_;
  std::optional<char32_t> cur_;
  bool allow_unclosed_class_ = false;
  bool found_unclosed_class_ = false;
  std::vector<Token> tokens_;
};

/// `char_to_escaped_literal`: one char, escaped for a regex; non-ASCII goes out as bytes.
void push_escaped_literal(char32_t c, std::string& out) {
  std::string bytes = rtk::str::from_char(c);
  for (unsigned char b : bytes) {
    if (b <= 0x7F) {
      if (std::string_view("\\^$.|?*+()[]{}").find(static_cast<char>(b)) !=
          std::string_view::npos) {
        out.push_back('\\');
      }
      out.push_back(static_cast<char>(b));
    } else {
      out += fmt::format("\\x{:02x}", b);
    }
  }
}

/// `Glob::tokens_to_regex` with `literal_separator: true`.
void tokens_to_regex(const std::vector<Token>& tokens, std::string& re) {
  for (const auto& token : tokens) {
    switch (token.kind) {
      case TokenKind::Literal:
        push_escaped_literal(token.literal, re);
        break;
      case TokenKind::Any:
        re += "[^/]";
        break;
      case TokenKind::ZeroOrMore:
        re += "[^/]*";
        break;
      case TokenKind::RecursivePrefix:
        re += "(?:/?|.*/)";
        break;
      case TokenKind::RecursiveSuffix:
        re += "/.*";
        break;
      case TokenKind::RecursiveZeroOrMore:
        re += "(?:/|/.*/)";
        break;
      case TokenKind::Class:
        re.push_back('[');
        if (token.negated) re.push_back('^');
        for (const auto& r : token.ranges) {
          if (r.first == r.second) {
            push_escaped_literal(r.first, re);
          } else {
            push_escaped_literal(r.first, re);
            re.push_back('-');
            push_escaped_literal(r.second, re);
          }
        }
        re.push_back(']');
        break;
    }
  }
}

}  // namespace

std::optional<GlobSet> GlobSet::compile(std::string_view glob, bool case_insensitive,
                                        bool allow_unclosed_class) {
  GlobParser parser(glob, allow_unclosed_class);
  std::optional<std::vector<Token>> tokens = parser.parse();
  if (!tokens.has_value()) return std::nullopt;
  std::string re = case_insensitive ? "(?i)^(?:" : "^(?:";
  tokens_to_regex(*tokens, re);
  re += ")$";
  rtk::Result<rtk::Regex> compiled = rtk::Regex::new_(re);
  if (compiled.is_err()) return std::nullopt;
  GlobSet set;
  set.regex_ = std::make_shared<const rtk::Regex>(std::move(compiled).value());
  return set;
}

bool GlobSet::matches(std::string_view candidate) const {
  return regex_ != nullptr && regex_->is_match(candidate);
}

bool add_line(Gitignore& gitignore, std::optional<rtk::PathBuf> from, std::string line,
              bool case_insensitive, bool allow_unclosed_class) {
  if (rtk::str::starts_with(line, "#")) {
    return true;
  }
  if (!rtk::str::ends_with(line, "\\ ")) {
    line = std::string(rtk::str::trim_end(line));
  }
  if (line.empty()) {
    return true;
  }
  IgnoreGlob glob;
  glob.from = std::move(from);
  glob.original = line;
  std::string rest = line;
  bool is_absolute = false;
  if (rtk::str::starts_with(rest, "\\!") || rtk::str::starts_with(rest, "\\#")) {
    rest = rest.substr(1);
    std::vector<char32_t> chars = rtk::str::chars(rest);
    is_absolute = !chars.empty() && chars[0] == U'/';
  } else {
    if (rtk::str::starts_with(rest, "!")) {
      glob.is_whitelist = true;
      rest = rest.substr(1);
    }
    if (rtk::str::starts_with(rest, "/")) {
      // `man gitignore` says that if a glob starts with a slash,
      // then the glob can only match the beginning of a path
      // (relative to the location of gitignore). We achieve this by
      // simply banning wildcards from matching /.
      rest = rest.substr(1);
      is_absolute = true;
    }
  }
  // If it ends with a slash, then this should only match directories,
  // but the slash should otherwise not be used while globbing.
  if (!rest.empty() && rest.back() == '/') {
    glob.is_only_dir = true;
    rest.pop_back();
    // If the slash was escaped, then remove the escape.
    // See: https://github.com/BurntSushi/ripgrep/issues/2236
    if (!rest.empty() && rest.back() == '\\') rest.pop_back();
  }
  glob.actual = rest;
  // If there is a literal slash, then this is a glob that must match the
  // entire path name. Otherwise, we should let it match anywhere, so use
  // a **/ prefix.
  bool has_doublestar_prefix =
      rtk::str::starts_with(glob.actual, "**/") || glob.actual == "**";
  if (!is_absolute && rest.find('/') == std::string::npos) {
    // ... but only if we don't already have a **/ prefix.
    if (!has_doublestar_prefix) {
      glob.actual = fmt::format("**/{}", glob.actual);
    }
  }
  // If the glob ends with `/**`, then we should only match everything
  // inside a directory, but not the directory itself. Standard globs
  // will match the directory. So we add `/*` to force the issue.
  if (rtk::str::ends_with(glob.actual, "/**")) {
    glob.actual = fmt::format("{}/*", glob.actual);
  }
  std::optional<GlobSet> compiled = GlobSet::compile(glob.actual, case_insensitive,
                                                    allow_unclosed_class);
  if (!compiled.has_value()) return false;
  glob.regex = compiled->regex();
  gitignore.push_glob(std::move(glob));
  return true;
}

Gitignore Gitignore::from_contents(rtk::PathBuf root, std::string_view contents) {
  // `GitignoreBuilder::new(root)`: the root is as given, minus a leading `./`.
  std::optional<std::string_view> stripped = rtk::str::strip_prefix(std::string_view(root.as_str()), "./");
  Gitignore gitignore;
  gitignore.root_ = rtk::PathBuf(stripped.has_value() ? std::string(*stripped)
                                                      : root.as_str());
  std::vector<std::string_view> lines = rtk::str::lines(contents);
  for (size_t i = 0; i < lines.size(); i++) {
    // Match Git's handling of .gitignore files that begin with the Unicode BOM
    constexpr std::string_view UTF8_BOM = "\xef\xbb\xbf";
    std::string_view line = lines[i];
    if (i == 0) line = rtk::str::trim_start_matches(line, UTF8_BOM);
    add_line(gitignore, root, std::string(line), /*case_insensitive=*/false,
             /*allow_unclosed_class=*/true);
  }
  return gitignore;
}

std::string_view Gitignore::strip(std::string_view path) const {
  std::optional<std::string_view> stripped = strip_bytes("./", path);
  if (stripped.has_value()) path = *stripped;
  // Strip any common prefix between the candidate path and the root
  // of the gitignore, to make sure we get relative matching right.
  // BUT, a file name might not have any directory components to it,
  // in which case, we don't want to accidentally strip any part of the
  // file name.
  //
  // As an additional special case, if the root is just `.`, then we
  // shouldn't try to strip anything, e.g., when path begins with a `.`.
  if (root_.as_str() != "." && !is_file_name(path)) {
    std::optional<std::string_view> rest = strip_bytes(root_.as_str(), path);
    if (rest.has_value()) {
      path = *rest;
      // If we're left with a leading slash, get rid of it.
      std::optional<std::string_view> leading = strip_bytes("/", path);
      if (leading.has_value()) path = *leading;
    }
  }
  return path;
}

IgnoreMatch Gitignore::matched(std::string_view path, bool is_dir) const {
  if (is_empty()) {
    return IgnoreMatch{};
  }
  return matched_stripped(strip(path), is_dir);
}

IgnoreMatch Gitignore::matched_stripped(std::string_view path, bool is_dir) const {
  if (is_empty()) {
    return IgnoreMatch{};
  }
  // `matches_candidate_into` collects every glob that matched, in glob order; the caller
  // walks the list in reverse, so the last matching glob decides.
  for (auto it = globs_.rbegin(); it != globs_.rend(); ++it) {
    const IgnoreGlob& glob = *it;
    if (glob.regex != nullptr && glob.regex->is_match(path) &&
        (!glob.is_only_dir || is_dir)) {
      return IgnoreMatch{glob.is_whitelist ? IgnoreMatch::Kind::Whitelist
                                           : IgnoreMatch::Kind::Ignore,
                         &glob};
    }
  }
  return IgnoreMatch{};
}

}  // namespace rtk::cmds::system::find_cmd::detail::walk

namespace rtk::cmds::system::find_cmd::detail::walk {

namespace {

/// `create_gitignore(dir, dir_for_ignorefile, names, case_insensitive)`: a matcher rooted at
/// `dir` reading `names` out of `dir_for_ignorefile`. A missing file is an empty matcher, as
/// the crate's existence check makes it.
Gitignore create_gitignore(const rtk::Path& dir, const rtk::Path& dir_for_ignorefile,
                           const std::vector<std::string_view>& names) {
  Gitignore empty;
  for (std::string_view name : names) {
    rtk::PathBuf gipath = dir_for_ignorefile.join(rtk::Path(name));
    if (!gipath.exists()) continue;
    rtk::Result<std::string> contents = rtk::fs::read_to_string(gipath);
    if (contents.is_err()) continue;
    return Gitignore::from_contents(dir, contents.value());
  }
  return empty;
}

/// `resolve_git_commondir`: `dir/.git`, or the `commondir` a worktree's `.git` file points at.
rtk::PathBuf resolve_git_commondir(const rtk::Path& dir, bool git_is_file) {
  rtk::PathBuf git_dir = dir.join(rtk::Path(".git"));
  if (!git_is_file) {
    return git_dir;
  }
  rtk::Result<std::string> contents = rtk::fs::read_to_string(git_dir);
  if (contents.is_err()) return git_dir;
  std::vector<std::string_view> lines = rtk::str::lines(contents.value());
  if (lines.empty()) return git_dir;
  std::string_view dot_git_line = lines[0];
  if (!rtk::str::starts_with(dot_git_line, "gitdir: ")) return git_dir;
  rtk::PathBuf real_git_dir{std::string(dot_git_line.substr(8))};
  rtk::Result<std::string> commondir_contents =
      rtk::fs::read_to_string(real_git_dir.join(rtk::Path("commondir")));
  if (commondir_contents.is_err()) return git_dir;
  std::vector<std::string_view> commondir_lines = rtk::str::lines(commondir_contents.value());
  if (commondir_lines.empty()) return git_dir;
  std::string_view commondir_line = commondir_lines[0];
  if (rtk::str::starts_with(commondir_line, ".")) {
    return real_git_dir.join(rtk::Path(commondir_line));
  }
  return rtk::PathBuf(std::string(commondir_line));
}

/// The `.git` marker of `dir`: `Some(is_file)` when it exists.
std::optional<bool> git_marker(const rtk::Path& dir) {
  rtk::Result<rtk::fs::Metadata> metadata =
      rtk::fs::symlink_metadata(dir.join(rtk::Path(".git")));
  if (metadata.is_err()) return std::nullopt;
  return metadata.value().is_file();
}

}  // namespace

std::optional<rtk::PathBuf> gitconfig_excludes_path() {
  // `parse_excludes_file`: the first `excludesfile` line of a gitconfig, tilde-expanded.
  auto parse_excludes_file = [](const std::string& data) -> std::optional<rtk::PathBuf> {
    std::vector<std::string_view> lines = rtk::str::lines(data);
    for (std::string_view line : lines) {
      std::string_view trimmed = rtk::str::trim_start(line);
      constexpr std::string_view KEY = "excludesfile";
      if (!rtk::str::starts_with(rtk::str::to_ascii_lowercase(trimmed), KEY)) continue;
      std::string_view rest = trimmed.substr(KEY.size());
      std::string_view after_eq = rtk::str::trim_start(rest);
      if (!rtk::str::starts_with(after_eq, "=")) continue;
      std::string_view value = rtk::str::trim(after_eq.substr(1));
      if (rtk::str::starts_with(value, "\"")) value = value.substr(1);
      if (rtk::str::ends_with(value, "\"")) value = value.substr(0, value.size() - 1);
      value = rtk::str::trim(value);
      if (value.empty()) continue;
      std::optional<rtk::PathBuf> home = rtk::core::user_dirs::home();
      std::string expanded(value);
      if (home.has_value()) {
        expanded = rtk::str::replace(expanded, "~", home->to_string_lossy());
      }
      return rtk::PathBuf(expanded);
    }
    return std::nullopt;
  };

  auto read_file = [](const rtk::Path& path) -> std::optional<std::string> {
    if (!path.is_file()) return std::nullopt;
    rtk::Result<std::string> contents = rtk::fs::read_to_string(path);
    if (contents.is_err()) return std::nullopt;
    return contents.value();
  };

  std::optional<rtk::PathBuf> home = rtk::core::user_dirs::home();
  std::optional<std::string> xdg = rtk::core::user_env::var("XDG_CONFIG_HOME");
  if (xdg.has_value() && xdg->empty()) xdg = std::nullopt;

  // $GIT_CONFIG_GLOBAL replaces both files below (git 2.32+).
  if (std::optional<std::string> global = rtk::core::user_env::var("GIT_CONFIG_GLOBAL");
      global.has_value() && !global->empty()) {
    if (std::optional<std::string> data = read_file(rtk::PathBuf(*global))) {
      if (std::optional<rtk::PathBuf> parsed = parse_excludes_file(*data)) return parsed;
    }
  }
  if (home.has_value()) {
    if (std::optional<std::string> data = read_file(home->join(rtk::Path(".gitconfig")))) {
      if (std::optional<rtk::PathBuf> parsed = parse_excludes_file(*data)) return parsed;
    }
  }
  rtk::PathBuf config_root = xdg.has_value() ? rtk::PathBuf(*xdg)
                                             : home.has_value()
                                                   ? home->join(rtk::Path(".config"))
                                                   : rtk::PathBuf();
  if (!config_root.empty()) {
    if (std::optional<std::string> data = read_file(config_root.join(rtk::Path("git/config")))) {
      if (std::optional<rtk::PathBuf> parsed = parse_excludes_file(*data)) return parsed;
    }
  }
  if (std::optional<std::string> system =
          rtk::core::user_env::var("GIT_CONFIG_SYSTEM");
      system.has_value() && !system->empty()) {
    if (std::optional<std::string> data = read_file(rtk::PathBuf(*system))) {
      if (std::optional<rtk::PathBuf> parsed = parse_excludes_file(*data)) return parsed;
    }
  }
  if (std::optional<std::string> data = read_file(rtk::PathBuf("/etc/gitconfig"))) {
    if (std::optional<rtk::PathBuf> parsed = parse_excludes_file(*data)) return parsed;
  }
  // `excludes_file_default`: $XDG_CONFIG_HOME/git/ignore, else ~/.config/git/ignore.
  if (xdg.has_value()) {
    return rtk::PathBuf(*xdg).join(rtk::Path("git/ignore"));
  }
  if (home.has_value()) {
    return home->join(rtk::Path(".config/git/ignore"));
  }
  return std::nullopt;
}

Ignore Ignore::root(IgnoreOptions opts) {
  Ignore ignore;
  auto root_node = std::make_shared<IgnoreNode>();
  root_node->is_absolute_parent = true;
  ignore.node_ = root_node;
  ignore.opts_ = opts;
  if (opts.git_global) {
    // `build_with_cwd`: the global matcher is rooted at the CWD, the path it matches.
    std::optional<rtk::PathBuf> excludes = gitconfig_excludes_path();
    if (excludes.has_value()) {
      rtk::Result<rtk::PathBuf> cwd = rtk::core::user_dirs::current_dir();
      rtk::PathBuf root_path = cwd.is_ok() ? cwd.value() : rtk::PathBuf("");
      if (excludes->is_file()) {
        rtk::Result<std::string> contents = rtk::fs::read_to_string(*excludes);
        if (contents.is_ok()) {
          ignore.git_global_matcher_ =
              Gitignore::from_contents(root_path, contents.value());
        }
      }
    }
  }
  return ignore;
}

Ignore Ignore::add_child(const rtk::Path& dir) const {
  auto node = std::make_shared<IgnoreNode>();
  node->dir = dir;
  node->parent = node_;

  // `add_child_path_with_found_ignore_files` with no prepared listing: it stats `.git`.
  std::optional<bool> git_type = git_marker(dir);
  bool has_git = git_type.has_value();
  node->has_git = has_git;

  node->ignore_matcher =
      opts_.ignore_ ? create_gitignore(dir, dir, {".ignore"}) : Gitignore();
  node->git_ignore_matcher =
      opts_.git_ignore ? create_gitignore(dir, dir, {".gitignore"}) : Gitignore();
  if (opts_.git_exclude && git_type.has_value()) {
    node->git_exclude_matcher = create_gitignore(
        dir, resolve_git_commondir(dir, *git_type), {"info/exclude"});
  }

  Ignore child;
  child.node_ = node;
  child.opts_ = opts_;
  child.git_global_matcher_ = git_global_matcher_;
  return child;
}

Ignore Ignore::add_parents(const rtk::Path& path) const {
  if (!opts_.parents && !opts_.git_ignore && !opts_.git_exclude && !opts_.git_global) {
    return *this;
  }
  rtk::Result<rtk::PathBuf> canonical = rtk::fs::canonicalize(path);
  if (canonical.is_err()) {
    return *this;
  }
  // List of parents, from child to root.
  std::vector<rtk::PathBuf> parents;
  {
    std::optional<rtk::Path> current = canonical.value();
    while (current.has_value()) {
      std::optional<rtk::Path> parent = current->parent();
      if (!parent.has_value() || parent->empty()) {
        if (!current->empty() && parent.has_value()) parents.push_back(*parent);
        break;
      }
      parents.push_back(*parent);
      current = parent;
    }
  }
  Ignore ignore = *this;
  for (auto it = parents.rbegin(); it != parents.rend(); ++it) {
    Ignore node = ignore.add_child(*it);
    auto igtmp = std::const_pointer_cast<IgnoreNode>(node.node_);
    igtmp->is_absolute_parent = true;
    // `add_child_path` already checked repository markers when needed.
    igtmp->has_git = igtmp->has_git && opts_.git_ignore;
    ignore.node_ = igtmp;
  }
  return ignore;
}

IgnoreMatch Ignore::matched(std::string_view path, bool is_dir) const {
  // We need to be careful with our path. If it has a leading ./, then
  // strip it because it causes nothing but trouble.
  std::optional<std::string_view> stripped = strip_bytes("./", path);
  if (stripped.has_value()) path = *stripped;

  // Overrides and types are empty for every `find_cmd` walk (the builder sets neither), so
  // `matched`'s override and type steps cannot fire and are not carried.

  IgnoreMatch whitelisted;
  // `any_git = !opts.require_git || parents().any(|ig| ig.inner.has_git)`; `require_git` is
  // the crate's default `true` and `find_cmd` never clears it.
  bool any_git = false;
  for (const IgnoreNode* node = node_.get(); node != nullptr; node = node->parent.get()) {
    if (node->has_git) {
      any_git = true;
      break;
    }
  }
  bool saw_git = false;
  IgnoreMatch m_ignore;
  IgnoreMatch m_gi;
  IgnoreMatch m_gi_exclude;

  for (const IgnoreNode* node = node_.get(); node != nullptr; node = node->parent.get()) {
    if (m_ignore.kind == IgnoreMatch::Kind::None) {
      m_ignore = node->ignore_matcher.matched(path, is_dir);
    }
    if (any_git && !saw_git && m_gi.kind == IgnoreMatch::Kind::None) {
      m_gi = node->git_ignore_matcher.matched(path, is_dir);
    }
    if (any_git && !saw_git && m_gi_exclude.kind == IgnoreMatch::Kind::None) {
      m_gi_exclude = node->git_exclude_matcher.matched(path, is_dir);
    }
    saw_git = saw_git || node->has_git;
    if (node->is_absolute_parent) break;
  }

  IgnoreMatch m_global;
  if (any_git) {
    m_global = git_global_matcher_.matched(path, is_dir);
  }

  for (const IgnoreMatch* m : {&m_ignore, &m_gi, &m_gi_exclude, &m_global}) {
    if (m->kind == IgnoreMatch::Kind::Ignore) {
      return *m;
    } else if (m->kind == IgnoreMatch::Kind::Whitelist) {
      whitelisted = *m;
    }
  }
  return whitelisted;
}

IgnoreMatch Ignore::matched_dir_entry(std::string_view path, bool is_dir) const {
  IgnoreMatch m = matched(path, is_dir);
  if (m.kind == IgnoreMatch::Kind::None && opts_.hidden && is_hidden_path(path)) {
    return IgnoreMatch{IgnoreMatch::Kind::Ignore, nullptr};
  }
  return m;
}

std::vector<WalkEntry> walk(const rtk::Path& path, const WalkBuilderOptions& options) {
  IgnoreOptions ignore_opts;
  ignore_opts.hidden = options.hidden;
  ignore_opts.parents = options.parents;
  ignore_opts.git_global = options.git_global;
  ignore_opts.git_ignore = options.git_ignore;
  ignore_opts.git_exclude = options.git_exclude;
  Ignore ignore_root = Ignore::root(ignore_opts);

  std::vector<WalkEntry> out;

  // `WalkBuilder::new(p)`: a single root. walkdir yields it as depth 0 whether it is a file
  // or a directory; a directory's own contents come after it, unsorted, depth first.
  rtk::Result<rtk::fs::Metadata> root_metadata = rtk::fs::symlink_metadata(path);
  if (root_metadata.is_err()) {
    return out;
  }
  // walkdir yields an error for a missing root, and `.flatten()` drops it.
  rtk::fs::Metadata root_meta = root_metadata.value();
  bool root_is_dir = root_meta.is_dir();
  Ignore ignore = root_is_dir ? ignore_root.add_parents(path) : ignore_root;

  struct Frame {
    rtk::PathBuf dir;
    std::vector<rtk::fs::DirEntry> entries;
    size_t next = 0;
    size_t depth = 0;
    Ignore ignore;
  };
  std::vector<Frame> stack;

  WalkEntry root_entry;
  root_entry.path = path;
  root_entry.depth = 0;
  root_entry.is_dir = root_is_dir;
  root_entry.is_symlink = root_meta.is_symlink();
  out.push_back(root_entry);

  // `Walk::next` applies `add_child` to the root itself before descending, so the walked
  // directory's own ignore files apply to its entries.
  if (root_is_dir) {
    rtk::Result<std::vector<rtk::fs::DirEntry>> entries = rtk::fs::read_dir(path);
    if (entries.is_ok()) {
      Frame frame;
      frame.dir = path;
      frame.entries = entries.value();
      frame.depth = 0;
      frame.ignore = ignore.add_child(path);
      stack.push_back(std::move(frame));
    }
  } else if (root_meta.is_symlink()) {
    // walkdir's `follow_root_links` (on by default): a root symlink pointing at a directory
    // is descended into, while the root entry still reports itself as a symlink.
    rtk::Result<rtk::fs::Metadata> followed = rtk::fs::metadata(path);
    if (followed.is_ok() && followed.value().is_dir()) {
      rtk::Result<std::vector<rtk::fs::DirEntry>> entries = rtk::fs::read_dir(path);
      if (entries.is_ok()) {
        Frame frame;
        frame.dir = path;
        frame.entries = entries.value();
        frame.depth = 0;
        frame.ignore = ignore.add_child(path);
        stack.push_back(std::move(frame));
      }
    }
  }

  while (!stack.empty()) {
    Frame& frame = stack.back();
    if (frame.next >= frame.entries.size()) {
      stack.pop_back();
      continue;
    }
    const rtk::fs::DirEntry& entry = frame.entries[frame.next];
    frame.next += 1;

    size_t depth = frame.depth + 1;
    if (options.max_depth.has_value() && depth > *options.max_depth) {
      continue;
    }
    // `DirEntry::path()`: the parent's path joined with the entry's name, which compat's
    // `read_dir` already stored on the entry.
    rtk::PathBuf child_path = entry.path;

    // `DirEntry::from_entry`: the file type comes from the directory entry itself, so a
    // symlink is a symlink and is not descended into (`follow_links` is off).
    bool is_dir = entry.kind == rtk::fs::FileKind::Dir;
    bool is_symlink = entry.kind == rtk::fs::FileKind::Symlink;

    IgnoreMatch match = frame.ignore.matched_dir_entry(child_path.as_str(), is_dir);
    if (match.kind == IgnoreMatch::Kind::Ignore) {
      continue;
    }
    out.push_back(WalkEntry{child_path, depth, is_dir, is_symlink});

    if (is_dir) {
      rtk::Result<std::vector<rtk::fs::DirEntry>> entries = rtk::fs::read_dir(child_path);
      if (entries.is_err()) continue;
      Ignore child_ignore;
      if (options.max_depth.has_value() && depth == *options.max_depth) {
        // `add_child_with_entries(path, &[])`: the directory's depth cap means its ignore
        // files cannot apply to anything, so the matcher stays as it is.
        child_ignore = frame.ignore;
      } else {
        child_ignore = frame.ignore.add_child(child_path);
      }
      Frame child;
      child.dir = child_path;
      child.entries = entries.value();
      child.depth = depth;
      child.ignore = child_ignore;
      stack.push_back(std::move(child));
    }
  }
  return out;
}

}  // namespace rtk::cmds::system::find_cmd::detail::walk
