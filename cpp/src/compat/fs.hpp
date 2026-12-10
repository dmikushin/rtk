// std::fs with Rust's semantics. Every fallible call returns rtk::Result with an
// io error (Error::from_errno) so `e.io()->kind == IoErrorKind::NotFound`
// works as `e.kind() == ErrorKind::NotFound` does in Rust, and Display is
// Rust's ("No such file or directory (os error 2)").
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"
#include "compat/time.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::fs {

enum class FileKind { File, Dir, Symlink, Fifo, Socket, BlockDevice, CharDevice, Other };

/// std::fs::Metadata
struct Metadata {
  FileKind kind = FileKind::Other;
  uint64_t len = 0;
  uint32_t mode = 0;  // PermissionsExt::mode (st_mode)
  uint64_t ino = 0;
  uint64_t dev = 0;
  uint64_t nlink = 0;
  uint32_t uid = 0;
  SystemTime modified;
  bool is_file() const { return kind == FileKind::File; }
  bool is_dir() const { return kind == FileKind::Dir; }
  bool is_symlink() const { return kind == FileKind::Symlink; }
  bool is_fifo() const { return kind == FileKind::Fifo; }
  bool is_char_device() const { return kind == FileKind::CharDevice; }
  bool is_block_device() const { return kind == FileKind::BlockDevice; }
  bool is_socket() const { return kind == FileKind::Socket; }
};

/// One entry of read_dir: its full path (`entry.path()`), name and type
/// (`entry.file_type()`, from d_type or lstat — never following symlinks).
struct DirEntry {
  Path path;
  std::string file_name;
  FileKind kind = FileKind::Other;
};

Result<std::string> read_to_string(const Path& p);  // error InvalidData when not UTF-8
Result<std::string> read(const Path& p);            // bytes
Result<Unit> write(const Path& p, std::string_view contents);
Result<Unit> create_dir(const Path& p);
Result<Unit> create_dir_all(const Path& p);
Result<Unit> remove_file(const Path& p);
Result<Unit> remove_dir(const Path& p);
Result<Unit> remove_dir_all(const Path& p);
Result<Unit> rename(const Path& from, const Path& to);
Result<uint64_t> copy(const Path& from, const Path& to);
Result<Metadata> metadata(const Path& p);          // follows symlinks
Result<Metadata> symlink_metadata(const Path& p);  // does not
Result<Path> canonicalize(const Path& p);
Result<Path> read_link(const Path& p);
/// read_dir: entries in the order the OS returns them (Rust does not sort).
Result<std::vector<DirEntry>> read_dir(const Path& p);
Result<Unit> set_permissions(const Path& p, uint32_t mode);
Result<Unit> symlink(const Path& original, const Path& link);  // std::os::unix::fs::symlink

/// OpenOptions, the combinations rtk uses. The returned descriptor is
/// O_CLOEXEC; File closes it.
class File {
 public:
  File() = default;
  explicit File(int fd) : fd_(fd) {}
  File(File&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
  File& operator=(File&& o) noexcept;
  File(const File&) = delete;
  ~File();
  int fd() const { return fd_; }
  Result<Unit> write_all(std::string_view data);
  Result<std::string> read_to_end();
  Result<Unit> sync_all();
  Result<Metadata> metadata() const;

 private:
  int fd_ = -1;
};

struct OpenOptions {
  bool read = false, write = false, append = false, truncate = false, create = false, create_new = false;
  std::optional<uint32_t> mode;  // OpenOptionsExt::mode; default 0o666 as Rust
  Result<File> open(const Path& p) const;
};

Result<File> open(const Path& p);    // File::open: read-only
Result<File> create(const Path& p);  // File::create: write, create, truncate

}  // namespace rtk::fs
