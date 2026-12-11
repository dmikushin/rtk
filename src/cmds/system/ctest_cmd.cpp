#include "cmds/system/ctest_cmd.hpp"

#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/tee.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rtk::cmds::system::ctest_cmd {

namespace {

const rtk::Regex& TEST_RE() {
  static const rtk::Regex re(
      R"((?s)^\s*(?:\d+/(\d+)\s+)?Test\s+#(\d+):\s+(.+?)\s+\.{2,}\s*(?:\*{3})?\s*(.+?)\s+([\d.]+)\s+sec\s*$)");
  return re;
}
const rtk::Regex& RESULT_PREFIX_RE() {
  static const rtk::Regex re(R"(^\s*(?:\d+/\d+\s+)?Test\s+#\d+:)");
  return re;
}
const rtk::Regex& RESULT_TERMINATOR_RE() {
  static const rtk::Regex re(R"([\d.]+\s+sec\s*$)");
  return re;
}
const rtk::Regex& START_RE() {
  static const rtk::Regex re(R"(^\s*Start\s+(\d+):\s*(.*?)\s*$)");
  return re;
}
const rtk::Regex& SUMMARY_RE() {
  static const rtk::Regex re(R"(^\s*\d+%\s+tests passed,\s+(\d+)\s+tests failed out of\s+(\d+))");
  return re;
}
const rtk::Regex& TIME_RE() {
  static const rtk::Regex re(R"(^\s*Total Test time \(real\)\s+=\s+([\d.]+)\s+sec)");
  return re;
}

}  // namespace

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  if (should_passthrough(args)) {
    return rtk::core::runner::run_passthrough("ctest", args, verbose);
  }

  rtk::Command cmd = rtk::core::utils::resolved_command("ctest");
  for (const auto& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: ctest {}", rtk::core::shell::display_args(args));
  }

  return rtk::core::runner::run_filtered(
      std::move(cmd), "ctest", rtk::core::shell::display_args(args), filter_ctest_output,
      rtk::core::runner::RunOptions::with_tee("ctest"));
}

bool should_passthrough(const std::vector<std::string>& args) {
  bool flagged = false;
  for (const auto& arg : args) {
    if (arg == "-h" || arg == "-H" || arg == "--help" || arg == "-help" || arg == "-usage" ||
        arg == "/?" || arg == "--version" || arg == "-version" || arg == "/V" || arg == "-N" ||
        arg == "-V" || arg == "-VV" || arg == "--verbose" || arg == "--extra-verbose" ||
        arg == "--debug" || arg == "--show-only" || arg == "--print-labels" ||
        arg == "--dashboard" || arg == "-S" || arg == "--script" || arg == "-SP" ||
        arg == "--script-new-process" || arg == "--build-and-test" ||
        rtk::str::starts_with(arg, "-D") || rtk::str::starts_with(arg, "--show-only=") ||
        rtk::str::starts_with(arg, "--help-")) {
      flagged = true;
      break;
    }
  }
  return flagged || detail::dashboard_action_changes_output(args);
}

/// CTest prints diagnostics ahead of the project banner in ordinary runs
/// (`Internal ctest changing into directory: `, or a repeated `Cannot find file:
/// ...DartConfiguration.tcl` under `-T`), so the banner is looked up within a
/// short leading window instead of being required first. A result or no-tests
/// line must still follow it, which is what keeps unrelated output out.
bool looks_like_ctest_output(std::string_view output) {
  const std::string clean = rtk::core::utils::strip_ansi(output);
  const std::vector<std::string> logical_lines = detail::build_logical_lines(clean);
  std::vector<std::string_view> lines;
  for (const auto& line : logical_lines) {
    if (!rtk::str::trim(line).empty()) lines.push_back(line);
  }

  // `lines.by_ref().take(MAX_DETECT_PREAMBLE_LINES + 1).any(banner)` consumes up
  // to the banner, and the second `lines.any(..)` reads on from there, so only
  // the lines behind the banner are asked.
  std::optional<size_t> banner;
  for (size_t index = 0; index < lines.size() && index <= MAX_DETECT_PREAMBLE_LINES; ++index) {
    if (rtk::str::starts_with(rtk::str::trim_start(lines[index]), "Test project ")) {
      banner = index;
      break;
    }
  }
  if (!banner) return false;

  for (size_t index = *banner + 1; index < lines.size(); ++index) {
    if (detail::is_no_tests_line(lines[index]) ||
        detail::parse_test_line(lines[index], 0).has_value()) {
      return true;
    }
  }
  return false;
}

