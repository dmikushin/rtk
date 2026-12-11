//! Filters Docker and kubectl output into compact summaries.

#include "cmds/cloud/container.hpp"

#include "cmds/system/log_cmd.hpp"
#include "compat/io.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/stream.hpp"
#include "core/tee.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <utility>

namespace rtk::cmds::cloud::container {

using detail::compact_ports;
using detail::format_container_line;
using detail::format_container_line_from_parts;
using detail::format_kubectl_pods;
using detail::format_kubectl_services;

rtk::Result<int32_t> run(ContainerCmd cmd, const std::vector<std::string>& args, uint8_t verbose) {
  switch (cmd) {
    case ContainerCmd::DockerPs:
      return detail::docker_ps(verbose);
    case ContainerCmd::DockerPsAll:
      return detail::docker_ps_all(verbose);
    case ContainerCmd::DockerImages:
      return detail::docker_images(verbose);
    case ContainerCmd::DockerLogs:
      return detail::docker_logs(args, verbose);
    case ContainerCmd::KubectlPods:
      return k8s_pods("kubectl", args, verbose);
    case ContainerCmd::KubectlServices:
      return k8s_services("kubectl", args, verbose);
    case ContainerCmd::KubectlLogs:
      return k8s_logs("kubectl", args, verbose);
  }
  return 0;  // unreachable: every variant is listed above
}

namespace detail {

rtk::Result<int32_t> run_k8s_json(
    rtk::Command cmd, std::string_view tool, std::string_view label,
    const std::function<std::string(const rtk::json::Value&)>& filter_fn) {
  return rtk::core::runner::run_filtered(
      std::move(cmd), tool, label,
      [&filter_fn, tool](std::string_view stdout_) -> std::string {
        rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(stdout_);
        if (parsed.is_ok()) {
          rtk::json::Value json = std::move(parsed).value();
          return filter_fn(json);
        }
        rtk::io::eprintln("[rtk] {}: JSON parse failed: {}", tool, parsed.error().to_string());
        return std::string(stdout_);
      },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure().no_trailing_newline());
}

rtk::Result<int32_t> docker_ps(uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::core::stream::CaptureResult base = RTK_TRY(
      rtk::core::stream::exec_capture(rtk::core::utils::resolved_command("docker").args({"ps"}))
          .context("Failed to run docker ps"));
  if (!base.success()) {
    rtk::io::eprint("{}", base.stderr);
    rtk::io::print("{}", base.stdout);
    timer.track("docker ps", "rtk docker ps", base.stdout, base.stdout);
    return base.exit_code;
  }
  std::string raw = base.stdout;

  std::optional<std::string> stdout_;
  {
    rtk::Result<rtk::core::stream::CaptureResult> r = rtk::core::stream::exec_capture(
        rtk::core::utils::resolved_command("docker").args(
            {"ps", "--format",
             "{{.ID}}\t{{.Names}}\t{{.Status}}\t{{.Image}}\t{{.Ports}}"}));
    if (r.is_ok() && r.value().success()) {
      stdout_ = std::move(r).value().stdout;
    }
  }
  if (!stdout_) {
    rtk::io::print("{}", raw);
    timer.track("docker ps", "rtk docker ps", raw, raw);
    return 0;
  }

  std::string rtk;

  constexpr size_t MAX_CONTAINERS = rtk::core::truncate::CAP_LIST;
  std::vector<std::string> lines;
  for (std::string_view l : rtk::str::lines(*stdout_)) {
    if (rtk::str::trim(l).empty()) {
      continue;
    }
    if (std::optional<std::string> entry = format_container_line(l, true)) {
      lines.push_back(std::move(*entry));
    }
  }

  rtk += fmt::format("[docker] {} containers:\n", lines.size());
  for (size_t i = 0; i < lines.size() && i < MAX_CONTAINERS; ++i) {
    rtk += lines[i];
  }
  if (lines.size() > MAX_CONTAINERS) {
    rtk += fmt::format("  … +{} more\n", lines.size() - MAX_CONTAINERS);
    std::string full;
    for (const auto& l : lines) full += l;
    std::optional<std::string> hint = rtk::core::tee::force_tee_hint(full, "docker-ps");
    if (hint) {
      rtk += fmt::format("{}\n", *hint);
    }
  }

  std::string_view shown = rtk::core::guard::never_worse(raw, rtk);
  rtk::io::print("{}", shown);
  timer.track("docker ps", "rtk docker ps", raw, shown);
  return 0;
}

rtk::Result<int32_t> docker_ps_all(uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::core::stream::CaptureResult base = RTK_TRY(
      rtk::core::stream::exec_capture(
          rtk::core::utils::resolved_command("docker").args({"ps", "-a"}))
          .context("Failed to run docker ps -a"));
  if (!base.success()) {
    rtk::io::eprint("{}", base.stderr);
    rtk::io::print("{}", base.stdout);
    timer.track("docker ps -a", "rtk docker ps -a", base.stdout, base.stdout);
    return base.exit_code;
  }
  std::string raw = base.stdout;

  std::optional<std::string> stdout_;
  {
    rtk::Result<rtk::core::stream::CaptureResult> r = rtk::core::stream::exec_capture(
        rtk::core::utils::resolved_command("docker").args(
            {"ps", "-a", "--format",
             "{{.State}}\t{{.ID}}\t{{.Names}}\t{{.Status}}\t{{.Image}}\t{{.Ports}}"}));
    if (r.is_ok() && r.value().success()) {
      stdout_ = std::move(r).value().stdout;
    }
  }
  if (!stdout_) {
    rtk::io::print("{}", raw);
    timer.track("docker ps -a", "rtk docker ps -a", raw, raw);
    return 0;
  }

  std::vector<std::string> running_lines;
  std::vector<std::string> stopped_lines;
  for (std::string_view line : rtk::str::lines(*stdout_)) {
    if (rtk::str::trim(line).empty()) {
      continue;
    }
    std::vector<std::string_view> parts = rtk::str::split(line, '\t');
    std::string_view state = parts.empty() ? std::string_view() : parts[0];
    bool is_running = state == "running" || state == "restarting";
    std::vector<std::string_view> tail(parts.begin() + (parts.empty() ? 0 : 1), parts.end());
    if (std::optional<std::string> entry = format_container_line_from_parts(tail, is_running)) {
      if (is_running) {
        running_lines.push_back(std::move(*entry));
      } else {
        stopped_lines.push_back(std::move(*entry));
      }
    }
  }

  constexpr size_t MAX_CONTAINERS = 20;
  bool truncated =
      running_lines.size() > MAX_CONTAINERS || stopped_lines.size() > MAX_CONTAINERS;

  std::string rtk;
  rtk += fmt::format("[docker] {} running:\n", running_lines.size());
  for (size_t i = 0; i < running_lines.size() && i < MAX_CONTAINERS; ++i) {
    rtk += running_lines[i];
  }
  if (running_lines.size() > MAX_CONTAINERS) {
    rtk += fmt::format("  … +{} more\n", running_lines.size() - MAX_CONTAINERS);
  }
  if (!stopped_lines.empty()) {
    rtk += fmt::format("[docker] {} stopped/exited:\n", stopped_lines.size());
    for (size_t i = 0; i < stopped_lines.size() && i < MAX_CONTAINERS; ++i) {
      rtk += stopped_lines[i];
    }
    if (stopped_lines.size() > MAX_CONTAINERS) {
      rtk += fmt::format("  … +{} more\n", stopped_lines.size() - MAX_CONTAINERS);
    }
  }
  if (truncated) {
    std::string full;
    for (const auto& l : running_lines) full += l;
    for (const auto& l : stopped_lines) full += l;
    std::optional<std::string> hint = rtk::core::tee::force_tee_hint(full, "docker-ps-a");
    if (hint) {
      rtk += fmt::format("{}\n", *hint);
    }
  }

  std::string_view shown = rtk::core::guard::never_worse(raw, rtk);
  rtk::io::print("{}", shown);
  timer.track("docker ps -a", "rtk docker ps -a", raw, shown);
  return 0;
}

std::optional<std::string> format_container_line(std::string_view line, bool with_ports) {
  std::vector<std::string_view> parts = rtk::str::split(line, '\t');
  return format_container_line_from_parts(parts, with_ports);
}

std::optional<std::string> format_container_line_from_parts(
    const std::vector<std::string_view>& parts, bool with_ports) {
  if (parts.size() < 4) {
    return std::nullopt;
  }
  std::string_view id = parts[0].substr(0, std::min<size_t>(12, parts[0].size()));
  std::string_view name = parts[1];
  std::string_view status = rtk::str::trim(parts[2]);
  std::string_view short_image = parts[3];
  {
    std::vector<std::string_view> segs = rtk::str::rsplit(parts[3], '/');
    if (!segs.empty()) short_image = segs.front();
  }
  std::string port_suffix;
  if (with_ports) {
    std::string ports = compact_ports(parts.size() > 4 ? parts[4] : std::string_view());
    if (ports == "-") {
      port_suffix = std::string();
    } else {
      port_suffix = fmt::format(" [{}]", ports);
    }
  } else {
    port_suffix = std::string();
  }
  return fmt::format("  {} {} ({}) {}{}\n", id, name, short_image, status, port_suffix);
}

rtk::Result<int32_t> docker_images(uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::core::stream::CaptureResult base = RTK_TRY(
      rtk::core::stream::exec_capture(
          rtk::core::utils::resolved_command("docker").args({"images"}))
          .context("Failed to run docker images"));
  if (!base.success()) {
    rtk::io::eprint("{}", base.stderr);
    rtk::io::print("{}", base.stdout);
    timer.track("docker images", "rtk docker images", base.stdout, base.stdout);
    return base.exit_code;
  }
  std::string raw = base.stdout;

  std::optional<std::string> stdout_;
  {
    rtk::Result<rtk::core::stream::CaptureResult> r = rtk::core::stream::exec_capture(
        rtk::core::utils::resolved_command("docker").args(
            {"images", "--format", "{{.Repository}}:{{.Tag}}\t{{.Size}}"}));
    if (r.is_ok() && r.value().success()) {
      stdout_ = std::move(r).value().stdout;
    }
  }
  if (!stdout_) {
    rtk::io::print("{}", raw);
    timer.track("docker images", "rtk docker images", raw, raw);
    return 0;
  }

  std::vector<std::string_view> lines = rtk::str::lines(*stdout_);
  std::string rtk;

  double total_size_mb = 0.0;
  for (std::string_view line : lines) {
    std::vector<std::string_view> parts = rtk::str::split(line, '\t');
    if (parts.size() > 1) {
      std::string_view size_str = parts[1];
      if (rtk::str::contains(size_str, "GB")) {
        std::string cleaned = rtk::str::replace(size_str, "GB", "");
        std::optional<double> n = rtk::str::parse<double>(rtk::str::trim(cleaned));
        if (n) {
          total_size_mb += *n * 1024.0;
        }
      } else if (rtk::str::contains(size_str, "MB")) {
        std::string cleaned = rtk::str::replace(size_str, "MB", "");
        std::optional<double> n = rtk::str::parse<double>(rtk::str::trim(cleaned));
        if (n) {
          total_size_mb += *n;
        }
      }
    }
  }

  std::string total_display = total_size_mb > 1024.0
                                  ? fmt::format("{:.1f}GB", total_size_mb / 1024.0)
                                  : fmt::format("{:.0f}MB", total_size_mb);
  rtk += fmt::format("[docker] {} images ({})\n", lines.size(), total_display);

  // a full image list is an inventory query, like pip list.
  constexpr size_t MAX_IMAGES = rtk::core::truncate::CAP_INVENTORY;
  std::vector<std::string> image_lines;
  for (std::string_view line : lines) {
    std::vector<std::string_view> parts = rtk::str::split(line, '\t');
    std::string_view image = parts.empty() ? std::string_view() : parts[0];
    std::string_view size = parts.size() > 1 ? parts[1] : std::string_view();
    image_lines.push_back(fmt::format("  {} [{}]\n", image, size));
  }

  std::string full_rtk = rtk;
  for (const auto& l : image_lines) {
    full_rtk += l;
  }

  for (size_t i = 0; i < image_lines.size() && i < MAX_IMAGES; ++i) {
    rtk += image_lines[i];
  }
  if (image_lines.size() > MAX_IMAGES) {
    rtk += fmt::format("  … +{} more\n", image_lines.size() - MAX_IMAGES);
    std::optional<std::string> hint =
        rtk::core::tee::force_tee_tail_hint(full_rtk, "docker-images", MAX_IMAGES + 2);
    if (hint) {
      rtk += fmt::format("{}\n", *hint);
    }
  }

  std::string_view shown = rtk::core::guard::never_worse(raw, rtk);
  rtk::io::print("{}", shown);
  timer.track("docker images", "rtk docker images", raw, shown);
  return 0;
}

rtk::Result<int32_t> docker_logs(const std::vector<std::string>& args, uint8_t verbose) {
  std::string_view container = args.empty() ? std::string_view() : std::string_view(args[0]);
  if (container.empty()) {
    rtk::io::println("Usage: rtk docker logs <container>");
    return 0;
  }

  const std::vector<std::string_view> argv = {"logs", "--tail", "100", container};
  rtk::Command cmd = rtk::core::utils::resolved_command("docker");
  cmd.args(argv);

  std::string label = rtk::core::shell::display_args(argv);
  return rtk::core::runner::run_filtered(
      std::move(cmd), "docker", label,
      [container](std::string_view raw) -> std::string {
        return fmt::format("[docker] Logs for {}:\n{}", container,
                           rtk::cmds::system::log_cmd::run_stdin_str(raw));
      },
      rtk::core::runner::RunOptions().early_exit_on_failure());
}

std::string format_kubectl_pods(const rtk::json::Value& json) {
  const rtk::json::Value* items = rtk::json::get(json, "items");
  const rtk::json::Value::array_t* pods = items ? rtk::json::as_array(*items) : nullptr;
  if (!pods || pods->empty()) {
    return "No pods found\n";
  }
  int64_t running = 0, pending = 0, failed = 0, restarts_total = 0;
  std::vector<std::string> issues;

  for (const auto& pod : *pods) {
    std::string_view ns = "-";
    {
      const rtk::json::Value* md = rtk::json::get(pod, "metadata");
      const rtk::json::Value* v = md ? rtk::json::get(*md, "namespace") : nullptr;
      if (v) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*v)) ns = *s;
      }
    }
    std::string_view name = "-";
    {
      const rtk::json::Value* md = rtk::json::get(pod, "metadata");
      const rtk::json::Value* v = md ? rtk::json::get(*md, "name") : nullptr;
      if (v) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*v)) name = *s;
      }
    }
    std::string_view phase = "Unknown";
    {
      const rtk::json::Value* st = rtk::json::get(pod, "status");
      const rtk::json::Value* v = st ? rtk::json::get(*st, "phase") : nullptr;
      if (v) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*v)) phase = *s;
      }
    }

    const rtk::json::Value* st = rtk::json::get(pod, "status");
    const rtk::json::Value* cs = st ? rtk::json::get(*st, "containerStatuses") : nullptr;
    const rtk::json::Value::array_t* containers = cs ? rtk::json::as_array(*cs) : nullptr;
    if (containers) {
      for (const auto& c : *containers) {
        const rtk::json::Value* rc = rtk::json::get(c, "restartCount");
        if (rc) {
          if (std::optional<int64_t> n = rtk::json::as_i64(*rc)) restarts_total += *n;
        }
      }
    }

    if (phase == "Running") {
      running += 1;
    } else if (phase == "Pending") {
      pending += 1;
      issues.push_back(fmt::format("{}/{} Pending", ns, name));
    } else if (phase == "Failed" || phase == "Error") {
      failed += 1;
      issues.push_back(fmt::format("{}/{} {}", ns, name, phase));
    } else {
      if (containers) {
        for (const auto& c : *containers) {
          const rtk::json::Value* state = rtk::json::get(c, "state");
          const rtk::json::Value* waiting = state ? rtk::json::get(*state, "waiting") : nullptr;
          const rtk::json::Value* reason =
              waiting ? rtk::json::get(*waiting, "reason") : nullptr;
          if (reason) {
            std::optional<std::string_view> w = rtk::json::as_str(*reason);
            if (w && (rtk::str::contains(*w, "CrashLoop") || rtk::str::contains(*w, "Error"))) {
              failed += 1;
              issues.push_back(fmt::format("{}/{} {}", ns, name, *w));
            }
          }
        }
      }
    }
  }

  std::vector<std::string> parts;
  if (running > 0) {
    parts.push_back(fmt::format("{}", running));
  }
  if (pending > 0) {
    parts.push_back(fmt::format("{} pending", pending));
  }
  if (failed > 0) {
    parts.push_back(fmt::format("{} [x]", failed));
  }
  if (restarts_total > 0) {
    parts.push_back(fmt::format("{} restarts", restarts_total));
  }

  std::string out = fmt::format("{} pods: {}\n", pods->size(), rtk::str::join(parts, ", "));
  if (!issues.empty()) {
    constexpr size_t MAX_PODS_ISSUES = rtk::core::truncate::CAP_WARNINGS;
    out += "[warn] Issues:\n";
    for (size_t i = 0; i < issues.size() && i < MAX_PODS_ISSUES; ++i) {
      out += fmt::format("  {}\n", issues[i]);
    }
    if (issues.size() > MAX_PODS_ISSUES) {
      out += fmt::format("  … +{} more", issues.size() - MAX_PODS_ISSUES);
      std::string all_issues = rtk::str::join(issues, "\n");
      std::optional<std::string> hint =
          rtk::core::tee::force_tee_tail_hint(all_issues, "kubectl-pods", MAX_PODS_ISSUES + 1);
      if (hint) {
        out += fmt::format(" {}", *hint);
      }
    }
  }
  return out;
}

