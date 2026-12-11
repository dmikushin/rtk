// Tests for src/core/shell/label_scan.rs, the test-only `mod label_scan` of
// core/shell.rs: a source scan that enforces the rule on `display_args` — a
// tracked label quotes the user's words, so none is built by joining argv with
// `" "`.
//
// The scan starts at every call that records a label, takes the arguments that
// carry it, and follows the `let` bindings they name, back to the nearest one
// before the call in the same function, destructured tuples included. A
// `.join(" ")` anywhere on that path fails the test. Other arguments, such as
// the output a filter closure formats, are never looked at.
//
// The scan reads Rust source: every pattern, and every path `no_tracked_label_
// is_a_space_join` walks, is Rust. That test guards the Rust tree, which the
// port deletes once both trees agree, so it skips when it finds no Rust source
// to scan; the four tests over planted code run either way.

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"

namespace {

using rtk::Regex;
using sv = std::string_view;

namespace label_scan {

/// The calls that record a label, and the positions of the arguments that carry it:
/// the tracker itself, the runner entry points, and the helpers that take a label and
/// pass it on.
struct LabelCall {
  Regex regex;
  std::vector<size_t> positions;
};

/// `static LABEL_CALLS: LazyLock<Vec<(Regex, &'static [usize])>>`
const std::vector<LabelCall>& label_calls() {
  static const std::vector<LabelCall> calls = [] {
    auto call = [](sv pattern) { return Regex(pattern); };
    std::vector<LabelCall> out;
    out.push_back({call(R"(\.track(?:_passthrough|_bytes)?\()"), {0, 1}});
    out.push_back(
        {call(
             R"(\b(?:runner::run|run_filtered|run_filtered_with_exit|run_streamed|run_err_cmd|run_test_cmd)\()"),
         {1, 2}});
    out.push_back({call(R"(\b(?:run_err_unrunnable|run_test_unrunnable)\()"), {0, 1}});
    // gh_cmd.rs, glab_cmd.rs: `(cmd, label, filter)`.
    out.push_back({call(R"(\b(?:run_gh_json|run_glab_json)\()"), {1}});
    // git_cmd.rs: `(bytes, label, rtk_label, timer, exit_code)`.
    out.push_back({call(R"(\bemit_raw_bytes_passthrough\()"), {1, 2}});
    // aws_cmd.rs: `(subcommand, args, verbose, full_sub)`.
    out.push_back({call(R"(\brun_generic\()"), {3}});
    // tracking.rs: `(command, error, fallback_succeeded)`.
    out.push_back({call(R"(\brecord_parse_failure_silent\()"), {0}});
    // search.rs: `(timer, engine, args, real_cmd, ..)`.
    out.push_back({call(R"(\bpassthrough\()"), {3}});
    return out;
  }();
  return calls;
}

const Regex& INLINE_ARG() {
  static const Regex re(R"(\{([A-Za-z_]\w*))");
  return re;
}
const Regex& FN_ITEM() {
  static const Regex re(R"(\bfn\s+\w+)");
  return re;
}
const Regex& RAW_STRING_OPEN() {
  static const Regex re(R"re(^b?r(#*)")re");
  return re;
}
const Regex& TUPLE_LET() {
  static const Regex re(R"(\blet\s+\()");
  return re;
}
const Regex& IDENT() {
  static const Regex re(R"(\b[A-Za-z_]\w*\b)");
  return re;
}

/// The next char of `code` from byte `i` on, and its length: one step of
/// `while let Some(c) = code[i..].chars().next()`.
std::optional<std::pair<char32_t, size_t>> char_at(sv code, size_t i) {
  if (i >= code.size()) return std::nullopt;
  const auto [c, len] = rtk::str::decode_at(code, i);
  return std::make_pair(c, len);
}

/// The char of `code` that ends right before byte `i`: `code[..i].chars().next_back()`.
/// Decoded backwards from `i`, which is O(1) — `rtk::str::last_char(code.substr(0, i))`
/// is the same answer for O(i), and the walk below makes that quadratic.
std::optional<char32_t> prev_char(sv code, size_t i) {
  size_t start = i;
  while (start > 0 && (static_cast<unsigned char>(code[start - 1]) & 0xc0) == 0x80) --start;
  if (start == 0) return std::nullopt;
  return rtk::str::decode_at(code, start - 1).first;
}

/// Length of the string literal `code` starts with, its quotes included.
size_t string_len(sv code) {
  size_t i = 0;
  const std::optional<std::pair<char32_t, size_t>> open = char_at(code, 0);
  if (open.has_value()) i = open->second;  // `.skip(1)` steps over the opening quote
  while (true) {
    const std::optional<std::pair<char32_t, size_t>> step = char_at(code, i);
    if (!step.has_value()) break;
    const auto [c, len] = *step;
    if (c == '\\') {
      const std::optional<std::pair<char32_t, size_t>> escaped = char_at(code, i + len);
      if (!escaped.has_value()) break;
      i += len + escaped->second;
      continue;
    }
    if (c == '"') return i + 1;
    i += len;
  }
  return code.size();
}

/// Length of the character literal `code` starts with, or `None` for a lifetime.
std::optional<size_t> char_literal_len(sv code) {
  const sv rest = code.substr(1);
  if (rtk::str::starts_with(rest, '\\')) {
    const std::optional<size_t> at = rtk::str::find(rest.substr(2), '\'');
    if (!at.has_value()) return std::nullopt;
    return *at + 4;
  }
  const std::optional<char32_t> c = rtk::str::first_char(rest);
  if (!c.has_value()) return std::nullopt;
  const size_t len = rtk::str::len_utf8(*c);
  if (!rtk::str::starts_with(rest.substr(len), '\'')) return std::nullopt;
  return len + 2;
}

/// Length of the comment or literal (string, raw string, byte string, character) that
/// starts `code`, if one does. `after_ident` says the previous character belongs to an
/// identifier, where an `r` or `b` is part of the name rather than a literal prefix.
std::optional<size_t> skipped_len(sv code, bool after_ident) {
  if (rtk::str::starts_with(code, "//")) {
    return rtk::str::find(code, '\n').value_or(code.size());
  }
  const std::optional<sv> comment = rtk::str::strip_prefix(code, "/*");
  if (comment.has_value()) {
    const std::optional<size_t> at = rtk::str::find(*comment, "*/");
    return at.has_value() ? std::optional<size_t>(*at + 4) : std::optional<size_t>(code.size());
  }
  if (!after_ident) {
    const std::optional<rtk::Captures> open = RAW_STRING_OPEN().captures(code);
    if (open.has_value()) {
      const std::string close = fmt::format("\"{}", (*open)[1]);
      const size_t start = open->get(0).has_value() ? open->get(0)->end() : 0;
      const std::optional<size_t> at = rtk::str::find(code.substr(start), close);
      return at.has_value() ? std::optional<size_t>(start + *at + close.size())
                            : std::optional<size_t>(code.size());
    }
    const std::optional<sv> rest = rtk::str::strip_prefix(code, 'b');
    if (rest.has_value() && rtk::str::starts_with(*rest, '"')) {
      const std::optional<size_t> len = skipped_len(*rest, false);
      if (len.has_value()) return *len + 1;
    }
    if (rest.has_value() && rtk::str::starts_with(*rest, '\'')) {
      const std::optional<size_t> len = skipped_len(*rest, false);
      if (len.has_value()) return *len + 1;
    }
  }
  const std::optional<char32_t> c = rtk::str::first_char(code);
  if (!c.has_value()) return std::nullopt;
  if (*c == '"') return string_len(code);
  if (*c == '\'') return char_literal_len(code);
  return std::nullopt;
}

/// The comments and literals of `code` as `(offset, length)` pairs, in source order.
std::vector<std::pair<size_t, size_t>> skipped_spans(sv code) {
  std::vector<std::pair<size_t, size_t>> spans;
  size_t i = 0;
  while (true) {
    const std::optional<std::pair<char32_t, size_t>> step = char_at(code, i);
    if (!step.has_value()) break;
    const auto [c, len] = *step;
    bool after_ident = false;
    if (i > 0) {
      const std::optional<char32_t> previous = prev_char(code, i);
      after_ident = previous.has_value() && (rtk::str::is_alphanumeric(*previous) || *previous == '_');
    }
    const std::optional<size_t> skipped = skipped_len(code.substr(i), after_ident);
    if (skipped.has_value()) {
      spans.push_back({i, *skipped});
      i += *skipped;
    } else {
      i += len;
    }
  }
  return spans;
}

/// `code` with every comment and literal blanked to spaces, newlines kept, so offsets
/// still line up with `code` but nothing inside them reads as a call or a binding.
std::string blanked(sv code) {
  std::string out;
  out.reserve(code.size());
  size_t i = 0;
  for (const auto& [at, len] : skipped_spans(code)) {
    out.append(code.substr(i, at - i));
    for (const char b : code.substr(at, len)) out.push_back(b == '\n' ? '\n' : ' ');
    i = at + len;
  }
  out.append(code.substr(i));
  return out;
}

/// Length of the `<..>` generic list `code` starts with, nested lists included.
size_t generics_len(sv code) {
  size_t depth = 0;
  for (const auto& [at, c] : rtk::str::char_indices(code)) {
    if (c == '<') {
      ++depth;
    } else if (c == '>') {
      --depth;
      if (depth == 0) return at + 1;
    }
  }
  return code.size();
}

/// The characters of `blank` outside any bracket opened in it, with their offsets, up to
/// and including the first closer that has no opener. `blank` is [`blanked`] text, so no
/// comment or literal reaches this scan. Closure parameters (`|a, b|`) and turbofish
/// generics (`::<A, B>`) count as brackets, so their commas do not split an argument list.
std::vector<std::pair<size_t, char32_t>> top_level(sv blank) {
  std::vector<std::pair<size_t, char32_t>> out;
  size_t depth = 0;
  bool at_arg_start = true;
  size_t i = 0;
  while (true) {
    const std::optional<std::pair<char32_t, size_t>> step = char_at(blank, i);
    if (!step.has_value()) break;
    const auto [c, len0] = *step;
    const sv rest = blank.substr(i);
    if (at_arg_start && rtk::str::starts_with(rest, "move") &&
        rtk::str::starts_with(rest.substr(4), ' ')) {
      i += 4;
      continue;
    }
    if (at_arg_start && rtk::str::starts_with(rest, "move") &&
        rtk::str::starts_with(rest.substr(4), '|')) {
      i += 4;
      continue;
    }
    size_t len = len0;
    if (c == '|' && at_arg_start) {
      const std::optional<size_t> close = rtk::str::find(rest.substr(1), '|');
      len = close.has_value() ? *close + 2 : rest.size();
    } else if (c == '<' && rtk::str::ends_with(blank.substr(0, i), "::")) {
      len = generics_len(rest);
    }
    if (c == '(' || c == '[' || c == '{') {
      ++depth;
    } else if ((c == ')' || c == ']' || c == '}') && depth == 0) {
      out.push_back({i, c});
      break;
    } else if (c == ')' || c == ']' || c == '}') {
      --depth;
    } else if ((c == '|' || c == '<') && len > 1) {
      // A closure parameter list or a turbofish is not a separator.
    } else if (depth == 0) {
      out.push_back({i, c});
    }
    if (!rtk::str::is_whitespace(c)) {
      at_arg_start = depth == 0 && c == ',';
    }
    i += len;
  }
  return out;
}

/// A stretch of source next to its [`blanked`] copy. The two have the same length, so one
/// offset addresses both: structure is read from `blank`, text is taken from `code`.
struct Text {
  sv code;
  sv blank;

