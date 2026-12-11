// Canonical types for tool outputs
// These provide a unified interface across different tool versions
//
// `#[derive(Serialize, Deserialize)]` on every struct: each declares
// `static Result<T> from_json(const json::Value&)` and `json::Value to_json() const`
// (see compat/json.hpp). `#[derive(Debug, Clone)]` is default copy.
//
// The `impl TokenFormatter for TestResult` / `for DependencyState` blocks are in
// formatter.rs in Rust; here those methods are declared where the structs are
// defined, and formatter.cpp gives them bodies. The provided `format(mode)` of
// the trait is a member too, forwarding to `formatter::format` — see
// parser/formatter.hpp for why the trait is a concept plus free function rather
// than a base class.
//
// TestResult and DependencyState hold a `Vec<TestFailure>` / `Vec<Dependency>`
// while Rust declares the element struct after them, so the elements are
// forward-declared first: `std::vector<T>` may name an incomplete T as a member,
// as long as T is complete wherever a vector member is instantiated.
#pragma once

#include "compat/json.hpp"
#include "compat/result.hpp"
#include "parser/formatter.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rtk::parser::types {

struct TestFailure;

/// Test execution result (vitest, playwright, jest, etc.)
struct TestResult {
  size_t total = 0;
  size_t passed = 0;
  size_t failed = 0;
  size_t skipped = 0;
  std::optional<uint64_t> duration_ms;
  std::vector<TestFailure> failures;

  // impl TokenFormatter for TestResult (formatter.rs).
  std::string format_compact() const;
  std::string format_verbose() const;
  std::string format_ultra() const;
  /// The trait's provided `format(mode)`; `format(value, mode)` has the body.
  std::string format(formatter::FormatMode mode) const {
    return formatter::format(*this, mode);
  }

  static Result<TestResult> from_json(const json::Value& v);
  json::Value to_json() const;
};

struct TestFailure {
  std::string test_name;
  std::string file_path;
  std::string error_message;
  std::optional<std::string> stack_trace;

  static Result<TestFailure> from_json(const json::Value& v);
  json::Value to_json() const;
};

struct Dependency;

/// Dependency state (pnpm, npm, cargo, etc.)
struct DependencyState {
  size_t total_packages = 0;
  size_t outdated_count = 0;
  std::vector<Dependency> dependencies;

  // impl TokenFormatter for DependencyState (formatter.rs).
  std::string format_compact() const;
  std::string format_verbose() const;
  std::string format_ultra() const;
  /// The trait's provided `format(mode)`; `format(value, mode)` has the body.
  std::string format(formatter::FormatMode mode) const {
    return formatter::format(*this, mode);
  }

  static Result<DependencyState> from_json(const json::Value& v);
  json::Value to_json() const;
};

struct Dependency {
  std::string name;
  std::string current_version;
  std::optional<std::string> latest_version;
  std::optional<std::string> wanted_version;
  bool dev_dependency = false;

  static Result<Dependency> from_json(const json::Value& v);
  json::Value to_json() const;
};

}  // namespace rtk::parser::types
