// Tests for cpp/src/cmds/cloud/container.cpp, ported from `#[cfg(test)] mod tests`
// in src/cmds/cloud/container.rs.
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "cmds/cloud/container.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"
#include "support/fixture.hpp"

namespace container = rtk::cmds::cloud::container;

// ── format_compose_ps ──────────────────────────────────

TEST(container, test_format_compose_ps_basic) {
  // Tab-separated --format output: Name\tImage\tStatus\tPorts
  const std::string raw =
      "web-1\tnginx:latest\tUp 2 hours\t0.0.0.0:80->80/tcp\n"
      "api-1\tnode:20\tUp 2 hours\t0.0.0.0:3000->3000/tcp\n"
      "db-1\tpostgres:16\tUp 2 hours\t0.0.0.0:5432->5432/tcp";
  std::string out = container::format_compose_ps(raw);
  EXPECT_TRUE(rtk::str::contains(out, "3")) << "should show container count";
  EXPECT_TRUE(rtk::str::contains(out, "web")) << "should show service name";
  EXPECT_TRUE(rtk::str::contains(out, "api")) << "should show service name";
  EXPECT_TRUE(rtk::str::contains(out, "db")) << "should show service name";
  EXPECT_TRUE(rtk::str::contains(out, "Up 2 hours")) << "should show status";
  EXPECT_LT(out.size(), raw.size()) << "output should be shorter than raw";
}

TEST(container, test_format_compose_ps_empty) {
  std::string out = container::format_compose_ps("");
  EXPECT_TRUE(rtk::str::contains(out, "0")) << "should show zero containers";
}

TEST(container, test_format_compose_ps_whitespace_only) {
  std::string out = container::format_compose_ps("   \n  \n");
  EXPECT_TRUE(rtk::str::contains(out, "0")) << "should show zero containers";
}

TEST(container, test_format_compose_ps_exited_service) {
  // Tab-separated --format output
  const std::string raw = "worker-1\tpython:3.12\tExited (1) 2 minutes ago\t";
  std::string out = container::format_compose_ps(raw);
  EXPECT_TRUE(rtk::str::contains(out, "worker")) << "should show service name";
  EXPECT_TRUE(rtk::str::contains(out, "Exited")) << "should show exited status";
}

TEST(container, test_format_compose_ps_no_ports) {
  const std::string raw = "redis-1\tredis:7\tUp 5 hours\t";
  std::string out = container::format_compose_ps(raw);
  EXPECT_TRUE(rtk::str::contains(out, "redis")) << "should show service name";
  // Should not show port info when no ports (but [compose] prefix is OK)
  std::vector<std::string_view> lines = rtk::str::lines(out);
  std::string_view redis_line;
  for (std::string_view l : lines) {
    if (rtk::str::contains(l, "redis")) {
      redis_line = l;
      break;
    }
  }
  ASSERT_TRUE(!redis_line.empty());
  EXPECT_TRUE(!rtk::str::contains(redis_line, "] ["))
      << "should not show port brackets when empty";
}

TEST(container, test_format_compose_ps_long_image_path) {
  const std::string raw = "app-1\tghcr.io/myorg/myapp:latest\tUp 1 hour\t0.0.0.0:8080->8080/tcp";
  std::string out = container::format_compose_ps(raw);
  EXPECT_TRUE(rtk::str::contains(out, "myapp:latest")) << "should shorten image to last segment";
  EXPECT_TRUE(!rtk::str::contains(out, "ghcr.io")) << "should not show full registry path";
}

// ── format_compose_logs ────────────────────────────────

TEST(container, test_format_compose_logs_basic) {
  const std::string raw =
      "web-1  | 192.168.1.1 - GET / 200\n"
      "web-1  | 192.168.1.1 - GET /favicon.ico 404\n"
      "api-1  | Server listening on port 3000\n"
      "api-1  | Connected to database";
  std::string out = container::format_compose_logs(raw);
  EXPECT_TRUE(rtk::str::contains(out, "Logs")) << "should have compose logs header";
}

TEST(container, test_format_compose_logs_empty) {
  std::string out = container::format_compose_logs("");
  EXPECT_TRUE(rtk::str::contains(out, "No logs")) << "should indicate no logs";
}

// ── format_compose_build ───────────────────────────────

