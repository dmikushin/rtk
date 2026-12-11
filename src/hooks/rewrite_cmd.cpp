// Translates a raw shell command into its RTK-optimized equivalent.

#include "hooks/rewrite_cmd.hpp"

#include "compat/io.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/config.hpp"
#include "core/retriever.hpp"
#include "core/tee_file.hpp"
#include "core/user_dirs.hpp"
#include "discover/lexer.hpp"
#include "discover/registry.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::hooks::rewrite_cmd {

namespace {

const std::vector<std::string_view> TEE_READERS = {
    "cat", "tail", "head", "less", "more", "bat", "grep", "rg", "sed", "awk",
};

std::string expand_home(std::string_view token) {
  if (auto rest = rtk::str::strip_prefix(token, "~/")) {
    if (auto home = rtk::core::user_dirs::home()) {
      return home->join(rtk::Path(*rest)).to_string_lossy();
    }
  }
  if (auto rest = rtk::str::strip_prefix(token, "$HOME/")) {
    if (auto home = rtk::core::user_dirs::home()) {
      return home->join(rtk::Path(*rest)).to_string_lossy();
    }
  }
  return std::string(token);
}

}  // namespace

namespace detail {

std::optional<std::pair<std::string, std::string>> tee_read_slug(std::string_view cmd,
                                                                 const rtk::Path& tee_dir) {
  std::vector<std::string_view> words = rtk::str::split_whitespace(cmd);
  if (words.empty()) return std::nullopt;
  std::string_view first = words[0];
  std::vector<std::string_view> first_parts = rtk::str::rsplit(first, '/');
  std::string_view reader = first_parts.empty() ? first : first_parts[0];
  bool is_reader = false;
  for (std::string_view r : TEE_READERS) {
    if (r == reader) is_reader = true;
  }
  if (!is_reader) {
    return std::nullopt;
  }
  for (std::string_view token : rtk::str::split_whitespace(cmd)) {
    std::string_view t = rtk::str::trim_matches_if(
        token, [](char32_t c) { return c == '"' || c == '\''; });
    if (!rtk::str::ends_with(t, ".log")) {
      continue;
    }
    std::string expanded = expand_home(t);
    rtk::Path path(expanded);
    if (!path.starts_with(tee_dir)) {
      continue;
    }
    std::optional<std::string> stem = path.file_stem();
    if (!stem) return std::nullopt;
    // `file_stem()?.to_str()?` — an OsStr that is not UTF-8 has no `to_str`.
    if (!rtk::str::is_valid_utf8(*stem)) return std::nullopt;
    if (auto parts = rtk::str::split_once(*stem, '_')) {
      std::string_view epoch = parts->first;
      std::string_view slug = parts->second;
      bool epoch_is_digits = true;
      for (char32_t c : rtk::str::chars(epoch)) {
        if (!rtk::str::is_ascii_digit(c)) epoch_is_digits = false;
      }
      if (!epoch.empty() && epoch_is_digits && !slug.empty()) {
        return std::make_pair(std::string(slug), expanded);
      }
    }
  }
  return std::nullopt;
}

}  // namespace detail

void track_tee_read(std::string_view cmd) {
  if (!rtk::str::contains(cmd, ".log")) {
    return;
  }
  std::optional<rtk::PathBuf> tee_dir = rtk::core::tee_file::resolved_tee_dir();
  if (!tee_dir) {
    return;
  }
  if (auto found = detail::tee_read_slug(cmd, *tee_dir)) {
    rtk::core::retriever::record_tee_recall(found->first, found->second);
  }
}

Result<Unit> run(std::string_view cmd) {
  track_tee_read(cmd);
  if (rtk::discover::lexer::contains_unattestable_construct(cmd)) {
    rtk::process_exit(1);
  }
  std::pair<std::vector<std::string>, std::vector<std::string>> params =
      rtk::core::config::hook_rewrite_params();
  const std::vector<std::string>& excluded = params.first;
  const std::vector<std::string>& transparent_prefixes = params.second;
  std::optional<std::string> rewritten =
      rtk::discover::registry::rewrite_command(cmd, excluded, transparent_prefixes);
  if (rewritten) {
    rtk::io::print("{}", *rewritten);
    (void)rtk::io::stdout_flush();
    return rtk::Ok();
  }
  rtk::process_exit(1);
}

}  // namespace rtk::hooks::rewrite_cmd
