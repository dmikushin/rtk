//! Filters Docker and kubectl output into compact summaries.
#pragma once

#include "compat/json.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::cloud::container {

// `#[derive(Debug, Clone, Copy)]`
enum class ContainerCmd {
  DockerPs,
  DockerPsAll,
  DockerImages,
  DockerLogs,
  KubectlPods,
  KubectlServices,
  KubectlLogs,
};

rtk::Result<int32_t> run(ContainerCmd cmd, const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> k8s_pods(std::string_view tool, const std::vector<std::string>& args,
                             uint8_t verbose);

rtk::Result<int32_t> k8s_services(std::string_view tool, const std::vector<std::string>& args,
                                 uint8_t verbose);

rtk::Result<int32_t> k8s_logs(std::string_view tool, const std::vector<std::string>& args,
                             uint8_t verbose);

/// Format `docker compose ps --format` output into compact form.
/// Expects tab-separated lines: Name\tImage\tStatus\tPorts
/// (no header row — `--format` output is headerless)
std::string format_compose_ps(std::string_view raw);

/// Format `docker compose logs` output into compact form
std::string format_compose_logs(std::string_view raw);

/// Format `docker compose build` output into compact summary
std::string format_compose_build(std::string_view raw);

rtk::Result<int32_t> run_docker_passthrough(const std::vector<std::string>& args, uint8_t verbose);

/// Run `docker compose ps` (or `docker compose ps -a`) with compact output
rtk::Result<int32_t> run_compose_ps(bool all, uint8_t verbose);

rtk::Result<int32_t> run_compose_logs(std::optional<std::string_view> service, uint32_t tail,
                                      uint8_t verbose);

rtk::Result<int32_t> run_compose_build(std::optional<std::string_view> service, uint8_t verbose);

rtk::Result<int32_t> run_compose_passthrough(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_kubectl_get(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_kubectl_passthrough(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_oc_get(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_oc_passthrough(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
rtk::Result<int32_t> run_k8s_json(rtk::Command cmd, std::string_view tool, std::string_view label,
                                 const std::function<std::string(const rtk::json::Value&)>& filter_fn);

// test-visible: private in Rust
rtk::Result<int32_t> docker_ps(uint8_t verbose);

// test-visible: private in Rust
rtk::Result<int32_t> docker_ps_all(uint8_t verbose);

// test-visible: private in Rust
std::optional<std::string> format_container_line(std::string_view line, bool with_ports);

// test-visible: private in Rust
std::optional<std::string> format_container_line_from_parts(
    const std::vector<std::string_view>& parts, bool with_ports);

// test-visible: private in Rust
rtk::Result<int32_t> docker_images(uint8_t verbose);

// test-visible: private in Rust
rtk::Result<int32_t> docker_logs(const std::vector<std::string>& args, uint8_t verbose);

// test-visible: private in Rust
std::string format_kubectl_pods(const rtk::json::Value& json);

// test-visible: private in Rust
std::string format_kubectl_services(const rtk::json::Value& json);

// test-visible: private in Rust
std::string compact_ports(std::string_view ports);

// test-visible: private in Rust
rtk::Result<int32_t> run_k8s_get(std::string_view tool, const std::vector<std::string>& args,
                                uint8_t verbose);

/// `Option<(&'static str, &[String])>`: the resource name and the rest of argv.
///
/// Rust's `&[String]` borrows the caller's slice; a C++ `const std::vector<std::string>*`
/// could not name a tail range, so the tail is owned here.
struct GetTarget {
  std::string_view resource;
  std::vector<std::string> rest;
};

// test-visible: private in Rust
std::optional<GetTarget> k8s_get_target(const std::vector<std::string>& args);

// test-visible: private in Rust
bool k8s_get_requests_raw_output(const std::vector<std::string>& args);

}  // namespace detail

}  // namespace rtk::cmds::cloud::container
