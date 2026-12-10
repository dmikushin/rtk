// Port of the `#[cfg(test)] mod tests` block of src/cmds/jvm/mvn_cmd.rs.
//
// The Rust tests are written against `fn(&str) -> String` helper wrappers so the bulk of the
// suite keeps its original call shape; the same wrappers are reproduced here. `merges`/
// `sweep_input` and the const line arrays they sweep are reproduced verbatim.
#include "cmds/jvm/mvn_cmd.hpp"

#include "compat/result.hpp"
#include "compat/str.hpp"
#include "support/fixture.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <zlib.h>

#include <cstddef>
#include <functional>
#include <span>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::jvm::mvn_cmd {
namespace {

using detail::CLOSE;
using detail::FailuresSummaryCap;
using detail::FailingClassCap;
using detail::Lanes;
using detail::split_lane;

using rtk::core::arg_tokenizer::TokenKind;

// ── Helpers ─────────────────────────────────────────────────────────────────

size_t count_tokens(std::string_view s) { return rtk::str::split_whitespace(s).size(); }

/// `s(["a", "b"])`: Rust's `it.into_iter().map(Into::into).collect()` over a slice literal.
std::vector<std::string> s(std::initializer_list<std::string_view> it) {
  std::vector<std::string> out;
  for (std::string_view v : it) out.emplace_back(v);
  return out;
}

/// `goals(&args)` rendered for comparison: `vec!["test"]` has no C++ literal.
std::vector<std::string> goal_strings(const std::vector<std::string>& args) {
  std::vector<std::string> out;
  for (std::string_view g : detail::goals(args)) out.emplace_back(g);
  return out;
}

std::string gunzip(std::string_view bytes) {
  z_stream stream{};
  if (inflateInit2(&stream, 15 + 16) != Z_OK) {
    rtk::panic("inflateInit2");
  }
  std::string out;
  stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(bytes.data()));
  stream.avail_in = static_cast<uInt>(bytes.size());
  char buf[16384];
  for (;;) {
    stream.next_out = reinterpret_cast<Bytef*>(buf);
    stream.avail_out = sizeof(buf);
    const int code = inflate(&stream, Z_NO_FLUSH);
    out.append(buf, sizeof(buf) - stream.avail_out);
    if (code == Z_STREAM_END) {
      break;
    }
    if (code != Z_OK) {
      inflateEnd(&stream);
      rtk::panic("gunzip");
    }
  }
  inflateEnd(&stream);
  return out;
}

/// A fixture holding gzip bytes (`include_bytes!` of a `.gz`).
std::string fixture_bytes(std::string_view path_from_repo_root) {
  return rtk::test::fixture(path_from_repo_root);
}

// Thin `daemon`-fixed wrappers so the bulk of the test suite (written
// before the `daemon` gate — cold-preclear finding, upstream PR #3199,
// third review round) keeps its original `fn(&str) -> String` /
// `fn(&str, usize) -> String` call shape. `_plain` == real `mvn`
// (`daemon == false`, base parity by construction); `_daemon` == `mvnd`.
std::string filter_surefire_plain(std::string_view raw) { return filter_surefire(raw, false); }
std::string filter_surefire_daemon(std::string_view raw) { return filter_surefire(raw, true); }
std::string filter_compile_plain(std::string_view raw) { return filter_compile(raw, false); }
std::string filter_compile_daemon(std::string_view raw) { return filter_compile(raw, true); }
std::string filter_package_plain(std::string_view raw) { return filter_package(raw, false); }
std::string filter_package_daemon(std::string_view raw) { return filter_package(raw, true); }
std::string filter_surefire_with_cap_plain(std::string_view raw, size_t cap) {
  return detail::filter_surefire_with_cap(raw, cap, false);
}
std::string filter_surefire_with_cap_daemon(std::string_view raw, size_t cap) {
  return detail::filter_surefire_with_cap(raw, cap, true);
}
std::string filter_package_with_cap_plain(std::string_view raw, size_t cap) {
  return detail::filter_package_with_cap(raw, cap, false);
}
std::string filter_package_with_cap_daemon(std::string_view raw, size_t cap) {
  return detail::filter_package_with_cap(raw, cap, true);
}

/// `MvnRoute` printed the way Rust's `{:?}` prints it, for `EXPECT_EQ` messages.
std::string debug_route(const detail::MvnRoute& route) {
  switch (route.tag()) {
    case detail::MvnRoute::Tag::Raw:
      return "Raw";
    case detail::MvnRoute::Tag::Quiet:
      return "Quiet";
    case detail::MvnRoute::Tag::Filtered:
      break;
  }
  std::string_view phase;
  switch (route.phase()) {
    case MvnPhase::Test:
      phase = "Test";
      break;
    case MvnPhase::Compile:
      phase = "Compile";
      break;
    case MvnPhase::Package:
      phase = "Package";
      break;
    case MvnPhase::Passthrough:
      phase = "Passthrough";
      break;
  }
  return fmt::format("Filtered({})", phase);
}

// ── Grammar ─────────────────────────────────────────────────────────────────

TEST(MvnCmd, test_mvn_grammar_matches_its_table) {
  rtk::core::arg_tokenizer::TakesValueRow row;
  row.kind = TokenKind::Long;
  row.names = {
      "activate-profiles",
      "b",
      "builder",
      "color",
      "D",
      "define",
      "emp",
      "encrypt-master-password",
      "encrypt-password",
      "ep",
      "f",
      "file",
      "global-settings",
      "global-toolchains",
      "gs",
      "gt",
      "l",
      "log-file",
      "P",
      "pl",
      "projects",
      "resume-from",
      "rf",
      "s",
      "settings",
      "T",
      "t",
      "threads",
      "toolchains",
  };
  row.spec = std::optional<rtk::core::arg_tokenizer::ValueSpec>(
      rtk::core::arg_tokenizer::ValueSpec::value());
  const std::vector<rtk::core::arg_tokenizer::TakesValueRow> table = {row};
  rtk::core::arg_tokenizer::assert_takes_value_table(detail::MVN_GRAMMAR(), table);
}

// ── Daemon-mode lane guards ─────────────────────────────────────────────────

/// Cold-preclear finding (upstream PR #3199, fourth review round): the
/// `[INFO] Building ` keeper was a bare `starts_with`, so on a *tagged*
/// lane it kept any app log merely shaped like one.
TEST(MvnCmd, daemon_mode_building_keeper_drops_app_log_spam_on_tagged_lane) {
  std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] ----------------------< com.example.rtk:child-a >-----------------------\n"
      "[child-a] [INFO] Building child-a 1.0.0-SNAPSHOT                                    [1/1]\n"
      "[child-a] [INFO] Running com.example.rtk.APassTest\n"
      "[child-a] [INFO] Tests run: 1, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.01 s "
      "-- in com.example.rtk.APassTest\n";
  for (int n = 0; n < 50; ++n) {
    i += fmt::format("[child-a] [INFO] Building segment {} of the data pipeline\n", n);
  }
  i += "[INFO] BUILD SUCCESS\n";
  const std::string o = filter_surefire(i, true);
  EXPECT_FALSE(rtk::str::contains(o, "Building segment"))
      << fmt::format(
             "app-log spam shaped like a Building header is dropped on a tagged lane; got:\n{}",
             o);
  EXPECT_TRUE(rtk::str::contains(o, "< com.example.rtk:child-a >") &&
              rtk::str::contains(o, "BUILD SUCCESS"))
      << fmt::format("genuine module banner and footer survive; got:\n{}", o);
  EXPECT_TRUE(o.size() < 400)
      << fmt::format(
             "savings recover once the spam is dropped (input was {} bytes); got {} bytes:\n{}",
             i.size(), o.size(), o);
}

/// Real-fixture control for the same gate: mvnd's own genuine
/// `Building <name> <version> [n/m]` headers (the shape
/// [`BUILDING_MODULE_HEADER`] requires) must still survive on tagged
/// lanes — the gate narrows, it doesn't drop real content.
TEST(MvnCmd, daemon_mode_building_keeper_keeps_real_module_header) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_reactor_pass_raw.txt");
  const std::string o = filter_package(i, true);
  EXPECT_TRUE(rtk::str::contains(o, "Building child-a 1.0.0-SNAPSHOT") &&
              rtk::str::contains(o, "Building child-b 1.0.0-SNAPSHOT"))
      << fmt::format("genuine `[n/m]`-numbered module headers survive on tagged lanes; got:\n{}",
                     o);
}

/// KuSh's exact probe (resolving the round-5 RUNNING residual, upstream
/// PR #3199, fifth review round): 200 multi-word `[main] [INFO] Running
/// …` app-log lines inside an otherwise-green module.
TEST(MvnCmd, app_log_running_lines_dropped_in_green_daemon_run) {
  std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.APassTest\n"
      "[child-a] [INFO] Tests run: 1, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.01 s "
      "-- in com.example.rtk.APassTest\n";
  for (int n = 0; n < 200; ++n) {
    i += fmt::format("[main] [INFO] Running the widget pipeline for tenant acme {}\n", n);
  }
  i += "[INFO] BUILD SUCCESS\n";
  const std::string o = filter_surefire(i, true);
  EXPECT_FALSE(rtk::str::contains(o, "widget pipeline"))
      << fmt::format(
             "multi-word Running-shaped app log lines are dropped, not kept via a phantom lane; "
             "got:\n{}",
             o);
  EXPECT_TRUE(o.size() < 500)
      << fmt::format(
             "savings recover once the phantom lanes stop minting (input was {} bytes); got {} "
             "bytes:\n{}",
             i.size(), o.size(), o);
}

/// Same multi-word Running-shaped app-log line, but landing inside a
/// module's genuinely open (failing) block instead of a green run.
TEST(MvnCmd, app_log_running_line_rides_raw_owner_inside_failing_block) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.AFailTest\n"
      "[main] [INFO] Running the widget pipeline for tenant acme\n"
      "[child-a] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.05 s "
      "<<< FAILURE! -- in com.example.rtk.AFailTest\n"
      "[child-a] [ERROR] com.example.rtk.AFailTest.foo -- Time elapsed: 0.02 s <<< FAILURE!\n"
      "java.lang.AssertionError: boom\n"
      "\tat com.example.rtk.AFailTest.foo(AFailTest.java:10)\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, true);
  const std::optional<size_t> running = rtk::str::find(o, "Running com.example.rtk.AFailTest");
  ASSERT_TRUE(running.has_value()) << "Running kept";
  const std::optional<size_t> pipeline =
      rtk::str::find(o, "Running the widget pipeline for tenant acme");
  ASSERT_TRUE(pipeline.has_value()) << "app-log line kept, buffered inside the block";
  const std::optional<size_t> close =
      rtk::str::find(o, "<<< FAILURE! -- in com.example.rtk.AFailTest");
  ASSERT_TRUE(close.has_value()) << "close line kept";
  EXPECT_TRUE(*running < *pipeline && *pipeline < *close)
      << fmt::format(
             "app-log line stays at its own input position inside the block (Running, then the "
             "app log, then the close), not lost or moved to end-of-stream; got:\n{}",
             o);
}

/// A real Surefire class-start line still opens its module's lane, so the
/// narrowing above cannot cost a genuine reactor module its routing.
TEST(MvnCmd, real_running_line_still_mints_a_lane) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.AFailTest\n"
      "[child-a] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.02 s "
      "<<< FAILURE! -- in com.example.rtk.AFailTest\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, true);
  EXPECT_TRUE(rtk::str::contains(o, "Running com.example.rtk.AFailTest"))
      << fmt::format(
             "a genuine class-start line opens the lane and is kept with its failing block; "
             "got:\n{}",
             o);
}

/// An app log shaped like a module header is gated on how the line
/// *arrived* (tag-prefixed), not on which lane it was routed to.
TEST(MvnCmd, daemon_building_applog_dropped_with_no_block_open) {
  std::string i = "[INFO] Scanning for projects...\n[INFO] Building web 2.1.0 [1/1]\n";
  for (int n = 0; n < 10; ++n) {
    i += fmt::format("[pool-1] [INFO] Building segment {} of the data pipeline\n", n);
  }
  i += "[INFO] BUILD SUCCESS\n";
  const std::string o = filter_surefire(i, true);
  EXPECT_EQ(rtk::str::matches_count(o, "of the data pipeline"), 0u)
      << fmt::format(
             "tag-prefixed `Building` app logs never carry the reactor counter and are dropped "
             "even when no lane's block is open; got:\n{}",
             o);
  EXPECT_TRUE(rtk::str::contains(o, "[INFO] Building web 2.1.0 [1/1]"))
      << fmt::format("the real reactor-numbered module header survives; got:\n{}", o);
}

/// The failures budget is keyed to the plugin *family*, so version and
/// execution-id differences between modules — both per-module
/// configuration — stay inside one phase and share one budget.
TEST(MvnCmd, summary_cap_survives_per_module_plugin_coordinates) {
  const auto block = [](std::string_view tag, std::string_view banner, std::string_view p) {
    std::string out = fmt::format("[{}] [INFO] --- {} @ {} ---\n", tag, banner, tag);
    out += fmt::format("[{}] [ERROR] Failures: \n", tag);
    for (int n = 0; n < 3; ++n) {
      out += fmt::format("[{}] [ERROR]   {}{}:1{} boom {}{}\n", tag, p, n, n, p, n);
    }
    out += fmt::format("[{}] [ERROR] Tests run: 3, Failures: 3, Errors: 0, Skipped: 0\n", tag);
    return out;
  };
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"same coordinates", "surefire:3.5.5:test (default-test)"},
      {"different version", "surefire:3.2.2:test (default-test)"},
      {"different execution id", "surefire:3.5.5:test (unit-tests)"},
      {"legacy spelling", "maven-surefire-plugin:2.22.2:test (default-test)"},
  };
  for (const auto& entry : cases) {
    const std::string& label = entry.first;
    const std::string& b_banner = entry.second;
    const std::string i = fmt::format(
        "[INFO] Scanning for projects...\n{}{}[INFO] BUILD FAILURE\n",
        block("a", "surefire:3.5.5:test (default-test)", "A"), block("b", b_banner, "B"));
    const std::string o = detail::filter_package_with_cap(i, 2, true);
    EXPECT_EQ(rtk::str::matches_count(o, "boom "), 2u)
        << fmt::format("{}: one phase, one reactor-wide budget; got:\n{}", label, o);
  }
}

/// A genuine Surefire -> Failsafe transition is still a phase boundary and
/// still earns its own budget.
TEST(MvnCmd, summary_cap_resets_on_surefire_to_failsafe) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[a] [INFO] --- surefire:3.5.5:test (default-test) @ a ---\n"
      "[a] [ERROR] Failures: \n"
      "[a] [ERROR]   A0:10 boom A0\n"
      "[a] [ERROR]   A1:11 boom A1\n"
      "[a] [ERROR]   A2:12 boom A2\n"
      "[a] [ERROR] Tests run: 3, Failures: 3, Errors: 0, Skipped: 0\n"
      "[a] [INFO] --- failsafe:3.5.5:integration-test (default-integration-test) @ a ---\n"
      "[a] [ERROR] Failures: \n"
      "[a] [ERROR]   C0:20 boom C0\n"
      "[a] [ERROR]   C1:21 boom C1\n"
      "[a] [ERROR]   C2:22 boom C2\n"
      "[a] [ERROR] Tests run: 3, Failures: 3, Errors: 0, Skipped: 0\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = detail::filter_package_with_cap(i, 2, true);
  EXPECT_EQ(rtk::str::matches_count(o, "boom "), 4u)
      << fmt::format("unit and integration phases each get their own budget; got:\n{}", o);
}

/// Quiet mode classifies a module-prefixed reactor line exactly as it
/// classifies the same line unprefixed.
TEST(MvnCmd, quiet_mode_classifies_module_prefixed_lines) {
  const std::string plain =
      "[ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.1 s <<< "
      "FAILURE! -- in com.example.a.T\n"
      "[ERROR] com.example.a.T.x -- Time elapsed: 0.02 s <<< FAILURE!\n"
      "org.opentest4j.AssertionFailedError: boom\n"
      "\tat org.junit.jupiter.api.AssertionUtils.fail(AssertionUtils.java:38)\n"
      "\tat com.example.a.T.x(T.java:42)\n"
      "\n"
      "[ERROR] -> [Help 1]\n";
  std::vector<std::string> tagged_lines;
  for (std::string_view l : rtk::str::lines(plain)) {
    tagged_lines.push_back(fmt::format("[child-a] {}", l));
  }
  const std::string tagged = rtk::str::join(tagged_lines, "\n");
  const std::string o = filter_quiet(tagged, true);
  EXPECT_TRUE(rtk::str::contains(o, "com.example.a.T.x(T.java:42)"))
      << fmt::format("user-code frame kept; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "AssertionUtils.fail"))
      << fmt::format("framework frame dropped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "[Help 1]"))
      << fmt::format("boilerplate dropped; got:\n{}", o);
  // Strongest form of the claim: strip the prefix back off and the two
  // runs must agree line for line, not merely in line count.
  std::vector<std::string> unprefixed_lines;
  for (std::string_view l : rtk::str::lines(o)) {
    unprefixed_lines.push_back(
        std::string(rtk::str::trim_end(rtk::str::strip_prefix(l, "[child-a] ").value_or(l))));
  }
  const std::string unprefixed = rtk::str::join(unprefixed_lines, "\n");
  std::vector<std::string> expected_lines;
  // The views `lines` returns point into this string, so it outlives the loop.
  const std::string plain_out = filter_quiet(plain, false);
  for (std::string_view l : rtk::str::lines(plain_out)) {
    expected_lines.push_back(std::string(rtk::str::trim_end(l)));
  }
  const std::string expected = rtk::str::join(expected_lines, "\n");
  EXPECT_EQ(unprefixed, expected) << "prefixed and unprefixed runs keep the same lines";
}

/// Plain `mvn` never emits a module prefix, so the tag heuristic must not
/// run there.
TEST(MvnCmd, quiet_mode_keeps_thread_tagged_app_logs_for_plain_mvn) {
  const std::string i =
      "[ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.1 s <<< "
      "FAILURE! -- in com.example.T\n"
      "[ERROR] com.example.T.x -- Time elapsed: 0.02 s <<< FAILURE!\n"
      "java.lang.AssertionError: boom\n"
      "\tat com.example.T.x(T.java:42)\n"
      "\n"
      "[main] [ERROR] See https://docs.example.com/troubleshoot for details\n"
      "[main] [ERROR] Re-run Maven with the flag we documented\n"
      "[worker-1] [ERROR] For more information about the widget cache\n"
      "[ERROR] Failed to execute goal "
      "org.apache.maven.plugins:maven-surefire-plugin:3.5.5:test\n";
  const std::string o = filter_quiet(i, false);
  for (std::string_view want :
       {"See https://docs.example.com/troubleshoot", "Re-run Maven with the flag we documented",
        "For more information about the widget cache"}) {
    EXPECT_TRUE(rtk::str::contains(o, want))
        << fmt::format("application diagnostics survive plain `mvn -q`; missing \"{}\" in:\n{}",
                       want, o);
  }
}

/// Maven prints a plugin's banner before any of that plugin's output, so
/// a module's lane is always minted by its `--- surefire:… @ mod ---`
/// banner before the first `Running` line arrives.
TEST(MvnCmd, plugin_banner_mints_the_lane_before_any_running_line) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] --- surefire:3.5.5:test (default-test) @ child-a ---\n"
      "[child-a] [INFO] Running Regression Tests\n"
      "[child-a] [ERROR] Tests run: 3, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.4 s "
      "<<< FAILURE! -- in Regression Tests\n"
      "[child-a] [ERROR] com.example.T.x -- Time elapsed: 0.02 s <<< FAILURE!\n"
      "[child-a] java.lang.AssertionError: boom\n"
      "[child-a] \tat com.example.T.x(T.java:42)\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, true);
  for (std::string_view want :
       {"Running Regression Tests", "Tests run: 3, Failures: 1", "java.lang.AssertionError: boom",
        "T.java:42"}) {
    EXPECT_TRUE(rtk::str::contains(o, want))
        << fmt::format(
               "a banner-minted lane keeps its failing class whole, whatever shape the `Running` "
               "line takes; missing \"{}\" in:\n{}",
               want, o);
  }
}

