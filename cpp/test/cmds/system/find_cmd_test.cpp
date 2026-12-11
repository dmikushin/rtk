// Port of the `#[cfg(test)] mod tests` block of src/cmds/system/find_cmd.rs.

#include "cmds/system/find_cmd.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <vector>

#include "compat/fs.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/shell.hpp"
#include "core/test_isolation.hpp"
#include "core/utils.hpp"
#include "core/tracking.hpp"
#include "core/user_env.hpp"

namespace {

using rtk::cmds::system::find_cmd::detail::build_capped_listing;
using rtk::cmds::system::find_cmd::detail::Dispatch;
using rtk::cmds::system::find_cmd::detail::display_ordered;
using rtk::cmds::system::find_cmd::detail::dispatch;
using rtk::cmds::system::find_cmd::detail::FindArgs;
using rtk::cmds::system::find_cmd::detail::find_label;
using rtk::cmds::system::find_cmd::detail::glob_match;
using rtk::cmds::system::find_cmd::detail::leading_options_len;
using rtk::cmds::system::find_cmd::detail::legacy_to_find_syntax;
using rtk::cmds::system::find_cmd::detail::native_walk;
using rtk::cmds::system::find_cmd::detail::parse_subset;
using rtk::cmds::system::find_cmd::detail::peel_trailing_rtk_flags;
using rtk::cmds::system::find_cmd::detail::render;
using rtk::cmds::system::find_cmd::run;
using rtk::cmds::system::find_cmd::run_from_args;

/// Convert string slices to Vec<String> for test convenience.
std::vector<std::string> args(const std::vector<std::string>& values) { return values; }

rtk::Result<FindArgs> parse_find_args(const std::vector<std::string>& a) {
  Dispatch dispatched = RTK_TRY(dispatch(a));
  if (const Dispatch::Native* native = std::get_if<Dispatch::Native>(&dispatched.value)) {
    return native->parsed;
  }
  if (std::holds_alternative<Dispatch::Compress>(dispatched.value)) {
    RTK_BAIL("dispatched to compress");
  }
  RTK_BAIL("dispatched to verbatim");
}

std::string class_of(const std::vector<std::string>& a) {
  Dispatch dispatched = dispatch(a).value();
  if (std::holds_alternative<Dispatch::Native>(dispatched.value)) return "native";
  if (std::holds_alternative<Dispatch::Compress>(dispatched.value)) return "compress";
  return "verbatim";
}

/// Rust's working directory while these tests run.
///
/// `dispatch` reads a bare first token as a path when `Path::new(&args[0])
/// .is_dir()` — a question about the *process's* working directory. Cargo runs
/// the suite from the crate root, so `find src` is find syntax there and
/// `Cargo.toml` is the file it is. This harness is launched from wherever the
/// caller stands (the build directory under ctest), which is neither, and the
/// same commands would then read `src` as a legacy name pattern. Rather than
/// weaken the tests to whatever directory they happen to run in, each one that
/// names one of those tokens runs in the crate root for its own lifetime:
/// `RTK_SOURCE_ROOT` is `env!("CARGO_MANIFEST_DIR")`, the directory cargo
/// gives a Rust test. It is entered on construction and left again on
/// destruction, including on an early return.
class InCrateRoot {
 public:
  InCrateRoot() {
    std::error_code lost;
    previous_ = std::filesystem::current_path(lost);
    if (lost) rtk::panic(fmt::format("read the working directory: {}", lost.message()));
    std::error_code failed;
    std::filesystem::current_path(std::filesystem::path(RTK_SOURCE_ROOT), failed);
    if (failed) {
      rtk::panic(fmt::format("enter {}: {}", RTK_SOURCE_ROOT, failed.message()));
    }
  }
  ~InCrateRoot() {
    std::error_code ignored;
    std::filesystem::current_path(previous_, ignored);
  }
  InCrateRoot(const InCrateRoot&) = delete;
  InCrateRoot& operator=(const InCrateRoot&) = delete;

