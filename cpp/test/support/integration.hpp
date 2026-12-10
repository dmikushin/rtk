// The shared helpers `tests/common/mod.rs` gives the Rust integration tests,
// for the C++ ones that spawn the built `rtk`.
//
//   Rust (tests/common/mod.rs)        C++
//   common::rtk_command()             rtk::test::rtk_command()
//   common::isolate_rtk(&mut cmd)     rtk::test::isolate_rtk(cmd)
//   common::native_command(program)   rtk::test::native_command(program)
//   common::isolate_git(&mut cmd)     rtk::test::isolate_git(cmd)
//   common::tempdir()                 rtk::test::tempdir()
//   common::temp_git_repo()           rtk::test::temp_git_repo()
//   common::scratch_dir()             rtk::test::scratch_dir()
//   common::recall_store(p, v, sql)   rtk::test::recall_store(p, v, sql)
//
// Every one of these forwards to `rtk::core::test_isolation`, which is built
// only in a test build (RTK_TEST) — that is what makes a spawned rtk write into
// this test binary's scratch directory instead of the developer's
// ~/.local/share/rtk. The binary under test is `RTK_BINARY_PATH`, which
// cpp/CMakeLists.txt points at the `rtk` target, so a missing binary shows up
// as `rtk_binary_is_built() == false` and the spawn tests skip.
#pragma once

#include "compat/process.hpp"
#include "core/db.hpp"
#include "core/test_isolation.hpp"

#include <gtest/gtest.h>

#include <string>
#include <string_view>

namespace rtk::test {

/// `common::rtk_command()`: the built rtk, isolated. Give it the test's own
/// environment and directory afterwards, as the Rust tests do.
inline rtk::Command rtk_command() { return rtk::core::test_isolation::rtk_command(); }

/// `common::isolate_rtk`: the same isolation, on a command you built.
inline void isolate_rtk(rtk::Command& cmd) { rtk::core::test_isolation::scratch::isolate_rtk(cmd); }

/// `common::native_command(program)`: a tool whose output the test compares
/// with rtk's, in the environment an rtk child gets — so a setting only the
/// developer's shell exports reaches neither side rather than one.
inline rtk::Command native_command(std::string_view program) {
  rtk::Command cmd{std::string(program)};
  rtk::core::test_isolation::scratch::isolate_environment(cmd);
  return cmd;
}

/// `common::isolate_git`.
inline void isolate_git(rtk::Command& cmd) { rtk::core::test_isolation::isolate_git(cmd); }

/// `common::tempdir()` / `common::temp_git_repo()`: a directory of the test's
/// own under the scratch directory. Keep the TempDir alive for the test.
inline rtk::core::test_isolation::TempDir tempdir() {
  return rtk::core::test_isolation::tempdir();
}
inline rtk::core::test_isolation::TempDir temp_git_repo() {
  return rtk::core::test_isolation::temp_git_repo();
}

/// `common::scratch_dir()`.
inline const rtk::Path& scratch_dir() { return rtk::core::test_isolation::scratch_dir(); }

/// `common::recall_store(path, version, sql)`: a recall store (0x5254_4B02 is
/// the recall kind) stamped at `version`, set up further by `sql`.
inline void recall_store(const rtk::Path& path, int64_t version, std::string_view sql) {
  rtk::core::db::Connection conn = rtk::core::db::Connection::open(path).expect("open should succeed");
  conn
      .execute_batch(fmt::format("PRAGMA application_id = 0x52544B02;\nPRAGMA user_version = {};\n{}",
                                 version, sql))
      .expect("the store should be seeded");
}

/// True when the build has an `rtk` to spawn; spawn-based tests skip otherwise,
/// which is what the Rust `env!("CARGO_BIN_EXE_rtk")` guarantees instead.
inline bool rtk_binary_is_built() { return rtk::core::test_isolation::rtk_binary_is_built(); }

}  // namespace rtk::test
