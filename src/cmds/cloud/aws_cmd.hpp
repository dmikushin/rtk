//! AWS CLI output compression.
//!
//! Replaces verbose `--output table`/`text` with JSON, then compresses.
//! Specialized filters for high-frequency commands (STS, S3, EC2, ECS, RDS, CloudFormation).
#pragma once

#include "compat/json.hpp"
#include "compat/result.hpp"
#include "core/stream.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace rtk::cmds::cloud::aws_cmd {

inline constexpr size_t MAX_ITEMS = rtk::core::truncate::CAP_LIST;
inline constexpr size_t JSON_COMPRESS_DEPTH = 4;

/// Run an AWS CLI command with token-optimized output
rtk::Result<int32_t> run(std::string_view subcommand, const std::vector<std::string>& args,
                         uint8_t verbose);

namespace detail {

/// Result of a filter function: filtered text + whether items were truncated.
/// When `truncated` is true, the shared runner force-tees the full raw output
/// so the LLM has a recovery path to access all data.
struct FilterResult {
  std::string text;
  bool truncated = false;
};

/// `FilterResult::new(text)`. The field `truncated` and Rust's constructor
/// `FilterResult::truncated` share a name, which C++ forbids, so the constructor
/// is a free function.
FilterResult new_result(std::string text);

/// `FilterResult::truncated(text)`
FilterResult truncated_result(std::string text);

// test-visible: private in Rust
/// Returns true for operations that return structured JSON (describe-*, list-*, get-*).
/// Mutating/transfer operations (s3 cp, s3 sync, s3 mb, etc.) emit plain text progress
/// and do not accept --output json, so we must not inject it for them.
bool is_structured_operation(const std::vector<std::string>& args);

// test-visible: private in Rust
/// Generic strategy: force --output json for structured ops, compress via json_cmd compact
rtk::Result<int32_t> run_generic(std::string_view subcommand, const std::vector<std::string>& args,
                                 uint8_t verbose, std::string_view full_sub);

// test-visible: private in Rust
rtk::Result<rtk::core::stream::CaptureResult> run_aws_json(
    const std::vector<std::string_view>& sub_args, const std::vector<std::string>& extra_args,
    uint8_t verbose);

// test-visible: private in Rust
/// Shared runner for AWS commands that return JSON.
/// Follows the six-phase contract: timer → execute → filter (fallback) → tee → track → exit code.
rtk::Result<int32_t> run_aws_filtered(
    const std::vector<std::string_view>& sub_args, const std::vector<std::string>& extra_args,
    uint8_t verbose,
    const std::function<std::optional<FilterResult>(std::string_view)>& filter_fn);

// test-visible: private in Rust
rtk::Result<int32_t> run_s3_ls(const std::vector<std::string>& extra_args, uint8_t verbose);

// test-visible: private in Rust
/// Run s3 sync/cp (text output, not JSON)
rtk::Result<int32_t> run_s3_transfer(std::string_view operation,
                                     const std::vector<std::string>& extra_args, uint8_t verbose);

// --- Filter functions (all use serde_json::Value for resilience) ---
// Each returns Option<FilterResult>: Some = filtered, None = fallback to raw.
// FilterResult.truncated = true means items were cut; shared runner will tee full output.

// test-visible: private in Rust
std::optional<FilterResult> filter_sts_identity(std::string_view json_str);

// test-visible: private in Rust
FilterResult filter_s3_ls(std::string_view output);

// test-visible: private in Rust
std::optional<FilterResult> filter_ec2_instances(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_ecs_list_services(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_ecs_describe_services(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_rds_instances(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_cfn_list_stacks(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_cfn_describe_stacks(std::string_view json_str);

inline constexpr size_t MAX_LOG_EVENTS = rtk::core::truncate::CAP_INVENTORY;

// test-visible: private in Rust
/// Convert days since Unix epoch to (year, month, day). Civil calendar, UTC.
std::tuple<int64_t, int64_t, int64_t> days_to_ymd(int64_t days);

// test-visible: private in Rust
std::optional<FilterResult> filter_logs_events(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_cfn_events(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_lambda_list(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_lambda_get(std::string_view json_str);

// test-visible: private in Rust
/// Extract principal services/accounts from AssumeRolePolicyDocument.
/// Returns compact list like ["lambda.amazonaws.com", "ecs-tasks.amazonaws.com"]
/// instead of the full 200+ token JSON policy document.
std::vector<std::string> extract_assume_principals(const rtk::json::Value& role);

// test-visible: private in Rust
std::optional<FilterResult> filter_iam_roles(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_iam_users(std::string_view json_str);

// test-visible: private in Rust
/// Recursively unwrap DynamoDB typed values to plain JSON.
/// `{"S": "foo"}` -> `"foo"`, `{"N": "42"}` -> `42`, `{"M": {...}}` -> unwrapped object, etc.
rtk::json::Value unwrap_dynamodb_value(const rtk::json::Value& val, size_t depth);

// test-visible: private in Rust
std::optional<FilterResult> filter_dynamodb_items(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_ecs_tasks(std::string_view json_str);

// test-visible: private in Rust
std::string format_sg_rule(const rtk::json::Value& perm);

// test-visible: private in Rust
std::optional<FilterResult> filter_security_groups(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_s3_objects(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_eks_cluster(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_sqs_messages(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_dynamodb_get_item(std::string_view json_str);

// test-visible: private in Rust
std::optional<FilterResult> filter_logs_query_results(std::string_view json_str);

// test-visible: private in Rust
FilterResult filter_s3_transfer(std::string_view output);

// test-visible: private in Rust
std::optional<FilterResult> filter_secrets_get(std::string_view json_str);

}  // namespace detail

}  // namespace rtk::cmds::cloud::aws_cmd
