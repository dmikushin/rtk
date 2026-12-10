// std::fs with Rust's semantics, translated from library/std/src/fs.rs and the
// Unix implementation in library/std/src/sys/fs/unix.rs. Every fallible call
// goes through `cvt`/`cvt_r`, so errno becomes an io::Error exactly as Rust's
// does (message, kind, raw_os_error), and a path containing a NUL byte is
// Rust's "file name contained an unexpected NUL byte".

#include "compat/fs.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace rtk::fs {

namespace {

// ---- UTF-8 -----------------------------------------------------------------
//
// `std::str::from_utf8(bytes).is_ok()` for read_to_string. This is core's
// run_utf8_validation (library/core/src/str/validations.rs) without the
// word-at-a-time fast path, which only changes speed.

/// https://tools.ietf.org/html/rfc3629
constexpr uint8_t UTF8_CHAR_WIDTH[256] = {
    // 1  2  3  4  5  6  7  8  9  A  B  C  D  E  F
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 0
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 1
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 2
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 3
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 4
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 5
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 6
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 7
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // 8
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // 9
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // A
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // B
    0, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,  // C
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,  // D
    3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,  // E
    4, 4, 4, 4, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  // F
};

bool is_valid_utf8(std::string_view v) {
  size_t index = 0;
  size_t len = v.size();

  while (index < len) {
    auto next = [&]() -> uint8_t {
      index += 1;
      // we needed data, but there was none: error!
      return index < len ? static_cast<uint8_t>(v[index]) : 0;
    };
    auto is_cont = [](uint8_t b) { return (b & 192) == 128; };

    auto first = static_cast<uint8_t>(v[index]);
    if (first >= 128) {
      switch (UTF8_CHAR_WIDTH[first]) {
        case 2:
          if (!is_cont(next())) return false;
          break;
        case 3:
          switch (next()) {
            case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xA5:
            case 0xA6: case 0xA7: case 0xA8: case 0xA9: case 0xAA: case 0xAB:
            case 0xAC: case 0xAD: case 0xAE: case 0xAF:
            case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5:
            case 0xB6: case 0xB7: case 0xB8: case 0xB9: case 0xBA: case 0xBB:
            case 0xBC: case 0xBD: case 0xBE: case 0xBF:
              if (first != 0xE0) return false;
              break;
            case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85:
            case 0x86: case 0x87: case 0x88: case 0x89: case 0x8A: case 0x8B:
            case 0x8C: case 0x8D: case 0x8E: case 0x8F:
            case 0x90: case 0x91: case 0x92: case 0x93: case 0x94: case 0x95:
            case 0x96: case 0x97: case 0x98: case 0x99: case 0x9A: case 0x9B:
            case 0x9C: case 0x9D: case 0x9E: case 0x9F:
              // 0xED excludes the surrogate range
              if (first == 0xED) return false;
              break;
            default:
              return false;
          }
          if (!is_cont(next())) return false;
          break;
        case 4:
          switch (next()) {
            case 0x90: case 0x91: case 0x92: case 0x93: case 0x94: case 0x95:
            case 0x96: case 0x97: case 0x98: case 0x99: case 0x9A: case 0x9B:
            case 0x9C: case 0x9D: case 0x9E: case 0x9F:
            case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xA5:
            case 0xA6: case 0xA7: case 0xA8: case 0xA9: case 0xAA: case 0xAB:
            case 0xAC: case 0xAD: case 0xAE: case 0xAF:
            case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5:
            case 0xB6: case 0xB7: case 0xB8: case 0xB9: case 0xBA: case 0xBB:
            case 0xBC: case 0xBD: case 0xBE: case 0xBF:
              if (first != 0xF0) return false;
              break;
            case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85:
            case 0x86: case 0x87: case 0x88: case 0x89: case 0x8A: case 0x8B:
            case 0x8C: case 0x8D: case 0x8E: case 0x8F:
              if (first != 0xF4) return false;
              break;
            default:
              return false;
          }
          if (!is_cont(next())) return false;
          if (!is_cont(next())) return false;
          break;
        default:
          return false;
      }
      index += 1;
    } else {
      index += 1;
    }
  }

  return true;
}

// ---- sys/pal/unix: cvt / cvt_r --------------------------------------------

// `cvt(ret)`: Ok when `ret` is not -1, Err(last_os_error()) otherwise.
// Rust's cvt is generic over the integer type; so is this one.
template <typename T>
Result<int64_t> cvt(T ret) {
  if (static_cast<long long>(ret) == -1) return Err(Error::from_errno(errno));
  return static_cast<int64_t>(ret);
}

// `cvt_r(f)`: `cvt` with EINTR retried.
template <typename F>
Result<int64_t> cvt_r(F&& f) {
  while (true) {
    auto ret = f();
    if (ret == -1 && errno == EINTR) continue;
    return cvt(ret);
  }
}

// The path as a NUL-terminated string: `run_path_with_cstr`.
std::optional<std::string> path_cstr(const Path& p) {
  const std::string& bytes = p.as_str();
  if (bytes.find('\0') != std::string::npos) return std::nullopt;
  return bytes;
}

// `Read::read_to_end` into a growing buffer, EINTR retried.
Result<Unit> read_fd_to_end(int fd, std::string& out) {
  char buf[8192];
  while (true) {
    ssize_t n = ::read(fd, buf, sizeof buf);
    if (n == -1) {
      if (errno == EINTR) continue;
      return Err(Error::from_errno(errno));
    }
    if (n == 0) break;  // EOF
    out.append(buf, static_cast<size_t>(n));
  }
  return Ok();
}

// ---- FileType -------------------------------------------------------------

FileKind file_kind_from_mode(mode_t mode) {
  switch (mode & S_IFMT) {
    case S_IFREG: return FileKind::File;
    case S_IFDIR: return FileKind::Dir;
    case S_IFLNK: return FileKind::Symlink;
    case S_IFIFO: return FileKind::Fifo;
    case S_IFSOCK: return FileKind::Socket;
    case S_IFBLK: return FileKind::BlockDevice;
    case S_IFCHR: return FileKind::CharDevice;
    default: return FileKind::Other;
  }
}

Metadata metadata_from_stat(const struct stat64& st) {
  Metadata m;
  m.kind = file_kind_from_mode(st.st_mode);
  m.len = static_cast<uint64_t>(st.st_size);
  m.mode = static_cast<uint32_t>(st.st_mode);
  m.ino = static_cast<uint64_t>(st.st_ino);
  m.dev = static_cast<uint64_t>(st.st_dev);
  m.nlink = static_cast<uint64_t>(st.st_nlink);
  m.uid = static_cast<uint32_t>(st.st_uid);
  // FileAttr::modified: st_mtim
  m.modified = SystemTime::from_unix_nanos(static_cast<int64_t>(st.st_mtim.tv_sec) * 1000000000LL +
                                           static_cast<int64_t>(st.st_mtim.tv_nsec));
  return m;
}

// ---- stat / lstat ---------------------------------------------------------

// `sys::fs::stat`
Result<Metadata> stat_path(const char* p) {
  struct stat64 st;
  RTK_TRY_VOID(cvt_r([&] { return ::stat64(p, &st); }));
  return metadata_from_stat(st);
}

// `sys::fs::lstat`
Result<Metadata> lstat_path(const char* p) {
  struct stat64 st;
  RTK_TRY_VOID(cvt_r([&] { return ::lstat64(p, &st); }));
  return metadata_from_stat(st);
}

// `File::file_attr` (`fstat64`)
Result<Metadata> fstat_fd(int fd) {
  struct stat64 st;
  RTK_TRY_VOID(cvt_r([&] { return ::fstat64(fd, &st); }));
  return metadata_from_stat(st);
}

}  // namespace

