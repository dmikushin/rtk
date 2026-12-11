// Port of tests/ng_build_test.rs: process-level contracts for the native
// Angular build adapter.
//
// One TEST(ng_build, <rust_test_name>) per `#[test]`, in the Rust file's order.
// The Rust file is `#![cfg(unix)]`, kept unconditionally (PORTING.md, Platform).
// Every case spawns the built `rtk`, so a restricted build skips
// (rtk::test::rtk_binary_is_built() is false there). `include_str!` fixtures
// become `rtk::test::fixture("tests/fixtures/ng_build/..")`.

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/db.hpp"
#include "core/test_isolation.hpp"
#include "support/fixture.hpp"
#include "support/integration.hpp"

namespace {

constexpr const char* kNoBinary = "rtk binary not built";

using rtk::core::test_isolation::TempDir;

constexpr std::string_view TABLE =
    "Initial chunk files | Names         | Raw size  | Estimated transfer size\nmain-ABC123.js      "
    "| main          | 150.00 kB |                42.00 kB\n                   | Initial total | "
    "150.00 kB |                42.00 kB\n";
constexpr std::string_view WORKSPACE =
    R"({"projects":{"app":{"architect":{"build":{"builder":"@angular/build:application"}}}}})";

void fake_ng(const rtk::Path& dir) {
  rtk::fs::write(dir.join(rtk::Path("angular.json")), WORKSPACE).expect("write finite workspace");
  const rtk::Path path = dir.join(rtk::Path("ng"));
  rtk::fs::write(path,
                 "#!/bin/sh\nprintf '%s\\0' \"$@\" > \"$NG_ARGV\"\ncat \"$NG_STDOUT\"\ncat "
                 "\"$NG_STDERR\" >&2\nexit \"$NG_EXIT\"\n")
      .expect("write fake ng");
  rtk::fs::set_permissions(path, 0755).expect("chmod fake ng");
}

rtk::Command ng_command(const rtk::Path& dir, const std::vector<std::string>& args,
                        std::string_view stdout_, std::string_view stderr_, int32_t code) {
  fake_ng(dir);
  rtk::fs::write(dir.join(rtk::Path("stdout")), stdout_).expect("write stdout");
  rtk::fs::write(dir.join(rtk::Path("stderr")), stderr_).expect("write stderr");
  // `std::env::join_paths(once(dir).chain(split_paths(var_os("PATH"))))`: on
  // Unix `join_paths` is the ':'.join of the components, and `split_paths` the
  // ':' split of this process's `PATH`.
  std::string path = dir.display();
  if (const char* raw = std::getenv("PATH"); raw != nullptr) path += fmt::format(":{}", raw);
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.arg("ng")
      .args(args)
      .env("PATH", path)
      .env("NG_ARGV", dir.join(rtk::Path("argv")).display())
      .env("NG_STDOUT", dir.join(rtk::Path("stdout")).display())
      .env("NG_STDERR", dir.join(rtk::Path("stderr")).display())
      .env("NG_EXIT", fmt::format("{}", code))
      .env("RTK_TEE", "0")
      .current_dir(dir.display());
  return cmd;
}

rtk::Output run_ng(const rtk::Path& dir, const std::vector<std::string>& args,
                   std::string_view stdout_, std::string_view stderr_, int32_t code) {
  return ng_command(dir, args, stdout_, stderr_, code).output().expect("run rtk ng");
}

/// `tempfile::Builder::new().prefix(p).tempdir()`. The suite's own `tempdir()`
/// names its directories `t-XXXXXX`, so a test that needs a different prefix —
/// one with a space in it — makes its directory under the scratch directory
/// itself, which keeps it out of the shared temp root the same way.
TempDir prefixed_tempdir(std::string_view prefix) {
  // `tempfile::Builder` under the scratch directory: the Rust test uses the
  // plain temp root, which is where the developer's own directory would be;
  // the scratch directory keeps this one inside the suite's, and the prefix is
  // what the test is about.
  const rtk::Path parent = rtk::test::scratch_dir();
  // The Rust prefix `"angular path with spaces "` ends with a space, so no `-`
  // is inserted: `tempfile` names the rest of the directory itself, as mkdtemp
  // does with the `XXXXXX`.
  std::string templ = parent.join(rtk::Path(fmt::format("{}XXXXXX", prefix))).as_str();
  std::vector<char> buf(templ.begin(), templ.end());
  buf.push_back('\0');
  if (::mkdtemp(buf.data()) == nullptr) {
    rtk::panic(fmt::format("create a temporary directory: {}", rtk::IoError::from_errno(errno).message));
  }
  return TempDir(rtk::PathBuf(std::string(buf.data())));
}

/// `{args:?}`, Rust's Debug of a `&[&str]`: `["build", "--watch"]`.
std::string debug_args(const std::vector<std::string>& args) {
  std::string out = "[";
  for (size_t i = 0; i < args.size(); ++i) {
    if (i != 0) out += ", ";
    out += rtk::str::debug(args[i]);
  }
  out += "]";
  return out;
}

/// `{workspace:?}` on an `Option<String>`: Rust's Debug of Some("..") and None.
std::string debug_workspace(const std::optional<std::string>& workspace) {
  if (!workspace) return "None";
  return fmt::format("Some({})", rtk::str::debug(*workspace));
}

}  // namespace

