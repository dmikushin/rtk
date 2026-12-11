//! Summarizes project dependencies from lock files and manifests.

#include "cmds/system/deps.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::system::deps {

/// Summarize project dependencies
rtk::Result<rtk::Unit> run(const rtk::Path& path, uint8_t verbose) {
  core::tracking::TimedExecution timer = core::tracking::TimedExecution::start();

  const rtk::Path dir = path.is_file() ? path.parent().value_or(rtk::Path(".")) : path;

  if (verbose > 0) {
    rtk::io::eprintln("Scanning dependencies in: {}", dir.display());
  }

  bool found = false;
  std::string rtk_out;
  std::string raw;

  const rtk::Path cargo_path = dir.join(rtk::Path("Cargo.toml"));
  if (cargo_path.exists()) {
    found = true;
    raw.append(rtk::fs::read_to_string(cargo_path).unwrap_or_default());
    rtk_out.append("Rust (Cargo.toml):\n");
    rtk_out.append(RTK_TRY(detail::summarize_cargo_str(cargo_path)));
  }

  const rtk::Path package_path = dir.join(rtk::Path("package.json"));
  if (package_path.exists()) {
    found = true;
    raw.append(rtk::fs::read_to_string(package_path).unwrap_or_default());
    rtk_out.append("Node.js (package.json):\n");
    rtk_out.append(RTK_TRY(detail::summarize_package_json_str(package_path)));
  }

  const rtk::Path requirements_path = dir.join(rtk::Path("requirements.txt"));
  if (requirements_path.exists()) {
    found = true;
    raw.append(rtk::fs::read_to_string(requirements_path).unwrap_or_default());
    rtk_out.append("Python (requirements.txt):\n");
    rtk_out.append(RTK_TRY(detail::summarize_requirements_str(requirements_path)));
  }

  const rtk::Path pyproject_path = dir.join(rtk::Path("pyproject.toml"));
  if (pyproject_path.exists()) {
    found = true;
    raw.append(rtk::fs::read_to_string(pyproject_path).unwrap_or_default());
    rtk_out.append("Python (pyproject.toml):\n");
    rtk_out.append(RTK_TRY(detail::summarize_pyproject_str(pyproject_path)));
  }

  const rtk::Path gomod_path = dir.join(rtk::Path("go.mod"));
  if (gomod_path.exists()) {
    found = true;
    raw.append(rtk::fs::read_to_string(gomod_path).unwrap_or_default());
    rtk_out.append("Go (go.mod):\n");
    rtk_out.append(RTK_TRY(detail::summarize_gomod_str(gomod_path)));
  }

  if (!found) {
    rtk_out.append(fmt::format("No dependency files found in {}", dir.display()));
  }

  const std::string_view shown = rtk::core::guard::never_worse(raw, rtk_out);
  rtk::io::print("{}", shown);
  timer.track("cat */deps", "rtk deps", raw, shown);
  return rtk::Ok();
}

