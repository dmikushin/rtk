//! Summarizes project dependencies from lock files and manifests.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace rtk::cmds::system::deps {

inline constexpr size_t MAX_DEPS = rtk::core::truncate::CAP_WARNINGS;
// dev deps are secondary to prod — show fewer.
inline constexpr size_t MAX_DEV_DEPS = rtk::core::truncate::reduced(rtk::core::truncate::CAP_WARNINGS, 5);

/// Summarize project dependencies
rtk::Result<rtk::Unit> run(const rtk::Path& path, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
rtk::Result<std::string> summarize_cargo_str(const rtk::Path& path);

// test-visible: private in Rust (the test module wraps this one)
rtk::Result<std::string> summarize_package_json_str(const rtk::Path& path);

// test-visible: private in Rust
rtk::Result<std::string> summarize_requirements_str(const rtk::Path& path);

// test-visible: private in Rust
rtk::Result<std::string> summarize_pyproject_str(const rtk::Path& path);

// test-visible: private in Rust
rtk::Result<std::string> summarize_gomod_str(const rtk::Path& path);

}  // namespace detail

}  // namespace rtk::cmds::system::deps
