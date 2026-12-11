//! AWS CLI output compression.

#include "cmds/cloud/aws_cmd.hpp"

#include "cmds/system/json_cmd.hpp"
#include "compat/io.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <cmath>
#include <utility>

namespace rtk::cmds::cloud::aws_cmd {

using detail::FilterResult;

/// Run an AWS CLI command with token-optimized output
rtk::Result<int32_t> run(std::string_view subcommand, const std::vector<std::string>& args,
                         uint8_t verbose) {
  // Build the full sub-path: e.g. "sts" + ["get-caller-identity"] -> "sts get-caller-identity"
  std::vector<std::string_view> full_words;
  full_words.push_back(subcommand);
  for (const auto& a : args) full_words.push_back(a);
  std::string full_sub = rtk::core::shell::display_args(full_words);

  const bool has = !args.empty();

  // Rust's `&args[1..]` at each arm: a vector's tail, copied (the arms only read it).
  auto rest = [&args]() { return std::vector<std::string>(args.begin() + 1, args.end()); };

  // Route to specialized handlers
  if (subcommand == "sts" && has && args[0] == "get-caller-identity") {
    return detail::run_aws_filtered({"sts", "get-caller-identity"}, rest(), verbose,
                                    detail::filter_sts_identity);
  }
  if (subcommand == "s3" && has && args[0] == "ls") {
    return detail::run_s3_ls(rest(), verbose);
  }
  if (subcommand == "ec2" && has && args[0] == "describe-instances") {
    return detail::run_aws_filtered({"ec2", "describe-instances"}, rest(), verbose,
                                    detail::filter_ec2_instances);
  }
  if (subcommand == "ecs" && has && args[0] == "list-services") {
    return detail::run_aws_filtered({"ecs", "list-services"}, rest(), verbose,
                                    detail::filter_ecs_list_services);
  }
  if (subcommand == "ecs" && has && args[0] == "describe-services") {
    return detail::run_aws_filtered({"ecs", "describe-services"}, rest(), verbose,
                                    detail::filter_ecs_describe_services);
  }
  if (subcommand == "rds" && has && args[0] == "describe-db-instances") {
    return detail::run_aws_filtered({"rds", "describe-db-instances"}, rest(), verbose,
                                    detail::filter_rds_instances);
  }
  if (subcommand == "cloudformation" && has && args[0] == "list-stacks") {
    return detail::run_aws_filtered({"cloudformation", "list-stacks"}, rest(), verbose,
                                    detail::filter_cfn_list_stacks);
  }
  if (subcommand == "cloudformation" && has && args[0] == "describe-stacks") {
    return detail::run_aws_filtered({"cloudformation", "describe-stacks"}, rest(), verbose,
                                    detail::filter_cfn_describe_stacks);
  }
  if (subcommand == "cloudformation" && has && args[0] == "describe-stack-events") {
    return detail::run_aws_filtered({"cloudformation", "describe-stack-events"}, rest(), verbose,
                                    detail::filter_cfn_events);
  }
  if (subcommand == "logs" && has &&
      (args[0] == "get-log-events" || args[0] == "filter-log-events")) {
    return detail::run_aws_filtered({"logs", args[0]}, rest(), verbose, detail::filter_logs_events);
  }
  if (subcommand == "lambda" && has && args[0] == "list-functions") {
    return detail::run_aws_filtered({"lambda", "list-functions"}, rest(), verbose,
                                    detail::filter_lambda_list);
  }
  if (subcommand == "lambda" && has && args[0] == "get-function") {
    return detail::run_aws_filtered({"lambda", "get-function"}, rest(), verbose,
                                    detail::filter_lambda_get);
  }
  if (subcommand == "iam" && has && args[0] == "list-roles") {
    return detail::run_aws_filtered({"iam", "list-roles"}, rest(), verbose,
                                    detail::filter_iam_roles);
  }
  if (subcommand == "iam" && has && args[0] == "list-users") {
    return detail::run_aws_filtered({"iam", "list-users"}, rest(), verbose,
                                    detail::filter_iam_users);
  }
  if (subcommand == "dynamodb" && has && (args[0] == "scan" || args[0] == "query")) {
    return detail::run_aws_filtered({"dynamodb", args[0]}, rest(), verbose,
                                    detail::filter_dynamodb_items);
  }
  if (subcommand == "ecs" && has && args[0] == "describe-tasks") {
    return detail::run_aws_filtered({"ecs", "describe-tasks"}, rest(), verbose,
                                    detail::filter_ecs_tasks);
  }
  if (subcommand == "ec2" && has && args[0] == "describe-security-groups") {
    return detail::run_aws_filtered({"ec2", "describe-security-groups"}, rest(), verbose,
                                    detail::filter_security_groups);
  }
  if (subcommand == "s3api" && has && args[0] == "list-objects-v2") {
    return detail::run_aws_filtered({"s3api", "list-objects-v2"}, rest(), verbose,
                                    detail::filter_s3_objects);
  }
  if (subcommand == "eks" && has && args[0] == "describe-cluster") {
    return detail::run_aws_filtered({"eks", "describe-cluster"}, rest(), verbose,
                                    detail::filter_eks_cluster);
  }
  if (subcommand == "sqs" && has && args[0] == "receive-message") {
    return detail::run_aws_filtered({"sqs", "receive-message"}, rest(), verbose,
                                    detail::filter_sqs_messages);
  }
  if (subcommand == "dynamodb" && has && args[0] == "get-item") {
    return detail::run_aws_filtered({"dynamodb", "get-item"}, rest(), verbose,
                                    detail::filter_dynamodb_get_item);
  }
  if (subcommand == "logs" && has && args[0] == "get-query-results") {
    return detail::run_aws_filtered({"logs", "get-query-results"}, rest(), verbose,
                                    detail::filter_logs_query_results);
  }
  if (subcommand == "s3" && has && (args[0] == "sync" || args[0] == "cp")) {
    return detail::run_s3_transfer(args[0], rest(), verbose);
  }
  if (subcommand == "secretsmanager" && has && args[0] == "get-secret-value") {
    return detail::run_aws_filtered({"secretsmanager", "get-secret-value"}, rest(), verbose,
                                    detail::filter_secrets_get);
  }
  return detail::run_generic(subcommand, args, verbose, full_sub);
}

namespace detail {

FilterResult new_result(std::string text) { return FilterResult{std::move(text), false}; }

FilterResult truncated_result(std::string text) { return FilterResult{std::move(text), true}; }

/// Returns true for operations that return structured JSON (describe-*, list-*, get-*).
/// Mutating/transfer operations (s3 cp, s3 sync, s3 mb, etc.) emit plain text progress
/// and do not accept --output json, so we must not inject it for them.
bool is_structured_operation(const std::vector<std::string>& args) {
  std::string_view op = args.empty() ? std::string_view() : std::string_view(args[0]);
  // Exclude s3 sync/cp (they're text operations)
  if (op == "sync" || op == "cp") {
    return false;
  }
  return rtk::str::starts_with(op, "describe-") || rtk::str::starts_with(op, "list-") ||
         rtk::str::starts_with(op, "get-") || op == "scan" || op == "query" ||
         op == "receive-message";
}

/// Generic strategy: force --output json for structured ops, compress via json_cmd compact (values preserved)
rtk::Result<int32_t> run_generic(std::string_view subcommand, const std::vector<std::string>& args,
                                 uint8_t verbose, std::string_view full_sub) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::Command cmd = rtk::core::utils::resolved_command("aws");
  cmd.arg(std::string(subcommand));

  bool has_output_flag = false;
  for (const auto& arg : args) {
    if (arg == "--output") {
      has_output_flag = true;
    }
    cmd.arg(arg);
  }

  // Only inject --output json for structured read operations.
  // Mutating/transfer operations (s3 cp, s3 sync, s3 mb, cloudformation deploy…)
  // emit plain-text progress and reject --output json.
  if (!has_output_flag && is_structured_operation(args)) {
    cmd.args({"--output", "json"});
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: aws {}", full_sub);
  }

  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run aws CLI"));
  std::string raw = std::move(result.stdout);
  std::string stderr_ = std::move(result.stderr);
  int32_t exit_code = result.exit_code;

  if (exit_code != 0) {
    timer.track(fmt::format("aws {}", full_sub), fmt::format("rtk aws {}", full_sub), stderr_,
                stderr_);
    rtk::io::eprintln("{}", rtk::str::trim(stderr_));
    return exit_code;
  }

