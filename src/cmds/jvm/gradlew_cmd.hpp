// Port of src/cmds/jvm/gradlew_cmd.rs — the Gradle wrapper filter.
//
// The filter functions are private in Rust but the file's own test module reaches them
// through `use super::*`, so they live in `namespace detail` (test-visible) and the entry
// point `run` stays in the module namespace.
#pragma once

#include "compat/result.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::jvm::gradlew_cmd {

/// Which filter wraps a `gradlew` invocation.
enum class GradlewTask {
  Build,
  Test,
  ConnectedTest,
  Lint,
  Dependencies,
  Other,
};

/// `pub fn run` — executes the gradle wrapper and filters its output.
rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
GradlewTask detect_task(const std::vector<std::string>& args);

// test-visible: private in Rust
bool filter_build_line(std::string_view line);

// test-visible: private in Rust
bool is_framework_frame(std::string_view trimmed);

// test-visible: private in Rust
std::string filter_test(std::string_view output);

// test-visible: private in Rust
std::string filter_connected(std::string_view output);

// test-visible: private in Rust
std::string filter_lint(std::string_view output);

// test-visible: private in Rust
std::string filter_dependencies(std::string_view output);

}  // namespace detail
}  // namespace rtk::cmds::jvm::gradlew_cmd