// ── Fuller two-module probe ─────────────────────────────────────────────────

/// Cold-preclear finding #2 (upstream PR #3199, third review round),
/// KuSh's "fuller two-module probe": module banners, `Running`, genuine
/// failing closes (Surefire 3.x multi-failure shape — one class per
/// module, two failing methods each), per-module `Results:`/`Failures:`,
/// and interleaved `AGG` lines.
void assert_fuller_two_module_probe_engages_cap(
    const std::function<std::string(std::string_view, size_t)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-b] [INFO] ----------------------< com.example.rtk:child-b >-----------------------\n"
      "[child-b] [INFO] Building child-b 1.0.0-SNAPSHOT\n"
      "[child-a] [INFO] ----------------------< com.example.rtk:child-a >-----------------------\n"
      "[child-a] [INFO] Building child-a 1.0.0-SNAPSHOT\n"
      "[child-a] [INFO] Running com.example.rtk.AMultiFailTest\n"
      "[child-b] [INFO] Running com.example.rtk.BMultiFailTest\n"
      "[child-a] [ERROR] Tests run: 2, Failures: 2, Errors: 0, Skipped: 0, Time elapsed: 0.05 s "
      "<<< FAILURE! -- in com.example.rtk.AMultiFailTest\n"
      "[child-a] [ERROR] com.example.rtk.AMultiFailTest.first -- Time elapsed: 0.02 s <<< "
      "FAILURE!\n"
      "java.lang.AssertionError: a1 boom\n"
      "\tat com.example.rtk.AMultiFailTest.first(AMultiFailTest.java:10)\n"
      "[child-a] [INFO] \n"
      "[child-b] [ERROR] Tests run: 2, Failures: 2, Errors: 0, Skipped: 0, Time elapsed: 0.04 s "
      "<<< FAILURE! -- in com.example.rtk.BMultiFailTest\n"
      "[child-b] [ERROR] com.example.rtk.BMultiFailTest.first -- Time elapsed: 0.02 s <<< "
      "FAILURE!\n"
      "java.lang.AssertionError: b1 boom\n"
      "\tat com.example.rtk.BMultiFailTest.first(BMultiFailTest.java:10)\n"
      "[child-b] [INFO] \n"
      "[child-a] [ERROR] com.example.rtk.AMultiFailTest.second -- Time elapsed: 0.02 s <<< "
      "FAILURE!\n"
      "java.lang.AssertionError: a2 boom\n"
      "\tat com.example.rtk.AMultiFailTest.second(AMultiFailTest.java:20)\n"
      "[child-a] [INFO] \n"
      "[child-b] [ERROR] com.example.rtk.BMultiFailTest.second -- Time elapsed: 0.02 s <<< "
      "FAILURE!\n"
      "java.lang.AssertionError: b2 boom\n"
      "\tat com.example.rtk.BMultiFailTest.second(BMultiFailTest.java:20)\n"
      "[child-b] [INFO] \n"
      "[child-a] [INFO] Results:\n"
      "[child-b] [INFO] Results:\n"
      "[child-a] [ERROR] Failures: \n"
      "[child-b] [ERROR] Failures: \n"
      "[child-a] [ERROR]   AMultiFailTest.first:10 a1 boom\n"
      "[child-b] [ERROR]   BMultiFailTest.first:10 b1 boom\n"
      "[child-a] [ERROR]   AMultiFailTest.second:20 a2 boom\n"
      "[child-b] [ERROR]   BMultiFailTest.second:20 b2 boom\n"
      "[child-a] [ERROR] Tests run: 2, Failures: 2, Errors: 0, Skipped: 0\n"
      "[child-b] [ERROR] Tests run: 2, Failures: 2, Errors: 0, Skipped: 0\n"
      "[INFO] Reactor Summary for multi-module-fail-skeleton 1.0.0-SNAPSHOT:\n"
      "[INFO] \n"
      "[INFO] child-a ............................................ FAILURE [  1.234 s]\n"
      "[INFO] child-b ............................................ FAILURE [  1.234 s]\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i, 2);

  // Cap engagement: only the *first* summary entry per module is
  // kept — pre-fix (stale open block swallowing the header/entries)
  // all 4 would survive.
  EXPECT_TRUE(rtk::str::contains(o, "AMultiFailTest.first:10 a1 boom") &&
              rtk::str::contains(o, "BMultiFailTest.first:10 b1 boom"))
      << fmt::format("the first entry of each module's summary is kept; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "AMultiFailTest.second:20 a2 boom") &&
               rtk::str::contains(o, "BMultiFailTest.second:20 b2 boom"))
      << fmt::format("the second entry of each module's summary is capped, not kept; got:\n{}",
                     o);

  // Per-lane tail attribution: each module's own drop is reported
  // under its own AGG, not the other module's.
  EXPECT_EQ(rtk::str::matches_count(o, "… +1 more failures"), 2u)
      << fmt::format("each module reports exactly its own one dropped entry; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "… +2 more failures"))
      << fmt::format("no module's tail should absorb the other's drop; got:\n{}", o);
  const std::optional<size_t> a_header = rtk::str::find(o, "[child-a] [ERROR] Failures:");
  ASSERT_TRUE(a_header.has_value()) << "child-a header kept";
  const std::optional<size_t> a_agg =
      rtk::str::find(o, "[child-a] [ERROR] Tests run: 2, Failures: 2, Errors: 0, Skipped: 0\n");
  ASSERT_TRUE(a_agg.has_value()) << "child-a AGG kept";
  const std::optional<size_t> b_header = rtk::str::find(o, "[child-b] [ERROR] Failures:");
  ASSERT_TRUE(b_header.has_value()) << "child-b header kept";
  const std::optional<size_t> b_agg =
      rtk::str::rfind(o, "[child-b] [ERROR] Tests run: 2, Failures: 2, Errors: 0, Skipped: 0\n");
  ASSERT_TRUE(b_agg.has_value()) << "child-b AGG kept";
  EXPECT_TRUE(rtk::str::contains(rtk::str::slice(o, *a_header, *a_agg), "… +1 more failures"))
      << fmt::format("child-a's tail sits between its own header and its own AGG; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(rtk::str::slice(o, *b_header, *b_agg), "… +1 more failures"))
      << fmt::format("child-b's tail sits between its own header and its own AGG; got:\n{}", o);

  // Ordering: banners, Running, and the capped summary all survive in
  // a sane relative order, ending at the reactor footer.
  const std::optional<size_t> banner_a = rtk::str::find(o, "< com.example.rtk:child-a >");
  ASSERT_TRUE(banner_a.has_value()) << "child-a banner kept";
  const std::optional<size_t> running_a = rtk::str::find(o, "Running com.example.rtk.AMultiFailTest");
  ASSERT_TRUE(running_a.has_value()) << "child-a Running kept";
  const std::optional<size_t> build_failure = rtk::str::rfind(o, "BUILD FAILURE");
  ASSERT_TRUE(build_failure.has_value()) << "footer kept";
  EXPECT_TRUE(*banner_a < *running_a && *running_a < *a_header && *a_header < *a_agg &&
              *a_agg < *build_failure)
      << fmt::format("banner < Running < header < AGG < footer; got:\n{}", o);
}

TEST(MvnCmd, mvnd_fuller_two_module_probe_engages_cap) {
  assert_fuller_two_module_probe_engages_cap(filter_surefire_with_cap_daemon);
}

TEST(MvnCmd, mvnd_package_fuller_two_module_probe_engages_cap) {
  assert_fuller_two_module_probe_engages_cap(filter_package_with_cap_daemon);
}

/// Reviewer finding #3 (upstream PR #3199, second review round): d602a3b
/// gated every fall-through `keep_continuation` disarm on `keyed`,
/// protecting mvnd's tagged lanes — but the root (untagged) lane, the
/// only one plain `mvn` ever uses, has no raw-line ambiguity to protect.
void assert_root_lane_disarms_on_raw_trail_line(std::string_view fixture, size_t expected_bytes) {
  const std::string o = filter_compile(fixture, true);
  size_t frames = 0;
  for (std::string_view l : rtk::str::lines(o)) {
    if (rtk::str::starts_with(rtk::str::trim_start(l), "at ")) {
      frames += 1;
    }
  }
  EXPECT_EQ(frames, 0u)
      << fmt::format("stray stack frames leaked through as compile continuations;\noutput:\n{}",
                     o);
  EXPECT_EQ(o.size(), expected_bytes)
      << fmt::format("output size drifted from the known-good (pre-d602a3b) baseline;\noutput:\n{}",
                     o);
}

TEST(MvnCmd, root_lane_disarms_on_raw_trail_line_single_failure) {
  assert_root_lane_disarms_on_raw_trail_line(
      rtk::test::fixture("tests/fixtures/mvn_test_fail_slice_raw.txt"), 822);
}

TEST(MvnCmd, root_lane_disarms_on_raw_trail_line_multi_failure) {
  assert_root_lane_disarms_on_raw_trail_line(
      rtk::test::fixture("tests/fixtures/mvn_test_multifail_slice_raw.txt"), 1254);
}

// ── Phase detection ──────────────────────────────────────────────────────

TEST(MvnCmd, phase_test) {
  EXPECT_EQ(detect_phase(s({"test"})), MvnPhase::Test);
}
TEST(MvnCmd, phase_integration_test) {
  EXPECT_EQ(detect_phase(s({"integration-test"})), MvnPhase::Test);
}
TEST(MvnCmd, phase_compile) {
  EXPECT_EQ(detect_phase(s({"compile"})), MvnPhase::Compile);
}
TEST(MvnCmd, phase_test_compile) {
  EXPECT_EQ(detect_phase(s({"test-compile"})), MvnPhase::Compile);
}
TEST(MvnCmd, phase_install) {
  EXPECT_EQ(detect_phase(s({"install"})), MvnPhase::Package);
}
TEST(MvnCmd, phase_package) {
  EXPECT_EQ(detect_phase(s({"package"})), MvnPhase::Package);
}
TEST(MvnCmd, phase_verify) {
  EXPECT_EQ(detect_phase(s({"verify"})), MvnPhase::Package);
}
TEST(MvnCmd, phase_deploy) {
  EXPECT_EQ(detect_phase(s({"deploy"})), MvnPhase::Package);
}
TEST(MvnCmd, phase_clean_install_is_pkg) {
  EXPECT_EQ(detect_phase(s({"clean", "install"})), MvnPhase::Package);
}
TEST(MvnCmd, phase_flags_before_goal) {
  EXPECT_EQ(detect_phase(s({"-B", "-DskipTests", "test"})), MvnPhase::Test);
}
TEST(MvnCmd, phase_clean_only_passthrough) {
  EXPECT_EQ(detect_phase(s({"clean"})), MvnPhase::Passthrough);
}
TEST(MvnCmd, phase_site_passthrough) {
  EXPECT_EQ(detect_phase(s({"site"})), MvnPhase::Passthrough);
}
TEST(MvnCmd, phase_plugin_goal_passthrough) {
  EXPECT_EQ(detect_phase(s({"dependency:tree"})), MvnPhase::Passthrough);
}
TEST(MvnCmd, phase_empty_passthrough) {
  const std::vector<std::string> v = {};
  EXPECT_EQ(detect_phase(v), MvnPhase::Passthrough);
}
TEST(MvnCmd, phase_version_long) {
  EXPECT_EQ(detect_phase(s({"--version"})), MvnPhase::Passthrough);
}
TEST(MvnCmd, phase_version_short) {
  EXPECT_EQ(detect_phase(s({"-v"})), MvnPhase::Passthrough);
}
TEST(MvnCmd, phase_version_java_style) {
  EXPECT_EQ(detect_phase(s({"-version"})), MvnPhase::Passthrough);
}
TEST(MvnCmd, phase_help) {
  EXPECT_EQ(detect_phase(s({"--help"})), MvnPhase::Passthrough);
}

// ── Separate-token option values are not goals ───────────────────────────

/// `-f pom.xml`, `-pl core`, `-P prod`, `-T 1C`, `-l build.log`: the value is
/// a separate argument, and reading it as the last goal dropped the filter.
TEST(MvnCmd, option_value_after_the_goal_is_not_the_goal) {
  struct Case {
    std::vector<std::string> args;
    MvnPhase phase;
  };
  const std::vector<Case> cases = {
      {s({"test", "-f", "pom.xml"}), MvnPhase::Test},
      {s({"test", "-pl", "core"}), MvnPhase::Test},
      {s({"verify", "-P", "prod"}), MvnPhase::Package},
      {s({"clean", "test", "-T", "1C"}), MvnPhase::Test},
      {s({"install", "-l", "build.log"}), MvnPhase::Package},
      {s({"test", "-s", "settings.xml"}), MvnPhase::Test},
      {s({"test", "-rf", "core"}), MvnPhase::Test},
  };
  for (const Case& c : cases) {
    const detail::MvnRoute route = detail::route(c.args);
    EXPECT_TRUE(route == detail::MvnRoute::Filtered(c.phase)) << debug_route(route);
  }
}

/// `-D test` defines a property named `test`; Maven is then left with no goal.
TEST(MvnCmd, separate_define_value_is_not_a_goal) {
  EXPECT_TRUE(detail::route(s({"-D", "test"})) ==
              detail::MvnRoute::Filtered(MvnPhase::Passthrough));
}

/// Attached values stay attached: `-DskipTests`, `-Pprod`, `-T1C`, `-f=pom.xml`.
TEST(MvnCmd, attached_option_values_do_not_swallow_the_goal) {
  const std::vector<std::vector<std::string>> cases = {
      s({"-DskipTests", "test"}),
      s({"-Pprod", "test"}),
      s({"-T1C", "test"}),
      s({"-f=pom.xml", "test"}),
      s({"--define", "skipTests=true", "test"}),
  };
  for (const std::vector<std::string>& args : cases) {
    const detail::MvnRoute route = detail::route(args);
    EXPECT_TRUE(route == detail::MvnRoute::Filtered(MvnPhase::Test)) << debug_route(route);
  }
}

/// Maven's multi-character short options are atomic: `-pl` is `--projects`,
/// not a POSIX cluster whose `l` would be `--log-file` and eat `core`.
TEST(MvnCmd, multi_char_short_options_do_not_cluster) {
  EXPECT_EQ(goal_strings(s({"-pl", "core", "test"})), s({"test"}));
  EXPECT_EQ(goal_strings(s({"-am", "-amd", "-ntp", "install"})), s({"install"}));
}

// ── `--` ends option parsing ─────────────────────────────────────────────

/// Verified against Maven 3.9.16: `mvn -- -X validate` reports `-X` as an
/// unknown lifecycle phase, so `--` ends option parsing rather than forwarding.
TEST(MvnCmd, everything_after_double_dash_is_a_goal) {
  EXPECT_EQ(goal_strings(s({"test", "--", "-f", "pom.xml"})), s({"test", "-f", "pom.xml"}));
  EXPECT_TRUE(detail::route(s({"test", "--", "-q"})) ==
              detail::MvnRoute::Filtered(MvnPhase::Passthrough));
  EXPECT_TRUE(detail::route(s({"--", "test"})) == detail::MvnRoute::Filtered(MvnPhase::Test));
}

// ── Routing ──────────────────────────────────────────────────────────────

TEST(MvnCmd, verbose_and_quiet_options_pick_their_route) {
  EXPECT_TRUE(detail::route(s({"test", "-X"})) == detail::MvnRoute::Raw());
  EXPECT_TRUE(detail::route(s({"test", "--errors"})) == detail::MvnRoute::Raw());
  EXPECT_TRUE(detail::route(s({"test", "-q"})) == detail::MvnRoute::Quiet());
  EXPECT_TRUE(detail::route(s({"clean", "-q"})) ==
              detail::MvnRoute::Filtered(MvnPhase::Passthrough));
}

/// `-ep`/`-emp` are their own options, not `-e` with something appended.
TEST(MvnCmd, encrypt_options_are_not_the_errors_flag) {
  EXPECT_TRUE(detail::route(s({"-ep", "secret", "test"})) ==
              detail::MvnRoute::Filtered(MvnPhase::Test));
  EXPECT_TRUE(detail::route(s({"-emp", "secret", "test"})) ==
              detail::MvnRoute::Filtered(MvnPhase::Test));
}

/// `rtk mvnd` routes through this module, so it shares the argument handling
/// and forwards argv untouched.
TEST(MvnCmd, mvnd_shares_argument_handling_and_argv) {
  const std::vector<std::string> args = s({"test", "-f", "pom.xml"});
  EXPECT_TRUE(detail::route(args) == detail::MvnRoute::Filtered(MvnPhase::Test));
  for (bool daemon : {false, true}) {
    const rtk::Command cmd = detail::new_mvn_command(args, daemon);
    EXPECT_EQ(cmd.get_args(), args) << fmt::format("daemon={}", daemon);
  }
  EXPECT_EQ(detail::mvn_binary(true), "mvnd");
}

// ── Binary selection ─────────────────────────────────────────────────────

/// rtk-ai/rtk#3184 — the daemon is never swapped for `mvn`/`./mvnw`,
/// whatever wrapper happens to sit in the working directory.
TEST(MvnCmd, mvnd_binary_is_never_the_wrapper) { EXPECT_EQ(detail::mvn_binary(true), "mvnd"); }

// ── Maven Daemon fixtures ────────────────────────────────────────────────
//
// Real output captured with Apache Maven Daemon 1.0.6 (Maven 3.9.16,
// non-TTY) on the skeleton projects under `tests/fixtures/`.

/// Warmed `mvnd clean install` on the multi-module skeleton: the parallel
/// reactor case.
TEST(MvnCmd, mvnd_reactor_pass_keeps_summary_drops_daemon_noise) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_reactor_pass_raw.txt");
  const std::string o = filter_package(i, true);
  EXPECT_TRUE(
      rtk::str::contains(o, "[INFO] Reactor Summary for multi-module-skeleton 1.0.0-SNAPSHOT:"));
  EXPECT_TRUE(rtk::str::contains(o, "child-a ............................................ SUCCESS"));
  EXPECT_TRUE(rtk::str::contains(o, "child-b ............................................ SUCCESS"));
  EXPECT_TRUE(rtk::str::contains(o, "[INFO] BUILD SUCCESS"));
  EXPECT_TRUE(rtk::str::contains(o, "[INFO] Total time:"));
  // Module identity survives on keeper lines (parity with plain-mvn
  // reactors, whose banners/artifact lines are kept).
  EXPECT_TRUE(rtk::str::contains(o, "[child-b] [INFO] Building jar:"));
  // Daemon chatter and per-module noise are dropped.
  EXPECT_FALSE(rtk::str::contains(o, "Processing build on daemon"));
  EXPECT_FALSE(rtk::str::contains(o, "BuildTimeEventSpy"));
  EXPECT_FALSE(rtk::str::contains(o, "SmartBuilder"));
  EXPECT_FALSE(rtk::str::contains(o, "Bottleneck projects"));
  EXPECT_FALSE(rtk::str::contains(o, "skip non existing resourceDirectory"));
  EXPECT_FALSE(rtk::str::contains(o, "[INFO] Deleting"));
}

TEST(MvnCmd, mvnd_reactor_pass_savings) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_reactor_pass_raw.txt");
  const std::string o = filter_package(i, true);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 60.0) << fmt::format("expected >=60% savings, got {:.1f}%", savings);
}

