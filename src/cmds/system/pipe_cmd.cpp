//! Filters piped stdin through one of the tools' output filters (`rtk pipe`).

#include "cmds/system/pipe_cmd.hpp"

#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "cmds/go/go_cmd.hpp"
#include "cmds/js/prettier_cmd.hpp"
#include "cmds/js/tsc_cmd.hpp"
#include "cmds/js/vitest_cmd.hpp"
#include "cmds/php/ecs_cmd.hpp"
#include "cmds/php/phpstan_cmd.hpp"
#include "cmds/php/phpunit_cmd.hpp"
#include "cmds/php/pint_cmd.hpp"
#include "cmds/php/test_output.hpp"
#include "cmds/python/mypy_cmd.hpp"
#include "cmds/rust/cargo_cmd.hpp"
#include "cmds/system/ctest_cmd.hpp"
#include "cmds/system/log_cmd.hpp"
#include "parser/mod.hpp"

// Four command filters this module borrows from have no C++ header yet. Rust's declarations
// are restated here so this module compiles, and each is dropped the moment its header lands
// (the shape `discover/registry.cpp` already uses for `cmds/git/git_cmd.hpp`): the filter is
// then called through its real header, with the same signature.
#if __has_include("cmds/python/pytest_cmd.hpp")
#include "cmds/python/pytest_cmd.hpp"
#else
namespace rtk::cmds::python::pytest_cmd {
std::string filter_pytest_output(std::string_view output);
}  // namespace rtk::cmds::python::pytest_cmd
#endif
#if __has_include("cmds/python/ruff_cmd.hpp")
#include "cmds/python/ruff_cmd.hpp"
#else
namespace rtk::cmds::python::ruff_cmd {
std::string filter_ruff_check_json(std::string_view output);
std::string filter_ruff_format(std::string_view output);
}  // namespace rtk::cmds::python::ruff_cmd
#endif
#if __has_include("cmds/python/sqlfluff_cmd.hpp")
#include "cmds/python/sqlfluff_cmd.hpp"
#else
namespace rtk::cmds::python::sqlfluff_cmd {
std::string filter_sqlfluff_lint_json(std::string_view output);
}  // namespace rtk::cmds::python::sqlfluff_cmd
#endif
#if __has_include("cmds/git/git_cmd.hpp")
#include "cmds/git/git_cmd.hpp"
#else
namespace rtk::cmds::git::git_cmd {
std::string format_status_output(std::string_view porcelain);
std::string filter_log_output(std::string_view output, size_t limit, bool user_set_limit);
std::string compact_diff(std::string_view diff, size_t max_lines);
}  // namespace rtk::cmds::git::git_cmd
#endif

