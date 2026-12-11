// Port of src/cmds/ruby/rspec_cmd.rs.
#include "cmds/ruby/rspec_cmd.hpp"

#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::ruby::rspec_cmd {

namespace {

// rspec failures carry full backtraces — show fewer than a generic warning list.
constexpr size_t MAX_RSPEC_FAILURES = rtk::core::truncate::reduced(rtk::core::truncate::CAP_WARNINGS, 5);

// ── Noise-stripping regex patterns ──────────────────────────────────────────

const rtk::Regex& re_spring() {
  static const rtk::Regex r(R"((?i)running via spring preloader)");
  return r;
}
const rtk::Regex& re_simplecov() {
  static const rtk::Regex r(R"((?i)(coverage report|simplecov|coverage/|\.simplecov|All Files.*Lines))");
  return r;
}
const rtk::Regex& re_deprecation() {
  static const rtk::Regex r(R"(^DEPRECATION WARNING:)");
  return r;
}
const rtk::Regex& re_finished_in() {
  static const rtk::Regex r(R"(^Finished in \d)");
  return r;
}
const rtk::Regex& re_screenshot() {
  static const rtk::Regex r(R"(saved screenshot to (.+))");
  return r;
}
const rtk::Regex& re_rspec_summary() {
  static const rtk::Regex r(R"((\d+) examples?, (\d+) failures?)");
  return r;
}

/// `usize::saturating_sub`.
size_t saturating_sub(size_t a, size_t b) { return a > b ? a - b : 0; }

// ── JSON structures matching RSpec's --format json output ───────────────────

struct RspecOutput;
struct RspecExample;
struct RspecException;
struct RspecSummary;

struct RspecException {
  std::string class_;  // Rust field `r#class`
  std::string message;
  std::vector<std::string> backtrace;

  static rtk::Result<RspecException> from_json(const rtk::json::Value& v);
};

struct RspecExample {
  std::string full_description;
  std::string status;
  std::string file_path;
  uint32_t line_number = 0;
  std::optional<RspecException> exception;

  static rtk::Result<RspecExample> from_json(const rtk::json::Value& v);
};

struct RspecSummary {
  double duration = 0.0;
  size_t example_count = 0;
  size_t failure_count = 0;
  size_t pending_count = 0;
  size_t errors_outside_of_examples_count = 0;

  static rtk::Result<RspecSummary> from_json(const rtk::json::Value& v);
};

struct RspecOutput {
  std::vector<RspecExample> examples;
  RspecSummary summary;

  static rtk::Result<RspecOutput> from_json(const rtk::json::Value& v);
};

rtk::Result<RspecException> RspecException::from_json(const rtk::json::Value& v) {
  RspecException out;
  out.class_ = RTK_TRY(rtk::json::field<std::string>(v, "class"));
  out.message = RTK_TRY(rtk::json::field<std::string>(v, "message"));
  out.backtrace = RTK_TRY(rtk::json::field_or_default<std::vector<std::string>>(v, "backtrace"));
  return out;
}

rtk::Result<RspecExample> RspecExample::from_json(const rtk::json::Value& v) {
  RspecExample out;
  out.full_description = RTK_TRY(rtk::json::field<std::string>(v, "full_description"));
  out.status = RTK_TRY(rtk::json::field<std::string>(v, "status"));
  out.file_path = RTK_TRY(rtk::json::field<std::string>(v, "file_path"));
  out.line_number = RTK_TRY(rtk::json::field<uint32_t>(v, "line_number"));
  out.exception = RTK_TRY(rtk::json::field_opt<RspecException>(v, "exception"));
  return out;
}

rtk::Result<RspecSummary> RspecSummary::from_json(const rtk::json::Value& v) {
  RspecSummary out;
  out.duration = RTK_TRY(rtk::json::field<double>(v, "duration"));
  out.example_count = RTK_TRY(rtk::json::field<size_t>(v, "example_count"));
  out.failure_count = RTK_TRY(rtk::json::field<size_t>(v, "failure_count"));
  out.pending_count = RTK_TRY(rtk::json::field<size_t>(v, "pending_count"));
  out.errors_outside_of_examples_count =
      RTK_TRY(rtk::json::field_or_default<size_t>(v, "errors_outside_of_examples_count"));
  return out;
}

rtk::Result<RspecOutput> RspecOutput::from_json(const rtk::json::Value& v) {
  RspecOutput out;
  out.examples = RTK_TRY(rtk::json::field<std::vector<RspecExample>>(v, "examples"));
  out.summary = RTK_TRY(rtk::json::field<RspecSummary>(v, "summary"));
  return out;
}

}  // namespace