/// Warmed `mvnd test` on the failing skeleton (exit code 1). Same Surefire
/// shape as `mvn`: failure names, messages, and user stack frames survive;
/// daemon chatter, framework frames, and help boilerplate do not.
TEST(MvnCmd, mvnd_test_fail_preserves_failures) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_test_fail_raw.txt");
  const std::string o = filter_surefire(i, true);
  EXPECT_TRUE(rtk::str::contains(o, "[INFO] Running com.example.rtk.BoomTest"));
  EXPECT_TRUE(rtk::str::contains(o, "[INFO] Running com.example.rtk.CalcTest"));
  EXPECT_TRUE(rtk::str::contains(
      o, "failOne: addition should equal five ==> expected: <5> but was: <4>"));
  EXPECT_TRUE(rtk::str::contains(o, "at com.example.rtk.CalcTest.failOne(CalcTest.java:12)"));
  EXPECT_TRUE(rtk::str::contains(o, "[ERROR]   CalcTest.failOne:12"));
  EXPECT_TRUE(rtk::str::contains(o, "[ERROR] Tests run: 16, Failures: 1, Errors: 2, Skipped: 0"));
  // Passing classes are collapsed entirely.
  EXPECT_FALSE(rtk::str::contains(o, "PassOneTest"));
  EXPECT_TRUE(rtk::str::contains(o, "[INFO] BUILD FAILURE"));
  EXPECT_TRUE(rtk::str::contains(o, "[ERROR] Failed to execute goal"));
  // Daemon chatter, framework frames, and boilerplate are dropped.
  EXPECT_FALSE(rtk::str::contains(o, "Processing build on daemon"));
  EXPECT_FALSE(rtk::str::contains(o, "BuildTimeEventSpy"));
  EXPECT_FALSE(rtk::str::contains(o, "SmartBuilder"));
  EXPECT_FALSE(rtk::str::contains(o, "at java.base/"));
  EXPECT_FALSE(rtk::str::contains(o, "Re-run Maven"));
}

TEST(MvnCmd, mvnd_test_fail_savings) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_test_fail_raw.txt");
  const std::string o = filter_surefire(i, true);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 60.0) << fmt::format("expected >=60% savings, got {:.1f}%", savings);
}

/// Failing test inside a parallel reactor (`mvnd clean test` on the
/// multi-module-fail-skeleton, exit code 1).
TEST(MvnCmd, mvnd_parallel_reactor_fail_preserves_diagnostics) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_reactor_fail_raw.txt");
  const std::string o = filter_surefire(i, true);
  EXPECT_TRUE(rtk::str::contains(o, "[child-a] [INFO] Running com.example.rtk.ParallelFailTest"));
  EXPECT_TRUE(rtk::str::contains(
      o, "[child-a] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed:"));
  EXPECT_TRUE(rtk::str::contains(o, "parallel reactor diagnostic ==> expected: <1> but was: <2>"));
  EXPECT_TRUE(rtk::str::contains(
      o, "at com.example.rtk.ParallelFailTest.reactorDiagnostic(ParallelFailTest.java:10)"));
  EXPECT_TRUE(rtk::str::contains(o, "[child-a] [ERROR]   ParallelFailTest.reactorDiagnostic:10"));
  EXPECT_TRUE(rtk::str::contains(o,
                                 "[child-a] [ERROR] Tests run: 3, Failures: 1, Errors: 0, "
                                 "Skipped: 0"));
  // Reactor summary keeps the per-module verdicts.
  EXPECT_TRUE(
      rtk::str::contains(o, "child-a ............................................ FAILURE"));
  EXPECT_TRUE(rtk::str::contains(o, "[INFO] BUILD FAILURE"));
  EXPECT_TRUE(rtk::str::contains(o, "[ERROR] Failed to execute goal"));
  // Interleaved passing classes are collapsed; a passing close from the
  // other module must never be attributed to the failing block.
  EXPECT_FALSE(rtk::str::contains(o, "PassBetaTest"));
  EXPECT_FALSE(rtk::str::contains(o, "PassGammaTest"));
  EXPECT_FALSE(rtk::str::contains(o, "PassAlphaTest"));
  // Framework frames, daemon chatter, and boilerplate are dropped.
  EXPECT_FALSE(rtk::str::contains(o, "at org.junit.jupiter"));
  EXPECT_FALSE(rtk::str::contains(o, "at java.base/"));
  EXPECT_FALSE(rtk::str::contains(o, "Processing build on daemon"));
  EXPECT_FALSE(rtk::str::contains(o, "Re-run Maven"));
}

TEST(MvnCmd, mvnd_parallel_reactor_fail_savings) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_reactor_fail_raw.txt");
  const std::string o = filter_surefire(i, true);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 60.0) << fmt::format("expected >=60% savings, got {:.1f}%", savings);
}

// The tests below use inline strings rather than captures: they pin
// *interleavings* (which module's line lands between which two others).

/// Another module opening a Surefire block *between* a failing close and
/// its raw (unprefixed) exception trail must not steal the trail.
void assert_interleaved_trail_survives(const std::function<std::string(std::string_view)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.ParallelFailTest\n"
      "[child-b] [INFO] Running com.example.rtk.PassBetaTest\n"
      "[child-b] [INFO] Tests run: 2, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.157 s "
      "-- in com.example.rtk.PassBetaTest\n"
      "[child-a] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.153 s "
      "<<< FAILURE! -- in com.example.rtk.ParallelFailTest\n"
      "[child-a] [ERROR] com.example.rtk.ParallelFailTest.reactorDiagnostic -- Time elapsed: "
      "0.098 s <<< FAILURE!\n"
      "[child-b] [INFO] Running com.example.rtk.PassGammaTest\n"
      "org.opentest4j.AssertionFailedError: parallel reactor diagnostic ==> expected: <1> but "
      "was: <2>\n"
      "\tat com.example.rtk.ParallelFailTest.reactorDiagnostic(ParallelFailTest.java:10)\n"
      "[child-b] [INFO] Tests run: 1, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.009 s "
      "-- in com.example.rtk.PassGammaTest\n"
      "[child-a] [INFO] \n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i);
  EXPECT_TRUE(rtk::str::contains(o, "parallel reactor diagnostic ==> expected: <1> but was: <2>"))
      << fmt::format("assertion message survives the interleave; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(
      o, "at com.example.rtk.ParallelFailTest.reactorDiagnostic(ParallelFailTest.java:10)"))
      << fmt::format("user frame survives the interleave; got:\n{}", o);
  // The interleaving module's passing classes are still collapsed.
  EXPECT_FALSE(rtk::str::contains(o, "PassBetaTest")) << o;
  EXPECT_FALSE(rtk::str::contains(o, "PassGammaTest")) << o;
}