std::string format_kubectl_services(const rtk::json::Value& json) {
  const rtk::json::Value* items = rtk::json::get(json, "items");
  const rtk::json::Value::array_t* services = items ? rtk::json::as_array(*items) : nullptr;
  if (!services || services->empty()) {
    return "No services found\n";
  }
  std::string out = fmt::format("{} services:\n", services->size());

  std::vector<std::string> all_lines;
  for (const auto& svc : *services) {
    std::string_view ns = "-";
    {
      const rtk::json::Value* md = rtk::json::get(svc, "metadata");
      const rtk::json::Value* v = md ? rtk::json::get(*md, "namespace") : nullptr;
      if (v) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*v)) ns = *s;
      }
    }
    std::string_view name = "-";
    {
      const rtk::json::Value* md = rtk::json::get(svc, "metadata");
      const rtk::json::Value* v = md ? rtk::json::get(*md, "name") : nullptr;
      if (v) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*v)) name = *s;
      }
    }
    std::string_view svc_type = "-";
    {
      const rtk::json::Value* spec = rtk::json::get(svc, "spec");
      const rtk::json::Value* v = spec ? rtk::json::get(*spec, "type") : nullptr;
      if (v) {
        if (std::optional<std::string_view> s = rtk::json::as_str(*v)) svc_type = *s;
      }
    }
    std::vector<std::string> ports;
    {
      const rtk::json::Value* spec = rtk::json::get(svc, "spec");
      const rtk::json::Value* v = spec ? rtk::json::get(*spec, "ports") : nullptr;
      const rtk::json::Value::array_t* arr = v ? rtk::json::as_array(*v) : nullptr;
      if (arr) {
        for (const auto& p : *arr) {
          int64_t port = 0;
          {
            const rtk::json::Value* pv = rtk::json::get(p, "port");
            if (pv) {
              if (std::optional<int64_t> n = rtk::json::as_i64(*pv)) port = *n;
            }
          }
          int64_t target = port;
          {
            const rtk::json::Value* tv = rtk::json::get(p, "targetPort");
            if (tv) {
              if (std::optional<int64_t> n = rtk::json::as_i64(*tv)) {
                target = *n;
              } else if (std::optional<std::string_view> s = rtk::json::as_str(*tv)) {
                if (std::optional<int64_t> parsed = rtk::str::parse<int64_t>(*s)) target = *parsed;
              }
            }
          }
          if (port == target) {
            ports.push_back(fmt::format("{}", port));
          } else {
            ports.push_back(fmt::format("{}→{}", port, target));
          }
        }
      }
    }
    all_lines.push_back(fmt::format("  {}/{} {} [{}]", ns, name, svc_type,
                                    rtk::str::join(ports, ",")));
  }

  constexpr size_t MAX_KUBECTL_SERVICES = rtk::core::truncate::CAP_LIST;
  for (size_t i = 0; i < all_lines.size() && i < MAX_KUBECTL_SERVICES; ++i) {
    out += fmt::format("{}\n", all_lines[i]);
  }
  if (all_lines.size() > MAX_KUBECTL_SERVICES) {
    out += fmt::format("  … +{} more", all_lines.size() - MAX_KUBECTL_SERVICES);
    std::string all_text = rtk::str::join(all_lines, "\n");
    std::optional<std::string> hint = rtk::core::tee::force_tee_tail_hint(
        all_text, "kubectl-services", MAX_KUBECTL_SERVICES + 1);
    if (hint) {
      out += fmt::format(" {}", *hint);
    }
    out += '\n';
  }
  return out;
}