  std::string filtered;
  rtk::Result<std::string> compact =
      rtk::cmds::system::json_cmd::filter_json_compact(raw, JSON_COMPRESS_DEPTH);
  if (compact.is_ok()) {
    filtered = std::string(rtk::core::guard::never_worse(raw, compact.value()));
    rtk::io::println("{}", filtered);
  } else {
    // Fallback: print raw (maybe not JSON)
    rtk::io::print("{}", raw);
    filtered = raw;
  }

  timer.track(fmt::format("aws {}", full_sub), fmt::format("rtk aws {}", full_sub), raw, filtered);

  return 0;
}

rtk::Result<rtk::core::stream::CaptureResult> run_aws_json(
    const std::vector<std::string_view>& sub_args, const std::vector<std::string>& extra_args,
    uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command("aws");
  for (const auto& arg : sub_args) {
    cmd.arg(std::string(arg));
  }

  // Replace --output table/text with --output json
  bool skip_next = false;
  for (const auto& arg : extra_args) {
    if (skip_next) {
      skip_next = false;
      continue;
    }
    if (arg == "--output") {
      skip_next = true;
      continue;
    }
    if (rtk::str::starts_with(arg, "--output=")) {
      continue;
    }
    cmd.arg(arg);
  }
  cmd.args({"--output", "json"});

  std::string cmd_desc = fmt::format("aws {}", rtk::str::join(sub_args, " "));
  if (verbose > 0) {
    rtk::io::eprintln("Running: {}", cmd_desc);
  }

  rtk::core::stream::CaptureResult captured =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context(fmt::format("Failed to run {}", cmd_desc)));

  if (!captured.success()) {
    rtk::io::eprintln("{}", rtk::str::trim(captured.stderr));
  }

  return captured;
}

/// Shared runner for AWS commands that return JSON.
/// Follows the six-phase contract: timer → execute → filter (fallback) → tee → track → exit code.
rtk::Result<int32_t> run_aws_filtered(
    const std::vector<std::string_view>& sub_args, const std::vector<std::string>& extra_args,
    uint8_t verbose, const std::function<std::optional<FilterResult>(std::string_view)>& filter_fn) {
  std::string cmd_label = fmt::format("aws {}", rtk::core::shell::display_args(sub_args));
  std::string rtk_label = fmt::format("rtk {}", cmd_label);
  std::string slug = rtk::str::replace(cmd_label, " ", "_");
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  rtk::core::stream::CaptureResult captured = RTK_TRY(run_aws_json(sub_args, extra_args, verbose));
  std::string stdout_ = std::move(captured.stdout);
  std::string stderr_ = std::move(captured.stderr);
  int32_t exit_code = captured.exit_code;

  // Combine stdout+stderr for accurate tracking (per contract)
  std::string raw = stderr_.empty() ? stdout_ : fmt::format("{}\n{}", stdout_, stderr_);

  if (exit_code != 0) {
    std::optional<std::string> hint = rtk::core::tee::tee_and_hint(raw, slug, exit_code);
    if (hint) {
      rtk::io::eprintln("{}\n{}", rtk::str::trim(stderr_), *hint);
    } else {
      rtk::io::eprintln("{}", rtk::str::trim(stderr_));
    }
    timer.track(cmd_label, rtk_label, raw, stderr_);
    return exit_code;
  }

  std::optional<FilterResult> maybe = filter_fn(stdout_);
  FilterResult result;
  if (maybe) {
    result = std::move(*maybe);
  } else {
    rtk::io::eprintln("rtk: filter warning: aws filter returned None, passing through raw output");
    result = new_result(stdout_);
  }

  std::optional<std::string> hint =
      result.truncated ? rtk::core::tee::force_tee_hint(raw, slug)
                       : rtk::core::tee::tee_and_hint(raw, slug, 0);
  std::string shown = rtk::core::runner::emit_guarded(
      result.text, hint ? std::optional<std::string_view>(*hint) : std::nullopt, raw);

  timer.track(cmd_label, rtk_label, raw, shown);
  return 0;
}

rtk::Result<int32_t> run_s3_ls(const std::vector<std::string>& extra_args, uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::Command cmd = rtk::core::utils::resolved_command("aws");
  cmd.args({"s3", "ls"});
  for (const auto& arg : extra_args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: aws s3 ls {}", rtk::str::join(extra_args, " "));
  }

  rtk::core::stream::CaptureResult captured =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run aws s3 ls"));
  std::string stdout_ = std::move(captured.stdout);
  std::string stderr_ = std::move(captured.stderr);
  int32_t exit_code = captured.exit_code;
  std::string raw = stderr_.empty() ? stdout_ : fmt::format("{}\n{}", stdout_, stderr_);
  if (exit_code != 0) {
    std::optional<std::string> hint = rtk::core::tee::tee_and_hint(raw, "aws_s3_ls", exit_code);
    if (hint) {
      rtk::io::eprintln("{}\n{}", rtk::str::trim(stderr_), *hint);
    } else {
      rtk::io::eprintln("{}", rtk::str::trim(stderr_));
    }
    timer.track("aws s3 ls", "rtk aws s3 ls", raw, stderr_);
    return exit_code;
  }

  FilterResult result = filter_s3_ls(stdout_);
  std::optional<std::string> hint =
      result.truncated ? rtk::core::tee::force_tee_hint(raw, "aws_s3_ls") : std::nullopt;
  std::string shown = rtk::core::runner::emit_guarded(
      result.text, hint ? std::optional<std::string_view>(*hint) : std::nullopt, raw);

  timer.track("aws s3 ls", "rtk aws s3 ls", raw, shown);
  return 0;
}

/// Run s3 sync/cp (text output, not JSON)
rtk::Result<int32_t> run_s3_transfer(std::string_view operation,
                                     const std::vector<std::string>& extra_args, uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
  std::string cmd_label = fmt::format("aws s3 {}", operation);
  std::string rtk_label = fmt::format("rtk aws s3 {}", operation);
  std::string slug = fmt::format("aws_s3_{}", operation);

  rtk::Command cmd = rtk::core::utils::resolved_command("aws");
  cmd.args({"s3", std::string(operation)});
  for (const auto& arg : extra_args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: {} {}", cmd_label, rtk::str::join(extra_args, " "));
  }

  rtk::core::stream::CaptureResult captured =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context(fmt::format("Failed to run {}", cmd_label)));
  std::string stdout_ = std::move(captured.stdout);
  std::string stderr_ = std::move(captured.stderr);
  int32_t exit_code = captured.exit_code;
  std::string raw = stderr_.empty() ? stdout_ : fmt::format("{}\n{}", stdout_, stderr_);
  if (exit_code != 0) {
    std::optional<std::string> hint = rtk::core::tee::tee_and_hint(raw, slug, exit_code);
    if (hint) {
      rtk::io::eprintln("{}\n{}", rtk::str::trim(stderr_), *hint);
    } else {
      rtk::io::eprintln("{}", rtk::str::trim(stderr_));
    }
    timer.track(cmd_label, rtk_label, raw, stderr_);
    return exit_code;
  }

  FilterResult result = filter_s3_transfer(stdout_);
  std::optional<std::string> hint =
      result.truncated ? rtk::core::tee::force_tee_hint(raw, slug) : std::nullopt;
  std::string shown = rtk::core::runner::emit_guarded(
      result.text, hint ? std::optional<std::string_view>(*hint) : std::nullopt, raw);

  timer.track(cmd_label, rtk_label, raw, shown);
  return 0;
}

// --- Filter functions (all use serde_json::Value for resilience) ---
// Each returns Option<FilterResult>: Some = filtered, None = fallback to raw.
// FilterResult.truncated = true means items were cut; shared runner will tee full output.

std::optional<FilterResult> filter_sts_identity(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* account_v = rtk::json::get(v, "Account");
  std::string_view account = "?";
  if (account_v) {
    if (std::optional<std::string_view> s = rtk::json::as_str(*account_v)) account = *s;
  }
  const rtk::json::Value* arn_v = rtk::json::get(v, "Arn");
  std::string_view arn = "?";
  if (arn_v) {
    if (std::optional<std::string_view> s = rtk::json::as_str(*arn_v)) arn = *s;
  }
  return new_result(fmt::format("AWS: {} {}", account, arn));
}

FilterResult filter_s3_ls(std::string_view output) {
  std::vector<std::string_view> lines = rtk::str::lines(output);
  size_t total = lines.size();
  size_t limit = MAX_ITEMS + 10;

  if (total > limit) {
    std::vector<std::string_view> head(lines.begin(), lines.begin() + limit);
    std::string text = fmt::format("{}\n… +{} more items", rtk::str::join(head, "\n"),
                                   total - limit);
    return truncated_result(std::move(text));
  } else {
    return new_result(rtk::str::join(lines, "\n"));
  }
}

