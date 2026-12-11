// Utility functions for argument handling, particularly for restoring "--" escape
// arguments that clap consumes during parsing.
#pragma once

#include <string>
#include <vector>

namespace rtk::core::args_utils {

/// Restores `--` tokens that clap consumed when using `trailing_var_arg = true`.
///
/// Returns `parsed_args` unchanged when `raw_args` has the same or fewer `--` tokens
/// than `parsed_args` (nothing was consumed). Otherwise restores all consumed `--` at
/// their original positions by returning the user-args suffix of `raw_args` verbatim.
std::vector<std::string> restore_double_dash(const std::vector<std::string>& parsed_args);

/// Testable version that takes raw_args explicitly.
///
/// Precondition: all callers use `trailing_var_arg = true`, which guarantees that
/// `parsed_args` is the exact suffix of `raw_args` minus any `--` tokens that clap
/// stripped. This makes the user-args region length-deterministic:
///
///   user_region_len   = parsed_args.len() + missing_dashes
///   user_region_start = raw_args.len() - user_region_len
///
/// Returning `raw_args[user_region_start..]` restores all stripped `--` tokens at
/// their original positions without any value-based matching.
std::vector<std::string> restore_double_dash_with_raw(const std::vector<std::string>& parsed_args,
                                                      const std::vector<std::string>& raw_args);

}  // namespace rtk::core::args_utils
