// Port of tests/nix_routing_test.rs.
//
// `rtk nix` filters the stdout of `nix search`, forwards its stderr, and
// passes everything else through: other subcommands, `--json` and `-v`. Stubs
// `nix` on PATH with a script that replays real nix output (2.36; the
// progress lines are nix 2.35's). One test, so the stubs are never written
// while another thread of this binary forks (an executable open for writing
// cannot be run).
//
// `env!("CARGO_MANIFEST_DIR")` is `RTK_SOURCE_ROOT`, the repository root the
// fixture paths hang from, as `cpp/test/cmds/system/nix_cmd_test.cpp` reads it.
// `include_str!`-free: the Rust file reads its fixtures at run time.
//
// One TEST(nix_routing, <rust_test_name>) per `#[test]`. The Rust file is
// `#![cfg(unix)]`, kept unconditionally, and has no `#[cfg(windows)]` test, so
// nothing is dropped. The test spawns the built `rtk`, so a build without the
// binary skips (rtk::test::rtk_binary_is_built()).

#include "support/integration.hpp"

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <cstddef>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"

namespace {

/// `tempfile::TempDir`: the scratch directory the helpers hand out, dropped
/// at the end of a test. Aliased as `cpp/test/integration/diff_byte_accuracy_test.cpp` does.
using rtk::core::test_isolation::TempDir;

/// `std::env::var("PATH").unwrap_or_default()`.
std::string path_var() {
  const char* path = std::getenv("PATH");
  return path != nullptr ? std::string(path) : std::string();
}

std::string fixture(std::string_view name) {
  return fmt::format("{}/tests/fixtures/nix/{}", RTK_SOURCE_ROOT, name);
}

std::string read(std::string_view name) {
  return rtk::fs::read_to_string(rtk::Path(fixture(name))).expect("read fixture");
}

std::string shell_quote(std::string_view path) {
  return fmt::format("'{}'", rtk::str::replace(path, "'", "'\\''"));
}

/// Runs `rtk nix <args>` against a stub that replays, by its arguments, the
/// first branch that matches:
/// - first `build`: a failed build's log on stderr, exit 1;
/// - first `-v`: the `^jq` results on stdout, progress and a no-match error
///   on stderr, exit 1;
/// - third `nomatch`: progress and a no-match error on stderr, exit 1;
/// - third `everything`: one JSON line of 11 MiB on stdout;
/// - second `-f`: its stdin on stdout (`nix search -f - …`);
/// - any `--json`: a dirty flake's JSON on stdout, its warning on stderr;
/// - otherwise the `^jq` results on stdout, the warning on stderr.
///
/// `stdin` is written to rtk's stdin.
rtk::Output rtk_nix(const std::vector<std::string_view>& args, std::string_view stdin) {
  TempDir dir = rtk::test::tempdir();
  const rtk::Path stub = dir.path().join(rtk::Path("nix"));
  rtk::fs::write(
      stub,
      fmt::format("#!/bin/sh\n"
                  "if [ \"$1\" = build ]; then cat {} >&2; exit 1; fi\n"
                  "if [ \"$1\" = -v ]; then cat {}; cat {} >&2; exit 1; fi\n"
                  "if [ \"$3\" = nomatch ]; then cat {} >&2; exit 1; fi\n"
                  "if [ \"$3\" = everything ]; then printf '{{\"a\":\"'; head -c 11534336 /dev/zero | "
                  "tr '\\0' x; printf '\"}}\\n'; exit 0; fi\n"
                  "if [ \"$2\" = -f ]; then cat; exit 0; fi\n"
                  "for a in \"$@\"; do\n"
                  "  if [ \"$a\" = --json ]; then cat {}; cat {} >&2; exit 0; fi\n"
                  "done\n"
                  "cat {}; cat {} >&2\n",
                  shell_quote(fixture("build_fail_stderr.txt")),
                  shell_quote(fixture("search_jq_stdout.txt")),
                  shell_quote(fixture("search_nix235_no_match_stderr.txt")),
                  shell_quote(fixture("search_nix235_no_match_stderr.txt")),
                  shell_quote(fixture("search_dirty_flake_json_stdout.json")),
                  shell_quote(fixture("search_dirty_flake_stderr.txt")),
                  shell_quote(fixture("search_jq_stdout.txt")),
                  shell_quote(fixture("search_dirty_flake_stderr.txt"))))
      .expect("write stub");
  // `fs::metadata(&stub).permissions()` then `set_mode(0o755)` then
  // `fs::set_permissions`; compat/fs.hpp offers the mode directly.
  rtk::fs::metadata(stub).expect("stat stub");
  rtk::fs::set_permissions(stub, 0755).expect("chmod stub");

  const std::string path = fmt::format("{}:{}", dir.path().display(), path_var());
  rtk::Command cmd = rtk::test::rtk_command();
  rtk::Child child = cmd.env("PATH", path)
                         .current_dir(dir.path().display())
                         .arg("nix")
                         .args(args)
                         .stdin(rtk::Stdio::piped())
                         .stdout(rtk::Stdio::piped())
                         .stderr(rtk::Stdio::piped())
                         .spawn()
                         .expect("spawn rtk");
  {
    // The Rust writes through a `child.stdin.take()` temporary, which drops at
    // the end of the statement and closes the pipe; the block does the same, so
    // a child reading its stdin to EOF sees it before `wait_with_output`.
    std::optional<rtk::PipeWriter> in = child.take_stdin();
    in->write_all(stdin).expect("write stdin");
  }
  return std::move(child).wait_with_output().expect("wait rtk");
}

}  // namespace

