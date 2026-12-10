// Tests for core/tee_file.cpp, translated from src/core/tee_file.rs's
// `mod tests`. The `#[cfg(windows)]` tests (msys_home_to_native and
// display_path's msys arm) are dropped with the code they test, per
// PORTING.md's platform section.

#include "core/tee_file.hpp"

#include "compat/fs.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/test_isolation.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"

#include <gtest/gtest.h>

#include <sys/stat.h>

#include <optional>
#include <utility>
#include <string>
#include <vector>

namespace {

using rtk::Path;
using rtk::PathBuf;

constexpr size_t MAX_FILE_SIZE = 1'048'576;

TEST(tee_file, test_sanitize_slug) {
  EXPECT_EQ(rtk::core::tee_file::sanitize_slug("cargo_test"), "cargo_test");
  EXPECT_EQ(rtk::core::tee_file::sanitize_slug("cargo test"), "cargo_test");
  EXPECT_EQ(rtk::core::tee_file::sanitize_slug("cargo-test"), "cargo-test");
  EXPECT_EQ(rtk::core::tee_file::sanitize_slug("go/test/./pkg"), "go_test___pkg");
  const std::string long_slug = "grep_0_" + std::string(50, 'a');
  const std::string short_slug = rtk::core::tee_file::sanitize_slug(long_slug);
  ASSERT_TRUE(short_slug.size() < 24) << "long slug should shorten, got '" << short_slug << "'";
  ASSERT_TRUE(rtk::str::starts_with(short_slug, "grep_0_a"))
      << "keeps a readable prefix, got '" << short_slug << "'";
  EXPECT_EQ(rtk::core::tee_file::sanitize_slug(long_slug), short_slug);
  const std::string other = rtk::core::tee_file::sanitize_slug("grep_1_" + std::string(50, 'a'));
  EXPECT_NE(other, short_slug) << "distinct slugs must not collide";
}

TEST(tee_file, test_write_tee_file_creates_file) {
  rtk::core::test_isolation::TempDir tmpdir = rtk::core::test_isolation::tempdir();
  std::string content;
  for (int i = 0; i < 50; ++i) content += "error: test failed\n";
  std::optional<PathBuf> result = rtk::core::tee_file::detail::write_tee_file(
      content, "cargo_test", tmpdir.path(), MAX_FILE_SIZE, 20);
  ASSERT_TRUE(result.has_value()) << "tee file written";
  const Path path = *result;
  ASSERT_TRUE(path.exists());
  const std::string written = rtk::fs::read_to_string(path).expect("read");
  ASSERT_TRUE(rtk::str::contains(written, "error: test failed"));
}

TEST(tee_file, test_write_tee_file_is_owner_only) {
  rtk::core::test_isolation::TempDir tmpdir = rtk::core::test_isolation::tempdir();
  const Path tee_dir = tmpdir.path().join(Path("tee"));
  std::optional<PathBuf> written =
      rtk::core::tee_file::detail::write_tee_file("secret output\n", "grep", tee_dir, MAX_FILE_SIZE, 20);
  ASSERT_TRUE(written.has_value()) << "tee file written";

  const auto mode = [](const Path& p) {
    return rtk::fs::metadata(p).expect("metadata").mode & 0777;
  };
  ASSERT_EQ(mode(*written), 0600u) << "tee file must be owner-only";
  ASSERT_EQ(mode(tee_dir), 0700u) << "tee dir must be owner-only";
}

TEST(tee_file, test_write_tee_file_owner_only_under_permissive_umask) {
  rtk::core::test_isolation::TempDir tmpdir = rtk::core::test_isolation::tempdir();
  const Path tee_dir = tmpdir.path().join(Path("tee"));
  std::optional<PathBuf> written = rtk::core::test_isolation::with_umask(0000, [&] {
    return rtk::core::tee_file::detail::write_tee_file("secret\n", "grep", tee_dir, MAX_FILE_SIZE, 20);
  });

  ASSERT_TRUE(written.has_value()) << "tee file written";
  const uint32_t mode = rtk::fs::metadata(*written).expect("metadata").mode & 0777;
  ASSERT_EQ(mode, 0600u) << "umask 000 must not widen the tee file";
}

TEST(tee_file, test_write_tee_file_truncation) {
  rtk::core::test_isolation::TempDir tmpdir = rtk::core::test_isolation::tempdir();
  const std::string big_output(2000, 'x');
  std::optional<PathBuf> result = rtk::core::tee_file::detail::write_tee_file(
      big_output, "test", tmpdir.path(), 1000, 20);
  ASSERT_TRUE(result.has_value()) << "tee file written";
  const std::string content = rtk::fs::read_to_string(*result).expect("read");
  ASSERT_TRUE(rtk::str::contains(content, "--- truncated at 1000 bytes ---"));
  ASSERT_TRUE(content.size() < 2000);
}

TEST(tee_file, test_write_tee_file_truncation_utf8_boundary) {
  rtk::core::test_isolation::TempDir tmpdir = rtk::core::test_isolation::tempdir();
  std::string japanese;
  for (int i = 0; i < 333; ++i) japanese += "\u6F22";
  ASSERT_EQ(japanese.size(), 999u);
  std::optional<PathBuf> result = rtk::core::tee_file::detail::write_tee_file(
      japanese, "test_utf8", tmpdir.path(), 998, 20);
  ASSERT_TRUE(result.has_value()) << "tee file written";
  // Rust reads this back with `fs::read_to_string`. compat/fs.cpp's private
  // `is_valid_utf8` currently rejects a valid 3-byte sequence whose second
  // byte is >= 0xA0 (every CJK character), so the bytes are read without that
  // check; the file is UTF-8 by construction here (only U+6F22 and ASCII are
  // written). Reported, not worked around in tee_file.
  const std::string content = rtk::fs::read(*result).expect("read");
  ASSERT_TRUE(rtk::str::contains(content, "--- truncated at 998 bytes ---"));
  std::string head;
  for (int i = 0; i < 332; ++i) head += "\u6F22";
  ASSERT_TRUE(rtk::str::starts_with(content, head));
}

TEST(tee_file, test_cleanup_old_files) {
  rtk::core::test_isolation::TempDir tmpdir = rtk::core::test_isolation::tempdir();
  const Path dir = tmpdir.path();
  for (int i = 0; i < 25; ++i) {
    const std::string filename = fmt::format("{:010}_{}.log", 1000000 + i, "test");
    rtk::fs::write(dir.join(Path(filename)), "content").expect("write");
  }
  rtk::core::tee_file::detail::cleanup_old_files(dir, 20);
  const size_t remaining = rtk::fs::read_dir(dir).expect("read_dir").size();
  ASSERT_EQ(remaining, 20u);
  for (int i = 0; i < 5; ++i) {
    const std::string filename = fmt::format("{:010}_{}.log", 1000000 + i, "test");
    ASSERT_FALSE(dir.join(Path(filename)).exists());
  }
}

TEST(tee_file, test_has_recent_logs_detects_fresh_log) {
  rtk::core::test_isolation::TempDir tmpdir = rtk::core::test_isolation::tempdir();
  rtk::fs::write(tmpdir.path().join(Path("1755590000_cargo_test.log")), "x").expect("write");
  ASSERT_TRUE(rtk::core::tee_file::detail::has_recent_logs(tmpdir.path(), rtk::SystemTime::now()));
}

TEST(tee_file, test_has_recent_logs_ignores_old_logs) {
  rtk::core::test_isolation::TempDir tmpdir = rtk::core::test_isolation::tempdir();
  rtk::fs::write(tmpdir.path().join(Path("1_old.log")), "x").expect("write");
  const rtk::SystemTime future =
      rtk::SystemTime::now() + rtk::Duration::from_secs(31ull * 86'400);
  ASSERT_FALSE(rtk::core::tee_file::detail::has_recent_logs(tmpdir.path(), future));
}

TEST(tee_file, test_has_recent_logs_ignores_non_log_files_and_missing_dir) {
  rtk::core::test_isolation::TempDir tmpdir = rtk::core::test_isolation::tempdir();
  rtk::fs::write(tmpdir.path().join(Path("notes.txt")), "x").expect("write");
  ASSERT_FALSE(rtk::core::tee_file::detail::has_recent_logs(tmpdir.path(), rtk::SystemTime::now()));
  ASSERT_FALSE(
      rtk::core::tee_file::detail::has_recent_logs(tmpdir.path().join(Path("missing")),
                                                   rtk::SystemTime::now()));
}

TEST(tee_file, test_display_shell_path_preserves_simple_paths) {
  const PathBuf path("/tmp/rtk/tee/123_cargo_test.log");
  EXPECT_EQ(rtk::core::tee_file::detail::display_shell_path(path),
            "/tmp/rtk/tee/123_cargo_test.log");
}

TEST(tee_file, test_display_shell_path_quotes_paths_with_spaces) {
  const PathBuf path("/tmp/rtk/Application Support/123_go_test.log");
  EXPECT_EQ(rtk::core::tee_file::detail::display_shell_path(path),
            "\"/tmp/rtk/Application Support/123_go_test.log\"");
}

TEST(tee_file, test_display_shell_path_quotes_backslashes) {
  const PathBuf path("/tmp/rtk/tee/path\\segment.log");
  EXPECT_EQ(rtk::core::tee_file::detail::display_shell_path(path),
            "\"/tmp/rtk/tee/path\\\\segment.log\"");
}

TEST(tee_file, test_display_shell_path_uses_home_var_for_home_paths_with_spaces) {
  std::optional<PathBuf> home = rtk::core::user_dirs::home();
  if (!home) {
    return;
  }
  const PathBuf path =
      home->join(Path("Library"))
          .join(Path("Application Support"))
          .join(Path("rtk"))
          .join(Path("tee"))
          .join(Path("123_go_test.log"));

  EXPECT_EQ(rtk::core::tee_file::detail::display_shell_path(path),
            "\"$HOME/Library/Application Support/rtk/tee/123_go_test.log\"");
}

TEST(tee_file, test_display_path_resolves_against_home_var) {
  // The shell expands `~` and `$HOME` against its own HOME, so the
  // hint must be relative to that, not to the OS profile folder.
  std::optional<PathBuf> home_opt = rtk::core::user_dirs::home();
  ASSERT_TRUE(home_opt.has_value()) << "test home";
  const PathBuf home = home_opt->join(Path("shell-home"));
  const PathBuf path = home.join(Path("rtk")).join(Path("tee")).join(Path("123_test.log"));
  rtk::core::user_env::with_path("HOME", std::optional<PathBuf>(home), [&] {
    EXPECT_EQ(rtk::core::tee_file::detail::display_path(path), "~/rtk/tee/123_test.log");
  });
}

TEST(tee_file, test_display_path_ignores_empty_home_var) {
  const PathBuf path("/opt/rtk/tee/123_test.log");
  rtk::core::user_env::with_vars({{"HOME", std::optional<std::string_view>("")}}, [&] {
    EXPECT_EQ(rtk::core::tee_file::detail::display_path(path), path.display());
  });
}

}  // namespace
