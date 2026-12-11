// Tests for src/cmds/system/pipe_cmd.rs.
#include "cmds/system/pipe_cmd.hpp"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "compat/fs.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "core/user_dirs.hpp"
#include "core/user_env.hpp"

namespace {

using rtk::cmds::system::pipe_cmd::auto_detect_filter;
using rtk::cmds::system::pipe_cmd::detail::apply_filter;
using rtk::cmds::system::pipe_cmd::detail::find_wrapper;
using rtk::cmds::system::pipe_cmd::detail::go_test_wrapper;
using rtk::cmds::system::pipe_cmd::detail::grep_wrapper;
using rtk::cmds::system::pipe_cmd::detail::git_diff_wrapper;
using rtk::cmds::system::pipe_cmd::detail::git_log_wrapper;
using rtk::cmds::system::pipe_cmd::detail::parse_pipe_grep_line;
using rtk::cmds::system::pipe_cmd::resolve_filter;
using sv = std::string_view;

size_t count_tokens(sv s) { return rtk::str::split_whitespace(s).size(); }

/// Rust's nested `fn panicking_filter(_input: &str) -> String` — a C++ file has no nested
/// function, so it is a file-scope one that `apply_filter` gets as a function pointer.
std::string panicking_filter(std::string_view /*_input*/) { rtk::panic("filter bug"); }

}  // namespace

TEST(pipe_cmd, test_auto_detect_phpunit_banner) {
  // The phpunit banner must route to the phpunit filter with no -f flag.
  const std::string input = "PHPUnit 11.0.0 by Sebastian Bergmann and contributors.\n\n...  3 / 3 (100%)\n\nOK (3 tests, 5 assertions)\n";
  const auto f = auto_detect_filter(input);
  const std::string out = f(input);
  EXPECT_TRUE(rtk::str::starts_with(out, "PHPUnit:")) << "out=" << out;
}

TEST(pipe_cmd, test_auto_detect_phpunit_not_misrouted_by_author_mention) {
  // Text that merely mentions the author (LICENSE, git log, composer meta)
  // must pass through untouched, not route to the phpunit filter.
  const std::string input =
      "commit abc123\nAuthor: written by Sebastian Bergmann and contributors\n\n    Update changelog\n";
  const auto f = auto_detect_filter(input);
  const std::string out = f(input);
  EXPECT_EQ(out, input) << "should pass through unchanged, got: " << out;
}

TEST(pipe_cmd, test_pipe_pytest_strips_ansi_before_parsing) {
  // A colored pytest summary must not be reported as "No tests collected".
  const std::string input =
      "\x1b[32m===== \x1b[32m\x1b[1m12 passed\x1b[0m\x1b[32m in 21.90s\x1b[0m\x1b[32m =====\x1b[0m\n";
  const auto f = rtk::expect(resolve_filter("pytest"), "pytest filter must exist");
  const std::string out = f(input);
  EXPECT_TRUE(rtk::str::contains(out, "12 passed")) << "out=" << out;
  EXPECT_FALSE(rtk::str::contains(out, "No tests collected")) << "out=" << out;
}

TEST(pipe_cmd, test_resolve_filter_phpunit) { EXPECT_TRUE(resolve_filter("phpunit").has_value()); }

TEST(pipe_cmd, test_resolve_filter_cargo_test) {
  const auto f = rtk::expect(resolve_filter("cargo-test"), "cargo-test filter must exist");
  const std::string out = f("test result: ok. 5 passed; 0 failed");
  EXPECT_TRUE(rtk::str::contains(out, "passed") || rtk::str::contains(out, "PASS")) << "out=" << out;
}

TEST(pipe_cmd, test_resolve_filter_cargo_alias) { EXPECT_TRUE(resolve_filter("cargo").has_value()); }

TEST(pipe_cmd, test_resolve_filter_grep) {
  const auto f = rtk::expect(resolve_filter("grep"), "grep filter must exist");
  const std::string input = "src/main.rs:42:fn main() {\nsrc/lib.rs:10:pub fn helper() {}\n";
  const std::string out = f(input);
  EXPECT_TRUE(rtk::str::contains(out, "main.rs") || rtk::str::contains(out, "matches")) << "out=" << out;
}