TEST(ng_build, native_build_compacts_only_table_padding) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const rtk::Output out = run_ng(dir.path(), {"build"}, TABLE, "", 0);
  EXPECT_TRUE(out.status.success());
  const std::string shown = out.stdout_;
  EXPECT_TRUE(rtk::str::contains(shown, "main-ABC123.js | main | 150.00 kB | 42.00 kB")) << shown;
  EXPECT_TRUE(shown.size() < TABLE.size());
}

TEST(ng_build, native_build_preserves_argv_and_exact_stderr) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = prefixed_tempdir("angular path with spaces ");
  const std::vector<std::string> args = {"build",
                                         "my app",
                                         "--output-path",
                                         "dist folder",
                                         "--define",
                                         "LABEL='a b'",
                                         "--",
                                         "--watch"};
  const std::string diagnostics =
      "\xe2\x96\xb2 [WARNING] bundle budget exceeded\n\n    src/app.ts:2:3\n      2 \xe2\x94\x82 "
      "thing\n        \xe2\x95\xb5 ~~~~~\n";
  const rtk::Output out = run_ng(dir.path(), args, TABLE, diagnostics, 17);
  EXPECT_EQ(out.status.code(), std::optional<int>(17));
  EXPECT_EQ(out.stderr_, diagnostics);
  const std::string captured = rtk::fs::read(dir.path().join(rtk::Path("argv"))).expect("read argv");
  std::string expected;
  for (const std::string& arg : args) {
    expected += arg;
    expected.push_back('\0');
  }
  EXPECT_EQ(captured, expected);
}

TEST(ng_build, successful_build_preserves_every_warning_even_above_the_shared_stderr_cap) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  std::string warnings;
  for (int i = 0; i < 100; ++i) {
    warnings += fmt::format(
        "\xe2\x96\xb2 [WARNING] budget {} exceeded: preserve this full diagnostic and source "
        "context\n",
        i);
  }
  const rtk::Output out = run_ng(dir.path(), {"build"}, TABLE, warnings, 0);
  EXPECT_TRUE(out.status.success());
  EXPECT_EQ(out.stderr_, warnings);
}