TEST(MvnCmd, mvnd_interleaved_block_does_not_steal_failure_trail) {
  assert_interleaved_trail_survives(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_package_interleaved_block_does_not_steal_failure_trail) {
  assert_interleaved_trail_survives(filter_package_daemon);
}

/// Raw lines with no unambiguous owner — several plain blocks open, no
/// failure trail — are preserved verbatim rather than buffered into a
/// guessed lane that may drop them.
void assert_ambiguous_raw_line_preserved(
    const std::function<std::string(std::string_view)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.PassAlphaTest\n"
      "[child-b] [INFO] Running com.example.rtk.PassBetaTest\n"
      "java.lang.IllegalStateException: stray reactor stdout\n"
      "[child-a] [INFO] Tests run: 2, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.026 s "
      "-- in com.example.rtk.PassAlphaTest\n"
      "[child-b] [INFO] Tests run: 2, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.157 s "
      "-- in com.example.rtk.PassBetaTest\n"
      "[INFO] BUILD SUCCESS\n";
  const std::string o = filter(i);
  EXPECT_TRUE(rtk::str::contains(o, "stray reactor stdout"))
      << fmt::format("ambiguous raw line preserved; got:\n{}", o);
}

TEST(MvnCmd, mvnd_ambiguous_raw_line_is_preserved) {
  assert_ambiguous_raw_line_preserved(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_package_ambiguous_raw_line_is_preserved) {
  assert_ambiguous_raw_line_preserved(filter_package_daemon);
}

/// javac emits `symbol:` / `location:` as raw indented lines *after* the
/// `[ERROR] … cannot find symbol` line. A line from another reactor module
/// landing in between must not clear the continuation flag.
TEST(MvnCmd, mvnd_parallel_compile_keeps_interleaved_continuations) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [ERROR] /C:/work/child-a/src/main/java/com/example/rtk/A.java:[7,9] cannot find "
      "symbol\n"
      "[child-b] [INFO] Compiling 1 source file with javac [debug target 21] to target\\classes\n"
      "  symbol:   variable bar\n"
      "  location: class com.example.rtk.A\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_compile(i, true);
  EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar"))
      << fmt::format("continuation survives the interleave; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "location: class com.example.rtk.A"))
      << fmt::format("continuation survives the interleave; got:\n{}", o);
}

/// The `[ERROR] Failures:` *budget* is reactor-wide: two modules'
/// summaries interleaving must share one budget, not get `modules × cap`
/// entries. But the `… +N more failures` *tail* is attributed per lane.
void assert_summary_cap_shared_across_lanes(
    const std::function<std::string(std::string_view, size_t)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.ChildAPass\n"
      "[child-b] [INFO] Running com.example.rtk.ChildBPass\n"
      "[child-a] [ERROR] Failures: \n"
      "[child-a] [ERROR]   ChildATest.one:11 boom a1\n"
      "[child-b] [ERROR] Failures: \n"
      "[child-b] [ERROR]   ChildBTest.one:11 boom b1\n"
      "[child-a] [ERROR]   ChildATest.two:12 boom a2\n"
      "[child-b] [ERROR]   ChildBTest.two:12 boom b2\n"
      "[child-a] [ERROR] Tests run: 4, Failures: 2, Errors: 0, Skipped: 0\n"
      "[child-b] [ERROR] Tests run: 4, Failures: 2, Errors: 0, Skipped: 0\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i, 2);
  EXPECT_EQ(rtk::str::matches_count(o, "boom "), 2u)
      << fmt::format("cap=2 bounds the whole reactor, not each module; got:\n{}", o);
  EXPECT_EQ(rtk::str::matches_count(o, "… +1 more failures"), 2u)
      << fmt::format(
             "each lane reports only its own drop, not a combined tail on whichever lane's AGG "
             "arrived first; got:\n{}",
             o);
  EXPECT_FALSE(rtk::str::contains(o, "… +2 more failures"))
      << fmt::format("no lane's tail should absorb another lane's drop; got:\n{}", o);
}

TEST(MvnCmd, mvnd_failures_summary_cap_is_shared_across_lanes) {
  assert_summary_cap_shared_across_lanes(filter_surefire_with_cap_daemon);
}

TEST(MvnCmd, mvnd_package_failures_summary_cap_is_shared_across_lanes) {
  assert_summary_cap_shared_across_lanes(filter_package_with_cap_daemon);
}

/// Reviewer finding #2 (upstream PR #3199, second review round), exact
/// probe: cap=2, child-a has 3 failures, child-b has 1.
void assert_shared_budget_race_attributes_tails_per_lane(
    const std::function<std::string(std::string_view, size_t)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.ChildAPass\n"
      "[child-b] [INFO] Running com.example.rtk.ChildBPass\n"
      "[child-a] [ERROR] Failures: \n"
      "[child-a] [ERROR]   ChildATest.one:11 boom a1\n"
      "[child-a] [ERROR]   ChildATest.two:12 boom a2\n"
      "[child-b] [ERROR] Failures: \n"
      "[child-b] [ERROR]   ChildBTest.one:11 boom b1\n"
      "[child-a] [ERROR]   ChildATest.three:13 boom a3\n"
      "[child-b] [INFO] \n"
      "[child-b] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0\n"
      "[child-a] [INFO] \n"
      "[child-a] [ERROR] Tests run: 3, Failures: 3, Errors: 0, Skipped: 0\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i, 2);
  EXPECT_EQ(rtk::str::matches_count(o, "boom "), 2u)
      << fmt::format("shared budget still bounds the whole reactor at 2 kept entries; got:\n{}",
                     o);
  EXPECT_FALSE(rtk::str::contains(o, "boom b1"))
      << fmt::format("B1 lost the shared-budget race, same as pre-fix; got:\n{}", o);
  EXPECT_EQ(rtk::str::matches_count(o, "… +1 more failures"), 2u)
      << fmt::format(
             "child-a and child-b each report exactly their own one drop, not a combined or "
             "misattributed tail; got:\n{}",
             o);
  EXPECT_FALSE(rtk::str::contains(o, "… +2 more failures"))
      << fmt::format("no lane's tail should double-count another lane's drop; got:\n{}", o);
  // child-b's header is legitimately empty (its only entry lost the
  // race) — but must never look *complete*: its own tail must follow
  // directly, not vanish silently.
  const std::optional<size_t> b_header = rtk::str::find(o, "[child-b] [ERROR] Failures:");
  ASSERT_TRUE(b_header.has_value()) << "child-b header kept";
  const std::optional<size_t> b_agg = rtk::str::find(o, "[child-b] [ERROR] Tests run:");
  ASSERT_TRUE(b_agg.has_value()) << "child-b AGG kept";
  EXPECT_TRUE(rtk::str::contains(rtk::str::slice(o, *b_header, *b_agg), "… +1 more failures"))
      << fmt::format(
             "child-b's zero-entry header is followed by its own tail before its AGG; got:\n{}",
             o);
}

TEST(MvnCmd, mvnd_shared_budget_race_attributes_tails_per_lane) {
  assert_shared_budget_race_attributes_tails_per_lane(filter_surefire_with_cap_daemon);
}

TEST(MvnCmd, mvnd_package_shared_budget_race_attributes_tails_per_lane) {
  assert_shared_budget_race_attributes_tails_per_lane(filter_package_with_cap_daemon);
}

/// The failures-summary budget spans the whole invocation: module
/// summaries that run back-to-back share one budget too.
void assert_summary_cap_spans_sequential_lanes(
    const std::function<std::string(std::string_view, size_t)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.ChildAPass\n"
      "[child-b] [INFO] Running com.example.rtk.ChildBPass\n"
      "[child-a] [ERROR] Failures: \n"
      "[child-a] [ERROR]   ChildATest.one:11 boom a1\n"
      "[child-a] [ERROR]   ChildATest.two:12 boom a2\n"
      "[child-a] [ERROR] Tests run: 4, Failures: 2, Errors: 0, Skipped: 0\n"
      "[child-b] [ERROR] Failures: \n"
      "[child-b] [ERROR]   ChildBTest.one:11 boom b1\n"
      "[child-b] [ERROR]   ChildBTest.two:12 boom b2\n"
      "[child-b] [ERROR] Tests run: 4, Failures: 2, Errors: 0, Skipped: 0\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i, 2);
  EXPECT_EQ(rtk::str::matches_count(o, "boom "), 2u)
      << fmt::format("cap=2 bounds the whole run, sequential summaries included; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "… +2 more failures"))
      << fmt::format("tail reports the dropped second-module entries; got:\n{}", o);
}

TEST(MvnCmd, mvnd_failures_summary_cap_spans_sequential_lanes) {
  assert_summary_cap_spans_sequential_lanes(filter_surefire_with_cap_daemon);
}

TEST(MvnCmd, mvnd_package_failures_summary_cap_spans_sequential_lanes) {
  assert_summary_cap_spans_sequential_lanes(filter_package_with_cap_daemon);
}

/// Reviewer probe (upstream PR #3199 finding 1): `mvn verify`/`install`
/// emits two independent failures summaries in the same (unprefixed)
/// lane — Surefire's for unit-test failures, then Failsafe's for
/// integration-test failures.
TEST(MvnCmd, failures_summary_cap_resets_per_phase_on_same_lane) {
  std::string i = "[INFO] Scanning for projects...\n[ERROR] Failures:\n";
  for (int n = 1; n <= 12; ++n) {
    i += fmt::format("[ERROR]   UnitTest.case{}:{} boom u{}\n", n, n, n);
  }
  i += "[ERROR] Tests run: 12, Failures: 12, Errors: 0, Skipped: 0\n";
  i += "[ERROR] Failures:\n";
  for (int n = 1; n <= 12; ++n) {
    i += fmt::format("[ERROR]   ITTest.case{}:{} boom it{}\n", n, n, n);
  }
  i += "[ERROR] Tests run: 12, Failures: 12, Errors: 0, Skipped: 0\n[INFO] BUILD FAILURE\n";

  const std::string o = filter_package(i, false);
  EXPECT_EQ(rtk::str::matches_count(o, "boom u"), 10u)
      << fmt::format("Surefire summary keeps its own 10 entries; got:\n{}", o);
  EXPECT_EQ(rtk::str::matches_count(o, "boom it"), 10u)
      << fmt::format("Failsafe summary gets a fresh budget of 10, not zero; got:\n{}", o);
  EXPECT_EQ(rtk::str::matches_count(o, "… +2 more failures"), 2u)
      << fmt::format("each phase reports its own 2 dropped entries; got:\n{}", o);
}

/// Reviewer follow-up (upstream PR #3199, follow-up cold review): a run
/// whose failures are all thrown exceptions gets an `[ERROR] Errors:`
/// summary with no `Failures:` header at all.
void assert_errors_only_summary_respects_cap(
    const std::function<std::string(std::string_view, size_t)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[ERROR] Errors: \n"
      "[ERROR]   BoomTest.one:11 java.lang.IllegalStateException\n"
      "[ERROR]   BoomTest.two:12 java.lang.IllegalStateException\n"
      "[ERROR]   BoomTest.three:13 java.lang.IllegalStateException\n"
      "[ERROR]   BoomTest.four:14 java.lang.IllegalStateException\n"
      "[ERROR]   BoomTest.five:15 java.lang.IllegalStateException\n"
      "[ERROR] Tests run: 5, Failures: 0, Errors: 5, Skipped: 0\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i, 2);
  EXPECT_EQ(rtk::str::matches_count(o, "java.lang.IllegalStateException"), 2u)
      << fmt::format("cap=2 bounds an Errors-only summary same as a Failures one; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "… +3 more failures"))
      << fmt::format("tail reports the 3 dropped entries; got:\n{}", o);
}

TEST(MvnCmd, surefire_errors_only_summary_respects_cap) {
  assert_errors_only_summary_respects_cap(filter_surefire_with_cap_plain);
}

TEST(MvnCmd, package_errors_only_summary_respects_cap) {
  assert_errors_only_summary_respects_cap(filter_package_with_cap_plain);
}

/// Cold-preclear finding (🟡 2): truncated output — a lane's failures
/// summary opened, entries got capped, but its own AGG line never
/// arrives before the stream ends.
void assert_truncated_summary_flushes_per_lane_tail(
    const std::function<std::string(std::string_view, size_t)>& filter) {
  const std::string i =
      "[INFO] BUILD FAILURE\n"
      "[child-a] [INFO] Running com.example.rtk.ChildAPass\n"
      "[child-b] [INFO] Running com.example.rtk.ChildBPass\n"
      "[child-a] [ERROR] Failures: \n"
      "[child-a] [ERROR]   ChildATest.one:11 boom a1\n"
      "[child-a] [ERROR]   ChildATest.two:12 boom a2\n"
      "[child-a] [ERROR]   ChildATest.three:13 boom a3\n"
      "[child-b] [ERROR] Failures: \n"
      "[child-b] [ERROR]   ChildBTest.one:11 boom b1\n"
      "[child-b] [ERROR]   ChildBTest.two:12 boom b2\n";
  const std::string o = filter(i, 2);
  EXPECT_EQ(rtk::str::matches_count(o, "boom "), 2u)
      << fmt::format("shared budget still bounds kept entries at 2; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "… +1 more failures"))
      << fmt::format("child-a's own truncated drop (1 entry) is flushed at end-of-stream; got:\n{}",
                     o);
  EXPECT_TRUE(rtk::str::contains(o, "… +2 more failures"))
      << fmt::format(
             "child-b's own truncated drop (2 entries) is flushed at end-of-stream; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "… +3 more failures"))
      << fmt::format(
             "the two lanes' truncated drops must not be folded into one combined tail; got:\n{}",
             o);
}

TEST(MvnCmd, mvnd_truncated_summary_flushes_per_lane_tail) {
  assert_truncated_summary_flushes_per_lane_tail(filter_surefire_with_cap_daemon);
}

TEST(MvnCmd, mvnd_package_truncated_summary_flushes_per_lane_tail) {
  assert_truncated_summary_flushes_per_lane_tail(filter_package_with_cap_daemon);
}

/// Same phase-reset invariant as `failures_summary_cap_resets_per_phase_on_same_lane`,
/// but the second phase is headed by `[ERROR] Errors:` instead of
/// `[ERROR] Failures:`.
TEST(MvnCmd, errors_header_resets_summary_cap_per_phase_same_as_failures_header) {
  std::string i = "[INFO] Scanning for projects...\n[ERROR] Failures:\n";
  for (int n = 1; n <= 12; ++n) {
    i += fmt::format("[ERROR]   UnitTest.case{}:{} boom u{}\n", n, n, n);
  }
  i += "[ERROR] Tests run: 12, Failures: 12, Errors: 0, Skipped: 0\n";
  i += "[ERROR] Errors:\n";
  for (int n = 1; n <= 12; ++n) {
    i += fmt::format("[ERROR]   ITTest.case{}:{} boom it{}\n", n, n, n);
  }
  i += "[ERROR] Tests run: 0, Failures: 0, Errors: 12, Skipped: 0\n[INFO] BUILD FAILURE\n";

  const std::string o = filter_package(i, false);
  EXPECT_EQ(rtk::str::matches_count(o, "boom u"), 10u)
      << fmt::format("Failures:-headed phase keeps its own 10 entries; got:\n{}", o);
  EXPECT_EQ(rtk::str::matches_count(o, "boom it"), 10u)
      << fmt::format("Errors:-headed phase gets a fresh budget of 10, not zero; got:\n{}", o);
  EXPECT_EQ(rtk::str::matches_count(o, "… +2 more failures"), 2u)
      << fmt::format("each phase reports its own 2 dropped entries; got:\n{}", o);
}

/// Cold-preclear finding (upstream PR #3199, third review round):
/// generation resets are driven exclusively by
/// [`FailuresSummaryCap::observe_plugin_banner`], not lane-repeat
/// inference.
TEST(MvnCmd, same_goal_banners_from_different_lanes_do_not_reset_budget) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] --- surefire:3.5.5:test (default-test) @ child-a ---\n"
      "[child-a] [INFO] Running com.example.rtk.AOneTest\n"
      "[child-a] [INFO] Tests run: 1, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.01 s "
      "-- in com.example.rtk.AOneTest\n"
      "[child-b] [INFO] --- surefire:3.5.5:test (default-test) @ child-b ---\n"
      "[child-b] [INFO] Running com.example.rtk.BOneTest\n"
      "[child-b] [INFO] Tests run: 1, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.01 s "
      "-- in com.example.rtk.BOneTest\n"
      "[child-a] [ERROR] Failures:\n"
      "[child-a] [ERROR]   entryA1\n"
      "[child-a] [ERROR]   entryA2\n"
      "[child-b] [ERROR] Failures:\n"
      "[child-b] [ERROR]   entryB1\n"
      "[child-a] [ERROR] Tests run: 2, Failures: 2, Errors: 0, Skipped: 0\n"
      "[child-b] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = detail::filter_package_with_cap(i, 2, true);
  EXPECT_TRUE(rtk::str::contains(o, "entryA1") && rtk::str::contains(o, "entryA2"))
      << fmt::format("child-a's two entries fill the shared cap=2 budget; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "entryB1"))
      << fmt::format("child-b's own same-goal banner must not grant it a fresh budget; got:\n{}",
                     o);
  EXPECT_EQ(rtk::str::matches_count(o, "… +1 more failures"), 1u)
      << fmt::format("exactly one dropped entry (child-b's), not a doubled or missing tail; "
                     "got:\n{}",
                     o);
}

/// A compile error surfacing inside a test/package run: the raw indented
/// `symbol:` / `location:` continuations must route back to the module
/// that armed them even when another module's line lands in between —
/// arming claims raw-line ownership on these paths too, not just in
/// `filter_compile`.
void assert_interleaved_compile_continuation_survives(
    const std::function<std::string(std::string_view)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [ERROR] /C:/work/child-a/src/main/java/com/example/rtk/A.java:[7,9] cannot find "
      "symbol\n"
      "[child-b] [INFO] Compiling 1 source file with javac [debug target 21] to target\\classes\n"
      "  symbol:   variable bar\n"
      "  location: class com.example.rtk.A\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i);
  EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar"))
      << fmt::format("continuation survives the interleave; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "location: class com.example.rtk.A"))
      << fmt::format("continuation survives the interleave; got:\n{}", o);
}

TEST(MvnCmd, mvnd_surefire_interleaved_compile_continuation_survives) {
  assert_interleaved_compile_continuation_survives(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_package_interleaved_compile_continuation_survives) {
  assert_interleaved_compile_continuation_survives(filter_package_daemon);
}

// ── Exhaustive interleaving sweeps ──────────────────────────────────────
//
// mvnd's scheduler controls interleaving, not us: any order-preserving
// merge of two modules' output is a run that can really happen. Rather
// than pinning hand-picked orderings one review round at a time, sweep
// every merge and assert the failure signal survives all of them —
// routed into its lane or preserved verbatim, never dropped.

/// `rec` of the Rust `merges`: every order-preserving merge of `a` and `b`.
void rec(const std::vector<std::string_view>& a, const std::vector<std::string_view>& b,
         std::vector<std::string_view>& prefix,
         std::vector<std::vector<std::string_view>>& out) {
  if (a.empty() && b.empty()) {
    out.push_back(prefix);
    return;
  }
  if (!a.empty()) {
    prefix.push_back(a.front());
    rec(std::vector<std::string_view>(a.begin() + 1, a.end()), b, prefix, out);
    prefix.pop_back();
  }
  if (!b.empty()) {
    prefix.push_back(b.front());
    rec(a, std::vector<std::string_view>(b.begin() + 1, b.end()), prefix, out);
    prefix.pop_back();
  }
}

/// All order-preserving merges of `a` and `b` (each module's own lines
/// keep their order; the interleaving varies).
std::vector<std::vector<std::string_view>> merges(const std::vector<std::string_view>& a,
                                                  const std::vector<std::string_view>& b) {
  std::vector<std::vector<std::string_view>> out;
  std::vector<std::string_view> prefix;
  rec(a, b, prefix, out);
  return out;
}

std::string sweep_input(const std::vector<std::string_view>& merge) {
  return fmt::format("[INFO] Scanning for projects...\n{}\n[INFO] BUILD FAILURE\n",
                     rtk::str::join(merge, "\n"));
}

/// child-a: one failing class — Running, failing close, per-test subline,
/// raw exception message, raw user frame, blank trail terminator. Line
/// shapes copied from `mvnd_reactor_fail_raw.txt`.
inline constexpr std::string_view SWEEP_FAIL_A_STORAGE[] = {
    "[child-a] [INFO] Running com.example.rtk.ParallelFailTest",
    "[child-a] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.153 s "
    "<<< FAILURE! -- in com.example.rtk.ParallelFailTest",
    "[child-a] [ERROR] com.example.rtk.ParallelFailTest.reactorDiagnostic -- Time elapsed: 0.098 "
    "s <<< FAILURE!",
    "org.opentest4j.AssertionFailedError: parallel reactor diagnostic ==> expected: <1> but was: "
    "<2>",
    "\tat com.example.rtk.ParallelFailTest.reactorDiagnostic(ParallelFailTest.java:10)",
    "[child-a] [INFO] ",
};
/// `const SWEEP_FAIL_A: [&str; 6]`.
inline constexpr std::span<const std::string_view> SWEEP_FAIL_A = SWEEP_FAIL_A_STORAGE;

/// child-b: two passing classes (open/close, open/close).
inline constexpr std::string_view SWEEP_PASS_B_STORAGE[] = {
    "[child-b] [INFO] Running com.example.rtk.PassBetaTest",
    "[child-b] [INFO] Tests run: 2, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.157 s -- "
    "in com.example.rtk.PassBetaTest",
    "[child-b] [INFO] Running com.example.rtk.PassGammaTest",
    "[child-b] [INFO] Tests run: 1, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.009 s -- "
    "in com.example.rtk.PassGammaTest",
};
inline constexpr std::span<const std::string_view> SWEEP_PASS_B = SWEEP_PASS_B_STORAGE;

/// child-a variant: a compile error with raw indented continuations —
/// arming a continuation must survive racing another module's open block.
inline constexpr std::string_view SWEEP_COMPILE_A_STORAGE[] = {
    "[child-a] [ERROR] /C:/work/child-a/src/main/java/com/example/rtk/A.java:[7,9] cannot find "
    "symbol",
    "  symbol:   variable bar",
    "  location: class com.example.rtk.A",
};
inline constexpr std::span<const std::string_view> SWEEP_COMPILE_A = SWEEP_COMPILE_A_STORAGE;

/// child-b variant: one failing class of its own, for the capped sweep.
inline constexpr std::string_view SWEEP_FAIL_B_STORAGE[] = {
    "[child-b] [INFO] Running com.example.rtk.OtherFailTest",
    "[child-b] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.120 s "
    "<<< FAILURE! -- in com.example.rtk.OtherFailTest",
    "[child-b] [ERROR] com.example.rtk.OtherFailTest.otherDiagnostic -- Time elapsed: 0.080 s "
    "<<< FAILURE!",
    "org.opentest4j.AssertionFailedError: other reactor diagnostic ==> expected: <3> but was: <4>",
    "\tat com.example.rtk.OtherFailTest.otherDiagnostic(OtherFailTest.java:8)",
    "[child-b] [INFO] ",
};
inline constexpr std::span<const std::string_view> SWEEP_FAIL_B = SWEEP_FAIL_B_STORAGE;

/// Failing module × passing module, all 210 merges: the failure's close
/// line, assertion message, and user frame survive every interleaving,
/// and the passing module's classes stay collapsed in every one.
void assert_every_interleaving_keeps_diagnostics(
    const std::function<std::string(std::string_view)>& filter) {
  size_t n = 0;
  for (const std::vector<std::string_view>& m : merges(
           std::vector<std::string_view>(SWEEP_FAIL_A.begin(), SWEEP_FAIL_A.end()),
           std::vector<std::string_view>(SWEEP_PASS_B.begin(), SWEEP_PASS_B.end()))) {
    const std::string i = sweep_input(m);
    const std::string o = filter(i);
    EXPECT_TRUE(rtk::str::contains(o, "expected: <1> but was: <2>") &&
                rtk::str::contains(o,
                                   "ParallelFailTest.reactorDiagnostic(ParallelFailTest.java:10)") &&
                rtk::str::contains(o, "<<< FAILURE! -- in com.example.rtk.ParallelFailTest"))
        << fmt::format("merge #{} lost failure signal;\ninput:\n{}\noutput:\n{}", n, i, o);
    EXPECT_FALSE(rtk::str::contains(o, "PassBetaTest") || rtk::str::contains(o, "PassGammaTest"))
        << fmt::format("merge #{} leaked passing classes;\ninput:\n{}\noutput:\n{}", n, i, o);
    ++n;
  }
}

TEST(MvnCmd, mvnd_every_interleaving_keeps_diagnostics) {
  assert_every_interleaving_keeps_diagnostics(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_package_every_interleaving_keeps_diagnostics) {
  assert_every_interleaving_keeps_diagnostics(filter_package_daemon);
}

/// Two failing modules under `cap = 1`, all 924 merges: whichever class
/// the cap admits keeps its full diagnostics in every interleaving.
void assert_every_interleaving_keeps_admitted_class(
    const std::function<std::string(std::string_view, size_t)>& filter) {
  size_t n = 0;
  for (const std::vector<std::string_view>& m : merges(
           std::vector<std::string_view>(SWEEP_FAIL_A.begin(), SWEEP_FAIL_A.end()),
           std::vector<std::string_view>(SWEEP_FAIL_B.begin(), SWEEP_FAIL_B.end()))) {
    const std::string i = sweep_input(m);
    const std::string o = filter(i, 1);
    const bool a = rtk::str::contains(o, "<<< FAILURE! -- in com.example.rtk.ParallelFailTest");
    const bool b = rtk::str::contains(o, "<<< FAILURE! -- in com.example.rtk.OtherFailTest");
    EXPECT_TRUE(a != b)
        << fmt::format("merge #{}: exactly one class admitted under cap=1;\ninput:\n{}\noutput:\n{}",
                       n, i, o);
    const std::string msg =
        a ? "expected: <1> but was: <2>" : "expected: <3> but was: <4>";
    const std::string frame =
        a ? "ParallelFailTest.reactorDiagnostic(ParallelFailTest.java:10)"
          : "OtherFailTest.otherDiagnostic(OtherFailTest.java:8)";
    EXPECT_TRUE(rtk::str::contains(o, msg) && rtk::str::contains(o, frame))
        << fmt::format("merge #{}: admitted class lost its diagnostics;\ninput:\n{}\noutput:\n{}",
                       n, i, o);
    EXPECT_TRUE(rtk::str::contains(o, "+1 more failing test classes"))
        << fmt::format("merge #{}: cap tail missing;\ninput:\n{}\noutput:\n{}", n, i, o);
    ++n;
  }
}

TEST(MvnCmd, mvnd_every_interleaving_keeps_admitted_class) {
  assert_every_interleaving_keeps_admitted_class(filter_surefire_with_cap_daemon);
}

TEST(MvnCmd, mvnd_package_every_interleaving_keeps_admitted_class) {
  assert_every_interleaving_keeps_admitted_class(filter_package_with_cap_daemon);
}

/// Compile-error module × passing test module, all 35 merges: the raw
/// `symbol:` / `location:` continuations survive every interleaving.
void assert_every_interleaving_keeps_compile_continuation(
    const std::function<std::string(std::string_view)>& filter) {
  size_t n = 0;
  for (const std::vector<std::string_view>& m : merges(
           std::vector<std::string_view>(SWEEP_COMPILE_A.begin(), SWEEP_COMPILE_A.end()),
           std::vector<std::string_view>(SWEEP_PASS_B.begin(), SWEEP_PASS_B.end()))) {
    const std::string i = sweep_input(m);
    const std::string o = filter(i);
    EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar") &&
                rtk::str::contains(o, "location: class com.example.rtk.A"))
        << fmt::format("merge #{} lost compile continuation;\ninput:\n{}\noutput:\n{}", n, i, o);
    EXPECT_FALSE(rtk::str::contains(o, "PassBetaTest") || rtk::str::contains(o, "PassGammaTest"))
        << fmt::format("merge #{} leaked passing classes;\ninput:\n{}\noutput:\n{}", n, i, o);
    ++n;
  }
}

TEST(MvnCmd, mvnd_every_interleaving_keeps_compile_continuation) {
  assert_every_interleaving_keeps_compile_continuation(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_package_every_interleaving_keeps_compile_continuation) {
  assert_every_interleaving_keeps_compile_continuation(filter_package_daemon);
}

/// Compile-error module × *failing* test module, all 84 merges: the armed
/// continuation claim must survive a failing close stealing `hot`.
void assert_every_interleaving_keeps_continuation_and_failure(
    const std::function<std::string(std::string_view)>& filter) {
  size_t n = 0;
  for (const std::vector<std::string_view>& m : merges(
           std::vector<std::string_view>(SWEEP_COMPILE_A.begin(), SWEEP_COMPILE_A.end()),
           std::vector<std::string_view>(SWEEP_FAIL_B.begin(), SWEEP_FAIL_B.end()))) {
    const std::string i = sweep_input(m);
    const std::string o = filter(i);
    EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar") &&
                rtk::str::contains(o, "location: class com.example.rtk.A"))
        << fmt::format("merge #{} lost compile continuation;\ninput:\n{}\noutput:\n{}", n, i, o);
    EXPECT_TRUE(rtk::str::contains(o, "expected: <3> but was: <4>") &&
                rtk::str::contains(
                    o, "OtherFailTest.otherDiagnostic(OtherFailTest.java:8)") &&
                rtk::str::contains(o, "<<< FAILURE! -- in com.example.rtk.OtherFailTest"))
        << fmt::format("merge #{} lost the failing class;\ninput:\n{}\noutput:\n{}", n, i, o);
    ++n;
  }
}

TEST(MvnCmd, mvnd_every_interleaving_keeps_continuation_and_failure) {
  assert_every_interleaving_keeps_continuation_and_failure(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_package_every_interleaving_keeps_continuation_and_failure) {
  assert_every_interleaving_keeps_continuation_and_failure(filter_package_daemon);
}

/// Dropping-trail variant of the orphaned-continuation case, cap=1: A's
/// class is admitted, B's is capped, and C arms a compile continuation.
void assert_continuation_survives_dropping_trail(
    const std::function<std::string(std::string_view, size_t)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.ParallelFailTest\n"
      "[child-a] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.153 s "
      "<<< FAILURE! -- in com.example.rtk.ParallelFailTest\n"
      "org.opentest4j.AssertionFailedError: parallel reactor diagnostic ==> expected: <1> but "
      "was: <2>\n"
      "[child-a] [INFO] \n"
      "[child-b] [INFO] Running com.example.rtk.OtherFailTest\n"
      "[child-b] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.120 s "
      "<<< FAILURE! -- in com.example.rtk.OtherFailTest\n"
      "[child-c] [ERROR] /C:/work/child-c/src/main/java/com/example/rtk/C.java:[7,9] cannot find "
      "symbol\n"
      "  symbol:   variable bar\n"
      "  location: class com.example.rtk.C\n"
      "[child-b] [INFO] \n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i, 1);
  EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar") &&
              rtk::str::contains(o, "location: class com.example.rtk.C"))
      << fmt::format("continuations survive a concurrent dropping trail; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "expected: <1> but was: <2>"))
      << fmt::format("admitted class keeps its diagnostics; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "+1 more failing test classes"))
      << fmt::format("capped class reported in the tail; got:\n{}", o);
}

TEST(MvnCmd, mvnd_continuation_survives_dropping_trail) {
  assert_continuation_survives_dropping_trail(filter_surefire_with_cap_daemon);
}

TEST(MvnCmd, mvnd_package_continuation_survives_dropping_trail) {
  assert_continuation_survives_dropping_trail(filter_package_with_cap_daemon);
}

/// Entering a Surefire block retires a lane's stale armed claim.
void assert_block_entry_retires_armed_claim(
    const std::function<std::string(std::string_view)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [ERROR] /C:/work/child-a/src/main/java/com/example/rtk/A.java:[7,9] cannot find "
      "symbol\n"
      "[child-a] [INFO] Running com.example.rtk.PassAlphaTest\n"
      "stray in-block stdout line\n"
      "[child-a] [INFO] Tests run: 2, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.026 s "
      "-- in com.example.rtk.PassAlphaTest\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i);
  EXPECT_FALSE(rtk::str::contains(o, "stray in-block stdout line"))
      << fmt::format("green-closing block's stdout stays collapsed after arm retires; got:\n{}",
                     o);
  EXPECT_TRUE(rtk::str::contains(o, "cannot find symbol"))
      << fmt::format("the [ERROR] diagnostic line itself survives; got:\n{}", o);
}

TEST(MvnCmd, mvnd_block_entry_retires_armed_claim) {
  assert_block_entry_retires_armed_claim(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_package_block_entry_retires_armed_claim) {
  assert_block_entry_retires_armed_claim(filter_package_daemon);
}

/// An unrelated raw stdout line (another module's, unprefixed) must not
/// disarm a pending continuation claim. Swept through every position.
void assert_raw_stray_does_not_disarm_continuation(
    const std::function<std::string(std::string_view)>& filter) {
  const std::vector<std::string_view> stray = {"stray stdout from another reactor module"};
  size_t n = 0;
  for (const std::vector<std::string_view>& m :
       merges(std::vector<std::string_view>(SWEEP_COMPILE_A.begin(), SWEEP_COMPILE_A.end()),
              stray)) {
    const std::string i = sweep_input(m);
    const std::string o = filter(i);
    EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar") &&
                rtk::str::contains(o, "location: class com.example.rtk.A"))
        << fmt::format("stray at position #{} disarmed the continuation;\ninput:\n{}\noutput:\n{}",
                       n, i, o);
    ++n;
  }
}

TEST(MvnCmd, mvnd_raw_stray_does_not_disarm_continuation) {
  assert_raw_stray_does_not_disarm_continuation(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_package_raw_stray_does_not_disarm_continuation) {
  assert_raw_stray_does_not_disarm_continuation(filter_package_daemon);
}

/// Reviewer blocker (upstream PR #3199, final review round): a
/// `[tag] [WARNING] …` line for a never-established tag must not disarm.
void assert_warning_interloper_does_not_disarm_continuation(
    const std::function<std::string(std::string_view)>& filter) {
  const std::vector<std::string_view> warning_interloper = {
      "[main] [WARNING] connection pool exhausted"};
  size_t n = 0;
  for (const std::vector<std::string_view>& m :
       merges(std::vector<std::string_view>(SWEEP_COMPILE_A.begin(), SWEEP_COMPILE_A.end()),
              warning_interloper)) {
    const std::string i = sweep_input(m);
    const std::string o = filter(i);
    EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar") &&
                rtk::str::contains(o, "location: class com.example.rtk.A"))
        << fmt::format(
               "WARNING interloper at position #{} disarmed the continuation;\ninput:\n{}\n"
               "output:\n{}",
               n, i, o);
    ++n;
  }
}

TEST(MvnCmd, mvnd_warning_interloper_does_not_disarm_continuation) {
  assert_warning_interloper_does_not_disarm_continuation(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_compile_warning_interloper_does_not_disarm_continuation) {
  assert_warning_interloper_does_not_disarm_continuation(filter_compile_daemon);
}

TEST(MvnCmd, mvnd_package_warning_interloper_does_not_disarm_continuation) {
  assert_warning_interloper_does_not_disarm_continuation(filter_package_daemon);
}

TEST(MvnCmd, mvnd_compile_raw_stray_does_not_disarm_continuation) {
  assert_raw_stray_does_not_disarm_continuation(filter_compile_daemon);
}

/// Cold-preclear finding: a `[tag] [ERROR] …` app-log line for a
/// never-established tag reaches an armed lane via `raw_owner`'s fallback
/// with `keyed == false`.
void assert_error_interloper_does_not_disarm_continuation(
    const std::function<std::string(std::string_view)>& filter) {
  const std::vector<std::string_view> error_interloper = {
      "[main] [ERROR] connection pool exhausted"};
  size_t n = 0;
  for (const std::vector<std::string_view>& m :
       merges(std::vector<std::string_view>(SWEEP_COMPILE_A.begin(), SWEEP_COMPILE_A.end()),
              error_interloper)) {
    const std::string i = sweep_input(m);
    const std::string o = filter(i);
    EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar") &&
                rtk::str::contains(o, "location: class com.example.rtk.A"))
        << fmt::format(
               "ERROR interloper at position #{} disarmed the continuation;\ninput:\n{}\n"
               "output:\n{}",
               n, i, o);
    ++n;
  }
}

TEST(MvnCmd, mvnd_error_interloper_does_not_disarm_continuation) {
  assert_error_interloper_does_not_disarm_continuation(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_compile_error_interloper_does_not_disarm_continuation) {
  assert_error_interloper_does_not_disarm_continuation(filter_compile_daemon);
}

TEST(MvnCmd, mvnd_package_error_interloper_does_not_disarm_continuation) {
  assert_error_interloper_does_not_disarm_continuation(filter_package_daemon);
}

/// child-a variant: one class with TWO blank-separated per-test detail
/// blocks (Surefire's multi-failure shape).
inline constexpr std::string_view SWEEP_MULTIFAIL_A_STORAGE[] = {
    "[child-a] [INFO] Running com.example.rtk.MultiFailTest",
    "[child-a] [ERROR] Tests run: 2, Failures: 2, Errors: 0, Skipped: 0, Time elapsed: 0.051 s "
    "<<< FAILURE! -- in com.example.rtk.MultiFailTest",
    "[child-a] [ERROR] com.example.rtk.MultiFailTest.first -- Time elapsed: 0.020 s <<< FAILURE!",
    "org.opentest4j.AssertionFailedError: boomFirst ==> expected: <1> but was: <2>",
    "[child-a] [INFO] ",
    "[child-a] [ERROR] com.example.rtk.MultiFailTest.second -- Time elapsed: 0.030 s <<< FAILURE!",
    "java.lang.IllegalStateException: boomSecond",
    "\tat com.example.rtk.MultiFailTest.second(MultiFailTest.java:30)",
    "[child-a] [INFO] ",
};
inline constexpr std::span<const std::string_view> SWEEP_MULTIFAIL_A = SWEEP_MULTIFAIL_A_STORAGE;

const std::vector<std::string_view>& RAW_STRAY() {
  static const std::vector<std::string_view> value = {"stray stdout from another reactor module"};
  return value;
}

/// Multi-failure class × raw stray, all 10 positions: a raw stray must
/// not disarm `trail_rearm` between detail blocks.
void assert_raw_stray_does_not_disarm_trail_rearm(
    const std::function<std::string(std::string_view)>& filter) {
  size_t n = 0;
  for (const std::vector<std::string_view>& m :
       merges(std::vector<std::string_view>(SWEEP_MULTIFAIL_A.begin(), SWEEP_MULTIFAIL_A.end()),
              RAW_STRAY())) {
    const std::string i = sweep_input(m);
    const std::string o = filter(i);
    EXPECT_TRUE(rtk::str::contains(o, "boomFirst") && rtk::str::contains(o, "boomSecond") &&
                rtk::str::contains(o, "MultiFailTest.first") &&
                rtk::str::contains(o, "MultiFailTest.second") &&
                rtk::str::contains(
                    o, "at com.example.rtk.MultiFailTest.second(MultiFailTest.java:30)"))
        << fmt::format("stray at position #{} broke the multi-failure trail;\ninput:\n{}\n"
                       "output:\n{}",
                       n, i, o);
    ++n;
  }
}

TEST(MvnCmd, mvnd_raw_stray_does_not_disarm_trail_rearm) {
  assert_raw_stray_does_not_disarm_trail_rearm(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_package_raw_stray_does_not_disarm_trail_rearm) {
  assert_raw_stray_does_not_disarm_trail_rearm(filter_package_daemon);
}

/// Drop side of the same claim: with the class capped, the stray must
/// not disarm the *dropping* rearm either.
void assert_raw_stray_does_not_leak_capped_rearm(
    const std::function<std::string(std::string_view, size_t)>& filter) {
  std::vector<std::string_view> m(SWEEP_MULTIFAIL_A.begin(),
                                  SWEEP_MULTIFAIL_A.begin() + 5);
  m.push_back(RAW_STRAY()[0]);
  m.insert(m.end(), SWEEP_MULTIFAIL_A.begin() + 5, SWEEP_MULTIFAIL_A.end());
  const std::string i = sweep_input(m);
  const std::string o = filter(i, 0);
  EXPECT_FALSE(rtk::str::contains(o, "MultiFailTest") || rtk::str::contains(o, "boom"))
      << fmt::format("capped class stays fully dropped across the stray; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "+1 more failing test classes"))
      << fmt::format("capped class still reported in the tail; got:\n{}", o);
}

TEST(MvnCmd, mvnd_raw_stray_does_not_leak_capped_rearm) {
  assert_raw_stray_does_not_leak_capped_rearm(filter_surefire_with_cap_daemon);
}

TEST(MvnCmd, mvnd_package_raw_stray_does_not_leak_capped_rearm) {
  assert_raw_stray_does_not_leak_capped_rearm(filter_package_with_cap_daemon);
}

/// Reviewer blocker (upstream PR #3199, cold review round): a raw BLANK
/// line landing inside a *tagged* lane's failure trail must not be
/// mistaken for that lane's own `[tag] [INFO] ` terminator.
void assert_raw_blank_does_not_terminate_trail(
    const std::function<std::string(std::string_view)>& filter) {
  const std::vector<std::string_view> raw_blank = {""};
  size_t n = 0;
  for (const std::vector<std::string_view>& m :
       merges(std::vector<std::string_view>(SWEEP_FAIL_A.begin(), SWEEP_FAIL_A.end()),
              raw_blank)) {
    const std::string i = sweep_input(m);
    const std::string o = filter(i);
    EXPECT_TRUE(rtk::str::contains(o, "expected: <1> but was: <2>") &&
                rtk::str::contains(
                    o, "ParallelFailTest.reactorDiagnostic(ParallelFailTest.java:10)"))
        << fmt::format("raw blank at position #{} truncated the trail;\ninput:\n{}\noutput:\n{}",
                       n, i, o);
    ++n;
  }
}

TEST(MvnCmd, mvnd_raw_blank_does_not_terminate_trail) {
  assert_raw_blank_does_not_terminate_trail(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_package_raw_blank_does_not_terminate_trail) {
  assert_raw_blank_does_not_terminate_trail(filter_package_daemon);
}

/// Drop side of the same claim: with the class capped (fully dropped), a
/// raw blank inside the trail must not end `drop_trail` mode early.
void assert_raw_blank_does_not_leak_capped_trail(
    const std::function<std::string(std::string_view, size_t)>& filter) {
  // Insert the blank between the assertion message and the user frame
  // — squarely inside the (dropped) trail.
  std::vector<std::string_view> m(SWEEP_FAIL_A.begin(), SWEEP_FAIL_A.begin() + 4);
  m.push_back(std::string_view(""));
  m.insert(m.end(), SWEEP_FAIL_A.begin() + 4, SWEEP_FAIL_A.end());
  const std::string i = sweep_input(m);
  const std::string o = filter(i, 0);
  EXPECT_FALSE(rtk::str::contains(o, "ParallelFailTest") ||
               rtk::str::contains(o, "expected: <1> but was: <2>"))
      << fmt::format("capped class stays fully dropped across the raw blank; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "+1 more failing test classes"))
      << fmt::format("capped class still reported in the tail; got:\n{}", o);
}

TEST(MvnCmd, mvnd_raw_blank_does_not_leak_capped_trail) {
  assert_raw_blank_does_not_leak_capped_trail(filter_surefire_with_cap_daemon);
}

TEST(MvnCmd, mvnd_package_raw_blank_does_not_leak_capped_trail) {
  assert_raw_blank_does_not_leak_capped_trail(filter_package_with_cap_daemon);
}

/// Two modules armed concurrently: raw continuation lines have no unique
/// owner and must be preserved verbatim rather than routed to a guess.
void assert_two_armed_lanes_preserve_continuations(
    const std::function<std::string(std::string_view)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [ERROR] /C:/work/child-a/src/main/java/com/example/rtk/A.java:[7,9] cannot find "
      "symbol\n"
      "[child-b] [ERROR] /C:/work/child-b/src/main/java/com/example/rtk/B.java:[3,5] cannot find "
      "symbol\n"
      "  symbol:   variable bar\n"
      "  location: class com.example.rtk.A\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i);
  EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar") &&
              rtk::str::contains(o, "location: class com.example.rtk.A"))
      << fmt::format("ambiguous continuations preserved verbatim; got:\n{}", o);
}

TEST(MvnCmd, mvnd_two_armed_lanes_preserve_continuations) {
  assert_two_armed_lanes_preserve_continuations(filter_surefire_daemon);
}

TEST(MvnCmd, mvnd_package_two_armed_lanes_preserve_continuations) {
  assert_two_armed_lanes_preserve_continuations(filter_package_daemon);
}

TEST(MvnCmd, mvnd_compile_two_armed_lanes_preserve_continuations) {
  assert_two_armed_lanes_preserve_continuations(filter_compile_daemon);
}

// Full-output regression tests locking the complete filtered output of
// every mvnd fixture, per the repo-prescribed fixture pattern.

TEST(MvnCmd, mvnd_reactor_pass_full_output) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_reactor_pass_raw.txt");
  const std::string expected = rtk::test::fixture("tests/fixtures/mvnd_reactor_pass_expected.txt");
  EXPECT_EQ(filter_package(i, true), expected);
}

TEST(MvnCmd, mvnd_test_fail_full_output) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_test_fail_raw.txt");
  const std::string expected = rtk::test::fixture("tests/fixtures/mvnd_test_fail_expected.txt");
  EXPECT_EQ(filter_surefire(i, true), expected);
}

TEST(MvnCmd, mvnd_parallel_reactor_fail_full_output) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_reactor_fail_raw.txt");
  const std::string expected = rtk::test::fixture("tests/fixtures/mvnd_reactor_fail_expected.txt");
  EXPECT_EQ(filter_surefire(i, true), expected);
}

TEST(MvnCmd, mvnd_compile_error_full_output) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_compile_error_raw.txt");
  const std::string expected =
      rtk::test::fixture("tests/fixtures/mvnd_compile_error_expected.txt");
  EXPECT_EQ(filter_compile(i, true), expected);
}

/// `mvnd compile` on a syntax error (exit code 1): compile diagnostics
/// (file, coordinates, message) survive the compile filter.
TEST(MvnCmd, mvnd_compile_error_preserves_diagnostics) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_compile_error_raw.txt");
  const std::string o = filter_compile(i, true);
  EXPECT_TRUE(rtk::str::contains(o, "Calc.java:[5,21] ';' expected"));
  EXPECT_TRUE(rtk::str::contains(o, "[INFO] BUILD FAILURE"));
  EXPECT_TRUE(rtk::str::contains(o, "[ERROR] Failed to execute goal"));
  EXPECT_FALSE(rtk::str::contains(o, "Processing build on daemon"));
  EXPECT_FALSE(rtk::str::contains(o, "BuildTimeEventSpy"));
}

TEST(MvnCmd, mvnd_compile_error_savings) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvnd_compile_error_raw.txt");
  const std::string o = filter_compile(i, true);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 60.0) << fmt::format("expected >=60% savings, got {:.1f}%", savings);
}

// ── Surefire filter ──────────────────────────────────────────────────────

TEST(MvnCmd, filter_surefire_pass_output_compact) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_test_pass_slice_raw.txt");
  const std::string o = filter_surefire(i, false);
  // Passing fixture has 5 close lines; all should be dropped (no per-class line in output).
  EXPECT_FALSE(rtk::str::contains(o, "Running org.apache.commons.cli.help.UtilTest"));
  EXPECT_FALSE(rtk::str::contains(o, "Time elapsed: 1.023 s -- in"));
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 50.0) << fmt::format("pass-fixture savings >=50%, got {:.1f}%", savings);
}

TEST(MvnCmd, filter_surefire_fail_keeps_signal) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_test_fail_slice_raw.txt");
  const std::string o = filter_surefire(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "BUILD FAILURE"));
  EXPECT_TRUE(rtk::str::contains(o, "Failures: 1"));
}

TEST(MvnCmd, surefire_drops_passing_block) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_test_pass_slice_raw.txt");
  const std::string o = filter_surefire(i, false);
  EXPECT_FALSE(rtk::str::contains(o, "at org.junit."))
      << fmt::format("framework frames stripped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "Running org.apache.commons.cli.ConverterTests"))
      << fmt::format("passing-test Running line dropped; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "BUILD SUCCESS")) << fmt::format("footer preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "Tests run: 977, Failures: 0"))
      << fmt::format("aggregate preserved; got:\n{}", o);
}

TEST(MvnCmd, surefire_preserves_failing_signal) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_test_fail_slice_raw.txt");
  const std::string o = filter_surefire(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "Failures: 1"))
      << fmt::format("failing aggregate preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "AssertionFailedError"))
      << fmt::format("exception class preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "at org.apache.commons.cli.RtkInducedFailTest.rtkInducedFailure"))
      << fmt::format("user-code frame preserved; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "at org.junit."))
      << fmt::format("framework frames stripped in failing block; got:\n{}", o);
}

/// 2.x compat: CLOSE regex must still match the single-dash separator emitted
/// by Surefire 2.x. Locks the `--?` regex against accidental tightening.
TEST(MvnCmd, surefire_matches_legacy_2x_close_line) {
  const std::string i =
      "[INFO] -----< x >-----\n[INFO] Running x.Foo\n[INFO] Tests run: 3, Failures: 0, Errors: "
      "0, Skipped: 0, Time elapsed: 0.123 s - in x.Foo\n[INFO] BUILD SUCCESS\n";
  const std::string o = filter_surefire(i, false);
  // CLOSE matched → passing block dropped silently.
  EXPECT_FALSE(rtk::str::contains(o, "Running x.Foo"))
      << fmt::format("2.x ` - in ` close-line matched; passing block dropped; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "BUILD SUCCESS")) << fmt::format("footer preserved; got:\n{}", o);
}

/// 3.x WARNING-prefixed close line (class with only skipped tests) must
/// match CLOSE so the block is dropped (no failures, no errors).
TEST(MvnCmd, surefire_matches_warning_skipped_close_line) {
  const std::string i =
      "[INFO] -----< x >-----\n[INFO] Running x.Skip\n[WARNING] Tests run: 5, Failures: 0, "
      "Errors: 0, Skipped: 5, Time elapsed: 0.010 s -- in x.Skip\n[INFO] BUILD SUCCESS\n";
  const std::string o = filter_surefire(i, false);
  EXPECT_FALSE(rtk::str::contains(o, "Running x.Skip"))
      << fmt::format("[WARNING] close-line matched; block dropped; got:\n{}", o);
}

/// 3.x failure-trail: after a CLOSE with `<<< FAILURE!`, the exception
/// class and user-code frames Surefire emits *outside* the block must be
/// preserved until the next blank line.
TEST(MvnCmd, surefire_preserves_3x_failure_trail) {
  const std::string i =
      "[INFO] -----< x >-----\n"
      "[INFO] Running x.Foo\n"
      "[ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.033 s <<< "
      "FAILURE! -- in x.Foo\n"
      "[ERROR] x.Foo.bar -- Time elapsed: 0.025 s <<< FAILURE!\n"
      "org.opentest4j.AssertionFailedError: expected: <a> but was: <b>\n"
      "\tat x.Foo.bar(Foo.java:25)\n"
      "\tat org.junit.jupiter.api.Assertions.assertEquals(Assertions.java:1)\n"
      "\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "AssertionFailedError"))
      << fmt::format("exception preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "at x.Foo.bar"))
      << fmt::format("user frame preserved; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "at org.junit."))
      << fmt::format("framework frame stripped in trail; got:\n{}", o);
}

// ── Multi-failure class (trail re-arm) ──────────────────────────────────

/// Surefire 3.x emits one blank-separated detail block per failing test
/// under a single CLOSE line.
TEST(MvnCmd, surefire_keeps_all_failures_in_multi_failure_class) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_test_multifail_slice_raw.txt");
  const std::string o = filter_surefire(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "AssertionFailedError: failOne: addition should equal five"))
      << fmt::format("first failure message preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "IllegalStateException: failTwo: induced error"))
      << fmt::format("second failure (ERROR! subline) message preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "at com.example.rtk.CalcTest.failOne(CalcTest.java:12)"))
      << fmt::format("first user frame preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "at com.example.rtk.CalcTest.failTwo(CalcTest.java:17)"))
      << fmt::format("second user frame preserved; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "at org.junit."))
      << fmt::format("junit frames stripped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "at java.base/"))
      << fmt::format("jdk frames stripped; got:\n{}", o);
}

/// Same multi-failure fixture through `filter_package` (drift guard —
/// the install/verify route shares `SurefireBlock` and must not diverge).
TEST(MvnCmd, package_keeps_all_failures_in_multi_failure_class) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_test_multifail_slice_raw.txt");
  const std::string o = filter_package(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "AssertionFailedError: failOne: addition should equal five"))
      << fmt::format("first failure message preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "IllegalStateException: failTwo: induced error"))
      << fmt::format("second failure message preserved; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "at org.junit."))
      << fmt::format("junit frames stripped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "at java.base/"))
      << fmt::format("jdk frames stripped; got:\n{}", o);
}

/// A capped (dropped) multi-failure class must drop **all** its per-test
/// blocks — the re-arm inherits the drop decision.
TEST(MvnCmd, surefire_drop_failing_drops_all_sublines_of_capped_class) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[INFO] -----< x >-----\n"
      "[INFO] Running x.FailA\n"
      "[ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.011 s <<< "
      "FAILURE! -- in x.FailA\n"
      "[ERROR] x.FailA.one -- Time elapsed: 0.010 s <<< FAILURE!\n"
      "org.opentest4j.AssertionFailedError: boomA\n"
      "\tat x.FailA.one(FailA.java:10)\n"
      "\n"
      "[INFO] Running x.MultiFail\n"
      "[ERROR] Tests run: 2, Failures: 1, Errors: 1, Skipped: 0, Time elapsed: 0.051 s <<< "
      "FAILURE! -- in x.MultiFail\n"
      "[ERROR] x.MultiFail.first -- Time elapsed: 0.020 s <<< FAILURE!\n"
      "org.opentest4j.AssertionFailedError: boomFirst\n"
      "\tat x.MultiFail.first(MultiFail.java:20)\n"
      "\n"
      "[ERROR] x.MultiFail.second -- Time elapsed: 0.030 s <<< ERROR!\n"
      "java.lang.IllegalStateException: boomSecond\n"
      "\tat x.MultiFail.second(MultiFail.java:30)\n"
      "\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = detail::filter_surefire_with_cap(i, 1, false);

  EXPECT_TRUE(rtk::str::contains(o, "boomA")) << fmt::format("first class kept; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "Running x.MultiFail") || rtk::str::contains(o, "boomFirst"))
      << fmt::format("capped class first block dropped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "x.MultiFail.second") || rtk::str::contains(o, "boomSecond"))
      << fmt::format("capped class second per-test block dropped (re-arm inherits drop); got:\n{}",
                     o);
  EXPECT_TRUE(rtk::str::contains(o, "… +1 more failing test classes"))
      << fmt::format("tail counts one class, not one per failure; got:\n{}", o);
}

/// A non-subline line (`[INFO] Results:`) immediately after a trail blank
/// must disarm the re-arm and be kept normally by the outside-block list.
TEST(MvnCmd, surefire_rearm_disarms_at_results_boundary) {
  const std::string i =
      "[INFO] -----< x >-----\n"
      "[INFO] Running x.MultiFail\n"
      "[ERROR] Tests run: 2, Failures: 2, Errors: 0, Skipped: 0, Time elapsed: 0.051 s <<< "
      "FAILURE! -- in x.MultiFail\n"
      "[ERROR] x.MultiFail.first -- Time elapsed: 0.020 s <<< FAILURE!\n"
      "org.opentest4j.AssertionFailedError: boomFirst\n"
      "\n"
      "[ERROR] x.MultiFail.second -- Time elapsed: 0.030 s <<< FAILURE!\n"
      "org.opentest4j.AssertionFailedError: boomSecond\n"
      "\n"
      "[INFO] Results:\n"
      "[ERROR] Tests run: 2, Failures: 2, Errors: 0, Skipped: 0\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "boomSecond")) << fmt::format("second block kept; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "[INFO] Results:"))
      << fmt::format("Results boundary disarms re-arm and is kept; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "[ERROR] Tests run: 2, Failures: 2"))
      << fmt::format("aggregate kept; got:\n{}", o);
}

/// Double blank between per-test blocks: stay armed across the extra
/// blank, still re-enter the trail — and no spurious blank lines leak.
TEST(MvnCmd, surefire_tolerates_double_blank_between_failure_blocks) {
  const std::string i =
      "[INFO] -----< x >-----\n"
      "[INFO] Running x.MultiFail\n"
      "[ERROR] Tests run: 2, Failures: 2, Errors: 0, Skipped: 0, Time elapsed: 0.051 s <<< "
      "FAILURE! -- in x.MultiFail\n"
      "[ERROR] x.MultiFail.first -- Time elapsed: 0.020 s <<< FAILURE!\n"
      "org.opentest4j.AssertionFailedError: boomFirst\n"
      "\n"
      "\n"
      "[ERROR] x.MultiFail.second -- Time elapsed: 0.030 s <<< FAILURE!\n"
      "org.opentest4j.AssertionFailedError: boomSecond\n"
      "\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "boomFirst")) << fmt::format("first block kept; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "boomSecond"))
      << fmt::format("second block re-enters trail across double blank; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "\n\n\n"))
      << fmt::format("no spurious blank lines leak; got:\n{}", rtk::str::debug(o));
}

/// Byte-exact pin of the single-failure path: the re-arm machinery must
/// not change output for single-failure fixtures.
TEST(MvnCmd, surefire_single_failure_output_unchanged) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_test_fail_slice_raw.txt");
  const std::string o = filter_surefire(i, false);
  const std::string expected =
      "[INFO] Scanning for projects...\n"
      "[INFO] ----------------------< commons-cli:commons-cli >-----------------------\n"
      "[INFO] Building Apache Commons CLI 1.11.1-SNAPSHOT\n"
      "[INFO] Running org.apache.commons.cli.RtkInducedFailTest\n"
      "[ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.033 s <<< "
      "FAILURE! -- in org.apache.commons.cli.RtkInducedFailTest\n"
      "[ERROR] org.apache.commons.cli.RtkInducedFailTest.rtkInducedFailure -- Time elapsed: 0.025 "
      "s <<< FAILURE!\n"
      "org.opentest4j.AssertionFailedError: expected: <expected> but was: <actual>\n"
      "\tat org.apache.commons.cli.RtkInducedFailTest.rtkInducedFailure(RtkInducedFailTest.java:"
      "25)\n"
      "\n"
      "[INFO] Results:\n"
      "[ERROR] Failures:\n"
      "[ERROR]   RtkInducedFailTest.rtkInducedFailure:25 expected: <expected> but was: <actual>\n"
      "[ERROR] Tests run: 978, Failures: 1, Errors: 0, Skipped: 61\n"
      "[INFO] BUILD FAILURE\n"
      "[INFO] Total time:  01:05 min\n"
      "[INFO] Finished at: 2026-05-21T14:57:09Z\n"
      "[ERROR] Failed to execute goal "
      "org.apache.maven.plugins:maven-surefire-plugin:3.5.5:test (default-test) on project "
      "commons-cli: There are test failures.\n";
  EXPECT_EQ(o, expected) << "single-failure output must be byte-identical";
}

/// Savings on the multifail slice. Threshold is low by design: the slice
/// is nearly all kept failure signal.
TEST(MvnCmd, savings_mvn_test_multifail_slice) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_test_multifail_slice_raw.txt");
  const std::string o = filter_surefire(i, false);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 30.0)
      << fmt::format(
             "multifail slice ≥30% savings (dense failure-signal fixture), got {:.1f}%", savings);
}

/// Non-quiet runs must strip the post-failure help boilerplate the same
/// way `filter_quiet` does, while keeping the `Failed to execute goal`
/// terminator (signal).
TEST(MvnCmd, surefire_drops_help_boilerplate_in_nonquiet_mode) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_test_multifail_slice_raw.txt");
  const std::string o = filter_surefire(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "[ERROR] Failed to execute goal"))
      << fmt::format("goal terminator kept; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "[Help 1]"))
      << fmt::format("help link stripped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "Re-run Maven"))
      << fmt::format("re-run hint stripped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "To see the full stack trace"))
      << fmt::format("stack-trace hint stripped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "See dump files"))
      << fmt::format("dump-file pointer stripped; got:\n{}", o);
  for (std::string_view l : rtk::str::lines(o)) {
    EXPECT_FALSE(rtk::str::trim_end(l) == "[ERROR]")
        << fmt::format("bare [ERROR] dividers stripped; got:\n{}", o);
  }
}

/// CLOSE regex accepts a `<<< ERROR!` marker (defensive — Surefire 3.5.5
/// emits `<<< FAILURE!` even for errors-only classes).
TEST(MvnCmd, close_line_matches_error_marker) {
  const std::string line =
      "[ERROR] Tests run: 1, Failures: 0, Errors: 1, Skipped: 0, Time elapsed: 0.006 s <<< "
      "ERROR! -- in com.example.rtk.BoomTest";
  const std::optional<rtk::Captures> caps = CLOSE().captures(line);
  ASSERT_TRUE(caps.has_value()) << "CLOSE must match an ERROR!-marked close line";
  const std::optional<rtk::Match> failures = caps->get(1);
  ASSERT_TRUE(failures.has_value()) << "failures group";
  EXPECT_EQ(failures->as_str(), "0");
  const std::optional<rtk::Match> errors = caps->get(2);
  ASSERT_TRUE(errors.has_value()) << "errors group";
  EXPECT_EQ(errors->as_str(), "1");
}

/// `mvn test` whose compile step fails before Surefire runs must still
/// keep the `[ERROR]` block's indented `symbol:` / `location:` continuation
/// lines.
TEST(MvnCmd, surefire_keeps_compile_continuation_on_test_phase) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_test_compile_fail_slice_raw.txt");
  const std::string o = filter_surefire(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "cannot find symbol"))
      << fmt::format("ERROR line preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar"))
      << fmt::format("indented `symbol:` continuation preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "location: class org.apache.commons.cli.CompileBreaker"))
      << fmt::format("indented `location:` continuation preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "BUILD FAILURE"))
      << fmt::format("footer preserved; got:\n{}", o);
}

/// Regression guard on the package path so the install/verify route does
/// not silently drift the other way after the `filter_surefire` continuation
/// fix.
TEST(MvnCmd, package_still_keeps_compile_error_continuation_after_refactor) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_compile_error_slice_raw.txt");
  const std::string o = filter_package(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "cannot find symbol"))
      << fmt::format("ERROR line preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar"))
      << fmt::format("indented `symbol:` continuation preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "location: class org.apache.commons.cli.CompileBreaker"))
      << fmt::format("indented `location:` continuation preserved; got:\n{}", o);
}

/// Reviewer follow-up (upstream PR #3199, final review round): the
/// `FILE_COORD` arming guard is scoped to *tagged* (mvnd module) lanes
/// only.
void assert_root_lane_arms_broadly_without_file_coord(
    const std::function<std::string(std::string_view)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[ERROR] Internal error: java.lang.IllegalStateException: broken plugin\n"
      "  at com.example.PluginImpl.run(PluginImpl.java:42)\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i);
  EXPECT_TRUE(rtk::str::contains(o, "Internal error: java.lang.IllegalStateException"))
      << fmt::format("the ERROR line itself survives; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "at com.example.PluginImpl.run(PluginImpl.java:42)"))
      << fmt::format(
             "root lane arms broadly (pre-PR behavior), so the raw continuation survives; got:\n{}",
             o);
}

TEST(MvnCmd, surefire_root_lane_arms_broadly_without_file_coord) {
  assert_root_lane_arms_broadly_without_file_coord(filter_surefire_plain);
}

TEST(MvnCmd, compile_root_lane_arms_broadly_without_file_coord) {
  assert_root_lane_arms_broadly_without_file_coord(filter_compile_plain);
}

TEST(MvnCmd, package_root_lane_arms_broadly_without_file_coord) {
  assert_root_lane_arms_broadly_without_file_coord(filter_package_plain);
}

TEST(MvnCmd, surefire_keeps_module_banner) {
  const std::string i =
      "[INFO] Scanning for projects...\n[INFO] -----< com.example:myapp >-----\n[INFO] BUILD "
      "SUCCESS\n";
  const std::string o = filter_surefire(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "-----< com.example:myapp >-----"));
}

/// Production must ship raw `Time elapsed` and `Total time` durations
/// untouched.
TEST(MvnCmd, surefire_preserves_real_durations) {
  const std::string i =
      "[INFO] -----< x >-----\n[INFO] Running x.Foo\n[ERROR] Tests run: 1, Failures: 1, Errors: "
      "0, Skipped: 0, Time elapsed: 2.341 s <<< FAILURE! - in x.Foo\n[INFO] BUILD FAILURE\n"
      "[INFO] Total time:  4.567 s\n";
  const std::string o = filter_surefire(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "2.341 s"))
      << fmt::format("raw close-line duration preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "Total time:  4.567 s"))
      << fmt::format("raw total time preserved; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "Time elapsed: T s"))
      << fmt::format("no normalisation in production; got:\n{}", o);
}

TEST(MvnCmd, footer_guard_french_passthrough) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_locale_fr_raw.txt");
  const std::string o = filter_surefire(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "BUILD ÉCHEC"))
      << fmt::format("footer-guard must pass through non-English output; got:\n{}", o);
  // Confirm we did NOT filter — input length preserved (modulo ANSI strip, which is a no-op here)
  EXPECT_EQ(rtk::str::lines(o).size(), rtk::str::lines(i).size())
      << "footer-guard returns raw input";
}

TEST(MvnCmd, footer_guard_no_pom_passthrough) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_no_pom_raw.txt");
  const std::string o = filter_surefire(i, false);
  // No BUILD footer → passthrough; user sees the `[ERROR] no POM` line.
  EXPECT_TRUE(rtk::str::contains(o, "there is no POM"))
      << fmt::format("no-pom error preserved; got:\n{}", o);
}

// ── CRLF line-ending compatibility ──────────────────────────────────────

/// `str::lines()` strips single `\r\n` pairs entirely, so real Maven CRLF
/// output filters cleanly.
TEST(MvnCmd, surefire_handles_crlf_line_endings) {
  const std::string i_lf = rtk::str::replace(
      rtk::test::fixture("tests/fixtures/mvn_test_pass_slice_raw.txt"), "\r\n", "\n");
  const std::string o_lf = filter_surefire(i_lf, false);
  const std::string i_crlf = rtk::str::replace(i_lf, "\n", "\r\n");
  const std::string o_crlf = filter_surefire(i_crlf, false);
  EXPECT_EQ(o_lf, rtk::str::replace(o_crlf, "\r\n", "\n"))
      << "CRLF filtered output must match LF (modulo line endings)";
}

TEST(MvnCmd, package_handles_crlf_line_endings) {
  const std::string i_lf =
      rtk::str::replace(rtk::test::fixture("tests/fixtures/mvn_install_slice_raw.txt"), "\r\n", "\n");
  const std::string o_lf = filter_package(i_lf, false);
  const std::string i_crlf = rtk::str::replace(i_lf, "\n", "\r\n");
  const std::string o_crlf = filter_package(i_crlf, false);
  EXPECT_EQ(o_lf, rtk::str::replace(o_crlf, "\r\n", "\n"))
      << "CRLF filtered output must match LF (modulo line endings)";
}

TEST(MvnCmd, compile_handles_crlf_line_endings) {
  const std::string i_lf = rtk::str::replace(
      rtk::test::fixture("tests/fixtures/mvnd_compile_error_raw.txt"), "\r\n", "\n");
  const std::string o_lf = filter_compile(i_lf, false);
  const std::string i_crlf = rtk::str::replace(i_lf, "\n", "\r\n");
  const std::string o_crlf = filter_compile(i_crlf, false);
  EXPECT_EQ(o_lf, rtk::str::replace(o_crlf, "\r\n", "\n"))
      << "CRLF filtered output must match LF (modulo line endings)";
}

// ── Cap: failing-class blocks ───────────────────────────────────────────

/// Synthetic fixture with 5 failing classes; with `cap = 3` we expect
/// the first 3 failing blocks emitted in full and a
/// `… +2 more failing test classes` tail.
TEST(MvnCmd, surefire_caps_failing_blocks_emits_tail) {
  std::string i =
      "[INFO] Scanning for projects...\n"
      "[INFO] -----< x >-----\n";
  for (int n = 1; n <= 5; ++n) {
    i += fmt::format(
        "[INFO] Running x.Fail{n}\n"
        "[ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.0{n}1 s <<< "
        "FAILURE! -- in x.Fail{n}\n"
        "[ERROR] x.Fail{n}.bar -- Time elapsed: 0.0{n}0 s <<< FAILURE!\n"
        "org.opentest4j.AssertionFailedError: boom{n}\n"
        "\tat x.Fail{n}.bar(Fail{n}.java:25)\n"
        "\n",
        fmt::arg("n", n));
  }
  i += "[INFO] BUILD FAILURE\n";

  const std::string o = detail::filter_surefire_with_cap(i, 3, false);

  // First 3 blocks emitted with their close lines.
  for (int n = 1; n <= 3; ++n) {
    EXPECT_TRUE(rtk::str::contains(o, fmt::format("Running x.Fail{}", n)))
        << fmt::format("Fail{} kept; got:\n{}", n, o);
    EXPECT_TRUE(rtk::str::contains(o, fmt::format("in x.Fail{}", n)))
        << fmt::format("Fail{} close line kept; got:\n{}", n, o);
  }
  // Blocks 4 and 5 dropped.
  for (int n = 4; n <= 5; ++n) {
    EXPECT_FALSE(rtk::str::contains(o, fmt::format("Running x.Fail{}", n)))
        << fmt::format("Fail{} dropped; got:\n{}", n, o);
    EXPECT_FALSE(rtk::str::contains(o, fmt::format("AssertionFailedError: boom{}", n)))
        << fmt::format("Fail{} exception dropped; got:\n{}", n, o);
  }
  EXPECT_TRUE(rtk::str::contains(o, "… +2 more failing test classes"))
      << fmt::format("tail emitted; got:\n{}", o);
}

/// Cap of 0 means summary-only (core cap policy): no failing-class blocks
/// emitted, tail still counts every dropped class.
TEST(MvnCmd, surefire_cap_zero_emits_summary_only) {
  std::string i =
      "[INFO] Scanning for projects...\n"
      "[INFO] -----< x >-----\n";
  for (int n = 1; n <= 5; ++n) {
    i += fmt::format(
        "[INFO] Running x.Fail{n}\n"
        "[ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.0{n}1 s <<< "
        "FAILURE! -- in x.Fail{n}\n"
        "\n",
        fmt::arg("n", n));
  }
  i += "[INFO] BUILD FAILURE\n";
  const std::string o = detail::filter_surefire_with_cap(i, 0, false);
  for (int n = 1; n <= 5; ++n) {
    EXPECT_FALSE(rtk::str::contains(o, fmt::format("Running x.Fail{}", n)))
        << fmt::format("Fail{} dropped under cap=0; got:\n{}", n, o);
  }
  EXPECT_TRUE(rtk::str::contains(o, "+5 more failing test classes"))
      << fmt::format("tail counts all 5 under cap=0; got:\n{}", o);
}

/// `[ERROR] Failures:` summary block cap: with N>cap entries, expect the
/// first `cap` entries plus a `\n… +(N-cap) more failures\n` tail
/// emitted before the aggregate `[ERROR] Tests run:` line.
TEST(MvnCmd, failures_summary_block_is_capped) {
  std::string i =
      "[INFO] -----< x >-----\n"
      "[INFO] Results:\n"
      "[INFO]\n"
      "[ERROR] Failures:\n";
  for (int n = 1; n <= 5; ++n) {
    i += fmt::format("[ERROR]   ClassA.test{n}:25 expected: <a> but was: <b{n}>\n",
                     fmt::arg("n", n));
  }
  i +=
      "[INFO]\n"
      "[ERROR] Tests run: 100, Failures: 5, Errors: 0, Skipped: 0\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = detail::filter_surefire_with_cap(i, 3, false);

  // First 3 entries kept.
  for (int n = 1; n <= 3; ++n) {
    EXPECT_TRUE(rtk::str::contains(o, fmt::format("ClassA.test{}:25", n)))
        << fmt::format("entry {} kept; got:\n{}", n, o);
  }
  // Entries 4-5 dropped.
  for (int n = 4; n <= 5; ++n) {
    EXPECT_FALSE(rtk::str::contains(o, fmt::format("ClassA.test{}:25", n)))
        << fmt::format("entry {} dropped; got:\n{}", n, o);
  }
  // Tail emitted before aggregate.
  const std::optional<size_t> tail_idx = rtk::str::find(o, "… +2 more failures");
  ASSERT_TRUE(tail_idx.has_value()) << fmt::format("tail must appear; got:\n{}", o);
  const std::optional<size_t> agg_idx = rtk::str::find(o, "[ERROR] Tests run: 100");
  ASSERT_TRUE(agg_idx.has_value()) << fmt::format("aggregate must appear; got:\n{}", o);
  EXPECT_TRUE(*tail_idx < *agg_idx) << fmt::format(
      "tail must precede aggregate; tail@{} agg@{}; got:\n{}", *tail_idx, *agg_idx, o);
}

// ── Multi-module reactor summary ────────────────────────────────────────

/// `mvn install` on a multi-module reactor build that passes everywhere
/// must preserve the `Reactor Summary for <root>` header and the per-module
/// `[INFO] foo ...... SUCCESS [ 1.234 s]` rows.
TEST(MvnCmd, reactor_summary_kept_on_multi_module_pass) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_reactor_pass_slice_raw.txt");
  const std::string o = filter_package(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "Reactor Summary for multi-module-skeleton"))
      << fmt::format("reactor summary header preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(
      o, "[INFO] child-a ............................................ SUCCESS"))
      << fmt::format("per-module SUCCESS row preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(
      o, "[INFO] child-b ............................................ SUCCESS"))
      << fmt::format("second per-module SUCCESS row preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "BUILD SUCCESS")) << fmt::format("footer preserved; got:\n{}", o);
}