TEST(container, test_format_compose_build_basic) {
  const std::string raw =
      "[+] Building 12.3s (8/8) FINISHED\n"
      " => [web internal] load build definition from Dockerfile           0.0s\n"
      " => [web internal] load metadata for docker.io/library/node:20     1.2s\n"
      " => [web 1/4] FROM docker.io/library/node:20@sha256:abc123         0.0s\n"
      " => [web 2/4] WORKDIR /app                                         0.1s\n"
      " => [web 3/4] COPY package*.json ./                                0.1s\n"
      " => [web 4/4] RUN npm install                                      8.5s\n"
      " => [web] exporting to image                                       2.3s\n"
      " => => naming to docker.io/library/myapp-web                       0.0s";
  std::string out = container::format_compose_build(raw);
  EXPECT_TRUE(rtk::str::contains(out, "12.3s")) << "should show total build time";
  EXPECT_TRUE(rtk::str::contains(out, "web")) << "should show service name";
  EXPECT_LT(out.size(), raw.size()) << "should be shorter than raw";
}

TEST(container, test_format_compose_build_empty) {
  std::string out = container::format_compose_build("");
  EXPECT_TRUE(!out.empty()) << "should produce output even for empty input";
}

// ── compact_ports (existing, previously untested) ──────

TEST(container, test_compact_ports_empty) {
  EXPECT_EQ(container::detail::compact_ports(""), "-");
}

TEST(container, test_compact_ports_single) {
  std::string result = container::detail::compact_ports("0.0.0.0:8080->80/tcp");
  EXPECT_TRUE(rtk::str::contains(result, "8080"));
}

TEST(container, test_compact_ports_many) {
  std::string result = container::detail::compact_ports(
      "0.0.0.0:80->80/tcp, 0.0.0.0:443->443/tcp, 0.0.0.0:8080->8080/tcp, 0.0.0.0:9090->9090/tcp");
  EXPECT_TRUE(rtk::str::contains(result, "…")) << "should truncate for >3 ports";
}

TEST(container, test_k8s_get_target_pods_aliases) {
  for (const char* resource : {"po", "pod", "pods"}) {
    const std::vector<std::string> args = {resource, "-n", "default"};
    std::optional<container::detail::GetTarget> target =
        container::detail::k8s_get_target(args);
    ASSERT_TRUE(target.has_value()) << "failed for " << resource;
    EXPECT_EQ(target->resource, "pods") << "failed for " << resource;
    // `Some(("pods", &args[1..]))`
    const std::vector<std::string> expected(args.begin() + 1, args.end());
    EXPECT_EQ(target->rest, expected) << "failed for " << resource;
  }
}

TEST(container, test_k8s_get_target_services_aliases) {
  for (const char* resource : {"svc", "service", "services"}) {
    const std::vector<std::string> args = {resource, "-A"};
    std::optional<container::detail::GetTarget> target =
        container::detail::k8s_get_target(args);
    ASSERT_TRUE(target.has_value()) << "failed for " << resource;
    EXPECT_EQ(target->resource, "services") << "failed for " << resource;
    const std::vector<std::string> expected(args.begin() + 1, args.end());
    EXPECT_EQ(target->rest, expected) << "failed for " << resource;
  }
}

TEST(container, test_k8s_get_target_unsupported_resource) {
  const std::vector<std::string> args = {"deployments"};
  EXPECT_FALSE(container::detail::k8s_get_target(args).has_value());
}

TEST(container, test_k8s_get_target_respects_output_flags) {
  for (const char* output_flag : {"-o", "-owide", "--output", "--output=json"}) {
    const std::vector<std::string> args = {"pods", output_flag, "wide"};
    EXPECT_FALSE(container::detail::k8s_get_target(args).has_value())
        << "should pass through " << output_flag;
  }
}

// ── oc support ────────────────────────────────────────

TEST(container, test_oc_pods_savings) {
  const std::string input_str = rtk::test::fixture("tests/fixtures/oc_pods.json");
  rtk::Result<rtk::json::Value> parsed = rtk::json::from_str(input_str);
  ASSERT_TRUE(parsed.is_ok()) << "fixture should parse";
  std::string output = container::detail::format_kubectl_pods(parsed.value());
  size_t input_tokens = rtk::str::split_whitespace(input_str).size();
  size_t output_tokens = rtk::str::split_whitespace(output).size();
  double savings =
      100.0 - (static_cast<double>(output_tokens) / static_cast<double>(input_tokens) * 100.0);
  EXPECT_GE(savings, 60.0) << fmt::format("Expected >=60% savings, got {:.1f}%", savings);
}