std::string compact_ports(std::string_view ports) {
  if (ports.empty()) {
    return "-";
  }

  // Extract just the port numbers
  std::vector<std::string_view> port_nums;
  for (std::string_view p : rtk::str::split(ports, ',')) {
    // `p.split("->").next().and_then(|s| s.split(':').next_back())`: the piece before the
    // first "->" (or the whole piece), then its last ':'-separated segment. Neither split can
    // be empty, so `filter_map` drops nothing.
    std::string_view before_arrow = p;
    if (std::optional<std::pair<std::string_view, std::string_view>> once =
            rtk::str::split_once(p, "->")) {
      before_arrow = once->first;
    }
    std::vector<std::string_view> segs = rtk::str::rsplit(before_arrow, ':');
    port_nums.push_back(segs.front());
  }

  if (port_nums.size() <= 3) {
    return rtk::str::join(port_nums, ", ");
  } else {
    std::vector<std::string_view> head(port_nums.begin(), port_nums.begin() + 2);
    return fmt::format("{}, … +{}", rtk::str::join(head, ", "), port_nums.size() - 2);
  }
}

}  // namespace detail

rtk::Result<int32_t> k8s_pods(std::string_view tool, const std::vector<std::string>& args,
                              uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command(tool);
  cmd.args({"get", "pods", "-o", "json"});
  for (const auto& arg : args) {
    cmd.arg(arg);
  }
  return detail::run_k8s_json(std::move(cmd), tool, "get pods", detail::format_kubectl_pods);
}