std::string filter_ctest_output(std::string_view output) {
  const std::string clean = rtk::core::utils::strip_ansi(output);
  const std::string_view trimmed = rtk::str::trim(clean);
  if (trimmed.empty()) {
    return std::string();
  }

  const std::vector<std::string> lines = detail::build_logical_lines(clean);
  ParsedTests parsed_tests = detail::parse_tests(lines);
  const LineSet framing_lines = detail::collect_framing_line_indices(
      lines, parsed_tests.tests, parsed_tests.result_lines);
  const std::vector<TestCase>& parsed = parsed_tests.tests;
  const std::optional<CtestSummary> summary =
      detail::find_run_summary(lines, parsed, framing_lines, parsed_tests.run_total);
  std::optional<double> total_time;
  for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
    if (std::optional<double> seconds = detail::parse_total_time(*it)) {
      total_time = seconds;
      break;
    }
  }

  if (parsed.empty() && !summary.has_value()) {
    std::optional<size_t> index;
    for (size_t i = lines.size(); i > 0; --i) {
      if (detail::is_no_tests_line(lines[i - 1])) {
        index = i - 1;
        break;
      }
    }
    if (index) {
      std::vector<std::string> rest(lines.begin() + static_cast<std::ptrdiff_t>(*index) + 1,
                                    lines.end());
      return detail::format_no_tests(rest);
    }
    return std::string(trimmed);
  }

  bool has_failures;
  if (summary) {
    has_failures = summary->failed > 0;
  } else {
    has_failures = false;
    for (const auto& test : parsed) {
      if (is_failure(test)) {
        has_failures = true;
        break;
      }
    }
  }
  if (has_failures) {
    return detail::format_failure(lines, parsed, framing_lines, summary, total_time);
  }

  return detail::format_success(parsed, summary, total_time);
}

bool is_passed(const TestCase& self) {
  return rtk::str::eq_ignore_ascii_case(self.status, "passed");
}

bool is_disabled(const TestCase& self) {
  return rtk::str::eq_ignore_ascii_case(self.status, "not run (disabled)");
}

bool is_skipped(const TestCase& self) {
  return rtk::str::eq_ignore_ascii_case(self.status, "skipped");
}

bool is_failure(const TestCase& self) {
  return !is_passed(self) && !is_disabled(self) && !is_skipped(self);
}

