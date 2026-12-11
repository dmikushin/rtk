// std::path::{Path, PathBuf} with Rust's (Unix) semantics.
//
// One type serves both: rtk::Path is an owned path; functions that take
// `&Path` take `const rtk::Path&`, and `Path::new("x")` is `rtk::Path("x")`.
// `rtk::PathBuf` is an alias. Rust's component rules apply: `join` with an
// absolute path replaces, `parent` of "a" is "" and of "/" is none,
// `file_name` of "a/.." is none, `extension` ignores a leading dot, trailing
// slashes and "." components are normalised away when components are read.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk {

class Path {
 public:
  Path() = default;
  Path(std::string s) : s_(std::move(s)) {}       // NOLINT: PathBuf::from / Path::new
  Path(std::string_view s) : s_(s) {}             // NOLINT
  Path(const char* s) : s_(s) {}                  // NOLINT

  /// The path as bytes (`as_os_str`). Rust's `to_string_lossy` and `display`
  /// print this with invalid UTF-8 replaced; `to_str` is nullopt then.
  const std::string& as_str() const { return s_; }
  std::string to_string_lossy() const;
  std::string display() const { return to_string_lossy(); }
  std::optional<std::string> to_str() const;

  /// `self.join(p)`
  Path join(const Path& p) const;
  /// `PathBuf::push` / `pop` (pop returns false when there is no parent)
  void push(const Path& p);
  bool pop();
  std::optional<Path> parent() const;
  std::optional<std::string> file_name() const;
  std::optional<std::string> file_stem() const;
  std::optional<std::string> extension() const;
  Path with_extension(std::string_view ext) const;
  Path with_file_name(std::string_view name) const;
  void set_extension(std::string_view ext);
  bool is_absolute() const { return !s_.empty() && s_[0] == '/'; }
  bool is_relative() const { return !is_absolute(); }
  bool has_root() const { return is_absolute(); }
  /// `starts_with`/`ends_with` compare whole components, as in Rust.
  bool starts_with(const Path& base) const;
  bool ends_with(const Path& child) const;
  /// `strip_prefix` by whole components; nullopt when `base` is not a prefix.
  std::optional<Path> strip_prefix(const Path& base) const;
  /// `components()` rendered as strings: "/" for the root, "." only as a
  /// leading CurDir, ".." kept, empty and interior "." dropped.
  std::vector<std::string> components() const;
  /// `ancestors()`: self, parent, grandparent, ...
  std::vector<Path> ancestors() const;

  // Filesystem queries (`Path::exists` etc.).
  bool exists() const;
  bool is_file() const;
  bool is_dir() const;
  bool is_symlink() const;

  bool empty() const { return s_.empty(); }
  bool operator==(const Path& o) const;  // component-wise, as Rust's PartialEq
  bool operator<(const Path& o) const;   // component-wise Ord
  operator std::string_view() const { return s_; }  // NOLINT

 private:
  std::string s_;
};

using PathBuf = Path;

/// std::path::MAIN_SEPARATOR
inline constexpr char MAIN_SEPARATOR = '/';

}  // namespace rtk