rtk::Result<int32_t> k8s_services(std::string_view tool, const std::vector<std::string>& args,
                                  uint8_t verbose) {
  rtk::Command cmd = rtk::core::utils::resolved_command(tool);
  cmd.args({"get", "services", "-o", "json"});
  for (const auto& arg : args) {
    cmd.arg(arg);
  }
  return detail::run_k8s_json(std::move(cmd), tool, "get services",
                              detail::format_kubectl_services);
}

rtk::Result<int32_t> k8s_logs(std::string_view tool, const std::vector<std::string>& args,
                              uint8_t verbose) {
  std::string_view pod = args.empty() ? std::string_view() : std::string_view(args[0]);
  if (pod.empty()) {
    rtk::io::println("Usage: rtk {} logs <pod>", tool);
    return 0;
  }

  std::vector<std::string_view> argv = {"logs", "--tail", "100"};
  for (const auto& a : args) argv.push_back(a);
  rtk::Command cmd = rtk::core::utils::resolved_command(tool);
  cmd.args(argv);

  std::string label = rtk::core::shell::display_args(argv);
  return rtk::core::runner::run_filtered(
      std::move(cmd), tool, label,
      [pod](std::string_view stdout_) -> std::string {
        return fmt::format("Logs for {}:\n{}", pod,
                           rtk::cmds::system::log_cmd::run_stdin_str(stdout_));
      },
      rtk::core::runner::RunOptions::stdout_only().early_exit_on_failure());
}

