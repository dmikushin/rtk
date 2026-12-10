// Local-only, opaque identifiers for RTK invocations and recall emissions.

#include "core/invocation.hpp"

#include <fmt/format.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// `getrandom::fill`: getrandom(2) on Linux, getentropy(2) on macOS, which is
// what the crate uses there.
#ifdef __linux__
#include <sys/random.h>
#else
#include <unistd.h>
#endif

namespace rtk::core::invocation {

/// `INVOCATION_ID` (`OnceLock<Option<String>>`); `get_or_init` is the
/// function-local static `current` initialises on its first call.
namespace {

std::optional<std::string>& invocation_id() {
  static std::optional<std::string> ID = new_id();  // `OnceLock::get_or_init(new_id)`
  return ID;
}

}  // namespace

std::optional<std::string> new_id() {
  std::array<uint8_t, 16> bytes{};
  // `getrandom::fill(&mut bytes).ok()?`
#ifdef __linux__
  if (::getrandom(bytes.data(), bytes.size(), 0) != static_cast<ssize_t>(bytes.size())) {
    return std::nullopt;
  }
#else
  if (::getentropy(bytes.data(), bytes.size()) != 0) {
    return std::nullopt;
  }
#endif
  std::string out;
  out.reserve(bytes.size() * 2);
  for (const uint8_t byte : bytes) {
    out.append(fmt::format("{:02x}", static_cast<unsigned>(byte)));
  }
  return out;
}

std::optional<std::string_view> current() {
  // `INVOCATION_ID.get_or_init(new_id).as_deref()`
  const std::optional<std::string>& id = invocation_id();
  if (!id) return std::nullopt;
  return std::string_view(*id);
}

}  // namespace rtk::core::invocation
