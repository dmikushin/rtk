// Tests for cpp/src/core/user_env.cpp, ported from `#[cfg(test)] mod tests` in
// src/core/user_env.rs. Only a test build has these functions, so the whole
// file follows RTK_TEST as the Rust `mod tests` follows `cfg(test)`.
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <thread>

#include <cstdlib>

#include "compat/str.hpp"
#include "core/user_env.hpp"

#ifdef RTK_TEST
TEST(UserEnv, the_process_environment_is_not_read) {
  // Any variable the process has: a test build that fell back to the
  // process environment would see it.
  extern char** environ;
  std::optional<std::string> name;
  for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
    std::string entry(*e);
    const std::size_t eq = entry.find('=');
    if (eq == std::string::npos) continue;
    std::string candidate = entry.substr(0, eq);
    if (rtk::str::is_valid_utf8(candidate)) {
      name = std::move(candidate);
      break;
    }
  }
  if (!name) return;  // `let Some(name) = .. else { return; }`
  EXPECT_EQ(rtk::core::user_env::var_os(*name), std::nullopt) << *name << " leaked through";
}

TEST(UserEnv, values_nest_and_come_back) {
  rtk::core::user_env::with_vars({{"RTK_X", "1"}}, [] {
    EXPECT_EQ(rtk::core::user_env::var("RTK_X"), std::optional<std::string>("1"));
    rtk::core::user_env::with_vars({{"RTK_X", std::nullopt}, {"RTK_Y", "2"}}, [] {
      EXPECT_EQ(rtk::core::user_env::var("RTK_X"), std::nullopt);
      EXPECT_EQ(rtk::core::user_env::var("RTK_Y"), std::optional<std::string>("2"));
    });
    EXPECT_EQ(rtk::core::user_env::var("RTK_X"), std::optional<std::string>("1"));
    EXPECT_EQ(rtk::core::user_env::var("RTK_Y"), std::nullopt);
  });
  EXPECT_EQ(rtk::core::user_env::var("RTK_X"), std::nullopt);
}

TEST(UserEnv, another_thread_does_not_see_them) {
  rtk::core::user_env::with_path("RTK_X", std::optional<std::string>("/somewhere"), [] {
    EXPECT_TRUE(rtk::core::user_env::var_os("RTK_X").has_value());
    std::optional<std::string> seen;
    std::thread t([&seen] { seen = rtk::core::user_env::var_os("RTK_X"); });
    t.join();
    EXPECT_EQ(seen, std::nullopt);
  });
}
#endif  // RTK_TEST