namespace detail {

rtk::Result<std::string> summarize_cargo_str(const rtk::Path& path) {
  const std::string content = RTK_TRY(
      rtk::fs::read_to_string(path).with_context([&] { return fmt::format("Failed to read {}", path.display()); }));
  // The pattern contains `)"`, so the raw string takes `re` as its delimiter.
  const rtk::Regex dep_re(
      R"re(^([a-zA-Z0-9_-]+)\s*=\s*(?:"([^"]+)"|.*version\s*=\s*"([^"]+)")re");
  const rtk::Regex section_re(R"(^\[([^\]]+)\])");
  std::string current_section;
  std::vector<std::string> deps;
  std::vector<std::string> dev_deps;
  std::string out;

  for (const std::string_view line : rtk::str::lines(content)) {
    const std::optional<rtk::Captures> caps = section_re.captures(line);
    if (caps.has_value()) {
      const std::optional<rtk::Match> m = caps->get(1);
      current_section = m.has_value() ? std::string(m->as_str()) : std::string();
    } else {
      const std::optional<rtk::Captures> dep_caps = dep_re.captures(line);
      if (dep_caps.has_value()) {
        const std::optional<rtk::Match> name_m = dep_caps->get(1);
        const std::string name = name_m.has_value() ? std::string(name_m->as_str()) : std::string();
        std::optional<rtk::Match> version_m = dep_caps->get(2);
        if (!version_m.has_value()) version_m = dep_caps->get(3);
        const std::string version = version_m.has_value() ? std::string(version_m->as_str()) : "*";
        const std::string dep = fmt::format("{} ({})", name, version);
        if (current_section == "dependencies") {
          deps.push_back(dep);
        } else if (current_section == "dev-dependencies") {
          dev_deps.push_back(dep);
        }
      }
    }
  }

  if (!deps.empty()) {
    out.append(fmt::format("  Dependencies ({}):\n", deps.size()));
    for (size_t i = 0; i < deps.size() && i < MAX_DEPS; ++i) {
      out.append(fmt::format("    {}\n", deps[i]));
    }
    if (deps.size() > MAX_DEPS) {
      out.append(fmt::format("    ... +{} more\n", deps.size() - MAX_DEPS));
    }
  }
  if (!dev_deps.empty()) {
    out.append(fmt::format("  Dev ({}):\n", dev_deps.size()));
    for (size_t i = 0; i < dev_deps.size() && i < MAX_DEV_DEPS; ++i) {
      out.append(fmt::format("    {}\n", dev_deps[i]));
    }
    if (dev_deps.size() > MAX_DEV_DEPS) {
      out.append(fmt::format("    ... +{} more\n", dev_deps.size() - MAX_DEV_DEPS));
    }
  }
  return out;
}

rtk::Result<std::string> summarize_package_json_str(const rtk::Path& path) {
  const std::string content = RTK_TRY(
      rtk::fs::read_to_string(path).with_context([&] { return fmt::format("Failed to read {}", path.display()); }));
  const rtk::json::Value json = RTK_TRY(
      rtk::core::utils::from_json_str<rtk::json::Value>(content)
          .with_context([&] { return fmt::format("Failed to parse {}", path.display()); }));
  std::string out;

  const rtk::json::Value* name_v = rtk::json::get(json, "name");
  const std::optional<std::string_view> name =
      name_v != nullptr ? rtk::json::as_str(*name_v) : std::nullopt;
  if (name.has_value()) {
    const rtk::json::Value* version_v = rtk::json::get(json, "version");
    const std::optional<std::string_view> version_s =
        version_v != nullptr ? rtk::json::as_str(*version_v) : std::nullopt;
    const std::string_view version = version_s.has_value() ? *version_s : "?";
    out.append(fmt::format("  {} @ {}\n", *name, version));
  }
  const rtk::json::Value* deps_v = rtk::json::get(json, "dependencies");
  const rtk::json::Value::object_t* deps =
      deps_v != nullptr ? rtk::json::as_object(*deps_v) : nullptr;
  if (deps != nullptr) {
    out.append(fmt::format("  Dependencies ({}):\n", deps->size()));
    size_t i = 0;
    for (const auto& [dep_name, version] : *deps) {
      if (i >= MAX_DEPS) {
        out.append(fmt::format("    ... +{} more\n", deps->size() - MAX_DEPS));
        break;
      }
      const std::optional<std::string_view> vs = rtk::json::as_str(version);
      out.append(fmt::format("    {} ({})\n", dep_name, vs.has_value() ? *vs : "*"));
      ++i;
    }
  }
  const rtk::json::Value* dev_deps_v = rtk::json::get(json, "devDependencies");
  const rtk::json::Value::object_t* dev_deps =
      dev_deps_v != nullptr ? rtk::json::as_object(*dev_deps_v) : nullptr;
  if (dev_deps != nullptr) {
    out.append(fmt::format("  Dev Dependencies ({}):\n", dev_deps->size()));
    size_t i = 0;
    for (const auto& [dev_name, _] : *dev_deps) {
      if (i >= MAX_DEV_DEPS) {
        out.append(fmt::format("    ... +{} more\n", dev_deps->size() - MAX_DEV_DEPS));
        break;
      }
      out.append(fmt::format("    {}\n", dev_name));
      ++i;
    }
  }
  return out;
}

rtk::Result<std::string> summarize_requirements_str(const rtk::Path& path) {
  const std::string content = RTK_TRY(
      rtk::fs::read_to_string(path).with_context([&] { return fmt::format("Failed to read {}", path.display()); }));
  const rtk::Regex dep_re(R"(^([a-zA-Z0-9_-]+)([=<>!~]+.*)?$)");
  std::vector<std::string> deps;
  std::string out;

  for (std::string_view line_view : rtk::str::lines(content)) {
    line_view = rtk::str::trim(line_view);
    if (line_view.empty() || rtk::str::starts_with(line_view, '#')) {
      continue;
    }
    const std::optional<rtk::Captures> caps = dep_re.captures(line_view);
    if (caps.has_value()) {
      const std::optional<rtk::Match> name_m = caps->get(1);
      const std::string name = name_m.has_value() ? std::string(name_m->as_str()) : std::string();
      const std::optional<rtk::Match> version_m = caps->get(2);
      const std::string version = version_m.has_value() ? std::string(version_m->as_str()) : std::string();
      deps.push_back(fmt::format("{}{}", name, version));
    }
  }

  out.append(fmt::format("  Packages ({}):\n", deps.size()));
  for (size_t i = 0; i < deps.size() && i < MAX_DEPS; ++i) {
    out.append(fmt::format("    {}\n", deps[i]));
  }
  if (deps.size() > MAX_DEPS) {
    out.append(fmt::format("    ... +{} more\n", deps.size() - MAX_DEPS));
  }
  return out;
}

rtk::Result<std::string> summarize_pyproject_str(const rtk::Path& path) {
  const std::string content = RTK_TRY(
      rtk::fs::read_to_string(path).with_context([&] { return fmt::format("Failed to read {}", path.display()); }));
  bool in_deps = false;
  std::vector<std::string> deps;
  std::string out;

  for (std::string_view line : rtk::str::lines(content)) {
    if (rtk::str::contains(line, "dependencies") && rtk::str::contains(line, "[")) {
      in_deps = true;
      continue;
    }
    if (in_deps) {
      if (rtk::str::trim(line) == "]") {
        break;
      }
      line = rtk::str::trim_matches_if(line, [](char32_t c) {
        return c == U'"' || c == U'\'' || c == U',';
      });
      if (!line.empty()) {
        deps.push_back(std::string(line));
      }
    }
  }

  if (!deps.empty()) {
    out.append(fmt::format("  Dependencies ({}):\n", deps.size()));
    for (size_t i = 0; i < deps.size() && i < MAX_DEPS; ++i) {
      out.append(fmt::format("    {}\n", deps[i]));
    }
    if (deps.size() > MAX_DEPS) {
      out.append(fmt::format("    ... +{} more\n", deps.size() - MAX_DEPS));
    }
  }
  return out;
}

rtk::Result<std::string> summarize_gomod_str(const rtk::Path& path) {
  const std::string content = RTK_TRY(
      rtk::fs::read_to_string(path).with_context([&] { return fmt::format("Failed to read {}", path.display()); }));
  std::string module_name;
  std::string go_version;
  std::vector<std::string> deps;
  bool in_require = false;
  std::string out;

  for (std::string_view line_view : rtk::str::lines(content)) {
    const std::string_view line = rtk::str::trim(line_view);
    if (rtk::str::starts_with(line, "module ")) {
      module_name = std::string(rtk::str::trim_start_matches(line, "module "));
    } else if (rtk::str::starts_with(line, "go ")) {
      go_version = std::string(rtk::str::trim_start_matches(line, "go "));
    } else if (line == "require (") {
      in_require = true;
    } else if (line == ")") {
      in_require = false;
    } else if (in_require && !rtk::str::starts_with(line, "//")) {
      const std::vector<std::string_view> parts = rtk::str::split_whitespace(line);
      if (parts.size() >= 2) {
        deps.push_back(fmt::format("{} {}", parts[0], parts[1]));
      }
    } else if (rtk::str::starts_with(line, "require ") && !rtk::str::contains(line, "(")) {
      deps.push_back(std::string(rtk::str::trim_start_matches(line, "require ")));
    }
  }

  if (!module_name.empty()) {
    out.append(fmt::format("  {} (go {})\n", module_name, go_version));
  }
  if (!deps.empty()) {
    out.append(fmt::format("  Dependencies ({}):\n", deps.size()));
    for (size_t i = 0; i < deps.size() && i < MAX_DEPS; ++i) {
      out.append(fmt::format("    {}\n", deps[i]));
    }
    if (deps.size() > MAX_DEPS) {
      out.append(fmt::format("    ... +{} more\n", deps.size() - MAX_DEPS));
    }
  }
  return out;
}

}  // namespace detail

}  // namespace rtk::cmds::system::deps
