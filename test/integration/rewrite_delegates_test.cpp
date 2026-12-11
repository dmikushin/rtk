// Port of tests/rewrite_delegates_test.rs.
//
// A caller that hands a command to `rtk rewrite` must end the option list with
// `--` first. Without it, a command that reads as an option of `rtk rewrite`
// itself (`--help`, `-h`) is parsed by clap, which prints usage text and exits
// 0, the "rewritten" answer, so the caller runs the usage text as the command
// (#5127).
//
// One TEST(rewrite_delegates, <rust_test_name>) per `#[test]`. The Rust file is
// not gated on the platform and has no `#[cfg(windows)]` test, so nothing is
// dropped. The test spawns the built `rtk`, so a build without the binary
// skips (rtk::test::rtk_binary_is_built()).

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"

namespace {

/// `{:?}` of a `Vec<u8>`: Rust prints the bytes as numbers.
std::string debug_bytes(std::string_view bytes) {
  std::string out = "[";
  for (size_t i = 0; i < bytes.size(); ++i) {
    if (i != 0) out += ", ";
    out += fmt::format("{}", static_cast<unsigned char>(bytes[i]));
  }
  out += "]";
  return out;
}

/// `{:?}` of an `ExitStatus` on Unix: `ExitStatus(unix_wait_status(256))`, the
/// raw wait status (code << 8, or the signal).
std::string debug_exit_status(const rtk::ExitStatus& status) {
  if (const std::optional<int> code = status.code()) {
    return fmt::format("ExitStatus(unix_wait_status({}))", *code << 8);
  }
  if (const std::optional<int> signal = status.signal()) {
    return fmt::format("ExitStatus(unix_wait_status({}))", *signal);
  }
  return "ExitStatus(unix_wait_status(-1))";
}

/// `{output:?}`: `Output { status: .., stdout: .., stderr: .. }`.
std::string debug_output(const rtk::Output& out) {
  return fmt::format("Output {{ status: {}, stdout: {}, stderr: {} }}",
                     debug_exit_status(out.status), debug_bytes(out.stdout_),
                     debug_bytes(out.stderr_));
}

}  // namespace

/// The contract callers rely on: after `--`, an option-shaped command
/// is a command to look up, not a flag of `rtk rewrite`, so it gets no
/// rewrite and no usage text.
TEST(rewrite_delegates, rewrite_after_double_dash_treats_an_option_as_the_command) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  for (std::string_view command : {"--help", "-h"}) {
    rtk::Command cmd = rtk::test::rtk_command();
    const rtk::Output output =
        cmd.args({"rewrite", "--", command}).output().expect("run rtk rewrite");
    const std::string context = fmt::format("{}: {}", command, debug_output(output));
    EXPECT_NE(output.status.code(), std::optional<int>(0)) << context;
    EXPECT_TRUE(output.stdout_.empty()) << context;
  }
}
