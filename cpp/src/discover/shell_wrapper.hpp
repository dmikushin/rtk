// Parses the conservative subset of quoted shell -c wrappers that RTK can rewrite.
#pragma once

#include "discover/lexer.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace rtk::discover::shell_wrapper {

// `const SUPPORTED_SHELLS: &[(&str, ShellDialect)]` is private in Rust and lives
// in shell_wrapper.cpp: it is read only by `supported_shell` in that file.

struct ShellWrapper {
  size_t script_start = 0;
  size_t script_end = 0;
  // The Rust field is `dialect` and its accessor `dialect()`; C++ cannot give a
  // data member and a member function one name, so the field keeps an
  // underscore and every call site still reads `wrapper.dialect()`.
  lexer::ShellDialect dialect_ = lexer::ShellDialect::Posix;

  std::optional<std::string_view> script(std::string_view command) const;

  std::optional<std::string> replace_script(std::string_view command,
                                            std::string_view rewritten) const;

  /// The grammar the named shell evaluates the script with.
  lexer::ShellDialect dialect() const { return dialect_; }

  bool operator==(const ShellWrapper&) const = default;
};

/// Recognize a quoted shell -c script without decoding or re-quoting it.
///
/// Double-quoted scripts are accepted only when the outer shell has no active
/// expansion or escape to evaluate. Unsupported forms return None, leaving the
/// original command untouched.
std::optional<ShellWrapper> parse_shell_wrapper(std::string_view command);

}  // namespace rtk::discover::shell_wrapper
