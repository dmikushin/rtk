//! Compacts Angular build table padding without discarding bundles or diagnostics.
#include "cmds/js/ng_cmd.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/args_utils.hpp"
#include "core/guard.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/user_dirs.hpp"
#include "core/utils.hpp"
#include "text/lib.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::js::ng_cmd {

// The private helpers Rust declares below `run` are forward-declared here
// because C++ needs them named before the call in `run`; their definitions stay
// in the Rust file's order.
namespace {

rtk::Result<int32_t> run_build(const std::vector<std::string>& args, uint8_t verbose);

bool workspace_may_watch(const rtk::Path& start);

bool known_builders(const rtk::json::Value& value);

bool contains_watch(const rtk::json::Value& value);

const rtk::Regex& SIZE();

std::vector<std::string_view> cells(std::string_view line);

std::optional<size_t> header_columns(std::string_view line);

bool is_row(std::string_view line, size_t columns);

std::string compact_line(std::string_view line);

}  // namespace

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  const std::vector<std::string> restored = rtk::core::args_utils::restore_double_dash(args);
  const std::vector<std::string>& filtered_args = restored;
  bool passthrough = !detail::should_filter(filtered_args);
  if (!passthrough) {
    // `crate::core::user_dirs::current_dir().map_or(true, |dir| workspace_may_watch(&dir))`
    rtk::Result<rtk::PathBuf> dir = rtk::core::user_dirs::current_dir();
    passthrough = dir.is_err() ? true : workspace_may_watch(dir.value());
  }
  if (passthrough) {
    return rtk::core::runner::run_passthrough("ng", filtered_args, verbose);
  }

  rtk::Result<int32_t> result = run_build(filtered_args, verbose);
  // Cancellation still delivers captured diagnostics before reproducing the signal.
  (void)rtk::io::stdout_flush();
  (void)rtk::io::stderr_flush();
  rtk::core::stream::die_by_relayed_signal();
  return result;
}

namespace {

rtk::Result<int32_t> run_build(const std::vector<std::string>& args, uint8_t verbose) {
  const std::string display = rtk::core::shell::display_args(args);
  if (verbose > 0) {
    rtk::io::eprintln("Running: ng {}", display);
  }
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  rtk::Command cmd = rtk::core::utils::resolved_command("ng");
  rtk::core::utils::child_args(cmd, args);
  // Angular warnings are stderr, even on success. The shared stdout-only runner's
  // stderr cap would hide budget diagnostics, so keep that stream in full here.
  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture_stdin_with_relay(cmd).context("Failed to run ng"));
  const std::string raw = result.combined();
  const std::string filtered = detail::filter_build(result.stdout);
  const std::optional<std::string> hint =
      rtk::core::tee::tee_and_hint(raw, "ng_build", result.exit_code);
  std::string candidate;
  if (hint && filtered != result.stdout) {
    const std::string_view separator = rtk::str::ends_with(filtered, "\n") ? "" : "\n";
    candidate = fmt::format("{}{}{}\n", filtered, separator, *hint);
  } else {
    candidate = filtered;
  }
  const std::string_view shown = rtk::core::guard::never_worse(result.stdout, candidate);
  rtk::io::print("{}", shown);
  rtk::io::eprint("{}", result.stderr);
  timer.track(fmt::format("ng {}", display), fmt::format("rtk ng {}", display), raw,
              fmt::format("{}{}", shown, result.stderr));
  return result.exit_code;
}