  static Text new_(sv code, sv blank) { return Text{code, blank}; }

  Text from(size_t start) const { return range(start, code.size()); }

  Text range(size_t start, size_t end) const {
    return new_(code.substr(start, end - start), blank.substr(start, end - start));
  }

  /// Without the whitespace around `code`.
  Text trimmed() const {
    const size_t lead = code.size() - rtk::str::trim_start(code).size();
    const size_t kept = rtk::str::trim(code).size();
    return range(lead, lead + kept);
  }
};

/// The arguments of the call whose text starts right after its `(`.
std::vector<Text> call_args(Text text) {
  std::vector<Text> args;
  size_t start = 0;
  for (const auto& [at, c] : top_level(text.blank)) {
    if (c == ',' || c == ')') {
      args.push_back(text.range(start, at).trimmed());
      start = at + 1;
    }
    if (c == ')') break;
  }
  return args;
}

/// The statement starting at the beginning of `text`, up to its `;`.
Text statement(Text text) {
  size_t end = text.code.size();
  for (const auto& [at, c] : top_level(text.blank)) {
    if (c == ';') {
      end = at;
      break;
    }
  }
  return text.range(0, end);
}

/// The names an expression reads, `{name}` format arguments of its literals included.
/// Comments are not read.
std::vector<std::string> names(Text expr) {
  std::vector<std::string> out;
  for (const auto& [at, len] : skipped_spans(expr.code)) {
    const sv span = expr.code.substr(at, len);
    if (rtk::str::starts_with(span, "//") || rtk::str::starts_with(span, "/*")) continue;
    for (const rtk::Captures& c : INLINE_ARG().captures_iter(span)) {
      out.push_back(std::string(c[1]));
    }
  }
  for (const rtk::Match& m : IDENT().find_iter(expr.blank)) {
    out.push_back(std::string(m.as_str()));
  }
  return out;
}

/// What the last `let` in `text` binds `name` to: the statement `let name = ..`, or for
/// `let (.., name, ..) = (.., expr, ..)` the matching element. The whole statement when a
/// destructured right side is not a tuple of the same length.
std::optional<Text> binding(Text text, const std::string& name) {
  const Regex plain(fmt::format(R"(\blet\s+(?:mut\s+)?{}\b)", name));
  const Regex tuple(fmt::format(R"(^let\s+\(([^()=]*\b{}\b[^()=]*)\)\s*=)", name));
  std::optional<size_t> at;
  for (const rtk::Match& m : plain.find_iter(text.blank)) {
    if (!at.has_value() || m.start() > *at) at = m.start();
  }
  for (const rtk::Match& m : TUPLE_LET().find_iter(text.blank)) {
    if (!tuple.is_match(text.blank.substr(m.start()))) continue;
    if (!at.has_value() || m.start() > *at) at = m.start();
  }
  if (!at.has_value()) return std::nullopt;
  const Text stmt = statement(text.from(*at));
  const std::optional<rtk::Captures> pattern = tuple.captures(stmt.blank);
  if (!pattern.has_value()) {
    return stmt;
  }
  std::vector<std::string> names;
  for (sv n : rtk::str::split(pattern->operator[](1), ',')) {
    n = rtk::str::trim(n);
    n = rtk::str::trim_start_matches(n, '&');
    n = rtk::str::trim_start_matches(n, "mut ");
    names.push_back(std::string(rtk::str::trim(n)));
  }
  const Text rhs = stmt.from(pattern->get(0).has_value() ? pattern->get(0)->end() : 0);
  const size_t lead = rhs.blank.size() - rtk::str::trim_start(rhs.blank).size();
  std::vector<Text> elements;
  if (rtk::str::starts_with(rhs.blank.substr(lead), '(')) {
    elements = call_args(rhs.from(lead + 1));
  }
  const auto position = std::find(names.begin(), names.end(), name);
  if (position != names.end() && elements.size() == names.size()) {
    return elements[static_cast<size_t>(position - names.begin())];
  }
  return stmt;
}

/// Whether `expr` calls `.join(" ")` outside any comment or literal.
bool joins_with_a_space(Text expr) {
  for (const size_t at : rtk::str::match_indices(expr.blank, ".join(")) {
    if (rtk::str::starts_with(expr.code.substr(at), R"(.join(" ")")) return true;
  }
  return false;
}

/// How many label calls `code` makes, and the label expressions among them that reach a
/// `.join(" ")`.
std::pair<size_t, std::vector<std::string>> space_joined_labels(sv code) {
  const std::string blank = blanked(code);
  const Text whole = Text::new_(code, blank);
  size_t calls = 0;
  std::vector<std::string> offenders;
  for (const LabelCall& call : label_calls()) {
    for (const rtk::Match& head : call.regex.find_iter(blank)) {
      if (rtk::str::ends_with(rtk::str::trim_end(blank.substr(0, head.start())), "fn")) {
        continue;
      }
      ++calls;
      // Where the enclosing function starts: a binding before it is another function's.
      size_t body = 0;
      for (const rtk::Match& item : FN_ITEM().find_iter(blank.substr(0, head.start()))) {
        body = item.start();
      }
      const std::vector<Text> args = call_args(whole.from(head.end()));
      std::vector<Text> todo;
      for (const size_t i : call.positions) {
        if (i < args.size()) todo.push_back(args[i]);
      }
      std::vector<std::string> seen;
      while (!todo.empty()) {
        const Text expr = todo.back();
        todo.pop_back();
        if (joins_with_a_space(expr)) {
          const std::vector<sv> lines = rtk::str::lines(expr.code);
          const sv line = lines.empty() ? expr.code : lines[0];
          offenders.push_back(std::string(rtk::str::trim(line)));
          break;
        }
        for (const std::string& name : names(expr)) {
          if (std::find(seen.begin(), seen.end(), name) != seen.end()) continue;
          const std::optional<Text> bound = binding(whole.range(body, head.start()), name);
          if (bound.has_value()) todo.push_back(*bound);
          seen.push_back(name);
        }
      }
    }
  }
  return {calls, offenders};
}

}  // namespace label_scan

}  // namespace