namespace detail {

// Declared below in Rust's order; `filter_rspec_output` and `build_rspec_summary`
// are mutual (`filter_rspec_output` calls `build_rspec_summary`, which Rust
// defines after it), so the header-visible one is forward declared here.
std::string build_rspec_summary(const RspecOutput& rspec);

/// The three helpers `filter_rspec_text` calls, defined after it in Rust's order.
bool is_numbered_failure(std::string_view line);
bool is_gem_backtrace(std::string_view line);
std::string compact_failure_block(std::string_view block);

}  // namespace detail

// ── Public entry point ───────────────────────────────────────────────────────

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::ruby_exec("rspec");

  const bool has_format = [&args] {
    for (const auto& a : args) {
      if (a == "--format" || a == "-f" || rtk::str::starts_with(a, "--format=") ||
          (rtk::str::starts_with(a, "-f") && a.size() > 2 && !rtk::str::starts_with(a, "--"))) {
        return true;
      }
    }
    return false;
  }();

  if (!has_format) {
    cmd.arg("--format").arg("json");
  }

  cmd.args(args);

  if (verbose > 0) {
    const std::string injected = has_format ? "" : " --format json";
    rtk::io::eprintln("Running: rspec{} {}", injected, rtk::str::join(args, " "));
  }

  const std::string args_display = rtk::core::shell::display_args(args);
  return rtk::core::runner::run_filtered(
      std::move(cmd), "rspec", args_display,
      [has_format](std::string_view stdout_) {
        if (has_format) {
          const std::string stripped = detail::strip_noise(stdout_);
          return detail::filter_rspec_text(stripped);
        } else {
          return detail::filter_rspec_output(stdout_);
        }
      },
      rtk::core::runner::RunOptions::stdout_only().tee("rspec"));
}

