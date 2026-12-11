// Runs TOML filter inline tests to make sure filter rules work correctly.

#include "hooks/verify_cmd.hpp"

#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/toml_filter.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rtk::hooks::verify_cmd {

/// Run TOML filter inline tests.
///
/// - `filter`: if `Some`, only run tests for that filter name
/// - `require_all`: fail if any filter has no inline tests
Result<Unit> run(std::optional<std::string> filter, bool require_all) {
  std::optional<std::string_view> filter_view;
  if (filter) filter_view = *filter;
  rtk::core::toml_filter::VerifyResults results =
      rtk::core::toml_filter::run_filter_tests(filter_view);

  size_t total = results.outcomes.size();
  size_t passed = 0;
  for (const auto& o : results.outcomes) {
    if (o.passed) ++passed;
  }
  size_t failed = total - passed;

  // Print failures with details
  for (const auto& outcome : results.outcomes) {
    if (!outcome.passed) {
      rtk::io::eprintln("FAIL [{}] {}\n  expected: {}\n  actual:   {}", outcome.filter_name,
                        outcome.test_name, rtk::str::debug(outcome.expected),
                        rtk::str::debug(outcome.actual));
    }
  }

  if (total == 0) {
    rtk::io::println("No inline tests found.");
  } else {
    rtk::io::println("{}/{} tests passed", passed, total);
  }

  if (require_all && !results.filters_without_tests.empty()) {
    for (const auto& name : results.filters_without_tests) {
      rtk::io::eprintln("MISSING tests for filter: {}", name);
    }
    RTK_BAIL("{} filter(s) have no inline tests (use --require-all in CI)",
             results.filters_without_tests.size());
  }

  if (failed > 0) {
    RTK_BAIL("{} test(s) failed", failed);
  }

  return rtk::Ok();
}

}  // namespace rtk::hooks::verify_cmd
