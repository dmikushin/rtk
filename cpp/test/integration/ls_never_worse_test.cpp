// Port of tests/ls_never_worse_test.rs: `rtk ls` never costs more than the
// `ls` it replaces, never invents output where `ls` failed, and passes what `ls`
// printed through when it cannot compress.
//
// One TEST(ls_never_worse, <rust_test_name>) per `#[test]`, in the Rust file's
// order. The Rust file is `#![cfg(unix)]`, kept unconditionally (PORTING.md,
// Platform). Every comparison spawns the built `rtk`, so a restricted build
// skips (rtk::test::rtk_binary_is_built() is false there).

#include <gtest/gtest.h>

#include <fmt/format.h>
#include <unistd.h>

#include <cerrno>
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

constexpr const char* kNoBinary = "rtk binary not built";

using rtk::core::test_isolation::TempDir;

/// `text.len().div_ceil(4)`.
size_t tokens(std::string_view text) {
  return text.size() / 4 + (text.size() % 4 == 0 ? 0 : 1);
}

rtk::Output native_ls(const rtk::Path& dir, const std::vector<std::string>& args) {
  return rtk::test::native_command("ls")
      .env("LC_ALL", "C")
      .args(args)
      .current_dir(dir.display())
      .output()
      .expect("ls");
}

rtk::Output rtk_ls(const rtk::Path& dir, const std::vector<std::string>& args) {
  return rtk::test::rtk_command()
      .env("LC_ALL", "C")
      .arg("ls")
      .args(args)
      .current_dir(dir.display())
      .output()
      .expect("rtk ls");
}

/// `{args:?}`, Rust's Debug of a `&[&str]`: `["-a", "."]`.
std::string debug_args(const std::vector<std::string>& args) {
  std::string out = "[";
  for (size_t i = 0; i < args.size(); ++i) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(args[i]);
  }
  out += "]";
  return out;
}

std::pair<std::string, std::string> compare(const rtk::Path& dir,
                                           const std::vector<std::string>& args) {
  const rtk::Output native = native_ls(dir, args);
  const rtk::Output rtk = rtk_ls(dir, args);
  EXPECT_EQ(rtk.status.code(), native.status.code()) << "exit code for ls " << debug_args(args);
  EXPECT_TRUE(tokens(rtk.stdout_) <= tokens(native.stdout_))
      << "rtk ls " << debug_args(args) << " is larger than native ls:\n--- rtk\n"
      << rtk::str::from_utf8_lossy(rtk.stdout_) << "--- ls\n"
      << rtk::str::from_utf8_lossy(native.stdout_);
  return {rtk::str::from_utf8_lossy(rtk.stdout_), rtk::str::from_utf8_lossy(native.stdout_)};
}

/// `File::create(dir.join(name)).and_then(|f| f.set_len(len))`: a file of
/// `len` bytes, sparse where the file system allows it.
void file(const rtk::Path& dir, std::string_view name, uint64_t len) {
  const rtk::Path path = dir.join(rtk::Path(name));
  rtk::fs::File created = rtk::fs::create(path).expect("create file");
  // `File::set_len` has no compat twin: `compat/fs.hpp` only offers
  // `OpenOptions`, so the truncate is the C library's `ftruncate` on the file's
  // own descriptor, which is what `set_len` calls.
  if (::ftruncate(created.fd(), static_cast<off_t>(len)) != 0) {
    rtk::panic(fmt::format("set file length: {}", rtk::IoError::from_errno(errno).message));
  }
}

void home_like(const rtk::Path& dir) {
  for (const char* name : {"Applications", "Desktop", "Documents", "WORKSPACES", "go"}) {
    rtk::fs::create_dir(dir.join(rtk::Path(name))).expect("create dir");
  }
  file(dir, "kubectl", 60'000'000);
  file(dir, "rtk-bench-gka.json", 2'300);
  file(dir, "rtk-registry-backup.yaml", 557);
  file(dir, "empty", 0);
  rtk::fs::symlink("kubectl", dir.join(rtk::Path("kube-link"))).expect("symlink");
}

}  // namespace

TEST(ls_never_worse, bare_ls_is_native_ls_when_compacting_would_cost_more) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  home_like(dir.path());
  for (const std::vector<std::string>& args :
       {std::vector<std::string>{}, std::vector<std::string>{"."}, std::vector<std::string>{"-t"},
        std::vector<std::string>{"-r"}, std::vector<std::string>{"-S"}}) {
    const auto [rtk, native] = compare(dir.path(), args);
    EXPECT_EQ(rtk, native) << "rtk ls " << debug_args(args);
  }
}

TEST(ls_never_worse, bare_ls_never_prints_sizes) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  home_like(dir.path());
  rtk::fs::create_dir(dir.path().join(rtk::Path("node_modules"))).expect("create dir");
  for (int n = 0; n < 60; ++n) {
    file(dir.path(), fmt::format("module_with_a_long_name_{:02}.rs", n), 1'234);
  }
  const auto [rtk, native] = compare(dir.path(), {});
  (void)native;
  EXPECT_FALSE(rtk::str::contains(rtk, "1.2K")) << rtk;
  EXPECT_FALSE(rtk::str::contains(rtk, "57.2M")) << rtk;
  EXPECT_TRUE(rtk::str::contains(rtk, "more")) << "the cap must report what it hid: " << rtk;
}