TEST(ng_build, unsupported_modes_and_explicit_detail_preserve_both_streams) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  for (const std::vector<std::string>& args : {
           std::vector<std::string>{"serve"},
           std::vector<std::string>{"test"},
           std::vector<std::string>{"b"},
           std::vector<std::string>{"--help"},
           std::vector<std::string>{"build", "--help"},
           std::vector<std::string>{"build", "--verbose"},
           std::vector<std::string>{"build", "--watch"},
           std::vector<std::string>{"build", "--watch=false"},
           std::vector<std::string>{"build", "--no-watch"},
           std::vector<std::string>{"build", "--no-verbose"},
           std::vector<std::string>{"build", "--json-help"},
           std::vector<std::string>{"build", "-w"},
       }) {
    const rtk::Output out = run_ng(dir.path(), args, TABLE, "unknown diagnostic\n", 3);
    EXPECT_EQ(out.status.code(), std::optional<int>(3)) << debug_args(args);
    EXPECT_EQ(out.stdout_, TABLE) << debug_args(args);
    EXPECT_EQ(out.stderr_, "unknown diagnostic\n") << debug_args(args);
  }
}

TEST(ng_build, unknown_empty_and_unterminated_output_stays_byte_identical) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  for (std::string_view raw : {
           "",
           "\n\n",
           "custom builder output without final newline",
           "Initial chunk files | Names | Raw size\ninvalid | row | huge\n",
       }) {
    const rtk::Output out = run_ng(dir.path(), {"build"}, raw, "", 0);
    EXPECT_EQ(out.stdout_, raw);
    EXPECT_TRUE(out.stderr_.empty());
  }
  const rtk::Output out = run_ng(dir.path(), {"build"}, "", "stderr-only failure", 29);
  EXPECT_TRUE(out.stdout_.empty());
  EXPECT_EQ(out.stderr_, "stderr-only failure");
  EXPECT_EQ(out.status.code(), std::optional<int>(29));
}

TEST(ng_build, watch_and_serve_emit_before_the_child_exits) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (const std::vector<std::string>& args : {std::vector<std::string>{"build", "--watch"},
                                               std::vector<std::string>{"build", "--output-path",
                                                                        "--watch"},
                                               std::vector<std::string>{"serve"}}) {
    TempDir dir = rtk::test::tempdir();
    const rtk::Path release = dir.path().join(rtk::Path("release"));
    rtk::Command cmd = ng_command(dir.path(), args, "", "", 0);
    rtk::fs::write(dir.path().join(rtk::Path("ng")),
                   "#!/bin/sh\nprintf 'first visible line\\n'\nwhile [ ! -f \"$NG_RELEASE\" ]; do "
                   "sleep 0.05; done\nprintf 'last visible line\\n'\n")
        .expect("write live fake ng");
    cmd.env("NG_RELEASE", release.display()).stdout(rtk::Stdio::piped());
    rtk::Child child = cmd.spawn().expect("spawn live ng");
    rtk::PipeReader stdout_ = rtk::expect(child.take_stdout(), "stdout pipe");

    // `mpsc::channel()` + the reader thread, which reads one line, sends it and
    // drains the rest. The mutex is what the channel's send/receive ordering
    // gives the Rust original: the reader's two writes are not otherwise
    // synchronised with this thread's reads, which would be a data race.
    std::mutex lock;
    std::string line;
    std::string tail;
    std::optional<std::string> read_error;
    bool line_ready = false;
    std::thread reader([&] {
      // A Rust panic on the thread would be read back by
      // `reader.join().expect(..)`; std::thread terminates instead, so it is
      // caught and reported.
      try {
        std::string first_line;
        rtk::Result<size_t> read = stdout_.read_line(first_line);
        if (read.is_err()) rtk::panic(read.error().to_string());
        // `tx.send(line).expect("send first line")`: the line is published the
        // moment it is read, before the drain below. Draining first would
        // withhold it until the child exited, which is the very thing this test
        // asserts does not block it -- the child waits for the release file the
        // poll below only writes once the line has arrived.
        {
          std::lock_guard<std::mutex> guard(lock);
          line = std::move(first_line);
          line_ready = true;
        }
        rtk::Result<std::string> rest = stdout_.read_to_end();
        if (rest.is_err()) rtk::panic(rest.error().to_string());
        std::lock_guard<std::mutex> guard(lock);
        tail = std::move(rest).value();
      } catch (const rtk::Panic& p) {
        std::lock_guard<std::mutex> guard(lock);
        read_error = p.message;
        line_ready = true;
      }
    });

    // `rx.recv_timeout(Duration::from_secs(5))`: the first line has to arrive
    // before the child is released, which the polling loop below makes the
    // deadline for.
    const rtk::Instant deadline = rtk::Instant::now() + rtk::Duration::from_secs(5);
    bool ready = false;
    while (!ready && rtk::Instant::now() < deadline) {
      {
        std::lock_guard<std::mutex> guard(lock);
        ready = line_ready;
      }
      if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::optional<std::string> first;
    if (ready) {
      std::lock_guard<std::mutex> guard(lock);
      if (!read_error) first = line;
    }
    // `fs::write(&release, "release").expect("release child even on regression")`.
    rtk::fs::write(release, "release").expect("release child even on regression");
    const rtk::ExitStatus status = child.wait().expect("wait live ng");
    reader.join();
    if (read_error) rtk::panic(fmt::format("reader thread: {}", *read_error));
    ASSERT_TRUE(first.has_value()) << "output must arrive before build completion";
    EXPECT_EQ(*first, "first visible line\n") << debug_args(args);
    EXPECT_TRUE(status.success()) << status.to_string();
  }
}