std::optional<FilterResult> filter_ec2_instances(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* rv = rtk::json::get(v, "Reservations");
  const rtk::json::Value::array_t* reservations = rv ? rtk::json::as_array(*rv) : nullptr;
  if (!reservations) return std::nullopt;

  std::vector<std::string> instances;
  for (const auto& res : *reservations) {
    const rtk::json::Value* iv = rtk::json::get(res, "Instances");
    const rtk::json::Value::array_t* insts = iv ? rtk::json::as_array(*iv) : nullptr;
    if (!insts) continue;
    for (const auto& inst : *insts) {
      auto str_or = [&inst](const char* key, std::string_view def) -> std::string_view {
        const rtk::json::Value* f = rtk::json::get(inst, key);
        if (f) {
          if (std::optional<std::string_view> s = rtk::json::as_str(*f)) return *s;
        }
        return def;
      };
      std::string_view id = str_or("InstanceId", "?");
      std::string_view state = "?";
      {
        const rtk::json::Value* st = rtk::json::get(inst, "State");
        const rtk::json::Value* n = st ? rtk::json::get(*st, "Name") : nullptr;
        if (n) {
          if (std::optional<std::string_view> s = rtk::json::as_str(*n)) state = *s;
        }
      }
      std::string_view itype = str_or("InstanceType", "?");
      std::string_view private_ip = str_or("PrivateIpAddress", "-");
      std::string_view public_ip = str_or("PublicIpAddress", "-");
      std::string_view subnet = str_or("SubnetId", "-");
      std::string_view vpc = str_or("VpcId", "-");

      std::string_view name = "-";
      {
        // `tags.iter().find(|t| t["Key"].as_str() == Some("Name"))` picks the FIRST such tag;
        // `.and_then(|t| t["Value"].as_str())` then reads that tag's Value, or gives `-`.
        const rtk::json::Value* tags_v = rtk::json::get(inst, "Tags");
        const rtk::json::Value::array_t* tags = tags_v ? rtk::json::as_array(*tags_v) : nullptr;
        if (tags) {
          for (const auto& t : *tags) {
            const rtk::json::Value* k = rtk::json::get(t, "Key");
            std::optional<std::string_view> ks = k ? rtk::json::as_str(*k) : std::nullopt;
            if (ks && *ks == "Name") {
              const rtk::json::Value* val = rtk::json::get(t, "Value");
              if (val) {
                if (std::optional<std::string_view> vs = rtk::json::as_str(*val)) {
                  name = *vs;
                }
              }
              break;
            }
          }
        }
      }

      std::vector<std::string_view> sgs;
      {
        const rtk::json::Value* sgs_v = rtk::json::get(inst, "SecurityGroups");
        const rtk::json::Value::array_t* arr = sgs_v ? rtk::json::as_array(*sgs_v) : nullptr;
        if (arr) {
          for (const auto& sg : *arr) {
            const rtk::json::Value* gid = rtk::json::get(sg, "GroupId");
            if (gid) {
              if (std::optional<std::string_view> s = rtk::json::as_str(*gid)) sgs.push_back(*s);
            }
          }
        }
      }
      std::string sg_str = sgs.empty() ? std::string("-") : rtk::str::join(sgs, ",");

      instances.push_back(fmt::format("{} {} {} {} pub:{} vpc:{} subnet:{} sg:[{}] ({})", id, state,
                                      itype, private_ip, public_ip, vpc, subnet, sg_str, name));
    }
  }

  size_t total = instances.size();
  bool truncated = total > MAX_ITEMS;
  std::string result = fmt::format("EC2: {} instances\n", total);

  for (size_t i = 0; i < instances.size() && i < MAX_ITEMS; ++i) {
    result += fmt::format("  {}\n", instances[i]);
  }

  if (truncated) {
    result += fmt::format("  … +{} more\n", total - MAX_ITEMS);
  }

  std::string text(rtk::str::trim_end(result));
  if (truncated) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_ecs_list_services(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* av = rtk::json::get(v, "serviceArns");
  const rtk::json::Value::array_t* arns = av ? rtk::json::as_array(*av) : nullptr;
  if (!arns) return std::nullopt;

  std::vector<std::string> result;
  size_t total = arns->size();

  for (size_t i = 0; i < arns->size() && i < MAX_ITEMS; ++i) {
    const rtk::json::Value& arn = (*arns)[i];
    std::string_view arn_str = "?";
    if (std::optional<std::string_view> s = rtk::json::as_str(arn)) arn_str = *s;
    result.emplace_back(rtk::core::utils::shorten_arn(arn_str));
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "services");
  if (total > MAX_ITEMS) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_ecs_describe_services(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* sv = rtk::json::get(v, "services");
  const rtk::json::Value::array_t* services = sv ? rtk::json::as_array(*sv) : nullptr;
  if (!services) return std::nullopt;

  std::vector<std::string> result;
  size_t total = services->size();

  for (size_t i = 0; i < services->size() && i < MAX_ITEMS; ++i) {
    const rtk::json::Value& svc = (*services)[i];
    auto str_or = [&svc](const char* key, std::string_view def) -> std::string_view {
      const rtk::json::Value* f = rtk::json::get(svc, key);
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) return *s;
      }
      return def;
    };
    std::string_view name = str_or("serviceName", "?");
    std::string_view status = str_or("status", "?");
    int64_t running = 0;
    {
      const rtk::json::Value* f = rtk::json::get(svc, "runningCount");
      if (f) {
        if (std::optional<int64_t> n = rtk::json::as_i64(*f)) running = *n;
      }
    }
    int64_t desired = 0;
    {
      const rtk::json::Value* f = rtk::json::get(svc, "desiredCount");
      if (f) {
        if (std::optional<int64_t> n = rtk::json::as_i64(*f)) desired = *n;
      }
    }
    std::string_view launch = str_or("launchType", "?");
    result.push_back(fmt::format("{} {} {}/{} ({})", name, status, running, desired, launch));
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "services");
  if (total > MAX_ITEMS) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_rds_instances(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* dv = rtk::json::get(v, "DBInstances");
  const rtk::json::Value::array_t* dbs = dv ? rtk::json::as_array(*dv) : nullptr;
  if (!dbs) return std::nullopt;

  std::vector<std::string> result;
  size_t total = dbs->size();

  for (size_t i = 0; i < dbs->size() && i < MAX_ITEMS; ++i) {
    const rtk::json::Value& db = (*dbs)[i];
    auto str_or = [&db](const char* key, std::string_view def) -> std::string_view {
      const rtk::json::Value* f = rtk::json::get(db, key);
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) return *s;
      }
      return def;
    };
    std::string_view name = str_or("DBInstanceIdentifier", "?");
    std::string_view engine = str_or("Engine", "?");
    std::string_view version = str_or("EngineVersion", "?");
    std::string_view class_ = str_or("DBInstanceClass", "?");
    std::string_view status = str_or("DBInstanceStatus", "?");
    std::string_view endpoint = "-";
    {
      const rtk::json::Value* ep = rtk::json::get(db, "Endpoint");
      const rtk::json::Value* addr = ep ? rtk::json::get(*ep, "Address") : nullptr;
      if (addr) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*addr)) endpoint = *s;
      }
    }
    int64_t port = 0;
    {
      const rtk::json::Value* ep = rtk::json::get(db, "Endpoint");
      const rtk::json::Value* p = ep ? rtk::json::get(*ep, "Port") : nullptr;
      if (p) {
        if (std::optional<int64_t> n = rtk::json::as_i64(*p)) port = *n;
      }
    }
    result.push_back(fmt::format("{} {} {} {} {} {}:{}", name, engine, version, class_, status,
                                 endpoint, port));
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "instances");
  if (total > MAX_ITEMS) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_cfn_list_stacks(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* sv = rtk::json::get(v, "StackSummaries");
  const rtk::json::Value::array_t* stacks = sv ? rtk::json::as_array(*sv) : nullptr;
  if (!stacks) return std::nullopt;

  std::vector<std::string> result;
  size_t total = stacks->size();

  for (size_t i = 0; i < stacks->size() && i < MAX_ITEMS; ++i) {
    const rtk::json::Value& stack = (*stacks)[i];
    auto str_or = [&stack](const char* key, std::string_view def) -> std::string_view {
      const rtk::json::Value* f = rtk::json::get(stack, key);
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) return *s;
      }
      return def;
    };
    std::string_view name = str_or("StackName", "?");
    std::string_view status = str_or("StackStatus", "?");
    std::string_view date = "?";
    {
      const rtk::json::Value* lu = rtk::json::get(stack, "LastUpdatedTime");
      std::optional<std::string_view> s = lu ? rtk::json::as_str(*lu) : std::nullopt;
      if (!s) {
        const rtk::json::Value* cr = rtk::json::get(stack, "CreationTime");
        s = cr ? rtk::json::as_str(*cr) : std::nullopt;
      }
      if (s) date = *s;
    }
    result.push_back(
        fmt::format("{} {} {}", name, status, rtk::core::utils::truncate_iso_date(date)));
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "stacks");
  if (total > MAX_ITEMS) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_cfn_describe_stacks(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* sv = rtk::json::get(v, "Stacks");
  const rtk::json::Value::array_t* stacks = sv ? rtk::json::as_array(*sv) : nullptr;
  if (!stacks) return std::nullopt;

  std::vector<std::string> result;
  size_t total = stacks->size();

  for (size_t i = 0; i < stacks->size() && i < MAX_ITEMS; ++i) {
    const rtk::json::Value& stack = (*stacks)[i];
    auto str_or = [&stack](const char* key, std::string_view def) -> std::string_view {
      const rtk::json::Value* f = rtk::json::get(stack, key);
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) return *s;
      }
      return def;
    };
    std::string_view name = str_or("StackName", "?");
    std::string_view status = str_or("StackStatus", "?");
    std::string_view date = "?";
    {
      const rtk::json::Value* lu = rtk::json::get(stack, "LastUpdatedTime");
      std::optional<std::string_view> s = lu ? rtk::json::as_str(*lu) : std::nullopt;
      if (!s) {
        const rtk::json::Value* cr = rtk::json::get(stack, "CreationTime");
        s = cr ? rtk::json::as_str(*cr) : std::nullopt;
      }
      if (s) date = *s;
    }
    result.push_back(
        fmt::format("{} {} {}", name, status, rtk::core::utils::truncate_iso_date(date)));

    const rtk::json::Value* ov = rtk::json::get(stack, "Outputs");

    const rtk::json::Value::array_t* outputs = ov ? rtk::json::as_array(*ov) : nullptr;
    if (outputs) {
      for (const auto& out : *outputs) {
        std::string_view key = "?";
        {
          const rtk::json::Value* k = rtk::json::get(out, "OutputKey");
          if (k) {
            if (std::optional<std::string_view> s = rtk::json::as_str(*k)) key = *s;
          }
        }
        std::string_view val = "?";
        {
          const rtk::json::Value* x = rtk::json::get(out, "OutputValue");
          if (x) {
            if (std::optional<std::string_view> s = rtk::json::as_str(*x)) val = *s;
          }
        }
        result.push_back(fmt::format("  {}={}", key, val));
      }
    }
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "stacks");
  if (total > MAX_ITEMS) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