// ---- File ------------------------------------------------------------------

File& File::operator=(File&& o) noexcept {
  if (this != &o) {
    if (fd_ != -1) ::close(fd_);
    fd_ = o.fd_;
    o.fd_ = -1;
  }
  return *this;
}

File::~File() {
  if (fd_ != -1) ::close(fd_);
}

Result<Unit> File::write_all(std::string_view data) {
  // Write::write_all: loop until every byte is out, EINTR retried, and
  // `write!` returning 0 is io::ErrorKind::WriteZero.
  size_t written = 0;
  while (written < data.size()) {
    ssize_t n = ::write(fd_, data.data() + written, data.size() - written);
    if (n == -1) {
      if (errno == EINTR) continue;
      return Err(Error::from_errno(errno));
    }
    if (n == 0) {
      // io::ErrorKind::WriteZero, which compat/result.hpp's IoErrorKind does
      // not carry; the message is Rust's, the kind falls back to Other.
      return Err(Error::from_io(IoError::new_(IoErrorKind::Other, "failed to write whole buffer")));
    }
    written += static_cast<size_t>(n);
  }
  return Ok();
}

Result<std::string> File::read_to_end() {
  std::string out;
  RTK_TRY_VOID(read_fd_to_end(fd_, out));
  return out;
}

