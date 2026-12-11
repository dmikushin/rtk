// Tests for cmds/js/lint_cmd.cpp, translated from `#[cfg(test)] mod tests`
// in src/cmds/js/lint_cmd.rs. Inputs, assertions and assertion messages are the
// Rust ones.
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cmds/js/lint_cmd.hpp"
#include "compat/str.hpp"

namespace {

using rtk::cmds::js::lint_cmd::detail::compact_path;
using rtk::cmds::js::lint_cmd::detail::detect_linter;
using rtk::cmds::js::lint_cmd::detail::filter_eslint_json;
using rtk::cmds::js::lint_cmd::detail::filter_pylint_json;
using rtk::cmds::js::lint_cmd::detail::is_python_linter;
using rtk::cmds::js::lint_cmd::detail::named_runner;
using rtk::cmds::js::lint_cmd::detail::strip_pm_prefix;

std::vector<std::string> args(const std::vector<std::string_view>& values) {
  std::vector<std::string> out;
  for (std::string_view value : values) out.emplace_back(value);
  return out;
}

TEST(lint_cmd, test_filter_eslint_json) {
  const std::string json = R"([
            {
                "filePath": "/Users/test/project/src/utils.ts",
                "messages": [
                    {
                        "ruleId": "prefer-const",
                        "severity": 1,
                        "message": "Use const instead of let",
                        "line": 10,
                        "column": 5
                    },
                    {
                        "ruleId": "prefer-const",
                        "severity": 1,
                        "message": "Use const instead of let",
                        "line": 15,
                        "column": 5
                    }
                ],
                "errorCount": 0,
                "warningCount": 2
            },
            {
                "filePath": "/Users/test/project/src/api.ts",
                "messages": [
                    {
                        "ruleId": "@typescript-eslint/no-unused-vars",
                        "severity": 2,
                        "message": "Variable x is unused",
                        "line": 20,
                        "column": 10
                    }
                ],
                "errorCount": 1,
                "warningCount": 0
            }
        ])";

  const std::string result = filter_eslint_json(json);
  EXPECT_TRUE(rtk::str::contains(result, "ESLint:"));
  EXPECT_TRUE(rtk::str::contains(result, "prefer-const"));
  EXPECT_TRUE(rtk::str::contains(result, "no-unused-vars"));
  EXPECT_TRUE(rtk::str::contains(result, "src/utils.ts"));
}

TEST(lint_cmd, test_compact_path) {
  EXPECT_EQ(compact_path("/Users/foo/project/src/utils.ts"), "src/utils.ts");
  EXPECT_EQ(compact_path("C:\\Users\\project\\src\\api.ts"), "src/api.ts");
  EXPECT_EQ(compact_path("simple.ts"), "simple.ts");
}

TEST(lint_cmd, test_filter_pylint_json_no_issues) {
  const std::string output = "[]";
  const std::string result = filter_pylint_json(output);
  EXPECT_TRUE(rtk::str::contains(result, "Pylint"));
  EXPECT_TRUE(rtk::str::contains(result, "No issues found"));
}

TEST(lint_cmd, test_filter_pylint_json_with_issues) {
  const std::string json = R"([
            {
                "type": "warning",
                "module": "main",
                "obj": "",
                "line": 10,
                "column": 0,
                "path": "src/main.py",
                "symbol": "unused-variable",
                "message": "Unused variable 'x'",
                "message-id": "W0612"
            },
            {
                "type": "warning",
                "module": "main",
                "obj": "foo",
                "line": 15,
                "column": 4,
                "path": "src/main.py",
                "symbol": "unused-variable",
                "message": "Unused variable 'y'",
                "message-id": "W0612"
            },
            {
                "type": "error",
                "module": "utils",
                "obj": "bar",
                "line": 20,
                "column": 0,
                "path": "src/utils.py",
                "symbol": "undefined-variable",
                "message": "Undefined variable 'z'",
                "message-id": "E0602"
            }
        ])";

  const std::string result = filter_pylint_json(json);
  EXPECT_TRUE(rtk::str::contains(result, "3 issues"));
  EXPECT_TRUE(rtk::str::contains(result, "2 files"));
  EXPECT_TRUE(rtk::str::contains(result, "1 errors, 2 warnings"));
  EXPECT_TRUE(rtk::str::contains(result, "unused-variable (W0612)"));
  EXPECT_TRUE(rtk::str::contains(result, "undefined-variable (E0602)"));
  EXPECT_TRUE(rtk::str::contains(result, "main.py"));
  EXPECT_TRUE(rtk::str::contains(result, "utils.py"));
}