TEST(pipe_cmd, test_resolve_filter_rg_alias) { EXPECT_TRUE(resolve_filter("rg").has_value()); }

TEST(pipe_cmd, test_resolve_filter_pytest) { EXPECT_TRUE(resolve_filter("pytest").has_value()); }

TEST(pipe_cmd, go_test_wrapper_preserves_non_event_input) {
  for (const std::string& input :
       {std::string(""), std::string(" \n\t\n"),
        std::string("ok  \texample.com/proj\t0.001s\nFAIL\texample.com/other\t0.002s\n"),
        std::string(R"re({"Action":"pass"})re"),
        std::string(R"re({"Action":"unknown","Package":"example.com/proj"})re"),
        std::string(R"re({"Action":"output","Package":"example.com/proj","Output":42})re"),
        std::string(R"re({"Action":"output","Package":"example.com/proj","message":"setup failed"})re"),
        std::string(
            R"re({"Action":"build-output","ImportPath":"example.com/proj","message":"compile failed"})re")}) {
    EXPECT_EQ(go_test_wrapper(input), input);
  }
}

TEST(pipe_cmd, go_test_wrapper_keeps_build_event_filtering) {
  const std::string input =
      "{\"Action\":\"build-output\",\"ImportPath\":\"example.com/proj\",\"Output\":\"main.go:4: "
      "undefined: missing\\n\"}\n"
      "{\"Action\":\"build-fail\",\"ImportPath\":\"example.com/proj\"}\n"
      "{\"Action\":\"fail\",\"Package\":\"example.com/proj\",\"FailedBuild\":\"example.com/proj\"}\n";
  const std::string shown = go_test_wrapper(input);
  EXPECT_TRUE(rtk::str::contains(shown, "main.go:4: undefined: missing")) << shown;
  EXPECT_NE(shown, input);
}

TEST(pipe_cmd, test_resolve_filter_go_test) { EXPECT_TRUE(resolve_filter("go-test").has_value()); }
TEST(pipe_cmd, test_resolve_filter_ctest) { EXPECT_TRUE(resolve_filter("ctest").has_value()); }
TEST(pipe_cmd, test_resolve_filter_tsc) { EXPECT_TRUE(resolve_filter("tsc").has_value()); }
TEST(pipe_cmd, test_resolve_filter_vitest) { EXPECT_TRUE(resolve_filter("vitest").has_value()); }
TEST(pipe_cmd, test_resolve_filter_git_log) { EXPECT_TRUE(resolve_filter("git-log").has_value()); }
TEST(pipe_cmd, test_resolve_filter_git_diff) { EXPECT_TRUE(resolve_filter("git-diff").has_value()); }
TEST(pipe_cmd, test_resolve_filter_git_status) { EXPECT_TRUE(resolve_filter("git-status").has_value()); }
TEST(pipe_cmd, test_resolve_filter_log) { EXPECT_TRUE(resolve_filter("log").has_value()); }

TEST(pipe_cmd, test_resolve_filter_unknown_returns_none) {
  EXPECT_FALSE(resolve_filter("nonexistent-filter").has_value());
}

TEST(pipe_cmd, test_auto_detect_cargo_test) {
  const std::string input = "test result: ok. 5 passed; 0 failed; 0 ignored; 0 measured\n";
  const auto f = auto_detect_filter(input);
  EXPECT_FALSE(f(input).empty());
}

TEST(pipe_cmd, test_auto_detect_pytest) {
  const std::string input = "=== test session starts ===\ncollected 3 items\n";
  const auto f = auto_detect_filter(input);
  EXPECT_FALSE(f(input).empty());
}

TEST(pipe_cmd, test_auto_detect_grep_format) {
  const std::string input = "src/main.rs:42:fn main() {\nsrc/lib.rs:10:pub fn helper() {}\n";
  const auto f = auto_detect_filter(input);
  EXPECT_FALSE(f(input).empty());
}

