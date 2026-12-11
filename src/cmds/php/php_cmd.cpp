// Port of src/cmds/php/php_cmd.rs.
#include "cmds/php/php_cmd.hpp"

#include "cmds/php/artisan_cmd.hpp"
#include "cmds/php/utils.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::php::php_cmd {

namespace {

/// `format!("{:?}", runner)` on the Rust enum: the variant name.
std::string debug_name(utils::PhpTestRunner runner) {
  switch (runner) {
    case utils::PhpTestRunner::Pest:
      return "Pest";
    case utils::PhpTestRunner::Phpunit:
      return "Phpunit";
    case utils::PhpTestRunner::Unknown:
      break;
  }
  return "Unknown";
}

}  // namespace

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command("php");
  cmd.args(args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: php {}", rtk::str::join(args, " "));
  }

  const bool is_artisan = !args.empty() && args.front() == "artisan";
  const bool is_artisan_test = is_artisan && args.size() > 1 && args[1] == "test";
  const bool is_lint = [&args] {
    for (const std::string& a : args) {
      if (a == "-l" || a == "--syntax-check") return true;
    }
    return false;
  }();
  const utils::PhpTestRunner detected_runner =
      is_artisan_test ? utils::detect_php_test_runner() : utils::PhpTestRunner::Unknown;

  if (verbose > 0 && is_artisan_test) {
    rtk::io::eprintln("Detected artisan test runner: {}", debug_name(detected_runner));
  }

  const std::string args_display = rtk::core::shell::display_args(args);
  return rtk::core::runner::run_filtered(
      std::move(cmd), "php", args_display,
      [is_lint, is_artisan, is_artisan_test, detected_runner](std::string_view raw) {
        if (is_lint) {
          return detail::filter_php_lint_output(raw);
        }
        if (is_artisan_test) {
          return artisan_cmd::filter_artisan_test_output(raw, detected_runner);
        }
        if (is_artisan) {
          return artisan_cmd::filter_artisan_output(raw);
        }
        return detail::filter_php_output(raw);
      },
      rtk::core::runner::RunOptions{});
}

namespace detail {

std::string filter_php_lint_output(std::string_view output) {
  std::vector<std::string> lines;

  // `strip_ansi_and_controls(output).lines()`: the stripped text is named
  // because `lines` returns views into it.
  const std::string stripped = utils::strip_ansi_and_controls(output);
  for (std::string_view line : rtk::str::lines(stripped)) {
    const std::string_view trimmed = rtk::str::trim(line);
    if (trimmed.empty()) {
      continue;
    }

    if (std::optional<std::string_view> file =
            rtk::str::strip_prefix(trimmed, "No syntax errors detected in ")) {
      lines.push_back(fmt::format("ok {}", rtk::str::trim(*file)));
      continue;
    }

    if (rtk::str::starts_with(trimmed, "Errors parsing ") ||
        rtk::str::contains(trimmed, "Parse error") ||
        rtk::str::contains(trimmed, "Fatal error") ||
        rtk::str::contains(trimmed, "syntax error")) {
      lines.push_back(std::string(trimmed));
    }
  }

  if (lines.empty()) {
    const std::string_view fallback = rtk::str::trim(output);
    if (fallback.empty()) {
      return "ok";
    } else {
      return std::string(fallback);
    }
  } else {
    return rtk::str::join(lines, "\n");
  }
}

std::string filter_php_output(std::string_view output) {
  const std::string cleaned = utils::strip_ansi_and_controls(output);
  const std::string_view trimmed = rtk::str::trim(cleaned);
  if (trimmed.empty()) {
    return "ok";
  } else {
    return std::string(trimmed);
  }
}

}  // namespace detail

}  // namespace rtk::cmds::php::php_cmd