namespace detail {

/// `-T Test` is the canonical CI invocation and prints ordinary test output, so
/// it stays filtered. Every other action prints something else entirely
/// (`-T Coverage` opens with `Performing coverage`), and a test model with no
/// action to pair it with is left alone rather than guessed at.
bool dashboard_action_changes_output(const std::vector<std::string>& args) {
  std::vector<std::string> actions;
  bool has_model = false;
  size_t index = 0;
  while (index < args.size()) {
    const std::string_view arg = args[index];
    const std::optional<std::pair<std::string_view, std::string_view>> split =
        rtk::str::split_once(arg, '=');
    const std::string_view flag = split ? split->first : arg;
    const std::optional<std::string_view> inline_value =
        split ? std::optional<std::string_view>(split->second) : std::nullopt;
    if (flag == "-T" || flag == "--test-action") {
      std::optional<std::string> value =
          inline_value ? std::optional<std::string>(std::string(*inline_value)) : std::nullopt;
      if (!value) {
        if (index + 1 < args.size()) {
          value = args[index + 1];
          index += 1;
        }
      }
      // A valueless action is not an invocation ctest would run;
      // leave it alone rather than assume it means `Test`.
      actions.push_back(value ? *value : std::string());
    } else if (flag == "-M" || flag == "--test-model") {
      has_model = true;
      if (!inline_value.has_value() && index + 1 < args.size()) {
        index += 1;
      }
    }
    index += 1;
  }

  bool runs_tests = false;
  for (const auto& action : actions) {
    if (rtk::str::eq_ignore_ascii_case(action, "test")) {
      runs_tests = true;
      break;
    }
  }
  bool other_action = false;
  for (const auto& action : actions) {
    if (!rtk::str::eq_ignore_ascii_case(action, "test")) {
      other_action = true;
      break;
    }
  }
  return other_action || (has_model && !runs_tests);
}

std::vector<std::string> build_logical_lines(std::string_view output) {
  const std::vector<std::string_view> physical_lines = rtk::str::lines(output);
  std::vector<std::string> logical_lines;
  logical_lines.reserve(physical_lines.size());
  size_t index = 0;

  while (index < physical_lines.size()) {
    const std::string_view line = physical_lines[index];
    if (!RESULT_PREFIX_RE().is_match(line) || RESULT_TERMINATOR_RE().is_match(line)) {
      logical_lines.push_back(std::string(line));
      index += 1;
      continue;
    }

    std::optional<size_t> result_end;
    size_t continuation_index = index + 1;
    while (continuation_index < physical_lines.size()) {
      const std::string_view continuation_line = physical_lines[continuation_index];
      if (START_RE().is_match(continuation_line) ||
          RESULT_PREFIX_RE().is_match(continuation_line) ||
          parse_summary(continuation_line).has_value()) {
        break;
      }
      if (RESULT_TERMINATOR_RE().is_match(continuation_line)) {
        result_end = continuation_index;
        break;
      }
      continuation_index += 1;
    }

    if (result_end) {
      std::vector<std::string_view> joined(physical_lines.begin() +
                                               static_cast<std::ptrdiff_t>(index),
                                           physical_lines.begin() +
                                               static_cast<std::ptrdiff_t>(*result_end) + 1);
      logical_lines.push_back(rtk::str::join(joined, "\n"));
      index = *result_end + 1;
    } else {
      logical_lines.push_back(std::string(line));
      index += 1;
    }
  }

  return logical_lines;
}

/// `--no-tests=error` exits non-zero and says so after the no-tests line, so the
/// lines behind it are kept: on their own, `ctest: no tests found` reads as a
/// benign outcome for a run that actually failed.
std::string format_no_tests(const std::vector<std::string>& rest) {
  std::vector<std::string> trailer;
  trailer.reserve(rest.size());
  for (const auto& line : rest) trailer.push_back(std::string(rtk::str::trim_end(line)));
  trim_blank_edges(trailer);

  std::string out = std::string("ctest: no tests found");
  for (const auto& line : trailer) {
    out.push_back('\n');
    out += line;
  }
  return out;
}

bool is_no_tests_line(std::string_view line) {
  return rtk::str::trim(line) == "No tests were found!!!";
}

/// Result lines are trusted only when their `N/M` total matches the first result
/// line that carries one. CTest prints its own result before any test output in
/// serial and `-j` modes, so that first total identifies the run and excludes
/// forwarded nested suites; counterless `--repeat` retries remain valid. Retries
/// repeat both number and name, so dedup keys on the pair and the last result wins.
ParsedTests parse_tests(const std::vector<std::string>& lines) {
  std::vector<TestCase> candidates;
  for (size_t line_index = 0; line_index < lines.size(); ++line_index) {
    if (std::optional<TestCase> test = parse_test_line(lines[line_index], line_index)) {
      candidates.push_back(std::move(*test));
    }
  }
  std::optional<uint32_t> run_total;
  for (const auto& test : candidates) {
    if (test.counter_total) {
      run_total = test.counter_total;
      break;
    }
  }

  std::vector<TestCase> tests;
  std::vector<size_t> result_lines;
  for (auto& test : candidates) {
    if (run_total && test.counter_total && *test.counter_total != *run_total) continue;
    result_lines.push_back(test.line_index);
    bool replaced = false;
    for (auto& existing : tests) {
      if (existing.number == test.number && existing.name == test.name) {
        existing = std::move(test);
        replaced = true;
        break;
      }
    }
    if (!replaced) tests.push_back(std::move(test));
  }

  return ParsedTests{std::move(tests), std::move(result_lines), run_total};
}

std::optional<TestCase> parse_test_line(std::string_view line, size_t line_index) {
  const std::optional<rtk::Captures> caps = TEST_RE().captures(rtk::str::trim_end(line));
  if (!caps) return std::nullopt;
  std::optional<rtk::Match> status_match = caps->get(4);
  if (!status_match) return std::nullopt;
  std::pair<std::string, std::optional<std::string>> split =
      split_status_reason(status_match->as_str());
  std::optional<uint32_t> counter_total;
  if (std::optional<rtk::Match> value = caps->get(1)) {
    counter_total = rtk::str::parse<uint32_t>(value->as_str());
  }
  std::optional<uint32_t> number;
  std::optional<rtk::Match> number_match = caps->get(2);
  if (!number_match) return std::nullopt;
  number = rtk::str::parse<uint32_t>(number_match->as_str());
  if (!number) return std::nullopt;
  std::optional<rtk::Match> name_match = caps->get(3);
  if (!name_match) return std::nullopt;
  std::optional<rtk::Match> duration_match = caps->get(5);
  if (!duration_match) return std::nullopt;
  std::optional<double> duration = rtk::str::parse<double>(duration_match->as_str());
  if (!duration) return std::nullopt;
  return TestCase{*number,
                  std::string(rtk::str::trim(name_match->as_str())),
                  std::move(split.first),
                  std::move(split.second),
                  *duration,
                  line_index,
                  counter_total};
}

/// CTest prints `<status>  <reason>` with two spaces between them; the status
/// itself only ever contains single spaces (`Not Run (Disabled)`, `Exception: SegFault`).
/// A regex-list reason spans physical lines (`Regex=[a\n]`), so its whitespace is
/// collapsed and the newline before the closing bracket dropped.
std::pair<std::string, std::optional<std::string>> split_status_reason(std::string_view raw) {
  raw = rtk::str::trim(raw);
  const std::optional<std::pair<std::string_view, std::string_view>> split =
      rtk::str::split_once(raw, "  ");
  if (!split) {
    return {std::string(raw), std::nullopt};
  }

  const std::vector<std::string_view> words = rtk::str::split_whitespace(split->second);
  std::string reason = rtk::str::join(words, " ");
  if (std::optional<std::string_view> head = rtk::str::strip_suffix(reason, " ]")) {
    reason = fmt::format("{}]", *head);
  }

  return {std::string(rtk::str::trim(split->first)),
          reason.empty() ? std::nullopt : std::optional<std::string>(reason)};
}

/// A test that forwards a nested ctest run echoes that run's summary too, so the
/// last summary in the stream is this run's only when this run reached its own.
/// A killed run never does, and the forwarded summary describes the nested suite:
/// left alone it reports a failing run green, because `has_failures` trusts a
/// summary over the result lines.
///
/// CTest prints its summary once every test has finished, so a validated `Start`
/// behind a summary places that summary inside a test's output. That is the rule
/// that identifies a forwarded suite whatever its size. Two bounds cover a kill
/// landing between the forwarded summary and the next `Start`: the run total caps
/// a genuine total -- it equals it in a plain run, and exceeds it when tests were
/// scheduled but not counted (`--stop-on-failure`) or counted but not summarized
/// (disabled tests) -- and a summary cannot report fewer failures than the result
/// lines already validated for this run.
std::optional<CtestSummary> find_run_summary(const std::vector<std::string>& lines,
                                             const std::vector<TestCase>& tests,
                                             const LineSet& framing_lines,
                                             std::optional<uint32_t> run_total) {
  std::optional<size_t> last_start;
  for (size_t index = 0; index < lines.size(); ++index) {
    if (framing_lines.count(index) != 0 && START_RE().is_match(lines[index])) {
      last_start = index;
    }
  }
  size_t parsed_failures = 0;
  for (const auto& test : tests) {
    if (is_failure(test)) parsed_failures += 1;
  }

  for (size_t i = lines.size(); i > 0; --i) {
    const size_t index = i - 1;
    std::optional<CtestSummary> summary = parse_summary(lines[index]);
    if (!summary) continue;
    if (last_start && !(*last_start < index)) return std::nullopt;
    if (run_total && !(summary->total <= static_cast<size_t>(*run_total))) return std::nullopt;
    if (!(summary->failed >= parsed_failures)) return std::nullopt;
    return summary;
  }
  return std::nullopt;
}

std::optional<CtestSummary> parse_summary(std::string_view line) {
  const std::optional<rtk::Captures> caps = SUMMARY_RE().captures(line);
  if (!caps) return std::nullopt;
  std::optional<rtk::Match> failed_match = caps->get(1);
  if (!failed_match) return std::nullopt;
  std::optional<rtk::Match> total_match = caps->get(2);
  if (!total_match) return std::nullopt;
  std::optional<size_t> failed = rtk::str::parse<size_t>(failed_match->as_str());
  if (!failed) return std::nullopt;
  std::optional<size_t> total = rtk::str::parse<size_t>(total_match->as_str());
  if (!total) return std::nullopt;
  return CtestSummary{*failed, *total};
}

std::optional<double> parse_total_time(std::string_view line) {
  const std::optional<rtk::Captures> caps = TIME_RE().captures(line);
  if (!caps) return std::nullopt;
  std::optional<rtk::Match> match = caps->get(1);
  if (!match) return std::nullopt;
  return rtk::str::parse<double>(match->as_str());
}

/// Line indices that are genuine CTest framing. A test may print lines shaped
/// like `Start N:` or the summary, so `Start` lines are validated against the
/// parsed test set (number and name must both match) and the trailer lines are
/// honoured only at their last occurrence, where ctest prints them.
LineSet collect_framing_line_indices(const std::vector<std::string>& lines,
                                     const std::vector<TestCase>& tests,
                                     const std::vector<size_t>& result_lines) {
  LineSet framing_lines(result_lines.begin(), result_lines.end());

  for (size_t index = 0; index < lines.size(); ++index) {
    const std::optional<rtk::Captures> captures = START_RE().captures(lines[index]);
    if (!captures) continue;
    std::optional<rtk::Match> number_match = captures->get(1);
    if (!number_match) continue;
    std::optional<uint32_t> number = rtk::str::parse<uint32_t>(number_match->as_str());
    if (!number) continue;
    std::optional<rtk::Match> name_match = captures->get(2);
    if (!name_match) continue;
    const std::string_view name = rtk::str::trim(name_match->as_str());
    bool matched = false;
    for (const auto& test : tests) {
      if (test.number == *number && test.name == name) {
        matched = true;
        break;
      }
    }
    if (matched) framing_lines.insert(index);
  }

  const rtk::Regex* const patterns[] = {&SUMMARY_RE(), &TIME_RE()};
  for (const rtk::Regex* pattern : patterns) {
    for (size_t i = lines.size(); i > 0; --i) {
      if (pattern->is_match(lines[i - 1])) {
        framing_lines.insert(i - 1);
        break;
      }
    }
  }
  for (size_t i = lines.size(); i > 0; --i) {
    if (rtk::str::trim(lines[i - 1]) == "The following tests FAILED:") {
      framing_lines.insert(i - 1);
      break;
    }
  }

  return framing_lines;
}

std::string format_success(const std::vector<TestCase>& tests, std::optional<CtestSummary> summary,
                           std::optional<double> total_time) {
  const size_t total = summary ? summary->total : tests.size();
  size_t skipped = 0;
  for (const auto& test : tests) {
    if (is_skipped(test)) skipped += 1;
  }
  size_t passed;
  if (summary) {
    passed = summary->total >= summary->failed ? summary->total - summary->failed : 0;
    passed = passed >= skipped ? passed - skipped : 0;
  } else {
    passed = 0;
    for (const auto& test : tests) {
      if (is_passed(test)) passed += 1;
    }
  }
  size_t disabled = 0;
  for (const auto& test : tests) {
    if (is_disabled(test)) disabled += 1;
  }
  std::string out = fmt::format("ctest: {}/{} passed", passed, total);
  if (skipped > 0) {
    out += fmt::format(", {} skipped", skipped);
  }
  if (disabled > 0) {
    out += fmt::format(", {} disabled", disabled);
  }
  out += format_meta(total_time);
  append_skipped_list(out, tests);

  const std::vector<const TestCase*> slowest = slowest_tests(tests);
  if (!slowest.empty()) {
    out += "\nslowest:";
    for (const TestCase* test : slowest) {
      out += fmt::format("\n  {} {}", test->name, format_seconds(test->duration));
    }
  }

  return out;
}

std::string format_failure(const std::vector<std::string>& lines,
                           const std::vector<TestCase>& tests, const LineSet& framing_lines,
                           std::optional<CtestSummary> summary, std::optional<double> total_time) {
  std::vector<const TestCase*> failed_tests;
  for (const auto& test : tests) {
    if (is_failure(test)) failed_tests.push_back(&test);
  }
  std::vector<std::string> unparsed_failed_entries;
  if (summary && summary->failed > failed_tests.size()) {
    unparsed_failed_entries =
        collect_unparsed_failed_entries(lines, framing_lines, failed_tests);
  }
  const size_t failed = summary ? summary->failed : failed_tests.size();
  const size_t total = summary ? summary->total : tests.size();
  size_t skipped = 0;
  for (const auto& test : tests) {
    if (is_skipped(test)) skipped += 1;
  }
  size_t disabled = 0;
  for (const auto& test : tests) {
    if (is_disabled(test)) disabled += 1;
  }
  size_t passed;
  if (summary) {
    passed = summary->total >= summary->failed ? summary->total - summary->failed : 0;
    passed = passed >= skipped ? passed - skipped : 0;
  } else {
    passed = 0;
    for (const auto& test : tests) {
      if (is_passed(test)) passed += 1;
    }
  }

  std::string out = fmt::format("ctest: {}/{} passed, {} failed", passed, total, failed);
  if (skipped > 0) {
    out += fmt::format(", {} skipped", skipped);
  }
  if (disabled > 0) {
    out += fmt::format(", {} disabled", disabled);
  }
  out += format_meta(total_time);
  if (!failed_tests.empty()) {
    out.push_back('\n');
    out += format_failed_section(lines, failed_tests, framing_lines);
  }
  if (!unparsed_failed_entries.empty()) {
    out.push_back('\n');
    out += format_unparsed_failed_section(unparsed_failed_entries);
  }
  append_skipped_list(out, tests);

  const std::vector<std::string> trailer = collect_failed_trailer(lines, framing_lines);
  if (!trailer.empty()) {
    out += "\n\n";
    out += rtk::str::join(trailer, "\n");
  }

  return out;
}

void append_skipped_list(std::string& out, const std::vector<TestCase>& tests) {
  std::vector<std::string_view> skipped_names;
  for (const auto& test : tests) {
    if (is_skipped(test)) skipped_names.push_back(test.name);
  }
  if (skipped_names.empty()) {
    return;
  }

  out += "\nskipped:";
  for (size_t i = 0; i < skipped_names.size() && i < MAX_FAILED_LIST_LINES; ++i) {
    out += fmt::format("\n  {}", skipped_names[i]);
  }
  if (skipped_names.size() > MAX_FAILED_LIST_LINES) {
    const size_t hidden = skipped_names.size() - MAX_FAILED_LIST_LINES;
    out += fmt::format("\n  ... +{} more skipped", hidden);
    const std::string all_names = rtk::str::join(skipped_names, "\n");
    if (std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
            all_names, "ctest-skipped", MAX_FAILED_LIST_LINES + 1)) {
      out += fmt::format("\n  {}", *hint);
    }
  }
}

