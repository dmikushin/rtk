// Port of src/cmds/php/test_output.rs.
#include "cmds/php/test_output.hpp"

#include "cmds/php/utils.hpp"
#include "compat/str.hpp"

#include <fmt/format.h>

#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::php::test_output {

namespace {

bool is_progress_line(std::string_view line) {
  const std::string_view trimmed = rtk::str::trim(line);
  if (trimmed.empty()) {
    return false;
  }

  const bool has_dot = rtk::str::contains(trimmed, '.');
  const bool progress_charset = [&] {
    for (char32_t c : rtk::str::chars(trimmed)) {
      const bool member = c == '.' || c == 'F' || c == 'E' || c == 'W' || c == 'R' || c == 'S' ||
                          c == 'I' || c == 'D' || c == 'N' || c == 'O' || c == 'K' ||
                          (c >= U'0' && c <= U'9') || c == ' ' || c == '/' || c == '%' ||
                          c == '(' || c == ')' || c == '-';
      if (!member) return false;
    }
    return true;
  }();

  return has_dot && progress_charset;
}

}  // namespace

std::string filter_test_runner_output(std::string_view output) {
  std::vector<std::string> lines;

  // `strip_ansi_and_controls(output).lines()`: the stripped text is named
  // because `lines` returns views into it.
  const std::string stripped = utils::strip_ansi_and_controls(output);
  for (std::string_view line : rtk::str::lines(stripped)) {
    const std::string_view trimmed = rtk::str::trim_end(line);
    if (rtk::str::trim(trimmed).empty()) {
      continue;
    }

    if (rtk::str::starts_with(trimmed, "PHPUnit ") || rtk::str::starts_with(trimmed, "Pest ") ||
        rtk::str::starts_with(trimmed, "ParaTest ") ||
        rtk::str::starts_with(trimmed, "Runtime:") ||
        rtk::str::starts_with(trimmed, "Configuration:") ||
        rtk::str::starts_with(trimmed, "Random Seed:")) {
      continue;
    }

    if (is_progress_line(trimmed)) {
      continue;
    }

    lines.push_back(std::string(trimmed));
  }

  if (lines.empty()) {
    return "ok";
  }

  if (lines.size() > 120) {
    std::vector<std::string> reduced;
    for (size_t i = 0; i < 80; ++i) reduced.push_back(lines[i]);
    reduced.push_back(fmt::format("... +{} more lines", lines.size() - 120));
    for (size_t i = lines.size() - 40; i < lines.size(); ++i) reduced.push_back(lines[i]);
    return rtk::str::join(reduced, "\n");
  }

  return rtk::str::join(lines, "\n");
}

}  // namespace rtk::cmds::php::test_output
