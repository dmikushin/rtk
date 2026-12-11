// Port of tests/git_ls_tree_test.rs: `rtk git ls-tree` folds a plain path list
// (`--name-only`, `--name-status`) into one line per directory run and hands every
// other form through byte-identical to git.
//
// One TEST(git_ls_tree, <rust_test_name>) per `#[test]`, in the Rust file's order.
// The Rust file holds no `#[cfg(windows)]` test, so nothing is dropped. All three
// spawn the built `rtk`, so a build without the binary skips
// (rtk::test::rtk_binary_is_built()).

#include <gtest/gtest.h>

#include <fmt/format.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "support/integration.hpp"

namespace {

const std::vector<std::string_view> FILES = {
    "Cargo.toml",
    "README.md",
    "my file.txt",
    "dir with space/a.rs",
    "quote\"name.txt",
    "src/\u{e9}.rs",
    "src/lib.rs",
    "src/main.rs",
    "src/cmds/alpha.rs",
    "src/cmds/beta.rs",
    "src/cmds/gamma.rs",
    "tests/one.rs",
    "tests/two.rs",
};

rtk::Command git(const rtk::Path& repo) {
  rtk::Command cmd = rtk::test::native_command("git");
  rtk::test::isolate_git(cmd);
  cmd.current_dir(repo.as_str());
  return cmd;
}

rtk::core::test_isolation::TempDir repo_with_awkward_paths() {
  rtk::core::test_isolation::TempDir repo = rtk::test::temp_git_repo();
  const rtk::Output blob = git(repo.path())
                               .args({"hash-object", "-w", "--stdin"})
                               .stdin(rtk::Stdio::null())
                               .output()
                               .expect("git hash-object");
  if (!blob.status.success()) {
    rtk::panic(fmt::format("hash-object: ExitStatus({})", blob.status.to_string()));
  }
  if (!rtk::str::is_valid_utf8(blob.stdout_)) rtk::panic("object id");
  const std::string oid = blob.stdout_;
  for (const std::string_view file : FILES) {
    // Git for Windows validates index paths too; these names never reach the filesystem.
    const rtk::Output add = git(repo.path())
                                .args({"-c", "core.protectNTFS=false", "update-index", "--add",
                                       "--cacheinfo", "100644", std::string(rtk::str::trim(oid)),
                                       std::string(file)})
                                .output()
                                .expect("git update-index");
    if (!add.status.success()) {
      rtk::panic(fmt::format("{}: ExitStatus({})", rtk::str::debug(file), add.status.to_string()));
    }
  }
  const rtk::Output commit = git(repo.path())
                                 .args({"-c", "user.name=t", "-c", "user.email=t@t", "commit",
                                        "-qm", "files"})
                                 .output()
                                 .expect("git commit");
  if (!commit.status.success()) {
    rtk::panic(fmt::format("commit: ExitStatus({})", commit.status.to_string()));
  }
  return repo;
}

rtk::Output rtk_ls_tree(const rtk::Path& repo, const std::vector<std::string_view>& args) {
  rtk::Command cmd = rtk::test::rtk_command();
  cmd.env("RTK_NO_TRACK", "1").current_dir(repo.as_str()).arg("git");
  cmd.args(args);
  return cmd.output().expect("rtk git ls-tree");
}

rtk::Output native_ls_tree(const rtk::Path& repo, const std::vector<std::string_view>& args) {
  return git(repo).args(args).output().expect("git ls-tree");
}

/// Reads a folded listing back into git's lines: `<dir>/ name…` (`./` for no directory
/// part), or a quoted path on its own line, verbatim when it holds a `\` escape and
/// unwrapped otherwise.
std::string unfold(std::string_view folded) {
  std::string paths;
  for (const std::string_view line : rtk::str::lines(folded)) {
    if (const std::optional<std::string_view> inner = rtk::str::strip_prefix(line, '"')) {
      if (rtk::str::contains(line, '\\')) {
        paths += line;
      } else {
        // `inner.strip_suffix('"').expect("closing quote")`
        const std::optional<std::string_view> body = rtk::str::strip_suffix(*inner, '"');
        if (!body) rtk::panic("closing quote");
        paths += *body;
      }
      paths += '\n';
      continue;
    }
    const std::vector<std::string_view> words = rtk::str::split(line, ' ');
    if (words.empty()) rtk::panic("directory");
    std::string dir(words[0]);
    if (!rtk::str::ends_with(dir, "/")) {
      rtk::panic(fmt::format("{}", rtk::str::debug(line)));
    }
    if (dir == "./") dir.clear();
    for (size_t i = 1; i < words.size(); ++i) {
      paths += dir;
      paths += words[i];
      paths += '\n';
    }
  }
  return paths;
}

/// `format!("{:?}", args)`, the failure messages' prefix.
std::string debug_args(const std::vector<std::string_view>& args) {
  std::string out = "[";
  bool first = true;
  for (const std::string_view a : args) {
    if (!first) out += ", ";
    first = false;
    out += rtk::str::debug(a);
  }
  out += ']';
  return out;
}

/// `format!("{:?}", Output)` — enough of the Rust Debug to say which run failed:
/// its status, exit code and the two streams.
std::string debug_output(const rtk::Output& out) {
  return fmt::format("Output {{ status: ExitStatus({}), stdout: {}, stderr: {} }}",
                     out.status.to_string(), rtk::str::debug(out.stdout_),
                     rtk::str::debug(out.stderr_));
}

}  // namespace