TEST(ng_build, real_budget_failure_is_fully_recoverable_and_diagnostics_stay_on_stderr) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const std::string stdout_ = rtk::test::fixture("tests/fixtures/ng_build/budget-error.stdout.txt");
  const std::string stderr_ = rtk::test::fixture("tests/fixtures/ng_build/budget-error.stderr.txt");
  const rtk::Output out =
      ng_command(dir.path(), {"build"}, stdout_, stderr_, 1).env_remove("RTK_TEE").output().expect(
          "run with recovery");
  EXPECT_EQ(out.status.code(), std::optional<int>(1));
  EXPECT_EQ(out.stderr_, stderr_);
  const std::string shown = out.stdout_;
  const std::vector<std::string_view> after_hint =
      rtk::str::split(shown, "[full output: rtk recall ");
  ASSERT_TRUE(after_hint.size() > 1) << "recovery hint";
  const std::vector<std::string_view> hash = rtk::str::split(after_hint[1], ']');
  ASSERT_FALSE(hash.empty()) << "hash";
  const rtk::Output recalled = rtk::test::rtk_command()
                                   .args({"recall", std::string(hash[0])})
                                   .output()
                                   .expect("recall raw build");
  EXPECT_TRUE(recalled.status.success());
  EXPECT_EQ(recalled.stdout_, fmt::format("{}{}", stdout_, stderr_));
}

