// Tests for src/cmds/system/deps.rs.
#include "cmds/system/deps.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <string>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"

namespace {

using rtk::cmds::system::deps::detail::summarize_package_json_str;

constexpr std::string_view PACKAGE_JSON =
    R"re({"name": "demo", "version": "1.0.0", "dependencies": {"left-pad": "^1.3.0"}})re";

std::string summarize(std::string_view content) {
  const rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const rtk::Path path = dir.path().join(rtk::Path("package.json"));
  rtk::fs::write(path, content).unwrap();
  return summarize_package_json_str(path).unwrap();
}

}  // namespace

TEST(deps, test_package_json_plain_parses) {
  const std::string out = summarize(PACKAGE_JSON);
  EXPECT_TRUE(rtk::str::contains(out, "demo @ 1.0.0"));
  EXPECT_TRUE(rtk::str::contains(out, "left-pad"));
}

TEST(deps, test_package_json_bom_parses) {
  const std::string bom = fmt::format("\xEF\xBB\xBF{}", std::string(PACKAGE_JSON));
  const std::string out = summarize(bom);
  EXPECT_EQ(out, summarize(PACKAGE_JSON));
}

TEST(deps, test_package_json_invalid_has_path_context) {
  const rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const rtk::Path path = dir.path().join(rtk::Path("package.json"));
  rtk::fs::write(path, "not json").unwrap();
  const rtk::Result<std::string> err = summarize_package_json_str(path);
  ASSERT_TRUE(err.is_err());
  EXPECT_TRUE(rtk::str::contains(err.error().to_string(), "package.json"));
}
