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
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef RTK_TEST
#include <unordered_map>
#endif

namespace rtk::core::user_env {

/// The variable's value, `None` when it is unset or not valid UTF-8.
///
/// In a test build, only what the calling thread set.
std::optional<std::string> var(std::string_view name);

/// The variable's value as the platform holds it, `None` when it is unset.
///
/// In a test build, only what the calling thread set.
std::optional<std::string> var_os(std::string_view name);

#ifdef RTK_TEST
namespace detail {

/// `OsString::from(v)` / `v.as_ref().to_owned()`: the bytes of anything the
/// call sites pass as a value (std::string, a literal, rtk::Path, or a pointer
/// to one as `Some(&path)` passes `&Path`).
template <typename P>
std::string to_os_string(const P& v) {
  if constexpr (std::is_pointer_v<P>) {
    return to_os_string(*v);
  } else if constexpr (std::is_convertible_v<const P&, std::string_view>) {
    return std::string(std::string_view(v));
  } else {
    return std::string(v);
  }
}

/// The per-thread `SET`: what `with_vars` and `with_path` installed.
inline thread_local std::unordered_map<std::string, std::string> SET;

/// The `struct Restore` of `set_while`: puts the previous values back when it
/// goes out of scope, so `f`'s panic unwinds through it too as Rust's does.
struct Restore {
  explicit Restore(std::vector<std::pair<std::string, std::optional<std::string>>> prev)
      : previous_(std::move(prev)) {}
  Restore(Restore&&) = default;
  Restore& operator=(Restore&&) = default;
  Restore(const Restore&) = delete;
  Restore& operator=(const Restore&) = delete;
  ~Restore();

 private:
  std::vector<std::pair<std::string, std::optional<std::string>>> previous_;
};

/// The body of [`with_vars`] and [`with_path`]: install `vars` on this thread
/// and run `f`, undoing the install when it returns or panics.
template <typename R, typename F>
R set_while(std::vector<std::pair<std::string, std::optional<std::string>>> vars, F&& f) {
  std::vector<std::pair<std::string, std::optional<std::string>>> previous;
  previous.reserve(vars.size());
  for (auto& [name, value] : vars) {
    auto it = SET.find(name);
    if (value) {
      std::optional<std::string> was;
      if (it != SET.end()) {
        was = it->second;
        it->second = *value;
      } else {
        SET.emplace(name, *value);
      }
      previous.emplace_back(std::move(name), std::move(was));
    } else {
      std::optional<std::string> was;
      if (it != SET.end()) {
        was = it->second;
        SET.erase(it);
      }
      previous.emplace_back(std::move(name), std::move(was));
    }
  }
  Restore restore(std::move(previous));
  return static_cast<F&&>(f)();
}

}  // namespace detail

/// Run `f` with each variable set, or unset for `None`, as [`var`] and
/// [`var_os`] see it on this thread. The previous values come back when `f`
/// returns or panics.
template <typename F>
auto with_vars(const std::vector<std::pair<std::string_view, std::optional<std::string_view>>>& vars,
               F f) -> std::invoke_result_t<F&> {
  std::vector<std::pair<std::string, std::optional<std::string>>> vars_os;
  vars_os.reserve(vars.size());
  for (const auto& [name, value] : vars) {
    vars_os.emplace_back(std::string(name),
                         value ? std::optional<std::string>(std::string(*value)) : std::nullopt);
  }
  return detail::set_while<std::invoke_result_t<F&>>(std::move(vars_os), std::move(f));
}

/// [`with_vars`] for one variable holding a path.
template <typename P, typename F>
auto with_path(std::string_view name, std::optional<P> value, F f) -> std::invoke_result_t<F&> {
  std::vector<std::pair<std::string, std::optional<std::string>>> vars_os;
  vars_os.emplace_back(std::string(name), value ? std::optional<std::string>(detail::to_os_string(*value))
                                                : std::nullopt);
  return detail::set_while<std::invoke_result_t<F&>>(std::move(vars_os), std::move(f));
}
#endif  // RTK_TEST

}  // namespace rtk::core::user_env
