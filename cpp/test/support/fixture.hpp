// include_str!("../../tests/fixtures/x") in a Rust test is
// rtk::test::fixture("tests/fixtures/x"): the path relative to the repository
// root, read at run time (panics when missing, as a missing include_str! fails
// the build).
#pragma once

#include <string>
#include <string_view>

namespace rtk::test {
std::string fixture(std::string_view path_from_repo_root);
}