TEST(pipe_cmd, test_auto_detect_go_test_ndjson) {
  const std::string input =
      R"re({"Time":"2024-01-01T00:00:00Z","Action":"run","Package":"example/pkg"}
{"Time":"2024-01-01T00:00:01Z","Action":"pass","Package":"example/pkg","Elapsed":0.5}
)re";
  const auto f = auto_detect_filter(input);
  EXPECT_FALSE(f(input).empty());
}

TEST(pipe_cmd, test_auto_detect_ctest) {
  const std::string input =
      "Internal ctest changing into directory: /tmp/build\n"
      "Test project /tmp/build\n"
      "1/1 Test #1: smoke ...........................   Passed    0.01 sec\n"
      "100% tests passed, 0 tests failed out of 1\n"
      "Total Test time (real) =   0.01 sec\n";
  const auto f = auto_detect_filter(input);
  EXPECT_TRUE(rtk::str::contains(f(input), "ctest: 1/1 passed")) << "out=" << f(input);
}

TEST(pipe_cmd, test_auto_detect_ctest_without_tests) {
  const std::string input = "Test project /tmp/build\nNo tests were found!!!\n";
  const auto f = auto_detect_filter(input);
  EXPECT_EQ(f(input), "ctest: no tests found");
}

TEST(pipe_cmd, test_auto_detect_ctest_before_summary_enters_first_kilobyte) {
  std::string input = "Test project /tmp/build\n";
  for (size_t index = 1; index <= 40; ++index) {
    input.append(fmt::format(
        "{}/40 Test #{}: case_{} ...........................   Passed    0.01 sec\n", index, index,
        index));
  }
  input.append("100% tests passed, 0 tests failed out of 40\n");

  const auto f = auto_detect_filter(input);
  const std::string out = f(input);

  EXPECT_TRUE(rtk::str::contains(out, "ctest: 40/40 passed")) << out;
}

TEST(pipe_cmd, test_auto_detect_ctest_rejects_keyword_only_output) {
  const std::string input = "Test project migration status\nTest # notes\n100% tests passed\n";
  const auto f = auto_detect_filter(input);
  EXPECT_EQ(f(input), input);
}

TEST(pipe_cmd, test_auto_detect_unknown_returns_identity) {
  const std::string input = "some random text that doesn't match any filter pattern\n";
  const auto f = auto_detect_filter(input);
  EXPECT_EQ(f(input), input);
}

TEST(pipe_cmd, test_git_log_wrapper) {
  const std::string input =
      "abc1234 Fix bug in parser (2 days ago) <alice>\n"
      "def5678 Add new feature (3 days ago) <bob>\n";
  EXPECT_FALSE(git_log_wrapper(input).empty());
}

TEST(pipe_cmd, test_git_diff_wrapper) {
  const std::string input =
      "diff --git a/src/main.rs b/src/main.rs\n"
      "--- a/src/main.rs\n"
      "+++ b/src/main.rs\n"
      "@@ -1,3 +1,4 @@\n"
      "+// new comment\n"
      " fn main() {}\n";
  EXPECT_FALSE(git_diff_wrapper(input).empty());
}

TEST(pipe_cmd, test_resolve_filter_find) {
  const auto f = rtk::expect(resolve_filter("find"), "find filter must exist");
  const std::string input = "./src/main.rs\n./src/lib.rs\n./tests/foo.rs\n";
  const std::string out = f(input);
  EXPECT_TRUE(rtk::str::contains(out, "3 files")) << "out=" << out;
}

TEST(pipe_cmd, test_resolve_filter_fd_alias) { EXPECT_TRUE(resolve_filter("fd").has_value()); }

TEST(pipe_cmd, test_auto_detect_find_paths) {
  const std::string input = "./src/main.rs\n./src/lib.rs\n./src/cmd/mod.rs\n./tests/foo.rs\n";
  const auto f = auto_detect_filter(input);
  const std::string out = f(input);
  EXPECT_TRUE(rtk::str::contains(out, "4 files")) << "out=" << out;
}

TEST(pipe_cmd, test_auto_detect_find_absolute_paths) {
  const std::string input =
      "/home/user/src/main.rs\n/home/user/src/lib.rs\n/home/user/tests/foo.rs\n";
  const auto f = auto_detect_filter(input);
  const std::string out = f(input);
  EXPECT_TRUE(rtk::str::contains(out, "3 files")) << "out=" << out;
}

