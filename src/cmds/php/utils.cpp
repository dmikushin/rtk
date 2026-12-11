// Port of src/cmds/php/utils.rs.
#include "cmds/php/utils.hpp"

#include "compat/path.hpp"
#include "compat/regex.hpp"
#include "core/utils.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::php::utils {

namespace {

// `static ANSI_RE: LazyLock<Regex>`, as compat/regex.hpp maps it.
const rtk::Regex& ANSI_RE() {
  static const rtk::Regex r(R"(\x1b\[[0-9;]*[A-Za-z])");
  return r;
}

const rtk::Regex& CONTROL_RE() {
  static const rtk::Regex r(R"([\x00-\x08\x0B\x0C\x0E-\x1F\x7F])");
  return r;
}

bool composer_tool_exists(std::string_view tool) {
  for (const rtk::PathBuf& local_tool : rtk::core::utils::composer_tool_paths(tool)) {
    const std::string local_tool_name = local_tool.to_string_lossy();
    if (rtk::core::utils::resolve_binary(local_tool_name).is_ok() || local_tool.exists()) {
      return true;
    }
  }
  return false;
}

}  // namespace

rtk::Command php_tool_command(std::string_view tool) {
  for (const rtk::PathBuf& local_tool : rtk::core::utils::composer_tool_paths(tool)) {
    const std::string local_tool_name = local_tool.to_string_lossy();
    // Route through resolved_command (the sanctioned constructor) rather than
    // a raw dynamic command constructor, so the binary still resolves
    // PATHEXT-aware on Windows and the security scan's no-dynamic-exec rule holds.
    if (rtk::core::utils::resolve_binary(local_tool_name).is_ok() || local_tool.exists()) {
      return rtk::core::utils::resolved_command(local_tool_name);
    }
  }

  return rtk::core::utils::resolved_command(tool);
}

std::string strip_ansi_and_controls(std::string_view input) {
  const std::string no_ansi = ANSI_RE().replace_all(input, "");
  return CONTROL_RE().replace_all(no_ansi, "");
}

PhpTestRunner detect_php_test_runner() {
  // Pest's canonical marker is the `vendor/bin/pest` binary (composer dep).
  // There is no root `pest.php` file — Pest's bootstrap lives at `tests/Pest.php`
  // — so a root-level `pest.php` check both never matches Pest and false-positives
  // on unrelated utility files in PHPUnit-only projects.
  if (composer_tool_exists("pest")) {
    return PhpTestRunner::Pest;
  }

  if (composer_tool_exists("phpunit") || rtk::Path("phpunit.xml").exists() ||
      rtk::Path("phpunit.xml.dist").exists()) {
    return PhpTestRunner::Phpunit;
  }

  return PhpTestRunner::Unknown;
}

}  // namespace rtk::cmds::php::utils