Result<Unit> File::sync_all() {
  RTK_TRY_VOID(cvt_r([&] { return ::fsync(fd_); }));
  return Ok();
}

Result<Metadata> File::metadata() const { return fstat_fd(fd_); }

// ---- OpenOptions -----------------------------------------------------------

namespace {

// `OpenOptions::get_access_mode`
Result<int> get_access_mode(const OpenOptions& o) {
  if (o.read && !o.write && !o.append) return O_RDONLY;
  if (!o.read && o.write && !o.append) return O_WRONLY;
  if (o.read && o.write && !o.append) return O_RDWR;
  if (!o.read && o.append) return O_WRONLY | O_APPEND;
  if (o.read && o.append) return O_RDWR | O_APPEND;
  // (false, false, false)
  if (o.create || o.create_new || o.truncate) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput,
        "creating or truncating a file requires write or append access")));
  }
  return Err(Error::from_io(IoError::new_(
      IoErrorKind::InvalidInput, "must specify at least one of read, write, or append access")));
}

// `OpenOptions::get_creation_mode`
Result<int> get_creation_mode(const OpenOptions& o) {
  if (o.write && !o.append) {
    // {}
  } else if (!o.write && !o.append) {
    if (o.truncate || o.create || o.create_new) {
      return Err(Error::from_io(IoError::new_(
          IoErrorKind::InvalidInput,
          "creating or truncating a file requires write or append access")));
    }
  } else {  // (_, true)
    if (o.truncate && !o.create_new) {
      return Err(Error::from_io(IoError::new_(
          IoErrorKind::InvalidInput,
          "creating or truncating a file requires write or append access")));
    }
  }

  if (!o.create && !o.truncate && !o.create_new) return 0;
  if (o.create && !o.truncate && !o.create_new) return O_CREAT;
  if (!o.create && o.truncate && !o.create_new) return O_TRUNC;
  if (o.create && o.truncate && !o.create_new) return O_CREAT | O_TRUNC;
  return O_CREAT | O_EXCL;  // (_, _, true)
}

}  // namespace

Result<File> OpenOptions::open(const Path& p) const {
  // OpenOptions::open -> File::open_c:
  //   let flags = libc::O_CLOEXEC | opts.get_access_mode()? | opts.get_creation_mode()?;
  //   let fd = cvt_r(|| open64(path, flags, opts.mode as c_int))?;
  auto path = path_cstr(p);
  if (!path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }

  int access = RTK_TRY(get_access_mode(*this));
  int creation = RTK_TRY(get_creation_mode(*this));
  int flags = O_CLOEXEC | access | creation;
  mode_t perm = mode ? static_cast<mode_t>(*mode) : 0666;
  int fd = RTK_TRY(cvt_r([&] { return ::open(path->c_str(), flags, perm); }));
  return File(static_cast<int>(fd));
}

// ---- fs --------------------------------------------------------------------