 private:
  std::filesystem::path previous_;
};

TEST(find_cmd, rtk_flags_before_actions_reach_find_so_it_refuses_them) {
  Dispatch first = dispatch(args({"*.rs", "src", "-delete", "-m", "1"})).value();
  const auto* verbatim = std::get_if<Dispatch::Verbatim>(&first.value);
  ASSERT_TRUE(verbatim != nullptr) << "expected verbatim";
  EXPECT_EQ(verbatim->args,
            args({"src", "-name", "*.rs", "-delete", "-m", "1"}));

  Dispatch second =
      dispatch(args({".", "-name", "*.rs", "-exec", "echo", "{}", ";", "-t", "d"})).value();
  const auto* second_verbatim = std::get_if<Dispatch::Verbatim>(&second.value);
  ASSERT_TRUE(second_verbatim != nullptr) << "expected verbatim";
  std::vector<std::string> tail = {"-t", "d"};
  ASSERT_GE(second_verbatim->args.size(), tail.size());
  EXPECT_EQ(std::vector<std::string>(second_verbatim->args.end() - tail.size(),
                                     second_verbatim->args.end()),
            tail);
}

TEST(find_cmd, bare_directory_positional_is_a_path) {
  const InCrateRoot crate_root;
  std::string tmp = rtk::core::test_isolation::tempdir().path().to_string_lossy();
  for (const std::vector<std::string>& a :
       std::vector<std::vector<std::string>>{{"src"}, {"src/"}, {"./src"}, {tmp}, {"."}}) {
    FindArgs p = parse_find_args(a).value();
    EXPECT_EQ(p.path, a[0]);
    EXPECT_EQ(p.pattern, "*");
  }
}

TEST(find_cmd, literal_name_that_is_not_a_directory_stays_a_pattern) {
  // `Cargo.toml` is a file in the crate root too, so `is_dir` answers the same
  // question wherever this runs; `README.md src` reaches its path through the
  // legacy rewrite's own path slot, not through `is_dir("src")`.
  FindArgs p = parse_find_args({"Cargo.toml"}).value();
  EXPECT_EQ(p.pattern, "Cargo.toml");
  EXPECT_EQ(p.path, ".");
  FindArgs missing = parse_find_args({"no_such_dir_xyz"}).value();
  EXPECT_EQ(missing.pattern, "no_such_dir_xyz");
  FindArgs two = parse_find_args({"README.md", "src"}).value();
  EXPECT_EQ(two.pattern, "README.md");
  EXPECT_EQ(two.path, "src");
}

TEST(find_cmd, leading_glob_token_is_rtk_pattern_syntax) {
  FindArgs p = parse_find_args({"*.rs", "src", "-m", "5"}).value();
  EXPECT_EQ(p.pattern, "*.rs");
  EXPECT_EQ(p.path, "src");
  EXPECT_EQ(p.max_results, size_t{5});
  EXPECT_TRUE(p.max_explicit);
}

TEST(find_cmd, rtk_pattern_syntax_with_find_predicates_never_blocks) {
  Dispatch dispatched =
      dispatch(args({"*.rs", "src", "-mtime", "+7", "-m", "5"})).value();
  const auto* compress = std::get_if<Dispatch::Compress>(&dispatched.value);
  ASSERT_TRUE(compress != nullptr) << "expected compress";
  EXPECT_EQ(compress->paths, args({"src"}));
  EXPECT_EQ(compress->expr, args({"-name", "*.rs", "-mtime", "+7"}));
  EXPECT_EQ(compress->max, std::optional<size_t>(5));

  Dispatch exec = dispatch(args({"*.rs", "-exec", "rm", "{}", ";"})).value();
  const auto* verbatim = std::get_if<Dispatch::Verbatim>(&exec.value);
  ASSERT_TRUE(verbatim != nullptr) << "expected verbatim";
  EXPECT_EQ(verbatim->args, args({"-name", "*.rs", "-exec", "rm", "{}", ";"}));
}

TEST(find_cmd, trailing_rtk_flags_are_peeled_in_every_class) {
  auto peeled = peel_trailing_rtk_flags(args({".", "-mtime", "-7", "-t", "d", "-m", "5"}));
  EXPECT_EQ(peeled.rest, args({".", "-mtime", "-7"}));
  EXPECT_EQ(peeled.max, std::optional<size_t>(5));
  EXPECT_EQ(peeled.file_type, std::optional<std::string>("d"));

  auto name_m = peel_trailing_rtk_flags(args({".", "-name", "-m"}));
  EXPECT_EQ(name_m.rest, args({".", "-name", "-m"}));
  EXPECT_EQ(name_m.max, std::nullopt);

  auto exec = peel_trailing_rtk_flags(args({".", "-exec", "grep", "-m", "1", "x", "{}", ";"}));
  EXPECT_EQ(exec.rest.size(), size_t{8});
  EXPECT_EQ(exec.max, std::nullopt);

  Dispatch dispatched = dispatch(args({".", "-mtime", "-7", "-m", "5"})).value();
  const auto* compress = std::get_if<Dispatch::Compress>(&dispatched.value);
  ASSERT_TRUE(compress != nullptr) << "expected compress";
  EXPECT_EQ(compress->max, std::optional<size_t>(5));

  EXPECT_EQ(class_of({".", "-name", "*.rs", "-exec", "cat", "{}", ";", "-m", "5"}), "verbatim");
}

TEST(find_cmd, subset_expressions_stay_native) {
  const InCrateRoot crate_root;
  EXPECT_EQ(class_of({".", "-name", "*.rs", "-type", "f", "-maxdepth", "2"}), "native");
  EXPECT_EQ(class_of({"-name", "*.rs"}), "native");
  EXPECT_EQ(class_of({"src", "-iname", "README*"}), "native");
  EXPECT_EQ(class_of({".", "-type", "d"}), "native");
  EXPECT_EQ(class_of({".", "-name", "*.rs", "-m", "10"}), "native");
}

TEST(find_cmd, unmodeled_listing_predicates_compress_via_find) {
  EXPECT_EQ(class_of({"-mindepth", "2"}), "compress");
  EXPECT_EQ(class_of({".", "-path", "*/target/*", "-name", "*.rs"}), "compress");
  EXPECT_EQ(class_of({".", "-type", "l"}), "compress");
  EXPECT_EQ(class_of({".", "-name", "[ab]*.txt"}), "compress");
  EXPECT_EQ(class_of({".", "-name", "a", "-o", "-name", "b"}), "compress");
  EXPECT_EQ(class_of({".", "-not", "-name", "*.rs"}), "compress");
  EXPECT_EQ(class_of({".", "-mtime", "-7"}), "compress");
  EXPECT_EQ(class_of({".", "src"}), "compress");
  EXPECT_EQ(class_of({".", "-name"}), "compress");
  EXPECT_EQ(class_of({".", "-maxdepth", "abc"}), "compress");
  EXPECT_EQ(class_of({".", "-prune"}), "compress");
}

TEST(find_cmd, actions_and_output_formats_run_verbatim) {
  for (const std::vector<std::string>& a :
       std::vector<std::vector<std::string>>{
           {".", "-name", "*.rs", "-exec", "cat", "{}", ";"},
           {".", "-delete"},
           {".", "-print0"},
           {".", "-printf", "%p\n"},
           {".", "-ls"},
           {".", "-ok", "rm", "{}", ";"}}) {
    EXPECT_EQ(class_of(a), "verbatim");
  }
}

TEST(find_cmd, rtk_flags_mid_expression_reach_find_untouched) {
  EXPECT_EQ(class_of({".", "-name", "*.rs", "-m", "5", "-exec", "grep", "-m", "1", "x", "{}", ";"}),
            "verbatim");
  Dispatch dispatched = dispatch(args({".", "-m", "5", "-mtime", "-7"})).value();
  const auto* compress = std::get_if<Dispatch::Compress>(&dispatched.value);
  ASSERT_TRUE(compress != nullptr) << "expected compress";
  EXPECT_EQ(compress->expr, args({"-m", "5", "-mtime", "-7"}));
  EXPECT_EQ(compress->max, std::nullopt);
}

TEST(find_cmd, leading_find_options_are_forwarded_ahead_of_paths) {
  for (const std::vector<std::string>& a :
       std::vector<std::vector<std::string>>{{"-L", "src", "-name", "*.rs"},
                                             {"-H", "src"},
                                             {"-P", ".", "-type", "l"},
                                             {"-D", "tree", ".", "-name", "x"},
                                             {"-O2", ".", "-name", "x"},
                                             {"-L"}}) {
    Dispatch dispatched = dispatch(a).value();
    const auto* compress = std::get_if<Dispatch::Compress>(&dispatched.value);
    ASSERT_TRUE(compress != nullptr) << fmt::format("expected compress for {}", a.size());
    EXPECT_FALSE(compress->options.empty());
    for (const auto& p : compress->paths) {
      EXPECT_FALSE(rtk::str::starts_with(p, "-"));
    }
  }
  EXPECT_EQ(class_of({"-D", "tree", ".", "-exec", "true", ";"}), "verbatim");
}

TEST(find_cmd, repeated_subset_predicates_go_to_find) {
  EXPECT_EQ(class_of({".", "-name", "a", "-name", "b"}), "compress");
  EXPECT_EQ(class_of({".", "-iname", "*.txt", "-name", "*.TXT"}), "compress");
  EXPECT_EQ(class_of({".", "-type", "f", "-type", "d"}), "compress");
  EXPECT_EQ(class_of({".", "-maxdepth", "1", "-maxdepth", "2"}), "compress");
  EXPECT_EQ(class_of({".", "-name", "*.rs", "-m", "5", "-m", "6"}), "compress");
}

TEST(find_cmd, subset_accepts_rtk_type_flag_and_iname) {
  const InCrateRoot crate_root;
  FindArgs p = parse_find_args({"src", "-iname", "README*", "-t", "d", "--max", "3"}).value();
  EXPECT_EQ(p.path, "src");
  EXPECT_TRUE(p.case_insensitive);
  EXPECT_EQ(p.file_type, "d");
  EXPECT_EQ(p.max_results, size_t{3});
  EXPECT_TRUE(p.max_explicit);
  EXPECT_EQ(class_of({".", "-type", "l"}), "compress");
  EXPECT_EQ(class_of({".", "-t", "x"}), "compress");
}

TEST(find_cmd, root_entry_keeps_its_name) {
  std::vector<std::string> ordered = display_ordered(args({".", "a.rs"}));
  EXPECT_EQ(ordered, args({".", "a.rs"}));
  EXPECT_EQ(build_capped_listing(ordered, 10), ".\na.rs\n");
}

TEST(find_cmd, long_unicode_dir_label_does_not_panic) {
  rtk::core::test_isolation::TempDir root = rtk::core::test_isolation::tempdir();
  std::string repeated;
  for (int i = 0; i < 30; i++) repeated += "é";
  rtk::Path dir = root.path().join(rtk::Path(repeated));
  ASSERT_TRUE(rtk::fs::create_dir_all(dir).is_ok());
  ASSERT_TRUE(rtk::fs::write(dir.join(rtk::Path("f.txt")), "").is_ok());
  rtk::Result<int32_t> result =
      run("find", "*.txt", root.path().to_str().value(), 50, true, std::nullopt, "f", false, 0);
  EXPECT_TRUE(result.is_ok()) << result.error().to_string();
}

// --- glob_match unit tests ---

TEST(find_cmd, glob_match_star_rs) {
  EXPECT_TRUE(glob_match("*.rs", "main.rs"));
  EXPECT_TRUE(glob_match("*.rs", "find_cmd.rs"));
  EXPECT_FALSE(glob_match("*.rs", "main.py"));
  EXPECT_FALSE(glob_match("*.rs", "rs"));
}

TEST(find_cmd, glob_match_star_all) {
  EXPECT_TRUE(glob_match("*", "anything.txt"));
  EXPECT_TRUE(glob_match("*", "a"));
  EXPECT_TRUE(glob_match("*", ".hidden"));
}

TEST(find_cmd, glob_match_question_mark) {
  EXPECT_TRUE(glob_match("?.rs", "a.rs"));
  EXPECT_FALSE(glob_match("?.rs", "ab.rs"));
}

TEST(find_cmd, glob_match_exact) {
  EXPECT_TRUE(glob_match("Cargo.toml", "Cargo.toml"));
  EXPECT_FALSE(glob_match("Cargo.toml", "cargo.toml"));
}

TEST(find_cmd, glob_match_complex) {
  EXPECT_TRUE(glob_match("test_*", "test_foo"));
  EXPECT_TRUE(glob_match("test_*", "test_"));
  EXPECT_FALSE(glob_match("test_*", "test"));
}

// --- dot pattern treated as star ---

TEST(find_cmd, dot_becomes_star) {
  // run() converts "." to "*" internally, test the logic
  std::string effective_candidate = ".";
  std::string_view effective = effective_candidate == "." ? std::string_view("*") : std::string_view(".");
  EXPECT_EQ(effective, "*");
}

// --- parse_find_args: native find syntax ---

TEST(find_cmd, parse_native_find_name) {
  FindArgs parsed = parse_find_args({".", "-name", "*.rs"}).value();
  EXPECT_EQ(parsed.pattern, "*.rs");
  EXPECT_EQ(parsed.path, ".");
  EXPECT_EQ(parsed.file_type, "f");
  EXPECT_EQ(parsed.max_results, size_t{50});
}

TEST(find_cmd, parse_native_find_name_and_type) {
  const InCrateRoot crate_root;
  FindArgs parsed = parse_find_args({"src", "-name", "*.rs", "-type", "f"}).value();
  EXPECT_EQ(parsed.pattern, "*.rs");
  EXPECT_EQ(parsed.path, "src");
  EXPECT_EQ(parsed.file_type, "f");
}

TEST(find_cmd, parse_native_find_type_d) {
  FindArgs parsed = parse_find_args({".", "-type", "d"}).value();
  EXPECT_EQ(parsed.pattern, "*");
  EXPECT_EQ(parsed.file_type, "d");
}

TEST(find_cmd, parse_native_find_maxdepth) {
  FindArgs parsed = parse_find_args({".", "-name", "*.toml", "-maxdepth", "2"}).value();
  EXPECT_EQ(parsed.pattern, "*.toml");
  EXPECT_EQ(parsed.max_depth, std::optional<size_t>(2));
  EXPECT_EQ(parsed.max_results, size_t{50});  // max_results unchanged by -maxdepth
}

TEST(find_cmd, parse_native_find_iname) {
  FindArgs parsed = parse_find_args({".", "-iname", "Makefile"}).value();
  EXPECT_EQ(parsed.pattern, "Makefile");
  EXPECT_TRUE(parsed.case_insensitive);
}

TEST(find_cmd, parse_native_find_name_is_case_sensitive) {
  FindArgs parsed = parse_find_args({".", "-name", "*.rs"}).value();
  EXPECT_FALSE(parsed.case_insensitive);
}

TEST(find_cmd, parse_native_find_no_path) {
  // `find -name "*.rs"` without explicit path defaults to "."
  FindArgs parsed = parse_find_args({"-name", "*.rs"}).value();
  EXPECT_EQ(parsed.pattern, "*.rs");
  EXPECT_EQ(parsed.path, ".");
}

// --- parse_find_args: unsupported flags ---

TEST(find_cmd, parse_native_find_not_is_not_native) {
  EXPECT_EQ(class_of({".", "-name", "*.rs", "-not", "-name", "*_test.rs"}), "compress");
}

TEST(find_cmd, parse_native_find_exec_is_not_native) {
  EXPECT_EQ(class_of({".", "-name", "*.tmp", "-exec", "rm", "{}", ";"}), "verbatim");
}

// --- parse_find_args: RTK syntax ---

TEST(find_cmd, parse_rtk_syntax_pattern_only) {
  FindArgs parsed = parse_find_args({"*.rs"}).value();
  EXPECT_EQ(parsed.pattern, "*.rs");
  EXPECT_EQ(parsed.path, ".");
}

TEST(find_cmd, parse_rtk_syntax_pattern_and_path) {
  FindArgs parsed = parse_find_args({"*.rs", "src"}).value();
  EXPECT_EQ(parsed.pattern, "*.rs");
  EXPECT_EQ(parsed.path, "src");
}

TEST(find_cmd, parse_rtk_syntax_with_flags) {
  FindArgs parsed = parse_find_args({"*.rs", "src", "-m", "10", "-t", "d"}).value();
  EXPECT_EQ(parsed.pattern, "*.rs");
  EXPECT_EQ(parsed.path, "src");
  EXPECT_EQ(parsed.max_results, size_t{10});
  EXPECT_EQ(parsed.file_type, "d");
}

TEST(find_cmd, parse_empty_args) {
  FindArgs parsed = parse_find_args({}).value();
  EXPECT_EQ(parsed.pattern, "*");
  EXPECT_EQ(parsed.path, ".");
}

// --- run_from_args integration tests ---

TEST(find_cmd, run_from_args_native_find_syntax) {
  // Simulates: find . -name "*.rs" -type f
  rtk::Result<int32_t> result = run_from_args({".", "-name", "*.rs", "-type", "f"}, 0);
  EXPECT_TRUE(result.is_ok()) << result.error().to_string();
}

TEST(find_cmd, run_from_args_rtk_syntax) {
  // Simulates: rtk find *.rs src
  rtk::Result<int32_t> result = run_from_args({"*.rs", "src"}, 0);
  EXPECT_TRUE(result.is_ok()) << result.error().to_string();
}

TEST(find_cmd, run_from_args_iname_case_insensitive) {
  // -iname should match case-insensitively
  rtk::Result<int32_t> result = run_from_args({".", "-iname", "cargo.toml"}, 0);
  EXPECT_TRUE(result.is_ok()) << result.error().to_string();
}

// --- #1101: dotfile pattern should not skip hidden files ---

TEST(find_cmd, find_dotfile_pattern_includes_hidden) {
  // .gitignore exists at the repo root — must be found when using a dotfile pattern
  rtk::Result<int32_t> result = run("find", ".gitignore", ".", 50, true, 1, "f", false, 0);
  EXPECT_TRUE(result.is_ok()) << "run with dotfile pattern should not error";
}

TEST(find_cmd, find_regular_pattern_skips_hidden) {
  // Non-dot pattern should not error (hidden dirs remain skipped)
  rtk::Result<int32_t> result = run("find", "*.rs", "src", 5, true, std::nullopt, "f", false, 0);
  EXPECT_TRUE(result.is_ok()) << result.error().to_string();
}

// --- integration: run on this repo ---

TEST(find_cmd, find_rs_files_in_src) {
  // Should find .rs files without error
  rtk::Result<int32_t> result =
      run("find", "*.rs", "src", 100, true, std::nullopt, "f", false, 0);
  EXPECT_TRUE(result.is_ok()) << result.error().to_string();
}

TEST(find_cmd, find_dot_pattern_works) {
  // "." pattern should not error (was broken before)
  rtk::Result<int32_t> result = run("find", ".", "src", 10, true, std::nullopt, "f", false, 0);
  EXPECT_TRUE(result.is_ok()) << result.error().to_string();
}

TEST(find_cmd, find_no_matches) {
  rtk::Result<int32_t> result =
      run("find", "*.xyz_nonexistent", "src", 50, true, std::nullopt, "f", false, 0);
  EXPECT_TRUE(result.is_ok()) << result.error().to_string();
}

TEST(find_cmd, find_respects_max) {
  // With max=2, should not error
  rtk::Result<int32_t> result = run("find", "*.rs", "src", 2, true, std::nullopt, "f", false, 0);
  EXPECT_TRUE(result.is_ok()) << result.error().to_string();
}

TEST(find_cmd, rtk_max_flag_marks_cap_explicit) {
  FindArgs parsed = parse_find_args({"*.rs", "-m", "10"}).value();
  EXPECT_TRUE(parsed.max_explicit);
  FindArgs long_form = parse_find_args({"*.rs", "--max", "10"}).value();
  EXPECT_TRUE(long_form.max_explicit);
}

TEST(find_cmd, native_syntax_cap_stays_implicit) {
  FindArgs parsed = parse_find_args({".", "-name", "*.rs", "-type", "f"}).value();
  EXPECT_FALSE(parsed.max_explicit);
}

TEST(find_cmd, default_cap_stays_implicit) {
  FindArgs parsed = parse_find_args({}).value();
  EXPECT_FALSE(parsed.max_explicit);
  FindArgs second = parse_find_args({"*.rs", "src"}).value();
  EXPECT_FALSE(second.max_explicit);
}

TEST(find_cmd, tee_remainder_matches_hidden_files_when_dir_sort_diverges) {
  // "logs-old/f01" < "logs/f01" in flat path sort ('-' < '/'), but the
  // display sorts by dir name where "logs" < "logs-old". The tee must
  // follow display order or tail returns already-shown files.
  std::vector<std::string> files;
  for (int i = 1; i <= 30; i++) {
    files.push_back(fmt::format("logs/f{:02}.txt", i));
    files.push_back(fmt::format("logs-old/f{:02}.txt", i));
  }
  std::sort(files.begin(), files.end());
  EXPECT_TRUE(rtk::str::starts_with(files[0], "logs-old/"));

  std::vector<std::string> ordered = display_ordered(files);
  EXPECT_TRUE(rtk::str::starts_with(ordered[0], "logs/"));
  EXPECT_EQ(ordered.size(), size_t{60});

  std::vector<std::string> hidden(ordered.begin() + 50, ordered.end());
  EXPECT_EQ(hidden.front(), "logs-old/f21.txt");
  EXPECT_EQ(hidden.back(), "logs-old/f30.txt");
  for (const auto& f : hidden) {
    EXPECT_TRUE(rtk::str::starts_with(f, "logs-old/"));
  }
}

TEST(find_cmd, display_ordered_keeps_root_files_in_root_group) {
  std::vector<std::string> files = args({"zebra.txt", "logs/a.txt", "alpha.txt"});
  std::vector<std::string> ordered = display_ordered(files);
  EXPECT_EQ(ordered, args({"zebra.txt", "alpha.txt", "logs/a.txt"}));
}

TEST(find_cmd, capped_listing_no_truncation) {
  std::vector<std::string> files = args({"a.rs", "b.rs"});
  EXPECT_EQ(build_capped_listing(files, 10), "a.rs\nb.rs\n");
}

TEST(find_cmd, capped_listing_truncates_with_marker) {
  std::vector<std::string> files = args({"a.rs", "b.rs", "c.rs", "d.rs"});
  EXPECT_EQ(build_capped_listing(files, 2), "a.rs\nb.rs\n+2 more\n");
}

TEST(find_cmd, capped_listing_at_exact_max_has_no_marker) {
  std::vector<std::string> files = args({"a.rs", "b.rs"});
  EXPECT_EQ(build_capped_listing(files, 2), "a.rs\nb.rs\n");
}

TEST(find_cmd, capped_baseline_beats_grouped_summary_on_tiny_result_sets) {
  std::vector<std::string> files = args({"a.rs"});
  std::string capped = build_capped_listing(files, 10);
  std::string grouped = "1F 1D:\n\n./ a.rs\n\next: .rs(1)\n";
  EXPECT_EQ(rtk::core::guard::never_worse(capped, grouped), capped);
}

TEST(find_cmd, find_gitignored_excluded) {
  // target/ is in .gitignore — files inside should not appear
  rtk::Result<int32_t> result = run("find", "*", ".", 1000, true, std::nullopt, "f", false, 0);
  EXPECT_TRUE(result.is_ok()) << result.error().to_string();
  // We can't easily capture stdout in unit tests, but at least
  // verify it runs without error. The smoke tests verify content.
}

TEST(find_cmd, missing_path_with_separator_is_a_find_path_not_a_pattern) {
  FindArgs p = parse_find_args({"/definitely/missing/xyz", "-maxdepth", "1"}).value();
  EXPECT_EQ(p.path, "/definitely/missing/xyz");
  EXPECT_EQ(p.pattern, "*");
  FindArgs relative = parse_find_args({"./nope_xyz"}).value();
  EXPECT_EQ(relative.path, "./nope_xyz");
  EXPECT_EQ(relative.pattern, "*");
  Dispatch dispatched = dispatch(args({"/definitely/missing/xyz", "-mtime", "+0"})).value();
  const auto* compress = std::get_if<Dispatch::Compress>(&dispatched.value);
  ASSERT_TRUE(compress != nullptr) << "expected compress";
  EXPECT_EQ(compress->paths, args({"/definitely/missing/xyz"}));
  EXPECT_EQ(compress->expr, args({"-mtime", "+0"}));
}

TEST(find_cmd, native_run_reports_missing_path_as_exit_1) {
  int32_t code = run("find", "*", "/definitely/missing/xyz", 10, false, std::nullopt, "f", false,
                     0)
                      .value();
  EXPECT_EQ(code, 1);
}

TEST(find_cmd, the_find_label_has_one_blank_between_words) {
  EXPECT_EQ(find_label(args({"-L", "a b", "-name", "*.rs"})), "find -L 'a b' -name '*.rs'");
  EXPECT_EQ(find_label(args({"d", "-name", "*.rs"})), "find d -name '*.rs'");
  EXPECT_EQ(find_label(args({"-L", "d"})), "find -L d");
  EXPECT_EQ(find_label(args({"d"})), "find d");
  EXPECT_EQ(find_label(args({})), "find");
}

/// The rtk column of a filtered row holds the arguments as typed, for the native walk
/// and for the compressed `find` alike.
TEST(find_cmd, a_filtered_row_keeps_the_find_arguments) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::core::test_isolation::TempDir home = rtk::core::test_isolation::tempdir();
  ASSERT_TRUE(rtk::fs::create_dir(tmp.path().join(rtk::Path("sub.rs"))).is_ok())
      << "create a directory to find";
  ASSERT_TRUE(rtk::fs::write(tmp.path().join(rtk::Path("a.rs")), "").is_ok())
      << "create a file to find";
  std::string root = tmp.path().to_string_lossy();
  std::string quoted = rtk::core::shell::quote_word(root);