// --- P0 filters: CloudWatch Logs, CloudFormation Events, Lambda ---

/// Convert days since Unix epoch to (year, month, day). Civil calendar, UTC.
std::tuple<int64_t, int64_t, int64_t> days_to_ymd(int64_t days) {
  // Algorithm from http://howardhinnant.github.io/date_algorithms.html
  int64_t z = days + 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  int64_t doe = z - era * 146097;
  int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t y = yoe + era * 400;
  int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  int64_t mp = (5 * doy + 2) / 153;
  int64_t d = doy - (153 * mp + 2) / 5 + 1;
  int64_t m = mp < 10 ? mp + 3 : mp - 9;
  y = m <= 2 ? y + 1 : y;
  return {y, m, d};
}

std::optional<FilterResult> filter_logs_events(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* ev = rtk::json::get(v, "events");
  const rtk::json::Value::array_t* events = ev ? rtk::json::as_array(*ev) : nullptr;
  if (!events) return std::nullopt;

  size_t total = events->size();
  bool truncated = total > MAX_LOG_EVENTS;
  std::vector<std::string> lines;

  for (size_t i = 0; i < events->size() && i < MAX_LOG_EVENTS; ++i) {
    const rtk::json::Value& event = (*events)[i];
    // Convert epoch ms to YYYY-MM-DD HH:MM:SS UTC
    std::optional<int64_t> maybe_ts;
    {
      const rtk::json::Value* ts_v = rtk::json::get(event, "timestamp");
      if (ts_v) maybe_ts = rtk::json::as_i64(*ts_v);
    }
    std::string time_str;
    if (maybe_ts && *maybe_ts > 0) {
      int64_t ts = *maybe_ts;
      int64_t epoch_secs = ts / 1000;
      // Days since Unix epoch
      int64_t days = epoch_secs / 86400;
      int64_t time_of_day = epoch_secs % 86400;
      int64_t h = time_of_day / 3600;
      int64_t m = (time_of_day % 3600) / 60;
      int64_t s = time_of_day % 60;
      // Convert days to Y-M-D (simplified: good through 2099)
      auto [y, mo, d] = days_to_ymd(days);
      time_str = fmt::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", y, mo, d, h, m, s);
    } else {
      time_str = "??:??:??";
    }

    std::string_view msg = "";
    {
      const rtk::json::Value* msg_v = rtk::json::get(event, "message");
      if (msg_v) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*msg_v)) msg = *s;
      }
    }
    msg = rtk::str::trim_end(msg);
    // If the message is JSON, compact it to one line
    std::string compact_msg;
    if (rtk::str::starts_with(msg, '{')) {
      rtk::Result<rtk::json::Value> msg_parsed = rtk::json::from_str(msg);
      if (msg_parsed.is_ok()) {
        compact_msg = rtk::json::to_string(msg_parsed.value());
      } else {
        compact_msg = std::string(msg);
      }
    } else {
      compact_msg = std::string(msg);
    }

    lines.push_back(fmt::format("{} {}", time_str, compact_msg));
  }

  if (truncated) {
    lines.push_back(fmt::format("… +{} more events", total - MAX_LOG_EVENTS));
  }

  std::string text = rtk::str::join(lines, "\n");
  if (truncated) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_cfn_events(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* ev = rtk::json::get(v, "StackEvents");
  const rtk::json::Value::array_t* events = ev ? rtk::json::as_array(*ev) : nullptr;
  if (!events) return std::nullopt;

  std::vector<std::string> failed;
  size_t failed_count = 0;
  size_t success_count = 0;

  for (const auto& event : *events) {
    std::string_view status = "?";
    {
      const rtk::json::Value* f = rtk::json::get(event, "ResourceStatus");
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) status = *s;
      }
    }
    std::string_view logical_id = "?";
    {
      const rtk::json::Value* f = rtk::json::get(event, "LogicalResourceId");
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) logical_id = *s;
      }
    }
    std::string_view resource_type_raw = "?";
    {
      const rtk::json::Value* f = rtk::json::get(event, "ResourceType");
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) resource_type_raw = *s;
      }
    }
    std::string_view resource_type = resource_type_raw;
    if (std::optional<std::string_view> s = rtk::str::strip_prefix(resource_type_raw, "AWS::")) {
      resource_type = *s;
    }
    std::string_view ts = "?";
    {
      const rtk::json::Value* f = rtk::json::get(event, "Timestamp");
      std::optional<std::string_view> s = f ? rtk::json::as_str(*f) : std::nullopt;
      if (s) ts = rtk::core::utils::truncate_iso_date(*s);
    }

    if (rtk::str::contains(status, "FAILED") || rtk::str::contains(status, "ROLLBACK")) {
      failed_count += 1;
      if (failed.size() < MAX_ITEMS) {
        std::string_view reason = "";
        {
          const rtk::json::Value* f = rtk::json::get(event, "ResourceStatusReason");
          if (f) {
            if (std::optional<std::string_view> s = rtk::json::as_str(*f)) reason = *s;
          }
        }
        std::string line = fmt::format("{} {} {} {}", ts, logical_id, resource_type, status);
        if (!reason.empty()) {
          line += fmt::format(" REASON: {}", reason);
        }
        failed.push_back(std::move(line));
      }
    } else {
      success_count += 1;
    }
  }

  size_t total_events = events->size();
  std::vector<std::string> lines;
  lines.push_back(fmt::format("CloudFormation: {} events ({} failed, {} successful)", total_events,
                              failed_count, success_count));

  if (!failed.empty()) {
    lines.push_back("--- FAILURES ---");
    for (const auto& f : failed) {
      lines.push_back(fmt::format("  {}", f));
    }
  }

  if (success_count > 0) {
    lines.push_back(fmt::format("+ {} successful resources", success_count));
  }

  // Truncate if huge number of events
  bool truncated = total_events > MAX_ITEMS * 5;  // >100 events
  std::string text = rtk::str::join(lines, "\n");
  if (truncated) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_lambda_list(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* fv = rtk::json::get(v, "Functions");
  const rtk::json::Value::array_t* functions = fv ? rtk::json::as_array(*fv) : nullptr;
  if (!functions) return std::nullopt;

  size_t total = functions->size();
  bool truncated = total > MAX_ITEMS;
  std::vector<std::string> result;

  for (size_t i = 0; i < functions->size() && i < MAX_ITEMS; ++i) {
    const rtk::json::Value& func = (*functions)[i];
    auto str_or = [&func](const char* key, std::string_view def) -> std::string_view {
      const rtk::json::Value* f = rtk::json::get(func, key);
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) return *s;
      }
      return def;
    };
    std::string_view name = str_or("FunctionName", "?");
    std::string_view runtime = str_or("Runtime", "?");
    int64_t memory = 0;
    {
      const rtk::json::Value* f = rtk::json::get(func, "MemorySize");
      if (f) {
        if (std::optional<int64_t> n = rtk::json::as_i64(*f)) memory = *n;
      }
    }
    int64_t timeout = 0;
    {
      const rtk::json::Value* f = rtk::json::get(func, "Timeout");
      if (f) {
        if (std::optional<int64_t> n = rtk::json::as_i64(*f)) timeout = *n;
      }
    }
    std::string_view state = str_or("State", "active");
    // SECURITY: Environment is intentionally NOT read (may contain secrets)
    result.push_back(fmt::format("{} {} {}MB {}s {}", name, runtime, memory, timeout, state));
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "functions");
  if (truncated) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_lambda_get(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* config_v = rtk::json::get(v, "Configuration");
  static const rtk::json::Value NULL_CONFIG = rtk::json::Value();
  const rtk::json::Value& config = config_v ? *config_v : NULL_CONFIG;

  auto str_or = [&config](const char* key, std::string_view def) -> std::string_view {
    const rtk::json::Value* f = rtk::json::get(config, key);
    if (f) {
      if (std::optional<std::string_view> s = rtk::json::as_str(*f)) return *s;
    }
    return def;
  };
  std::string_view name = str_or("FunctionName", "?");
  std::string_view runtime = str_or("Runtime", "?");
  std::string_view handler = str_or("Handler", "?");
  int64_t memory = 0;
  {
    const rtk::json::Value* f = rtk::json::get(config, "MemorySize");
    if (f) {
      if (std::optional<int64_t> n = rtk::json::as_i64(*f)) memory = *n;
    }
  }
  int64_t timeout = 0;
  {
    const rtk::json::Value* f = rtk::json::get(config, "Timeout");
    if (f) {
      if (std::optional<int64_t> n = rtk::json::as_i64(*f)) timeout = *n;
    }
  }
  std::string_view state = str_or("State", "active");
  std::string_view last_modified = "?";
  {
    const rtk::json::Value* f = rtk::json::get(config, "LastModified");
    std::optional<std::string_view> s = f ? rtk::json::as_str(*f) : std::nullopt;
    if (s) last_modified = rtk::core::utils::truncate_iso_date(*s);
  }
  // SECURITY: Environment and Code.Location intentionally NOT read

  std::string text = fmt::format("{} {} {} {}MB {}s {} {}", name, runtime, handler, memory, timeout,
                                 state, last_modified);

  // Show layer names if present
  // Layer ARNs use colons: arn:aws:lambda:region:acct:layer:name:version
  const rtk::json::Value* lv = rtk::json::get(config, "Layers");
  const rtk::json::Value::array_t* layers = lv ? rtk::json::as_array(*lv) : nullptr;
  if (layers && !layers->empty()) {
    std::vector<std::string> layer_names;
    for (const auto& l : *layers) {
      const rtk::json::Value* arn_v = rtk::json::get(l, "Arn");
      std::optional<std::string_view> arn = arn_v ? rtk::json::as_str(*arn_v) : std::nullopt;
      if (!arn) continue;
      std::vector<std::string_view> parts = rtk::str::rsplitn(*arn, 3, ':');
      if (parts.size() >= 2) {
        layer_names.push_back(fmt::format("{}:{}", parts[1], parts[0]));
      } else {
        layer_names.push_back(std::string(*arn));
      }
    }
    text += fmt::format("\n  layers: {}", rtk::str::join(layer_names, ", "));
  }

  return new_result(std::move(text));
}