std::string format_meta(std::optional<double> total_time) {
  if (!total_time) return std::string();
  return fmt::format(" ({})", format_seconds(*total_time));
}

std::string format_seconds(double seconds) {
  return fmt::format("{:.2f} sec", seconds);
}

std::vector<const TestCase*> slowest_tests(const std::vector<TestCase>& tests) {
  std::vector<const TestCase*> slowest;
  for (const auto& test : tests) {
    if (is_passed(test)) slowest.push_back(&test);
  }
  // `b.duration.partial_cmp(&a.duration).unwrap_or(Equal).then_with(|| a.name.cmp(&b.name))`
  std::sort(slowest.begin(), slowest.end(), [](const TestCase* a, const TestCase* b) {
    std::optional<int> ordering;
    if (!std::isnan(a->duration) && !std::isnan(b->duration)) {
      // `b.duration.partial_cmp(&a.duration)`: Less when `b` is the faster one,
      // which puts `a` first (descending duration).
      const double cmp = b->duration - a->duration;
      if (cmp > 0.0) {
        ordering = 1;
      } else if (cmp < 0.0) {
        ordering = -1;
      } else {
        ordering = 0;
      }
    }
    if (ordering && *ordering != 0) return *ordering < 0;
    return a->name < b->name;
  });
  if (slowest.size() > MAX_SLOWEST) slowest.resize(MAX_SLOWEST);
  return slowest;
}