TEST(ng_build, tracking_preserves_argv_labels_and_counts_both_streams) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const rtk::Path db_dir = dir.path().join(rtk::Path("data"));
  rtk::fs::create_dir(db_dir).expect("create isolated DB directory");
  const rtk::Path db = db_dir.join(rtk::Path("history.db"));
  const std::string stderr_ = "\xe2\x96\xb2 [WARNING] preserve every budget diagnostic\n";
  const rtk::Output out =
      ng_command(dir.path(), {"build", "my app", "--output-path", "dist folder"}, TABLE, stderr_, 0)
          .env("RTK_DB_PATH", db.display())
          .output()
          .expect("run tracked build");
  EXPECT_TRUE(out.status.success());
  rtk::core::db::Connection conn =
      rtk::core::db::Connection::open(db).expect("open tracking DB");
  struct Row {
    std::string original_cmd;
    std::string rtk_cmd;
    int64_t input_tokens;
    int64_t output_tokens;
  };
  const Row row = conn
                      .query_row(
                          "SELECT original_cmd, rtk_cmd, input_tokens, output_tokens FROM commands "
                          "ORDER BY id DESC LIMIT 1",
                          rtk::core::db::Params{},
                          [](const rtk::core::db::Row& r) -> rtk::Result<Row> {
                            return Row{RTK_TRY(r.get<std::string>(0)), RTK_TRY(r.get<std::string>(1)),
                                       RTK_TRY(r.get<int64_t>(2)), RTK_TRY(r.get<int64_t>(3))};
                          })
                      .expect("tracked ng build");
  EXPECT_EQ(row.original_cmd, "ng build 'my app' --output-path 'dist folder'");
  EXPECT_EQ(row.rtk_cmd, fmt::format("rtk {}", row.original_cmd));
  ASSERT_GE(row.input_tokens, 0) << "input tokens must be non-negative";
  EXPECT_EQ(static_cast<size_t>(row.input_tokens),
            (TABLE.size() + stderr_.size()) / 4 + ((TABLE.size() + stderr_.size()) % 4 == 0 ? 0 : 1));
  ASSERT_GE(row.output_tokens, 0) << "output tokens must be non-negative";
  const size_t out_total = out.stdout_.size() + out.stderr_.size();
  EXPECT_EQ(static_cast<size_t>(row.output_tokens),
            out_total / 4 + (out_total % 4 == 0 ? 0 : 1));
}

TEST(ng_build, configured_watch_and_uncertain_workspaces_pass_through) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const std::vector<std::optional<std::string>> workspaces = {
      rtk::str::replace(WORKSPACE, "\"builder\"", "\"options\":{\"watch\":true},\"builder\""),
      rtk::str::replace(WORKSPACE, "\"builder\"",
                        "\"configurations\":{\"live\":{\"watch\":true}},\"builder\""),
      fmt::format("// JSONC: intentionally not guessed\n{}", WORKSPACE),
      rtk::str::replace(WORKSPACE, "@angular/build:application", "custom:potentially-live"),
      std::string("{ malformed configuration"),
      std::nullopt,
  };
  for (const std::optional<std::string>& workspace : workspaces) {
    rtk::Command cmd = ng_command(dir.path(), {"build"}, TABLE, "keep diagnostics", 0);
    if (workspace) {
      rtk::fs::write(dir.path().join(rtk::Path("angular.json")), *workspace).expect("write workspace");
    } else {
      rtk::fs::remove_file(dir.path().join(rtk::Path("angular.json"))).expect("remove workspace");
    }
    const rtk::Output out = cmd.output().expect("run uncertain workspace");
    EXPECT_EQ(out.stdout_, TABLE) << debug_workspace(workspace);
    EXPECT_EQ(out.stderr_, "keep diagnostics");
  }
}

TEST(ng_build, known_workspace_is_found_from_a_child_directory_and_hidden_filename) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const rtk::Path nested = dir.path().join(rtk::Path("src"));
  rtk::fs::create_dir(nested).expect("create nested directory");
  rtk::Command cmd = ng_command(dir.path(), {"build"}, TABLE, "", 0);
  rtk::fs::rename(dir.path().join(rtk::Path("angular.json")),
                  dir.path().join(rtk::Path(".angular.json")))
      .expect("hidden workspace");
  const rtk::Output out = cmd.current_dir(nested.display()).output().expect("run nested build");
  EXPECT_TRUE(out.status.success());
  EXPECT_TRUE(out.stdout_.size() < TABLE.size());
}