TEST(nix_routing, search_is_filtered_everything_else_passes_through) {
  if (!rtk::test::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::Output out = rtk_nix({"build", "--no-link", "-f", "."}, "");
  EXPECT_EQ(out.status.code(), std::optional<int>(1));
  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stdout_), "");
  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stderr_), read("build_fail_stderr.txt"))
      << "builder log and `nix log` hint must pass through";

  out = rtk_nix({"search", "git+file:///repo", "demo", "--json"}, "");
  EXPECT_EQ(out.status.code(), std::optional<int>(0));
  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stdout_),
            read("search_dirty_flake_json_stdout.json"));
  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stderr_), read("search_dirty_flake_json_stderr.txt"));

  // `nix search nixpkgs ^ --json` is one line of 19 MB: past the runner's
  // 10 MiB capture it would be dropped whole, so `--json` passes through.
  out = rtk_nix({"search", "nixpkgs", "everything", "--json"}, "");
  EXPECT_EQ(out.status.code(), std::optional<int>(0));
  EXPECT_EQ(out.stdout_.size(), static_cast<size_t>(11534336) + std::string("{\"a\":\"\"}\n").size());

  // `-v` prints a progress line per attribute that can push the error nix
  // prints last past the runner's capture: such a search is left as printed.
  out = rtk_nix({"-v", "search", "nixpkgs", "^jq"}, "");
  EXPECT_EQ(out.status.code(), std::optional<int>(1));
  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stdout_), read("search_jq_stdout.txt"));
  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stderr_), read("search_nix235_no_match_stderr.txt"));

  // A search: stdout compacted, stderr forwarded on stderr.
  out = rtk_nix({"search", "nixpkgs", "^jq"}, "");
  const std::string stdout_text = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(out.status.code(), std::optional<int>(0));
  EXPECT_TRUE(rtk::str::starts_with(stdout_text, "Nix: 24 results (showing 20)\n")) << stdout_text;
  EXPECT_TRUE(rtk::str::contains(stdout_text, "\n… +4 more, refine the query\n")) << stdout_text;
  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stderr_), read("search_dirty_flake_stderr.txt"));

  // A failed search: its stderr, the error included, reaches the agent whole.
  out = rtk_nix({"search", "nixpkgs", "nomatch"}, "");
  EXPECT_EQ(out.status.code(), std::optional<int>(1));
  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stdout_), "");
  EXPECT_EQ(rtk::str::from_utf8_lossy(out.stderr_), read("search_nix235_no_match_stderr.txt"));

  // `nix search -f - …` reads its expression from the agent's stdin.
  out = rtk_nix({"search", "-f", "-", "", "jq"}, read("search_jq_stdout.txt"));
  const std::string stdin_stdout = rtk::str::from_utf8_lossy(out.stdout_);
  EXPECT_EQ(out.status.code(), std::optional<int>(0));
  EXPECT_TRUE(rtk::str::starts_with(stdin_stdout, "Nix: 24 results (showing 20)\n")) << stdin_stdout;
}
