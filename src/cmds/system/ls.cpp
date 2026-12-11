//! Filters directory listings into a compact tree format.

#include "cmds/system/ls.hpp"

#include "cmds/system/constants.hpp"
#include "compat/io.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/args_utils.hpp"
#include "core/guard.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <algorithm>
#include <memory>

namespace rtk::cmds::system::ls {

using rtk::cmds::system::constants::NOISE_DIRS;
using rtk::core::arg_tokenizer::tokenize_grammar;

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  std::vector<std::string> restored = rtk::core::args_utils::restore_double_dash(args);
  const std::vector<std::string>& args_restored = restored;
  detail::LsPlan planned = detail::plan(args_restored);

  rtk::Command cmd = rtk::core::utils::resolved_command("ls");
  cmd.env("LC_ALL", "C");
  rtk::core::utils::child_args(cmd, planned.child_args);

  std::string label = args_restored.empty() ? std::string(".")
                                            : rtk::core::shell::display_args(args_restored);

  std::optional<std::pair<std::string, bool>> native = detail::native_listing(args_restored);
  std::optional<std::string_view> listed;
  if (native.has_value() && (native->second || !native->first.empty())) {
    listed = native->first;
  }

  return rtk::core::runner::run_filtered_with_exit(
      std::move(cmd), "ls", label,
      [&native, listed, &planned, verbose](std::string_view raw, int32_t code) {
        if (code == 0) {
          return detail::render(raw, listed, planned.show_all, planned.show_long, verbose);
        }
        if (native.has_value()) {
          return std::string(rtk::core::guard::never_worse(native->first, raw));
        }
        return std::string(raw);
      },
      rtk::core::runner::RunOptions::stdout_only().no_trailing_newline());
}

