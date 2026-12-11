// Tests for core/utils.cpp, translated from the `#[cfg(test)] mod tests` and
// `#[cfg(all(test, unix))] mod owner_only_tests` of src/core/utils.rs.
// Inputs, assertions and assertion messages are the Rust ones.
//
// `#[cfg(target_os = "windows")]` tests (the PATHEXT resolution group, the two
// `child_arg` re-encoding ones and `mod windows_tests`) are dropped with the
// Windows target, per PORTING.md.
#include <gtest/gtest.h>

#include <unistd.h>

#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/json.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/test_isolation.hpp"
#include "core/utils.hpp"
#include "text/lib.hpp"

namespace {

using rtk::core::utils::MissingTool;
using rtk::Path;
using rtk::PathBuf;

/// A byte string built from an explicit list, so a `&[u8]` literal keeps every
/// byte the Rust test names (a C++ `"\xB2E"` would read as one escape).
std::string bytes(std::initializer_list<int> values) {
  std::string out;
  out.reserve(values.size());
  for (int v : values) out.push_back(static_cast<char>(v));
  return out;
}

/// `std::os::unix::fs::PermissionsExt::mode() & 0o777` for a path.
uint32_t mode_of(const Path& path) {
  rtk::fs::Metadata meta = std::move(rtk::fs::metadata(path)).unwrap();
  return meta.mode & 0777;
}

/// `args.contains(&s.to_string())`
bool contains(const std::vector<std::string>& args, std::string_view s) {
  for (const std::string& a : args) {
    if (a == s) return true;
  }
  return false;
}

/// `{args:?}`, as the Rust assertion messages print it.
std::string debug_list(const std::vector<std::string>& args) {
  std::string out = "[";
  for (size_t i = 0; i < args.size(); ++i) {
    if (i > 0) out += ", ";
    out += rtk::str::debug(args[i]);
  }
  out += "]";
  return out;
}

TEST(utils, sanitize_for_terminal_strips_escape_bytes_but_keeps_layout) {
  const std::string hostile =
      "error at line 3:\n  message = \"\x1b[31mred\x1b[0m\"\tend";
  const std::string clean = rtk::core::utils::sanitize_for_terminal(hostile);
  EXPECT_FALSE(rtk::str::contains(clean, U'\x1b')) << rtk::str::debug(clean);
  EXPECT_TRUE(rtk::str::contains(clean, "red"));
  EXPECT_TRUE(rtk::str::contains(clean, U'\n') && rtk::str::contains(clean, U'\t'));
}

TEST(utils, test_strip_leading_bom_helper) {
  // Direct unit test on the helper so future refactors can't
  // regress the loop semantics without a clear failure signal.
  EXPECT_EQ(rtk::core::utils::strip_leading_bom(""), "");
  EXPECT_EQ(rtk::core::utils::strip_leading_bom("hello"), "hello");
  EXPECT_EQ(rtk::core::utils::strip_leading_bom("\xEF\xBB\xBF" "hello"), "hello");
  EXPECT_EQ(rtk::core::utils::strip_leading_bom("\xEF\xBB\xBF\xEF\xBB\xBF" "hello"), "hello");
  EXPECT_EQ(rtk::core::utils::strip_leading_bom("\xEF\xBB\xBF\xEF\xBB\xBF\xEF\xBB\xBF" "hello"),
            "hello");
  // BOM in the middle is preserved (not "leading").
  EXPECT_EQ(rtk::core::utils::strip_leading_bom("a\xEF\xBB\xBF" "b"), "a\xEF\xBB\xBF" "b");
}

TEST(utils, test_from_json_str_strips_bom) {
  rtk::json::Value v =
      std::move(rtk::core::utils::from_json_str<rtk::json::Value>("\xEF\xBB\xBF" "{\"foo\": 1}")).unwrap();
  EXPECT_EQ(v["foo"], 1);
}

TEST(utils, test_from_json_str_no_bom) {
  rtk::json::Value v =
      std::move(rtk::core::utils::from_json_str<rtk::json::Value>("{\"foo\": 1}")).unwrap();
  EXPECT_EQ(v["foo"], 1);
}

TEST(utils, test_from_json_str_borrowed_type) {
  // Deserialize<'a> (not DeserializeOwned) must keep zero-copy
  // borrowing working through the wrapper.
  GTEST_SKIP() << "serde's Deserialize<'a> borrowed form has no C++ counterpart; "
                  "from_json_str's T must be a type with static from_json";
}

TEST(utils, test_truncate_short_string) {
  EXPECT_EQ(rtk::core::utils::truncate("hello", 10), "hello");
}

TEST(utils, test_truncate_long_string) {
  const std::string result = rtk::core::utils::truncate("hello world", 8);
  EXPECT_EQ(result, "hello...");
}

TEST(utils, test_truncate_exact_length) {
  EXPECT_EQ(rtk::core::utils::truncate("hello", 5), "hello");
}

TEST(utils, test_truncate_edge_case) {
  // max_len < 3 returns just "..."
  EXPECT_EQ(rtk::core::utils::truncate("hello", 2), "...");
  // When string length equals max_len, return as is
  EXPECT_EQ(rtk::core::utils::truncate("abc", 3), "abc");
  // When string is longer and max_len is exactly 3, return "..."
  EXPECT_EQ(rtk::core::utils::truncate("hello world", 3), "...");
}

TEST(utils, test_composer_bin_dirs_use_default_when_unconfigured) {
  EXPECT_EQ(rtk::core::utils::detail::composer_bin_dirs_from(std::nullopt, std::nullopt),
            (std::vector<PathBuf>{PathBuf("vendor/bin")}));
}

TEST(utils, test_composer_bin_dirs_prefer_env_override) {
  const std::string composer_json = R"({"config":{"bin-dir":"tools/bin"}})";
  EXPECT_EQ(rtk::core::utils::detail::composer_bin_dirs_from("custom/bin", composer_json),
            (std::vector<PathBuf>{PathBuf("custom/bin"), PathBuf("vendor/bin")}));
}

TEST(utils, test_composer_bin_dirs_read_composer_config) {
  const std::string composer_json = R"({"config":{"bin-dir":"tools/bin"}})";
  EXPECT_EQ(rtk::core::utils::detail::composer_bin_dirs_from(std::nullopt, composer_json),
            (std::vector<PathBuf>{PathBuf("tools/bin"), PathBuf("vendor/bin")}));
}

TEST(utils, test_strip_ansi_simple) {
  const std::string input = "\x1b[31mError\x1b[0m";
  EXPECT_EQ(rtk::core::utils::strip_ansi(input), "Error");
}

TEST(utils, test_strip_ansi_multiple) {
  const std::string input = "\x1b[1m\x1b[32mSuccess\x1b[0m\x1b[0m";
  EXPECT_EQ(rtk::core::utils::strip_ansi(input), "Success");
}

TEST(utils, test_strip_ansi_no_codes) {
  EXPECT_EQ(rtk::core::utils::strip_ansi("plain text"), "plain text");
}

TEST(utils, test_strip_ansi_complex) {
  const std::string input = "\x1b[32mGreen\x1b[0m normal \x1b[31mRed\x1b[0m";
  EXPECT_EQ(rtk::core::utils::strip_ansi(input), "Green normal Red");
}

TEST(utils, test_format_tokens_millions) {
  EXPECT_EQ(rtk::core::utils::format_tokens(1234567), "1.2M");
  EXPECT_EQ(rtk::core::utils::format_tokens(12345678), "12.3M");
}

TEST(utils, test_format_tokens_thousands) {
  EXPECT_EQ(rtk::core::utils::format_tokens(59234), "59.2K");
  EXPECT_EQ(rtk::core::utils::format_tokens(1000), "1.0K");
}

TEST(utils, test_format_tokens_small) {
  EXPECT_EQ(rtk::core::utils::format_tokens(694), "694");
  EXPECT_EQ(rtk::core::utils::format_tokens(0), "0");
}

TEST(utils, test_ok_confirmation_with_detail) {
  EXPECT_EQ(rtk::core::utils::ok_confirmation("merged", "#42"), "ok merged #42");
  EXPECT_EQ(rtk::core::utils::ok_confirmation("created", "PR #5 https://github.com/foo/bar/pull/5"),
            "ok created PR #5 https://github.com/foo/bar/pull/5");
}

TEST(utils, test_ok_confirmation_no_detail) {
  EXPECT_EQ(rtk::core::utils::ok_confirmation("commented", ""), "ok commented");
}

TEST(utils, test_detect_package_manager_default) {
  // In the test environment (rtk repo), there's no JS lockfile
  // so it should default to "npm"
  const std::string_view pm = rtk::core::utils::detect_package_manager();
  const std::vector<std::string_view> known = {"pnpm", "yarn", "bun", "npm"};
  bool contained = false;
  for (std::string_view k : known) {
    if (k == pm) contained = true;
  }
  EXPECT_TRUE(contained);
}

TEST(utils, test_truncate_multibyte_thai) {
  // Thai characters are 3 bytes each
  const std::string thai = "สวัสดีครับ";
  const std::string result = rtk::core::utils::truncate(thai, 5);
  // Should not panic, should produce valid UTF-8
  EXPECT_TRUE(result.size() <= thai.size());
  EXPECT_TRUE(rtk::str::ends_with(result, "..."));
}

TEST(utils, test_truncate_multibyte_emoji) {
  const std::string emoji = "🎉🎊🎈🎁🎂🎄🎃🎆🎇✨";
  const std::string result = rtk::core::utils::truncate(emoji, 5);
  EXPECT_TRUE(rtk::str::ends_with(result, "..."));
}

TEST(utils, test_truncate_multibyte_cjk) {
  const std::string cjk = "你好世界测试字符串";
  const std::string result = rtk::core::utils::truncate(cjk, 6);
  EXPECT_TRUE(rtk::str::ends_with(result, "..."));
}

TEST(utils, test_truncate_multibyte_cyrillic_issue_2787) {
  // Regression: `rtk gain --history` panicked slicing this at byte 22,
  // which falls inside 'н' (Cyrillic chars are 2 bytes each)
  const std::string cmd = "rtk ls -la Ародинамический расчёт Новый";
  const std::string result = rtk::core::utils::truncate(cmd, 25);
  EXPECT_EQ(rtk::str::char_count(result), 25u);
  EXPECT_TRUE(rtk::str::ends_with(result, "..."));
  EXPECT_EQ(result, "rtk ls -la Ародинамиче...");
}

// ===== resolve_binary tests (issue #212) =====

TEST(utils, test_resolve_binary_finds_known_command) {
  // "cargo" must be on PATH in any Rust dev environment
  rtk::Result<PathBuf> result = rtk::core::utils::resolve_binary("cargo");
  std::string got = "None";
  if (result.is_err()) got = "Some(" + result.error().to_string_debug() + ")";
  EXPECT_TRUE(result.is_ok()) << "resolve_binary('cargo') should succeed, got: " << got;
}

TEST(utils, test_resolve_binary_returns_absolute_path) {
  const PathBuf path =
      std::move(rtk::core::utils::resolve_binary("cargo")).expect("cargo should be resolvable");
  EXPECT_TRUE(path.is_absolute()) << "resolve_binary should return absolute path, got: "
                                  << path.display();
}

TEST(utils, test_resolve_binary_fails_for_unknown) {
  const rtk::Result<PathBuf> result =
      rtk::core::utils::resolve_binary("nonexistent_binary_xyz_99999");
  EXPECT_TRUE(result.is_err()) << "resolve_binary should fail for nonexistent binary";
}

TEST(utils, test_resolve_binary_path_contains_binary_name) {
  const PathBuf path =
      std::move(rtk::core::utils::resolve_binary("cargo")).expect("cargo should be resolvable");
  const std::string name = rtk::expect(path.file_name(), "should have filename");
  // On Windows this could be "cargo.exe", on Unix just "cargo"
  EXPECT_TRUE(rtk::str::starts_with(name, "cargo"))
      << "resolved path filename should start with 'cargo', got: " << name;
}

// ===== resolved_command tests (issue #212) =====

TEST(utils, test_resolved_command_executes_known_command) {
  rtk::Command command = rtk::core::utils::resolved_command("cargo");
  command.arg("--version");
  rtk::Output output =
      std::move(command.output()).expect("resolved_command('cargo') should execute");
  EXPECT_TRUE(output.status.success())
      << "cargo --version should succeed via resolved_command";
}

// ===== tool_exists tests (issue #212) =====

TEST(utils, test_tool_exists_finds_cargo) {
  EXPECT_TRUE(rtk::core::utils::tool_exists("cargo")) << "tool_exists('cargo') should return true";
}

TEST(utils, test_tool_exists_rejects_unknown) {
  EXPECT_FALSE(rtk::core::utils::tool_exists("nonexistent_binary_xyz_99999"))
      << "tool_exists should return false for nonexistent binary";
}

TEST(utils, test_tool_exists_finds_git) {
  EXPECT_TRUE(rtk::core::utils::tool_exists("git")) << "tool_exists('git') should return true";
}

// ===== Child-process argument quoting (issue #3727) =====

TEST(utils, test_quote_arg_wraps_a_quote_with_no_space_around_it) {
  EXPECT_EQ(rtk::core::utils::quote_arg_for_child(R"(a"b)"), R"("a\"b")");
}

TEST(utils, test_quote_arg_wraps_the_reported_json_key_pattern) {
  // `rtk grep -c '"type"' file`, the shape reported in #3727.
  EXPECT_EQ(rtk::core::utils::quote_arg_for_child(R"("type")"), R"("\"type\"")");
}

TEST(utils, test_quote_arg_wraps_repeated_quotes) {
  EXPECT_EQ(rtk::core::utils::quote_arg_for_child(R"(a""b)"), R"("a\"\"b")");
}

TEST(utils, test_quote_arg_doubles_backslash_runs_before_a_quote) {
  EXPECT_EQ(rtk::core::utils::quote_arg_for_child(R"(a\"b)"), R"("a\\\"b")");
  EXPECT_EQ(rtk::core::utils::quote_arg_for_child(R"(a\\"b)"), R"("a\\\\\"b")");
}

TEST(utils, test_quote_arg_doubles_a_trailing_backslash_run) {
  EXPECT_EQ(rtk::core::utils::quote_arg_for_child(R"(a"b\)"), R"("a\"b\\")");
}

TEST(utils, test_quote_arg_keeps_backslashes_that_precede_ordinary_text) {
  EXPECT_EQ(rtk::core::utils::quote_arg_for_child(R"(C:\a\b "x")"), R"("C:\a\b \"x\"")");
}

TEST(utils, test_quote_arg_keeps_a_space_inside_the_wrapping) {
  EXPECT_EQ(rtk::core::utils::quote_arg_for_child(R"(a b "c")"), R"("a b \"c\"")");
}

// ===== AWS helper function tests =====

TEST(utils, test_shorten_arn_ecs_service) {
  EXPECT_EQ(rtk::core::utils::shorten_arn("arn:aws:ecs:us-east-1:123:service/cluster/api-service"),
            "api-service");
}

TEST(utils, test_shorten_arn_iam_user) {
  EXPECT_EQ(rtk::core::utils::shorten_arn("arn:aws:iam::123456789012:user/alice"), "alice");
}

TEST(utils, test_shorten_arn_lambda) {
  EXPECT_EQ(rtk::core::utils::shorten_arn("arn:aws:lambda:us-west-2:123:function:my-function"),
            "my-function");
}

TEST(utils, test_shorten_arn_fallback) {
  // Non-ARN string - return as-is
  EXPECT_EQ(rtk::core::utils::shorten_arn("simple-name"), "simple-name");
}

TEST(utils, test_human_bytes_bytes) {
  EXPECT_EQ(rtk::core::utils::human_bytes(0), "0 B");
  EXPECT_EQ(rtk::core::utils::human_bytes(512), "512 B");
  EXPECT_EQ(rtk::core::utils::human_bytes(1023), "1023 B");
}

TEST(utils, test_human_bytes_kb) {
  EXPECT_EQ(rtk::core::utils::human_bytes(1024), "1.0 KB");
  EXPECT_EQ(rtk::core::utils::human_bytes(2048), "2.0 KB");
  EXPECT_EQ(rtk::core::utils::human_bytes(1536), "1.5 KB");
}

TEST(utils, test_human_bytes_mb) {
  EXPECT_EQ(rtk::core::utils::human_bytes(1048576), "1.0 MB");
  EXPECT_EQ(rtk::core::utils::human_bytes(5242880), "5.0 MB");
}

TEST(utils, test_human_bytes_gb) {
  EXPECT_EQ(rtk::core::utils::human_bytes(1073741824), "1.0 GB");
  EXPECT_EQ(rtk::core::utils::human_bytes(2147483648), "2.0 GB");
}

TEST(utils, test_human_bytes_tb) {
  EXPECT_EQ(rtk::core::utils::human_bytes(1099511627776), "1.0 TB");
}

TEST(utils, test_count_tokens_basic) {
  EXPECT_EQ(rtk::core::utils::count_tokens("hello world"), 2u);
  EXPECT_EQ(rtk::core::utils::count_tokens("one two three four"), 4u);
}

TEST(utils, test_count_tokens_empty) {
  EXPECT_EQ(rtk::core::utils::count_tokens(""), 0u);
  EXPECT_EQ(rtk::core::utils::count_tokens("   "), 0u);
}

TEST(utils, test_count_tokens_multiple_spaces) {
  EXPECT_EQ(rtk::core::utils::count_tokens("hello    world"), 2u);
  EXPECT_EQ(rtk::core::utils::count_tokens("  hello   world  "), 2u);
}

TEST(utils, test_create_private_dir_is_owner_only) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  const Path nested = tmp.path().join("rtk").join("tee");
  (void)rtk::core::utils::create_private_dir(nested).unwrap();
  EXPECT_EQ(mode_of(nested), 0700u);
}

TEST(utils, test_create_private_dir_tightens_existing_dir) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  const Path dir = tmp.path().join("legacy");
  (void)rtk::fs::create_dir_all(dir).unwrap();
  rtk::core::utils::detail::set_owner_only(dir, 0755);

  (void)rtk::core::utils::create_private_dir(dir).unwrap();
  EXPECT_EQ(mode_of(dir), 0700u);
}

TEST(utils, test_create_private_dir_is_idempotent) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  const Path dir = tmp.path().join("a").join("b");
  (void)rtk::core::utils::create_private_dir(dir).unwrap();
  (void)rtk::core::utils::create_private_dir(dir).expect("second call must succeed");
  EXPECT_TRUE(dir.is_dir());
}

TEST(utils, test_restrict_file_is_owner_only) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  const Path file = tmp.path().join("history.db");
  (void)rtk::fs::write(file, "x").unwrap();
  rtk::core::utils::detail::set_owner_only(file, 0644);