TEST(pipe_cmd, test_auto_detect_find_not_triggered_for_few_lines) {
  const std::string input = "./src/main.rs\n./src/lib.rs\n";
  const auto f = auto_detect_filter(input);
  EXPECT_EQ(f(input), input);
}

TEST(pipe_cmd, test_auto_detect_find_not_triggered_for_grep_output) {
  const std::string input = "src/main.rs:42:fn main() {\nsrc/lib.rs:10:pub fn helper() {}\nsrc/a.rs:1:x\n";
  const auto f = auto_detect_filter(input);
  const std::string out = f(input);
  EXPECT_FALSE(rtk::str::contains(out, "files")) << "should not trigger find filter: out=" << out;
}

TEST(pipe_cmd, test_auto_detect_empty_input_is_identity) {
  const auto f = auto_detect_filter("");
  EXPECT_EQ(f(""), "");
}

TEST(pipe_cmd, test_auto_detect_multibyte_at_1024_boundary) {
  // Build input where byte 1024 falls inside a multi-byte char (é = 2 bytes)
  std::string input = rtk::str::repeat("a", 1023);
  input.append("é");  // 2-byte char starting at byte 1023, ends at 1025
  const auto f = auto_detect_filter(input);
  EXPECT_EQ(f(input), input);
}

TEST(pipe_cmd, test_auto_detect_single_line_unknown) {
  const std::string input = "hello world\n";
  const auto f = auto_detect_filter(input);
  EXPECT_EQ(f(input), input);
}

TEST(pipe_cmd, test_resolve_filter_go_build) { EXPECT_TRUE(resolve_filter("go-build").has_value()); }
TEST(pipe_cmd, test_resolve_filter_mypy) { EXPECT_TRUE(resolve_filter("mypy").has_value()); }
TEST(pipe_cmd, test_resolve_filter_ruff_check) { EXPECT_TRUE(resolve_filter("ruff-check").has_value()); }
TEST(pipe_cmd, test_resolve_filter_ruff_format) { EXPECT_TRUE(resolve_filter("ruff-format").has_value()); }
TEST(pipe_cmd, test_resolve_filter_sqlfluff_lint) {
  EXPECT_TRUE(resolve_filter("sqlfluff-lint").has_value());
}
TEST(pipe_cmd, test_resolve_filter_prettier) { EXPECT_TRUE(resolve_filter("prettier").has_value()); }

TEST(pipe_cmd, test_panicking_filter_returns_passthrough) {
  const std::string input = "some output\n";
  const std::string result = apply_filter(panicking_filter, input);
  EXPECT_EQ(result, input);
}

TEST(pipe_cmd, test_grep_wrapper_token_savings) {
  // Realistic rg output: 200 matches across 10 files (20 per file → 10 shown + truncation)
  std::string input;
  for (size_t file_idx = 1; file_idx <= 10; ++file_idx) {
    for (size_t line = 1; line <= 20; ++line) {
      input.append(fmt::format(
          "src/cmds/module{}/handler.rs:{}:    let result = process_request(ctx, &payload).await?;\n",
          file_idx, line * 10));
    }
  }
  const rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  const std::string output = rtk::core::test_isolation::with_root(tmp.path(), [&] { return grep_wrapper(input); });
  const double savings = 100.0 - (static_cast<double>(count_tokens(output)) /
                                  static_cast<double>(count_tokens(input)) * 100.0);
  EXPECT_GE(savings, 40.0)  // TODO: grep pipe filter below 60% target — improve grouping
      << fmt::format("grep filter: expected ≥40% savings, got {:.1f}% (in={}, out={})", savings,
                     count_tokens(input), count_tokens(output));
}

