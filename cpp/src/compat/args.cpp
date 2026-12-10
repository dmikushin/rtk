#include "compat/args.hpp"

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

}  // namespace rtk::env