  rtk::core::utils::restrict_file(file);
  EXPECT_EQ(mode_of(file), 0600u);
}

TEST(utils, test_restrict_file_ignores_missing_path) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::core::utils::restrict_file(tmp.path().join("absent.db-wal"));
}

TEST(utils, test_decode_process_output_valid_utf8) {
  EXPECT_EQ(rtk::core::utils::decode_process_output("hello world"), "hello world");
}

TEST(utils, test_decode_process_output_chinese_utf8) {
  const std::string input = "测试中文";
  EXPECT_EQ(rtk::core::utils::decode_process_output(input), "测试中文");
}

TEST(utils, test_decode_process_output_empty) {
  EXPECT_EQ(rtk::core::utils::decode_process_output(""), "");
}

TEST(utils, test_decode_process_output_invalid_utf8_no_panic) {
  const std::string input = bytes({0xFF, 0xFE, 0x41, 0x42});
  const std::string result = rtk::core::utils::decode_process_output(input);
  EXPECT_FALSE(result.empty());
}

// `decode_mixed` takes the code page as a parameter so these run on every
// platform, not only Windows — the CI runners that would exercise the
// Windows-gated versions do not exist.
//
// PORTING.md drops the Windows console code pages, and with them the
// `encoding_rs`, `codepage` and `oem_cp` tables; the four tests whose expected
// output is a code page decode therefore skip.