TEST(ng_build, signalled_build_flushes_both_streams_and_does_not_leave_its_child_running) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const rtk::Path marker = dir.path().join(rtk::Path("ready"));
  const rtk::Path pid_file = dir.path().join(rtk::Path("pid"));
  rtk::Command cmd = ng_command(dir.path(), {"build"}, "", "", 0);
  rtk::fs::write(dir.path().join(rtk::Path("ng")),
                 "#!/bin/sh\nprintf 'captured stdout before cancellation\\n'\nprintf 'important "
                 "stderr before cancellation' >&2\nprintf '%s' \"$$\" > \"$NG_PID\"\ntouch "
                 "\"$NG_READY\"\nexec sleep 300\n")
      .expect("write cancellable ng");
  cmd.env("NG_READY", marker.display())
      .env("NG_PID", pid_file.display())
      .stdout(rtk::Stdio::piped())
      .stderr(rtk::Stdio::piped());
  rtk::Child child = cmd.spawn().expect("spawn cancellable build");
  rtk::Instant deadline = rtk::Instant::now() + rtk::Duration::from_secs(5);
  while (!marker.exists() && rtk::Instant::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  ASSERT_TRUE(marker.exists()) << "ng did not start";
  const std::string ng_pid = rtk::fs::read_to_string(pid_file).expect("read ng PID");
  const rtk::ExitStatus signalled = rtk::Command("kill")
                                        .args({"-TERM", fmt::format("{}", child.id())})
                                        .status()
                                        .expect("signal rtk");
  EXPECT_TRUE(signalled.success());
  deadline = rtk::Instant::now() + rtk::Duration::from_secs(5);
  while (!child.try_wait().expect("poll rtk") && rtk::Instant::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  const bool ng_alive = rtk::Command("kill")
                            .args({"-0", ng_pid})
                            .stderr(rtk::Stdio::null())
                            .status()
                            .expect("check ng PID")
                            .success();
  if (ng_alive) {
    (void)rtk::Command("kill").args({"-KILL", ng_pid}).status();
  }
  if (!child.try_wait().expect("check rtk")) {
    child.kill().expect("cleanup stalled rtk");
  }
  const rtk::Output out = std::move(child).wait_with_output().expect("collect signalled build");
  EXPECT_FALSE(ng_alive) << "cancelled ng process survived rtk";
  EXPECT_EQ(out.stdout_, "captured stdout before cancellation\n");
  EXPECT_EQ(out.stderr_, "important stderr before cancellation");
  EXPECT_EQ(out.status.signal(), std::optional<int>(15));
}

TEST(ng_build, known_builder_names_and_targets_are_compacted) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (const char* builder : {"@angular/build:application", "@angular-devkit/build-angular:application",
                              "@angular-devkit/build-angular:browser",
                              "@angular-devkit/build-angular:browser-esbuild"}) {
    for (const char* key : {"architect", "targets"}) {
      TempDir dir = rtk::test::tempdir();
      rtk::Command cmd = ng_command(dir.path(), {"build", "app"}, TABLE, "", 0);
      const std::string workspace = rtk::str::replace(
          rtk::str::replace(WORKSPACE, "@angular/build:application", builder), "architect", key);
      rtk::fs::write(dir.path().join(rtk::Path("angular.json")), workspace).expect("write workspace");
      const rtk::Output out = cmd.output().expect("run known builder");
      EXPECT_TRUE(out.status.success());
      EXPECT_EQ(out.stdout_,
                "Initial chunk files | Names | Raw size | Estimated transfer size\n"
                "main-ABC123.js | main | 150.00 kB | 42.00 kB\n"
                " | Initial total | 150.00 kB | 42.00 kB\n")
          << builder << ", " << key;
      EXPECT_TRUE(out.stderr_.empty());
    }
  }
}

TEST(ng_build, mixed_library_and_empty_workspaces_pass_through) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  for (const char* workspace : {
           R"({"projects":{"app":{"architect":{"build":{"builder":"@angular/build:application"}}},"library":{"architect":{"build":{"builder":"@angular/build:ng-packagr"}}}}})",
           R"({"projects":{}})",
       }) {
    TempDir dir = rtk::test::tempdir();
    rtk::Command cmd = ng_command(dir.path(), {"build", "app"}, TABLE, "diagnostic\n", 7);
    rtk::fs::write(dir.path().join(rtk::Path("angular.json")), workspace).expect("write workspace");
    const rtk::Output out = cmd.output().expect("run uncertain workspace");
    EXPECT_EQ(out.status.code(), std::optional<int>(7));
    EXPECT_EQ(out.stdout_, TABLE);
    EXPECT_EQ(out.stderr_, "diagnostic\n");
  }
}

