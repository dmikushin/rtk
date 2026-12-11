// Canonical types for tool outputs
// These provide a unified interface across different tool versions
//
// The bodies are serde's `#[derive(Serialize, Deserialize)]`: `from_json` reads
// each field by its Rust name with serde's rules (compat/json_impl.hpp), and
// `to_json` emits the fields in declaration order.
//
// A Rust `usize` field is read through `field<uint64_t>` and narrowed: serde
// deserialises `usize` with `deserialize_u64` and rejects values past the
// platform's maximum, and on a 64-bit target every u64 fits.
#include "parser/types.hpp"

namespace rtk::parser::types {

Result<TestResult> TestResult::from_json(const json::Value& v) {
  TestResult out;
  out.total = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "total")));
  out.passed = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "passed")));
  out.failed = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "failed")));
  out.skipped = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "skipped")));
  out.duration_ms = RTK_TRY(json::field_opt<uint64_t>(v, "duration_ms"));
  out.failures = RTK_TRY(json::field<std::vector<TestFailure>>(v, "failures"));
  return out;
}

json::Value TestResult::to_json() const {
  json::Value v = json::Value::object();
  v["total"] = total;
  v["passed"] = passed;
  v["failed"] = failed;
  v["skipped"] = skipped;
  v["duration_ms"] = duration_ms ? json::Value(*duration_ms) : json::Value(nullptr);
  json::Value failures_arr = json::Value::array();
  for (const TestFailure& f : failures) failures_arr.push_back(f.to_json());
  v["failures"] = std::move(failures_arr);
  return v;
}

Result<TestFailure> TestFailure::from_json(const json::Value& v) {
  TestFailure out;
  out.test_name = RTK_TRY(json::field<std::string>(v, "test_name"));
  out.file_path = RTK_TRY(json::field<std::string>(v, "file_path"));
  out.error_message = RTK_TRY(json::field<std::string>(v, "error_message"));
  out.stack_trace = RTK_TRY(json::field_opt<std::string>(v, "stack_trace"));
  return out;
}

json::Value TestFailure::to_json() const {
  json::Value v = json::Value::object();
  v["test_name"] = test_name;
  v["file_path"] = file_path;
  v["error_message"] = error_message;
  v["stack_trace"] = stack_trace ? json::Value(*stack_trace) : json::Value(nullptr);
  return v;
}

Result<DependencyState> DependencyState::from_json(const json::Value& v) {
  DependencyState out;
  out.total_packages = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "total_packages")));
  out.outdated_count = static_cast<size_t>(RTK_TRY(json::field<uint64_t>(v, "outdated_count")));
  out.dependencies = RTK_TRY(json::field<std::vector<Dependency>>(v, "dependencies"));
  return out;
}

json::Value DependencyState::to_json() const {
  json::Value v = json::Value::object();
  v["total_packages"] = total_packages;
  v["outdated_count"] = outdated_count;
  json::Value deps = json::Value::array();
  for (const Dependency& d : dependencies) deps.push_back(d.to_json());
  v["dependencies"] = std::move(deps);
  return v;
}

Result<Dependency> Dependency::from_json(const json::Value& v) {
  Dependency out;
  out.name = RTK_TRY(json::field<std::string>(v, "name"));
  out.current_version = RTK_TRY(json::field<std::string>(v, "current_version"));
  out.latest_version = RTK_TRY(json::field_opt<std::string>(v, "latest_version"));
  out.wanted_version = RTK_TRY(json::field_opt<std::string>(v, "wanted_version"));
  out.dev_dependency = RTK_TRY(json::field<bool>(v, "dev_dependency"));
  return out;
}

json::Value Dependency::to_json() const {
  json::Value v = json::Value::object();
  v["name"] = name;
  v["current_version"] = current_version;
  v["latest_version"] = latest_version ? json::Value(*latest_version) : json::Value(nullptr);
  v["wanted_version"] = wanted_version ? json::Value(*wanted_version) : json::Value(nullptr);
  v["dev_dependency"] = dev_dependency;
  return v;
}

}  // namespace rtk::parser::types
