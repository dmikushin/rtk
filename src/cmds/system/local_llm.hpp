// Summarizes source files using heuristic analysis — no external model needed.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"
#include "core/filter.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace rtk::cmds::system::local_llm {

/// Heuristic-based code summarizer - no external model needed
rtk::Result<rtk::Unit> run(const rtk::Path& file, std::string_view model, bool force_download,
                           uint8_t verbose);

namespace detail {

// test-visible: private in Rust
struct CodeSummary {
  std::string line1;
  std::string line2;
};

// test-visible: private in Rust
CodeSummary analyze_code(std::string_view content, const rtk::core::filter::Language& lang);

}  // namespace detail

}  // namespace rtk::cmds::system::local_llm