std::string format_failed_section(const std::vector<std::string>& lines,
                                  const std::vector<const TestCase*>& failed_tests,
                                  const LineSet& framing_lines) {
  FailedSection section = build_failed_section(lines, failed_tests, framing_lines);
  std::string rendered = section.rendered;
  if (section.truncated) {
    if (std::optional<std::string> hint =
            rtk::core::tee::force_tee_hint(section.full, "ctest-failed")) {
      rendered += fmt::format("\n  {}", *hint);
    }
  }
  return rendered;
}

/// Every block is collected untruncated before the list cap so a single tee
/// can hold the whole section; rendering then caps entries at
/// `MAX_FAILED_BLOCK_ENTRIES` and each block at head+tail.
FailedSection build_failed_section(const std::vector<std::string>& lines,
                                   const std::vector<const TestCase*>& failed_tests,
                                   const LineSet& framing_lines) {
  std::vector<std::vector<std::string>> blocks;
  blocks.reserve(failed_tests.size());
  for (const TestCase* test : failed_tests) {
    blocks.push_back(collect_failure_block(lines, *test, framing_lines));
  }
  bool any_block_truncated = false;
  for (const auto& block : blocks) {
    if (block.size() > MAX_FAILURE_LINES) any_block_truncated = true;
  }
  const bool list_capped = failed_tests.size() > MAX_FAILED_BLOCK_ENTRIES;

  std::string full = std::string("failed:");
  for (size_t i = 0; i < failed_tests.size(); ++i) {
    full.push_back('\n');
    full += format_failed_entry(*failed_tests[i], blocks[i]);
  }

  std::string rendered = std::string("failed:");
  for (size_t i = 0; i < failed_tests.size() && i < MAX_FAILED_BLOCK_ENTRIES; ++i) {
    rendered.push_back('\n');
    rendered += format_failed_entry(*failed_tests[i], render_failure_block(blocks[i]));
  }
  if (list_capped) {
    const size_t hidden = failed_tests.size() - MAX_FAILED_BLOCK_ENTRIES;
    rendered += fmt::format("\n  ... +{} more failed", hidden);
  }

  return FailedSection{std::move(rendered), std::move(full),
                       any_block_truncated || list_capped};
}