  struct Case {
    std::vector<std::string> words;
    bool native;
    std::string expected;
  };
  std::vector<Case> cases = {
      {{root, "-iname", "*.RS", "-maxdepth", "1", "-type", "d"}, true,
       fmt::format("rtk find {} -iname '*.RS' -maxdepth 1 -type d", quoted)},
      {{root, "-iname", "*.RS", "-t", "d"}, true,
       fmt::format("rtk find {} -iname '*.RS' -t d", quoted)},
      {{root, "-iname", "*.RS", "-maxdepth", "1", "-m", "5"}, true,
       fmt::format("rtk find {} -iname '*.RS' -maxdepth 1 -m 5", quoted)},
      {{"*.rs", root}, true, fmt::format("rtk find '*.rs' {}", quoted)},
      {{root, "-name", "*.rs", "-mmin", "-600", "-t", "d"}, false,
       fmt::format("rtk find {} -name '*.rs' -mmin -600 -t d", quoted)},
  };
  rtk::core::test_isolation::with_root(home.path(), [&] {
    for (const Case& c : cases) {
      Dispatch dispatched = dispatch(c.words).value();
      if (const auto* native = std::get_if<Dispatch::Native>(&dispatched.value)) {
        EXPECT_TRUE(c.native);
        auto [files, filtered] = native_walk(native->parsed.path, native->parsed.pattern,
                                             native->parsed.max_depth,
                                             native->parsed.file_type == "d",
                                             native->parsed.case_insensitive, true);
        EXPECT_FALSE(files.empty()) << "matches no entry";
      } else if (std::holds_alternative<Dispatch::Compress>(dispatched.value)) {
        EXPECT_FALSE(c.native) << "went to compress";
      }
      rtk::Result<int32_t> ran = run_from_args(c.words, 0);
      EXPECT_TRUE(ran.is_ok()) << ran.error().to_string();
    }
    rtk::core::tracking::Tracker tracker = rtk::core::tracking::Tracker::new_().value();
    std::vector<rtk::core::tracking::CommandRecord> recent = tracker.get_recent(20).value();
    std::vector<std::string> stored;
    for (const auto& row : recent) stored.push_back(row.rtk_cmd);
    for (const Case& c : cases) {
      EXPECT_TRUE(std::find(stored.begin(), stored.end(), c.expected) != stored.end())
          << "no row " << c.expected;
    }
  });
}