TEST(LabelScan, the_scan_follows_a_label_and_ignores_the_output) {
  const std::string code = R"(
            fn f(args: &[String]) {
                let words = args.join(" ");
                let tracked = format!("git log {}", words);
                timer.track(&tracked, &format!("rtk {tracked}"), &raw, &lines.join(" "));
                let label = display_args(args);
                runner::run_filtered(cmd, "docker", &label, |raw| raw.join(" "), opts);
            }
            fn g(args: &[String]) {
                let shown = args.join(" ");
                println!("{shown}");
            }
            fn h(cmd: Command) {
                runner::run_filtered(cmd, "docker", &shown, |raw| raw, opts);
            }
        )";
  const auto [calls, offenders] = label_scan::space_joined_labels(code);
  EXPECT_EQ(calls, 3u);
  EXPECT_EQ(offenders, (std::vector<std::string>{R"(let words = args.join(" "))"}));
}

/// The helpers that pass a label on are calls too, and a label bound by destructuring
/// is followed to its own element of the tuple.
TEST(LabelScan, the_scan_covers_label_helpers_and_destructuring) {
  const std::string code = R"##(
            fn f(args: &[String]) {
                run_gh_json(cmd, &args.join(" "), |v| v.to_string());
                run_generic(sub, args, 0, &args.join(" "));
                emit_raw_bytes_passthrough(&bytes, &display_args(args), "rtk x", &timer, 0);
                let (label, rtk) = (args.join(" "), 1);
                timer.track(&label, "rtk x", &raw, &shown);
            }
            fn g(args: &[String]) {
                let (label, shown) = (display_args(args), lines.join(" "));
                timer.track(&label, "rtk x", &raw, &shown);
            }
            fn h(args: &[String]) {
                let raw_command = args.join(" ");
                core::tracking::record_parse_failure_silent(&raw_command, &message, true);
                emit_raw_bytes_passthrough(move |a, b| a, &args.join(" "), "rtk x", &t, 0);
                runner::run(cmd, from_fn::<A, B>(x), &args.join(" "), mode, opts);
                runner::run_filtered(cmd, "x", &display_args(args), |a, b| a.join(" "), o);
            }
            fn k(args: &[String]) {
                // timer.track(&args.join(" "), "rtk x", &raw, &shown);
                /* runner::run(cmd, "x", &args.join(" "), mode, opts); */
                let pattern = r"\.track(&x, &y)";
                runner::run_filtered(cmd, r#"x", y"#, &args.join(" "), |raw| raw, o);
            }
        )##";
  auto [calls, offenders] = label_scan::space_joined_labels(code);
  std::sort(offenders.begin(), offenders.end());
  EXPECT_EQ(calls, 10u);
  EXPECT_EQ(offenders, (std::vector<std::string>{
                           R"(&args.join(" "))", R"(&args.join(" "))", R"(&args.join(" "))",
                           R"(&args.join(" "))", R"(&args.join(" "))", R"(args.join(" "))",
                           R"(let raw_command = args.join(" "))"}));
}