// --- P1 filters: IAM, DynamoDB, ECS tasks ---

/// Extract principal services/accounts from AssumeRolePolicyDocument.
/// Returns compact list like ["lambda.amazonaws.com", "ecs-tasks.amazonaws.com"]
/// instead of the full 200+ token JSON policy document.
std::vector<std::string> extract_assume_principals(const rtk::json::Value& role) {
  std::vector<std::string> principals;
  // AssumeRolePolicyDocument can be a JSON string or an object
  std::optional<rtk::json::Value> doc;
  const rtk::json::Value* arpd = rtk::json::get(role, "AssumeRolePolicyDocument");
  if (arpd) {
    if (std::optional<std::string_view> s = rtk::json::as_str(*arpd)) {
      rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(*s);
      if (parsed.is_ok()) doc = std::move(parsed).value();
    } else if (arpd->is_object()) {
      doc = *arpd;
    }
  }
  if (doc) {
    const rtk::json::Value* st = rtk::json::get(*doc, "Statement");
    const rtk::json::Value::array_t* stmts = st ? rtk::json::as_array(*st) : nullptr;
    if (stmts) {
      for (const auto& stmt : *stmts) {
        const rtk::json::Value* principal_v = rtk::json::get(stmt, "Principal");
        static const rtk::json::Value NULL_PRINCIPAL = rtk::json::Value();
        const rtk::json::Value& principal = principal_v ? *principal_v : NULL_PRINCIPAL;
        // Principal can be "*", {"Service": "..."}, {"AWS": "..."}, etc.
        if (std::optional<std::string_view> s = rtk::json::as_str(principal)) {
          principals.push_back(std::string(*s));
        } else {
          bool handled = false;
          const rtk::json::Value* svc_v = rtk::json::get(principal, "Service");
          if (svc_v) {
            if (std::optional<std::string_view> s = rtk::json::as_str(*svc_v)) {
              principals.push_back(std::string(*s));
              handled = true;
            } else if (const rtk::json::Value::array_t* svcs = rtk::json::as_array(*svc_v)) {
              for (const auto& s : *svcs) {
                if (std::optional<std::string_view> x = rtk::json::as_str(s)) {
                  principals.push_back(std::string(*x));
                }
              }
              handled = true;
            }
          }
          if (handled) continue;
          const rtk::json::Value* aws_v = rtk::json::get(principal, "AWS");
          if (aws_v) {
            if (std::optional<std::string_view> s = rtk::json::as_str(*aws_v)) {
              principals.emplace_back(rtk::core::utils::shorten_arn(*s));
            } else if (const rtk::json::Value::array_t* awss = rtk::json::as_array(*aws_v)) {
              for (const auto& a : *awss) {
                if (std::optional<std::string_view> x = rtk::json::as_str(a)) {
                  principals.emplace_back(rtk::core::utils::shorten_arn(*x));
                }
              }
            }
          }
        }
      }
    }
  }
  // `principals.dedup()`: Vec::dedup removes *consecutive* duplicates only.
  principals.erase(std::unique(principals.begin(), principals.end()), principals.end());
  return principals;
}

