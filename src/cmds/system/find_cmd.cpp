//! Filters find results by grouping files by directory.

#include "cmds/system/find_cmd.hpp"

#include "cmds/system/find_walk.hpp"
#include "compat/fs.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <algorithm>

namespace rtk::cmds::system::find_cmd {

using detail::Dispatch;
using detail::FindArgs;

rtk::Result<int32_t> run_from_args(const std::vector<std::string>& args, uint8_t verbose) {
  // dispatch() would read a lone `--help` as find's legacy name pattern (#4198).
  if (rtk::core::runner::requests_help_args("find", args)) {
    return detail::run_verbatim(args, verbose);
  }
  Dispatch dispatched = RTK_TRY(detail::dispatch(args));
  if (const Dispatch::Native* native = std::get_if<Dispatch::Native>(&dispatched.value)) {
    return run(native->label, native->parsed.pattern, native->parsed.path,
               native->parsed.max_results, native->parsed.max_explicit,
               native->parsed.max_depth, native->parsed.file_type,
               native->parsed.case_insensitive, verbose);
  }
  if (const Dispatch::Compress* compress = std::get_if<Dispatch::Compress>(&dispatched.value)) {
    return detail::run_compress(compress->options, compress->paths, compress->expr, compress->max,
                                compress->file_type.has_value() ? &*compress->file_type : nullptr,
                                compress->label, verbose);
  }
  const Dispatch::Verbatim& verbatim = std::get<Dispatch::Verbatim>(dispatched.value);
  return detail::run_verbatim(verbatim.args, verbose);
}

rtk::Result<int32_t> run(std::string_view label, std::string_view pattern, std::string_view path,
                         size_t max_results, bool max_explicit, std::optional<size_t> max_depth,
                         std::string_view file_type, bool case_insensitive, uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  // Treat "." as match-all
  std::string_view effective_pattern = pattern == "." ? std::string_view("*") : pattern;

  if (verbose > 0) {
    rtk::io::eprintln("find: {} in {}", effective_pattern, path);
  }

  bool want_dirs = file_type == "d";

  if (!rtk::Path(path).exists()) {
    rtk::io::eprintln("find: '{}': No such file or directory", path);
    return 1;
  }

  std::pair<std::vector<std::string>, std::vector<std::string>> walked = detail::native_walk(
      path, effective_pattern, max_depth, want_dirs, case_insensitive, true);
  std::vector<std::string>& files = walked.first;
  std::vector<std::string>& filtered = walked.second;

  std::string raw_output;
  {
    std::vector<std::string> sorted = files;
    std::sort(sorted.begin(), sorted.end());
    raw_output = rtk::str::join(sorted, "\n");
  }
  detail::render(std::move(files), max_results, max_explicit, filtered, label, raw_output,
                 timer);

  return 0;
}

namespace detail {

FindArgs FindArgs::default_() {
  FindArgs args;
  args.pattern = "*";
  args.path = ".";
  args.max_results = rtk::core::truncate::CAP_INVENTORY;
  args.max_explicit = false;
  args.max_depth = std::nullopt;
  args.file_type = "f";
  args.case_insensitive = false;
  return args;
}

/// Match a filename against a glob pattern (supports `*` and `?`).
bool glob_match(std::string_view pattern, std::string_view name) {
  return glob_match_inner(pattern, name);
}

bool glob_match_inner(std::string_view pat, std::string_view name) {
  std::optional<char> p = pat.empty() ? std::nullopt : std::optional<char>(pat[0]);
  std::optional<char> n = name.empty() ? std::nullopt : std::optional<char>(name[0]);
  if (!p.has_value() && !n.has_value()) return true;
  if (p.has_value() && *p == '*') {
    // '*' matches zero or more characters
    return glob_match_inner(pat.substr(1), name) ||
           (!name.empty() && glob_match_inner(pat, name.substr(1)));
  }
  if (p.has_value() && *p == '?' && n.has_value()) {
    return glob_match_inner(pat.substr(1), name.substr(1));
  }
  if (p.has_value() && n.has_value() && *p == *n) {
    return glob_match_inner(pat.substr(1), name.substr(1));
  }
  return false;
}

bool is_expression_token(std::string_view token) {
  return rtk::str::starts_with(token, "-") || token == "!" || token == "(" || token == ")";
}

bool has_glob_meta(std::string_view token) {
  return rtk::str::contains(token, "*") || rtk::str::contains(token, "?");
}

/// `cfg!(windows)` is false on every platform this build supports, so the second half of the
/// Rust `||` is the constant false it is there.
bool looks_like_path(std::string_view token) { return rtk::str::contains(token, "/"); }

/// Leading find options: `-H`, `-L`, `-P`, `-D debugopts`, `-Olevel`.
size_t leading_options_len(const std::vector<std::string>& args) {
  size_t i = 0;
  while (i < args.size()) {
    std::string_view arg = args[i];
    if (arg == "-H" || arg == "-L" || arg == "-P") {
      i += 1;
    } else if (arg == "-D" && i + 1 < args.size()) {
      i += 2;
    } else if (arg.size() > 2 &&
               (rtk::str::starts_with(arg, "-D") || rtk::str::starts_with(arg, "-O"))) {
      i += 1;
    } else {
      break;
    }
  }
  return std::min(i, args.size());
}

std::optional<FindArgs> parse_subset(const std::vector<std::string>& paths,
                                     const std::vector<std::string>& expr) {
  if (paths.size() > 1) {
    return std::nullopt;
  }
  FindArgs parsed = FindArgs::default_();
  if (!paths.empty()) {
    parsed.path = paths[0];
  }
  bool seen_name = false;
  bool seen_type = false;
  bool seen_depth = false;
  bool seen_max = false;
  size_t i = 0;
  while (i < expr.size()) {
    if (i + 1 >= expr.size()) return std::nullopt;
    const std::string& value = expr[i + 1];
    const std::string& token = expr[i];
    if ((token == "-name" || token == "-iname") && !seen_name &&
        !rtk::str::contains(value, "[")) {
      parsed.pattern = value;
      parsed.case_insensitive = token == "-iname";
      seen_name = true;
    } else if ((token == "-type" || token == "-t" || token == "--file-type") && !seen_type &&
               (value == "f" || value == "d")) {
      parsed.file_type = value;
      seen_type = true;
    } else if (token == "-maxdepth" && !seen_depth) {
      std::optional<size_t> depth = rtk::str::parse<size_t>(value);
      if (!depth.has_value()) return std::nullopt;
      parsed.max_depth = depth;
      seen_depth = true;
    } else if ((token == "-m" || token == "--max") && !seen_max) {
      std::optional<size_t> max = rtk::str::parse<size_t>(value);
      if (!max.has_value()) return std::nullopt;
      parsed.max_results = *max;
      parsed.max_explicit = true;
      seen_max = true;
    } else {
      return std::nullopt;
    }
    i += 2;
  }
  return parsed;
}

rtk::Result<Dispatch> dispatch(const std::vector<std::string>& original) {
  TrailingRtkFlags peeled = peel_trailing_rtk_flags(original);
  const std::vector<std::string>& args_peeled = peeled.rest;
  std::optional<size_t> max = peeled.max;
  std::optional<std::string> file_type = peeled.file_type;
  bool legacy =
      !args_peeled.empty() && !is_expression_token(args_peeled[0]) &&
      !looks_like_path(args_peeled[0]) &&
      (has_glob_meta(args_peeled[0]) || !rtk::Path(args_peeled[0]).is_dir());
  std::vector<std::string> args =
      legacy ? legacy_to_find_syntax(args_peeled) : args_peeled;

  size_t options_len = leading_options_len(args);
  std::vector<std::string> options(args.begin(), args.begin() + options_len);
  std::vector<std::string> rest(args.begin() + options_len, args.end());
  size_t split = rest.size();
  for (size_t index = 0; index < rest.size(); index++) {
    if (is_expression_token(rest[index])) {
      split = index;
      break;
    }
  }
  std::vector<std::string> paths(rest.begin(), rest.begin() + split);
  std::vector<std::string> expr(rest.begin() + split, rest.end());

  bool has_verbatim_action = false;
  for (const auto& t : expr) {
    for (std::string_view action : VERBATIM_ACTIONS) {
      if (t == action) {
        has_verbatim_action = true;
        break;
      }
    }
    if (has_verbatim_action) break;
  }
  if (has_verbatim_action) {
    std::vector<std::string> verbatim =
        legacy ? legacy_to_find_syntax(original) : original;
    return Dispatch{Dispatch::Verbatim{std::move(verbatim)}};
  }
  if (options.empty()) {
    std::optional<FindArgs> parsed = parse_subset(paths, expr);
    if (parsed.has_value()) {
      bool repeated_max = max.has_value() && parsed->max_explicit;
      bool repeated_type = file_type.has_value() && parsed->file_type != FindArgs::default_().file_type;
      if (!repeated_max && !repeated_type) {
        if (max.has_value()) {
          parsed->max_results = *max;
          parsed->max_explicit = true;
        }
        if (file_type.has_value()) {
          parsed->file_type = *file_type;
        }
        return Dispatch{Dispatch::Native{*parsed, find_label(original)}};
      }
    }
  }
  return Dispatch{Dispatch::Compress{std::move(options), std::move(paths), std::move(expr), max,
                                     std::move(file_type), find_label(original)}};
}

std::vector<std::string> legacy_to_find_syntax(const std::vector<std::string>& args) {
  std::vector<std::string> rebuilt;
  rebuilt.reserve(args.size() + 1);
  std::vector<std::string> rest(args.begin() + 1, args.end());
  if (!rest.empty() && !is_expression_token(rest[0])) {
    rebuilt.push_back(rest[0]);
    rest.erase(rest.begin());
  }
  rebuilt.push_back("-name");
  rebuilt.push_back(args[0]);
  for (const auto& arg : rest) rebuilt.push_back(arg);
  return rebuilt;
}

TrailingRtkFlags peel_trailing_rtk_flags(const std::vector<std::string>& args) {
  size_t end = args.size();
  std::optional<size_t> max;
  std::optional<std::string> file_type;
  while (end >= 2) {
    std::string_view flag = args[end - 2];
    const std::string& value = args[end - 1];
    if ((flag == "-m" || flag == "--max") && !max.has_value()) {
      std::optional<size_t> parsed = rtk::str::parse<size_t>(value);
      if (!parsed.has_value()) break;
      max = parsed;
    } else if ((flag == "-t" || flag == "--file-type") && !file_type.has_value() &&
               (value == "f" || value == "d")) {
      file_type = value;
    } else {
      break;
    }
    end -= 2;
  }
  return TrailingRtkFlags{std::vector<std::string>(args.begin(), args.begin() + end), max,
                          file_type};
}

rtk::Result<int32_t> run_verbatim(const std::vector<std::string>& args, uint8_t verbose) {
  return rtk::core::runner::run_passthrough("find", args, verbose);
}

/// The tracked command for a find run: the arguments exactly as they were passed to
/// `rtk find`, quoted, with one blank between words.
std::string find_label(const std::vector<std::string>& args) {
  return rtk::core::shell::with_args("find", rtk::core::shell::display_args(args));
}

rtk::Result<int32_t> run_compress(const std::vector<std::string>& options,
                                  const std::vector<std::string>& paths,
                                  const std::vector<std::string>& expr,
                                  std::optional<size_t> max, const std::string* file_type,
                                  std::string_view track_cmd, uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  if (verbose > 0) {
    rtk::io::eprintln("find: results from find, compressed by rtk");
  }
  size_t max_results = max.value_or(rtk::core::truncate::CAP_INVENTORY);
  bool max_explicit = max.has_value();
  rtk::Command cmd = rtk::core::utils::resolved_command("find");
  rtk::core::utils::child_args(cmd, options);
  rtk::core::utils::child_args(cmd, paths);
  if (!expr.empty()) {
    rtk::core::utils::child_arg(cmd, "(");
    rtk::core::utils::child_args(cmd, expr);
    rtk::core::utils::child_arg(cmd, ")");
  }
  if (file_type != nullptr) {
    rtk::core::utils::child_arg(cmd, "-type");
    rtk::core::utils::child_arg(cmd, *file_type);
  }
  rtk::core::utils::child_arg(cmd, "-print0");
  cmd.stdin(rtk::Stdio::inherit());
  rtk::Result<rtk::Output> output =
      cmd.output().context("Failed to execute find");
  if (output.is_err()) {
    return rtk::Err(output.error());
  }
  int32_t exit_code =
      rtk::core::utils::exit_code_from_output(output.value(), "find");
  {
    RTK_TRY_VOID(rtk::io::stderr_write_all(output.value().stderr_));
    RTK_TRY_VOID(rtk::io::stderr_flush());
  }
  std::vector<std::string_view> entries;
  {
    std::string_view stdout_view = output.value().stdout_;
    size_t start = 0;
    while (true) {
      std::optional<size_t> nul = rtk::str::find(stdout_view.substr(start), std::string_view("\0", 1));
      if (!nul.has_value()) {
        std::string_view tail = stdout_view.substr(start);
        if (!tail.empty()) entries.push_back(tail);
        break;
      }
      std::string_view piece = stdout_view.substr(start, *nul);
      if (!piece.empty()) entries.push_back(piece);
      start += *nul + 1;
    }
  }
  bool any_invalid = false;
  for (const auto& e : entries) {
    if (!rtk::str::is_valid_utf8(e)) {
      any_invalid = true;
      break;
    }
  }
  if (any_invalid) {
    std::string raw;
    for (const auto& e : entries) {
      raw += e;
      raw.push_back('\n');
    }
    RTK_TRY_VOID(rtk::io::stdout_write_all(raw));
    RTK_TRY_VOID(rtk::io::stdout_flush());
    timer.track_passthrough(track_cmd, rtk::core::tracking::passthrough_label(track_cmd));
  } else {
    std::vector<std::string> files;
    for (const auto& e : entries) {
      std::string s = rtk::str::from_utf8_lossy(e);
      std::optional<std::string_view> rest = rtk::str::strip_prefix(s, "./");
      if (rest.has_value() && !rest->empty()) {
        files.push_back(std::string(*rest));
      } else {
        files.push_back(s);
      }
    }
    std::string raw_output = rtk::str::join(files, "\n");
    render(std::move(files), max_results, max_explicit, {}, track_cmd, raw_output, timer);
  }
  return exit_code;
}

/// `group_by_dir` plus the sorted directory list it is read through, since `HashMap` has no
/// iteration order Rust could rely on: every reader below sorts the keys. Returns
/// `(dirs, names_per_dir)`, both indexed alike and in first-seen order before the caller's
/// sort.
std::pair<std::vector<std::string>, std::vector<std::vector<std::string>>> group_by_dir(
    const std::vector<std::string>& files) {
  std::vector<std::string> dirs;
  std::vector<std::vector<std::string>> names;
  std::unordered_map<std::string, size_t> index_of;
  for (const auto& file : files) {
    rtk::Path p(file);
    std::string dir = p.parent().has_value() ? p.parent()->to_string_lossy() : ".";
    if (dir.empty()) dir = ".";
    std::string filename = p.file_name().has_value() ? *p.file_name() : file;
    auto found = index_of.find(dir);
    if (found == index_of.end()) {
      index_of.emplace(dir, dirs.size());
      dirs.push_back(dir);
      names.push_back({filename});
    } else {
      names[found->second].push_back(filename);
    }
  }
  return {dirs, names};
}

std::vector<std::string> group_by_dir_keys(const std::vector<std::string>& files) {
  std::vector<std::string> dirs = group_by_dir(files).first;
  std::sort(dirs.begin(), dirs.end());
  return dirs;
}

std::vector<std::string> display_ordered(const std::vector<std::string>& files) {
  auto [dirs, names] = group_by_dir(files);
  // Sort the directory list together with the names it indexes, since Rust sorts only the
  // keys and looks each up again.
  std::vector<size_t> order(dirs.size());
  for (size_t i = 0; i < order.size(); i++) order[i] = i;
  std::sort(order.begin(), order.end(),
            [&](size_t a, size_t b) { return dirs[a] < dirs[b]; });
  std::vector<std::string> ordered;
  ordered.reserve(files.size());
  for (size_t index : order) {
    const std::string& dir = dirs[index];
    for (const auto& filename : names[index]) {
      if (dir == ".") {
        ordered.push_back(filename);
      } else {
        ordered.push_back(fmt::format("{}/{}", dir, filename));
      }
    }
  }
  return ordered;
}

std::string build_capped_listing(const std::vector<std::string>& files, size_t max_results) {
  std::vector<std::string_view> taken;
  for (size_t i = 0; i < files.size() && i < max_results; i++) taken.push_back(files[i]);
  std::string listing = rtk::str::join(taken, "\n");
  if (files.size() > max_results) {
    listing += fmt::format("\n+{} more", files.size() - max_results);
  }
  listing.push_back('\n');
  return listing;
}

std::pair<std::vector<std::string>, std::vector<std::string>> native_walk(
    std::string_view path, std::string_view pattern, std::optional<size_t> max_depth,
    bool want_dirs, bool case_insensitive, bool ambient_ignores) {
  // When the pattern targets dotfiles (e.g. -name ".claude.json"), we must walk hidden
  // entries; otherwise skip them to keep results tidy (#1101).
  bool search_hidden = rtk::str::starts_with(pattern, ".");

  walk::WalkBuilderOptions options;
  options.hidden = !search_hidden;  // skip hidden files/dirs unless pattern targets dotfiles
  options.git_ignore = true;        // respect .gitignore
  // Rules from outside the tree walked: the global gitignore, and ignore
  // files in the directories above it. A test turns them off, so the
  // developer's own do not decide what it finds.
  options.git_global = ambient_ignores;
  options.parents = ambient_ignores;
  options.git_exclude = true;
  options.max_depth = max_depth;

  std::vector<std::string> files;
  std::vector<rtk::PathBuf> visited;
  std::vector<std::pair<rtk::PathBuf, size_t>> visited_dirs;
  bool disclose = true;
  for (const walk::WalkEntry& entry : walk::walk(rtk::Path(path), options)) {
    if (disclose) {
      if (visited.size() >= DISCLOSURE_ENTRY_CAP) {
        disclose = false;
        visited.clear();
        visited_dirs.clear();
      } else {
        visited.push_back(entry.path);
        bool is_dir;
        if (entry.depth == 0) {
          rtk::Result<rtk::fs::Metadata> metadata = rtk::fs::metadata(entry.path);
          is_dir = metadata.is_ok() && metadata.value().is_dir();
        } else {
          is_dir = entry.is_dir;
        }
        if (is_dir) {
          visited_dirs.emplace_back(entry.path, entry.depth);
        }
      }
    }
    // `entry_display`
    bool is_dir = entry.is_dir;
    if (want_dirs != is_dir) continue;
    std::optional<std::string_view> name = walk::file_name(entry.path.as_str());
    if (!name.has_value()) continue;
    std::string name_lossy = rtk::str::from_utf8_lossy(*name);
    if (!name_matches(pattern, name_lossy, case_insensitive)) continue;
    std::string display = relative_display(entry.path, path);
    if (!display.empty()) {
      files.push_back(display);
    } else if (!is_dir) {
      files.push_back(std::string(path));
    }
  }

  std::vector<std::string> filtered;
  if (disclose) {
    filtered = disclose_filtered(path, pattern, max_depth, want_dirs, case_insensitive,
                                 visited_dirs, visited);
  }
  return {files, filtered};
}

bool name_matches(std::string_view pattern, std::string_view name, bool case_insensitive) {
  if (case_insensitive) {
    return glob_match(rtk::str::to_lowercase(pattern), rtk::str::to_lowercase(name));
  }
  return glob_match(pattern, name);
}

std::string relative_display(const rtk::Path& entry_path, std::string_view root) {
  std::optional<rtk::Path> stripped = entry_path.strip_prefix(rtk::Path(root));
  return (stripped.has_value() ? *stripped : entry_path).to_string_lossy();
}

std::vector<std::string> disclose_filtered(
    std::string_view root, std::string_view pattern, std::optional<size_t> max_depth,
    bool want_dirs, bool case_insensitive,
    const std::vector<std::pair<rtk::PathBuf, size_t>>& visited_dirs,
    const std::vector<rtk::PathBuf>& visited) {
  std::vector<std::string> out;
  for (const auto& [dir, depth] : visited_dirs) {
    if (max_depth.has_value() && depth >= *max_depth) {
      continue;
    }
    rtk::Result<std::vector<rtk::fs::DirEntry>> children = rtk::fs::read_dir(dir);
    if (children.is_err()) {
      continue;
    }
    for (const auto& child : children.value()) {
      const rtk::PathBuf& child_path = child.path;
      if (std::find(visited.begin(), visited.end(), child_path) != visited.end()) {
        continue;
      }
      std::string name = child.file_name;
      bool is_dir = child.kind == rtk::fs::FileKind::Dir;
      std::string display = relative_display(child_path, root);
      if (is_dir) {
        if (name == UNREPORTED_DIR) {
          continue;
        }
        out.push_back(fmt::format("{}/", display));
      } else if (!want_dirs && name_matches(pattern, name, case_insensitive)) {
        out.push_back(display);
      }
      if (out.size() >= FILTERED_CAP) {
        std::sort(out.begin(), out.end());
        return out;
      }
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::optional<std::string> filtered_hint(const std::vector<std::string>& filtered) {
  if (filtered.empty()) {
    return std::nullopt;
  }
  std::string count = filtered.size() >= FILTERED_CAP
                          ? fmt::format("{}+", FILTERED_CAP)
                          : std::to_string(filtered.size());
  std::string note = fmt::format("... ({} filtered)", count);
  std::vector<std::string> sorted = filtered;
  std::sort(sorted.begin(), sorted.end());
  std::string listing = fmt::format("{}\n", rtk::str::join(sorted, "\n"));
  std::optional<std::string> tee_hint =
      rtk::core::tee::force_tee_tail_hint(listing, "find-hidden", 1);
  if (tee_hint.has_value()) {
    return fmt::format("{}\n{}", note, *tee_hint);
  }
  return note;
}

std::string render(std::vector<std::string> files, size_t max_results, bool max_explicit,
                   const std::vector<std::string>& filtered, std::string_view track_cmd,
                   std::string_view raw_output,
                   const rtk::core::tracking::TimedExecution& timer) {
  std::sort(files.begin(), files.end());
  std::optional<std::string> note = filtered_hint(filtered);
  std::string rtk_cmd = fmt::format("rtk {}", track_cmd);

  if (files.empty()) {
    std::string shown;
    if (note.has_value()) {
      shown = rtk::core::runner::emit_guarded(*note, std::nullopt, *note);
    }
    timer.track(track_cmd, rtk_cmd, raw_output, shown);
    return shown;
  }

  std::vector<std::string> ordered = display_ordered(files);

  auto [dirs, names] = group_by_dir(files);
  {
    std::vector<size_t> order(dirs.size());
    for (size_t i = 0; i < order.size(); i++) order[i] = i;
    std::sort(order.begin(), order.end(),
              [&](size_t a, size_t b) { return dirs[a] < dirs[b]; });
    std::vector<std::string> sorted_dirs;
    std::vector<std::vector<std::string>> sorted_names;
    sorted_dirs.reserve(dirs.size());
    sorted_names.reserve(dirs.size());
    for (size_t index : order) {
      sorted_dirs.push_back(dirs[index]);
      sorted_names.push_back(names[index]);
    }
    dirs = std::move(sorted_dirs);
    names = std::move(sorted_names);
  }
  size_t dirs_count = dirs.size();
  size_t total_files = files.size();

  std::string body;
  body += fmt::format("{}F {}D:\n", total_files, dirs_count);
  body.push_back('\n');

  // Display with proper --max limiting (count individual files)
  size_t displayed = 0;
  for (size_t index = 0; index < dirs.size(); index++) {
    if (displayed >= max_results) {
      break;
    }

    const std::string& dir = dirs[index];
    const std::vector<std::string>& files_in_dir = names[index];
    std::string dir_display;
    if (rtk::str::char_count(dir) > 50) {
      std::vector<char32_t> chars = rtk::str::chars(dir);
      std::vector<char32_t> tail(chars.end() - 47, chars.end());
      std::string tail_str;
      for (char32_t c : tail) tail_str += rtk::str::from_char(c);
      dir_display = fmt::format("...{}", tail_str);
    } else {
      dir_display = dir;
    }

    size_t remaining_budget = max_results - displayed;
    if (files_in_dir.size() <= remaining_budget) {
      body += fmt::format("{}/ {}\n", dir_display, rtk::str::join(files_in_dir, " "));
      displayed += files_in_dir.size();
    } else {
      // Partial display: show only what fits in budget
      std::vector<std::string_view> partial;
      for (size_t i = 0; i < files_in_dir.size() && i < remaining_budget; i++) {
        partial.push_back(files_in_dir[i]);
      }
      body += fmt::format("{}/ {}\n", dir_display, rtk::str::join(partial, " "));
      displayed += partial.size();
      break;
    }
  }

  if (displayed < total_files) {
    body += fmt::format("+{} more\n", total_files - displayed);
  }

  // Extension summary
  std::vector<std::pair<std::string, size_t>> by_ext;
  for (const auto& file : files) {
    rtk::Path p(file);
    std::string ext = p.extension().has_value() ? *p.extension() : "none";
    auto found = std::find_if(by_ext.begin(), by_ext.end(),
                              [&](const auto& pair) { return pair.first == ext; });
    if (found == by_ext.end()) {
      by_ext.emplace_back(ext, 1);
    } else {
      found->second += 1;
    }
  }

  if (by_ext.size() > 1) {
    body.push_back('\n');
    // `sort_by(|a, b| b.1.cmp(a.1))`: descending by count, ties in the map's order (Rust's
    // HashMap order is not reproducible, and the Rust code's own `sort_by` is stable over it;
    // see the report).
    std::stable_sort(by_ext.begin(), by_ext.end(),
                     [](const auto& a, const auto& b) { return b.second < a.second; });
    std::vector<std::string> ext_str;
    for (size_t i = 0; i < by_ext.size() && i < 5; i++) {
      ext_str.push_back(fmt::format(".{}({})", by_ext[i].first, by_ext[i].second));
    }
    std::string ext_line = fmt::format("ext: {}", rtk::str::join(ext_str, " "));
    body += fmt::format("{}\n", ext_line);
  }

  if (note.has_value()) {
    body += fmt::format("{}\n", *note);
  }

  std::optional<std::string> hint;
  if (displayed < total_files && !max_explicit) {
    hint = rtk::core::tee::force_tee_tail_hint(rtk::str::join(ordered, "\n"), "find",
                                               displayed + 1);
  }
  std::string listing(rtk::str::trim_end_matches(build_capped_listing(ordered, max_results), "\n"));
  std::string baseline = hint.has_value()
                             ? rtk::core::runner::with_hint(listing, *hint)
                             : std::string(listing);
  if (note.has_value()) {
    baseline.push_back('\n');
    baseline += *note;
  }
  std::string shown = rtk::core::runner::emit_guarded(
      rtk::str::trim_end_matches(body, "\n"), hint ? std::optional<std::string_view>(*hint) : std::nullopt,
      baseline);
  timer.track(track_cmd, rtk_cmd, raw_output, shown);
  return shown;
}

}  // namespace detail

}  // namespace rtk::cmds::system::find_cmd