/// Format `docker compose ps --format` output into compact form.
/// Expects tab-separated lines: Name\tImage\tStatus\tPorts
/// (no header row — `--format` output is headerless)
std::string format_compose_ps(std::string_view raw) {
  constexpr size_t MAX_COMPOSE_SERVICES = rtk::core::truncate::CAP_LIST;
  std::vector<std::string_view> lines;
  for (std::string_view l : rtk::str::lines(raw)) {
    if (!rtk::str::trim(l).empty()) lines.push_back(l);
  }

  if (lines.empty()) {
    return "[compose] 0 services";
  }

  std::string result = fmt::format("[compose] {} services:\n", lines.size());

  // Pre-build all formatted lines so the tee file matches what the agent sees.
  std::vector<std::string> all_formatted;
  for (std::string_view line : lines) {
    std::vector<std::string_view> parts = rtk::str::split(line, '\t');
    if (parts.size() < 4) {
      continue;
    }
    std::string_view name = parts[0];
    std::string_view image = parts[1];
    std::string_view status = parts[2];
    std::string_view ports = parts[3];
    std::string_view short_image = image;
    {
      std::vector<std::string_view> segs = rtk::str::rsplit(image, '/');
      if (!segs.empty()) short_image = segs.front();
    }
    std::string port_str;
    if (rtk::str::trim(ports).empty()) {
      port_str = std::string();
    } else {
      std::string compact = compact_ports(rtk::str::trim(ports));
      if (compact == "-") {
        port_str = std::string();
      } else {
        port_str = fmt::format(" [{}]", compact);
      }
    }
    all_formatted.push_back(fmt::format("  {} ({}) {}{}", name, short_image, status, port_str));
  }

  for (size_t i = 0; i < all_formatted.size() && i < MAX_COMPOSE_SERVICES; ++i) {
    result += all_formatted[i];
    result += '\n';
  }
  if (all_formatted.size() > MAX_COMPOSE_SERVICES) {
    result += fmt::format("  … +{} more\n", all_formatted.size() - MAX_COMPOSE_SERVICES);
    std::string all_text = rtk::str::join(all_formatted, "\n");
    std::optional<std::string> hint =
        rtk::core::tee::force_tee_tail_hint(all_text, "compose-ps", MAX_COMPOSE_SERVICES + 1);
    if (hint) {
      result += fmt::format("  {}\n", *hint);
    }
  }

  return std::string(rtk::str::trim_end(result));
}

