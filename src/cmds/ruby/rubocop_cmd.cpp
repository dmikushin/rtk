// Port of src/cmds/ruby/rubocop_cmd.rs.
#include "cmds/ruby/rubocop_cmd.hpp"

#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/tee.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::ruby::rubocop_cmd {

namespace {

// ── JSON structures matching RuboCop's --format json output ─────────────────

struct RubocopOutput;
struct RubocopFile;
struct RubocopOffense;
struct RubocopLocation;
struct RubocopSummary;

struct RubocopLocation {
  size_t start_line = 0;

  static rtk::Result<RubocopLocation> from_json(const rtk::json::Value& v);
};

struct RubocopOffense {
  std::string cop_name;
  std::string severity;
  std::string message;
  bool correctable = false;
  RubocopLocation location;

  static rtk::Result<RubocopOffense> from_json(const rtk::json::Value& v);
};

struct RubocopFile {
  std::string path;
  std::vector<RubocopOffense> offenses;

  static rtk::Result<RubocopFile> from_json(const rtk::json::Value& v);
};

struct RubocopSummary {
  size_t offense_count = 0;
  size_t target_file_count = 0;  // `#[allow(dead_code)]` in Rust
  size_t inspected_file_count = 0;
  size_t correctable_offense_count = 0;

  static rtk::Result<RubocopSummary> from_json(const rtk::json::Value& v);
};

struct RubocopOutput {
  std::vector<RubocopFile> files;
  RubocopSummary summary;

  static rtk::Result<RubocopOutput> from_json(const rtk::json::Value& v);
};

 }  // namespace

namespace detail {

/// `fn extract_leading_number` / `fn extract_autocorrect_count`: private, defined
/// after their caller in Rust's order, so forward declared here.
size_t extract_leading_number(std::string_view s);
size_t extract_autocorrect_count(std::string_view s);

}  // namespace detail

namespace {

rtk::Result<RubocopLocation> RubocopLocation::from_json(const rtk::json::Value& v) {
  RubocopLocation out;
  out.start_line = RTK_TRY(rtk::json::field<size_t>(v, "start_line"));
  return out;
}

rtk::Result<RubocopOffense> RubocopOffense::from_json(const rtk::json::Value& v) {
  RubocopOffense out;
  out.cop_name = RTK_TRY(rtk::json::field<std::string>(v, "cop_name"));
  out.severity = RTK_TRY(rtk::json::field<std::string>(v, "severity"));
  out.message = RTK_TRY(rtk::json::field<std::string>(v, "message"));
  out.correctable = RTK_TRY(rtk::json::field<bool>(v, "correctable"));
  out.location = RTK_TRY(rtk::json::field<RubocopLocation>(v, "location"));
  return out;
}

rtk::Result<RubocopFile> RubocopFile::from_json(const rtk::json::Value& v) {
  RubocopFile out;
  out.path = RTK_TRY(rtk::json::field<std::string>(v, "path"));
  out.offenses = RTK_TRY(rtk::json::field<std::vector<RubocopOffense>>(v, "offenses"));
  return out;
}

rtk::Result<RubocopSummary> RubocopSummary::from_json(const rtk::json::Value& v) {
  RubocopSummary out;
  out.offense_count = RTK_TRY(rtk::json::field<size_t>(v, "offense_count"));
  out.target_file_count = RTK_TRY(rtk::json::field<size_t>(v, "target_file_count"));
  out.inspected_file_count = RTK_TRY(rtk::json::field<size_t>(v, "inspected_file_count"));
  out.correctable_offense_count =
      RTK_TRY(rtk::json::field_or_default<size_t>(v, "correctable_offense_count"));
  return out;
}

rtk::Result<RubocopOutput> RubocopOutput::from_json(const rtk::json::Value& v) {
  RubocopOutput out;
  out.files = RTK_TRY(rtk::json::field<std::vector<RubocopFile>>(v, "files"));
  out.summary = RTK_TRY(rtk::json::field<RubocopSummary>(v, "summary"));
  return out;
}

}  // namespace

// ── Public entry point ───────────────────────────────────────────────────────

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::ruby_exec("rubocop");

  const bool is_autocorrect = [&args] {
    for (const auto& a : args) {
      if (a == "-a" || a == "-A" || a == "--auto-correct" || a == "--auto-correct-all") return true;
    }
    return false;
  }();

  const bool has_format = [&args] {
    for (const auto& a : args) {
      if (rtk::str::starts_with(a, "--format") || rtk::str::starts_with(a, "-f")) return true;
    }
    return false;
  }();

  if (!has_format && !is_autocorrect) {
    cmd.arg("--format").arg("json");
  }

  cmd.args(args);

  if (verbose > 0) {
    rtk::io::eprintln("Running: rubocop {}", rtk::str::join(args, " "));
  }

  const std::string args_display = rtk::core::shell::display_args(args);
  return rtk::core::runner::run_filtered(
      std::move(cmd), "rubocop", args_display,
      [has_format, is_autocorrect](std::string_view stdout_) {
        if (has_format || is_autocorrect) {
          return detail::filter_rubocop_text(stdout_);
        } else {
          return detail::filter_rubocop_json(stdout_);
        }
      },
      rtk::core::runner::RunOptions::stdout_only().tee("rubocop"));
}