/// Output that is not UTF-8 passes through unfiltered, and its row keeps the
/// arguments that ran, so it reads back as the command. Run as a child, so the
/// raw bytes go to its captured stdout rather than the harness's. Linux only:
/// other file systems refuse a name that is not UTF-8.
#ifdef __linux__
TEST(find_cmd, a_passthrough_row_keeps_the_find_arguments) {
  if (!rtk::core::test_isolation::rtk_binary_is_built()) {
    GTEST_SKIP() << "rtk binary not built";
  }
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::core::test_isolation::TempDir home = rtk::core::test_isolation::tempdir();
  rtk::PathBuf bad("bad\xff.rs");
  ASSERT_TRUE(rtk::fs::write(tmp.path().join(bad), "x").is_ok())
      << "create a non-UTF-8 file name";
  std::string root = tmp.path().to_string_lossy();
  rtk::core::test_isolation::with_root(home.path(), [&] {
    rtk::Command cmd = rtk::core::test_isolation::rtk_command();
    cmd.args({"find", root, "-name", "*.rs", "-mmin", "-600"});
    rtk::Result<rtk::Output> output = cmd.output();
    ASSERT_TRUE(output.is_ok()) << "run rtk find";
    EXPECT_TRUE(output.value().status.success())
        << output.value().status.to_string();

    rtk::core::tracking::Tracker tracker = rtk::core::tracking::Tracker::new_().value();
    std::vector<rtk::core::tracking::CommandRecord> recent = tracker.get_recent(5).value();
    std::string expected =
        fmt::format("rtk:passthrough find {} -name '*.rs' -mmin -600",
                    rtk::core::shell::quote_word(root));
    bool found = false;
    for (const auto& row : recent) {
      if (row.rtk_cmd == expected) found = true;
    }
    EXPECT_TRUE(found) << "no row " << expected;
  });
}
#endif