/// `mvn install` on a multi-module reactor build where one module fails
/// must preserve the Reactor Summary with the `FAILURE` row plus the
/// `[ERROR] Failed to execute goal …` terminator.
TEST(MvnCmd, reactor_summary_kept_on_multi_module_fail) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_reactor_fail_slice_raw.txt");
  const std::string o = filter_package(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "Reactor Summary for multi-module-skeleton"))
      << fmt::format("reactor summary header preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "child-a ............................................ SUCCESS"))
      << fmt::format("successful module row preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "child-b ............................................ FAILURE"))
      << fmt::format("failing module row preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "BUILD FAILURE")) << fmt::format("footer preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "[ERROR] Failed to execute goal"))
      << fmt::format("goal terminator preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "mvn <args> -rf :child-b"))
      << fmt::format("resume hint preserved (actionable signal); got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "[Help 1]"))
      << fmt::format("help boilerplate stripped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "Re-run Maven"))
      << fmt::format("re-run hint stripped; got:\n{}", o);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 30.0)
      << fmt::format("reactor-fail slice savings >=30% (short fixture); got {:.1f}%", savings);
}

// ── Compile filter ──────────────────────────────────────────────────────

TEST(MvnCmd, filter_compile_error_compact) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_compile_error_slice_raw.txt");
  const std::string o = filter_compile(i, false);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 30.0)
      << fmt::format("compile-error fixture is small; >=30% savings, got {:.1f}%", savings);
}

