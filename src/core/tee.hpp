//! Recovery-hint dispatch — routes to the sqlite store or legacy tee per `[retriever] mode`.
//
// Declared in the Rust file's order. Nothing here is generic, so this header
// holds declarations only; `active`, `store_hint` and `tee_and_hint_with` are
// private and stay in the .cpp, except `tee_and_hint_with`, which this file's
// own test module reaches through `use super::*` and which is therefore
// declared in `detail`.
#pragma once

#include "core/config.hpp"
#include "core/retriever.hpp"
#include "core/tee_file.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace rtk::core::tee {

// `pub(crate) use crate::core::retriever::MIN_FAILURE_BYTES as MIN_TEE_SIZE;`
//
// A C++ using-declaration cannot rename, and both names must resolve, so the
// re-export is a second compile-time constant with the same value: a
// `constexpr` has no identity, so `MIN_TEE_SIZE == MIN_FAILURE_BYTES` always.
inline constexpr size_t MIN_TEE_SIZE = rtk::core::retriever::MIN_FAILURE_BYTES;

namespace detail {

/// `fn active() -> Option<(RecoveryMode, RetrieverConfig)>` — private, reached
/// only by `tee_and_hint`, `force_tee_hint` and `force_tee_tail_hint`: .cpp.

/// `fn store_hint(cfg, content, slug, exit_code) -> Option<String>` — private,
/// reached only by `tee_and_hint_with` and `force_tee_hint`: .cpp.

/// Takes the resolved mode and config so tests never reach `Config::load()`,
/// mirroring `hooks::rewrite_cmd::evaluate_with_verdict` (#3146).
// test-visible: private in Rust
std::optional<std::string> tee_and_hint_with(rtk::core::retriever::RecoveryMode mode,
                                             const rtk::core::retriever::RetrieverConfig& cfg,
                                             std::string_view raw, std::string_view command_slug,
                                             int32_t exit_code);

}  // namespace detail

std::optional<std::string> tee_and_hint(std::string_view raw, std::string_view command_slug,
                                        int32_t exit_code);

std::optional<std::string> force_tee_hint(std::string_view content, std::string_view command_slug);

std::optional<std::string> force_tee_tail_hint(std::string_view content,
                                               std::string_view command_slug, size_t line_offset);

}  // namespace rtk::core::tee
