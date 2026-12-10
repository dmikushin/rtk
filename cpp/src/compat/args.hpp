// std::env::args() / args_os(): the process arguments, recorded by main()
// before anything else runs (Rust's runtime records them itself).
#pragma once

#include <string>
#include <vector>

namespace rtk::env {

/// Called once, first thing in main().
void set_args(int argc, char** argv);
/// `std::env::args_os().collect::<Vec<_>>()`: argv[0] first.
const std::vector<std::string>& args();

}  // namespace rtk::env