TEST(ng_build, unreadable_workspace_passes_through) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  rtk::Command cmd = ng_command(dir.path(), {"build"}, TABLE, "", 0);
  const rtk::Path workspace = dir.path().join(rtk::Path("angular.json"));
  rtk::fs::remove_file(workspace).expect("remove workspace file");
  // Unlike chmod, a directory reliably fails read even when tests run as root.
  rtk::fs::create_dir(workspace).expect("create unreadable workspace");
  const rtk::Output out = cmd.output().expect("run unreadable workspace");
  EXPECT_TRUE(out.status.success());
  EXPECT_EQ(out.stdout_, TABLE);
  EXPECT_TRUE(out.stderr_.empty());
}

TEST(ng_build, removed_current_directory_passes_through) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  const rtk::Path removed = dir.path().join(rtk::Path("removed"));
  rtk::fs::create_dir(removed).expect("create disposable cwd");
  const rtk::Command ng = ng_command(dir.path(), {"build"}, TABLE, "", 0);
  // Remove only the child's cwd before exec: never change this test process's
  // cwd, which is shared with other tests. All fake-ng paths remain absolute.
  rtk::Command cmd = rtk::test::native_command("/bin/sh");
  for (const auto& [key, value] : ng.get_envs()) {
    if (value) {
      cmd.env(key, *value);
    } else {
      cmd.env_remove(key);
    }
  }
  cmd.current_dir(removed.display())
      .args({"-c", "rmdir \"$PWD\" && exec \"$@\"", "removed-cwd"})
      .arg(ng.get_program())
      .args(ng.get_args());
  const rtk::Output out = cmd.output().expect("run from deleted cwd");
  EXPECT_TRUE(out.status.success());
  EXPECT_EQ(out.stdout_, TABLE);
}

TEST(ng_build, captured_build_inherits_piped_stdin) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  rtk::Command cmd = ng_command(dir.path(), {"build"}, "", "", 0);
  rtk::fs::write(dir.path().join(rtk::Path("ng")),
                 "#!/bin/sh\nIFS= read -r answer || exit 12\nprintf '%s\\n' \"$answer\"\n")
      .expect("write stdin reader");
  cmd.stdin(rtk::Stdio::piped()).stdout(rtk::Stdio::piped()).stderr(rtk::Stdio::piped());
  rtk::Child child = cmd.spawn().expect("spawn stdin reader");
  rtk::expect(child.take_stdin(), "stdin pipe").write_all("y\n").expect("write answer");
  const rtk::Output out = std::move(child).wait_with_output().expect("wait stdin reader");
  EXPECT_TRUE(out.status.success());
  EXPECT_EQ(out.stdout_, "y\n");
  EXPECT_TRUE(out.stderr_.empty());
}

TEST(ng_build, compiler_only_failure_with_tee_has_no_recovery_hint) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << kNoBinary;
  TempDir dir = rtk::test::tempdir();
  // This real compiler-only failure exceeds the 500-byte recovery threshold;
  // the smaller TypeScript fixture would never exercise the hint guards.
  const std::string stdout_ = rtk::test::fixture("tests/fixtures/ng_build/template-error.stdout.txt");
  const std::string stderr_ = rtk::test::fixture("tests/fixtures/ng_build/template-error.stderr.txt");
  const rtk::Output out = ng_command(dir.path(), {"build"}, stdout_, stderr_, 1)
                              .env_remove("RTK_TEE")
                              .output()
                              .expect("run compiler failure with tee enabled");
  EXPECT_EQ(out.status.code(), std::optional<int>(1));
  EXPECT_EQ(out.stdout_, stdout_);
  EXPECT_EQ(out.stderr_, stderr_);
  EXPECT_FALSE(rtk::str::contains(out.stdout_, "[full output"));
}
