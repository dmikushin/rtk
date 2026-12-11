// Port of src/cmds/php/phpt_cmd.rs.
#include "cmds/php/phpt_cmd.hpp"

#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::php::phpt_cmd {

void Counts::inc(Status s) {
  switch (s) {
    case Status::Pass:
      this->pass += 1;
      break;
    case Status::Fail:
      this->fail += 1;
      break;
    case Status::Skip:
      this->skip += 1;
      break;
    case Status::Bork:
      this->bork += 1;
      break;
    case Status::Warn:
      this->warn += 1;
      break;
    case Status::Leak:
      this->leak += 1;
      break;
    case Status::Xfail:
      this->xfail += 1;
      break;
    case Status::Xleak:
      this->xleak += 1;
      break;
  }
}

size_t Counts::total() const {
  return this->pass + this->fail + this->skip + this->bork + this->warn + this->leak + this->xfail +
         this->xleak;
}

// XFAIL/XLEAK are expected results, not failures — mirrors run-tests.php,
// which reports them under "Expected fail"/"Expected leak", not "Tests failed".
size_t Counts::broken_total() const { return this->fail + this->bork + this->leak; }

namespace detail {

bool Parsed::looks_like_run_tests() const {
  return this->summary_counts.has_value() || this->scanned_counts.total() > 0 ||
         !this->env.version.empty();
}

Parsed parse(std::string_view stripped) {
  // Matches a status line. Anchor: either start-of-line ("FAIL desc [x.phpt]")
  // or immediately after the test bracket ("TEST N/M [x.phpt]PASS desc [x.phpt]").
  // We only accept the token after `]` or at line start so that prose like
  // "FAILED TEST SUMMARY" does not match.
  static const rtk::Regex STATUS_RE(
      R"((?:^|\])(PASS|FAIL|SKIP|BORK|WARN|XLEAK|LEAK|XFAIL)\s+(.*?)\s*\[([^\[\]]+\.phpt)\])");
  static const rtk::Regex STAT_RE(
      R"(^\s*(Tests passed|Tests failed|Tests skipped|Tests warned|Expected fail|Expected leak|Tests leaked|Tests borked)\s*:\s*(\d+))");
  static const rtk::Regex NUMBER_OF_TESTS_RE(R"(^\s*Number of tests\s*:\s*(\d+))");
  static const rtk::Regex TIME_RE(R"(^\s*Time taken\s*:\s*([0-9.]+))");

  Parsed p{};
  std::vector<std::string> diff_buf;
  size_t diff_total = 0;
  std::optional<std::pair<std::vector<std::string>, size_t>> pending_diff;
  bool in_diff = false;

  for (std::string_view raw_line : rtk::str::lines(stripped)) {
    const std::string_view line = rtk::str::trim_end(raw_line);

    if (line == "========DIFF========") {
      diff_buf.clear();
      diff_total = 0;
      in_diff = true;
      continue;
    }
    if (line == "========DONE========") {
      in_diff = false;
      pending_diff = std::make_pair(std::move(diff_buf), diff_total);
      diff_buf = std::vector<std::string>();
      continue;
    }
    if (in_diff) {
      // Only the first MAX_DIFF_LINES_PER_FAILURE lines are ever shown, so
      // stop buffering past that — but keep counting for the overflow note.
      diff_total += 1;
      if (diff_buf.size() < MAX_DIFF_LINES_PER_FAILURE) {
        diff_buf.push_back(std::string(line));
      }
      continue;
    }

    // Rust's `if let` chains: each is a fresh statement, so an earlier match
    // still lets the later ones run (they are guarded by is_empty()).
    if (p.env.version.empty()) {
      if (std::optional<std::string_view> rest = rtk::str::strip_prefix(line, "PHP_VERSION")) {
        p.env.version = after_colon(*rest);
      }
    }
    if (p.env.sapi.empty()) {
      if (std::optional<std::string_view> rest = rtk::str::strip_prefix(line, "PHP_SAPI")) {
        p.env.sapi = after_colon(*rest);
      }
    }
    if (p.env.os.empty()) {
      if (std::optional<std::string_view> rest = rtk::str::strip_prefix(line, "PHP_OS")) {
        const std::string val = after_colon(*rest);
        const std::vector<std::string_view> parts = rtk::str::split(val, " - ");
        const std::string_view head = parts.empty() ? std::string_view(val) : parts[0];
        p.env.os = std::string(rtk::str::trim(head));
      }
    }

    if (std::optional<rtk::Captures> cap = STATUS_RE.captures(line)) {
      const std::string_view status_word = (*cap)[1];
      Status status = Status::Fail;
      if (status_word == "PASS") {
        status = Status::Pass;
      } else if (status_word == "FAIL") {
        status = Status::Fail;
      } else if (status_word == "SKIP") {
        status = Status::Skip;
      } else if (status_word == "BORK") {
        status = Status::Bork;
      } else if (status_word == "WARN") {
        status = Status::Warn;
      } else if (status_word == "LEAK") {
        status = Status::Leak;
      } else if (status_word == "XFAIL") {
        status = Status::Xfail;
      } else if (status_word == "XLEAK") {
        status = Status::Xleak;
      } else {
        continue;
      }
      p.scanned_counts.inc(status);
      if (status == Status::Fail || status == Status::Bork || status == Status::Leak) {
        std::vector<std::string> diff;
        size_t total = 0;
        if (pending_diff) {
          diff = std::move(pending_diff->first);
          total = pending_diff->second;
        }
        pending_diff.reset();
        Failure failure;
        failure.path = std::string((*cap)[3]);
        failure.description = std::string(rtk::str::trim((*cap)[2]));
        failure.diff = std::move(diff);
        failure.diff_total = total;
        p.failures.push_back(std::move(failure));
      } else {
        pending_diff.reset();
      }
      continue;
    }

    if (std::optional<rtk::Captures> cap = NUMBER_OF_TESTS_RE.captures(line)) {
      p.total_tests = rtk::str::parse<size_t>((*cap)[1]);
      continue;
    }
    if (std::optional<rtk::Captures> cap = TIME_RE.captures(line)) {
      p.time_seconds = rtk::str::parse<double>((*cap)[1]);
      continue;
    }
    if (std::optional<rtk::Captures> cap = STAT_RE.captures(line)) {
      const size_t n = rtk::str::parse<size_t>((*cap)[2]).value_or(0);
      if (!p.summary_counts) p.summary_counts = Counts{};
      Counts& sc = *p.summary_counts;
      const std::string_view which = (*cap)[1];
      if (which == "Tests passed") {
        sc.pass = n;
      } else if (which == "Tests failed") {
        sc.fail = n;
      } else if (which == "Tests skipped") {
        sc.skip = n;
      } else if (which == "Tests warned") {
        sc.warn = n;
      } else if (which == "Expected fail") {
        sc.xfail = n;
      } else if (which == "Expected leak") {
        sc.xleak = n;
      } else if (which == "Tests leaked") {
        sc.leak = n;
      } else if (which == "Tests borked") {
        sc.bork = n;
      }
    }
  }

  return p;
}

std::string after_colon(std::string_view s) {
  if (std::optional<size_t> i = rtk::str::find(s, ':')) {
    return std::string(rtk::str::trim(rtk::str::slice(s, *i + 1)));
  }
  return std::string();
}

std::string build_summary(const Parsed& p) {
  const Counts counts = p.summary_counts ? *p.summary_counts : p.scanned_counts;

  if (counts.total() == 0) {
    return "phpt: no tests ran";
  }

  std::string out;

  const size_t total_n = p.total_tests ? *p.total_tests : counts.total();
  out += fmt::format("phpt: {} passed", counts.pass);
  if (counts.fail > 0) {
    out += fmt::format(", {} failed", counts.fail);
  }
  if (counts.skip > 0) {
    out += fmt::format(", {} skipped", counts.skip);
  }
  if (counts.xfail > 0) {
    out += fmt::format(", {} xfailed", counts.xfail);
  }
  if (counts.warn > 0) {
    out += fmt::format(", {} warned", counts.warn);
  }
  if (counts.bork > 0) {
    out += fmt::format(", {} borked", counts.bork);
  }
  if (counts.leak > 0) {
    out += fmt::format(", {} leaked", counts.leak);
  }
  if (counts.xleak > 0) {
    out += fmt::format(", {} xleaked", counts.xleak);
  }
  out += fmt::format("  ({} total", total_n);
  if (p.time_seconds) {
    out += fmt::format(", {:.1f}s", *p.time_seconds);
  }
  out.push_back(')');
  out.push_back('\n');

  std::vector<std::string> env_parts;
  if (!p.env.version.empty()) {
    env_parts.push_back(fmt::format("PHP {}", p.env.version));
  }
  if (!p.env.sapi.empty()) {
    env_parts.push_back(fmt::format("SAPI {}", p.env.sapi));
  }
  if (!p.env.os.empty()) {
    env_parts.push_back(fmt::format("OS {}", p.env.os));
  }
  if (!env_parts.empty()) {
    out += rtk::str::join(env_parts, "  ");
    out.push_back('\n');
  }

  if (counts.broken_total() == 0) {
    return std::string(rtk::str::trim_end(out));
  }

  out.push_back('\n');
  out += fmt::format("FAILURES ({}):\n", counts.broken_total());

  // Counts can come from the summary block while the per-test lines were
  // truncated out of the capture, so we know how many broke but have no diffs.
  // Print the header (above) and say so, rather than silently dropping it.
  if (p.failures.empty()) {
    out += "  (per-test details unavailable — output truncated)\n";
    return std::string(rtk::str::trim_end(out));
  }

  for (size_t i = 0; i < p.failures.size() && i < MAX_FAILURES_SHOWN; ++i) {
    const Failure& f = p.failures[i];
    if (i > 0) {
      out.push_back('\n');
    }
    out += "  ";
    out += f.path;
    if (!f.description.empty()) {
      out += " -- ";
      out += f.description;
    }
    out.push_back('\n');
    for (const std::string& line : f.diff) {
      out += "    ";
      out += line;
      out.push_back('\n');
    }
    if (f.diff_total > f.diff.size()) {
      out += fmt::format("    ... +{} more diff lines\n", f.diff_total - f.diff.size());
    }
  }

  if (p.failures.size() > MAX_FAILURES_SHOWN) {
    out += fmt::format("\n... +{} more failures\n", p.failures.size() - MAX_FAILURES_SHOWN);
  }

  return std::string(rtk::str::trim_end(out));
}

/// run-tests.php prints the DIFF block only when the caller passes --show-diff or
/// --show-all (or selects a single test). Every other --show-* switch (--show-slow,
/// --show-mem, --show-out, …) leaves failures diff-less, so they must not suppress
/// the --show-diff we inject.
bool args_already_show_diff(const std::vector<std::string>& args) {
  for (const std::string& a : args) {
    if (a == "--show-diff" || a == "--show-all") return true;
  }
  return false;
}

}  // namespace detail

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command("php");
  cmd.arg("run-tests.php");
  // The diff is what makes a failure actionable, and the filter caps it at
  // MAX_DIFF_LINES_PER_FAILURE regardless, so request it unless the caller
  // already did.
  const bool shows_diff = detail::args_already_show_diff(args);
  if (!shows_diff) {
    cmd.arg("--show-diff");
  }
  for (const std::string& a : args) {
    cmd.arg(a);
  }

  if (verbose > 0) {
    const char* injected = shows_diff ? "" : "--show-diff ";
    rtk::io::eprintln("Running: php run-tests.php {}{}", injected, rtk::str::join(args, " "));
  }

  const std::string args_display = rtk::core::shell::display_args(args);
  return rtk::core::runner::run_filtered(std::move(cmd), "phpt", args_display, filter_phpt_output,
                                         rtk::core::runner::RunOptions::with_tee("phpt"));
}

std::string filter_phpt_output(std::string_view raw) {
  // Serial runs (no -j) redraw the progress line, so a status arrives as
  // "TEST 1/2 [x.phpt]\rFAIL desc [x.phpt]". Each CR segment is its own
  // rendered line; splitting on it is what lets the status anchor match.
  const std::string stripped = rtk::str::replace(rtk::text::strip_ansi(raw), '\r', "\n");
  const detail::Parsed parsed = detail::parse(stripped);
  // A startup failure (no run-tests.php in cwd, php missing) produces nothing
  // parseable, and its diagnostic is on stderr. Summarising that as "no tests
  // ran" would drop the only line explaining why.
  if (!parsed.looks_like_run_tests()) {
    return std::string(rtk::str::trim_end(stripped));
  }
  return detail::build_summary(parsed);
}

}  // namespace rtk::cmds::php::phpt_cmd