/// Format `docker compose logs` output into compact form
std::string format_compose_logs(std::string_view raw) {
  if (rtk::str::trim(raw).empty()) {
    return "[compose] No logs";
  }

  // docker compose logs prefixes each line with "service-N  | "
  // Use the existing log deduplication engine
  std::string analyzed = rtk::cmds::system::log_cmd::run_stdin_str(raw);
  return fmt::format("[compose] Logs:\n{}", analyzed);
}

/// Format `docker compose build` output into compact summary
std::string format_compose_build(std::string_view raw) {
  if (rtk::str::trim(raw).empty()) {
    return "[compose] Build: no output";
  }

  std::string result;

  // Extract the summary line: "[+] Building 12.3s (8/8) FINISHED"
  for (std::string_view line : rtk::str::lines(raw)) {
    if (rtk::str::contains(line, "Building") && rtk::str::contains(line, "FINISHED")) {
      result += fmt::format("[compose] {}\n", rtk::str::trim(line));
      break;
    }
  }

  if (result.empty()) {
    // No FINISHED line found — might still be building or errored
    std::optional<std::string_view> line;
    for (std::string_view l : rtk::str::lines(raw)) {
      if (rtk::str::contains(l, "Building")) {
        line = l;
        break;
      }
    }
    if (line) {
      result += fmt::format("[compose] {}\n", rtk::str::trim(*line));
    } else {
      result += "[compose] Build:\n";
    }
  }

  // Collect unique service names from build steps like "[web 1/4]"
  std::vector<std::string> services;
  // find('[') returns byte offset — use byte slicing throughout
  // '[' and ']' are single-byte ASCII, so byte arithmetic is safe
  for (std::string_view line : rtk::str::lines(raw)) {
    std::optional<size_t> start = rtk::str::find(line, '[');
    if (!start) continue;
    std::optional<size_t> end = rtk::str::find(line.substr(*start + 1), ']');
    if (!end) continue;
    std::string_view bracket = line.substr(*start + 1, *end);
    std::vector<std::string_view> words = rtk::str::split_whitespace(bracket);
    std::string_view svc = words.empty() ? std::string_view() : words.front();
    if (!svc.empty() && svc != "+" &&
        std::find(services.begin(), services.end(), std::string(svc)) == services.end()) {
      services.push_back(std::string(svc));
    }
  }

  if (!services.empty()) {
    result += fmt::format("  Services: {}\n", rtk::str::join(services, ", "));
  }

  // Count build steps (lines starting with " => ")
  size_t step_count = 0;
  for (std::string_view l : rtk::str::lines(raw)) {
    if (rtk::str::starts_with(rtk::str::trim_start(l), "=> ")) ++step_count;
  }
  if (step_count > 0) {
    result += fmt::format("  Steps: {}", step_count);
  }

  return std::string(rtk::str::trim_end(result));
}

