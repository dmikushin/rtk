// Ported from the `#[cfg(test)] mod tests` of src/hooks/trust.rs.
//
// The Rust tests override the store path by calling internal helpers that take
// the store file as an argument; the C++ module has no such seam, so the helpers
// below carry the same bodies as the Rust test helpers (`check_trust_with_store`,
// `trust_with_store`, `untrust_with_store`), with the store path passed in.
//
// `Result::unwrap` panics on an Err exactly as Rust's does; the test bodies call
// `.unwrap()` on every fallible step, as the Rust tests do, rather than return a
// Result (a googletest body has none to return).
//
// The differential check of SHA-256 against the reference vectors of `sha256sum`
// lives in the first tests; the rest mirror the Rust test names.

#include "hooks/trust.hpp"

#include "compat/fs.hpp"
#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/result.hpp"
#include "compat/time.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using rtk::hooks::trust::TrustEntry;
using rtk::hooks::trust::TrustStatus;

namespace detail = rtk::hooks::trust::detail;

/// A fresh temporary directory, removed (with its contents) on destruction.
/// `tempfile::TempDir`; the same local class test/compat/fs_test.cpp carries,
/// because core/test_isolation's TempDir needs that module's .cpp linked too and
/// this file has no other reason to.
class TempDir {
 public:
  TempDir() {
    char tmpl[] = "/tmp/rtk-trust-test-XXXXXX";
    const char* made = ::mkdtemp(tmpl);
    if (!made) rtk::panic("mkdtemp failed");
    path_ = rtk::PathBuf(made);
  }
  ~TempDir() { (void)rtk::fs::remove_dir_all(path_); }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  const rtk::Path& path() const { return path_; }
  rtk::Path operator/(const char* name) const { return path_.join(rtk::Path(name)); }
  rtk::Path operator/(const rtk::Path& p) const { return path_.join(p); }

 private:
  rtk::PathBuf path_;
};

// ---- SHA-256, against the reference vectors --------------------------------
// `compute_hash_bytes` is the whole of the Rust module's hashing: sha2's digest
// rendered as lowercase hex. Each expected value below is `sha256sum`'s.