/// The bug this fix targets: GBK output from a Chinese-locale console.
TEST(utils, test_decode_mixed_gbk_run) {
  GTEST_SKIP() << "no GBK decoder: PORTING.md drops the codepage/encoding_rs tables";
  const std::string input = bytes({0xB2, 0xE2, 0xCA, 0xD4});
  EXPECT_EQ(rtk::core::utils::detail::decode_mixed(input, 936), "测试");
}

/// GB18030 (54936) must not be treated as plain GBK: it has to keep its
/// own table so 4-byte sequences decode.
TEST(utils, test_decode_mixed_gb18030_is_not_gbk) {
  GTEST_SKIP() << "no GB18030 decoder: PORTING.md drops the codepage/encoding_rs tables";
  // 0x81 0x35 0xF4 0x37 is a 4-byte GB18030 sequence.
  const std::string input = bytes({0x81, 0x35, 0xF4, 0x37});
  const std::string decoded = rtk::core::utils::detail::decode_mixed(input, 54936);
  EXPECT_EQ(rtk::str::char_count(decoded), 1u) << "expected one char: " << rtk::str::debug(decoded);
  EXPECT_FALSE(rtk::str::contains(decoded, U'\uFFFD')) << "got replacement: "
                                                      << rtk::str::debug(decoded);
}

