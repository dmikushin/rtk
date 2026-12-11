// Utility functions for argument handling, particularly for restoring "--" escape
// arguments that clap consumes during parsing.

#include "core/args_utils.hpp"

#include "compat/result.hpp"
#include "compat/str.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "compat/args.hpp"

namespace rtk::core::args_utils {

namespace {

/// `std::env::args().collect()`: the process's own arguments, program name
/// first. An argument that is not valid UTF-8 panics, as iterating Rust's
/// `args()` does.
std::vector<std::string> process_argv() {
  std::vector<std::string> args;
  for (const auto& arg : rtk::env::args()) {
    if (!rtk::str::is_valid_utf8(arg)) {
      rtk::panic("process arguments are not valid Unicode");
    }
    args.push_back(arg);
  }
  return args;
}

}  // namespace

std::vector<std::string> restore_double_dash(const std::vector<std::string>& parsed_args) {
  const std::vector<std::string> raw_args = process_argv();
  return restore_double_dash_with_raw(parsed_args, raw_args);
}

std::vector<std::string> restore_double_dash_with_raw(const std::vector<std::string>& parsed_args,
                                                      const std::vector<std::string>& raw_args) {
  // `raw_args.iter().filter(|a| a.as_str() == "--").count()`
  const std::size_t raw_dash_count =
      static_cast<std::size_t>(std::count(raw_args.begin(), raw_args.end(), "--"));
  const std::size_t parsed_dash_count =
      static_cast<std::size_t>(std::count(parsed_args.begin(), parsed_args.end(), "--"));

  if (raw_dash_count <= parsed_dash_count) {
    return parsed_args;
  }

  const std::size_t missing_dashes = raw_dash_count - parsed_dash_count;
  const std::size_t user_region_len = parsed_args.size() + missing_dashes;

  if (raw_args.size() <= user_region_len) {
    return parsed_args;
  }

  const std::size_t user_region_start = raw_args.size() - user_region_len;
  // `raw_args[user_region_start..].to_vec()`
  return std::vector<std::string>(raw_args.begin() + static_cast<std::ptrdiff_t>(user_region_start),
                                  raw_args.end());
}

}  // namespace rtk::core::args_utils