namespace detail {

// ── JSON filtering ───────────────────────────────────────────────────────────

/// Rank severity for ordering: lower = more severe.
uint8_t severity_rank(std::string_view severity) {
  if (severity == "fatal" || severity == "error") {
    return 0;
  } else if (severity == "warning") {
    return 1;
  } else if (severity == "convention" || severity == "refactor" || severity == "info") {
    return 2;
  } else {
    return 3;
  }
}

std::string filter_rubocop_json(std::string_view output) {
  if (rtk::str::trim(output).empty()) {
    return "RuboCop: No output";
  }

  rtk::Result<RubocopOutput> parsed =
      rtk::json::from_str(output).and_then(RubocopOutput::from_json);
  if (parsed.is_err()) {
    rtk::io::eprintln("[rtk] rubocop: JSON parse failed ({})", parsed.error().to_string());
    return rtk::core::utils::fallback_tail(output, "rubocop (JSON parse error)", 5);
  }
  const RubocopOutput& rubocop = parsed.value();

  const RubocopSummary& s = rubocop.summary;

  if (s.offense_count == 0) {
    return fmt::format("ok ✓ rubocop ({} files)", s.inspected_file_count);
  }

  // When correctable_offense_count is 0, it could mean the field was absent
  // (older RuboCop) or genuinely zero. Manual count as consistent fallback.
  size_t correctable_count;
  if (s.correctable_offense_count > 0) {
    correctable_count = s.correctable_offense_count;
  } else {
    correctable_count = 0;
    for (const RubocopFile& f : rubocop.files) {
      for (const RubocopOffense& o : f.offenses) {
        if (o.correctable) ++correctable_count;
      }
    }
  }

  std::string result = fmt::format("rubocop: {} offenses ({} files)\n", s.offense_count,
                                   s.inspected_file_count);

  // Build list of files with offenses, sorted by worst severity then file path
  std::vector<const RubocopFile*> files_with_offenses;
  for (const RubocopFile& f : rubocop.files) {
    if (!f.offenses.empty()) files_with_offenses.push_back(&f);
  }

  // Sort files: worst severity first, then alphabetically
  std::stable_sort(files_with_offenses.begin(), files_with_offenses.end(),
                   [](const RubocopFile* a, const RubocopFile* b) {
                     uint8_t a_worst = 3;
                     {
                       bool any = false;
                       for (const RubocopOffense& o : a->offenses) {
                         uint8_t r = severity_rank(o.severity);
                         if (!any || r < a_worst) a_worst = r;
                         any = true;
                       }
                     }
                     uint8_t b_worst = 3;
                     {
                       bool any = false;
                       for (const RubocopOffense& o : b->offenses) {
                         uint8_t r = severity_rank(o.severity);
                         if (!any || r < b_worst) b_worst = r;
                         any = true;
                       }
                     }
                     if (a_worst != b_worst) return a_worst < b_worst;
                     return a->path < b->path;
                   });

  const size_t max_files = 10;
  const size_t max_offenses_per_file = 5;

  for (size_t fi = 0; fi < files_with_offenses.size() && fi < max_files; ++fi) {
    const RubocopFile& file = *files_with_offenses[fi];
    const std::string short_path = compact_ruby_path(file.path);
    result += fmt::format("\n{}\n", short_path);

    // Sort offenses within file: by severity rank, then by line number
    std::vector<const RubocopOffense*> sorted_offenses;
    for (const RubocopOffense& o : file.offenses) sorted_offenses.push_back(&o);
    std::stable_sort(sorted_offenses.begin(), sorted_offenses.end(),
                     [](const RubocopOffense* a, const RubocopOffense* b) {
                       if (severity_rank(a->severity) != severity_rank(b->severity)) {
                         return severity_rank(a->severity) < severity_rank(b->severity);
                       }
                       return a->location.start_line < b->location.start_line;
                     });

    for (size_t oi = 0; oi < sorted_offenses.size() && oi < max_offenses_per_file; ++oi) {
      const RubocopOffense& offense = *sorted_offenses[oi];
      std::vector<std::string_view> msg_lines = rtk::str::lines(offense.message);
      const std::string_view first_msg_line =
          msg_lines.empty() ? std::string_view("") : msg_lines.front();
      result += fmt::format("  :{} {} — {}\n", offense.location.start_line, offense.cop_name,
                            first_msg_line);
    }
    if (sorted_offenses.size() > max_offenses_per_file) {
      result += fmt::format("  … +{} more\n", sorted_offenses.size() - max_offenses_per_file);
    }
  }

  if (files_with_offenses.size() > max_files) {
    result += fmt::format("\n… +{} more files\n", files_with_offenses.size() - max_files);
    std::vector<std::string> all_files;
    all_files.reserve(files_with_offenses.size());
    for (const RubocopFile* f : files_with_offenses) all_files.push_back(compact_ruby_path(f->path));
    const std::string all_files_joined = rtk::str::join(all_files, "\n");
    if (std::optional<std::string> hint =
            rtk::core::tee::force_tee_tail_hint(all_files_joined, "rubocop-files", max_files + 1)) {
      result += fmt::format("  {}\n", *hint);
    }
  }

  if (correctable_count > 0) {
    result += fmt::format("\n({} correctable, run `rubocop -A`)", correctable_count);
  }

  return std::string(rtk::str::trim(result));
}

// ── Text fallback ────────────────────────────────────────────────────────────

std::string filter_rubocop_text(std::string_view output) {
  // Check for Ruby/Bundler errors first -- show error, truncated to avoid excessive tokens
  for (std::string_view line : rtk::str::lines(output)) {
    std::string_view t = rtk::str::trim(line);
    if (rtk::str::contains(t, "cannot load such file") ||
        rtk::str::contains(t, "Bundler::GemNotFound") ||
        rtk::str::contains(t, "Gem::MissingSpecError") ||
        rtk::str::starts_with(t, "rubocop: command not found") ||
        rtk::str::starts_with(t, "rubocop: No such file")) {
      std::vector<std::string_view> trimmed_lines = rtk::str::lines(rtk::str::trim(output));
      std::vector<std::string_view> error_lines;
      for (size_t i = 0; i < trimmed_lines.size() && i < 20; ++i) {
        error_lines.push_back(trimmed_lines[i]);
      }
      const std::string truncated = rtk::str::join(error_lines, "\n");
      const size_t total_lines = trimmed_lines.size();
      if (total_lines > 20) {
        return fmt::format("RuboCop error:\n{}\n... ({} more lines)", truncated, total_lines - 20);
      }
      return fmt::format("RuboCop error:\n{}", truncated);
    }
  }

  // Detect autocorrect summary: "N files inspected, M offenses detected, K offenses autocorrected"
  {
    std::vector<std::string_view> all_lines = rtk::str::lines(output);
    for (auto it = all_lines.rbegin(); it != all_lines.rend(); ++it) {
      std::string_view t = rtk::str::trim(*it);
      if (rtk::str::contains(t, "inspected") && rtk::str::contains(t, "autocorrected")) {
        // Extract counts for compact autocorrect message
        const size_t files = extract_leading_number(t);
        const size_t corrected = extract_autocorrect_count(t);
        if (files > 0 && corrected > 0) {
          return fmt::format("ok ✓ rubocop -A ({} files, {} autocorrected)", files, corrected);
        }
        return fmt::format("RuboCop: {}", t);
      }
      if (rtk::str::contains(t, "inspected") &&
          (rtk::str::contains(t, "offense") || rtk::str::contains(t, "no offenses"))) {
        if (rtk::str::contains(t, "no offenses")) {
          const size_t files = extract_leading_number(t);
          if (files > 0) {
            return fmt::format("ok ✓ rubocop ({} files)", files);
          }
          return "ok ✓ rubocop (no offenses)";
        }
        return fmt::format("RuboCop: {}", t);
      }
    }
  }
  // Last resort: last 5 lines
  return rtk::core::utils::fallback_tail(output, "rubocop", 5);
}

/// Extract leading number from a string like "15 files inspected".
size_t extract_leading_number(std::string_view s) {
  std::vector<std::string_view> words = rtk::str::split_whitespace(s);
  if (!words.empty()) {
    if (std::optional<size_t> n = rtk::str::parse<size_t>(words.front())) {
      return *n;
    }
  }
  return 0;
}

/// Extract autocorrect count from summary like "... 3 offenses autocorrected".
size_t extract_autocorrect_count(std::string_view s) {
  // Look for "N offenses autocorrected" near end
  std::vector<std::string_view> parts = rtk::str::split(s, ',');
  for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
    std::string_view t = rtk::str::trim(*it);
    if (rtk::str::contains(t, "autocorrected")) {
      return extract_leading_number(t);
    }
  }
  return 0;
}

/// Compact Ruby file path by finding the nearest Rails convention directory
/// and stripping the absolute path prefix.
std::string compact_ruby_path(std::string_view path_in) {
  const std::string path = rtk::str::replace(path_in, "\\", "/");

  for (std::string_view prefix :
       {"app/models/", "app/controllers/", "app/views/", "app/helpers/", "app/services/",
        "app/jobs/", "app/mailers/", "lib/", "spec/", "test/", "config/"}) {
    if (std::optional<size_t> pos = rtk::str::find(path, prefix)) {
      return std::string(rtk::str::slice(path, *pos));
    }
  }

  // Generic: strip up to last known directory marker
  if (std::optional<size_t> pos = rtk::str::rfind(path, "/app/")) {
    return std::string(rtk::str::slice(path, *pos + 1));
  }
  if (std::optional<size_t> pos = rtk::str::rfind(path, '/')) {
    return std::string(rtk::str::slice(path, *pos + 1));
  }
  return path;
}

}  // namespace detail

}  // namespace rtk::cmds::ruby::rubocop_cmd