/// Legacy OEM/DOS pages are cmd.exe's default in many locales and are not
/// WHATWG encodings, so they come from `oem_cp` rather than encoding_rs.
TEST(utils, test_decode_mixed_oem_codepages) {
  GTEST_SKIP() << "no OEM code page decoder: PORTING.md drops the oem_cp tables";
  const std::string input = bytes({0xB0, 0xDB});
  EXPECT_EQ(rtk::core::utils::detail::decode_mixed(input, 437), "░█");
  const std::string single = bytes({0xE1});
  EXPECT_FALSE(rtk::str::contains(rtk::core::utils::detail::decode_mixed(single, 850), U'\uFFFD'));
}

/// The regression the review flagged: a buffer that is almost entirely
/// valid UTF-8 must not be reinterpreted wholesale because of one bad
/// line. Only the GBK line is re-decoded; the UTF-8 lines keep their bytes.
TEST(utils, test_decode_mixed_only_redecodes_invalid_lines) {
  GTEST_SKIP() << "the GBK line's expected text needs the codepage tables PORTING.md drops";
  std::string input = "héllo wörld\n";
  input += bytes({0xB2, 0xE2, 0xCA, 0xD4, '\n'});  // GBK 测试
  input += "grüße\n";

  EXPECT_EQ(rtk::core::utils::detail::decode_mixed(input, 936), "héllo wörld\n测试\ngrüße\n");
}