bool workspace_may_watch(const rtk::Path& start) {
  // Named/default configurations may enable watch without a CLI flag. Avoid
  // duplicating Angular's merge rules: any watch:true opts the workspace out.
  // JSONC/unknown configuration is also passed through rather than guessed.
  for (const rtk::Path& dir : rtk::core::user_dirs::ancestors(start)) {
    for (const char* name : {"angular.json", ".angular.json"}) {
      rtk::Result<std::string> bytes = rtk::fs::read(dir.join(rtk::Path(name)));
      if (bytes.is_ok()) {
        rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(bytes.value());
        if (parsed.is_err()) return true;
        return contains_watch(parsed.value()) || !known_builders(parsed.value());
      } else if (bytes.error().io() != nullptr &&
                 bytes.error().io()->kind == rtk::IoErrorKind::NotFound) {
        // `Err(error) if error.kind() == io::ErrorKind::NotFound => {}`
      } else {
        return true;
      }
    }
  }
  // Angular can fall back to a workspace beside its installed CLI. Without a
  // local workspace we cannot establish that the selected builder is finite.
  return true;
}

bool known_builders(const rtk::json::Value& value) {
  const rtk::json::Value* projects_value = rtk::json::get(value, "projects");
  if (projects_value == nullptr) return false;
  const rtk::json::Value::object_t* projects = rtk::json::as_object(*projects_value);
  if (projects == nullptr) return false;
  if (projects->empty()) return false;
  for (const auto& entry : *projects) {
    const rtk::json::Value& project = entry.second;
    const rtk::json::Value* targets = rtk::json::get(project, "architect");
    if (targets == nullptr) targets = rtk::json::get(project, "targets");
    const rtk::json::Value* build = targets == nullptr ? nullptr : rtk::json::get(*targets, "build");
    const rtk::json::Value* builder_value =
        build == nullptr ? nullptr : rtk::json::get(*build, "builder");
    const std::optional<std::string_view> builder =
        builder_value == nullptr ? std::nullopt : rtk::json::as_str(*builder_value);
    if (!builder) return false;
    if (*builder != "@angular/build:application" &&
        *builder != "@angular-devkit/build-angular:application" &&
        *builder != "@angular-devkit/build-angular:browser" &&
        *builder != "@angular-devkit/build-angular:browser-esbuild") {
      return false;
    }
  }
  return true;
}

bool contains_watch(const rtk::json::Value& value) {
  if (const rtk::json::Value::object_t* object = rtk::json::as_object(value)) {
    const rtk::json::Value* watch = rtk::json::get(value, "watch");
    if (watch != nullptr) {
      const std::optional<bool> as_bool = rtk::json::as_bool(*watch);
      if (as_bool.has_value() && *as_bool == true) return true;
    }
    for (const auto& entry : *object) {
      if (contains_watch(entry.second)) return true;
    }
    return false;
  }
  if (const rtk::json::Value::array_t* array = rtk::json::as_array(value)) {
    for (const rtk::json::Value& item : *array) {
      if (contains_watch(item)) return true;
    }
    return false;
  }
  return false;
}

const rtk::Regex& SIZE() {
  static const rtk::Regex re(R"(^(?:\d+(?:\.\d+)? (?:bytes|[kMGT]?B)|-)$)");
  return re;
}

std::vector<std::string_view> cells(std::string_view line) {
  const std::string_view trimmed = rtk::str::trim_end_matches_if(
      line, [](char32_t c) { return c == '\r' || c == '\n'; });
  std::vector<std::string_view> out;
  for (std::string_view cell : rtk::str::split(trimmed, '|')) {
    out.push_back(rtk::str::trim(cell));
  }
  return out;
}

std::optional<size_t> header_columns(std::string_view line) {
  // Indented lookalikes can be compiler/source context, not an Angular table.
  if (!rtk::str::starts_with(line, "Initial chunk files") &&
      !rtk::str::starts_with(line, "Lazy chunk files")) {
    return std::nullopt;
  }
  const std::vector<std::string_view> parts = cells(line);
  const bool named =
      parts[0] == "Initial chunk files" || parts[0] == "Lazy chunk files";
  if ((parts.size() == 3 && named && parts[1] == "Names" && parts[2] == "Raw size") ||
      (parts.size() == 4 && named && parts[1] == "Names" && parts[2] == "Raw size" &&
       parts[3] == "Estimated transfer size")) {
    return parts.size();
  } else {
    return std::nullopt;
  }
}

