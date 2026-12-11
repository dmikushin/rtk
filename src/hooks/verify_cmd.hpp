// Runs TOML filter inline tests to make sure filter rules work correctly.
#pragma once

#include "compat/result.hpp"

#include <optional>
#include <string>

namespace rtk::hooks::verify_cmd {

/// Run TOML filter inline tests.
///
/// - `filter`: if `Some`, only run tests for that filter name
/// - `require_all`: fail if any filter has no inline tests
Result<Unit> run(std::optional<std::string> filter, bool require_all);

}  // namespace rtk::hooks::verify_cmd