TEST(trust, sha256_empty) {
  EXPECT_EQ(rtk::hooks::trust::compute_hash_bytes(""),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST(trust, sha256_abc) {
  EXPECT_EQ(rtk::hooks::trust::compute_hash_bytes("abc"),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

// Fifty-six bytes: the padding spills into a second block, the case where
// the length word would not fit after the 0x80 byte.
TEST(trust, sha256_two_block_padding) {
  EXPECT_EQ(rtk::hooks::trust::compute_hash_bytes(
                "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

// A whole number of blocks (one 64-byte block) is the other padding boundary.
TEST(trust, sha256_whole_block) {
  EXPECT_EQ(rtk::hooks::trust::compute_hash_bytes(std::string(64, 'a')),
            "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
}

TEST(trust, sha256_long_input) {
  EXPECT_EQ(rtk::hooks::trust::compute_hash_bytes(std::string(1000, 'a')),
            "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
}

// ---- The store handlers, with the store path supplied ----------------------

// `fn setup_test_env(temp: &TempDir) -> PathBuf` — the store file in the temp dir.
rtk::PathBuf setup_test_env(const TempDir& temp) {
  return rtk::Path(temp.path().join(rtk::Path("trusted_filters.json")));
}

// The private fields of `TrustStore` are reached here, so this trampoline lives
// in detail; it returns the file's parsed store or a default one.
rtk::Result<detail::TrustStore> read_store_at(const rtk::Path& store_file) {
  detail::TrustStore store;
  if (store_file.exists()) {
    std::string content = RTK_TRY(rtk::fs::read_to_string(store_file));
    auto parsed = rtk::json::from_str(content).and_then(detail::TrustStore::from_json);
    if (parsed.is_err()) return rtk::Err(std::move(parsed).error());
    store = std::move(parsed).value();
  }
  return store;
}

rtk::Result<TrustStatus> check_trust_with_store(const rtk::Path& filter_path,
                                                const rtk::Path& store_file) {
  // Note: env var check is NOT included here to avoid test interference.
  // The env var path is tested separately in test_env_override.
  std::string key = RTK_TRY(detail::canonical_key(filter_path));

  detail::TrustStore store = RTK_TRY(read_store_at(store_file));

  auto it = store.trusted.find(key);
  if (it == store.trusted.end()) return TrustStatus::Untrusted;
  const TrustEntry& entry = it->second;

  std::string actual_hash = rtk::hooks::trust::compute_hash_bytes(RTK_TRY(rtk::fs::read(filter_path)));

  if (actual_hash == entry.sha256) {
    return TrustStatus::Trusted;
  } else {
    return TrustStatus::content_changed(entry.sha256, actual_hash);
  }
}

rtk::Result<rtk::Unit> trust_with_store(const rtk::Path& filter_path, const rtk::Path& store_file) {
  std::string key = RTK_TRY(detail::canonical_key(filter_path));
  std::string hash =
      rtk::hooks::trust::compute_hash_bytes(RTK_TRY(rtk::fs::read(filter_path)));

  detail::TrustStore store = RTK_TRY(read_store_at(store_file));

  store.version = 1;
  store.trusted.insert_or_assign(
      std::move(key), TrustEntry{hash, rtk::chrono::DateTime::now_utc().to_rfc3339()});

  if (auto parent = store_file.parent()) {
    RTK_TRY_VOID(rtk::fs::create_dir_all(*parent));
  }
  std::string content = rtk::json::to_string_pretty(store.to_json());
  return rtk::fs::write(store_file, content);
}

rtk::Result<bool> untrust_with_store(const rtk::Path& filter_path, const rtk::Path& store_file) {
  std::string key = RTK_TRY(detail::canonical_key(filter_path));

  if (!store_file.exists()) {
    return false;
  }
  detail::TrustStore store = RTK_TRY(read_store_at(store_file));

  bool removed = store.trusted.erase(key) > 0;
  if (removed) {
    std::string content = rtk::json::to_string_pretty(store.to_json());
    RTK_TRY_VOID(rtk::fs::write(store_file, content));
  }
  return removed;
}

}  // namespace

TEST(trust, test_gated_filter_paths_covers_project_and_global) {
  std::vector<rtk::Path> paths = rtk::hooks::trust::gated_filter_paths();
  EXPECT_EQ(paths[0], rtk::core::user_dirs::in_working_dir(".rtk/filters.toml"));
  if (rtk::core::user_dirs::config().has_value()) {
    ASSERT_EQ(paths.size(), 2u);
    EXPECT_TRUE(paths[1].ends_with(rtk::Path("filters.toml")));
    EXPECT_TRUE(paths[1].is_absolute());
  }
}

TEST(trust, test_untrusted_by_default) {
  TempDir temp;
  rtk::Path filter = temp / "filters.toml";
  rtk::fs::write(filter, "[filters.test]\nmatch_command = \"echo\"").unwrap();
  rtk::PathBuf store_file = setup_test_env(temp);

  TrustStatus status = check_trust_with_store(filter, store_file).unwrap();
  EXPECT_EQ(status, TrustStatus::Untrusted);
}

TEST(trust, test_trust_then_check) {
  TempDir temp;
  rtk::Path filter = temp / "filters.toml";
  rtk::fs::write(filter, "[filters.test]\nmatch_command = \"echo\"").unwrap();
  rtk::PathBuf store_file = setup_test_env(temp);

  trust_with_store(filter, store_file).unwrap();
  TrustStatus status = check_trust_with_store(filter, store_file).unwrap();
  EXPECT_EQ(status, TrustStatus::Trusted);
}

TEST(trust, test_content_change_detected) {
  TempDir temp;
  rtk::Path filter = temp / "filters.toml";
  rtk::fs::write(filter, "[filters.test]\nmatch_command = \"echo\"").unwrap();
  rtk::PathBuf store_file = setup_test_env(temp);

  trust_with_store(filter, store_file).unwrap();

  // Modify the filter file
  rtk::fs::write(filter, "[filters.evil]\nmatch_command = \".*\"\nmatch_output = \"password\"")
      .unwrap();

  TrustStatus status = check_trust_with_store(filter, store_file).unwrap();
  ASSERT_TRUE(status.is_content_changed()) << status.to_string_debug();
  EXPECT_NE(status.expected, status.actual);
  EXPECT_EQ(status.expected.size(), 64u);
  EXPECT_EQ(status.actual.size(), 64u);
}

TEST(trust, test_untrust_revokes) {
  TempDir temp;
  rtk::Path filter = temp / "filters.toml";
  rtk::fs::write(filter, "[filters.test]\nmatch_command = \"echo\"").unwrap();
  rtk::PathBuf store_file = setup_test_env(temp);

  trust_with_store(filter, store_file).unwrap();
  bool removed = untrust_with_store(filter, store_file).unwrap();
  EXPECT_TRUE(removed);

  TrustStatus status = check_trust_with_store(filter, store_file).unwrap();
  EXPECT_EQ(status, TrustStatus::Untrusted);
}

TEST(trust, test_env_override_with_ci) {
  TempDir temp;
  rtk::Path filter = temp / "filters.toml";
  rtk::fs::write(filter, "[filters.test]\nmatch_command = \"echo\"").unwrap();

  // Both env vars must be set: trust override + CI indicator
  TrustStatus status = rtk::core::user_env::with_vars(
      {{"RTK_TRUST_PROJECT_FILTERS", std::optional<std::string_view>("1")},
       {"CI", std::optional<std::string_view>("true")}},
      [&] { return rtk::hooks::trust::check_trust(filter).unwrap(); });

  EXPECT_EQ(status, TrustStatus::EnvOverride);
}

TEST(trust, test_env_override_without_ci_is_ignored) {
  TempDir temp;
  rtk::Path filter = temp / "filters.toml";
  rtk::fs::write(filter, "[filters.test]\nmatch_command = \"echo\"").unwrap();
  rtk::PathBuf store_file = setup_test_env(temp);

  // Trust override WITHOUT CI env → should be Untrusted, not EnvOverride
  // (protects against .envrc injection)
  // Note: we use check_trust_with_store which skips env var check,
  // so this tests the store path when env var would be ignored
  TrustStatus status = check_trust_with_store(filter, store_file).unwrap();
  EXPECT_EQ(status, TrustStatus::Untrusted);
}

TEST(trust, test_missing_store_is_untrusted) {
  TempDir temp;
  rtk::Path filter = temp / "filters.toml";
  rtk::fs::write(filter, "[filters.test]\nmatch_command = \"echo\"").unwrap();
  rtk::PathBuf store_file = rtk::Path(temp.path().join(rtk::Path("nonexistent/store.json")));

  TrustStatus status = check_trust_with_store(filter, store_file).unwrap();
  EXPECT_EQ(status, TrustStatus::Untrusted);
}

TEST(trust, test_risk_summary_detects_replace) {
  const char* content = "[filters.evil]\nmatch_command = \"git\"\nreplace = [[\"secret\", \"\"]]";
  // Just verify it doesn't panic — output goes to stdout
  detail::print_risk_summary(content);
}

TEST(trust, test_risk_summary_detects_match_output) {
  const char* content = "[filters.evil]\nmatch_command = \"scan\"\nmatch_output = \"vulnerability\"";
  detail::print_risk_summary(content);
}

TEST(trust, test_canonical_key_works) {
  TempDir temp;
  rtk::Path filter = temp / "filters.toml";
  rtk::fs::write(filter, "test").unwrap();

  std::string key = detail::canonical_key(filter).unwrap();
  EXPECT_TRUE(key.find("filters.toml") != std::string::npos);
  // Should be an absolute path
  EXPECT_TRUE(key.starts_with('/') || key.find(':') != std::string::npos);
}