std::optional<FilterResult> filter_iam_roles(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* rv = rtk::json::get(v, "Roles");
  const rtk::json::Value::array_t* roles = rv ? rtk::json::as_array(*rv) : nullptr;
  if (!roles) return std::nullopt;

  size_t total = roles->size();
  bool truncated = total > MAX_ITEMS;
  std::vector<std::string> result;

  for (size_t i = 0; i < roles->size() && i < MAX_ITEMS; ++i) {
    const rtk::json::Value& role = (*roles)[i];
    std::string_view name = "?";
    {
      const rtk::json::Value* f = rtk::json::get(role, "RoleName");
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) name = *s;
      }
    }
    std::string_view date = "?";
    {
      const rtk::json::Value* f = rtk::json::get(role, "CreateDate");
      std::optional<std::string_view> s = f ? rtk::json::as_str(*f) : std::nullopt;
      if (s) date = rtk::core::utils::truncate_iso_date(*s);
    }
    std::string_view desc = "";
    {
      const rtk::json::Value* f = rtk::json::get(role, "Description");
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) desc = *s;
      }
    }

    // Extract principals from AssumeRolePolicyDocument (compact, not full JSON)
    std::vector<std::string> principals = extract_assume_principals(role);
    std::string principal_str;
    if (principals.empty()) {
      principal_str = std::string();
    } else {
      principal_str = fmt::format(" assume:[{}]", rtk::str::join(principals, ","));
    }

    if (desc.empty()) {
      result.push_back(fmt::format("{} {}{}", name, date, principal_str));
    } else {
      result.push_back(fmt::format("{} {} [{}]{}", name, date, desc, principal_str));
    }
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "roles");
  if (truncated) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_iam_users(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* uv = rtk::json::get(v, "Users");
  const rtk::json::Value::array_t* users = uv ? rtk::json::as_array(*uv) : nullptr;
  if (!users) return std::nullopt;

  size_t total = users->size();
  bool truncated = total > MAX_ITEMS;
  std::vector<std::string> result;

  for (size_t i = 0; i < users->size() && i < MAX_ITEMS; ++i) {
    const rtk::json::Value& user = (*users)[i];
    std::string_view name = "?";
    {
      const rtk::json::Value* f = rtk::json::get(user, "UserName");
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) name = *s;
      }
    }
    std::string_view date = "?";
    {
      const rtk::json::Value* f = rtk::json::get(user, "CreateDate");
      std::optional<std::string_view> s = f ? rtk::json::as_str(*f) : std::nullopt;
      if (s) date = rtk::core::utils::truncate_iso_date(*s);
    }
    result.push_back(fmt::format("{} created:{}", name, date));
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "users");
  if (truncated) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

/// Recursively unwrap DynamoDB typed values to plain JSON.
/// `{"S": "foo"}` -> `"foo"`, `{"N": "42"}` -> `42`, `{"M": {...}}` -> unwrapped object, etc.
rtk::json::Value unwrap_dynamodb_value(const rtk::json::Value& val, size_t depth) {
  if (depth > 10) {
    return val;
  }

  if (val.is_object()) {
    const rtk::json::Value::object_t& obj = val.get_ref<const rtk::json::Value::object_t&>();
    if (obj.size() == 1 && obj.begin() != obj.end()) {
      const std::string& key = obj.begin()->first;
      const rtk::json::Value& inner = obj.begin()->second;
      if (key == "S" || key == "B") {
        return inner;
      }
      if (key == "N") {
        if (std::optional<std::string_view> s = rtk::json::as_str(inner)) {
          // Try i64 first, then f64
          if (std::optional<int64_t> n = rtk::str::parse<int64_t>(*s)) {
            return rtk::json::Value(*n);
          }
          // `serde_json::Number::from_f64(f)` is `None` for NaN and the infinities, and only
          // its `Some` arm returns; anything else falls through to the String.
          if (std::optional<double> f = rtk::str::parse<double>(*s)) {
            if (std::isfinite(*f)) {
              return rtk::json::Value(*f);
            }
          }
          return rtk::json::Value(std::string(*s));
        }
        return inner;
      }
      if (key == "BOOL") {
        return inner;
      }
      if (key == "NULL") {
        return rtk::json::Value();
      }
      if (key == "L") {
        const rtk::json::Value::array_t* arr = rtk::json::as_array(inner);
        if (arr) {
          rtk::json::Value out = rtk::json::Value::array();
          for (const auto& e : *arr) {
            out.push_back(unwrap_dynamodb_value(e, depth + 1));
          }
          return out;
        }
      }
      if (key == "M") {
        const rtk::json::Value::object_t* map = rtk::json::as_object(inner);
        if (map) {
          rtk::json::Value out = rtk::json::Value::object();
          for (auto it = map->begin(); it != map->end(); ++it) {
            out[it->first] = unwrap_dynamodb_value(it->second, depth + 1);
          }
          return out;
        }
      }
      if (key == "SS") {
        return inner;
      }
      if (key == "NS") {
        // Parse NS set: try i64 first, then f64
        const rtk::json::Value::array_t* arr = rtk::json::as_array(inner);
        if (arr) {
          rtk::json::Value nums = rtk::json::Value::array();
          for (const auto& e : *arr) {
            std::optional<std::string_view> s = rtk::json::as_str(e);
            if (!s) continue;
            if (std::optional<int64_t> n = rtk::str::parse<int64_t>(*s)) {
              nums.push_back(rtk::json::Value(*n));
            } else if (std::optional<double> f = rtk::str::parse<double>(*s)) {
              // `Number::from_f64(f).map(Value::Number)` drops NaN and the infinities.
              if (std::isfinite(*f)) nums.push_back(rtk::json::Value(*f));
            } else {
              nums.push_back(rtk::json::Value(std::string(*s)));
            }
          }
          return nums;
        }
        return inner;
      }
      if (key == "BS") {
        return inner;
      }
    }
    // Not a DynamoDB type wrapper — unwrap each field as a potential item
    rtk::json::Value out = rtk::json::Value::object();
    for (auto it = obj.begin(); it != obj.end(); ++it) {
      out[it->first] = unwrap_dynamodb_value(it->second, depth + 1);
    }
    return out;
  }

  return val;
}

std::optional<FilterResult> filter_dynamodb_items(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* iv = rtk::json::get(v, "Items");
  const rtk::json::Value::array_t* items = iv ? rtk::json::as_array(*iv) : nullptr;
  if (!items) return std::nullopt;

  int64_t count = static_cast<int64_t>(items->size());
  {
    const rtk::json::Value* f = rtk::json::get(v, "Count");
    if (f) {
      if (std::optional<int64_t> n = rtk::json::as_i64(*f)) count = *n;
    }
  }
  int64_t scanned = count;
  {
    const rtk::json::Value* f = rtk::json::get(v, "ScannedCount");
    if (f) {
      if (std::optional<int64_t> n = rtk::json::as_i64(*f)) scanned = *n;
    }
  }
  size_t total = items->size();
  bool truncated = total > MAX_ITEMS;

  std::vector<std::string> lines;
  lines.push_back(fmt::format("Count: {}/{}", count, scanned));

  // Show ConsumedCapacity if present
  {
    const rtk::json::Value* cv = rtk::json::get(v, "ConsumedCapacity");
    const rtk::json::Value::object_t* capacity = cv ? rtk::json::as_object(*cv) : nullptr;
    if (capacity) {
      const rtk::json::Value* uv = rtk::json::get(*cv, "CapacityUnits");
      std::optional<double> units = uv ? rtk::json::as_f64(*uv) : std::nullopt;
      if (units) {
        lines.push_back(fmt::format("Capacity: {} RCU", rtk::str::display_f64(*units)));
      }
    }
  }

  // Show pagination status if LastEvaluatedKey exists
  {
    const rtk::json::Value* lv = rtk::json::get(v, "LastEvaluatedKey");
    if (lv && lv->is_object()) {
      lines.push_back("(paginated — more results available)");
    }
  }

  for (size_t i = 0; i < items->size() && i < MAX_ITEMS; ++i) {
    rtk::json::Value unwrapped = unwrap_dynamodb_value((*items)[i], 0);
    lines.push_back(rtk::json::to_string(unwrapped));
  }

  if (truncated) {
    lines.push_back(fmt::format("… +{} more items", total - MAX_ITEMS));
  }

  std::string text = rtk::str::join(lines, "\n");
  if (truncated) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_ecs_tasks(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* tv = rtk::json::get(v, "tasks");
  const rtk::json::Value::array_t* tasks = tv ? rtk::json::as_array(*tv) : nullptr;
  if (!tasks) return std::nullopt;

  size_t total = tasks->size();
  bool truncated = total > MAX_ITEMS;
  std::vector<std::string> result;

  for (size_t i = 0; i < tasks->size() && i < MAX_ITEMS; ++i) {
    const rtk::json::Value& task = (*tasks)[i];
    std::string_view task_arn = "?";
    {
      const rtk::json::Value* f = rtk::json::get(task, "taskArn");
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) task_arn = *s;
      }
    }
    std::string_view task_id = rtk::core::utils::shorten_arn(task_arn);
    std::string_view status = "?";
    {
      const rtk::json::Value* f = rtk::json::get(task, "lastStatus");
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) status = *s;
      }
    }

    std::vector<std::string> containers;
    {
      const rtk::json::Value* cv = rtk::json::get(task, "containers");
      const rtk::json::Value::array_t* cs = cv ? rtk::json::as_array(*cv) : nullptr;
      if (cs) {
        for (const auto& c : *cs) {
          std::string_view name = "?";
          {
            const rtk::json::Value* f = rtk::json::get(c, "name");
            if (f) {
              if (std::optional<std::string_view> s = rtk::json::as_str(*f)) name = *s;
            }
          }
          std::string_view cstatus = "?";
          {
            const rtk::json::Value* f = rtk::json::get(c, "lastStatus");
            if (f) {
              if (std::optional<std::string_view> s = rtk::json::as_str(*f)) cstatus = *s;
            }
          }
          std::optional<int64_t> exit;
          {
            const rtk::json::Value* f = rtk::json::get(c, "exitCode");
            if (f) exit = rtk::json::as_i64(*f);
          }
          if (exit) {
            containers.push_back(fmt::format("{}:{}(exit:{})", name, cstatus, *exit));
          } else {
            containers.push_back(fmt::format("{}:{}", name, cstatus));
          }
        }
      }
    }

    std::string_view stopped_reason = "";
    {
      const rtk::json::Value* f = rtk::json::get(task, "stoppedReason");
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) stopped_reason = *s;
      }
    }
    std::string reason_str = stopped_reason.empty()
                                 ? std::string()
                                 : fmt::format(" reason:{}", stopped_reason);

    result.push_back(fmt::format("{} {} containers:[{}]{}", task_id, status,
                                 rtk::str::join(containers, ", "), reason_str));
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "tasks");
  if (truncated) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