TEST(lint_cmd, test_strip_pm_prefix_npx) {
  EXPECT_EQ(strip_pm_prefix(args({"npx", "eslint", "src/"})), 1u);
}

TEST(lint_cmd, test_strip_pm_prefix_bunx) {
  EXPECT_EQ(strip_pm_prefix(args({"bunx", "eslint", "."})), 1u);
}

TEST(lint_cmd, test_strip_pm_prefix_pnpm_exec) {
  EXPECT_EQ(strip_pm_prefix(args({"pnpm", "exec", "eslint"})), 2u);
}

TEST(lint_cmd, test_strip_pm_prefix_none) {
  EXPECT_EQ(strip_pm_prefix(args({"eslint", "src/"})), 0u);
}

TEST(lint_cmd, test_strip_pm_prefix_empty) {
  EXPECT_EQ(strip_pm_prefix(args({})), 0u);
}

TEST(lint_cmd, test_detect_linter_eslint) {
  const auto [linter, explicit_] = detect_linter(args({"eslint", "src/"}));
  EXPECT_EQ(linter, "eslint");
  EXPECT_TRUE(explicit_);
}

TEST(lint_cmd, test_detect_linter_default_on_path) {
  const auto [linter, explicit_] = detect_linter(args({"src/"}));
  EXPECT_EQ(linter, "eslint");
  EXPECT_FALSE(explicit_);
}

TEST(lint_cmd, test_detect_linter_default_on_flag) {
  const auto [linter, explicit_] = detect_linter(args({"--max-warnings=0"}));
  EXPECT_EQ(linter, "eslint");
  EXPECT_FALSE(explicit_);
}

TEST(lint_cmd, test_detect_linter_after_npx_strip) {
  // Simulates: rtk lint npx eslint src/ → after strip_pm_prefix, args = ["eslint", "src/"]
  const std::vector<std::string> full_args = args({"npx", "eslint", "src/"});
  const size_t skip = strip_pm_prefix(full_args);
  const std::vector<std::string> effective(full_args.begin() + static_cast<std::ptrdiff_t>(skip),
                                           full_args.end());
  const auto [linter, unused] = detect_linter(effective);
  EXPECT_EQ(linter, "eslint");
}

TEST(lint_cmd, test_detect_linter_after_pnpm_exec_strip) {
  const std::vector<std::string> full_args = args({"pnpm", "exec", "biome", "check"});
  const size_t skip = strip_pm_prefix(full_args);
  const std::vector<std::string> effective(full_args.begin() + static_cast<std::ptrdiff_t>(skip),
                                           full_args.end());
  const auto [linter, unused] = detect_linter(effective);
  EXPECT_EQ(linter, "biome");
}

TEST(lint_cmd, test_is_python_linter) {
  EXPECT_TRUE(is_python_linter("ruff"));
  EXPECT_TRUE(is_python_linter("pylint"));
  EXPECT_TRUE(is_python_linter("mypy"));
  EXPECT_TRUE(is_python_linter("flake8"));
  EXPECT_TRUE(is_python_linter("sqlfluff"));
  EXPECT_FALSE(is_python_linter("eslint"));
  EXPECT_FALSE(is_python_linter("biome"));
  EXPECT_FALSE(is_python_linter("unknown"));
}

TEST(lint_cmd, test_named_runner_recovers_the_stripped_prefix) {
  const std::vector<std::string> first = args({"bunx", "eslint", "."});
  const size_t first_skip = strip_pm_prefix(first);
  EXPECT_EQ(named_runner(first, first_skip), std::optional<std::string_view>("bunx"));

  const std::vector<std::string> second = args({"pnpm", "exec", "eslint"});
  const size_t second_skip = strip_pm_prefix(second);
  EXPECT_EQ(named_runner(second, second_skip), std::optional<std::string_view>("pnpm"));

  const std::vector<std::string> third = args({"eslint", "src"});
  const size_t third_skip = strip_pm_prefix(third);
  EXPECT_EQ(named_runner(third, third_skip), std::nullopt);
}

}  // namespace