Result<std::string> read_to_string(const Path& p) {
  // fn inner(path: &Path) -> io::Result<String> {
  //     let mut file = File::open(path)?;
  //     let size = file.metadata().map(|m| usize::try_from(m.len()).unwrap_or(usize::MAX)).ok();
  //     let mut string = String::new();
  //     string.try_reserve_exact(size.unwrap_or(0))?;
  //     io::default_read_to_string(&mut file, &mut string, size)?;
  //     Ok(string)
  // }
  File file = RTK_TRY(open(p));
  (void)file.metadata();  // the size is only a pre-allocation hint
  std::string string;
  RTK_TRY_VOID(read_fd_to_end(file.fd(), string));
  // append_to_string validates the whole buffer; an invalid one is
  // io::Error::INVALID_UTF8.
  if (!is_valid_utf8(string)) {
    return Err(Error::from_io(
        IoError::new_(IoErrorKind::InvalidData, "stream did not contain valid UTF-8")));
  }
  return string;
}

Result<std::string> read(const Path& p) {
  File file = RTK_TRY(open(p));
  (void)file.metadata();  // the size is only a pre-allocation hint
  return file.read_to_end();
}

Result<Unit> write(const Path& p, std::string_view contents) {
  // fn inner(path: &Path, contents: &[u8]) -> io::Result<()> {
  //     File::create(path)?.write_all(contents)
  // }
  File file = RTK_TRY(create(p));
  return file.write_all(contents);
}

Result<Unit> create_dir(const Path& p) {
  // DirBuilder::new().create(path) -> DirBuilder::mkdir, mode 0o777 (umask applies)
  auto path = path_cstr(p);
  if (!path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }
  RTK_TRY_VOID(cvt(::mkdir(path->c_str(), 0777)));
  return Ok();
}

Result<Unit> create_dir_all(const Path& p) {
  // DirBuilder::new().recursive(true).create(path)

  // if path's parent is None, it is "/" path, which should
  // return Ok immediately
  if (p.as_str().empty()) return Ok();
  if (!p.parent()) return Ok();

  std::vector<Path> ancestors = p.ancestors();
  size_t uncreated_dirs = 0;

  for (const Path& ancestor : ancestors) {
    // for relative paths like "foo/bar", the parent of
    // "foo" will be "" which there's no need to invoke
    // a mkdir syscall on
    if (ancestor.as_str().empty() || !ancestor.parent()) break;

    auto res = create_dir(ancestor);
    if (res.is_ok()) break;
    const IoError* io = res.error().io();
    IoErrorKind kind = io ? io->kind : IoErrorKind::Other;
    if (kind == IoErrorKind::NotFound) {
      uncreated_dirs += 1;
    } else if (kind == IoErrorKind::AlreadyExists && ancestor.is_dir()) {
      // we check if the err is AlreadyExists for two reasons
      //   - in case the path exists as a *file*
      //   - and to avoid calls to .is_dir() in case of other errs
      //     (i.e. PermissionDenied)
      break;
    } else {
      return Err(std::move(res).error());
    }
  }

  // collect only the uncreated directories w/o letting the vec resize
  std::vector<Path> uncreated_dirs_vec(
      ancestors.begin(), ancestors.begin() + static_cast<std::ptrdiff_t>(uncreated_dirs));

  for (auto it = uncreated_dirs_vec.rbegin(); it != uncreated_dirs_vec.rend(); ++it) {
    auto res = create_dir(*it);
    if (res.is_err()) {
      const IoError* io = res.error().io();
      IoErrorKind kind = io ? io->kind : IoErrorKind::Other;
      if (kind != IoErrorKind::AlreadyExists || !it->is_dir()) return Err(std::move(res).error());
    }
  }

  return Ok();
}

Result<Unit> remove_file(const Path& p) {
  // sys::fs::unlink
  auto path = path_cstr(p);
  if (!path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }
  RTK_TRY_VOID(cvt(::unlink(path->c_str())));
  return Ok();
}

