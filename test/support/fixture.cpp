#include "support/fixture.hpp"

#include "compat/result.hpp"

#include <fstream>
#include <sstream>

namespace rtk::test {

std::string fixture(std::string_view path_from_repo_root) {
  std::string path = std::string(RTK_SOURCE_ROOT) + "/" + std::string(path_from_repo_root);
  std::ifstream in(path, std::ios::binary);
  if (!in) rtk::panic("fixture not found: " + path);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

}  // namespace rtk::test