std::string format_failed_entry(const TestCase& test, const std::vector<std::string>& details) {
  std::string entry =
      fmt::format("  #{} {} ({}, {})", test.number, test.name, test.status,
                  format_seconds(test.duration));
  if (test.reason) {
    entry += "\n    ";
    entry += *test.reason;
  }
  for (const auto& detail : details) {
    entry += "\n    ";
    entry += detail;
  }
  return entry;
}

std::vector<std::string> render_failure_block(const std::vector<std::string>& block) {
  if (block.size() <= MAX_FAILURE_LINES) {
    return block;
  }

  const size_t hidden = block.size() - MAX_FAILURE_LINES;
  // Preserve setup context at the head and assertion evidence at the tail.
  const size_t tail_lines =
      rtk::core::truncate::reduced(MAX_FAILURE_LINES, MAX_FAILURE_HEAD_LINES);
  std::vector<std::string> rendered;
  rendered.reserve(MAX_FAILURE_LINES + 1);
  for (size_t i = 0; i < block.size() && i < MAX_FAILURE_HEAD_LINES; ++i) {
    rendered.push_back(block[i]);
  }
  rendered.push_back(fmt::format("... +{} more lines", hidden));
  for (size_t i = block.size() - tail_lines; i < block.size(); ++i) {
    rendered.push_back(block[i]);
  }
  return rendered;
}

