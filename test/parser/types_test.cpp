// Tests for src/parser/types.hpp. The structs are serde-derived in Rust and are
// not themselves tested there; these tests cover the Rust behaviour the parser
// tests rely on (round-trip through the derive), and the ordering and optional
// handling the ported `from_json`/`to_json` must reproduce.
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

#include "compat/json.hpp"
#include "compat/result.hpp"
#include "parser/types.hpp"

namespace {

using rtk::parser::types::Dependency;
using rtk::parser::types::DependencyState;
using rtk::parser::types::TestFailure;
using rtk::parser::types::TestResult;

TEST(parser_types, test_test_result_json_round_trip) {
  TestResult r;
  r.total = 13;
  r.passed = 11;
  r.failed = 2;
  r.skipped = 0;
  r.duration_ms = 1500;
  TestFailure f;
  f.test_name = "should click submit";
  f.file_path = "tests/e2e.spec.ts";
  f.error_message = "Timeout exceeded";
  f.stack_trace = std::nullopt;
  r.failures = {f};

  rtk::json::Value v = r.to_json();
  EXPECT_EQ(v["total"], 13);
  EXPECT_EQ(v["duration_ms"], 1500);
  EXPECT_TRUE(v["failures"].is_array());
  EXPECT_EQ(v["failures"].size(), 1u);

  TestResult back = rtk::json::convert<TestResult>(v).value();
  EXPECT_EQ(back.total, 13u);
  EXPECT_EQ(back.passed, 11u);
  EXPECT_EQ(back.failed, 2u);
  EXPECT_EQ(back.skipped, 0u);
  EXPECT_EQ(back.duration_ms, std::optional<uint64_t>(1500));
  ASSERT_EQ(back.failures.size(), 1u);
  EXPECT_EQ(back.failures[0].test_name, "should click submit");
  EXPECT_EQ(back.failures[0].stack_trace, std::nullopt);
}

TEST(parser_types, test_test_result_missing_field_is_error) {
  rtk::json::Value v = rtk::json::Value::object();
  v["total"] = 1;
  EXPECT_TRUE(rtk::json::convert<TestResult>(v).is_err());
}

TEST(parser_types, test_test_result_optional_duration_null) {
  rtk::json::Value v = rtk::json::Value::object();
  v["total"] = 1;
  v["passed"] = 1;
  v["failed"] = 0;
  v["skipped"] = 0;
  v["duration_ms"] = nullptr;
  v["failures"] = rtk::json::Value::array();
  TestResult r = rtk::json::convert<TestResult>(v).value();
  EXPECT_EQ(r.duration_ms, std::nullopt);
  EXPECT_TRUE(r.failures.empty());
}

TEST(parser_types, test_dependency_state_json_round_trip) {
  DependencyState s;
  s.total_packages = 2;
  s.outdated_count = 1;
  Dependency d;
  d.name = "react";
  d.current_version = "18.0.0";
  d.latest_version = std::string("19.0.0");
  d.wanted_version = std::nullopt;
  d.dev_dependency = false;
  s.dependencies = {d};

  rtk::json::Value v = s.to_json();
  EXPECT_EQ(v["total_packages"], 2);
  EXPECT_TRUE(v["dependencies"][0]["wanted_version"].is_null());

  DependencyState back = rtk::json::convert<DependencyState>(v).value();
  EXPECT_EQ(back.total_packages, 2u);
  EXPECT_EQ(back.outdated_count, 1u);
  ASSERT_EQ(back.dependencies.size(), 1u);
  EXPECT_EQ(back.dependencies[0].name, "react");
  EXPECT_EQ(back.dependencies[0].latest_version, std::optional<std::string>("19.0.0"));
  EXPECT_EQ(back.dependencies[0].wanted_version, std::nullopt);
  EXPECT_FALSE(back.dependencies[0].dev_dependency);
}

TEST(parser_types, test_dependency_dev_flag) {
  Dependency d;
  d.name = "typescript";
  d.current_version = "5.0.0";
  d.dev_dependency = true;
  Dependency back = rtk::json::convert<Dependency>(d.to_json()).value();
  EXPECT_TRUE(back.dev_dependency);
  EXPECT_EQ(back.latest_version, std::nullopt);
}

}  // namespace
