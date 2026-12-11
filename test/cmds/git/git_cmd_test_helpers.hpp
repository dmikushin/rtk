// Helpers of src/cmds/git/git_cmd.rs's `#[cfg(test)] mod tests` that both halves
// of that module's tests use. The Rust module defines them once at its top and
// both halves reach them through `use super::*`; the C++ split into
// git_cmd_test.cpp and git_cmd_test_2.cpp has to share them through a header, so
// they are `inline` here.
//
// The helpers whose use is confined to one half stay in that half's file.
#pragma once

#include "cmds/git/git_cmd.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::git::git_cmd {

/// Rust:
///
/// ```ignore
/// fn owned(args: &[&str]) -> Vec<String> {
///     args.iter().map(|a| a.to_string()).collect()
/// }
/// ```
///
/// `&[&str]` is a `std::vector<std::string_view>`; a call site that already holds
/// `std::vector<std::string>` (the second half's `owned(args)` on a `&[&str]` slice) is
/// served by the second overload and gets a copy back, as `to_string()` gives.
inline std::vector<std::string> owned(const std::vector<std::string_view>& args) {
  std::vector<std::string> out;
  out.reserve(args.size());
  for (const std::string_view arg : args) out.emplace_back(arg);
  return out;
}

inline std::vector<std::string> owned(const std::vector<std::string>& args) { return args; }

/// [`super::show_wants_raw_shape`] for any of `args`, tokenized as `run_show` does.
inline bool show_args_want_raw_shape(const std::vector<std::string>& args) {
  const std::vector<rtk::core::arg_tokenizer::Token> tokens = detail::tokenize_log_args(args);
  for (const rtk::core::arg_tokenizer::Token& token : tokens) {
    if (detail::show_wants_raw_shape(token, tokens)) return true;
  }
  return false;
}

/// [`diff_wants_raw_shape`] on `args`, tokenized as `run_diff` does.
inline bool diff_args_want_raw_shape(const std::vector<std::string>& args) {
  return detail::diff_wants_raw_shape(detail::tokenize_diff_args(args));
}

}  // namespace rtk::cmds::git::git_cmd
