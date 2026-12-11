// The process entry point, as main.rs is: record argv, then let `rtk::entry`
// run. Rust's runtime records argv before main runs; here main does it, and
// `rtk::env::args()` (compat/args.hpp) is what the rest of the tree reads.
#include "cli.hpp"
#include "compat/args.hpp"
#include "compat/io.hpp"

#include <csignal>

namespace rtk {

int entry() {
  // Reset SIGPIPE to the default handler so writing to a closed pipe, e.g.
  // `rtk git log | head`, exits silently instead of raising SIGABRT: Rust
  // ignores SIGPIPE by default, and the release profile's `panic = "abort"`
  // turns the resulting panic into a coredump.
  std::signal(SIGPIPE, SIG_DFL);

  rtk::Result<int32_t> code = cli::run_cli();
  if (code.is_err()) {
    // `eprintln!("rtk: {:#}", e)`: the whole context chain on one line.
    rtk::io::eprintln("rtk: {}", code.error().to_string_alternate());
    return 1;
  }
  return code.value();
}

}  // namespace rtk

int main(int argc, char** argv) {
  rtk::env::set_args(argc, argv);
  return rtk::entry();
}
