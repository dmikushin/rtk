// std::env::args() / args_os() / vars(): the process arguments and environment.
// The arguments are recorded by main() before anything else runs (Rust's
// runtime records them itself); the environment is this process's own.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace rtk::env {

/// Called once, first thing in main().
void set_args(int argc, char** argv);
/// `std::env::args_os().collect::<Vec<_>>()`: argv[0] first.
const std::vector<std::string>& args();

/// `std::env::vars()`: every variable of this process's environment, name and
/// value. The order is `environ`'s, as Rust's is unspecified; a caller that
/// shows them sorts.
std::vector<std::pair<std::string, std::string>> vars();

}  // namespace rtk::env