Result<Unit> remove_dir(const Path& p) {
  // sys::fs::rmdir
  auto path = path_cstr(p);
  if (!path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }
  RTK_TRY_VOID(cvt(::rmdir(path->c_str())));
  return Ok();
}

namespace {

bool is_enoent(const Error& e) {
  const IoError* io = e.io();
  return io && io->raw_os_error == ENOENT;
}

// `openat_nofollow_dironly`
Result<int> openat_nofollow_dironly(int parent_fd, const char* p) {
  int fd = RTK_TRY(cvt_r([&] {
    return ::openat(parent_fd, p, O_CLOEXEC | O_RDONLY | O_NOFOLLOW | O_DIRECTORY);
  }));
  return static_cast<int>(fd);
}

// `remove_dir_all_recursive`
Result<Unit> remove_dir_all_recursive(std::optional<int> parent_fd, const char* path) {
  // try opening as directory
  auto fd = openat_nofollow_dironly(parent_fd.value_or(AT_FDCWD), path);
  if (fd.is_err()) {
    const IoError* io = fd.error().io();
    int err = io ? io->raw_os_error : 0;
    if (err == ENOTDIR || err == ELOOP) {
      // not a directory - don't traverse further
      // (for symlinks, older Linux kernels may return ELOOP instead of ENOTDIR)
      if (!parent_fd) {
        // ...unless this was supposed to be the deletion root directory
        return Err(std::move(fd).error());
      }
      // unlink...
      RTK_TRY_VOID(cvt(::unlinkat(*parent_fd, path, 0)));
      return Ok();
    }
    return Err(std::move(fd).error());
  }

  // open the directory passing ownership of the fd
  DIR* dirp = ::fdopendir(fd.value());
  if (!dirp) {
    int err = errno;
    ::close(fd.value());
    return Err(Error::from_errno(err));
  }
  int dir_fd = ::dirfd(dirp);

  std::optional<Error> failure;
  while (!failure) {
    // we had to clear errno beforehand to check for an error now.
    errno = 0;
    struct dirent64* entry = ::readdir64(dirp);
    if (!entry) {
      int err = errno;
      if (err != 0) failure = Error::from_errno(err);
      break;
    }
    std::string child_name(entry->d_name);
    // Rust iterates a ReadDir here, and its `next()` skips these two.
    if (child_name == "." || child_name == "..") continue;

    // `is_dir(&child)`: d_type says whether to recurse when the filesystem
    // fills it in.
    std::optional<bool> is_dir;
    switch (entry->d_type) {
      case DT_UNKNOWN: is_dir = std::nullopt; break;
      case DT_DIR: is_dir = true; break;
      default: is_dir = false; break;
    }

    // we need an inner try block, because if one of these
    // directories has already been deleted, then we need to
    // continue the loop, not return ok.
    Result<Unit> result = Ok();
    if (is_dir == true) {
      result = remove_dir_all_recursive(dir_fd, child_name.c_str());
    } else if (is_dir == false) {
      auto r = cvt(::unlinkat(dir_fd, child_name.c_str(), 0));
      if (r.is_err()) result = Err(std::move(r).error());
    } else {
      // POSIX specifies that calling unlink()/unlinkat(..., 0) on a directory can succeed
      // if the process has the appropriate privileges. This however can causing orphaned
      // directories requiring an fsck e.g. on Solaris and Illumos. So we try recursing
      // into it first instead of trying to unlink() it.
      result = remove_dir_all_recursive(dir_fd, child_name.c_str());
    }
    if (result.is_err() && !is_enoent(result.error())) {
      failure = std::move(result).error();
      break;
    }
  }
  ::closedir(dirp);  // also closes dir_fd
  if (failure) return Err(std::move(*failure));

  // unlink the directory after removing its contents
  auto r = cvt(::unlinkat(parent_fd.value_or(AT_FDCWD), path, AT_REMOVEDIR));
  if (r.is_err() && !is_enoent(r.error())) return Err(std::move(r).error());
  return Ok();
}

}  // namespace