TEST(find_cmd, native_run_returns_zero_on_success) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  rtk::core::user_env::with_path("RTK_TEE_DIR", std::optional<const rtk::Path*>(&tmp.path()), [&] {
    ASSERT_TRUE(rtk::fs::write(tmp.path().join(rtk::Path("a.txt")), "x").is_ok());
    std::string root = tmp.path().to_string_lossy();
    EXPECT_EQ(run("find", "*.txt", root, 10, false, std::nullopt, "f", false, 0).value(), 0);
  });
}

TEST(find_cmd, run_from_args_propagates_find_exit_status) {
  std::vector<std::string> argv = {"/definitely/missing/xyz", "-mtime", "+0"};
  // Resolve `find` exactly the way rtk's passthrough does. A bare
  // `Command::new("find")` resolves differently on Windows (System32
  // precedes PATH in the CreateProcess search order, picking up
  // find.exe whose exit codes differ from GNU find), which breaks the
  // like-for-like comparison this test relies on.
  rtk::Command baseline = rtk::core::utils::resolved_command("find");
  rtk::Result<rtk::Output> expected_output = baseline.args(argv).output();
  int expected = 127;
  if (expected_output.is_ok()) {
    expected = expected_output.value().status.code().value_or(1);
  }
  int32_t code = run_from_args(args(argv), 0).value();
  EXPECT_EQ(code, expected);
}

