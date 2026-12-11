// Port of the #[cfg(test)] mod tests of src/cmds/system/format_cmd.rs.
#include "cmds/system/format_cmd.hpp"

#include "compat/fs.hpp"
#include "compat/path.hpp"
#include "compat/str.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <unistd.h>
#include <fstream>
#include <string>
#include <vector>

namespace format_cmd = rtk::cmds::system::format_cmd;

namespace {

std::vector<std::string> args_list(std::initializer_list<std::string_view> words) {
  std::vector<std::string> out;
  for (auto w : words) out.emplace_back(w);
  return out;
}

/// TempDir: a directory under std::filesystem's temp path, removed on destruction.
class TempDir {
 public:
  TempDir() {
    static size_t counter = 0;
    fs_path_ = std::filesystem::temp_directory_path() /
               fmt::format("rtk-format-test-{}-{}", ::getpid(), counter++);
    std::filesystem::create_directories(fs_path_);
    path_ = rtk::Path(fs_path_.string());
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(fs_path_, ec);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  const rtk::Path& path() const { return path_; }

 private:
  std::filesystem::path fs_path_;
  rtk::Path path_;
};

void write_file(const rtk::Path& path, std::string_view content) {
  std::ofstream out(path.as_str(), std::ios::binary);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

}  // namespace

TEST(format_cmd, test_detect_formatter_from_explicit_arg) {
  EXPECT_EQ(format_cmd::detail::detect_formatter(args_list({"black", "--check"})), "black");
  EXPECT_EQ(format_cmd::detail::detect_formatter(args_list({"prettier", "."})), "prettier");
  EXPECT_EQ(format_cmd::detail::detect_formatter(args_list({"ruff", "format"})), "ruff");
}

TEST(format_cmd, test_detect_formatter_from_pyproject_black) {
  TempDir temp_dir;
  const rtk::Path pyproject_path = temp_dir.path().join("pyproject.toml");
  write_file(pyproject_path, "[tool.black]\nline-length = 88\n");

  EXPECT_EQ(format_cmd::detail::detect_formatter_in_dir({}, temp_dir.path()), "black");
}

TEST(format_cmd, test_detect_formatter_from_pyproject_ruff) {
  TempDir temp_dir;
  const rtk::Path pyproject_path = temp_dir.path().join("pyproject.toml");
  write_file(pyproject_path, "[tool.ruff.format]\nindent-width = 4\n");

  EXPECT_EQ(format_cmd::detail::detect_formatter_in_dir({}, temp_dir.path()), "ruff");
}

TEST(format_cmd, test_detect_formatter_from_package_json) {
  TempDir temp_dir;
  const rtk::Path package_path = temp_dir.path().join("package.json");
  write_file(package_path, "{\"name\": \"test\"}\n");

  EXPECT_EQ(format_cmd::detail::detect_formatter_in_dir({}, temp_dir.path()), "prettier");
}

TEST(format_cmd, test_filter_black_all_formatted) {
  const std::string output = "All done! ✨ 🍰 ✨\n5 files left unchanged.";
  const std::string result = format_cmd::detail::filter_black_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "Format (black)")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "All files formatted")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "5 files checked")) << result;
}

TEST(format_cmd, test_filter_black_needs_formatting) {
  const std::string output = R"(would reformat: src/main.py
would reformat: tests/test_utils.py
Oh no! 💥 💔 💥
2 files would be reformatted, 3 files would be left unchanged.)";

  const std::string result = format_cmd::detail::filter_black_output(output);
  EXPECT_TRUE(rtk::str::contains(result, "2 files need formatting")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "main.py")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "test_utils.py")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "3 files already formatted")) << result;
  EXPECT_TRUE(rtk::str::contains(result, "Run `black .`")) << result;
}

TEST(format_cmd, test_compact_path) {
  EXPECT_EQ(format_cmd::detail::compact_path("/Users/foo/project/src/main.py"), "src/main.py");
  EXPECT_EQ(format_cmd::detail::compact_path("/home/user/app/lib/utils.py"), "lib/utils.py");
  EXPECT_EQ(format_cmd::detail::compact_path("C:\\Users\\foo\\project\\tests\\test.py"),
            "tests/test.py");
  EXPECT_EQ(format_cmd::detail::compact_path("relative/file.py"), "file.py");
}
