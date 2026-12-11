// Translates a raw shell command into its RTK-optimized equivalent.
//
// `tee_read_slug` is private in Rust and this file's own test module calls it
// directly, so it is declared in `namespace detail`. `TEE_READERS` and
// `expand_home` are private too but only `tee_read_slug` uses them, and no test
// names them: they stay in rewrite_cmd.cpp.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace rtk::hooks::rewrite_cmd {

namespace detail {

// test-visible: private in Rust
std::optional<std::pair<std::string, std::string>> tee_read_slug(std::string_view cmd,
                                                                 const rtk::Path& tee_dir);

}  // namespace detail

/// pub(crate) fn track_tee_read
void track_tee_read(std::string_view cmd);

/// Run the `rtk rewrite` command.
///
/// Prints the RTK-rewritten command to stdout and exits 0, or prints nothing
/// and exits 1 when the command is left as it is.
///
/// A command with a command substitution or a redirect to a file is never
/// rewritten ([`contains_unattestable_construct`]): the filtered rendering
/// would land in the file the user asked the command to write, and a
/// substitution's output is data for the enclosing command, not text for the
/// model.
///
/// [`contains_unattestable_construct`]: crate::discover::lexer::contains_unattestable_construct
Result<Unit> run(std::string_view cmd);

}  // namespace rtk::hooks::rewrite_cmd