TEST(find_cmd, hidden_and_ignored_matches_are_collected_for_disclosure) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  const rtk::Path& root = tmp.path();
  // The developer's init template could seed `.git/info/exclude`, which
  // the walk honours.
  rtk::Command init("git");
  init.args({"init", "-q"}).current_dir(root.as_str());
  rtk::core::test_isolation::isolate_git(init);
  rtk::Result<rtk::Output> init_status = init.output();
  if (!init_status.is_ok() || !init_status.value().status.success()) {
    GTEST_SKIP() << "no git: .gitignore cannot apply, nothing to assert";
  }
  ASSERT_TRUE(rtk::fs::write(root.join(rtk::Path(".gitignore")), "secret.txt\nbuild/\n").is_ok());
  ASSERT_TRUE(rtk::fs::write(root.join(rtk::Path("secret.txt")), "x").is_ok());
  ASSERT_TRUE(rtk::fs::write(root.join(rtk::Path("visible.txt")), "y").is_ok());
  ASSERT_TRUE(rtk::fs::create_dir(root.join(rtk::Path(".hidden"))).is_ok());
  ASSERT_TRUE(rtk::fs::write(root.join(rtk::Path(".hidden")).join(rtk::Path("h.txt")), "z").is_ok());
  ASSERT_TRUE(rtk::fs::create_dir(root.join(rtk::Path("build"))).is_ok());
  ASSERT_TRUE(rtk::fs::write(root.join(rtk::Path("build")).join(rtk::Path("out.txt")), "w").is_ok());
  std::string root_s = root.to_string_lossy();

  auto [files, filtered] = native_walk(root_s, "*.txt", std::nullopt, false, false, false);
  EXPECT_EQ(files, std::vector<std::string>{"visible.txt"});
  EXPECT_EQ(filtered,
            (std::vector<std::string>{".hidden/", "build/", "secret.txt"}));

  auto [_, deep_filtered] = native_walk(root_s, "*.txt", 0, false, false, false);
  EXPECT_TRUE(deep_filtered.empty());

  auto [dot_files, dot_filtered] = native_walk(root_s, ".gitignore", std::nullopt, false, false,
                                              false);
  EXPECT_EQ(dot_files, std::vector<std::string>{".gitignore"});
  EXPECT_EQ(dot_filtered, std::vector<std::string>{"build/"});
}

