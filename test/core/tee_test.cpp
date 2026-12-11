// Tests for core/tee.cpp, translated from src/core/tee.rs's `mod tests`.

#include "core/tee.hpp"

#include "compat/fs.hpp"
#include "core/retriever.hpp"
#include "core/user_env.hpp"

#include <gtest/gtest.h>

#include <fcntl.h>
#include <unistd.h>

#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace {

using rtk::core::retriever::RecoveryMode;
using rtk::core::retriever::RetrieverConfig;

/// tempfile::TempDir: a throwaway directory removed on destruction.
class TempDir {
 public:
  TempDir() {
    char tmpl[] = "/tmp/rtk-tee-test-XXXXXX";
    const char* made = ::mkdtemp(tmpl);
    if (!made) rtk::panic("mkdtemp failed");
    path_ = made;
  }
  ~TempDir() { (void)rtk::fs::remove_dir_all(rtk::Path(path_)); }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  rtk::Path path() const { return rtk::Path(path_); }

 private:
  std::string path_;
};

TEST(tee, test_disabled_env_emits_nothing) {
  const std::string big(1000, 'x');
  auto [hint, forced, tail] = rtk::core::user_env::with_vars(
      {{"RTK_RECALL", std::optional<std::string_view>("0")}}, [&] {
        return std::tuple{rtk::core::tee::tee_and_hint(big, "cmd", 1),
                          rtk::core::tee::force_tee_hint(big, "cmd"),
                          rtk::core::tee::force_tee_tail_hint(big, "cmd", 5)};
      });
  ASSERT_FALSE(hint.has_value()) << "disabled must never emit tokens";
  ASSERT_FALSE(forced.has_value());
  ASSERT_FALSE(tail.has_value());
}

TEST(tee, test_sqlite_never_stores_a_successful_run) {
  TempDir dir;
  RetrieverConfig cfg;
  cfg.database_path = dir.path().join(rtk::Path("s.db"));
  cfg.tee_on_success = true;
  const std::string big(1000, 'x');
  ASSERT_FALSE(rtk::core::tee::detail::tee_and_hint_with(RecoveryMode::Sqlite, cfg, big, "cmd", 0)
                   .has_value())
      << "the sqlite store only records failures and truncations";
  ASSERT_FALSE(dir.path().join(rtk::Path("s.db")).exists());
}

TEST(tee, test_tee_mode_honors_legacy_always) {
  TempDir dir;
  RetrieverConfig base;
  base.tee_directory = dir.path();
  base.database_path = dir.path().join(rtk::Path("s.db"));
  const std::string big(1000, 'x');
  ASSERT_FALSE(rtk::core::tee::detail::tee_and_hint_with(RecoveryMode::Tee, base, big, "cmd", 0)
                   .has_value())
      << "failures-only is the legacy default";
  RetrieverConfig always = base;
  always.tee_on_success = true;
  ASSERT_TRUE(rtk::core::tee::detail::tee_and_hint_with(RecoveryMode::Tee, always, big, "cmd", 0)
                  .has_value())
      << "legacy always still archives successful runs";
}

TEST(tee, test_tee_and_hint_skips_success) {
  const std::string big(1000, 'x');
  const RetrieverConfig cfg;
  ASSERT_FALSE(
      rtk::core::tee::detail::tee_and_hint_with(RecoveryMode::Sqlite, cfg, big, "cmd", 0).has_value());
}

TEST(tee, test_tee_and_hint_skips_tiny_failure) {
  ASSERT_FALSE(rtk::core::tee::tee_and_hint("tiny", "cmd", 1).has_value());
}

TEST(tee, test_force_tee_hint_skips_empty) {
  ASSERT_FALSE(rtk::core::tee::force_tee_hint("", "cmd").has_value());
}

TEST(tee, test_force_tee_tail_hint_skips_empty) {
  ASSERT_FALSE(rtk::core::tee::force_tee_tail_hint("", "cmd", 5).has_value());
}

}  // namespace