/// A corrupt byte inside an otherwise-UTF-8 line falls back to lossy UTF-8
/// rather than mojibake, because the code page decode does not come out
/// clean. The surrounding lines are untouched either way.
TEST(utils, test_decode_mixed_corrupt_byte_prefers_lossy_utf8) {
  std::string input = "first\n";
  input += "naïve";
  input.push_back(static_cast<char>(0xC3));  // dangling lead byte: invalid UTF-8 and invalid GBK
  input += "\nlast\n";

  const std::string decoded = rtk::core::utils::detail::decode_mixed(input, 936);
  EXPECT_TRUE(rtk::str::starts_with(decoded, "first\n")) << rtk::str::debug(decoded);
  EXPECT_TRUE(rtk::str::contains(decoded, "naïve")) << rtk::str::debug(decoded);
  EXPECT_TRUE(rtk::str::ends_with(decoded, "\nlast\n")) << rtk::str::debug(decoded);
}

/// Line endings and the final line without a terminator must survive.
TEST(utils, test_decode_mixed_preserves_line_structure) {
  GTEST_SKIP() << "the GBK line's expected text needs the codepage tables PORTING.md drops";
  std::string input = "a\r\n";
  input += bytes({0xB2, 0xE2, '\n'});  // GBK 测
  input += "tail";                     // no trailing newline

  EXPECT_EQ(rtk::core::utils::detail::decode_mixed(input, 936), "a\r\n测\ntail");
}

