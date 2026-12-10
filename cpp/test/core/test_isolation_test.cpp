// Tests for src/core/test_isolation/{mod,scratch}.rs: the harness every other
// module's tests use — scratch directories, isolated git repos, TempDir,
// `rtk_command()` and the umask helpers — plus the source scans that keep a
// test off the developer's own files and environment.
//
// The scans read C++ source, not Rust: every pattern and every path
// `only_user_dirs_resolves_user_locations` walks is a C++ spelling of the read
// it forbids (`getenv`, `environ`, `getpwuid`, `getcwd` instead of `env::var`,
// `dirs::`, `env::current_dir`). The allowlists name the C++ files that are the
// redirects — `cpp/src/core/user_dirs.cpp` and `cpp/src/core/user_env.cpp`.
// The C++ tree's second "constructor" of the rtk binary's path is the header
// carrying NAMES_RTK as literals, where Rust's is `tests/common/mod.rs`.

#include "core/test_isolation.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <sys/stat.h>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"

namespace {

using rtk::core::test_isolation::detail::ACCESSOR_READ;
using rtk::core::test_isolation::detail::CONSTRUCTORS;
using rtk::core::test_isolation::detail::CURRENT_DIR_READ;
using rtk::core::test_isolation::detail::DIRECT_READS;
using rtk::core::test_isolation::detail::DIRS_USE;
using rtk::core::test_isolation::detail::ENV_READ;
using rtk::core::test_isolation::detail::ENV_READ_BY_NAME;
using rtk::core::test_isolation::detail::NAMES_RTK;
using rtk::core::test_isolation::detail::RESOLVERS;
using sv = std::string_view;

std::string join(const std::vector<std::string>& parts, std::string_view sep = "\n  ") {
  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i != 0) out += sep;
    out += parts[i];
  }
  return out;
}

}  // namespace

// A test that spawns the rtk binary must redirect the child's data, or the
// run lands in the developer's real history.
//
// `rtk_bin` is private, so no file under `src/` reaches the binary's path
// through this module. The C++ tree's second constructor is the header that
// carries NAMES_RTK as literals, where Rust's is `tests/common/mod.rs`.
TEST(test_isolation, tests_that_spawn_rtk_isolate_their_data) {
  const rtk::PathBuf root(RTK_SOURCE_ROOT);
  std::vector<std::string> offenders;
  std::vector<std::string> constructors_seen;

  for (const char* dir : {"cpp/src", "cpp/test"}) {
    for (const rtk::PathBuf& path :
         rtk::core::test_isolation::detail::source_files(root.join(rtk::Path(dir)))) {
      const std::optional<rtk::Path> prefix = path.strip_prefix(root);
      std::string relative = (prefix ? *prefix : path).display();
      std::replace(relative.begin(), relative.end(), '\\', '/');
      if (std::find(CONSTRUCTORS.begin(), CONSTRUCTORS.end(), relative) != CONSTRUCTORS.end()) {
        constructors_seen.push_back(relative);
        continue;
      }
      // `fs::read` plus `str::is_valid_utf8`: `fs::read_to_string` rejects a
      // valid 3-byte sequence (see the report on compat/fs.cpp).
      rtk::Result<std::string> src = rtk::fs::read(path);
      if (src.is_err()) rtk::panic("read source: " + src.error().to_string());
      if (!rtk::str::is_valid_utf8(src.value())) rtk::panic("read source");
      for (std::string_view name : NAMES_RTK) {
        if (rtk::str::contains(src.value(), name)) {
          offenders.push_back(relative + ": " + std::string(name));
        }
      }
    }
  }

  // Both constructors turning up proves the tree was actually walked. The
  // sources are found through a path baked in at compile time, so a run on a
  // machine that only has the built artefacts would otherwise scan nothing
  // and report success.
  std::sort(constructors_seen.begin(), constructors_seen.end());
  std::vector<std::string> expected(CONSTRUCTORS.begin(), CONSTRUCTORS.end());
  std::sort(expected.begin(), expected.end());
  ASSERT_EQ(constructors_seen, expected) << "the scan did not reach both constructors";

  std::sort(offenders.begin(), offenders.end());
  EXPECT_TRUE(offenders.empty())
      << "these files name the rtk binary themselves, and a child spawned from "
         "that path writes to the developer's real ~/.local/share/rtk/ — "
         "fabricating rows in their savings history, evicting the raw output "
         "kept there for recovery, and risking database corruption when several "
         "children write at once. Build the command with "
         "`test_isolation::rtk_command()`:\n  "
      << join(offenders);
}