TEST(pipe_cmd, test_find_wrapper_token_savings) {
  // Realistic find output: 500 files across 30 dirs (20-dir cap + 10-file cap both trigger)
  std::string input;
  for (size_t dir = 1; dir <= 30; ++dir) {
    for (size_t file = 1; file <= 17; ++file) {
      input.append(
          fmt::format("./src/components/feature{}/sub_{}/component_{}.tsx\n", dir, dir, file));
    }
  }
  const std::string output = find_wrapper(input);
  const double savings = 100.0 - (static_cast<double>(count_tokens(output)) /
                                  static_cast<double>(count_tokens(input)) * 100.0);
  EXPECT_GE(savings, 40.0)  // TODO: find pipe filter below 60% target — improve grouping
      << fmt::format("find filter: expected ≥40% savings, got {:.1f}% (in={}, out={})", savings,
                     count_tokens(input), count_tokens(output));
}

TEST(pipe_cmd, test_auto_detect_mypy_output) {
  const std::string input =
      "src/app.py:42: error: Argument 1 has incompatible type [arg-type]\n"
      "src/utils.py:10: error: Missing return statement [return]\n"
      "Found 2 errors in 2 files\n";
  const auto f = auto_detect_filter(input);
  EXPECT_FALSE(f(input).empty());
}

TEST(pipe_cmd, test_parse_pipe_grep_line_unix_and_windows_paths) {
  EXPECT_EQ(parse_pipe_grep_line("src/main.rs:42:fn main() {"),
            std::make_tuple(sv("src/main.rs"), sv("42"), sv("fn main() {")));
  EXPECT_EQ(parse_pipe_grep_line(R"re(C:\proj\src\main.rs:42:fn main())re"),
            std::make_tuple(sv(R"re(C:\proj\src\main.rs)re"), sv("42"), sv("fn main()")));
  EXPECT_EQ(parse_pipe_grep_line("D:/repo/lib.rs:7:let x: i32 = Foo::bar();"),
            std::make_tuple(sv("D:/repo/lib.rs"), sv("7"), sv("let x: i32 = Foo::bar();")));
  EXPECT_EQ(parse_pipe_grep_line(R"re(e:\work\mod.rs:100:let url = 'http://localhost:8080';)re"),
            std::make_tuple(sv(R"re(e:\work\mod.rs)re"), sv("100"),
                            sv("let url = 'http://localhost:8080';")));
  EXPECT_EQ(parse_pipe_grep_line(R"re(C:\proj\src\main.rs)re"), std::nullopt);
  EXPECT_EQ(parse_pipe_grep_line(":42:missing_file"), std::nullopt);
  EXPECT_EQ(parse_pipe_grep_line(R"re(C:\:42:missing_filename)re"), std::nullopt);
  EXPECT_EQ(parse_pipe_grep_line("src/main.rs:not_a_num:fn main()"), std::nullopt);
}

TEST(pipe_cmd, test_grep_wrapper_and_auto_detect_windows_paths) {
  const std::string backslash_input =
      "C:\\proj\\src\\main.rs:42:fn main()\n"
      "C:\\proj\\src\\main.rs:50:    let x: usize = Foo::bar();\n";
  const auto f_back = auto_detect_filter(backslash_input);
  const std::string out_back = f_back(backslash_input);
  EXPECT_TRUE(rtk::str::contains(out_back, "2 matches in 1F:")) << "out=" << out_back;
  EXPECT_TRUE(rtk::str::contains(out_back, R"re([file] C:\proj\src\main.rs (2):)re")) << "out=" << out_back;
  EXPECT_TRUE(rtk::str::contains(out_back, "  42: fn main()")) << "out=" << out_back;
  EXPECT_TRUE(rtk::str::contains(out_back, "  50: let x: usize = Foo::bar();")) << "out=" << out_back;

  const std::string slash_input = "D:/repo/lib.rs:7:let x = 1;\n";
  const auto f_slash = auto_detect_filter(slash_input);
  const std::string out_slash = f_slash(slash_input);
  EXPECT_TRUE(rtk::str::contains(out_slash, "1 matches in 1F:")) << "out=" << out_slash;
  EXPECT_TRUE(rtk::str::contains(out_slash, "[file] D:/repo/lib.rs (1):")) << "out=" << out_slash;
  EXPECT_TRUE(rtk::str::contains(out_slash, "   7: let x = 1;")) << "out=" << out_slash;
}