TEST(MvnCmd, compile_preserves_error_continuation) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_compile_error_slice_raw.txt");
  const std::string o = filter_compile(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "cannot find symbol")) << "ERROR line preserved";
  EXPECT_TRUE(rtk::str::contains(o, "symbol:   variable bar"))
      << "indented continuation preserved";
  EXPECT_TRUE(rtk::str::contains(o, "BUILD FAILURE")) << "footer preserved";
  EXPECT_FALSE(rtk::str::contains(o, "[Help 1]"))
      << fmt::format("help boilerplate stripped in compile path; got:\n{}", o);
}

TEST(MvnCmd, compile_dedupes_warnings) {
  const std::string i =
      "[INFO] -----< x >-----\n"
      "[WARNING] /a.java:[1,2] uses deprecated API\n"
      "[WARNING] /b.java:[3,4] uses deprecated API\n"
      "[WARNING] /a.java:[5,6] unchecked cast\n"
      "[INFO] BUILD SUCCESS\n";
  const std::string o = filter_compile(i, false);
  const size_t warns = rtk::str::matches_count(o, "[WARNING]");
  EXPECT_EQ(warns, 2u) << fmt::format("dedup by normalised message; got:\n{}", o);
}

// ── Package filter ──────────────────────────────────────────────────────