// Resolving a user location anywhere but `user_dirs`, or reading the
// environment anywhere but `user_env` and `user_dirs::env_path`, bypasses
// their `cfg(test)` redirects. A test reaching such a read then reads, writes
// or deletes the developer's own files, or takes its result from their
// settings and shell.
//
// Every direct `getenv` read is refused, whatever it names, except the few in
// DIRECT_READS; each of those must still be there, so an exemption cannot
// outlive its read and wave a later one through. This catches the accident,
// not a determined bypass: a name built at run time slips through.
TEST(test_isolation, only_user_dirs_resolves_user_locations) {
  std::vector<std::string> offenders;
  std::vector<std::string> resolvers_seen;
  std::vector<std::string> exemptions_used;

  for (const auto& [relative, code] : rtk::core::test_isolation::detail::source_code()) {
    if (std::find(RESOLVERS.begin(), RESOLVERS.end(), relative) != RESOLVERS.end()) {
      resolvers_seen.push_back(relative);
      continue;
    }
    const std::string production = rtk::core::test_isolation::without_test_items(code);
    std::vector<std::string> found;
    // `DIRS_USE.find_iter(&code).chain(ENV_READ_BY_NAME.find_iter(&code))
    //   .chain(CURRENT_DIR_READ.find_iter(&production))`
    for (const rtk::Match& m : DIRS_USE().find_iter(code)) found.push_back(std::string(m.as_str()));
    for (const rtk::Match& m : ENV_READ_BY_NAME().find_iter(code)) {
      found.push_back(std::string(m.as_str()));
    }
    for (const rtk::Match& m : CURRENT_DIR_READ().find_iter(production)) {
      found.push_back(std::string(m.as_str()));
    }
    for (const std::string& name : found) offenders.push_back(relative + ": " + name);

    for (const rtk::Captures& read : ENV_READ().captures_iter(code)) {
      // No `user_env::` group to skip on: C++ has no `user_env::getenv`, and
      // a read through the accessor is `user_env::var`/`var_os`, which
      // ENV_READ does not match (the Rust pattern's group 1 existed only to
      // let `user_env::var` through).
      const std::optional<rtk::Match> whole = read.get(0);
      if (!whole) continue;
      const auto [text, arg] = rtk::core::test_isolation::detail::call_text(code, *whole);
      const std::string call = relative + ": " + std::string(text);
      bool exempt = false;
      for (const auto& [file, arg_text] : DIRECT_READS) {
        if (file == relative && arg_text == text) exempt = true;
      }
      if (exempt && std::find(exemptions_used.begin(), exemptions_used.end(), call) ==
                        exemptions_used.end()) {
        exemptions_used.push_back(call);
      } else {
        offenders.push_back(call);
      }
    }
  }

  std::sort(resolvers_seen.begin(), resolvers_seen.end());
  std::vector<std::string> expected(RESOLVERS.begin(), RESOLVERS.end());
  std::sort(expected.begin(), expected.end());
  ASSERT_EQ(resolvers_seen, expected) << "the scan did not reach every resolver";

  std::vector<std::string> stale;
  for (const auto& [file, arg] : DIRECT_READS) {
    const std::string exemption = std::string(file) + ": " + std::string(arg);
    if (std::find(exemptions_used.begin(), exemptions_used.end(), exemption) ==
        exemptions_used.end()) {
      stale.push_back(exemption);
    }
  }
  std::sort(offenders.begin(), offenders.end());
  EXPECT_TRUE(offenders.empty() && stale.empty())
      << "these files resolve a user location or read the environment "
         "themselves, instead of through `user_dirs` (`home`, `config`, `data`, "
         "`current_dir`, `env_path` for a path) or `user_env::var`, so a test "
         "reaching them touches, or takes its result from, the developer's own "
         "files and shell:\n  "
      << join(offenders) << "\n"
      << "these DIRECT_READS exemptions match no read any more; remove them:\n  "
      << join(stale);
}