namespace detail {

const rtk::Regex& LS_DATE_RE() {
  static const rtk::Regex regex(
      R"re(\s+(Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec)\s+\d{1,2}\s+(?:\d{4}|\d{2}:\d{2})\s+)re");
  return regex;
}

std::optional<std::string_view> resolve_abbrev(const std::vector<std::string_view>& candidates,
                                               std::string_view name) {
  for (const auto& candidate : candidates) {
    if (candidate == name) {
      return candidate;
    }
  }
  std::optional<std::string_view> first;
  for (const auto& candidate : candidates) {
    if (rtk::str::starts_with(candidate, name)) {
      if (first.has_value()) {
        return std::nullopt;
      }
      first = candidate;
    }
  }
  return first;
}

const Grammar& grammar(Flavor flavor) {
  switch (flavor) {
    case Flavor::Gnu:
      return GNU_GRAMMAR;
    case Flavor::Bsd:
      return BSD_GRAMMAR;
  }
  return GNU_GRAMMAR;
}

bool is_short_in(const Token& token, const std::vector<char32_t>& letters) {
  std::vector<char32_t> chars = rtk::str::chars(token.text);
  if (token.kind != TokenKind::Short) {
    return false;
  }
  if (chars.size() != 1) {
    return false;
  }
  return std::find(letters.begin(), letters.end(), chars[0]) != letters.end();
}

bool shows_dotfiles(const std::vector<Token>& tokens) {
  for (const auto& t : tokens) {
    if (is_short_in(t, {'a', 'A'})) return true;
    const Flag* flag = t.flag();
    if (flag != nullptr && (*flag == ALL || *flag == ALMOST_ALL)) return true;
  }
  return false;
}

LsPlan plan(const std::vector<std::string>& args) { return plan_for(args, HOST_FLAVOR); }

LsPlan plan_for(const std::vector<std::string>& args, Flavor flavor) {
  std::vector<Token> tokens = tokenize_grammar(args, grammar(flavor));

  bool show_all = shows_dotfiles(tokens);

  // Per `man ls`, the long listing is triggered by `-l` and also implied by
  // `-g`, `-n` (`--numeric-uid-gid`), `-o`, `--full-time` or GNU `--format=long` and
  // `--format=verbose`. In any of those cases we preserve permission info as octal.
  bool show_long = false;
  for (const auto& t : tokens) {
    if (is_short_in(t, {'l', 'g', 'n', 'o'})) {
      show_long = true;
      break;
    }
    const Flag* flag = t.flag();
    if (flag == nullptr) continue;
    if (*flag == FORMAT) {
      std::optional<std::string_view> word = t.value(tokens);
      std::optional<std::string_view> resolved;
      if (word.has_value()) {
        resolved = resolve_abbrev({FORMAT_WORDS, FORMAT_WORDS + std::size(FORMAT_WORDS)}, *word);
      }
      if (resolved.has_value() && (*resolved == "long" || *resolved == "verbose")) {
        show_long = true;
        break;
      }
    } else if (*flag == FULL_TIME || *flag == NUMERIC_UID_GID) {
      show_long = true;
      break;
    }
  }

  return LsPlan{show_all, show_long, build_child_args(tokens)};
}

std::optional<size_t> dangling_value_flag(const std::vector<Token>& tokens) {
  if (tokens.empty()) {
    return std::nullopt;
  }
  size_t index = tokens.size() - 1;
  const Token& last = tokens[index];
  std::optional<ValueSpec> spec = last.value_spec();
  if (!spec.has_value()) {
    return std::nullopt;
  }
  bool attached_only =
      std::holds_alternative<rtk::core::arg_tokenizer::Attachment::AttachedOnly>(
          spec->attachment.value);
  if (!attached_only && !last.value(tokens).has_value()) {
    return index;
  }
  return std::nullopt;
}

std::vector<std::string> build_child_args(const std::vector<Token>& tokens) {
  // RTK asks for its own long listing, so `-l`/`-a`/`--all` from the user are redundant, and
  // the human-readable ones would pre-format the sizes RTK renders itself. Bare spellings
  // only: `--all=x` is an error the child still has to report.
  bool wants_all = false;
  for (const auto& t : tokens) {
    if (is_short_in(t, {'a'}) || t.is(ALL)) {
      wants_all = true;
      break;
    }
  }
  std::vector<std::string> child_args = {wants_all ? "-la" : "-l"};

  std::optional<size_t> dangling = dangling_value_flag(tokens);

  for (size_t index = 0; index < tokens.size(); index++) {
    const Token& token = tokens[index];
    if (dangling.has_value() && *dangling == index) {
      continue;
    }
    switch (token.kind) {
      case TokenKind::Long: {
        std::optional<std::string_view> value = token.value(tokens);
        if (value.has_value()) {
          child_args.push_back(fmt::format("--{}={}", token.text, *value));
        } else if (const Flag* flag = token.flag();
                   flag != nullptr && (*flag == ALL || *flag == HUMAN_READABLE || *flag == SI)) {
        } else {
          child_args.push_back(fmt::format("--{}", token.text));
        }
        break;
      }
      case TokenKind::Short: {
        std::optional<std::string_view> value = token.value(tokens);
        if (value.has_value()) {
          child_args.push_back(fmt::format("-{}", token.text));
          child_args.push_back(std::string(*value));
        } else if (is_short_in(token, {'l', 'a', 'h'})) {
        } else {
          child_args.push_back(fmt::format("-{}", token.text));
        }
        break;
      }
      default:
        break;
    }
  }

  // The boundary protects a path the user wrote with their own `--`, or one that merely starts
  // with a dash, from being re-read as flags. A flag still waiting for its value would eat it
  // instead, so that flag goes last and the boundary is dropped — letting the child report the
  // missing argument, which is what real ls does.
  if (!dangling.has_value()) {
    child_args.push_back("--");
  }

  size_t before = child_args.size();
  std::vector<std::string> positionals;
  for (const auto& t : tokens) {
    if (t.is_free_positional()) positionals.push_back(std::string(t.text));
  }
  child_args.insert(child_args.end(), positionals.begin(), positionals.end());
  if (child_args.size() == before) {
    child_args.push_back(".");
  }

  if (dangling.has_value()) {
    const Token& token = tokens[*dangling];
    std::string_view dashes = token.kind == TokenKind::Long ? "--" : "-";
    child_args.push_back(fmt::format("{}{}", dashes, token.text));
  }

  return child_args;
}

std::optional<std::pair<std::string, bool>> native_listing(const std::vector<std::string>& args) {
  rtk::Command cmd = rtk::core::utils::resolved_command("ls");
  rtk::core::utils::child_args(cmd, args);
  cmd.stdin(rtk::Stdio::null()).stderr(rtk::Stdio::null());
  rtk::Result<rtk::Output> output = cmd.output();
  if (output.is_err()) {
    return std::nullopt;
  }
  return std::make_pair(rtk::str::from_utf8_lossy(output.value().stdout_),
                        output.value().status.success());
}

std::string render(std::string_view raw, std::optional<std::string_view> native, bool show_all,
                   bool show_long, uint8_t verbose) {
  CompactLs compact = compact_ls(raw, show_all, show_long);
  const std::string& entries = compact.entries;
  size_t parsed_count = compact.parsed_count;
  const std::vector<std::string>& truncated = compact.truncated;
  const std::vector<std::string>& filtered = compact.filtered;

  // If no lines were parsed (e.g., unrecognized locale), fall back to raw output.
  // This is safer than returning "(empty)" for a non-empty directory.
  bool has_real_content = false;
  for (std::string_view l : rtk::str::lines(raw)) {
    if (!rtk::str::starts_with(l, "total ") && !l.empty() && !is_dotdir(l)) {
      has_real_content = true;
      break;
    }
  }
  if (parsed_count == 0 && has_real_content) {
    if (native.has_value()) {
      return std::string(rtk::core::guard::never_worse(*native, raw));
    }
    return std::string(raw);
  }

  if (native.has_value() && rtk::core::tracking::estimate_tokens(entries) >
                               rtk::core::tracking::estimate_tokens(*native)) {
    return std::string(*native);
  }

  std::string out = entries;

  if (std::optional<std::string> hint = hidden_hint(truncated, filtered)) {
    out += *hint;
    out.push_back('\n');
  }

  if (verbose > 0) {
    rtk::io::eprintln("Chars: {} → {} ({}% reduction)", raw.size(), out.size(),
                      !raw.empty() ? 100 - out.size() * 100 / raw.size() : 0);
  }
  if (native.has_value()) {
    return std::string(rtk::core::guard::never_worse(*native, out));
  }
  return out;
}

std::optional<std::string> hidden_hint(const std::vector<std::string>& truncated,
                                      const std::vector<std::string>& filtered) {
  if (truncated.empty() && filtered.empty()) {
    return std::nullopt;
  }
  std::string note;
  if (truncated.empty()) {
    note = fmt::format("... ({} filtered)", filtered.size());
  } else if (filtered.empty()) {
    note = fmt::format("... ({} more)", truncated.size());
  } else {
    note = fmt::format("... ({} more, {} filtered)", truncated.size(), filtered.size());
  }
  std::string hidden_only;
  for (const auto& line : truncated) {
    hidden_only += line;
    hidden_only.push_back('\n');
  }
  for (const auto& line : filtered) {
    hidden_only += line;
    hidden_only.push_back('\n');
  }
  std::optional<std::string> tee_hint =
      rtk::core::tee::force_tee_tail_hint(hidden_only, "ls-hidden", 1);
  if (tee_hint.has_value()) {
    return fmt::format("{}\n{}", note, *tee_hint);
  }
  return note;
}

std::string human_size(uint64_t bytes) {
  if (bytes >= 1'048'576) {
    return fmt::format("{:.1f}M", static_cast<double>(bytes) / 1'048'576.0);
  } else if (bytes >= 1024) {
    return fmt::format("{:.1f}K", static_cast<double>(bytes) / 1024.0);
  } else {
    return fmt::format("{}B", bytes);
  }
}

std::optional<std::tuple<char, std::string, uint64_t, std::string>> parse_ls_line(
    std::string_view line) {
  // Skip . and .. entries before date parsing (works for non-English locales too)
  if (is_dotdir(line)) {
    return std::nullopt;
  }

  std::optional<rtk::Match> date_match = LS_DATE_RE().find(line);
  if (!date_match.has_value()) {
    return std::nullopt;
  }
  std::string name(line.substr(date_match->end()));
  std::string_view before_date = line.substr(0, date_match->start());
  std::vector<std::string_view> before_parts = rtk::str::split_whitespace(before_date);
  if (before_parts.size() < 4) {
    return std::nullopt;
  }

  std::string perms(before_parts[0]);
  std::vector<char32_t> perm_chars = rtk::str::chars(perms);
  if (perm_chars.empty()) {
    return std::nullopt;
  }
  char file_type = static_cast<char>(perm_chars[0]);

  // Size is the rightmost parseable number before the date.
  // nlinks is also numeric but appears earlier; scanning from the end
  // guarantees we hit the size field first.
  uint64_t size = 0;
  for (auto it = before_parts.rbegin(); it != before_parts.rend(); ++it) {
    std::optional<uint64_t> parsed = rtk::str::parse<uint64_t>(*it);
    if (parsed.has_value()) {
      size = *parsed;
      break;
    }
  }

  return std::make_tuple(file_type, perms, size, name);
}

bool is_dotdir(std::string_view line) {
  std::string_view trimmed = rtk::str::trim(line);
  return rtk::str::ends_with(trimmed, ".") || rtk::str::ends_with(trimmed, "..");
}

std::optional<std::string> perms_to_octal(std::string_view perms) {
  if (perms.size() < 10) {
    return std::nullopt;
  }
  for (unsigned char c : perms) {
    if (c >= 0x80) {
      return std::nullopt;
    }
  }
  const char* b = perms.data();

  auto perm_value = [](bool read, bool write, bool exec) -> uint32_t {
    return ((read ? 1u : 0u) << 2) | ((write ? 1u : 0u) << 1) | (exec ? 1u : 0u);
  };

  bool owner_x = b[3] == 'x' || b[3] == 's';
  bool group_x = b[6] == 'x' || b[6] == 's';
  bool other_x = b[9] == 'x' || b[9] == 't';

  uint32_t owner = perm_value(b[1] == 'r', b[2] == 'w', owner_x);
  uint32_t group = perm_value(b[4] == 'r', b[5] == 'w', group_x);
  uint32_t other = perm_value(b[7] == 'r', b[8] == 'w', other_x);

  bool setuid = b[3] == 's' || b[3] == 'S';
  bool setgid = b[6] == 's' || b[6] == 'S';
  bool sticky = b[9] == 't' || b[9] == 'T';
  uint32_t special = perm_value(setuid, setgid, sticky);

  if (special > 0) {
    return fmt::format("{}{}{}{}", special, owner, group, other);
  } else {
    return fmt::format("{}{}{}", owner, group, other);
  }
}

CompactLs compact_ls(std::string_view raw, bool show_all, bool show_long) {
  std::vector<std::pair<std::string, std::optional<std::string>>> dirs;  // (name, octal_perms)
  std::vector<std::tuple<std::string, std::string, std::optional<std::string>>>
      files;  // (name, size, octal_perms)
  size_t lines_seen = 0;
  size_t parsed_count = 0;
  size_t dotdirs = 0;
  std::vector<std::string> filtered;

  for (std::string_view line : rtk::str::lines(raw)) {
    if (rtk::str::starts_with(line, "total ") || line.empty()) {
      continue;
    }
    lines_seen += 1;

    std::optional<std::tuple<char, std::string, uint64_t, std::string>> parsed =
        parse_ls_line(line);
    if (!parsed.has_value()) {
      if (is_dotdir(line)) {
        dotdirs += 1;
      } else {
        filtered.push_back(std::string(rtk::str::trim(line)));
      }
      continue;
    }
    parsed_count += 1;

    char file_type = std::get<0>(*parsed);
    const std::string& perms = std::get<1>(*parsed);
    uint64_t size = std::get<2>(*parsed);
    const std::string& name = std::get<3>(*parsed);

    // Filter noise dirs unless dotfiles were requested; every entry the
    // child printed and RTK drops is recorded so the hint can recover it.
    if (!show_all) {
      bool is_noise = false;
      for (std::string_view noise : NOISE_DIRS) {
        if (name == noise) {
          is_noise = true;
          break;
        }
      }
      if (is_noise) {
        filtered.push_back(fmt::format("{}/", name));
        continue;
      }
    }

    // Only parse perms when the user actually wants the long listing —
    // skip the work otherwise.
    std::optional<std::string> octal =
        show_long ? perms_to_octal(perms) : std::optional<std::string>();

    if (file_type == 'd') {
      dirs.emplace_back(name, octal);
    } else {
      // Regular files, symlinks, character/block devices, pipes, sockets
      files.emplace_back(name, human_size(size), octal);
    }
  }

  if (dirs.empty() && files.empty()) {
    if (lines_seen > 0 && parsed_count == 0) {
      if (dotdirs == lines_seen) {
        // Only . and .. entries (empty directory)
        return CompactLs{"(empty)\n", 0, {}, {}};
      }
      // Real content that couldn't be parsed (e.g., non-English locale)
      return CompactLs{"", 0, {}, {}};
    }
    // Everything parsed was filtered out (e.g., only noise dirs) —
    // keep filtered so the caller can still emit a recovery hint.
    return CompactLs{"(empty)\n", parsed_count, {}, filtered};
  }

  // Dirs first, then files — one compact line each
  std::vector<std::string> all_lines;
  all_lines.reserve(dirs.size() + files.size());
  for (const auto& [name, octal] : dirs) {
    if (octal.has_value()) {
      all_lines.push_back(fmt::format("{}  {}/", *octal, name));
    } else {
      all_lines.push_back(fmt::format("{}/", name));
    }
  }
  for (const auto& [name, size, octal] : files) {
    if (!show_long) {
      all_lines.push_back(name);
    } else if (octal.has_value()) {
      all_lines.push_back(fmt::format("{}  {}  {}", *octal, name, size));
    } else {
      all_lines.push_back(fmt::format("{}  {}", name, size));
    }
  }

  // Cap the displayed listing; the rest is recoverable via the tee hint.
  std::vector<std::string> truncated;
  if (all_lines.size() > rtk::core::truncate::CAP_INVENTORY) {
    truncated.assign(all_lines.begin() + rtk::core::truncate::CAP_INVENTORY, all_lines.end());
    all_lines.resize(rtk::core::truncate::CAP_INVENTORY);
  }

  std::string entries;
  for (const auto& line : all_lines) {
    entries += line;
    entries.push_back('\n');
  }

  return CompactLs{entries, parsed_count, truncated, filtered};
}

}  // namespace detail

}  // namespace rtk::cmds::system::ls