/// No code page (every Unix run) keeps the old lossy behavior.
TEST(utils, test_decode_mixed_without_codepage_is_lossy) {
  std::string input = "ok ";
  input.push_back(static_cast<char>(0xFF));
  EXPECT_EQ(rtk::core::utils::detail::decode_mixed(input, std::nullopt), "ok \uFFFD");
}

/// An unmapped code page must degrade to lossy rather than panic.
TEST(utils, test_decode_mixed_unknown_codepage_is_lossy) {
  const std::string input = bytes({0xFF});
  EXPECT_EQ(rtk::core::utils::detail::decode_mixed(input, 60000), "\uFFFD");
}

/// Truncated trailing UTF-8 must terminate rather than loop forever.
TEST(utils, test_decode_mixed_truncated_utf8_terminates) {
  // First two bytes of a three-byte character, cut short.
  const std::string input = bytes({'a', 0xE6, 0xB5});
  const std::string decoded = rtk::core::utils::detail::decode_mixed(input, std::nullopt);
  EXPECT_TRUE(rtk::str::starts_with(decoded, U'a')) << rtk::str::debug(decoded);
}

/// Every byte value must survive both paths without panicking.
TEST(utils, test_decode_mixed_all_byte_values_no_panic) {
  std::string all;
  for (int b = 0; b <= 255; ++b) {
    all.push_back(static_cast<char>(b));  // `(0u8..=255).collect()`
  }
  const std::optional<uint16_t> codepages[] = {std::nullopt, 936, 437, 65001, 1252};
  for (std::optional<uint16_t> cp : codepages) {
    (void)rtk::core::utils::detail::decode_mixed(all, cp);
  }
}