// A tool a test puts on PATH for rtk to run is a shell script, and these make a
// shell change what it does or prints: options, a file to source, POSIX mode,
// `cd`'s search path, the trace prefix and the field separator.
TEST(test_isolation, a_child_keeps_none_of_the_shell_settings) {
  for (const char* name : {"SHELLOPTS", "BASHOPTS", "BASH_ENV", "ENV", "POSIXLY_CORRECT", "CDPATH",
                           "PS4", "IFS"}) {
    EXPECT_FALSE(rtk::core::test_isolation::scratch::kept(name))
        << name << " reaches a child's tools";
  }
}

// A proto or volta shim on PATH finds its toolchain through these roots when
// the developer exports them, and under the scratch home finds none. Without
// them only the go -json help test fails, and only on a machine with such a
// toolchain; the help comparisons pass on the manager's error against itself.
// This pins the roots on every machine.
TEST(test_isolation, a_child_keeps_where_version_managers_keep_their_toolchains) {
  for (const char* name : {"PROTO_HOME", "VOLTA_HOME"}) {
    EXPECT_TRUE(rtk::core::test_isolation::scratch::kept(name))
        << name << " does not reach a child's shims";
  }
}

// `user_env` keeps a test on its own side, but a spawned rtk is built without
// `cfg(test)` and obeys whatever it inherits. Every variable rtk reads must
// therefore be pinned — to a fixed value, or a path inside the scratch
// directory — or left out of what `isolate_rtk` keeps from the developer's
// environment.
TEST(test_isolation, every_variable_rtk_reads_is_redirected_for_a_child) {
  std::vector<std::pair<std::string, std::string>> read;
  for (const auto& [relative, code] : rtk::core::test_isolation::detail::source_code()) {
    // A resolver is not exempt here, only forgiven its own forwarding: it
    // defines the accessors, so `var_os(name)` names no variable. A literal
    // read in one is a variable rtk reads like any other, and `user_dirs` is
    // where the next one would naturally be written.
    const bool resolver = std::find(RESOLVERS.begin(), RESOLVERS.end(), relative) != RESOLVERS.end();
    for (const rtk::Match& head : ACCESSOR_READ().find_iter(code)) {
      const auto [text, arg] = rtk::core::test_isolation::detail::call_text(code, head);
      const sv trimmed = rtk::str::trim_end_matches(rtk::str::trim(arg), ',');
      const std::optional<std::string> name =
          rtk::core::test_isolation::detail::env_var_name(trimmed);
      if (!name) {
        EXPECT_TRUE(resolver) << relative << ": " << text
                              << " names no variable `env_var_name` can resolve; name it with a "
                                 "literal, or add the constant there";
        continue;
      }
      read.emplace_back(relative, *name);
    }
  }
  ASSERT_FALSE(read.empty()) << "the scan found no read through the accessors";

  // Never spawned: built only to read back what `isolate_rtk` sets.
  rtk::Command cmd("rtk");
  rtk::core::test_isolation::scratch::isolate_rtk(cmd);
  const auto envs = cmd.get_envs();
  std::vector<std::string> leaks;
  for (const auto& [file, name] : read) {
    std::optional<std::optional<std::string>> entry;
    for (const auto& [key, value] : envs) {
      if (key == name) {
        entry = std::optional<std::string>(value);
        break;
      }
    }
    // Removed by isolation, it never reaches the child.
    if (entry == std::optional<std::optional<std::string>>(std::nullopt)) continue;
    std::optional<std::string> set = entry ? *entry : std::nullopt;
    // Kept, it reaches the child with the developer's value, unless isolation
    // then pins it inside the scratch directory.
    if (rtk::core::test_isolation::scratch::kept(name)) {
      if (!set ||
          !rtk::Path(*set).starts_with(rtk::core::test_isolation::scratch_dir())) {
        leaks.push_back(file + ": " + name);
      }
      continue;
    }
    // Pinned: a fixed switch, or a path that must lie in scratch. Anything
    // else was removed, or cleared with the rest of the environment.
    if (set) {
      const rtk::Path value(*set);
      if (value.is_absolute() &&
          !value.starts_with(rtk::core::test_isolation::scratch_dir())) {
        leaks.push_back(file + ": " + name);
      }
    }
  }
  std::sort(leaks.begin(), leaks.end());
  leaks.erase(std::unique(leaks.begin(), leaks.end()), leaks.end());
  EXPECT_TRUE(leaks.empty())
      << "a spawned rtk reads these from the developer's environment or directories; "
         "pin them inside the scratch directory in `isolate_rtk`, or take them out of "
         "`KEPT`:\n  "
      << join(leaks);
}

