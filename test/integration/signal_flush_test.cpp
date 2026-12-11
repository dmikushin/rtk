// Port of tests/signal_flush_test.rs: a run killed by SIGTERM still prints the
// output it captured from its child.
//
// One TEST(signal_flush, <rust_test_name>) per `#[test]`. The Rust file is
// `#![cfg(unix)]`, kept unconditionally (PORTING.md, Platform). The case spawns
// the built `rtk`, so a restricted build skips
// (rtk::test::rtk_binary_is_built() is false there).

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <chrono>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/test_isolation.hpp"
#include "support/integration.hpp"

namespace {

constexpr const char* kNoBinary = "rtk binary not built";

using rtk::core::test_isolation::TempDir;

TempDir shim_dir() {
  TempDir dir = rtk::test::tempdir();
  const rtk::Path cargo = dir.path().join(rtk::Path("cargo"));
  const rtk::Path marker = dir.path().join(rtk::Path("emitted"));
  rtk::fs::write(cargo,
                 fmt::format("#!/usr/bin/env bash\n"
                             "for i in $(seq 1 50); do echo \"   Compiling crate-$i v0.1.0\"; "
                             "done\n"
                             "echo 'error[E0308]: mismatched types'\n"
                             "echo '    --> src/lib.rs:12:5'\n"
                             "touch {}\n"
                             "exec sleep 300\n",
                             marker.display()))
      .expect("write shim");
  rtk::fs::set_permissions(cargo, 0755).expect("chmod shim");
  return dir;
}

bool wait_for(const rtk::Path& path, rtk::Duration limit) {
  const rtk::Instant deadline = rtk::Instant::now() + limit;
  while (rtk::Instant::now() < deadline) {
    if (path.exists()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return false;
}

}  // namespace

TEST(signal_flush, signalled_run_still_prints_captured_output) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = shim_dir();
  const rtk::Path home = dir.path().join(rtk::Path("home"));
  rtk::fs::create_dir_all(home).expect("home");
  // `std::env::var("PATH").unwrap_or_default()`: the developer's `PATH`, which
  // the shim's directory goes in front of.
  const char* raw_path = std::getenv("PATH");
  const std::string path = fmt::format("{}:{}", dir.path().display(),
                                       raw_path != nullptr ? std::string(raw_path) : std::string());

  rtk::Child child = rtk::test::rtk_command()
                         .args({"cargo", "clippy"})
                         .env("PATH", path)
                         .env("HOME", home.display())
                         .stdout(rtk::Stdio::piped())
                         .stderr(rtk::Stdio::null())
                         .spawn()
                         .expect("spawn rtk");

  ASSERT_TRUE(wait_for(dir.path().join(rtk::Path("emitted")), rtk::Duration::from_secs(60)))
      << "shim never produced output";
  std::this_thread::sleep_for(std::chrono::milliseconds(500));

  const rtk::ExitStatus killed = rtk::Command("kill")
                                     .args({"-TERM", fmt::format("{}", child.id())})
                                     .status()
                                     .expect("send SIGTERM");
  EXPECT_TRUE(killed.success()) << "kill failed";

  const rtk::Output out = std::move(child).wait_with_output().expect("collect rtk output");
  const std::string stdout_ = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_FALSE(rtk::str::trim(stdout_).empty())
      << "signalled run printed nothing; captured output was lost";
  EXPECT_TRUE(rtk::str::contains(stdout_, "E0308"))
      << "signalled run dropped the diagnostic: " << stdout_;
}
