//! Recovery-hint dispatch — routes to the sqlite store or legacy tee per `[retriever] mode`.

#include "core/tee.hpp"

#include "core/config.hpp"
#include "core/retriever.hpp"
#include "core/tee_file.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace rtk::core::tee {

namespace {

using Active = std::optional<std::pair<rtk::core::retriever::RecoveryMode,
                                       rtk::core::retriever::RetrieverConfig>>;

Active active() {
  if (rtk::core::retriever::recovery_disabled_by_env()) {
    return std::nullopt;
  }
  // `match Config::load().ok().map(|c| (c.retriever.mode, c.retriever))`
  Active some;
  rtk::Result<rtk::core::config::Config> loaded = rtk::core::config::Config::load();
  if (loaded) {
    const rtk::core::retriever::RetrieverConfig& retriever = loaded.value().retriever;
    some = std::pair<rtk::core::retriever::RecoveryMode, rtk::core::retriever::RetrieverConfig>(
        retriever.mode, retriever);
  }
  // Some((RecoveryMode::Disabled, _)) | None => None, some => some
  if (!some || some->first == rtk::core::retriever::RecoveryMode::Disabled) {
    return std::nullopt;
  }
  return some;
}

std::optional<std::string> store_hint(const rtk::core::retriever::RetrieverConfig& cfg,
                                      std::string_view content, std::string_view slug,
                                      std::optional<int32_t> exit_code) {
  rtk::core::retriever::Stored stored =
      rtk::core::retriever::store(cfg, content, slug, exit_code, 1);
  if (const auto* saved = std::get_if<rtk::core::retriever::Saved>(&stored)) {
    return fmt::format("[full output: rtk recall {}]", saved->value.hash);
  }
  return std::nullopt;
}

}  // namespace

namespace detail {

std::optional<std::string> tee_and_hint_with(rtk::core::retriever::RecoveryMode mode,
                                             const rtk::core::retriever::RetrieverConfig& cfg,
                                             std::string_view raw, std::string_view command_slug,
                                             int32_t exit_code) {
  switch (mode) {
    case rtk::core::retriever::RecoveryMode::Disabled:
      return std::nullopt;
    // Legacy tee semantics, unchanged: `failures` writes on failure only,
    // `always` also archives successful runs whose output the filter shrank.
    case rtk::core::retriever::RecoveryMode::Tee: {
      if (exit_code == 0 && !cfg.tee_on_success) {
        return std::nullopt;
      }
      std::optional<std::string> hint =
          rtk::core::tee_file::tee_and_hint(cfg, raw, command_slug);
      if (hint) {
        if (exit_code != 0) {
          rtk::core::retriever::record_tee_elision(cfg, command_slug);
        }
      }
      return hint;
    }
    case rtk::core::retriever::RecoveryMode::Sqlite: {
      if (exit_code == 0) {
        return std::nullopt;
      }
      return store_hint(cfg, raw, command_slug, exit_code);
    }
  }
  return std::nullopt;
}

}  // namespace detail

std::optional<std::string> tee_and_hint(std::string_view raw, std::string_view command_slug,
                                        int32_t exit_code) {
  if (raw.size() < MIN_TEE_SIZE) {
    return std::nullopt;
  }
  Active resolved = active();
  if (!resolved) return std::nullopt;
  const auto& [mode, cfg] = *resolved;
  return detail::tee_and_hint_with(mode, cfg, raw, command_slug, exit_code);
}

std::optional<std::string> force_tee_hint(std::string_view content, std::string_view command_slug) {
  if (content.empty()) {
    return std::nullopt;
  }
  Active resolved = active();
  if (!resolved) return std::nullopt;
  const auto& [mode, cfg] = *resolved;
  switch (mode) {
    case rtk::core::retriever::RecoveryMode::Disabled:
      return std::nullopt;
    case rtk::core::retriever::RecoveryMode::Tee: {
      std::optional<std::string> hint = rtk::core::tee_file::force_tee_hint(cfg, content, command_slug);
      if (hint) {
        rtk::core::retriever::record_tee_elision(cfg, command_slug);
      }
      return hint;
    }
    case rtk::core::retriever::RecoveryMode::Sqlite:
      return store_hint(cfg, content, command_slug, std::nullopt);
  }
  return std::nullopt;
}

std::optional<std::string> force_tee_tail_hint(std::string_view content,
                                               std::string_view command_slug, size_t line_offset) {
  if (content.empty()) {
    return std::nullopt;
  }
  Active resolved = active();
  if (!resolved) return std::nullopt;
  const auto& [mode, cfg] = *resolved;
  switch (mode) {
    case rtk::core::retriever::RecoveryMode::Disabled:
      return std::nullopt;
    case rtk::core::retriever::RecoveryMode::Tee: {
      std::optional<std::string> hint =
          rtk::core::tee_file::force_tee_tail_hint(cfg, content, command_slug, line_offset);
      if (hint) {
        rtk::core::retriever::record_tee_elision(cfg, command_slug);
      }
      return hint;
    }
    case rtk::core::retriever::RecoveryMode::Sqlite: {
      rtk::core::retriever::Stored stored =
          rtk::core::retriever::store(cfg, content, command_slug, std::nullopt, line_offset);
      if (const auto* saved = std::get_if<rtk::core::retriever::Saved>(&stored)) {
        if (saved->value.hidden_lines > 0) {
          return fmt::format("[+{} hidden: rtk recall {}]", saved->value.hidden_lines,
                             saved->value.hash);
        }
        return std::nullopt;
      }
      return std::nullopt;
    }
  }
  return std::nullopt;
}

}  // namespace rtk::core::tee
