//! Filters environment variables, compacting noise.

#include "cmds/system/env_cmd.hpp"

#include "compat/args.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"
#include "core/user_env.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace rtk::cmds::system::env_cmd {

/// Show filtered environment variables
rtk::Result<rtk::Unit> run(std::optional<std::string_view> filter, uint8_t verbose) {
  core::tracking::TimedExecution timer = core::tracking::TimedExecution::start();

  if (verbose > 0) {
    rtk::io::eprintln("Environment variables:");
  }

  std::vector<std::pair<std::string, std::string>> vars_list = rtk::env::vars();
  std::sort(vars_list.begin(), vars_list.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

  // Interesting categories
  std::vector<std::pair<std::string, std::string>> path_vars;
  std::vector<std::pair<std::string, std::string>> lang_vars;
  std::vector<std::pair<std::string, std::string>> cloud_vars;
  std::vector<std::pair<std::string, std::string>> tool_vars;
  std::vector<std::pair<std::string, std::string>> other_vars;

  for (const auto& [key, value] : vars_list) {
    // Apply filter if provided
    if (filter.has_value() &&
        !rtk::str::contains(rtk::str::to_lowercase(key), rtk::str::to_lowercase(*filter))) {
      continue;
    }

    const std::string display_value =
        value.size() > 100
            ? fmt::format("{}... ({} chars)", rtk::str::take_chars(value, 50),
                          rtk::str::char_count(value))
            : value;

    const std::pair<std::string, std::string> entry{key, display_value};

    // Categorize
    if (rtk::str::contains(key, "PATH")) {
      path_vars.push_back(entry);
    } else if (detail::is_lang_var(key)) {
      lang_vars.push_back(entry);
    } else if (detail::is_cloud_var(key)) {
      cloud_vars.push_back(entry);
    } else if (detail::is_tool_var(key)) {
      tool_vars.push_back(entry);
    } else if (filter.has_value() || detail::is_interesting_var(key)) {
      other_vars.push_back(entry);
    }
  }

  std::string body;
  if (!path_vars.empty()) {
    fmt::format_to(std::back_inserter(body), "PATH Variables:\n");
    for (const auto& [k, v] : path_vars) {
      if (k == "PATH") {
        // Split PATH for readability
        const std::vector<std::string_view> paths = rtk::str::split(v, ':');
        fmt::format_to(std::back_inserter(body), "  PATH ({} entries):\n", paths.size());
        constexpr size_t MAX_PATH_ENTRIES = rtk::core::truncate::CAP_WARNINGS;
        for (size_t i = 0; i < paths.size() && i < MAX_PATH_ENTRIES; ++i) {
          fmt::format_to(std::back_inserter(body), "    {}\n", paths[i]);
        }
        if (paths.size() > MAX_PATH_ENTRIES) {
          fmt::format_to(std::back_inserter(body), "    ... +{} more\n", paths.size() - MAX_PATH_ENTRIES);
        }
      } else {
        fmt::format_to(std::back_inserter(body), "  {}={}\n", k, v);
      }
    }
  }

  if (!lang_vars.empty()) {
    fmt::format_to(std::back_inserter(body), "\nLanguage/Runtime:\n");
    for (const auto& [k, v] : lang_vars) {
      fmt::format_to(std::back_inserter(body), "  {}={}\n", k, v);
    }
  }

  if (!cloud_vars.empty()) {
    fmt::format_to(std::back_inserter(body), "\nCloud/Services:\n");
    for (const auto& [k, v] : cloud_vars) {
      fmt::format_to(std::back_inserter(body), "  {}={}\n", k, v);
    }
  }

  if (!tool_vars.empty()) {
    fmt::format_to(std::back_inserter(body), "\nTools:\n");
    for (const auto& [k, v] : tool_vars) {
      fmt::format_to(std::back_inserter(body), "  {}={}\n", k, v);
    }
  }

  if (!other_vars.empty()) {
    constexpr size_t MAX_OTHER_VARS = rtk::core::truncate::CAP_LIST;
    fmt::format_to(std::back_inserter(body), "\nOther:\n");
    for (size_t i = 0; i < other_vars.size() && i < MAX_OTHER_VARS; ++i) {
      fmt::format_to(std::back_inserter(body), "  {}={}\n", other_vars[i].first,
                     other_vars[i].second);
    }
    if (other_vars.size() > MAX_OTHER_VARS) {
      fmt::format_to(std::back_inserter(body), "  ... +{} more\n", other_vars.size() - MAX_OTHER_VARS);
    }
  }

  const size_t total = vars_list.size();
  const size_t shown = path_vars.size() + lang_vars.size() + cloud_vars.size() +
                       tool_vars.size() + std::min<size_t>(other_vars.size(), 20);
  if (!filter.has_value()) {
    fmt::format_to(std::back_inserter(body), "\nTotal: {} vars (showing {} relevant)", total, shown);
  }

  std::string raw;
  for (const auto& [k, v] : vars_list) {
    fmt::format_to(std::back_inserter(raw), "{}={}\n", k, v);
  }
  const std::string_view shown_body = rtk::core::guard::never_worse(raw, body);
  rtk::io::print("{}", shown_body);
  timer.track("env", "rtk env", raw, shown_body);
  return rtk::Ok();
}

namespace detail {

bool is_lang_var(std::string_view key) {
  // Rust: `const patterns: [&str; 21]`, then `patterns.iter().any(|p| key.to_uppercase().contains(p))`.
  // `to_uppercase()` is pure, so hoisting it out of the loop is the same answer without the
  // per-pattern allocation.
  static constexpr std::string_view patterns[] = {
      "RUST",  "CARGO", "PYTHON", "PIP",    "NODE",  "NPM",   "YARN",
      "DENO",  "BUN",   "JAVA",   "MAVEN",  "GRADLE", "GO",   "GOPATH",
      "GOROOT", "RUBY", "GEM",    "PERL",   "PHP",   "DOTNET", "NUGET",
  };
  const std::string upper = rtk::str::to_uppercase(key);
  for (const std::string_view p : patterns) {
    if (rtk::str::contains(upper, p)) return true;
  }
  return false;
}

bool is_cloud_var(std::string_view key) {
  static constexpr std::string_view patterns[] = {
      "AWS",    "AZURE", "GCP",     "GOOGLE_CLOUD", "DOCKER", "KUBERNETES",
      "K8S",    "HELM",  "TERRAFORM", "VAULT",     "CONSUL", "NOMAD",
  };
  const std::string upper = rtk::str::to_uppercase(key);
  for (const std::string_view p : patterns) {
    if (rtk::str::contains(upper, p)) return true;
  }
  return false;
}

bool is_tool_var(std::string_view key) {
  static constexpr std::string_view patterns[] = {
      "EDITOR", "VISUAL", "SHELL", "TERM", "GIT", "SSH",
      "GPG",    "BREW",   "HOMEBREW", "XDG", "CLAUDE", "ANTHROPIC",
  };
  const std::string upper = rtk::str::to_uppercase(key);
  for (const std::string_view p : patterns) {
    if (rtk::str::contains(upper, p)) return true;
  }
  return false;
}

bool is_interesting_var(std::string_view key) {
  static constexpr std::string_view patterns[] = {"HOME", "USER", "LANG", "LC_", "TZ", "PWD", "OLDPWD"};
  const std::string upper = rtk::str::to_uppercase(key);
  for (const std::string_view p : patterns) {
    if (rtk::str::starts_with(upper, p)) return true;
  }
  return false;
}

}  // namespace detail

}  // namespace rtk::cmds::system::env_cmd