TEST(MvnCmd, filter_package_install_compact) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_install_slice_raw.txt");
  const std::string o = filter_package(i, false);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 50.0) << fmt::format("install-slice savings >=50%, got {:.1f}%", savings);
}

TEST(MvnCmd, package_keeps_install_lines) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_install_slice_raw.txt");
  const std::string o = filter_package(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "Installing")) << fmt::format("install line preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "Building jar:"))
      << fmt::format("jar line preserved; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "at org.junit."))
      << fmt::format("framework frames stripped; got:\n{}", o);
}

// ── Token-savings (FULL gzipped fixtures) ───────────────────────────────

TEST(MvnCmd, DISABLED_print_savings_summary) {
  const std::string pf =
      gunzip(fixture_bytes("tests/fixtures/mvn_test_pass_full_raw.txt.gz"));
  const std::string pf_out = filter_surefire(pf, false);
  const size_t pf_in_tok = count_tokens(pf);
  const size_t pf_out_tok = count_tokens(pf_out);
  const double pf_s =
      100.0 - (static_cast<double>(pf_out_tok) / static_cast<double>(pf_in_tok) * 100.0);
  fmt::print("mvn_test_pass_full: {} -> {} tokens ({:.1f}% savings)\n", pf_in_tok, pf_out_tok,
             pf_s);

  const std::string inst =
      gunzip(fixture_bytes("tests/fixtures/mvn_install_full_raw.txt.gz"));
  const std::string inst_out = filter_package(inst, false);
  const size_t inst_in_tok = count_tokens(inst);
  const size_t inst_out_tok = count_tokens(inst_out);
  const double inst_s =
      100.0 - (static_cast<double>(inst_out_tok) / static_cast<double>(inst_in_tok) * 100.0);
  fmt::print("mvn_install_full:   {} -> {} tokens ({:.1f}% savings)\n", inst_in_tok, inst_out_tok,
             inst_s);
}

TEST(MvnCmd, savings_mvn_test_pass_full) {
  const std::string bytes = fixture_bytes("tests/fixtures/mvn_test_pass_full_raw.txt.gz");
  const std::string i = gunzip(bytes);
  const std::string o = filter_surefire(i, false);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 90.0) << fmt::format(
      "mvn test ≥90% savings on full fixture, got {:.1f}% (raw={} tok, filtered={} tok)", savings,
      count_tokens(i), count_tokens(o));
}

TEST(MvnCmd, savings_mvn_install_full) {
  const std::string bytes = fixture_bytes("tests/fixtures/mvn_install_full_raw.txt.gz");
  const std::string i = gunzip(bytes);
  const std::string o = filter_package(i, false);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 85.0) << fmt::format(
      "mvn install ≥85% savings on full fixture, got {:.1f}% (raw={} tok, filtered={} tok)",
      savings, count_tokens(i), count_tokens(o));
}

// ── Quiet mode (`mvn -q`) ───────────────────────────────────────────────

TEST(MvnCmd, quiet_detects_short_flag) {
  EXPECT_TRUE(detail::is_quiet(s({"-q", "test"})));
  EXPECT_TRUE(detail::is_quiet(s({"test", "-q"})));
  EXPECT_TRUE(detail::is_quiet(s({"-B", "-q", "-DskipFoo", "install"})));
}

TEST(MvnCmd, quiet_detects_long_flag) { EXPECT_TRUE(detail::is_quiet(s({"--quiet", "test"}))); }

/// Verified against Maven 3.9.16: `mvn -quiet validate` runs quiet, so the
/// single-dash spelling of a long option is the option. Case is not folded.
TEST(MvnCmd, quiet_detects_single_dash_long_flag) {
  EXPECT_TRUE(detail::is_quiet(s({"-quiet", "test"})));
}

TEST(MvnCmd, quiet_does_not_match_unrelated_flags) {
  EXPECT_FALSE(detail::is_quiet(s({"-Q", "test"})));
  EXPECT_FALSE(detail::is_quiet(s({"--QUIET", "test"})));
  EXPECT_FALSE(detail::is_quiet(s({"-B", "test"})));
}

/// Green `mvn -q test` emits zero bytes; filter must return empty.
TEST(MvnCmd, quiet_green_run_is_empty) {
  EXPECT_EQ(filter_quiet("", false), "");
  EXPECT_EQ(filter_quiet("   \n\n  \n", false), "");
}

