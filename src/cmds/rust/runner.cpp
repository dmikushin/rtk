// Argv and explicit-shell wrappers over the shared err/test command runners in core.
#include "cmds/rust/runner.hpp"

#include "compat/process.hpp"
#include "compat/result.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::cmds::rust::runner {

rtk::Result<int32_t> run_err(const std::vector<std::string>& command,
                             std::optional<std::string_view> shell, uint8_t verbose) {
  const std::string display = rtk::core::shell::display_command(command);
  const std::string_view program = rtk::core::shell::program_name(command, shell);
  rtk::core::shell::Launch launch =
      RTK_TRY(rtk::core::shell::command_from_args(command, shell).context(
          "Failed to prepare err command"));
  if (auto* ready = std::get_if<rtk::core::shell::Ready>(&launch)) {
    rtk::Result<int32_t> result =
        rtk::core::runner::run_err_cmd(ready->command, "err", display, "err", verbose);
    if (result.is_ok()) {
      return result.value();
    }
    // Resolution proves the name resolves, not that `execve` accepts the
    // file: a CRLF shebang or a bad binary format fails here instead.
    rtk::Error error = std::move(result).error();
    std::optional<rtk::core::shell::Unrunnable> outcome =
        rtk::core::shell::spawn_failure(program, error);
    if (outcome.has_value()) {
      return rtk::core::runner::run_err_unrunnable("err", display, *outcome, verbose);
    }
    return rtk::Err(std::move(error));
  }
  const auto& outcome = std::get<rtk::core::shell::Unrunnable>(launch);
  return rtk::core::runner::run_err_unrunnable("err", display, outcome, verbose);
}

rtk::Result<int32_t> run_test(const std::vector<std::string>& command,
                              std::optional<std::string_view> shell, uint8_t verbose) {
  const std::string display = rtk::core::shell::display_command(command);
  const std::string_view program = rtk::core::shell::program_name(command, shell);
  const rtk::core::runner::TestEcosystem eco = rtk::core::runner::detect(display);
  rtk::core::shell::Launch launch =
      RTK_TRY(rtk::core::shell::command_from_args(command, shell).context(
          "Failed to prepare test command"));
  if (auto* ready = std::get_if<rtk::core::shell::Ready>(&launch)) {
    rtk::Result<int32_t> result = rtk::core::runner::run_test_cmd(ready->command, "test", display,
                                                                  "test", eco, verbose, true);
    if (result.is_ok()) {
      return result.value();
    }
    rtk::Error error = std::move(result).error();
    std::optional<rtk::core::shell::Unrunnable> outcome =
        rtk::core::shell::spawn_failure(program, error);
    if (outcome.has_value()) {
      return rtk::core::runner::run_test_unrunnable("test", display, *outcome, eco, verbose);
    }
    return rtk::Err(std::move(error));
  }
  const auto& outcome = std::get<rtk::core::shell::Unrunnable>(launch);
  return rtk::core::runner::run_test_unrunnable("test", display, outcome, eco, verbose);
}

}  // namespace rtk::cmds::rust::runner