TEST(git_ls_tree, name_only_listing_folds_and_every_path_rebuilds) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  rtk::core::test_isolation::TempDir repo = repo_with_awkward_paths();
  for (const std::vector<std::string_view>& args :
       std::vector<std::vector<std::string_view>>{
           {"ls-tree", "-r", "--name-only", "HEAD"},
           {"ls-tree", "-r", "--name-status", "HEAD"},
           {"-c", "core.quotePath=false", "ls-tree", "-r", "--name-only", "HEAD"},
       }) {
    const rtk::Output native = native_ls_tree(repo.path(), args);
    const rtk::Output rtk = rtk_ls_tree(repo.path(), args);
    ASSERT_EQ(rtk.status.code(), std::optional<int>(0))
        << debug_args(args) << ": " << debug_output(rtk);
    ASSERT_TRUE(rtk::str::is_valid_utf8(native.stdout_)) << "utf-8 listing";
    const std::string native_text = native.stdout_;
    ASSERT_TRUE(rtk::str::is_valid_utf8(rtk.stdout_)) << "utf-8 fold";
    const std::string folded = rtk.stdout_;
    ASSERT_NE(folded, native_text) << debug_args(args) << " should fold";
    ASSERT_LT(folded.size(), native_text.size()) << debug_args(args) << ":\n" << folded;
    EXPECT_EQ(unfold(folded), native_text) << debug_args(args) << ":\n" << folded;
    EXPECT_TRUE(rtk::str::contains(folded, "src/cmds/ alpha.rs beta.rs gamma.rs\n"))
        << debug_args(args) << ":\n"
        << folded;
    EXPECT_TRUE(rtk::str::contains(folded, "\"my file.txt\"\n"))
        << debug_args(args) << ":\n"
        << folded;
    EXPECT_TRUE(rtk::str::contains(folded, "\"dir with space/a.rs\"\n"))
        << debug_args(args) << ":\n"
        << folded;
  }
}

TEST(git_ls_tree, current_directory_tree_entry_is_byte_identical_to_git) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  rtk::core::test_isolation::TempDir repo = repo_with_awkward_paths();
  const rtk::PathBuf subdir = repo.path().join(rtk::Path("src"));
  rtk::fs::create_dir(subdir).expect("create working subdirectory");
  for (const std::vector<std::string_view>& args :
       std::vector<std::vector<std::string_view>>{
           {"ls-tree", "-t", "-r", "--name-only", "HEAD"},
           {"ls-tree", "-d", "-r", "--name-only", "HEAD"},
           {"ls-tree", "-t", "-r", "--name-only", "HEAD", "."},
       }) {
    const rtk::Output native = native_ls_tree(subdir, args);
    ASSERT_TRUE(native.status.success()) << debug_args(args) << ": " << debug_output(native);
    ASSERT_TRUE(rtk::str::starts_with(native.stdout_, "./\n"))
        << debug_args(args) << ": " << debug_output(native);
    const rtk::Output rtk = rtk_ls_tree(subdir, args);
    EXPECT_EQ(rtk.status.code(), native.status.code()) << debug_args(args);
    EXPECT_EQ(rtk.stdout_, native.stdout_) << debug_args(args);
    EXPECT_EQ(rtk.stderr_, native.stderr_) << debug_args(args);
  }
}

TEST(git_ls_tree, other_forms_and_lookups_are_byte_identical_to_git) {
  if (!rtk::test::rtk_binary_is_built()) GTEST_SKIP() << "rtk binary not built";
  rtk::core::test_isolation::TempDir repo = repo_with_awkward_paths();
  for (const std::vector<std::string_view>& args :
       std::vector<std::vector<std::string_view>>{
           {"ls-tree", "HEAD"},
           {"ls-tree", "-r", "HEAD"},
           {"ls-tree", "-r", "-l", "HEAD"},
           {"ls-tree", "-r", "--long", "--name-only", "HEAD"},
           {"ls-tree", "-r", "-z", "--name-only", "HEAD"},
           {"ls-tree", "-r", "--format=%(objectname) %(path)", "HEAD"},
           {"ls-tree", "-r", "--object-only", "HEAD"},
           {"ls-tree", "-r", "--name-o", "HEAD"},
           {"ls-tree", "--name-only", "HEAD", "Cargo.toml"},
           {"ls-tree", "--name-only", "HEAD", "src/main.rs"},
           {"ls-tree", "--name-only", "HEAD", "absent.rs"},
           {"ls-tree", "--name-only", "HEAD", "--", "src/cmds/alpha.rs"},
           {"ls-tree", "-r", "--name-only", "no-such-ref"},
       }) {
    const rtk::Output native = native_ls_tree(repo.path(), args);
    const rtk::Output rtk = rtk_ls_tree(repo.path(), args);
    EXPECT_EQ(rtk.status.code(), native.status.code()) << debug_args(args);
    EXPECT_EQ(rtk.stdout_, native.stdout_)
        << debug_args(args) << ":\nrtk:\n" << rtk::str::from_utf8_lossy(rtk.stdout_) << "\ngit:\n"
        << rtk::str::from_utf8_lossy(native.stdout_);
    EXPECT_EQ(rtk.stderr_.empty(), native.stderr_.empty())
        << debug_args(args) << ": stderr reaches the caller";
  }
}