namespace detail {

// ── Noise stripping ─────────────────────────────────────────────────────────

/// Remove noise lines: Spring preloader, SimpleCov, DEPRECATION warnings,
/// "Finished in" timing line, and Capybara screenshot details (keep path only).
std::string strip_noise(std::string_view output) {
  std::vector<std::string> result;
  bool in_simplecov_block = false;

  for (std::string_view line : rtk::str::lines(output)) {
    std::string_view trimmed = rtk::str::trim(line);

    // Skip Spring preloader messages
    if (re_spring().is_match(trimmed)) {
      continue;
    }

    // Skip lines starting with "DEPRECATION WARNING:" (single-line only)
    if (re_deprecation().is_match(trimmed)) {
      continue;
    }

    // Skip "Finished in N seconds" line
    if (re_finished_in().is_match(trimmed)) {
      continue;
    }

    // SimpleCov block detection: once we see it, skip until blank line
    if (re_simplecov().is_match(trimmed)) {
      in_simplecov_block = true;
      continue;
    }
    if (in_simplecov_block) {
      if (rtk::str::trim(trimmed).empty()) {
        in_simplecov_block = false;
      }
      continue;
    }

    // Capybara screenshots: keep only the path
    if (std::optional<rtk::Captures> caps = re_screenshot().captures(trimmed)) {
      if (std::optional<rtk::Match> path = caps->get(1)) {
        result.push_back(fmt::format("[screenshot: {}]", rtk::str::trim(path->as_str())));
        continue;
      }
    }

    result.push_back(std::string(line));
  }

  return rtk::str::join(result, "\n");
}

// ── Output filtering ─────────────────────────────────────────────────────────

std::string filter_rspec_output(std::string_view output) {
  if (rtk::str::trim(output).empty()) {
    return "RSpec: No output";
  }

  // Try parsing as JSON first (happy path when --format json is injected)
  rtk::Result<RspecOutput> parsed_first =
      rtk::json::from_str(output).and_then(RspecOutput::from_json);
  if (parsed_first.is_ok()) {
    return build_rspec_summary(parsed_first.value());
  }

  // Strip noise (Spring, SimpleCov, etc.) and retry JSON parse
  const std::string stripped = strip_noise(output);
  rtk::Result<RspecOutput> parsed = rtk::json::from_str(stripped).and_then(RspecOutput::from_json);
  if (parsed.is_ok()) {
    return build_rspec_summary(parsed.value());
  } else {
    rtk::io::eprintln("[rtk] rspec: JSON parse failed ({}), using text fallback",
                      parsed.error().to_string());
  }

  return filter_rspec_text(stripped);
}

std::string build_rspec_summary(const RspecOutput& rspec) {
  const RspecSummary& s = rspec.summary;

  if (s.example_count == 0 && s.errors_outside_of_examples_count == 0) {
    return "RSpec: No examples found";
  }

  if (s.example_count == 0 && s.errors_outside_of_examples_count > 0) {
    return fmt::format("RSpec: {} errors outside of examples ({:.2f}s)",
                       s.errors_outside_of_examples_count, s.duration);
  }

  if (s.failure_count == 0 && s.errors_outside_of_examples_count == 0) {
    const size_t passed = saturating_sub(s.example_count, s.pending_count);
    std::string result = fmt::format("✓ RSpec: {} passed", passed);
    if (s.pending_count > 0) {
      result += fmt::format(", {} pending", s.pending_count);
    }
    result += fmt::format(" ({:.2f}s)", s.duration);
    return result;
  }

  const size_t passed = saturating_sub(s.example_count, s.failure_count + s.pending_count);
  std::string result = fmt::format("RSpec: {} passed, {} failed", passed, s.failure_count);
  if (s.pending_count > 0) {
    result += fmt::format(", {} pending", s.pending_count);
  }
  result += fmt::format(" ({:.2f}s)\n", s.duration);

  std::vector<const RspecExample*> failures;
  for (const RspecExample& e : rspec.examples) {
    if (e.status == "failed") failures.push_back(&e);
  }

  if (failures.empty()) {
    return std::string(rtk::str::trim(result));
  }

  result += "\nFailures:\n";

  for (size_t i = 0; i < failures.size() && i < MAX_RSPEC_FAILURES; ++i) {
    const RspecExample& example = *failures[i];
    result += fmt::format("{}. ✗ {}\n   {}:{}\n", i + 1, example.full_description,
                          example.file_path, example.line_number);

    if (example.exception) {
      const RspecException& exc = *example.exception;
      std::vector<std::string_view> class_parts = rtk::str::split(exc.class_, "::");
      const std::string_view short_class =
          class_parts.empty() ? std::string_view(exc.class_) : class_parts.back();
      std::vector<std::string_view> msg_lines = rtk::str::lines(exc.message);
      const std::string_view first_msg = msg_lines.empty() ? std::string_view("") : msg_lines.front();
      result += fmt::format("   {}: {}\n", short_class, rtk::core::utils::truncate(first_msg, 120));

      // First backtrace line not from gems/rspec internals
      for (const std::string& bt : exc.backtrace) {
        if (!rtk::str::contains(bt, "/gems/") && !rtk::str::contains(bt, "lib/rspec")) {
          result += fmt::format("   {}\n", rtk::core::utils::truncate(bt, 120));
          break;
        }
      }
    }

    if (i < std::min(failures.size(), MAX_RSPEC_FAILURES) - 1) {
      result.push_back('\n');
    }
  }

  if (failures.size() > MAX_RSPEC_FAILURES) {
    result += fmt::format("\n... +{} more failures\n", failures.size() - MAX_RSPEC_FAILURES);
  }

  return std::string(rtk::str::trim(result));
}

/// State machine text fallback parser for when JSON is unavailable.
std::string filter_rspec_text(std::string_view output) {
  enum class State {
    Header,
    Failures,
    FailedExamples,
    Summary,
  };

  State state = State::Header;
  std::vector<std::string> failures;
  std::string current_failure;
  std::string summary_line;

  for (std::string_view line : rtk::str::lines(output)) {
    std::string_view trimmed = rtk::str::trim(line);

    switch (state) {
      case State::Header:
        if (trimmed == "Failures:") {
          state = State::Failures;
        } else if (trimmed == "Failed examples:") {
          state = State::FailedExamples;
        } else if (re_rspec_summary().is_match(trimmed)) {
          summary_line = std::string(trimmed);
          state = State::Summary;
        }
        break;
      case State::Failures:
        // New failure block starts with numbered pattern like "  1) ..."
        if (is_numbered_failure(trimmed)) {
          if (!rtk::str::trim(current_failure).empty()) {
            failures.push_back(compact_failure_block(current_failure));
          }
          current_failure = std::string(trimmed);
          current_failure.push_back('\n');
        } else if (trimmed == "Failed examples:") {
          if (!rtk::str::trim(current_failure).empty()) {
            failures.push_back(compact_failure_block(current_failure));
          }
          current_failure.clear();
          state = State::FailedExamples;
        } else if (re_rspec_summary().is_match(trimmed)) {
          if (!rtk::str::trim(current_failure).empty()) {
            failures.push_back(compact_failure_block(current_failure));
          }
          current_failure.clear();
          summary_line = std::string(trimmed);
          state = State::Summary;
        } else if (!trimmed.empty()) {
          // Skip gem-internal backtrace lines
          if (is_gem_backtrace(trimmed)) {
            continue;
          }
          current_failure += trimmed;
          current_failure.push_back('\n');
        }
        break;
      case State::FailedExamples:
        if (re_rspec_summary().is_match(trimmed)) {
          summary_line = std::string(trimmed);
          state = State::Summary;
        }
        // Skip "Failed examples:" section (just rspec commands to re-run)
        break;
      case State::Summary:
        goto done;
    }
  }

done:
  // Capture remaining failure
  if (!rtk::str::trim(current_failure).empty() && state == State::Failures) {
    failures.push_back(compact_failure_block(current_failure));
  }

  // If we found a summary line, build result
  if (!summary_line.empty()) {
    if (failures.empty()) {
      return fmt::format("RSpec: {}", summary_line);
    }
    std::string result = fmt::format("RSpec: {}\n", summary_line);
    for (size_t i = 0; i < failures.size() && i < MAX_RSPEC_FAILURES; ++i) {
      result += fmt::format("{}. ✗ {}\n", i + 1, failures[i]);
      if (i < std::min(failures.size(), MAX_RSPEC_FAILURES) - 1) {
        result.push_back('\n');
      }
    }
    if (failures.size() > MAX_RSPEC_FAILURES) {
      result += fmt::format("\n... +{} more failures\n", failures.size() - MAX_RSPEC_FAILURES);
    }
    return std::string(rtk::str::trim(result));
  }

  // Fallback: look for summary anywhere
  {
    std::vector<std::string_view> all_lines = rtk::str::lines(output);
    for (auto it = all_lines.rbegin(); it != all_lines.rend(); ++it) {
      std::string_view t = rtk::str::trim(*it);
      if (rtk::str::contains(t, "example") &&
          (rtk::str::contains(t, "failure") || rtk::str::contains(t, "pending"))) {
        return fmt::format("RSpec: {}", t);
      }
    }
  }

  // Last resort: last 5 lines
  return rtk::core::utils::fallback_tail(output, "rspec", 5);
}

/// Check if a line is a numbered failure like "1) User#full_name..."
bool is_numbered_failure(std::string_view line) {
  std::string_view trimmed = rtk::str::trim(line);
  std::optional<size_t> pos = rtk::str::find(trimmed, ')');
  if (pos) {
    std::string_view prefix = rtk::str::slice(trimmed, 0, *pos);
    bool all_digits = true;
    for (char32_t c : rtk::str::chars(prefix)) {
      if (!rtk::str::is_ascii_digit(c)) {
        all_digits = false;
        break;
      }
    }
    return all_digits && !prefix.empty();
  } else {
    return false;
  }
}

/// Check if a backtrace line is from gems/rspec internals.
bool is_gem_backtrace(std::string_view line) {
  return rtk::str::contains(line, "/gems/") || rtk::str::contains(line, "lib/rspec") ||
         rtk::str::contains(line, "lib/ruby/") || rtk::str::contains(line, "vendor/bundle");
}

/// Compact a failure block: extract key info, strip verbose backtrace.
std::string compact_failure_block(std::string_view block) {
  std::vector<std::string_view> lines = rtk::str::lines(block);

  // Remove empty lines
  lines.erase(std::remove_if(lines.begin(), lines.end(),
                             [](std::string_view l) { return rtk::str::trim(l).empty(); }),
              lines.end());

  // Extract spec file:line (lines starting with # ./spec/ or # ./test/)
  std::string spec_file;
  std::vector<std::string> kept_lines;

  for (std::string_view line : lines) {
    std::string_view t = rtk::str::trim(line);
    if (rtk::str::starts_with(t, "# ./spec/") || rtk::str::starts_with(t, "# ./test/")) {
      spec_file = std::string(rtk::str::trim_start_matches(t, "# "));
    } else if (rtk::str::starts_with(t, '#') &&
               (rtk::str::contains(t, "/gems/") || rtk::str::contains(t, "lib/rspec"))) {
      // Skip gem backtrace
      continue;
    } else {
      kept_lines.push_back(std::string(t));
    }
  }

  std::string result = rtk::str::join(kept_lines, "\n   ");
  if (!spec_file.empty()) {
    result += fmt::format("\n   {}", spec_file);
  }
  return result;
}

}  // namespace detail

}  // namespace rtk::cmds::ruby::rspec_cmd
