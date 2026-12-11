// Parses the conservative subset of quoted shell -c wrappers that RTK can rewrite.
//
// Translated from src/discover/shell_wrapper.rs.
#include "discover/shell_wrapper.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/str.hpp"

namespace rtk::discover::shell_wrapper {

namespace {

using lexer::ShellDialect;
using rtk::str::sv;

/// The shells whose `-c` script RTK will look inside, and the grammar each one
/// evaluates that script with.
///
/// `fish` is here because the wrapper *names* the shell: the script's dialect
/// is known, so [`ShellDialect::Fish`] rules can be applied to it alone, and
/// fish's own syntax (`(cmd)` substitution, `and`/`or`/`end` control flow)
/// defers instead of being rewritten under bash assumptions. `zsh` is named
/// for one shape: `&|` and `&!` are single operators there, and a rewrite that
/// re-emits either spaced changes what the script runs.
const std::pair<sv, ShellDialect> SUPPORTED_SHELLS[] = {
    {"sh", ShellDialect::Posix},
    {"bash", ShellDialect::Posix},
    {"zsh", ShellDialect::Zsh},
    {"fish", ShellDialect::Fish},
};

bool is_horizontal_space(uint8_t byte) { return byte == ' ' || byte == '\t'; }

size_t skip_horizontal_space(sv bytes, size_t position) {
  while (position < bytes.size() && is_horizontal_space(static_cast<uint8_t>(bytes[position]))) {
    position += 1;
  }
  return position;
}

std::optional<size_t> find_script_end(sv bytes, size_t start, uint8_t quote) {
  std::optional<sv> rest = rtk::str::get(bytes, start);
  if (!rest.has_value()) {
    return std::nullopt;
  }
  size_t offset = 0;
  for (char ch : *rest) {
    uint8_t byte = static_cast<uint8_t>(ch);
    if (byte == quote) {
      return start + offset;
    }
    if (byte == '\0' || byte == '\n' || byte == '\r') {
      return std::nullopt;
    }
    if (quote == '"' && (byte == '$' || byte == '\x60' || byte == '\\')) {
      return std::nullopt;
    }
    offset += 1;
  }
  return std::nullopt;
}

std::optional<std::pair<size_t, ShellDialect>> supported_shell(sv command);

}  // namespace

std::optional<std::string_view> ShellWrapper::script(std::string_view command) const {
  return rtk::str::get(command, script_start, script_end);
}

std::optional<std::string> ShellWrapper::replace_script(std::string_view command,
                                                         std::string_view rewritten) const {
  std::optional<sv> prefix = rtk::str::get(command, 0, script_start);
  if (!prefix.has_value()) return std::nullopt;
  std::optional<sv> suffix = rtk::str::get(command, script_end);
  if (!suffix.has_value()) return std::nullopt;
  std::string result;
  result.reserve(prefix->size() + rewritten.size() + suffix->size());
  result.append(*prefix);
  result.append(rewritten);
  result.append(*suffix);
  return result;
}

namespace {

std::optional<std::pair<size_t, ShellDialect>> supported_shell(sv command) {
  std::optional<size_t> shell_end;
  for (size_t i = 0; i < command.size(); ++i) {
    if (is_horizontal_space(static_cast<uint8_t>(command[i]))) {
      shell_end = i;
      break;
    }
  }
  if (!shell_end.has_value()) {
    return std::nullopt;
  }
  std::optional<sv> shell = rtk::str::get(command, 0, *shell_end);
  if (!shell.has_value()) {
    return std::nullopt;
  }
  // `shell.rsplit(['/', '\\']).next()?`: the text after the last either separator.
  size_t start = 0;
  for (size_t i = 0; i < shell->size(); ++i) {
    if ((*shell)[i] == '/' || (*shell)[i] == '\\') {
      start = i + 1;
    }
  }
  sv basename = shell->substr(start);
  for (const auto& [name, dialect] : SUPPORTED_SHELLS) {
    if (name == basename) {
      return std::make_pair(*shell_end, dialect);
    }
  }
  return std::nullopt;
}

}  // namespace

/// Recognize a quoted shell -c script without decoding or re-quoting it.
///
/// Double-quoted scripts are accepted only when the outer shell has no active
/// expansion or escape to evaluate. Unsupported forms return None, leaving the
/// original command untouched.
std::optional<ShellWrapper> parse_shell_wrapper(std::string_view command) {
  sv bytes = command;
  if (bytes.find('\0') != sv::npos) {
    return std::nullopt;
  }
  std::optional<std::pair<size_t, ShellDialect>> supported = supported_shell(bytes);
  if (!supported.has_value()) {
    return std::nullopt;
  }
  auto [shell_end, dialect] = *supported;

  size_t position = skip_horizontal_space(bytes, shell_end);
  std::optional<sv> maybe_c = rtk::str::get(bytes, position, position + 2);
  if (!maybe_c.has_value() || *maybe_c != "-c") {
    return std::nullopt;
  }
  position += 2;
  if (!(position < bytes.size() && is_horizontal_space(static_cast<uint8_t>(bytes[position])))) {
    return std::nullopt;
  }

  position = skip_horizontal_space(bytes, position);
  if (!(position < bytes.size())) {
    return std::nullopt;
  }
  uint8_t quote = static_cast<uint8_t>(bytes[position]);
  if (!(quote == '\'' || quote == '"')) {
    return std::nullopt;
  }

  size_t script_start = position + 1;
  std::optional<size_t> maybe_script_end = find_script_end(bytes, script_start, quote);
  if (!maybe_script_end.has_value()) {
    return std::nullopt;
  }
  size_t script_end = *maybe_script_end;
  if (script_start == script_end) {
    return std::nullopt;
  }

  size_t after_quote = script_end + 1;
  if (after_quote < bytes.size() &&
      !is_horizontal_space(static_cast<uint8_t>(bytes[after_quote]))) {
    return std::nullopt;
  }

  return ShellWrapper{script_start, script_end, dialect};
}

}  // namespace rtk::discover::shell_wrapper