TEST(find_cmd, disclosure_survives_the_output_guard) {
  rtk::core::test_isolation::TempDir tee = rtk::core::test_isolation::tempdir();
  rtk::core::user_env::with_path("RTK_TEE_DIR", std::optional<const rtk::Path*>(&tee.path()), [&] {
    rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();
    std::string shown = render(std::vector<std::string>{"visible.txt"}, 50, false,
                               std::vector<std::string>{"secret.txt"},
                               "find . -name '*.txt'", "visible.txt", timer);
    EXPECT_TRUE(rtk::str::contains(shown, "(1 filtered")) << shown;
    std::string empty_shown = render({}, 50, false, std::vector<std::string>{"secret.txt"},
                                     "find . -name secret.txt", "", timer);
    EXPECT_TRUE(rtk::str::contains(empty_shown, "(1 filtered")) << empty_shown;
  });
}

TEST(find_cmd, symlinked_root_still_discloses) {
  rtk::core::test_isolation::TempDir tmp = rtk::core::test_isolation::tempdir();
  const rtk::Path& root = tmp.path();
  ASSERT_TRUE(rtk::fs::create_dir_all(root.join(rtk::Path("sub")).join(rtk::Path(".hidden")))
                  .is_ok());
  ASSERT_TRUE(rtk::fs::write(root.join(rtk::Path("sub")).join(rtk::Path("a.txt")), "a").is_ok());
  ASSERT_TRUE(rtk::fs::write(root.join(rtk::Path("sub")).join(rtk::Path(".hidden")).join(
                                 rtk::Path("h.txt")),
                             "h")
                  .is_ok());
  ASSERT_TRUE(rtk::fs::symlink(root.join(rtk::Path("sub")), root.join(rtk::Path("link"))).is_ok());
  std::string link = root.join(rtk::Path("link")).to_string_lossy();
  auto [files, filtered] = native_walk(link, "*.txt", std::nullopt, false, false, false);
  EXPECT_EQ(files, std::vector<std::string>{"a.txt"});
  EXPECT_EQ(filtered, std::vector<std::string>{".hidden/"});
}

TEST(find_cmd, filtered_hint_names_the_count) {
  EXPECT_FALSE(rtk::cmds::system::find_cmd::detail::filtered_hint({}).has_value());
  std::optional<std::string> h = rtk::cmds::system::find_cmd::detail::filtered_hint(
      {"secret.txt", ".hidden/h.txt"});
  ASSERT_TRUE(h.has_value());
  EXPECT_TRUE(rtk::str::starts_with(*h, "... (2 filtered")) << *h;
}

}  // namespace