TEST(pipe_cmd, test_grep_wrapper_mixed_windows_and_unix_paths) {
  const std::string input =
      "C:\\proj\\src\\main.rs:42:fn main()\n"
      "D:/repo/lib.rs:7:let x = 1;\n"
      "src/unix.rs:19:pub fn run() {}\n";
  const auto f = auto_detect_filter(input);
  const std::string out = f(input);
  EXPECT_TRUE(rtk::str::contains(out, "3 matches in 3F:")) << "out=" << out;
  EXPECT_TRUE(rtk::str::contains(out, R"re([file] C:\proj\src\main.rs (1):)re")) << "out=" << out;
  EXPECT_TRUE(rtk::str::contains(out, "[file] D:/repo/lib.rs (1):")) << "out=" << out;
  EXPECT_TRUE(rtk::str::contains(out, "[file] src/unix.rs (1):")) << "out=" << out;
}

TEST(pipe_cmd, test_grep_wrapper_truncation_emits_tee_tail_hint) {
  std::string input;
  for (size_t line_num = 1; line_num <= 15; ++line_num) {
    input.append(fmt::format(
        "src/cmds/system/pipe_cmd.rs:{}:    let item_{} = compute_value({});\n", line_num, line_num,
        line_num));
  }

  // 1. Legacy file tee mode writes recovery file into RTK_TEE_DIR and emits tail -n +11 hint
  const rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  const rtk::Path tee_dir = tmp.path().join(rtk::Path("tee"));
  rtk::core::test_isolation::with_root(tmp.path(), [&] {
    const std::optional<rtk::PathBuf> cfg_dir = rtk::core::user_dirs::config();
    ASSERT_TRUE(cfg_dir.has_value()) << "test config dir";
    rtk::fs::create_dir_all(*cfg_dir).unwrap();
    rtk::fs::write(cfg_dir->join(rtk::Path("config.toml")), "[retriever]\nmode = \"tee\"\n").unwrap();

    rtk::core::user_env::with_path(
        "RTK_TEE_DIR", std::optional<rtk::PathBuf>(tee_dir), [&] {
          const std::string out = grep_wrapper(input);
          EXPECT_TRUE(rtk::str::contains(out, "  +5 [see remaining: tail -n +11 ")) << "expected tee tail hint in output, got:\n" << out;
          size_t logs = 0;
          std::optional<std::string> saved;
          const std::vector<rtk::fs::DirEntry> entries = rtk::fs::read_dir(tee_dir).expect("tee dir created");
          for (const rtk::fs::DirEntry& e : entries) {
            const std::optional<std::string> ext = e.path.extension();
            if (ext.has_value() && *ext == "log") {
              ++logs;
              saved = rtk::fs::read_to_string(e.path).expect("read tee log");
            }
          }
          EXPECT_EQ(logs, 1u) << "expected 1 tee log file";
          ASSERT_TRUE(saved.has_value());
          EXPECT_EQ(rtk::str::lines(*saved).size(), 15u);
          EXPECT_TRUE(rtk::str::contains(*saved, "src/cmds/system/pipe_cmd.rs:15:"));
        });
  });

  // 2. Default sqlite recall mode emits recall hint
  const rtk::core::test_isolation::TempDir tmp_sqlite = rtk::core::test_isolation::tempdir();
  rtk::core::test_isolation::with_root(tmp_sqlite.path(), [&] {
    const std::string out = grep_wrapper(input);
    EXPECT_TRUE(rtk::str::contains(out, "  +5 [+5 hidden: rtk recall ")) << "expected recall hint in default mode, got:\n" << out;
  });

  // 3. Disabled recovery falls back to bare +N count
  rtk::core::user_env::with_vars({{"RTK_RECALL", std::optional<std::string_view>("0")}}, [&] {
    const std::string out = grep_wrapper(input);
    EXPECT_TRUE(rtk::str::contains(out, "  +5\n")) << "expected bare +5 when recovery is disabled, got:\n" << out;
    EXPECT_FALSE(rtk::str::contains(out, "[see remaining:") || rtk::str::contains(out, "rtk recall"));
  });
}