namespace rtk::cmds::system::pipe_cmd {

namespace {

constexpr size_t MAX_PIPE_MATCHES = rtk::core::truncate::CAP_WARNINGS;
constexpr size_t MAX_PIPE_FILES = rtk::core::truncate::CAP_WARNINGS;
constexpr size_t MAX_PIPE_DIRS = rtk::core::truncate::CAP_LIST;

}  // namespace

std::optional<FilterFn> resolve_filter(std::string_view name) {
  if (name == "cargo-test" || name == "cargo") {
    return &rtk::cmds::rust::cargo_cmd::filter_cargo_test;
  }
  if (name == "pytest") {
    return &rtk::cmds::python::pytest_cmd::filter_pytest_output;
  }
  if (name == "go-test") {
    return &detail::go_test_wrapper;
  }
  if (name == "go-build") {
    return &rtk::cmds::go::go_cmd::filter_go_build;
  }
  if (name == "ctest") {
    return &rtk::cmds::system::ctest_cmd::filter_ctest_output;
  }
  if (name == "tsc") {
    return &rtk::cmds::js::tsc_cmd::filter_tsc_output;
  }
  if (name == "vitest") {
    return &detail::vitest_wrapper;
  }
  if (name == "grep" || name == "rg") {
    return &detail::grep_wrapper;
  }
  if (name == "find" || name == "fd") {
    return &detail::find_wrapper;
  }
  if (name == "git-log") {
    return &detail::git_log_wrapper;
  }
  if (name == "git-diff") {
    return &detail::git_diff_wrapper;
  }
  if (name == "git-status") {
    return &detail::git_status_wrapper;
  }
  if (name == "log") {
    return &rtk::cmds::system::log_cmd::run_stdin_str;
  }
  if (name == "mypy") {
    return &rtk::cmds::python::mypy_cmd::filter_mypy_output;
  }
  if (name == "ruff-check") {
    return &rtk::cmds::python::ruff_cmd::filter_ruff_check_json;
  }
  if (name == "ruff-format") {
    return &rtk::cmds::python::ruff_cmd::filter_ruff_format;
  }
  if (name == "sqlfluff-lint") {
    return &rtk::cmds::python::sqlfluff_cmd::filter_sqlfluff_lint_json;
  }
  if (name == "prettier") {
    return &rtk::cmds::js::prettier_cmd::filter_prettier_output;
  }
  if (name == "phpunit") {
    return &rtk::cmds::php::phpunit_cmd::filter_phpunit_output;
  }
  if (name == "pest" || name == "paratest" || name == "php-test") {
    return &rtk::cmds::php::test_output::filter_test_runner_output;
  }
  if (name == "ecs") {
    return &rtk::cmds::php::ecs_cmd::filter_ecs_output;
  }
  if (name == "phpstan") {
    return &detail::phpstan_wrapper;
  }
  if (name == "pint") {
    return &detail::pint_wrapper;
  }
  return std::nullopt;
}

namespace detail {

std::string go_test_wrapper(std::string_view input) {
  return rtk::cmds::go::go_cmd::filter_go_test_pipe(input);
}

std::string git_status_wrapper(std::string_view input) {
  return rtk::cmds::git::git_cmd::format_status_output(input);
}

std::string git_log_wrapper(std::string_view input) {
  return rtk::cmds::git::git_cmd::filter_log_output(input, 50, false);
}

std::string git_diff_wrapper(std::string_view input) {
  return rtk::cmds::git::git_cmd::compact_diff(input, 200);
}

std::string phpstan_wrapper(std::string_view input) {
  // Runner forces --format=json; piped output may be either JSON or the
  // default human table. Pick by content.
  if (rtk::str::starts_with(rtk::str::trim_start(input), '{')) {
    return rtk::cmds::php::phpstan_cmd::filter_phpstan_json(input);
  }
  return rtk::cmds::php::phpstan_cmd::filter_phpstan_text(input);
}

std::string pint_wrapper(std::string_view input) {
  if (rtk::str::starts_with(rtk::str::trim_start(input), '{')) {
    return rtk::cmds::php::pint_cmd::filter_pint_json(input);
  }
  return rtk::core::utils::fallback_tail(input, "pint", 60);
}

std::string vitest_wrapper(std::string_view input) {
  using rtk::cmds::js::vitest_cmd::VitestParser;
  using rtk::parser::FormatMode;
  const rtk::parser::ParseResult<VitestParser::Output> result = VitestParser::parse(input);
  if (const auto* full = result.full()) {
    return full->data.format(FormatMode::Compact);
  }
  if (const auto* degraded = result.degraded()) {
    return degraded->data.format(FormatMode::Compact);
  }
  return result.passthrough()->raw;
}

std::optional<std::tuple<std::string_view, std::string_view, std::string_view>>
parse_pipe_grep_line(std::string_view line) {
  const auto byte_at = [&line](size_t i) { return static_cast<unsigned char>(line[i]); };
  const size_t search_start =
      (line.size() >= 3 && rtk::str::is_ascii_alphabetic(static_cast<char32_t>(byte_at(0))) &&
       byte_at(1) == static_cast<unsigned char>(':') &&
       (byte_at(2) == static_cast<unsigned char>('\\') ||
        byte_at(2) == static_cast<unsigned char>('/')))
          ? 2
          : 0;

  const std::optional<size_t> rel_colon = rtk::str::find(rtk::str::slice(line, search_start), ':');
  if (!rel_colon.has_value()) return std::nullopt;
  const size_t colon1 = search_start + *rel_colon;
  const std::string_view file = rtk::str::slice(line, 0, colon1);
  if (file.empty() || (search_start == 2 && colon1 <= 3)) {
    return std::nullopt;
  }

  const std::string_view rest = rtk::str::slice(line, colon1 + 1);
  const std::optional<std::pair<std::string_view, std::string_view>> split =
      rtk::str::split_once(rest, ':');
  if (!split.has_value()) return std::nullopt;
  const std::string_view line_num = split->first;
  const std::string_view content = split->second;
  if (rtk::str::parse<size_t>(line_num).has_value()) {
    return std::make_tuple(file, line_num, content);
  }
  return std::nullopt;
}

std::string pipe_grep_slug(size_t idx, std::string_view path) {
  std::string cleaned;
  cleaned.reserve(path.size());
  for (const char32_t c : rtk::str::chars(path)) {
    cleaned.push_back(rtk::str::is_ascii_alphanumeric(c) ? static_cast<char>(c) : '_');
  }
  const std::string_view tail = rtk::str::slice(cleaned, cleaned.size() >= 32 ? cleaned.size() - 32 : 0);
  return fmt::format("pipe_grep_{}_{}", idx, tail);
}

std::string grep_wrapper(std::string_view input) {
  std::map<std::string_view, std::vector<std::pair<std::string_view, std::string_view>>> by_file;
  size_t total = 0;

  for (const std::string_view line : rtk::str::lines(input)) {
    const std::optional<std::tuple<std::string_view, std::string_view, std::string_view>> parsed =
        parse_pipe_grep_line(line);
    if (parsed.has_value()) {
      total += 1;
      by_file[std::get<0>(*parsed)].push_back({std::get<1>(*parsed), std::get<2>(*parsed)});
    }
  }

  if (total == 0) {
    return std::string(input);
  }

  std::string out = fmt::format("{} matches in {}F:\n\n", total, by_file.size());
  // `files.sort_by_key(|(f, _)| *f)`: a `std::map` already holds the keys in Rust's `&str` order,
  // which is what the explicit sort produced.

  size_t idx = 0;
  for (const auto& [file, matches] : by_file) {
    out.append(fmt::format("[file] {} ({}):\n", file, matches.size()));
    for (size_t i = 0; i < matches.size() && i < MAX_PIPE_MATCHES; ++i) {
      out.append(fmt::format("  {:>4}: {}\n", matches[i].first, rtk::str::trim(matches[i].second)));
    }
    if (matches.size() > MAX_PIPE_MATCHES) {
      const size_t remaining = matches.size() - MAX_PIPE_MATCHES;
      std::string full_block;
      for (const auto& [line_num, content] : matches) {
        full_block.append(fmt::format("{}:{}:{}\n", file, line_num, content));
      }
      const std::string slug = pipe_grep_slug(idx, file);
      const std::optional<std::string> hint =
          rtk::core::tee::force_tee_tail_hint(full_block, slug, MAX_PIPE_MATCHES + 1);
      if (hint.has_value()) {
        out.append(fmt::format("  +{} {}\n", remaining, *hint));
      } else {
        out.append(fmt::format("  +{}\n", remaining));
      }
    }
    out.push_back('\n');
    ++idx;
  }

  return out;
}

std::string find_wrapper(std::string_view input) {
  std::vector<std::string_view> paths;
  for (const std::string_view l : rtk::str::lines(input)) {
    if (!rtk::str::trim(l).empty()) paths.push_back(l);
  }

  if (paths.empty()) {
    return std::string(input);
  }

  std::map<std::string_view, std::vector<std::string_view>> by_dir;

  for (const std::string_view path : paths) {
    const std::optional<size_t> pos = rtk::str::rfind(path, '/');
    const std::string_view dir = pos.has_value() ? rtk::str::slice(path, 0, *pos) : ".";
    const std::string_view name = pos.has_value() ? rtk::str::slice(path, *pos + 1) : path;
    by_dir[dir].push_back(name);
  }

  std::string out = fmt::format("{} files in {} dirs:\n\n", paths.size(), by_dir.size());
  // `dirs.sort_by_key(|(d, _)| *d)`: a `std::map` already holds the keys in that order.

  size_t dirs_shown = 0;
  for (const auto& [dir, files] : by_dir) {
    if (dirs_shown >= MAX_PIPE_DIRS) break;
    out.append(fmt::format("{}/  ({})\n", dir, files.size()));
    for (size_t i = 0; i < files.size() && i < MAX_PIPE_FILES; ++i) {
      out.append(fmt::format("  {}\n", files[i]));
    }
    if (files.size() > MAX_PIPE_FILES) {
      out.append(fmt::format("  +{}\n", files.size() - MAX_PIPE_FILES));
    }
    ++dirs_shown;
  }

  if (by_dir.size() > MAX_PIPE_DIRS) {
    out.append(fmt::format("\n+{} more dirs\n", by_dir.size() - MAX_PIPE_DIRS));
  }

  return out;
}

std::string identity_filter(std::string_view input) { return std::string(input); }

std::string apply_filter(FilterFn filter_fn, std::string_view input) {
  try {
    return filter_fn(input);
  } catch (const rtk::Panic&) {
    rtk::io::eprintln("[rtk] warning: filter panicked — passing through raw output");
    return std::string(input);
  }
}

}  // namespace detail

FilterFn auto_detect_filter(std::string_view input) {
  const size_t end = rtk::str::floor_char_boundary(input, std::min<size_t>(input.size(), 1024));
  // Avoid panic: byte 1024 may fall inside a multi-byte UTF-8 char
  const std::string_view first_1k = rtk::str::slice(input, 0, end);

  if (rtk::str::contains(first_1k, "test result:") && rtk::str::contains(first_1k, "passed;")) {
    return &rtk::cmds::rust::cargo_cmd::filter_cargo_test;
  }

  if (rtk::str::contains(first_1k, "=== test session starts")) {
    return &rtk::cmds::python::pytest_cmd::filter_pytest_output;
  }

  if (rtk::cmds::system::ctest_cmd::looks_like_ctest_output(first_1k)) {
    return &rtk::cmds::system::ctest_cmd::filter_ctest_output;
  }

  const std::string_view first_trimmed = rtk::str::trim_start(first_1k);

  // phpunit banner: "PHPUnit X.Y.Z by Sebastian Bergmann and contributors."
  // Anchor to the leading "PHPUnit " token so a LICENSE/composer/`git log`
  // that merely mentions the author isn't misrouted here.
  if (rtk::str::starts_with(first_trimmed, "PHPUnit ") &&
      rtk::str::contains(first_1k, "by Sebastian Bergmann")) {
    return &rtk::cmds::php::phpunit_cmd::filter_phpunit_output;
  }

  if (rtk::cmds::go::go_cmd::is_go_test_json(input) ||
      (rtk::str::starts_with(first_trimmed, '{') && rtk::str::contains(first_1k, "\"Action\""))) {
    return &detail::go_test_wrapper;
  }

  if (rtk::str::contains(first_1k, ": error:") && rtk::str::contains(first_1k, ".py:")) {
    return &rtk::cmds::python::mypy_cmd::filter_mypy_output;
  }

  // grep/rg: lines matching file:number:content
  //
  // `lines().take(5).filter(|l| !l.trim().is_empty()).any(..)`: `take(5)` counts every line,
  // blank ones included, before the filter drops them, so a leading blank line still spends one
  // of the five.
  {
    const std::vector<std::string_view> lines = rtk::str::lines(first_1k);
    bool any = false;
    for (size_t i = 0; i < lines.size() && i < 5; ++i) {
      if (rtk::str::trim(lines[i]).empty()) continue;
      if (detail::parse_pipe_grep_line(lines[i]).has_value()) {
        any = true;
        break;
      }
    }
    if (any) {
      return &detail::grep_wrapper;
    }
  }

  if (rtk::str::contains(first_1k, "\"testResults\"") ||
      rtk::str::contains(first_1k, "\"numTotalTests\"")) {
    return &detail::vitest_wrapper;
  }

  // find/fd: all non-empty lines look like file paths, minimum 3 lines
  const std::vector<std::string_view> lines = rtk::str::lines(first_1k);
  size_t path_like_lines = 0;
  size_t nonempty_lines = 0;
  for (const std::string_view l : lines) {
    const std::string_view t = rtk::str::trim(l);
    if (!t.empty()) {
      ++nonempty_lines;
      if (!rtk::str::contains(t, ':') &&
          (rtk::str::starts_with(t, '.') || rtk::str::starts_with(t, '/') ||
           rtk::str::contains(t, '/'))) {
        ++path_like_lines;
      }
    }
  }
  if (nonempty_lines >= 3 && path_like_lines == nonempty_lines) {
    return &detail::find_wrapper;
  }

  return &detail::identity_filter;
}

rtk::Result<rtk::Unit> run(std::optional<std::string_view> filter_name, bool passthrough) {
  if (passthrough) {
    const std::string bytes = RTK_TRY(rtk::io::stdin_read_to_end()
                                          .map_err([](rtk::Error e) {
                                            return e.context("Failed to relay stdin");
                                          }));
    rtk::io::stdout_write_str(bytes);
    return rtk::Ok();
  }

  const std::string buf = RTK_TRY(
      rtk::io::stdin_read_to_string_capped(rtk::core::stream::RAW_CAP + 1)
          .map_err([](rtk::Error e) { return e.context("Failed to read stdin"); }));
  if (buf.size() > rtk::core::stream::RAW_CAP) {
    RTK_BAIL("stdin exceeds {} byte limit", rtk::core::stream::RAW_CAP);
  }

  FilterFn filter_fn;
  if (filter_name.has_value()) {
    const std::optional<FilterFn> resolved = resolve_filter(*filter_name);
    if (!resolved.has_value()) {
      RTK_BAIL(
          "Unknown filter '{}'. Available: cargo-test, pytest, go-test, go-build, \
           ctest, tsc, vitest, grep, rg, find, fd, git-log, git-diff, git-status, \
           log, mypy, ruff-check, ruff-format, sqlfluff-lint, prettier, phpunit, pest, \
           paratest, php-test, ecs, phpstan, pint",
          *filter_name);
    }
    filter_fn = *resolved;
  } else {
    filter_fn = auto_detect_filter(buf);
  }

  const std::string output = detail::apply_filter(filter_fn, buf);
  const std::string_view shown = rtk::core::guard::never_worse(buf, output);
  rtk::io::print("{}", shown);
  return rtk::Ok();
}

}  // namespace rtk::cmds::system::pipe_cmd