std::vector<std::string> collect_failure_block(const std::vector<std::string>& lines,
                                               const TestCase& test, const LineSet& framing_lines) {
  std::vector<std::string> block;
  const size_t result_index = test.line_index;
  std::optional<size_t> boundary;
  for (size_t i = result_index; i > 0; --i) {
    if (framing_lines.count(i - 1) != 0) {
      boundary = i - 1;
      break;
    }
  }

  // Under -j, lines following another result belong to that completed test.
  if (boundary && START_RE().is_match(lines[*boundary])) {
    for (size_t i = *boundary + 1; i < result_index; ++i) {
      for (std::string_view line : rtk::str::split(lines[i], '\n')) {
        block.push_back(std::string(rtk::str::trim_end(line)));
      }
    }
  }

  size_t index = result_index + 1;
  while (index < lines.size()) {
    if (framing_lines.count(index) != 0) {
      break;
    }
    for (std::string_view line : rtk::str::split(lines[index], '\n')) {
      block.push_back(std::string(rtk::str::trim_end(line)));
    }
    index += 1;
  }

  trim_blank_edges(block);
  return block;
}

std::optional<size_t> failed_trailer_start(const std::vector<std::string>& lines,
                                           const LineSet& framing_lines) {
  for (size_t i = lines.size(); i > 0; --i) {
    if (framing_lines.count(i - 1) != 0 &&
        rtk::str::trim(lines[i - 1]) == "The following tests FAILED:") {
      return i - 1;
    }
  }
  return std::nullopt;
}