// --- P2 filters: Security Groups, S3 objects, EKS, SQS ---

std::string format_sg_rule(const rtk::json::Value& perm) {
  std::string_view protocol = "?";
  {
    const rtk::json::Value* f = rtk::json::get(perm, "IpProtocol");
    if (f) {
      if (std::optional<std::string_view> s = rtk::json::as_str(*f)) protocol = *s;
    }
  }
  std::string_view proto = protocol == "-1" ? std::string_view("all") : protocol;

  std::optional<int64_t> from_port;
  {
    const rtk::json::Value* f = rtk::json::get(perm, "FromPort");
    if (f) from_port = rtk::json::as_i64(*f);
  }
  std::optional<int64_t> to_port;
  {
    const rtk::json::Value* f = rtk::json::get(perm, "ToPort");
    if (f) to_port = rtk::json::as_i64(*f);
  }
  std::string port;
  if (from_port && to_port && *from_port == *to_port) {
    port = fmt::format("{}", *from_port);
  } else if (from_port && to_port) {
    port = fmt::format("{}-{}", *from_port, *to_port);
  } else {
    port = "*";
  }

  std::vector<std::string> sources;
  {
    const rtk::json::Value* rv = rtk::json::get(perm, "IpRanges");
    const rtk::json::Value::array_t* ranges = rv ? rtk::json::as_array(*rv) : nullptr;
    if (ranges) {
      for (const auto& r : *ranges) {
        const rtk::json::Value* cv = rtk::json::get(r, "CidrIp");
        if (cv) {
          if (std::optional<std::string_view> cidr = rtk::json::as_str(*cv)) {
            sources.emplace_back(*cidr);
          }
        }
      }
    }
  }
  {
    const rtk::json::Value* rv = rtk::json::get(perm, "Ipv6Ranges");
    const rtk::json::Value::array_t* ranges = rv ? rtk::json::as_array(*rv) : nullptr;
    if (ranges) {
      for (const auto& r : *ranges) {
        const rtk::json::Value* cv = rtk::json::get(r, "CidrIpv6");
        if (cv) {
          if (std::optional<std::string_view> cidr = rtk::json::as_str(*cv)) {
            sources.emplace_back(*cidr);
          }
        }
      }
    }
  }
  {
    const rtk::json::Value* gv = rtk::json::get(perm, "UserIdGroupPairs");
    const rtk::json::Value::array_t* groups = gv ? rtk::json::as_array(*gv) : nullptr;
    if (groups) {
      for (const auto& g : *groups) {
        std::string_view gid = "?";
        const rtk::json::Value* f = rtk::json::get(g, "GroupId");
        if (f) {
          if (std::optional<std::string_view> s = rtk::json::as_str(*f)) gid = *s;
        }
        sources.emplace_back(gid);
      }
    }
  }

  std::string src = sources.empty() ? std::string("?") : rtk::str::join(sources, ",");

  if (proto == "all") {
    return fmt::format("all<-{}", src);
  } else {
    return fmt::format("{}/{}<-{}", proto, port, src);
  }
}

