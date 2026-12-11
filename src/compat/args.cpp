#include "compat/args.hpp"

#include <cstddef>
#include <cstring>
#include <string>

extern char** environ;

namespace rtk::env {
namespace {
std::vector<std::string>& storage() {
  static std::vector<std::string> v;
  return v;
}
}  // namespace

void set_args(int argc, char** argv) {
  auto& v = storage();
  v.assign(argv, argv + argc);
}

const std::vector<std::string>& args() { return storage(); }

// std::env::vars: Rust's `vars()` walks the same table `var_os` reads, so this is an
// `environ` walk — the environment is this process's own, and `compat/` is Rust's std, the
// layer the source scan excludes.
std::vector<std::pair<std::string, std::string>> vars() {
  std::vector<std::pair<std::string, std::string>> out;
  for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
    const char* entry = *e;
    const char* eq = std::strchr(entry, '=');
    if (eq == nullptr) continue;
    out.emplace_back(std::string(entry, static_cast<size_t>(eq - entry)), std::string(eq + 1));
  }
  return out;
}

}  // namespace rtk::env
