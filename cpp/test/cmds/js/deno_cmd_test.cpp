// Port of the `#[cfg(test)] mod tests` block of src/cmds/js/deno_cmd.rs.

#include "cmds/js/deno_cmd.hpp"

#include "compat/str.hpp"
#include "support/fixture.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using rtk::cmds::js::deno_cmd::detail::chose_output_format;
using rtk::cmds::js::deno_cmd::filter_deno_output;

/// Rust's `out.len() as f64` — the byte length.
double byte_len(const std::string& s) { return static_cast<double>(s.size()); }

}  // namespace

TEST(deno_cmd, test_filter_deno_output_savings_on_real_output) {
  // deno colorizes even when piped, and the filter keeps every
  // diagnostic, so the reduction is in bytes rather than in content.
  struct Case {
    const char* name;
    const char* path;
    double floor;
  };
  const Case cases[] = {
      {"lint", "tests/fixtures/deno_lint_raw.txt", 40.0},
      {"check", "tests/fixtures/deno_check_raw.txt", 50.0},
  };
  for (const auto& c : cases) {
    std::string raw = rtk::test::fixture(c.path);
    std::string out = filter_deno_output(raw);
    double savings = 100.0 - (byte_len(out) / byte_len(raw) * 100.0);
    EXPECT_GE(savings, c.floor) << "deno " << c.name << ": expected >=" << c.floor
                                << "% byte savings, got " << savings << "%";
  }
}

TEST(deno_cmd, test_filter_deno_lint_keeps_every_diagnostic) {
  std::string raw = rtk::test::fixture("tests/fixtures/deno_lint_raw.txt");
  std::string out = filter_deno_output(raw);
  for (const char* rule : {"no-var", "no-unused-vars", "prefer-const", "no-explicit-any"}) {
    EXPECT_TRUE(rtk::str::contains(out, rule)) << rule << " dropped from: " << out;
  }
}

TEST(deno_cmd, test_filter_deno_output_strips_download) {
  std::string input = R"(Download https://deno.land/std@0.200.0/path/mod.ts
Download https://deno.land/x/oak@v12.6.1/mod.ts
error: Expected ';' at main.ts:5:10
some warning here)";

  std::string result = filter_deno_output(input);
  EXPECT_FALSE(rtk::str::contains(result, "Download "));
  EXPECT_TRUE(rtk::str::contains(result, "error: Expected ';' at main.ts:5:10"));
  EXPECT_TRUE(rtk::str::contains(result, "some warning here"));
}

TEST(deno_cmd, test_filter_deno_output_strips_download_lines) {
  // Download lines appear only on a cold cache; the diagnostics that
  // follow them are the point of the run and must survive.
  std::string input =
      "Download https://deno.land/std@0.200.0/path/mod.ts\n"
      "Download https://deno.land/x/oak@v12.6.1/mod.ts\n"
      "Check file:///project/main.ts\n"
      "error: Expected ';' at main.ts:5:10\n";
  std::string output = filter_deno_output(input);
  EXPECT_FALSE(rtk::str::contains(output, "Download ")) << output;
  EXPECT_TRUE(rtk::str::contains(output, "error: Expected ';'")) << output;
  EXPECT_TRUE(rtk::str::contains(output, "Check file:///project/main.ts")) << output;
}

TEST(deno_cmd, test_filter_deno_output_empty) {
  std::string input = R"(Download https://deno.land/std@0.200.0/path/mod.ts

Download https://deno.land/x/oak@v12.6.1/mod.ts

)";

  std::string result = filter_deno_output(input);
  EXPECT_EQ(result, "ok");
}

TEST(deno_cmd, test_filter_deno_strips_ansi) {
  std::string input =
      "\x1b[33mDownload https://deno.land/std@0.200.0/path/mod.ts\x1b[0m\n"
      "\x1b[31merror: something\x1b[0m\n";
  std::string result = filter_deno_output(input);
  EXPECT_FALSE(rtk::str::contains(result, "Download"));
  EXPECT_TRUE(rtk::str::contains(result, "error: something"));
}

TEST(deno_cmd, test_filter_deno_preserves_check_lines) {
  std::string input = "Check file:///project/main.ts\n";
  std::string result = filter_deno_output(input);
  EXPECT_TRUE(rtk::str::contains(result, "Check"));
}

TEST(deno_cmd, test_filter_deno_preserves_errors_strips_downloads) {
  std::string input = R"(Download https://deno.land/std@0.210.0/path/mod.ts
error: Module not found "https://deno.land/x/nonexistent/mod.ts"
)";
  std::string result = filter_deno_output(input);
  EXPECT_TRUE(rtk::str::contains(result, "error:"));
  EXPECT_TRUE(rtk::str::contains(result, "Module not found"));
  EXPECT_FALSE(rtk::str::contains(result, "Download"));
}

TEST(deno_cmd, test_chose_output_format_detects_a_named_reporter) {
  for (const char* a : {"--reporter=junit", "--reporter", "--junit-path", "--junit-path=r.xml"}) {
    const std::vector<std::string> args = {a};
    EXPECT_TRUE(chose_output_format(args)) << a;
  }
  for (const char* a : {"--allow-all", "--filter=x", "report"}) {
    const std::vector<std::string> args = {a};
    EXPECT_FALSE(chose_output_format(args)) << a;
  }
}