bool is_row(std::string_view line, size_t columns) {
  const std::vector<std::string_view> parts = cells(line);
  if (parts.size() != columns) return false;
  const bool first_cell_ok = rtk::str::ends_with(parts[0], ".js") ||
                             rtk::str::ends_with(parts[0], ".mjs") ||
                             rtk::str::ends_with(parts[0], ".css") ||
                             (parts[0].empty() && parts[1] == "Initial total");
  if (!first_cell_ok) return false;
  if (parts[1].empty()) return false;
  for (size_t i = 2; i < parts.size(); ++i) {
    if (!SIZE().is_match(parts[i])) return false;
  }
  return true;
}

std::string compact_line(std::string_view line) {
  std::string_view ending;
  if (rtk::str::ends_with(line, "\r\n")) {
    ending = "\r\n";
  } else if (rtk::str::ends_with(line, "\n")) {
    ending = "\n";
  } else {
    ending = "";
  }
  return fmt::format("{}{}", rtk::str::join(cells(line), " | "), ending);
}

}  // namespace

namespace detail {

bool should_filter(const std::vector<std::string>& args) {
  // Angular/yargs treats a separate option-looking argument as an option even
  // after a value-taking flag (`--output-path --watch`). We only detect flags,
  // never read their values, so do not consume them as linked value tokens.
  const std::vector<rtk::core::arg_tokenizer::Token> tokens =
      rtk::core::arg_tokenizer::tokenize(args);
  if (tokens.empty()) return false;
  const rtk::core::arg_tokenizer::Token& first = tokens.front();
  if (!(first.is_free_positional() && first.text == "build")) return false;
  for (const rtk::core::arg_tokenizer::Token& t : tokens) {
    using rtk::core::arg_tokenizer::TokenKind;
    switch (t.kind) {
      case TokenKind::Long:
        // Pass through even explicit false values: correctness before savings.
        if (t.text == "help" || t.text == "verbose" || t.text == "watch" ||
            t.text == "no-help" || t.text == "no-verbose" || t.text == "no-watch" ||
            t.text == "json-help") {
          return false;
        }
        break;
      case TokenKind::Short:
        if (t.text == "h" || t.text == "v" || t.text == "w") return false;
        break;
      default:
        break;
    }
  }
  return true;
}

std::string filter_build(std::string_view output) {
  const std::vector<std::string_view> lines = rtk::str::split_inclusive(output, '\n');
  std::string filtered;
  filtered.reserve(output.size());
  std::optional<size_t> columns;
  bool saw_table = false;
  for (size_t index = 0; index < lines.size(); ++index) {
    const std::string_view line = lines[index];
    const std::string clean = rtk::core::utils::strip_ansi(line);
    const std::optional<size_t> count = header_columns(clean);
    if (count.has_value() && index + 1 < lines.size() &&
        is_row(rtk::core::utils::strip_ansi(lines[index + 1]), *count)) {
      columns = *count;
      saw_table = true;
      filtered += compact_line(clean);
    } else if (columns.has_value() && is_row(clean, *columns)) {
      filtered += compact_line(clean);
    } else {
      // Angular separates the initial total from its rows with a blank line.
      if (!rtk::str::trim(clean).empty()) {
        columns = std::nullopt;
      }
      filtered += line;
    }
  }
  // Only remove the exact leading progress pair once a real table was recognized.
  // Error-only output and unfamiliar builders are returned unchanged.
  if (saw_table) {
    for (const std::string_view prefix :
         {"❯ Building...\n✔ Building...\n", "❯ Building...\r\n✔ Building...\r\n"}) {
      if (const std::optional<std::string_view> rest =
              rtk::str::strip_prefix(filtered, prefix)) {
        return std::string(*rest);
      }
    }
  }
  return filtered;
}

}  // namespace detail

}  // namespace rtk::cmds::js::ng_cmd
