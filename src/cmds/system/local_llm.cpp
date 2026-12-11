// Summarizes source files using heuristic analysis — no external model needed.
#include "cmds/system/local_llm.hpp"

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/filter.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace rtk::cmds::system::local_llm {

rtk::Result<rtk::Unit> run(const rtk::Path& file, std::string_view /*model*/,
                           bool /*force_download*/, uint8_t verbose) {
  if (verbose > 0) {
    rtk::io::eprintln("Analyzing: {}", file.display());
  }

  std::string content = RTK_TRY(rtk::fs::read_to_string(file).with_context([&] {
    return fmt::format("Failed to read file: {}", file.display());
  }));

  const std::optional<std::string> extension = file.extension();
  const rtk::core::filter::Language lang =
      extension.has_value()
          ? rtk::core::filter::from_extension(*extension)
          : rtk::core::filter::Language::Unknown;

  const detail::CodeSummary summary = detail::analyze_code(content, lang);

  rtk::io::println("{}", summary.line1);
  rtk::io::println("{}", summary.line2);

  return rtk::Ok();
}

namespace detail {

namespace {

using rtk::core::filter::Language;

// Declared ahead of its Rust definition below so `extract_imports` can call it;
// the definition keeps its place in the Rust file's order.
bool is_std_import(std::string_view name, const Language& lang);

std::string lang_display_name(const Language& lang) {
  switch (lang) {
    case Language::Rust:
      return "Rust";
    case Language::Python:
      return "Python";
    case Language::JavaScript:
      return "JavaScript";
    case Language::TypeScript:
      return "TypeScript";
    case Language::Go:
      return "Go";
    case Language::C:
      return "C";
    case Language::Cpp:
      return "C++";
    case Language::Java:
      return "Java";
    case Language::Ruby:
      return "Ruby";
    case Language::Shell:
      return "Shell";
    case Language::Data:
      return "Data";
    case Language::Unknown:
      return "Code";
  }
  return "Code";
}

std::vector<std::string> extract_imports(std::string_view content, const Language& lang) {
  std::optional<std::string_view> pattern;
  switch (lang) {
    case Language::Rust:
      pattern = R"re(^use\s+([a-zA-Z_][a-zA-Z0-9_]*(?:::[a-zA-Z_][a-zA-Z0-9_]*)?))re";
      break;
    case Language::Python:
      pattern = R"(^(?:from\s+(\S+)|import\s+(\S+)))";
      break;
    case Language::JavaScript:
    case Language::TypeScript:
      pattern = R"re((?:import.*from\s+['"]([^'"]+)['"]|require\(['"]([^'"]+)['"]\)))re";
      break;
    case Language::Go:
      pattern = R"re(^\s*"([^"]+)"$)re";
      break;
    default:
      return {};
  }

  const rtk::Regex re(*pattern);
  std::vector<std::string> imports;
  std::unordered_set<std::string> seen;

  for (std::string_view line : rtk::str::lines(content)) {
    std::optional<rtk::Captures> caps = re.captures(line);
    if (caps.has_value()) {
      std::optional<rtk::Match> m = caps->get(1);
      if (!m) m = caps->get(2);
      std::optional<std::string> import;
      if (m) import = std::string(m->as_str());
      if (import.has_value()) {
        const std::vector<std::string_view> parts = rtk::str::split(*import, "::");
        const std::string base =
            std::string(parts.empty() ? std::string_view(*import) : parts.front());
        if (!seen.contains(base) && !is_std_import(base, lang)) {
          seen.insert(base);
          imports.push_back(base);
        }
      }
    }
  }

  // `imports.into_iter().take(5).collect()`
  if (imports.size() > 5) imports.resize(5);
  return imports;
}

bool is_std_import(std::string_view name, const Language& lang) {
  switch (lang) {
    case Language::Rust:
      return name == "std" || name == "core" || name == "alloc";
    case Language::Python:
      return name == "os" || name == "sys" || name == "re" || name == "json" ||
             name == "typing";
    default:
      return false;
  }
}

std::vector<std::string> extract_functions(std::string_view content, const Language& lang) {
  std::optional<std::string_view> pattern;
  switch (lang) {
    case Language::Rust:
      pattern = R"((?:pub\s+)?(?:async\s+)?fn\s+([a-zA-Z_][a-zA-Z0-9_]*))";
      break;
    case Language::Python:
      pattern = R"(def\s+([a-zA-Z_][a-zA-Z0-9_]*))";
      break;
    case Language::JavaScript:
    case Language::TypeScript:
      pattern =
          R"re((?:async\s+)?function\s+([a-zA-Z_][a-zA-Z0-9_]*)|(?:const|let|var)\s+([a-zA-Z_][a-zA-Z0-9_]*)\s*=\s*(?:async\s+)?\()re";
      break;
    case Language::Go:
      pattern = R"(func\s+(?:\([^)]+\)\s+)?([a-zA-Z_][a-zA-Z0-9_]*))";
      break;
    default:
      return {};
  }

  const rtk::Regex re(*pattern);
  std::vector<std::string> functions;

  for (std::string_view line : rtk::str::lines(content)) {
    std::optional<rtk::Captures> caps = re.captures(line);
    if (caps.has_value()) {
      std::optional<rtk::Match> m = caps->get(1);
      if (!m) m = caps->get(2);
      std::optional<std::string> name;
      if (m) name = std::string(m->as_str());
      if (name.has_value() && !rtk::str::starts_with(*name, "test_") && *name != "main" &&
          *name != "new") {
        functions.push_back(*name);
      }
    }
  }

  // `functions.into_iter().take(10).collect()`
  if (functions.size() > 10) functions.resize(10);
  return functions;
}

std::vector<std::string> extract_structs(std::string_view content, const Language& lang) {
  std::optional<std::string_view> pattern;
  switch (lang) {
    case Language::Rust:
      pattern = R"((?:pub\s+)?(?:struct|enum)\s+([a-zA-Z_][a-zA-Z0-9_]*))";
      break;
    case Language::Python:
      pattern = R"(class\s+([a-zA-Z_][a-zA-Z0-9_]*))";
      break;
    case Language::TypeScript:
      pattern = R"((?:interface|class|type)\s+([a-zA-Z_][a-zA-Z0-9_]*))";
      break;
    case Language::Go:
      pattern = R"(type\s+([a-zA-Z_][a-zA-Z0-9_]*)\s+struct)";
      break;
    case Language::Java:
      pattern = R"((?:public\s+)?class\s+([a-zA-Z_][a-zA-Z0-9_]*))";
      break;
    default:
      return {};
  }

  const rtk::Regex re(*pattern);
  std::vector<std::string> structs;
  for (const rtk::Captures& caps : re.captures_iter(content)) {
    std::optional<rtk::Match> m = caps.get(1);
    if (m) structs.push_back(std::string(m->as_str()));
    if (structs.size() >= 10) break;
  }
  return structs;
}

std::vector<std::string> extract_traits(std::string_view content, const Language& lang) {
  std::optional<std::string_view> pattern;
  switch (lang) {
    case Language::Rust:
      pattern = R"((?:pub\s+)?trait\s+([a-zA-Z_][a-zA-Z0-9_]*))";
      break;
    case Language::TypeScript:
      pattern = R"(interface\s+([a-zA-Z_][a-zA-Z0-9_]*))";
      break;
    default:
      return {};
  }

  const rtk::Regex re(*pattern);
  std::vector<std::string> traits;
  for (const rtk::Captures& caps : re.captures_iter(content)) {
    std::optional<rtk::Match> m = caps.get(1);
    if (m) traits.push_back(std::string(m->as_str()));
    if (traits.size() >= 5) break;
  }
  return traits;
}

std::vector<std::string> detect_patterns(std::string_view content, const Language& lang) {
  std::vector<std::string> patterns;

  // Common patterns
  if (rtk::str::contains(content, "async") && rtk::str::contains(content, "await")) {
    patterns.push_back("async");
  }

  switch (lang) {
    case Language::Rust: {
      if (rtk::str::contains(content, "impl") && rtk::str::contains(content, "for")) {
        patterns.push_back("trait impl");
      }
      if (rtk::str::contains(content, "#[derive")) {
        patterns.push_back("derive");
      }
      if (rtk::str::contains(content, "Result<") || rtk::str::contains(content, "anyhow::")) {
        patterns.push_back("error handling");
      }
      if (rtk::str::contains(content, "#[test]")) {
        patterns.push_back("tests");
      }
      if (rtk::str::contains(content, "Box<dyn") || rtk::str::contains(content, "&dyn")) {
        patterns.push_back("dyn dispatch");
      }
      break;
    }
    case Language::Python: {
      if (rtk::str::contains(content, "@dataclass")) {
        patterns.push_back("dataclass");
      }
      if (rtk::str::contains(content, "def __init__")) {
        patterns.push_back("OOP");
      }
      break;
    }
    case Language::JavaScript:
    case Language::TypeScript: {
      if (rtk::str::contains(content, "useState") || rtk::str::contains(content, "useEffect")) {
        patterns.push_back("React hooks");
      }
      if (rtk::str::contains(content, "export default")) {
        patterns.push_back("ES modules");
      }
      break;
    }
    default:
      break;
  }

  // `patterns.into_iter().take(3).collect()`
  if (patterns.size() > 3) patterns.resize(3);
  return patterns;
}

}  // namespace

CodeSummary analyze_code(std::string_view content, const Language& lang) {
  const size_t total_lines = rtk::str::lines(content).size();

  // Extract components
  const std::vector<std::string> imports = extract_imports(content, lang);
  const std::vector<std::string> functions = extract_functions(content, lang);
  const std::vector<std::string> structs = extract_structs(content, lang);
  const std::vector<std::string> traits = extract_traits(content, lang);

  // Detect patterns
  const std::vector<std::string> patterns = detect_patterns(content, lang);

  // Build line 1: What it is
  const std::string lang_name = lang_display_name(lang);
  std::string main_type;
  if (!structs.empty() && !functions.empty()) {
    main_type = fmt::format("{} module", lang_name);
  } else if (!structs.empty()) {
    main_type = fmt::format("{} data structures", lang_name);
  } else if (!functions.empty()) {
    main_type = fmt::format("{} functions", lang_name);
  } else {
    main_type = fmt::format("{} code", lang_name);
  }

  std::vector<std::string> components;
  if (!functions.empty()) components.push_back(fmt::format("{} fn", functions.size()));
  if (!structs.empty()) components.push_back(fmt::format("{} struct", structs.size()));
  if (!traits.empty()) components.push_back(fmt::format("{} trait", traits.size()));

  std::string line1;
  if (components.empty()) {
    line1 = fmt::format("{} ({} lines)", main_type, total_lines);
  } else {
    line1 =
        fmt::format("{} ({}) - {} lines", main_type, rtk::str::join(components, ", "), total_lines);
  }

  // Build line 2: Key details
  std::vector<std::string> details;

  // Main imports/dependencies
  if (!imports.empty()) {
    const std::vector<std::string> key_imports(imports.begin(),
                                               imports.begin() + std::min<size_t>(3, imports.size()));
    details.push_back(fmt::format("uses: {}", rtk::str::join(key_imports, ", ")));
  }

  // Key patterns detected
  if (!patterns.empty()) {
    details.push_back(fmt::format("patterns: {}", rtk::str::join(patterns, ", ")));
  }

  // Main functions/structs
  if (!functions.empty()) {
    const std::vector<std::string> key_fns(
        functions.begin(), functions.begin() + std::min<size_t>(3, functions.size()));
    if (details.empty()) {
      details.push_back(fmt::format("defines: {}", rtk::str::join(key_fns, ", ")));
    }
  }

  const std::string line2 =
      details.empty() ? std::string("General purpose code file") : rtk::str::join(details, " | ");

  return CodeSummary{line1, line2};
}

}  // namespace detail

}  // namespace rtk::cmds::system::local_llm