/// Failure under `-q`: keep close-line, exception, user frame, summary,
/// goal terminator. Drop framework frames + help boilerplate block.
TEST(MvnCmd, quiet_fail_strips_framework_and_boilerplate) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_quiet_fail_raw.txt");
  const std::string o = filter_quiet(i, false);

  // Kept: failure signal.
  EXPECT_TRUE(rtk::str::contains(o, "Tests run: 1, Failures: 1, Errors: 0, Skipped: 0"))
      << fmt::format("close-line preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "AssertionFailedError"))
      << fmt::format("exception class preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "at x.FailTest.this_will_fail"))
      << fmt::format("user-code frame preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "[ERROR] Failures:"))
      << fmt::format("failure summary header preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "[ERROR] Tests run: 6, Failures: 1, Errors: 0, Skipped: 0"))
      << fmt::format("aggregate preserved; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "[ERROR] Failed to execute goal"))
      << fmt::format("goal terminator preserved; got:\n{}", o);

  // Dropped: framework frames.
  EXPECT_FALSE(rtk::str::contains(o, "at org.junit."))
      << fmt::format("junit frame stripped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "at java.base/"))
      << fmt::format("java.base frame stripped; got:\n{}", o);

  // Dropped: help boilerplate.
  EXPECT_FALSE(rtk::str::contains(o, "To see the full stack trace"))
      << fmt::format("help boilerplate stripped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "[Help 1] http"))
      << fmt::format("help link stripped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "See /tmp/") || rtk::str::contains(o, "See dump files"))
      << fmt::format("log-pointer lines stripped; got:\n{}", o);
}

/// Savings target on the real `mvn -q test` fail fixture.
TEST(MvnCmd, savings_mvn_quiet_fail) {
  const std::string i = rtk::test::fixture("tests/fixtures/mvn_quiet_fail_raw.txt");
  const std::string o = filter_quiet(i, false);
  const double savings =
      100.0 - (static_cast<double>(count_tokens(o)) / static_cast<double>(count_tokens(i)) * 100.0);
  EXPECT_TRUE(savings >= 50.0) << fmt::format(
      "mvn -q fail ≥50% savings, got {:.1f}% (raw={} tok, filtered={} tok)", savings,
      count_tokens(i), count_tokens(o));
}

/// Safety net: if the `[ERROR]` line isn't on the known keep/drop lists,
/// the filter must NOT silently drop it.
TEST(MvnCmd, quiet_unknown_error_line_kept_as_safety_net) {
  const std::string i = "[ERROR] Some unexpected error output we don't classify\n";
  const std::string o = filter_quiet(i, false);
  EXPECT_TRUE(rtk::str::contains(o, "Some unexpected error output"))
      << fmt::format("unclassified ERROR line preserved; got:\n{}", o);
}

// ── split_lane / app-log false-positive lane guard ──────────────────────

/// `[tag] [LEVEL] …` only counts as lane-shaped when the second bracket
/// is a genuine level.
TEST(MvnCmd, split_lane_requires_real_level_in_second_bracket) {
  {
    const auto r = split_lane("[child-a] [INFO] Running com.example.rtk.FooTest", true);
    EXPECT_EQ(r.first, std::optional<std::string_view>("child-a"));
    EXPECT_EQ(r.second, "[INFO] Running com.example.rtk.FooTest");
  }
  {
    const auto r = split_lane("[main] [status] app started", true);
    EXPECT_EQ(r.first, std::nullopt);
    EXPECT_EQ(r.second, "[main] [status] app started");
  }
  {
    const auto r = split_lane("[INFO] plain single-bracket line", true);
    EXPECT_EQ(r.first, std::optional<std::string_view>(""));
    EXPECT_EQ(r.second, "[INFO] plain single-bracket line");
  }
  {
    const auto r = split_lane("at com.example.rtk.FooTest.bar(FooTest.java:1)", true);
    EXPECT_EQ(r.first, std::nullopt);
    EXPECT_EQ(r.second, "at com.example.rtk.FooTest.bar(FooTest.java:1)");
  }
  // Bracket-shaped but not Maven's own `[LEVEL] ...` output and not a
  // real `[tag] [LEVEL]` module line either: raw, not root-keyed.
  {
    const auto r = split_lane("[boom] weird bracket assertion line", true);
    EXPECT_EQ(r.first, std::nullopt);
    EXPECT_EQ(r.second, "[boom] weird bracket assertion line");
  }
  {
    const auto r = split_lane("[1, 2] != [1, 3]", true);
    EXPECT_EQ(r.first, std::nullopt);
    EXPECT_EQ(r.second, "[1, 2] != [1, 3]");
  }
  // No `"] "` substring at all: only Maven's own bare `[LEVEL]` blank
  // root-keys — a bracketed assertion-diff fragment with no `"] "`
  // anywhere is raw, same as the `"] "`-present case above.
  {
    const auto r = split_lane("[INFO]", true);
    EXPECT_EQ(r.first, std::optional<std::string_view>(""));
    EXPECT_EQ(r.second, "[INFO]");
  }
  {
    const auto r = split_lane("[1, 2]", true);
    EXPECT_EQ(r.first, std::nullopt);
    EXPECT_EQ(r.second, "[1, 2]");
  }
  {
    const auto r = split_lane("[boom]", true);
    EXPECT_EQ(r.first, std::nullopt);
    EXPECT_EQ(r.second, "[boom]");
  }
  // Empty tag: `""` is the root lane's reserved key, so `[] [LEVEL] …`
  // must not impersonate root-keyed routing — raw, not `(Some(""), …)`.
  {
    const auto r = split_lane("[] [INFO] started", true);
    EXPECT_EQ(r.first, std::nullopt);
    EXPECT_EQ(r.second, "[] [INFO] started");
  }
  // Tagged blank, no-trailing-space spelling (`[tag] [LEVEL]`, nothing
  // after — `lane_rest_level`'s documented other spelling of the
  // daemon-prefixed trail terminator, alongside `[tag] [LEVEL] `).
  // Pinned so the "both spellings" contract can't rot.
  {
    const auto r = split_lane("[child-a] [INFO]", true);
    EXPECT_EQ(r.first, std::optional<std::string_view>("child-a"));
    EXPECT_EQ(r.second, "[INFO]");
  }
}

// ── daemon gate: plain `mvn` never routes through the lane layer ────────

/// An SLF4J/Logback `[%thread] [%level] %msg` layout produces lines
/// syntactically identical to a real mvnd module line, so plain `mvn` must
/// never reach the lane layer at all.
TEST(MvnCmd, slf4j_thread_tag_does_not_mint_phantom_lane_in_plain_mvn) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[INFO] Running com.example.rtk.MyTest\n"
      "[main] [INFO] Running the widget pipeline\n"
      "[main] [INFO] connecting to db\n"
      "[main] [INFO] connection refused\n"
      "[ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.05 s <<< "
      "FAILURE! -- in com.example.rtk.MyTest\n"
      "[ERROR] com.example.rtk.MyTest.testFoo -- Time elapsed: 0.05 s <<< FAILURE!\n"
      "java.lang.AssertionError: boom\n"
      "\tat com.example.rtk.MyTest.testFoo(MyTest.java:10)\n"
      "\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, false);
  const std::optional<size_t> pipeline = rtk::str::find(o, "Running the widget pipeline");
  ASSERT_TRUE(pipeline.has_value()) << "app-log Running-shaped line kept";
  const std::optional<size_t> db = rtk::str::find(o, "connecting to db");
  ASSERT_TRUE(db.has_value()) << "first context line kept";
  const std::optional<size_t> refused = rtk::str::find(o, "connection refused");
  ASSERT_TRUE(refused.has_value()) << "second context line kept";
  const std::optional<size_t> footer = rtk::str::rfind(o, "BUILD FAILURE");
  ASSERT_TRUE(footer.has_value()) << "footer kept";
  EXPECT_TRUE(*pipeline < *db && *db < *refused && *refused < *footer)
      << fmt::format(
             "context lines stay attached to their failing block, in order, before the footer — "
             "never detached and reordered after it; got:\n{}",
             o);
}

/// Cold-preclear finding (upstream PR #3199, third review round),
/// timestamp probe: a `[timestamp] [LEVEL] …` layout is exactly as
/// lane-shaped as an SLF4J thread tag.
TEST(MvnCmd, timestamp_tag_does_not_mint_phantom_lanes_in_plain_mvn) {
  std::string i = "[INFO] Scanning for projects...\n";
  for (int n = 0; n < 300; ++n) {
    i += fmt::format("[2026-08-29 10:00:00] [INFO] Building segment {}\n", n);
  }
  i += "[INFO] BUILD SUCCESS\n";
  const std::string o = filter_surefire(i, false);
  EXPECT_FALSE(rtk::str::contains(o, "Building segment"))
      << fmt::format(
             "timestamp-tagged app log lines are dropped, exactly like base (none match any "
             "keep-list pattern); got:\n{}",
             o);
}

/// Cold-preclear finding #2 (upstream PR #3199, third review round): a
/// module whose *only* failures are integration-test (Failsafe) ones —
/// never Surefire — must still get a fresh budget for its own summary.
TEST(MvnCmd, failsafe_only_module_gets_fresh_budget_via_phase_marker) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] --- surefire:3.5.5:test (default-test) @ child-a ---\n"
      "[child-a] [INFO] Running com.example.rtk.AMultiFailTest\n"
      "[child-a] [ERROR] Tests run: 3, Failures: 3, Errors: 0, Skipped: 0, Time elapsed: 0.05 s "
      "<<< FAILURE! -- in com.example.rtk.AMultiFailTest\n"
      "[child-a] [ERROR] com.example.rtk.AMultiFailTest.one -- Time elapsed: 0.02 s <<< FAILURE!\n"
      "java.lang.AssertionError: a1 boom\n"
      "\tat com.example.rtk.AMultiFailTest.one(AMultiFailTest.java:10)\n"
      "[child-a] [INFO] \n"
      "[child-a] [ERROR] com.example.rtk.AMultiFailTest.two -- Time elapsed: 0.02 s <<< FAILURE!\n"
      "java.lang.AssertionError: a2 boom\n"
      "\tat com.example.rtk.AMultiFailTest.two(AMultiFailTest.java:20)\n"
      "[child-a] [INFO] \n"
      "[child-a] [ERROR] com.example.rtk.AMultiFailTest.three -- Time elapsed: 0.02 s <<< "
      "FAILURE!\n"
      "java.lang.AssertionError: a3 boom\n"
      "\tat com.example.rtk.AMultiFailTest.three(AMultiFailTest.java:30)\n"
      "[child-a] [INFO] \n"
      "[child-a] [INFO] Results:\n"
      "[child-a] [ERROR] Failures: \n"
      "[child-a] [ERROR]   AMultiFailTest.one:10 a1 boom\n"
      "[child-a] [ERROR]   AMultiFailTest.two:20 a2 boom\n"
      "[child-a] [ERROR]   AMultiFailTest.three:30 a3 boom\n"
      "[child-a] [ERROR] Tests run: 3, Failures: 3, Errors: 0, Skipped: 0\n"
      "[child-b] [INFO] --- failsafe:3.5.5:integration-test (default-integration-test) @ child-b "
      "---\n"
      "[child-b] [INFO] Running com.example.rtk.BIT\n"
      "[child-b] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.05 s "
      "<<< FAILURE! -- in com.example.rtk.BIT\n"
      "[child-b] [ERROR] com.example.rtk.BIT.only -- Time elapsed: 0.02 s <<< FAILURE!\n"
      "java.lang.AssertionError: b1 boom\n"
      "\tat com.example.rtk.BIT.only(BIT.java:5)\n"
      "[child-b] [INFO] \n"
      "[child-b] [INFO] Results:\n"
      "[child-b] [ERROR] Failures: \n"
      "[child-b] [ERROR]   BIT.only:5 b1 boom\n"
      "[child-b] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = detail::filter_package_with_cap(i, 2, true);
  EXPECT_TRUE(rtk::str::contains(o, "AMultiFailTest.one:10 a1 boom") &&
              rtk::str::contains(o, "AMultiFailTest.two:20 a2 boom"))
      << fmt::format("child-a's first two entries fill its Surefire-phase budget; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "AMultiFailTest.three:30 a3 boom"))
      << fmt::format("child-a's third entry is capped; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "BIT.only:5 b1 boom"))
      << fmt::format(
             "child-b's Failsafe-only entry gets a fresh budget from the phase-marker boundary, "
             "not zero from Surefire's already-spent one; got:\n{}",
             o);
  EXPECT_EQ(rtk::str::matches_count(o, "… +1 more failures"), 1u)
      << fmt::format(
             "only child-a reports a drop (its own third entry); child-b's fresh budget covers "
             "its one entry with no tail; got:\n{}",
             o);
}

/// Cold-preclear finding (upstream PR #3199, fourth review round): same
/// scenario as [`failsafe_only_module_gets_fresh_budget_via_phase_marker`],
/// but with Maven ≤3.8 / mvnd 0.x's banner spelling.
TEST(MvnCmd, failsafe_only_module_gets_fresh_budget_with_old_plugin_banner_spelling) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] --- maven-surefire-plugin:2.22.2:test (default-test) @ child-a ---\n"
      "[child-a] [INFO] Running com.example.rtk.AMultiFailTest\n"
      "[child-a] [ERROR] Tests run: 3, Failures: 3, Errors: 0, Skipped: 0, Time elapsed: 0.05 s "
      "<<< FAILURE! -- in com.example.rtk.AMultiFailTest\n"
      "[child-a] [ERROR] com.example.rtk.AMultiFailTest.one -- Time elapsed: 0.02 s <<< FAILURE!\n"
      "java.lang.AssertionError: a1 boom\n"
      "\tat com.example.rtk.AMultiFailTest.one(AMultiFailTest.java:10)\n"
      "[child-a] [INFO] \n"
      "[child-a] [ERROR] com.example.rtk.AMultiFailTest.two -- Time elapsed: 0.02 s <<< FAILURE!\n"
      "java.lang.AssertionError: a2 boom\n"
      "\tat com.example.rtk.AMultiFailTest.two(AMultiFailTest.java:20)\n"
      "[child-a] [INFO] \n"
      "[child-a] [ERROR] com.example.rtk.AMultiFailTest.three -- Time elapsed: 0.02 s <<< "
      "FAILURE!\n"
      "java.lang.AssertionError: a3 boom\n"
      "\tat com.example.rtk.AMultiFailTest.three(AMultiFailTest.java:30)\n"
      "[child-a] [INFO] \n"
      "[child-a] [INFO] Results:\n"
      "[child-a] [ERROR] Failures: \n"
      "[child-a] [ERROR]   AMultiFailTest.one:10 a1 boom\n"
      "[child-a] [ERROR]   AMultiFailTest.two:20 a2 boom\n"
      "[child-a] [ERROR]   AMultiFailTest.three:30 a3 boom\n"
      "[child-a] [ERROR] Tests run: 3, Failures: 3, Errors: 0, Skipped: 0\n"
      "[child-b] [INFO] --- maven-failsafe-plugin:2.22.2:integration-test "
      "(default-integration-test) @ child-b ---\n"
      "[child-b] [INFO] Running com.example.rtk.BIT\n"
      "[child-b] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.05 s "
      "<<< FAILURE! -- in com.example.rtk.BIT\n"
      "[child-b] [ERROR] com.example.rtk.BIT.only -- Time elapsed: 0.02 s <<< FAILURE!\n"
      "java.lang.AssertionError: b1 boom\n"
      "\tat com.example.rtk.BIT.only(BIT.java:5)\n"
      "[child-b] [INFO] \n"
      "[child-b] [INFO] Results:\n"
      "[child-b] [ERROR] Failures: \n"
      "[child-b] [ERROR]   BIT.only:5 b1 boom\n"
      "[child-b] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = detail::filter_package_with_cap(i, 2, true);
  EXPECT_TRUE(rtk::str::contains(o, "AMultiFailTest.one:10 a1 boom") &&
              rtk::str::contains(o, "AMultiFailTest.two:20 a2 boom"))
      << fmt::format("child-a's first two entries fill its Surefire-phase budget; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "AMultiFailTest.three:30 a3 boom"))
      << fmt::format("child-a's third entry is capped; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "BIT.only:5 b1 boom"))
      << fmt::format(
             "old-spelling `maven-failsafe-plugin:...` banner still fires the phase-marker reset, "
             "so child-b's Failsafe-only entry gets a fresh budget; got:\n{}",
             o);
}

/// Reviewer probe (upstream PR #3199 finding 2): an application log line
/// shaped `[thread] [LEVEL] …` inside a failing test's captured stdout
/// must not mint a phantom lane and vanish from the committed block.
TEST(MvnCmd, app_log_line_survives_inside_failing_block) {
  const std::string i =
      "[INFO] Running com.example.rtk.MyTest\n"
      "[main] [INFO] app started with config=/etc/foo.yml\n"
      "plain stdout line\n"
      "[ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.05 s <<< "
      "FAILURE! -- in com.example.rtk.MyTest\n"
      "[ERROR] com.example.rtk.MyTest.testFoo -- Time elapsed: 0.05 s <<< FAILURE!\n"
      "java.lang.AssertionError: expected <1> but was <2>\n"
      "\tat com.example.rtk.MyTest.testFoo(MyTest.java:10)\n"
      "\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, true);
  EXPECT_TRUE(rtk::str::contains(o, "app started with config=/etc/foo.yml"))
      << fmt::format("app log line kept in the committed block; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "plain stdout line"))
      << fmt::format("adjacent unbracketed stdout still kept; got:\n{}", o);
}

/// A genuine mvnd module tag (established via its `Running` line) must
/// still lane-split correctly.
TEST(MvnCmd, genuine_mvnd_module_tags_still_lane_split) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.FailTest\n"
      "[child-b] [INFO] Running com.example.rtk.PassTest\n"
      "[child-b] [INFO] Tests run: 1, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.010 s "
      "-- in com.example.rtk.PassTest\n"
      "[child-a] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.020 s "
      "<<< FAILURE! -- in com.example.rtk.FailTest\n"
      "[child-a] [ERROR] com.example.rtk.FailTest.bar -- Time elapsed: 0.020 s <<< FAILURE!\n"
      "org.opentest4j.AssertionFailedError: expected: <1> but was: <2>\n"
      "\tat com.example.rtk.FailTest.bar(FailTest.java:5)\n"
      "\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, true);
  EXPECT_TRUE(rtk::str::contains(o, "[child-a] [ERROR] Tests run: 1, Failures: 1"))
      << fmt::format("failing module's close kept; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "expected: <1> but was: <2>"))
      << fmt::format("failing module's assertion kept; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "PassTest"))
      << fmt::format("passing module's class collapsed, not leaked under child-a's block; got:\n{}",
                     o);
}

/// Reviewer blocker (upstream PR #3199, follow-up cold review): a
/// multi-line assertion message inside a *tagged* lane's failure trail
/// can contain bracket-leading continuation lines that are bracket-shaped
/// but not Maven's own `[LEVEL] ...` output.
void assert_bracket_leading_trail_line_survives(
    const std::function<std::string(std::string_view)>& filter) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.FooTest\n"
      "[child-a] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.05 s "
      "<<< FAILURE! -- in com.example.rtk.FooTest\n"
      "[child-a] [ERROR] com.example.rtk.FooTest.bar -- Time elapsed: 0.05 s <<< FAILURE!\n"
      "org.opentest4j.AssertionFailedError: collections differ\n"
      "[1, 2] != [1, 3]\n"
      "[boom] weird bracket assertion line\n"
      "[1, 2]\n"
      "[boom]\n"
      "[] [INFO] started\n"
      "\tat com.example.rtk.FooTest.bar(FooTest.java:5)\n"
      "\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter(i);
  EXPECT_TRUE(rtk::str::contains(o, "[1, 2] != [1, 3]"))
      << fmt::format("bracket-leading collection diff survives; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "[boom] weird bracket assertion line"))
      << fmt::format("bracket-leading assertion fragment survives; got:\n{}", o);
  // No `"] "` substring at all — the sibling shape split_lane must
  // also not root-key (only a bare `[LEVEL]` blank may).
  bool bare_diff = false;
  for (std::string_view l : rtk::str::lines(o)) {
    if (rtk::str::trim_end(l) == "[1, 2]") bare_diff = true;
  }
  EXPECT_TRUE(bare_diff) << fmt::format("bare bracket diff line (no \"] \") survives; got:\n{}", o);
  bool bare_fragment = false;
  for (std::string_view l : rtk::str::lines(o)) {
    if (rtk::str::trim_end(l) == "[boom]") bare_fragment = true;
  }
  EXPECT_TRUE(bare_fragment)
      << fmt::format("bare bracket fragment (no \"] \") survives; got:\n{}", o);
  // Empty tag: `[] [INFO] started` must not impersonate the root
  // lane and get swallowed by the root keep-list.
  EXPECT_TRUE(rtk::str::contains(o, "[] [INFO] started"))
      << fmt::format("empty-tag line survives, not swallowed as root-keyed; got:\n{}", o);
  EXPECT_TRUE(rtk::str::contains(o, "at com.example.rtk.FooTest.bar(FooTest.java:5)"))
      << fmt::format("user frame still survives too; got:\n{}", o);
}

TEST(MvnCmd, surefire_bracket_leading_trail_line_survives) {
  assert_bracket_leading_trail_line_survives(filter_surefire_daemon);
}

TEST(MvnCmd, package_bracket_leading_trail_line_survives) {
  assert_bracket_leading_trail_line_survives(filter_package_daemon);
}

/// Reviewer probe (upstream PR #3199 finding 3): two `[tag] [ERROR] …`
/// app-log lines earlier in the output each mint a lane, but neither
/// looks like a compiler diagnostic, so neither ever arms a
/// continuation claim.
TEST(MvnCmd, phantom_lane_claim_never_arms_and_never_steals_a_real_trail) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[Server] [ERROR] connection refused to db\n"
      "[Cache] [ERROR] connection refused to cache\n"
      "[INFO] Running com.example.rtk.RealTest\n"
      "[ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.05 s <<< "
      "FAILURE! -- in com.example.rtk.RealTest\n"
      "[ERROR] com.example.rtk.RealTest.foo -- Time elapsed: 0.05 s <<< FAILURE!\n"
      "java.lang.AssertionError: boom\n"
      "\tat com.example.rtk.RealTest.foo(RealTest.java:5)\n"
      "\tat org.junit.jupiter.engine.execution.SomeThing.invoke(SomeThing.java:1)\n"
      "\tat java.base/jdk.internal.reflect.NativeMethodAccessorImpl.invoke0(Native Method)\n"
      "\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, true);
  EXPECT_TRUE(rtk::str::contains(o, "at com.example.rtk.RealTest.foo(RealTest.java:5)"))
      << fmt::format("the single user frame survives; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "org.junit.jupiter"))
      << fmt::format("junit framework frame must not leak; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "java.base/"))
      << fmt::format("java.base framework frame must not leak; got:\n{}", o);
}

/// Reviewer finding #1 (upstream PR #3199, second review round), failing
/// side: a `[tag] [ERROR]` app-log line for a never-seen tag landing
/// *inside* another lane's still-open buffered block must stay inside that
/// block, at its input position.
TEST(MvnCmd, app_log_error_stays_in_order_inside_failing_block) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.SlowTest\n"
      "[Server] [ERROR] connection refused\n"
      "[child-a] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.05 s "
      "<<< FAILURE! -- in com.example.rtk.SlowTest\n"
      "[child-a] [ERROR] com.example.rtk.SlowTest.foo -- Time elapsed: 0.05 s <<< FAILURE!\n"
      "java.lang.AssertionError: boom\n"
      "\tat com.example.rtk.SlowTest.foo(SlowTest.java:5)\n"
      "[child-a] [INFO] \n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, true);
  const std::optional<size_t> running = rtk::str::find(o, "Running com.example.rtk.SlowTest");
  ASSERT_TRUE(running.has_value()) << "Running kept";
  const std::optional<size_t> server = rtk::str::find(o, "[Server] [ERROR] connection refused");
  ASSERT_TRUE(server.has_value()) << "app log line kept, buffered inside the block";
  const std::optional<size_t> close = rtk::str::find(o, "<<< FAILURE! -- in com.example.rtk.SlowTest");
  ASSERT_TRUE(close.has_value()) << "close line kept";
  EXPECT_TRUE(*running < *server && *server < *close)
      << fmt::format(
             "app-log line must stay in its original input order inside the block (Running, then "
             "the app log, then the close), not jump ahead of Running; got:\n{}",
             o);
}

/// Cold-preclear finding (🟡 1): `lane_rest_level` documents two blank
/// terminator spellings for a tagged lane's trail — `[tag] [LEVEL] `
/// (trailing space) and `[tag] [LEVEL]` (no trailing space, nothing
/// after).
TEST(MvnCmd, tagged_trail_terminates_on_no_trailing_space_blank) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.SlowTest\n"
      "[child-a] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.05 s "
      "<<< FAILURE! -- in com.example.rtk.SlowTest\n"
      "[child-a] [ERROR] com.example.rtk.SlowTest.foo -- Time elapsed: 0.05 s <<< FAILURE!\n"
      "java.lang.AssertionError: boom\n"
      "\tat com.example.rtk.SlowTest.foo(SlowTest.java:5)\n"
      "\tat org.junit.jupiter.api.Assertions.fail(Assertions.java:1)\n"
      "[child-a] [INFO]\n"
      "[child-a] [INFO] Running com.example.rtk.NextTest\n"
      "[child-a] [INFO] Tests run: 1, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.01 s "
      "-- in com.example.rtk.NextTest\n"
      "[INFO] BUILD FAILURE\n";
  const std::string o = filter_surefire(i, true);
  EXPECT_TRUE(rtk::str::contains(o, "at com.example.rtk.SlowTest.foo(SlowTest.java:5)"))
      << fmt::format("user frame survives; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "org.junit.jupiter"))
      << fmt::format("framework frame stripped; got:\n{}", o);
  EXPECT_FALSE(rtk::str::contains(o, "[child-a] [INFO]\n[child-a] [INFO] Running"))
      << fmt::format(
             "the no-space blank must be consumed as the trail terminator, not survive as a stray "
             "literal line before the next Running; got:\n{}",
             o);
  EXPECT_TRUE(rtk::str::contains(o, "BUILD FAILURE"))
      << fmt::format("footer survives; got:\n{}", o);
}

/// Reviewer finding #1 (upstream PR #3199, second review round), green
/// side: the same `[tag] [ERROR]` app-log line, but the block it lands
/// inside closes clean (0 failures/errors).
TEST(MvnCmd, app_log_error_dropped_with_green_close_block) {
  const std::string i =
      "[INFO] Scanning for projects...\n"
      "[child-a] [INFO] Running com.example.rtk.SlowTest\n"
      "[Server] [ERROR] connection refused\n"
      "[child-a] [INFO] Tests run: 1, Failures: 0, Errors: 0, Skipped: 0, Time elapsed: 0.05 s "
      "-- in com.example.rtk.SlowTest\n"
      "[INFO] BUILD SUCCESS\n";
  const std::string o = filter_surefire(i, true);
  EXPECT_FALSE(rtk::str::contains(o, "[Server]") || rtk::str::contains(o, "connection refused"))
      << fmt::format(
             "app-log line inside a green-closed block must be discarded with the rest of the "
             "block, not survive via a phantom lane; got:\n{}",
             o);
}

/// Finding 4: an adversarial run of uniquely-tagged opener-shaped lines
/// (each individually opener-shaped, per `is_lane_opener`) must not mint
/// unbounded lanes — `Lanes::route`'s scan stays `O(MAX_LANES)`, not
/// `O(distinct tags)`.
TEST(MvnCmd, lane_count_is_capped_on_pathological_input) {
  std::string i = "[INFO] Scanning for projects...\n";
  // `Running` lines deliberately (not bare `[ERROR]` text): since
  // finding #1 (upstream PR #3199, second round) narrowed
  // `is_lane_opener`'s `[ERROR]` arm to genuine `FILE_COORD` compiler
  // diagnostics, a non-coordinate `[ERROR]` line no longer mints a
  // lane at all.
  for (size_t n = 0; n < MAX_LANES + 50; ++n) {
    i += fmt::format("[tag{}] [INFO] Running com.example.rtk.Tag{}Test\n", n, n);
  }
  // One more never-seen tag, past the cap: a genuine failing test
  // class (`Running` + failing close), not just a bare `[ERROR]`
  // line.
  i +=
      "[overflow-mod] [INFO] Running com.example.rtk.OverflowTest\n"
      "[overflow-mod] [ERROR] Tests run: 1, Failures: 1, Errors: 0, Skipped: 0, Time elapsed: 0.01 "
      "s <<< FAILURE! -- in com.example.rtk.OverflowTest\n";
  i += "[INFO] BUILD FAILURE\n";

  Lanes lanes = Lanes::new_();
  FailingClassCap classes = FailingClassCap::new_(MAX_MVN_FAILING_CLASSES);
  FailuresSummaryCap summary = FailuresSummaryCap::new_(MAX_MVN_FAILING_CLASSES, true);
  std::string out;
  for (std::string_view line : rtk::str::lines(i)) {
    detail::drive_surefire_line(lanes, line, classes, summary, true, out);
  }
  EXPECT_TRUE(lanes.lanes.size() <= MAX_LANES)
      << fmt::format("lane count must stay capped at {}, got {}", MAX_LANES, lanes.lanes.size());

  const std::string o = filter_surefire(i, true);
  EXPECT_FALSE(o.empty()) << "capped run still produces output";
  EXPECT_TRUE(rtk::str::contains(o, "Running com.example.rtk.OverflowTest") &&
              rtk::str::contains(o, "<<< FAILURE! -- in com.example.rtk.OverflowTest"))
      << fmt::format(
             "an overflow (past-cap) module's own failing diagnostics must survive (preserved "
             "verbatim), not be lost to a misrouted guess; got:\n{}",
             o);
}

}  // namespace
}  // namespace rtk::cmds::jvm::mvn_cmd
