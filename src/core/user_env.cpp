// The environment variables rtk reads: rtk's own switches (`RTK_TEE=0`,
// `RTK_NO_TOML=1`, …), its path overrides (`RTK_DB_PATH`, …), and the agent,
// CI and tool variables it consults (`CLAUDE_CONFIG_DIR`, `CI`,
// `COMPOSER_BIN_DIR`, …). Paths are read through `user_dirs::env_path`, which
// resolves here.
//
// A test build does not read them from the process environment, which is the
// developer's shell: an exported `RTK_NO_TOML=1` would switch the TOML engine
// off under every test that expects it on, and an exported `CLAUDE_CONFIG_DIR`
// would point a test at their real settings. A test sets the ones it needs
// with `with_vars` or `with_path`, which hold them for the calling thread
// only, so tests running in parallel never see each other's.
//
// Reading one anywhere else bypasses that, so
// `test_isolation::only_user_dirs_resolves_user_locations` refuses it.

#include "core/user_env.hpp"

#include "compat/str.hpp"

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef RTK_TEST
#include <unordered_map>
#endif

namespace rtk::core::user_env {

/// The variable's value, `None` when it is unset or not valid UTF-8.
///
/// In a test build, only what the calling thread set.
std::optional<std::string> var(std::string_view name) {
#ifdef RTK_TEST
  // `var_os(name)?.into_string().ok()`: a value the thread did not set is None,
  // and so is one that is not UTF-8.
  std::optional<std::string> value = var_os(name);
  if (!value) return std::nullopt;
  if (!rtk::str::is_valid_utf8(*value)) return std::nullopt;
  return value;
#else
  // `std::env::var(name).ok()`: unset and not-UTF-8 both answer None.
  const char* value = std::getenv(std::string(name).c_str());
  if (value == nullptr) return std::nullopt;
  std::string bytes(value);
  if (!rtk::str::is_valid_utf8(bytes)) return std::nullopt;
  return bytes;
#endif
}

/// The variable's value as the platform holds it, `None` when it is unset.
///
/// In a test build, only what the calling thread set.
std::optional<std::string> var_os(std::string_view name) {
#ifdef RTK_TEST
  // `SET.with(|set| set.borrow().get(name).cloned())`
  const auto it = detail::SET.find(std::string(name));
  if (it == detail::SET.end()) return std::nullopt;
  return it->second;
#else
  // `std::env::var_os(name)`
  const char* value = std::getenv(std::string(name).c_str());
  if (value == nullptr) return std::nullopt;
  return std::string(value);
#endif
}

#ifdef RTK_TEST
/// `struct Restore`'s `Drop`: put the previous values back, in reverse, as the
/// Rust code drains the vector with `.rev()`.
detail::Restore::~Restore() {
  while (!previous_.empty()) {
    auto [name, previous] = std::move(previous_.back());
    previous_.pop_back();
    if (previous) {
      detail::SET.insert_or_assign(std::move(name), std::move(*previous));
    } else {
      detail::SET.erase(name);
    }
  }
}
#endif  // RTK_TEST

}  // namespace rtk::core::user_env