/// Without a code page — every Unix run — the result must stay identical to
/// the `String::from_utf8_lossy` this replaced. Splitting on `\n` cannot
/// change it: a newline is valid ASCII, so no ill-formed sequence spans one.
TEST(utils, test_decode_process_output_unchanged_without_codepage) {
  std::vector<std::string> cases;
  cases.push_back("");
  cases.push_back("plain ascii\n");
  cases.push_back("utf8 ünïcödé\nsecond ライン\n");
  cases.push_back(bytes({0xFF, 0xFE, '\n', 'o', 'k'}));
  cases.push_back(bytes({'a', '\n', 0xE6, 0xB5, '\n', 'b'}));
  cases.push_back(bytes({0xB2, 0xE2, 0xCA, 0xD4}));
  for (const std::string& bytes_ : cases) {
    EXPECT_EQ(rtk::core::utils::detail::decode_mixed(bytes_, std::nullopt),
              rtk::str::from_utf8_lossy(bytes_))
        << "lossy mismatch for " << rtk::str::debug(bytes_);
  }
}

// rtk-ai/rtk#3206 review: set_owner_only now skips the chmod syscall once
// permissions already match, since Tracker::new() (which calls this through
// db::open_and_migrate: create_private_dir/open_private/restrict_file) is on the PreToolUse
// hook's hot path for every Bash tool call. These don't observe the skipped
// syscall directly, but confirm the already-correct case stays correct
// (idempotent) across repeated calls, on both a directory and a file.

TEST(utils, test_set_owner_only_idempotent_when_already_correct_dir) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  const Path dir = tmp.path().join("already-private");
  (void)rtk::core::utils::create_private_dir(dir).unwrap();
  EXPECT_EQ(mode_of(dir), 0700u);

  // Second call hits the already-correct fast path — must stay 0o700.
  (void)rtk::core::utils::create_private_dir(dir).unwrap();
  EXPECT_EQ(mode_of(dir), 0700u);
}

TEST(utils, test_restrict_file_idempotent_when_already_correct) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  const Path file = tmp.path().join("history.db");
  (void)rtk::fs::write(file, "x").unwrap();
  rtk::core::utils::restrict_file(file);
  EXPECT_EQ(mode_of(file), 0600u);

  // Second call hits the already-correct fast path — must stay 0o600.
  rtk::core::utils::restrict_file(file);
  EXPECT_EQ(mode_of(file), 0600u);
}