// `user_dirs` and the variables `isolate_rtk` hands a child are separate
// literals. Reading the child's values off a real `Command`, rather than
// restating them, is what makes a change to either side alone fail here
// instead of sending an in-process writer and a spawned `rtk` to different
// directories.
//
// Linux only, the one platform where `dirs` takes both directories from those
// variables.
#ifdef __linux__
TEST(test_isolation, user_dirs_agree_with_the_child_redirect) {
  rtk::core::test_isolation::detail::assert_user_dirs_agree_with_the_child();
  rtk::core::test_isolation::TempDir own = rtk::core::test_isolation::tempdir();
  rtk::core::test_isolation::with_root(own.path(), [] {
    rtk::core::test_isolation::detail::assert_user_dirs_agree_with_the_child();
  });
}
#endif

TEST(test_isolation, entered_restores_after_a_panic) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  const std::optional<rtk::PathBuf> before = rtk::core::test_isolation::entered();
  bool panicked = false;
  try {
    rtk::core::test_isolation::Entered guard = rtk::core::test_isolation::enter(tmp.path());
    EXPECT_EQ(rtk::core::test_isolation::entered(), std::optional<rtk::PathBuf>(tmp.path()));
    rtk::panic("the call under test fails");
  } catch (const rtk::Panic&) {
    panicked = true;
  }
  EXPECT_TRUE(panicked) << "the panic must propagate";
  EXPECT_EQ(rtk::core::test_isolation::entered(), before)
      << "a panic must not leave the thread in the test directory";
}

// Two tests that change the umask at once must not see each other's.
TEST(test_isolation, with_umask_serialises_its_callers) {
  auto current_umask = [] {
    // nosemgrep: unsafe-block
    const mode_t seen = ::umask(0);
    // nosemgrep: unsafe-block
    ::umask(seen);
    return static_cast<uint32_t>(seen);
  };
  uint32_t results[2] = {0, 0};
  std::thread first([&results, &current_umask] {
    results[0] = rtk::core::test_isolation::with_umask(022, [&current_umask] {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      return current_umask();
    });
  });
  std::thread second([&results, &current_umask] {
    results[1] = rtk::core::test_isolation::with_umask(000, [&current_umask] {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      return current_umask();
    });
  });
  first.join();
  second.join();

  EXPECT_EQ(results[0], 0022u) << "each caller sees its own umask";
  EXPECT_EQ(results[1], 0000u) << "each caller sees its own umask";
}
