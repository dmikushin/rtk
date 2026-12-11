// Exercise the real fallback dispatcher, not just the argv classifier.
// A PATH stub makes it observable whether the child ran and which args it received.
//
// Ported from tests/fallback_global_flags_test.rs, which is `#![cfg(unix)]`:
// kept unconditionally, as PORTING.md's Platform section says.

#include <gtest/gtest.h>

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "support/integration.hpp"

namespace {

// The Rust test spawns `env!("CARGO_BIN_EXE_rtk")`, which the cargo build always
// produces; a C++ build restricted with RTK_ONLY has no binary, so these skip.
constexpr const char* kNoBinary = "rtk binary not built";

std::string shell_quote(const rtk::Path& path) {
  return fmt::format("'{}'", rtk::str::replace(path.display(), "'", "'\\''"));
}

std::pair<rtk::Output, bool> run_stub(const std::vector<std::string>& args, int32_t child_exit) {
  rtk::core::test_isolation::TempDir dir = rtk::test::tempdir();
  const rtk::Path stub = dir.path().join(rtk::Path("rtk-fallback-probe"));
  const rtk::Path marker = dir.path().join(rtk::Path("stub-was-run"));
  rtk::fs::write(stub,
                 fmt::format("#!/bin/sh\nprintf 'called\\n' > {}\nprintf '%s\\n' \"$@\"\nexit {}\n",
                             shell_quote(marker), child_exit))
      .expect("write fallback stub");
  // `std::fs::metadata(&stub).permissions()` then `set_mode(0o755)` then
  // `std::fs::set_permissions`; compat/fs.hpp offers the mode directly.
  rtk::fs::metadata(stub).expect("stat stub");
  rtk::fs::set_permissions(stub, 0755).expect("chmod stub");

  // `std::env::var("PATH").unwrap_or_default()`: the test process's own PATH, which
  // `user_env` does not answer in a test build. It is the value handed to the child,
  // not a user location read, so the isolation scan leaves it alone.
  const char* parent_path = std::getenv("PATH");
  const std::string path =
      fmt::format("{}:{}", dir.path().display(), parent_path != nullptr ? parent_path : "");
  rtk::Output output = rtk::test::rtk_command()
                           .current_dir(dir.path().display())
                           .env("PATH", path)
                           .env("LC_ALL", "C")
                           .args(args)
                           .output()
                           .expect("spawn rtk");
  return {std::move(output), marker.exists()};
}

}  // namespace

TEST(fallback_global_flags, fallback_dispatch_strips_only_leading_rtk_flags) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  auto [output, ran] = run_stub({"-v", "--skip-env", "rtk-fallback-probe", "-v", "x"}, 0);
  EXPECT_TRUE(ran) << "stub not invoked: " << output.status.to_string();
  EXPECT_EQ(output.status.code(), std::optional<int>(0));
  EXPECT_EQ(rtk::str::from_utf8_lossy(output.stdout_), "-v\nx\n");
}

TEST(fallback_global_flags, fallback_dispatch_propagates_child_exit_code) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  auto [output, ran] = run_stub({"--verbose", "rtk-fallback-probe"}, 7);
  EXPECT_TRUE(ran) << "stub not invoked: " << output.status.to_string();
  EXPECT_EQ(output.status.code(), std::optional<int>(7));
}

TEST(fallback_global_flags, fallback_dispatch_rejects_removed_flag_without_running_child) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  auto [output, ran] = run_stub({"--ultra-compact", "rtk-fallback-probe", "x"}, 0);
  EXPECT_FALSE(ran) << "removed flag must not dispatch a child";
  EXPECT_EQ(output.status.code(), std::optional<int>(2));
  EXPECT_TRUE(output.stdout_.empty());
  const std::string stderr_ = rtk::str::from_utf8_lossy(output.stderr_);
  EXPECT_TRUE(rtk::str::contains(stderr_, "unexpected argument '--ultra-compact'")) << stderr_;
  EXPECT_TRUE(rtk::str::contains(stderr_, "Usage: rtk")) << stderr_;
}
