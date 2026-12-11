// Port of src/cmds/php/artisan_cmd.rs.
#include "cmds/php/artisan_cmd.hpp"

#include "cmds/php/test_output.hpp"
#include "cmds/php/utils.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"

#include <string>
#include <string_view>

namespace rtk::cmds::php::artisan_cmd {

namespace {

const rtk::Regex& BOX_CHARS_RE() {
  // Rust's `\u{2500}-\u{257F}\u{2580}-\u{259F}\u{25A0}-\u{25FF}\u{27A0}-\u{27BF}`:
  // compat/regex.hpp translates Rust's `\u{..}` escape, so the pattern keeps its
  // spelling.
  static const rtk::Regex r(
      R"([\u{2500}-\u{257F}\u{2580}-\u{259F}\u{25A0}-\u{25FF}\u{27A0}-\u{27BF}]+)");
  return r;
}
const rtk::Regex& DOTS_RE() {
  static const rtk::Regex r(R"(\.{3,})");
  return r;
}
const rtk::Regex& MULTI_SPACE_RE() {
  static const rtk::Regex r(R"([ \t]{2,})");
  return r;
}
const rtk::Regex& MULTI_BLANK_RE() {
  static const rtk::Regex r(R"(\n{3,})");
  return r;
}

}  // namespace

std::string filter_artisan_output(std::string_view output) {
  std::string cleaned = utils::strip_ansi_and_controls(output);
  cleaned = BOX_CHARS_RE().replace_all(cleaned, "");
  cleaned = DOTS_RE().replace_all(cleaned, "..");
  cleaned = MULTI_SPACE_RE().replace_all(cleaned, " ");
  cleaned = MULTI_BLANK_RE().replace_all(cleaned, "\n\n");
  return std::string(rtk::str::trim(cleaned));
}

std::string filter_artisan_test_output(std::string_view output, utils::PhpTestRunner runner) {
  switch (runner) {
    case utils::PhpTestRunner::Pest:
    case utils::PhpTestRunner::Phpunit:
      return test_output::filter_test_runner_output(output);
    case utils::PhpTestRunner::Unknown:
      return filter_artisan_output(output);
  }
  return filter_artisan_output(output);
}

}  // namespace rtk::cmds::php::artisan_cmd