std::vector<std::string> collect_unparsed_failed_entries(
    const std::vector<std::string>& lines, const LineSet& framing_lines,
    const std::vector<const TestCase*>& parsed_failed_tests) {
  const std::optional<size_t> start = failed_trailer_start(lines, framing_lines);
  if (!start) return std::vector<std::string>();
  std::unordered_set<uint32_t> parsed_numbers;
  for (const TestCase* test : parsed_failed_tests) parsed_numbers.insert(test->number);

  std::vector<std::string> entries;
  for (size_t i = *start + 1; i < lines.size(); ++i) {
    if (!rtk::str::starts_with(lines[i], '\t')) continue;
    const std::string entry = std::string(rtk::str::trim(lines[i]));
    const std::vector<std::string_view> words = rtk::str::split_whitespace(entry);
    std::optional<uint32_t> number;
    if (!words.empty()) number = rtk::str::parse<uint32_t>(words[0]);
    if (number && parsed_numbers.count(*number) != 0) continue;
    entries.push_back(entry);
  }
  return entries;
}

std::string format_unparsed_failed_section(const std::vector<std::string>& entries) {
  std::vector<std::string> formatted_entries;
  formatted_entries.reserve(entries.size());
  for (const auto& entry : entries) formatted_entries.push_back(fmt::format("    {}", entry));
  std::string section = std::string("failed (unparsed, raw):");
  for (size_t i = 0; i < formatted_entries.size() && i < MAX_FAILED_LIST_LINES; ++i) {
    section.push_back('\n');
    section += formatted_entries[i];
  }
  if (formatted_entries.size() > MAX_FAILED_LIST_LINES) {
    const size_t hidden = formatted_entries.size() - MAX_FAILED_LIST_LINES;
    section += fmt::format("\n    ... +{} more failed", hidden);
    const std::string all_entries_joined = rtk::str::join(formatted_entries, "\n");
    if (std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
            all_entries_joined, "ctest-failed-raw", MAX_FAILED_LIST_LINES + 1)) {
      section += fmt::format("\n    {}", *hint);
    }
  }
  return section;
}

std::vector<std::string> collect_failed_trailer(const std::vector<std::string>& lines,
                                                const LineSet& framing_lines) {
  const std::optional<size_t> start = failed_trailer_start(lines, framing_lines);
  if (!start) return std::vector<std::string>();
  std::vector<std::string> trailer;
  for (size_t i = *start + 1; i < lines.size(); ++i) {
    if (rtk::str::starts_with(lines[i], '\t')) continue;
    trailer.push_back(std::string(rtk::str::trim_end(lines[i])));
  }
  trim_blank_edges(trailer);
  return trailer;
}

void trim_blank_edges(std::vector<std::string>& lines) {
  while (!lines.empty() && rtk::str::trim(lines.front()).empty()) {
    lines.erase(lines.begin());
  }
  while (!lines.empty() && rtk::str::trim(lines.back()).empty()) {
    lines.pop_back();
  }
}

}  // namespace detail

}  // namespace rtk::cmds::system::ctest_cmd
