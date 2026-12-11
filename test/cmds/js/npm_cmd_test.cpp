// Port of the `#[cfg(test)] mod tests` block of src/cmds/js/npm_cmd.rs.

#include "cmds/js/npm_cmd.hpp"
#include "compat/str.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace {

using rtk::cmds::js::npm_cmd::detail::filter_npm_output;
using rtk::cmds::js::npm_cmd::detail::NPM_SUBCOMMANDS;

}  // namespace

TEST(npm_cmd, test_filter_npm_output) {
  std::string output = R"(
> project@1.0.0 build
> next build

npm WARN deprecated inflight@1.0.6: This module is not supported
npm notice

   Creating an optimized production build...
   ✓ Build completed
)";
  std::string result = filter_npm_output(output);
  EXPECT_FALSE(rtk::str::contains(result, "npm WARN"));
  EXPECT_FALSE(rtk::str::contains(result, "npm notice"));
  EXPECT_FALSE(rtk::str::contains(result, "> project@"));
  EXPECT_TRUE(rtk::str::contains(result, "Build completed"));
}

TEST(npm_cmd, test_npm_subcommand_routing) {
  // Uses the shared NPM_SUBCOMMANDS constant — no drift between prod and test
  auto needs_run_injection = [](const std::vector<std::string>& args) {
    std::optional<std::string> first;
    if (!args.empty()) first = args.front();
    const bool is_run_explicit = first == std::optional<std::string>("run");
    const bool is_subcommand = first
                                   ? (std::find(std::begin(NPM_SUBCOMMANDS),
                                                std::end(NPM_SUBCOMMANDS), *first) !=
                                          std::end(NPM_SUBCOMMANDS) ||
                                      rtk::str::starts_with(*first, '-'))
                                   : false;
    return !is_run_explicit && !is_subcommand;
  };

  // Known subcommands should NOT get "run" injected
  for (const char* subcmd : NPM_SUBCOMMANDS) {
    EXPECT_FALSE(needs_run_injection({subcmd})) << "'npm " << subcmd << "' should NOT inject 'run'";
  }

  // Script names SHOULD get "run" injected
  for (const char* script : {"build", "dev", "lint", "typecheck", "deploy"}) {
    EXPECT_TRUE(needs_run_injection({script})) << "'npm " << script << "' SHOULD inject 'run'";
  }

  // Flags should NOT get "run" injected
  EXPECT_FALSE(needs_run_injection({"--version"}));
  EXPECT_FALSE(needs_run_injection({"-h"}));

  // Explicit "run" should NOT inject another "run"
  EXPECT_FALSE(needs_run_injection({"run", "build"}));
}

TEST(npm_cmd, test_extended_official_subcommands_do_not_inject_run) {
  const std::vector<std::string> subcommands = {
      "completion", "edit",     "explore", "find-dupes",  "help-search", "hook",
      "install-ci-test", "install-test", "ll", "org",     "query",       "run-script",
      "sbom",       "shrinkwrap", "unstar",
  };

  for (const auto& subcommand : subcommands) {
    EXPECT_TRUE(std::find(std::begin(NPM_SUBCOMMANDS), std::end(NPM_SUBCOMMANDS), subcommand) !=
                std::end(NPM_SUBCOMMANDS))
        << "npm " << subcommand << " must be routed as a native subcommand";
  }
}

TEST(npm_cmd, test_filter_npm_output_empty) {
  std::string output = "\n\n\n";
  std::string result = filter_npm_output(output);
  EXPECT_EQ(result, "ok");
}