rtk::Result<int32_t> run_docker_passthrough(const std::vector<std::string>& args,
                                            uint8_t verbose) {
  return rtk::core::runner::run_passthrough("docker", args, verbose);
}

/// Run `docker compose ps` (or `docker compose ps -a`) with compact output
rtk::Result<int32_t> run_compose_ps(bool all, uint8_t verbose) {
  rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  std::vector<std::string> raw_args = {"compose", "ps"};
  if (all) {
    raw_args.push_back("-a");
  }
  rtk::core::stream::CaptureResult raw_result = RTK_TRY(
      rtk::core::stream::exec_capture(rtk::core::utils::resolved_command("docker").args(raw_args))
          .context("Failed to run docker compose ps"));

  if (!raw_result.success()) {
    rtk::io::eprintln("{}", raw_result.stderr);
    return raw_result.exit_code;
  }
  std::string raw = raw_result.stdout;

  std::vector<std::string> format_args = {"compose", "ps"};
  if (all) {
    format_args.push_back("-a");
  }
  format_args.push_back("--format");
  format_args.push_back("{{.Name}}\t{{.Image}}\t{{.Status}}\t{{.Ports}}");
  rtk::core::stream::CaptureResult result = RTK_TRY(
      rtk::core::stream::exec_capture(
          rtk::core::utils::resolved_command("docker").args(format_args))
          .context("Failed to run docker compose ps --format"));

  if (!result.success()) {
    rtk::io::eprintln("{}", result.stderr);
    return result.exit_code;
  }
  std::string structured = result.stdout;

  if (verbose > 0) {
    rtk::io::eprintln("raw docker compose ps:\n{}", raw);
  }

  std::string rtk = format_compose_ps(structured);
  std::string_view shown = rtk::core::guard::never_worse(raw, rtk);
  rtk::io::println("{}", shown);
  const char* label = all ? "docker compose ps -a" : "docker compose ps";
  const char* rtk_label = all ? "rtk docker compose ps -a" : "rtk docker compose ps";
  timer.track(label, rtk_label, raw, shown);
  return 0;
}