TEST(ls_never_worse, ls_variants_are_never_larger_than_native) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  home_like(dir.path());
  rtk::fs::create_dir(dir.path().join(rtk::Path("target"))).expect("create dir");
  rtk::fs::create_dir(dir.path().join(rtk::Path(".git"))).expect("create dir");
  file(dir.path(), ".env", 10);
  for (const std::vector<std::string>& args : {
           std::vector<std::string>{},
           std::vector<std::string>{"-a"},
           std::vector<std::string>{"-A"},
           std::vector<std::string>{"-1"},
           std::vector<std::string>{"-F"},
           std::vector<std::string>{"-p"},
           std::vector<std::string>{"-d", "go"},
           std::vector<std::string>{"go"},
           std::vector<std::string>{"go", "Desktop"},
           std::vector<std::string>{"-R"},
           std::vector<std::string>{"-l"},
           std::vector<std::string>{"-la"},
           std::vector<std::string>{"-lh"},
           std::vector<std::string>{"-ltr"},
       }) {
    compare(dir.path(), args);
  }
}

TEST(ls_never_worse, failed_bare_ls_prints_what_ls_printed) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  home_like(dir.path());
  for (const std::vector<std::string>& args : {std::vector<std::string>{"go", "missing-entry"},
                                               std::vector<std::string>{"missing-entry", "."}}) {
    const rtk::Output native = native_ls(dir.path(), args);
    const rtk::Output rtk = rtk_ls(dir.path(), args);
    EXPECT_NE(native.status.code(), std::optional<int>(0))
        << "ls " << debug_args(args) << " must fail";
    EXPECT_EQ(rtk.status.code(), native.status.code()) << "ls " << debug_args(args);
    EXPECT_EQ(rtk.stdout_, native.stdout_) << "ls " << debug_args(args);
    EXPECT_FALSE(rtk.stderr_.empty()) << "ls " << debug_args(args) << " must keep its error";
  }
}

TEST(ls_never_worse, an_unreadable_directory_prints_what_ls_printed) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const rtk::Path locked = dir.path().join(rtk::Path("locked"));
  rtk::fs::create_dir(locked).expect("create dir");
  rtk::fs::set_permissions(locked, 0000).expect("chmod");
  for (const std::vector<std::string>& args : {std::vector<std::string>{"locked"},
                                               std::vector<std::string>{"-A", "locked"},
                                               std::vector<std::string>{"-l", "locked"}}) {
    const rtk::Output native = native_ls(dir.path(), args);
    if (native.status.success()) {
      compare(dir.path(), args);
      continue;
    }
    const rtk::Output rtk = rtk_ls(dir.path(), args);
    EXPECT_EQ(rtk.status.code(), native.status.code()) << "ls " << debug_args(args);
    EXPECT_EQ(rtk.stdout_, native.stdout_) << "ls " << debug_args(args);
  }
  rtk::fs::set_permissions(locked, 0755).expect("chmod");
}

TEST(ls_never_worse, a_flag_after_an_operand_is_held_to_what_ls_listed) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  home_like(dir.path());
  for (const std::vector<std::string>& args : {std::vector<std::string>{".", "-l"},
                                               std::vector<std::string>{".", "-la"},
                                               std::vector<std::string>{".", "-a"}}) {
    const rtk::Output native = native_ls(dir.path(), args);
    const rtk::Output rtk = rtk_ls(dir.path(), args);
    EXPECT_TRUE(tokens(rtk.stdout_) <= tokens(native.stdout_))
        << "rtk ls " << debug_args(args) << " is larger than native ls:\n--- rtk\n"
        << rtk::str::from_utf8_lossy(rtk.stdout_) << "--- ls\n"
        << rtk::str::from_utf8_lossy(native.stdout_);
  }
}

TEST(ls_never_worse, options_ls_rejects_never_turn_into_an_empty_success) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  home_like(dir.path());
  for (const std::vector<std::string>& args : {std::vector<std::string>{"--all"},
                                               std::vector<std::string>{"--all", "."},
                                               std::vector<std::string>{"-l", "--all"},
                                               std::vector<std::string>{"-l", "--human-readable"}}) {
    const rtk::Output native = native_ls(dir.path(), args);
    if (native.status.success()) {
      compare(dir.path(), args);
      continue;
    }
    const rtk::Output rtk = rtk_ls(dir.path(), args);
    EXPECT_TRUE(!rtk.status.success() || !rtk.stdout_.empty())
        << "rtk ls " << debug_args(args) << " succeeded with no output where ls failed";
  }
}

TEST(ls_never_worse, bare_ls_of_an_empty_directory_prints_nothing_like_ls) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const auto [rtk, native] = compare(dir.path(), {});
  EXPECT_EQ(rtk, native);
}