Result<Unit> remove_dir_all(const Path& p) {
  auto path = path_cstr(p);
  if (!path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }
  // We cannot just call remove_dir_all_recursive() here because that would not delete a passed
  // symlink. No need to worry about races, because remove_dir_all_recursive() does not recurse
  // into symlinks.
  Metadata attr = RTK_TRY(lstat_path(path->c_str()));
  if (attr.is_symlink()) return remove_file(p);
  return remove_dir_all_recursive(std::nullopt, path->c_str());
}

Result<Unit> rename(const Path& from, const Path& to) {
  auto old_path = path_cstr(from);
  auto new_path = path_cstr(to);
  if (!old_path || !new_path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }
  // sys::fs::rename
  RTK_TRY_VOID(cvt(::rename(old_path->c_str(), new_path->c_str())));
  return Ok();
}

namespace {

// `open_to_and_set_permissions` (sys/fs/unix.rs)
struct Writer {
  File file;
  Metadata metadata;
};

Result<Writer> open_to_and_set_permissions(const Path& to, const Metadata& reader_metadata) {
  // let perm = reader_metadata.permissions();
  uint32_t perm = reader_metadata.mode;
  // let writer = OpenOptions::new()
  //     // create the file with the correct mode right away
  //     .mode(perm.mode())
  //     .write(true)
  //     .create(true)
  //     .truncate(true)
  //     .open(to)?;
  OpenOptions opts;
  opts.write = true;
  opts.create = true;
  opts.truncate = true;
  opts.mode = perm;
  File writer = RTK_TRY(opts.open(to));
  Metadata writer_metadata = RTK_TRY(writer.metadata());
  // if writer_metadata.is_file() {
  //     // Set the correct file permissions, in case the file already existed.
  //     // Don't set the permissions on already existing non-files like
  //     // pipes/FIFOs or device nodes.
  //     writer.set_permissions(perm)?;
  // }
  if (writer_metadata.is_file()) {
    RTK_TRY_VOID(cvt_r([&] { return ::fchmod(writer.fd(), static_cast<mode_t>(perm)); }));
  }
  return Writer{std::move(writer), writer_metadata};
}

}  // namespace

Result<uint64_t> copy(const Path& from, const Path& to) {
  // fn open_from(from: &Path) -> io::Result<(File, Metadata)> {
  //     let reader = File::open(from)?;
  //     let metadata = reader.metadata()?;
  //     if !metadata.is_file() {
  //         return Err(NOT_FILE_ERROR);
  //     }
  //     Ok((reader, metadata))
  // }
  File reader = RTK_TRY(open(from));
  Metadata reader_metadata = RTK_TRY(reader.metadata());
  if (!reader_metadata.is_file()) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput,
        "the source path is neither a regular file nor a symlink to a regular file")));
  }

  Writer writer = RTK_TRY(open_to_and_set_permissions(to, reader_metadata));

  // io::copy
  uint64_t bytes_copied = 0;
  char buf[16384];
  while (true) {
    ssize_t n = ::read(reader.fd(), buf, sizeof buf);
    if (n == -1) {
      if (errno == EINTR) continue;
      return Err(Error::from_errno(errno));
    }
    if (n == 0) break;
    RTK_TRY_VOID(writer.file.write_all(std::string_view(buf, static_cast<size_t>(n))));
    bytes_copied += static_cast<uint64_t>(n);
  }
  return bytes_copied;
}

Result<Metadata> metadata(const Path& p) {
  auto path = path_cstr(p);
  if (!path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }
  return stat_path(path->c_str());
}

Result<Metadata> symlink_metadata(const Path& p) {
  auto path = path_cstr(p);
  if (!path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }
  return lstat_path(path->c_str());
}

Result<Path> canonicalize(const Path& p) {
  // sys::fs::canonicalize: realpath(path, null), freed on the way out.
  auto path = path_cstr(p);
  if (!path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }
  char* r = ::realpath(path->c_str(), nullptr);
  if (!r) return Err(Error::from_errno(errno));
  Path out{std::string(r)};
  ::free(r);
  return out;
}