/// A comment inside an argument or a binding is not code, whatever it mentions.
TEST(LabelScan, a_comment_inside_a_label_is_not_an_offender) {
  const std::string code = R"(
            fn f(args: &[String]) {
                timer.track(&tracked /* was args.join(" ") */, "rtk x", &raw, &shown);
                let label = format!(
                    // old: words.join(" ")
                    "git {}",
                    display_args(args)
                );
                timer.track(&label, "rtk x", &raw, &shown);
            }
            fn g(args: &[String]) {
                timer.track(&args /* note */ .join(" "), "rtk x", &raw, &shown);
            }
        )";
  const auto [calls, offenders] = label_scan::space_joined_labels(code);
  EXPECT_EQ(calls, 3u);
  EXPECT_EQ(offenders, (std::vector<std::string>{R"(&args /* note */ .join(" "))"}));
}

TEST(LabelScan, a_name_inside_a_comment_is_not_followed) {
  const std::string code = R"(
            fn f(args: &[String]) {
                let words = args.join(" ");
                timer.track(&label /* was "{words}" */, "rtk x", &raw, &shown);
            }
            fn g(args: &[String]) {
                let words = args.join(" ");
                timer.track(&format!("git {words}"), "rtk x", &raw, &shown);
            }
        )";
  const auto [calls, offenders] = label_scan::space_joined_labels(code);
  EXPECT_EQ(calls, 2u);
  EXPECT_EQ(offenders, (std::vector<std::string>{R"(let words = args.join(" "))"}));
}