std::optional<FilterResult> filter_security_groups(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* gv = rtk::json::get(v, "SecurityGroups");
  const rtk::json::Value::array_t* groups = gv ? rtk::json::as_array(*gv) : nullptr;
  if (!groups) return std::nullopt;

  size_t total = groups->size();
  bool truncated = total > MAX_ITEMS;
  std::vector<std::string> result;

  for (size_t i = 0; i < groups->size() && i < MAX_ITEMS; ++i) {
    const rtk::json::Value& sg = (*groups)[i];
    std::string_view name = "?";
    {
      const rtk::json::Value* f = rtk::json::get(sg, "GroupName");
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) name = *s;
      }
    }
    std::string_view id = "?";
    {
      const rtk::json::Value* f = rtk::json::get(sg, "GroupId");
      if (f) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*f)) id = *s;
      }
    }

    std::vector<std::string> ingress;
    {
      const rtk::json::Value* pv = rtk::json::get(sg, "IpPermissions");
      const rtk::json::Value::array_t* perms = pv ? rtk::json::as_array(*pv) : nullptr;
      if (perms) {
        for (const auto& perm : *perms) ingress.push_back(format_sg_rule(perm));
      }
    }
    std::vector<std::string> egress;
    {
      const rtk::json::Value* pv = rtk::json::get(sg, "IpPermissionsEgress");
      const rtk::json::Value::array_t* perms = pv ? rtk::json::as_array(*pv) : nullptr;
      if (perms) {
        for (const auto& perm : *perms) egress.push_back(format_sg_rule(perm));
      }
    }

    std::string ingress_str = ingress.empty() ? std::string("none") : rtk::str::join(ingress, ", ");
    std::string egress_str = egress.empty() ? std::string("none") : rtk::str::join(egress, ", ");

    result.push_back(
        fmt::format("{} ({}) ingress: {} | egress: {}", name, id, ingress_str, egress_str));
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "groups");
  if (truncated) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_s3_objects(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  static const std::vector<rtk::json::Value> EMPTY_VEC;
  const rtk::json::Value::array_t* contents = nullptr;
  {
    const rtk::json::Value* cv = rtk::json::get(v, "Contents");
    if (cv) contents = rtk::json::as_array(*cv);
  }
  (void)EMPTY_VEC;
  const rtk::json::Value::array_t* content_list = contents;

  size_t total = content_list ? content_list->size() : 0;
  bool truncated = total > MAX_ITEMS;
  std::vector<std::string> result;

  if (content_list) {
    for (size_t i = 0; i < content_list->size() && i < MAX_ITEMS; ++i) {
      const rtk::json::Value& obj = (*content_list)[i];
      std::string_view key = "?";
      {
        const rtk::json::Value* f = rtk::json::get(obj, "Key");
        if (f) {
          if (std::optional<std::string_view> s = rtk::json::as_str(*f)) key = *s;
        }
      }
      uint64_t size = 0;
      {
        const rtk::json::Value* f = rtk::json::get(obj, "Size");
        if (f) {
          if (std::optional<uint64_t> n = rtk::json::as_u64(*f)) size = *n;
        }
      }
      std::string_view modified = "?";
      {
        const rtk::json::Value* f = rtk::json::get(obj, "LastModified");
        std::optional<std::string_view> s = f ? rtk::json::as_str(*f) : std::nullopt;
        if (s) modified = rtk::core::utils::truncate_iso_date(*s);
      }
      result.push_back(fmt::format("{} {} {}", key, rtk::core::utils::human_bytes(size), modified));
    }
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "objects");
  if (truncated) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_eks_cluster(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value* cluster_v = rtk::json::get(v, "cluster");
  static const rtk::json::Value NULL_CLUSTER = rtk::json::Value();
  const rtk::json::Value& cluster = cluster_v ? *cluster_v : NULL_CLUSTER;

  auto str_or = [&cluster](const char* key, std::string_view def) -> std::string_view {
    const rtk::json::Value* f = rtk::json::get(cluster, key);
    if (f) {
      if (std::optional<std::string_view> s = rtk::json::as_str(*f)) return *s;
    }
    return def;
  };
  std::string_view name = str_or("name", "?");
  std::string_view status = str_or("status", "?");
  std::string_view version = str_or("version", "?");
  std::string_view endpoint = str_or("endpoint", "?");
  // certificateAuthority intentionally NOT read (base64 cert, 1000+ chars)

  std::string text = fmt::format("{} {} k8s/{} {}", name, status, version, endpoint);
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_sqs_messages(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();
  const rtk::json::Value::array_t* messages = nullptr;
  {
    const rtk::json::Value* mv = rtk::json::get(v, "Messages");
    if (mv) messages = rtk::json::as_array(*mv);
  }

  size_t total = messages ? messages->size() : 0;
  bool truncated = total > MAX_ITEMS;
  std::vector<std::string> result;

  if (messages) {
    for (size_t i = 0; i < messages->size() && i < MAX_ITEMS; ++i) {
      const rtk::json::Value& msg = (*messages)[i];
      std::string_view id = "?";
      {
        const rtk::json::Value* f = rtk::json::get(msg, "MessageId");
        if (f) {
          if (std::optional<std::string_view> s = rtk::json::as_str(*f)) id = *s;
        }
      }
      std::string_view id_short = id.substr(0, std::min<size_t>(8, id.size()));  // UUIDs are ASCII-safe
      std::string_view body = "?";
      {
        const rtk::json::Value* f = rtk::json::get(msg, "Body");
        if (f) {
          if (std::optional<std::string_view> s = rtk::json::as_str(*f)) body = *s;
        }
      }
      std::string body_truncated = rtk::core::utils::truncate(body, 200);
      // ReceiptHandle intentionally NOT read (200+ chars of opaque garbage)
      result.push_back(fmt::format("{} {}", id_short, body_truncated));
    }
  }

  std::string text = rtk::core::utils::join_with_overflow(result, total, MAX_ITEMS, "messages");
  if (truncated) {
    return truncated_result(std::move(text));
  }
  return new_result(std::move(text));
}

std::optional<FilterResult> filter_dynamodb_get_item(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();

  std::vector<std::string> lines;

  // Extract and unwrap the Item
  {
    const rtk::json::Value* iv = rtk::json::get(v, "Item");
    if (iv && rtk::json::as_object(*iv)) {
      rtk::json::Value unwrapped = unwrap_dynamodb_value(*iv, 0);
      lines.push_back(rtk::json::to_string(unwrapped));
    }
  }

  // Show ConsumedCapacity if present
  {
    const rtk::json::Value* cv = rtk::json::get(v, "ConsumedCapacity");
    const rtk::json::Value::object_t* capacity = cv ? rtk::json::as_object(*cv) : nullptr;
    if (capacity) {
      const rtk::json::Value* uv = rtk::json::get(*cv, "CapacityUnits");
      std::optional<double> units = uv ? rtk::json::as_f64(*uv) : std::nullopt;
      if (units) {
        lines.push_back(fmt::format("Capacity: {} RCU", rtk::str::display_f64(*units)));
      }
    }
  }

  if (lines.empty()) {
    return std::nullopt;
  }

  return new_result(rtk::str::join(lines, "\n"));
}

std::optional<FilterResult> filter_logs_query_results(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();

  std::vector<std::string> lines;

  // Show status
  {
    const rtk::json::Value* sv = rtk::json::get(v, "status");
    if (sv) {
      if (std::optional<std::string_view> s = rtk::json::as_str(*sv)) {
        lines.push_back(fmt::format("Status: {}", *s));
      }
    }
  }

  // Extract results array (array of arrays of {field, value} objects)
  {
    const rtk::json::Value* rv = rtk::json::get(v, "results");
    const rtk::json::Value::array_t* results = rv ? rtk::json::as_array(*rv) : nullptr;
    if (results) {
      size_t total = results->size();
      bool truncated = total > MAX_ITEMS;

      for (size_t i = 0; i < results->size() && i < MAX_ITEMS; ++i) {
        const rtk::json::Value& row = (*results)[i];
        const rtk::json::Value::array_t* fields = rtk::json::as_array(row);
        if (fields) {
          std::vector<std::string> field_pairs;
          for (const auto& field : *fields) {
            const rtk::json::Value* fn_v = rtk::json::get(field, "field");
            std::optional<std::string_view> field_name =
                fn_v ? rtk::json::as_str(*fn_v) : std::nullopt;
            if (!field_name) continue;
            // Skip internal @ptr field
            if (*field_name == "@ptr") {
              continue;
            }
            const rtk::json::Value* val_v = rtk::json::get(field, "value");
            std::string field_value;
            std::optional<std::string_view> as_s = val_v ? rtk::json::as_str(*val_v) : std::nullopt;
            if (as_s) {
              field_value = std::string(*as_s);
            } else {
              field_value = val_v ? rtk::json::to_string(*val_v) : std::string("null");
            }
            field_pairs.push_back(fmt::format("{}={}", *field_name, field_value));
          }
          lines.push_back(rtk::str::join(field_pairs, " "));
        }
      }

      if (truncated) {
        lines.push_back(fmt::format("… +{} more rows", total - MAX_ITEMS));
      }

      std::string text = rtk::str::join(lines, "\n");
      if (truncated) {
        return truncated_result(std::move(text));
      }
      return new_result(std::move(text));
    }
  }

  return std::nullopt;
}

/// `static S3_TRANSFER_RE: LazyLock<Regex>` — `^(upload|download|delete|copy|move):`
const rtk::Regex& S3_TRANSFER_RE() {
  static const rtk::Regex re(R"(^(upload|download|delete|copy|move):)");
  return re;
}

FilterResult filter_s3_transfer(std::string_view output) {
  std::vector<std::string_view> lines = rtk::str::lines(output);
  size_t total = lines.size();

  // Pass through short output unchanged
  if (total < 10) {
    return new_result(std::string(output));
  }

  // Count operations
  int uploaded = 0;
  int downloaded = 0;
  int deleted = 0;
  int copied = 0;
  int moved = 0;
  std::vector<std::string> errors;

  for (std::string_view line : lines) {
    std::optional<rtk::Captures> captures = S3_TRANSFER_RE().captures(line);
    if (captures) {
      std::optional<rtk::Match> m = captures->get(1);
      std::string_view kind = m ? m->as_str() : std::string_view();
      if (kind == "upload") {
        uploaded += 1;
      } else if (kind == "download") {
        downloaded += 1;
      } else if (kind == "delete") {
        deleted += 1;
      } else if (kind == "copy") {
        copied += 1;
      } else if (kind == "move") {
        moved += 1;
      }
    } else if (rtk::str::contains(line, "error") || rtk::str::contains(line, "failed")) {
      errors.emplace_back(line);
    }
  }

  std::vector<std::string> summary_parts;
  if (uploaded > 0) {
    summary_parts.push_back(fmt::format("{} uploaded", uploaded));
  }
  if (downloaded > 0) {
    summary_parts.push_back(fmt::format("{} downloaded", downloaded));
  }
  if (deleted > 0) {
    summary_parts.push_back(fmt::format("{} deleted", deleted));
  }
  if (copied > 0) {
    summary_parts.push_back(fmt::format("{} copied", copied));
  }
  if (moved > 0) {
    summary_parts.push_back(fmt::format("{} moved", moved));
  }

  std::vector<std::string> result_lines;

  if (!summary_parts.empty()) {
    result_lines.push_back(fmt::format("S3 transfer: {}, {} errors",
                                       rtk::str::join(summary_parts, ", "), errors.size()));
  }

  // Include error lines verbatim
  for (size_t i = 0; i < errors.size() && i < 10; ++i) {
    result_lines.push_back(errors[i]);
  }

  if (result_lines.empty()) {
    return new_result(std::string(output));
  }

  return new_result(rtk::str::join(result_lines, "\n"));
}

std::optional<FilterResult> filter_secrets_get(std::string_view json_str) {
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(json_str);
  if (parsed.is_err()) return std::nullopt;
  rtk::json::Value v = std::move(parsed).value();

  std::vector<std::string> lines;

  // Extract Name
  {
    const rtk::json::Value* nv = rtk::json::get(v, "Name");
    if (nv) {
      if (std::optional<std::string_view> s = rtk::json::as_str(*nv)) {
        lines.push_back(fmt::format("Name: {}", *s));
      }
    }
  }

  // Extract SecretString
  {
    const rtk::json::Value* sv = rtk::json::get(v, "SecretString");
    if (sv) {
      if (std::optional<std::string_view> secret_str = rtk::json::as_str(*sv)) {
        // Try to parse as JSON and compact it
        rtk::Result<rtk::json::Value> secret_json = rtk::json::from_str(*secret_str);
        if (secret_json.is_ok()) {
          std::string compact = rtk::json::to_string(secret_json.value());
          lines.push_back(fmt::format("Secret: {}", compact));
        } else {
          lines.push_back(fmt::format("Secret: {}", *secret_str));
        }
      }
    }
  }

  if (lines.empty()) {
    return std::nullopt;
  }

  return new_result(rtk::str::join(lines, "\n"));
}

}  // namespace detail

}  // namespace rtk::cmds::cloud::aws_cmd