Result<Path> read_link(const Path& p) {
  // sys::fs::readlink: grow the buffer until readlink fills less than all of it.
  auto path = path_cstr(p);
  if (!path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }

  std::string buf;
  size_t capacity = 256;
  buf.resize(capacity);
  while (true) {
    ssize_t buf_read = RTK_TRY(cvt(::readlink(path->c_str(), buf.data(), capacity)));
    size_t filled = static_cast<size_t>(buf_read);
    if (filled != capacity) {
      buf.resize(filled);
      return Path(buf);
    }
    // Trigger the internal buffer resizing logic: ask for more space.
    capacity *= 2;
    buf.resize(capacity);
  }
}

Result<std::vector<DirEntry>> read_dir(const Path& p) {
  // sys::fs::readdir: opendir, then readdir64 skipping "." and "..".
  auto path = path_cstr(p);
  if (!path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }
  DIR* dirp = ::opendir(path->c_str());
  if (!dirp) return Err(Error::from_errno(errno));

  std::vector<DirEntry> entries;
  while (true) {
    errno = 0;
    struct dirent64* entry = ::readdir64(dirp);
    if (!entry) {
      int err = errno;
      if (err != 0) {
        ::closedir(dirp);
        return Err(Error::from_errno(err));
      }
      break;  // end of directory
    }
    std::string file_name(entry->d_name);
    if (file_name == "." || file_name == "..") continue;

    // DirEntry::file_type: d_type when the filesystem fills it in, otherwise
    // the entry's own metadata (never following a symlink).
    std::optional<FileKind> kind;
    switch (entry->d_type) {
      case DT_CHR: kind = FileKind::CharDevice; break;
      case DT_FIFO: kind = FileKind::Fifo; break;
      case DT_LNK: kind = FileKind::Symlink; break;
      case DT_REG: kind = FileKind::File; break;
      case DT_SOCK: kind = FileKind::Socket; break;
      case DT_DIR: kind = FileKind::Dir; break;
      case DT_BLK: kind = FileKind::BlockDevice; break;
      default: kind = std::nullopt; break;
    }
    if (!kind) {
      auto m = lstat_path(p.join(file_name).as_str().c_str());
      if (m.is_err()) {
        ::closedir(dirp);
        return Err(std::move(m).error());
      }
      kind = m.value().kind;
    }

    // `entry.path()` is dir.join(file_name); DirEntry keeps both.
    std::string name = file_name;
    entries.push_back(DirEntry{p.join(file_name), std::move(name), *kind});
  }
  ::closedir(dirp);
  return entries;
}

Result<Unit> set_permissions(const Path& p, uint32_t mode) {
  // sys::fs::set_perm: cvt_r(|| chmod(p, perm.mode))
  auto path = path_cstr(p);
  if (!path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }
  RTK_TRY_VOID(cvt_r([&] { return ::chmod(path->c_str(), static_cast<mode_t>(mode)); }));
  return Ok();
}

Result<Unit> symlink(const Path& original, const Path& link) {
  // std::os::unix::fs::symlink -> sys::fs::symlink
  auto original_path = path_cstr(original);
  auto link_path = path_cstr(link);
  if (!original_path || !link_path) {
    return Err(Error::from_io(IoError::new_(
        IoErrorKind::InvalidInput, "file name contained an unexpected NUL byte")));
  }
  RTK_TRY_VOID(cvt(::symlink(original_path->c_str(), link_path->c_str())));
  return Ok();
}

// ---- open / create ---------------------------------------------------------

Result<File> open(const Path& p) {
  // File::open: OpenOptions::new().read(true).open(path)
  OpenOptions opts;
  opts.read = true;
  return opts.open(p);
}

Result<File> create(const Path& p) {
  // File::create: OpenOptions::new().write(true).create(true).truncate(true).open(path)
  OpenOptions opts;
  opts.write = true;
  opts.create = true;
  opts.truncate = true;
  return opts.open(p);
}

}  // namespace rtk::fs