rtk::Result<int32_t> run_compose_logs(std::optional<std::string_view> service, uint32_t tail,
                                      uint8_t verbose) {
  std::string tail_str = fmt::format("{}", tail);
  std::vector<std::string_view> argv = {"compose", "logs", "--tail", tail_str};
  if (service) argv.push_back(*service);
  rtk::Command cmd = rtk::core::utils::resolved_command("docker");
  cmd.args(argv);

  return rtk::core::runner::run_filtered(
      std::move(cmd), "docker", rtk::core::shell::display_args(argv),
      [verbose](std::string_view raw) -> std::string {
        if (verbose > 0) {
          rtk::io::eprintln("raw docker compose logs:\n{}", raw);
        }
        return format_compose_logs(raw);
      },
      rtk::core::runner::RunOptions().early_exit_on_failure());
}

rtk::Result<int32_t> run_compose_build(std::optional<std::string_view> service, uint8_t verbose) {
  std::vector<std::string_view> argv = {"compose", "build"};
  if (service) argv.push_back(*service);
  rtk::Command cmd = rtk::core::utils::resolved_command("docker");
  cmd.args(argv);

  return rtk::core::runner::run_filtered(
      std::move(cmd), "docker", rtk::core::shell::display_args(argv),
      [verbose](std::string_view raw) -> std::string {
        if (verbose > 0) {
          rtk::io::eprintln("raw docker compose build:\n{}", raw);
        }
        return format_compose_build(raw);
      },
      rtk::core::runner::RunOptions().early_exit_on_failure());
}

rtk::Result<int32_t> run_compose_passthrough(const std::vector<std::string>& args,
                                             uint8_t verbose) {
  std::vector<std::string> combined = {"compose"};
  combined.insert(combined.end(), args.begin(), args.end());
  return rtk::core::runner::run_passthrough("docker", combined, verbose);
}

rtk::Result<int32_t> run_kubectl_get(const std::vector<std::string>& args, uint8_t verbose) {
  return detail::run_k8s_get("kubectl", args, verbose);
}

namespace detail {

rtk::Result<int32_t> run_k8s_get(std::string_view tool, const std::vector<std::string>& args,
                                 uint8_t verbose) {
  std::optional<GetTarget> target = k8s_get_target(args);
  if (target) {
    if (target->resource == "pods") {
      return k8s_pods(tool, target->rest, verbose);
    }
    if (target->resource == "services") {
      return k8s_services(tool, target->rest, verbose);
    }
  }
  std::vector<std::string> passthrough_args = {"get"};
  passthrough_args.insert(passthrough_args.end(), args.begin(), args.end());
  return rtk::core::runner::run_passthrough(tool, passthrough_args, verbose);
}

std::optional<GetTarget> k8s_get_target(const std::vector<std::string>& args) {
  if (args.empty()) return std::nullopt;
  std::string_view resource = args[0];
  // `&args[1..]`: a slice of the same vector cannot be a `const std::vector<std::string>*`,
  // so the tail is owned by the result. Nothing observable differs — Rust's slice is only
  // read — and the copies are the strings the caller already holds.
  std::vector<std::string> rest(args.begin() + 1, args.end());

  if (k8s_get_requests_raw_output(rest)) {
    return std::nullopt;
  }

  if (resource == "po" || resource == "pod" || resource == "pods") {
    return GetTarget{"pods", std::move(rest)};
  }
  if (resource == "svc" || resource == "service" || resource == "services") {
    return GetTarget{"services", std::move(rest)};
  }
  return std::nullopt;
}

bool k8s_get_requests_raw_output(const std::vector<std::string>& args) {
  for (const auto& arg : args) {
    if (arg == "-o" || arg == "--output" || arg == "-w" || arg == "--watch" ||
        arg == "--show-labels" || arg == "--show-kind") {
      return true;
    }
    if (rtk::str::starts_with(arg, "-o") || rtk::str::starts_with(arg, "--output=")) {
      return true;
    }
  }
  return false;
}

}  // namespace detail

rtk::Result<int32_t> run_kubectl_passthrough(const std::vector<std::string>& args,
                                             uint8_t verbose) {
  return rtk::core::runner::run_passthrough("kubectl", args, verbose);
}

rtk::Result<int32_t> run_oc_get(const std::vector<std::string>& args, uint8_t verbose) {
  return detail::run_k8s_get("oc", args, verbose);
}

rtk::Result<int32_t> run_oc_passthrough(const std::vector<std::string>& args, uint8_t verbose) {
  return rtk::core::runner::run_passthrough("oc", args, verbose);
}

}  // namespace rtk::cmds::cloud::container