TEST(LabelScan, no_tracked_label_is_a_space_join) {
  // `env!("CARGO_MANIFEST_DIR")`: RTK_SOURCE_ROOT is the repository root the
  // test build was pointed at.
  const rtk::Path root(RTK_SOURCE_ROOT);
  size_t calls = 0;
  std::vector<std::string> offenders;
  for (const rtk::PathBuf& path : rtk::core::test_isolation::source_files(root.join(rtk::Path("src")))) {
    const rtk::Result<std::string> read = rtk::fs::read_to_string(path);
    ASSERT_TRUE(read.is_ok()) << "read source: " << read.error().to_string();
    const std::string code = rtk::core::test_isolation::without_test_items(read.value());
    const auto [found, joined] = label_scan::space_joined_labels(code);
    calls += found;
    const std::optional<rtk::Path> relative = path.strip_prefix(root);
    const std::string shown = (relative.has_value() ? *relative : path).display();
    for (const std::string& expr : joined) offenders.push_back(fmt::format("{}: {}", shown, expr));
  }
  // The sources are found through a path baked in at compile time; a run that reached
  // none of them would otherwise report success.
  EXPECT_GT(calls, 100u) << "the scan reached only " << calls << " label calls";
  std::string joined;
  for (const std::string& expr : offenders) joined += fmt::format("\n  {}", expr);
  EXPECT_TRUE(offenders.empty())
      << "these labels join argv with spaces, so `a b` and 'a b' record the same text; "
         "build them with `display_args` (or `quote_word` for one word):"
      << joined;
}
