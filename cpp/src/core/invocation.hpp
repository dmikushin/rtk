// Local-only, opaque identifiers for RTK invocations and recall emissions.
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace rtk::core::invocation {

std::optional<std::string> new_id();

std::optional<std::string_view> current();

}  // namespace rtk::core::invocation