// Regression: the fast-path comparison must mask with 0o7777 (including
// setuid/setgid/sticky), not 0o777 — a 0o777 mask would make a file with e.g.
// setuid set (0o4600) read as "already 0o600" and permanently skip the chmod
// that clears the dangerous bit. Tested against the pure mask logic directly
// (not round-tripped through a real chmod) since an unprivileged chmod setting
// setuid isn't reliably honored across every environment — some sandboxed/
// containerized filesystems silently drop it, which would make a
// filesystem-based version of this test flaky rather than exercise the logic.
TEST(utils, test_mode_already_correct_rejects_setuid_bit) {
  EXPECT_FALSE(rtk::core::utils::detail::mode_already_correct(04600, 0600))
      << "setuid set (0o4600) must not read as already-correct against target 0o600";
  EXPECT_FALSE(rtk::core::utils::detail::mode_already_correct(02600, 0600))
      << "setgid set (0o2600) must not read as already-correct against target 0o600";
  EXPECT_FALSE(rtk::core::utils::detail::mode_already_correct(01600, 0600))
      << "sticky bit set (0o1600) must not read as already-correct against target 0o600";
}

TEST(utils, test_mode_already_correct_accepts_exact_match) {
  EXPECT_TRUE(rtk::core::utils::detail::mode_already_correct(0600, 0600));
  EXPECT_TRUE(rtk::core::utils::detail::mode_already_correct(0700, 0700));
  EXPECT_FALSE(rtk::core::utils::detail::mode_already_correct(0644, 0600));
}

TEST(utils, test_mode_already_correct_ignores_file_type_bits) {
  // `st_mode` carries file-type bits (e.g. S_IFREG = 0o100000) above the
  // 0o7777 permission range this function masks to — those must not affect
  // the comparison either way.
  EXPECT_TRUE(rtk::core::utils::detail::mode_already_correct(0100600, 0600));
}

TEST(utils, test_detect_package_manager_recognizes_bun) {
  // Asks about an explicit directory: chdir is process-global and would
  // race the other tests in this binary that assert on the real cwd.
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  (void)rtk::fs::write(dir.path().join("bun.lockb"), "").expect("write lockfile");
  EXPECT_EQ(rtk::core::utils::detect_package_manager_in(dir.path()), "bun");
}

TEST(utils, test_missing_tool_policy_controls_npx_no_install) {
  // Semantics are per caller: a tool the user named may be fetched, one
  // rtk chose may not. Changing either would change what runs, not what
  // is printed, which is not rtk's job.
  std::vector<std::string> args =
      rtk::core::utils::tool_exec("npm", "definitely-not-installed", MissingTool::Fetch).get_args();
  EXPECT_FALSE(contains(args, "--no-install")) << debug_list(args);

  args = rtk::core::utils::tool_exec("npm", "definitely-not-installed", MissingTool::Fail)
             .get_args();
  EXPECT_TRUE(contains(args, "--no-install")) << debug_list(args);
}

TEST(utils, test_exec_runner_prefers_the_named_runner_and_never_detects_bunx) {
  // A named runner is used as given, whatever the fetch policy.
  for (MissingTool missing : {MissingTool::Fetch, MissingTool::Fail}) {
    EXPECT_EQ(rtk::core::utils::exec_runner("bunx", missing), "bunx");
    EXPECT_EQ(rtk::core::utils::exec_runner("pnpm", missing), "pnpm");
  }

  // Detection never resolves through bunx: it always fetches a missing
  // tool, so MissingTool::Fail could not be honoured.
  EXPECT_NE(rtk::core::utils::exec_runner(std::nullopt, MissingTool::Fail), "bun");
  EXPECT_NE(rtk::core::utils::exec_runner(std::nullopt, MissingTool::Fail), "bunx");

  // Nothing named and rtk may fetch: npx is the only runner that can.
  EXPECT_EQ(rtk::core::utils::exec_runner(std::nullopt, MissingTool::Fetch), "npx");
}

// `#[cfg(all(test, unix))] mod owner_only_tests`.
TEST(owner_only_tests, restrict_file_never_chmods_a_directory) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const uint32_t before = mode_of(dir.path()) & 0777;
  rtk::core::utils::restrict_file(dir.path());
  const uint32_t after = mode_of(dir.path()) & 0777;
  EXPECT_EQ(before, after) << "directory permissions must be untouched";
}

}  // namespace
