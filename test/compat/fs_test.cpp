// Tests for compat/fs.hpp. fs has no test module of its own in rtk (it stands
// in for std::fs), so these check std's documented behaviour. Every error
// string and errno below was printed by a Rust program run against the same
// temporary directory: the Display strings, ErrorKind values and raw_os_error
// numbers are Rust's, e.g. "No such file or directory (os error 2)".

#include "compat/fs.hpp"

#include <gtest/gtest.h>

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

using rtk::Error;
using rtk::IoErrorKind;
using rtk::Path;

/// A fresh temporary directory, removed (with its contents) on destruction.
class TempDir {
 public:
  TempDir() {
    char tmpl[] = "/tmp/rtk-fs-test-XXXXXX";
    const char* made = ::mkdtemp(tmpl);
    if (!made) rtk::panic("mkdtemp failed");
    path_ = made;
  }
  ~TempDir() { (void)rtk::fs::remove_dir_all(Path(path_)); }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  const std::string& str() const { return path_; }
  Path operator/(const char* name) const { return Path(path_ + "/" + name); }
  Path operator/(const Path& p) const { return Path(path_ + "/" + p.as_str()); }

 private:
  std::string path_;
};

/// `e.kind()`: the io kind of the error, as Rust's io::Error::kind.
IoErrorKind kind_of(const Error& e) {
  const rtk::IoError* io = e.io();
  return io ? io->kind : IoErrorKind::Other;
}

/// `e.raw_os_error()`
int raw_os_of(const Error& e) {
  const rtk::IoError* io = e.io();
  return io ? io->raw_os_error : 0;
}

bool running_as_root() { return ::geteuid() == 0; }

/// `a.join(b)` spelled the way Rust's Path joins: `dir / "name"`.
Path operator/(const Path& a, const char* b) { return a.join(b); }

}  // namespace

TEST(Fs, ReadAndWrite) {
  TempDir dir;

  EXPECT_TRUE(rtk::fs::write(dir / "f.txt", "hello").is_ok());
  ASSERT_EQ(rtk::fs::read_to_string(dir / "f.txt").value(), "hello");
  ASSERT_EQ(rtk::fs::read(dir / "f.txt").value(), "hello");

  // write truncates: "hello" has 5 bytes, "hi" leaves 2
  EXPECT_TRUE(rtk::fs::write(dir / "f.txt", "hi").is_ok());
  ASSERT_EQ(rtk::fs::read_to_string(dir / "f.txt").value(), "hi");

  EXPECT_TRUE(rtk::fs::write(dir / "empty", "").is_ok());
  ASSERT_EQ(rtk::fs::read_to_string(dir / "empty").value(), "");

  // Non-UTF-8: read_to_string is InvalidData with Rust's message, read is not.
  EXPECT_TRUE(rtk::fs::write(dir / "bad.bin", std::string("a\xff\x62", 3)).is_ok());
  auto bad = rtk::fs::read_to_string(dir / "bad.bin");
  ASSERT_TRUE(bad.is_err());
  EXPECT_EQ(bad.error().to_string(), "stream did not contain valid UTF-8");
  EXPECT_EQ(kind_of(bad.error()), IoErrorKind::InvalidData);
  EXPECT_EQ(raw_os_of(bad.error()), 0);
  ASSERT_TRUE(rtk::fs::read(dir / "bad.bin").is_ok());
  EXPECT_EQ(rtk::fs::read(dir / "bad.bin").value(), std::string("a\xff\x62", 3));

  // Valid multi-byte UTF-8 is fine.
  constexpr std::string_view utf8 = "caf\xc3\xa9 中 あ 🙂";
  ASSERT_TRUE(rtk::fs::write(dir / "utf8", utf8).is_ok());
  auto text = rtk::fs::read_to_string(dir / "utf8");
  ASSERT_TRUE(text.is_ok());
  EXPECT_EQ(text.value(), utf8);
}

TEST(Fs, NotFoundErrors) {
  TempDir dir;
  Path missing = dir / "nope";

  auto cases = std::vector<std::pair<Error, const char*>>{
      {rtk::fs::read_to_string(missing).error(), "read_to_string"},
      {rtk::fs::read(missing).error(), "read"},
      {rtk::fs::metadata(missing).error(), "metadata"},
      {rtk::fs::symlink_metadata(missing).error(), "symlink_metadata"},
      {rtk::fs::canonicalize(missing).error(), "canonicalize"},
      {rtk::fs::read_link(missing).error(), "read_link"},
      {rtk::fs::remove_file(missing).error(), "remove_file"},
      {rtk::fs::remove_dir(missing).error(), "remove_dir"},
      {rtk::fs::remove_dir_all(missing).error(), "remove_dir_all"},
      {rtk::fs::read_dir(missing).error(), "read_dir"},
      {rtk::fs::rename(missing, dir / "nope2").error(), "rename"},
      {rtk::fs::copy(missing, dir / "nope2").error(), "copy"},
      {rtk::fs::open(missing).error(), "open"},
      {rtk::fs::set_permissions(missing, 0644).error(), "set_permissions"},
  };
  for (const auto& [e, name] : cases) {
    EXPECT_EQ(e.to_string(), "No such file or directory (os error 2)") << name;
    EXPECT_EQ(kind_of(e), IoErrorKind::NotFound) << name;
    EXPECT_EQ(raw_os_of(e), ENOENT) << name;
  }
}

TEST(Fs, OpenOptionsErrors) {
  TempDir dir;

  // Rust rejects these before touching the filesystem.
  auto none = rtk::fs::OpenOptions{}.open(dir / "oo");
  ASSERT_TRUE(none.is_err());
  EXPECT_EQ(none.error().to_string(), "must specify at least one of read, write, or append access");
  EXPECT_EQ(kind_of(none.error()), IoErrorKind::InvalidInput);
  EXPECT_EQ(raw_os_of(none.error()), 0);

  rtk::fs::OpenOptions create_only;
  create_only.create = true;
  auto c = create_only.open(dir / "oo");
  ASSERT_TRUE(c.is_err());
  EXPECT_EQ(c.error().to_string(), "creating or truncating a file requires write or append access");

  rtk::fs::OpenOptions truncate_only;
  truncate_only.truncate = true;
  auto t = truncate_only.open(dir / "oo");
  ASSERT_TRUE(t.is_err());
  EXPECT_EQ(t.error().to_string(), "creating or truncating a file requires write or append access");

  rtk::fs::OpenOptions read_truncate;
  read_truncate.read = true;
  read_truncate.truncate = true;
  auto rt = read_truncate.open(dir / "oo");
  ASSERT_TRUE(rt.is_err());
  EXPECT_EQ(rt.error().to_string(), "creating or truncating a file requires write or append access");

  // create_new on an existing file: AlreadyExists / EEXIST
  EXPECT_TRUE(rtk::fs::write(dir / "exists", "x").is_ok());
  rtk::fs::OpenOptions create_new;
  create_new.write = true;
  create_new.create_new = true;
  auto cn = create_new.open(dir / "exists");
  ASSERT_TRUE(cn.is_err());
  EXPECT_EQ(cn.error().to_string(), "File exists (os error 17)");
  EXPECT_EQ(kind_of(cn.error()), IoErrorKind::AlreadyExists);
  EXPECT_EQ(raw_os_of(cn.error()), EEXIST);

  // append without create on a missing file: NotFound
  rtk::fs::OpenOptions append;
  append.append = true;
  auto a = append.open(dir / "appended");
  ASSERT_TRUE(a.is_err());
  EXPECT_EQ(kind_of(a.error()), IoErrorKind::NotFound);
}

TEST(Fs, AppendAndReadToEnd) {
  TempDir dir;

  rtk::fs::OpenOptions append;
  append.append = true;
  append.create = true;
  {
    rtk::fs::File f = append.open(dir / "log").value();
    EXPECT_TRUE(f.write_all("ab").is_ok());
  }
  // appending again keeps the earlier bytes
  {
    rtk::fs::File f = append.open(dir / "log").value();
    EXPECT_TRUE(f.write_all("cd").is_ok());
  }
  ASSERT_EQ(rtk::fs::read_to_string(dir / "log").value(), "abcd");

  rtk::fs::File f = rtk::fs::open(dir / "log").value();
  ASSERT_EQ(f.read_to_end().value(), "abcd");
  // read_to_end from an already drained descriptor is empty
  ASSERT_EQ(f.read_to_end().value(), "");

  EXPECT_TRUE(rtk::fs::create(dir / "created").is_ok());
  EXPECT_TRUE(rtk::fs::create(dir / "created").is_ok());  // create truncates, does not fail
  ASSERT_EQ(rtk::fs::read_to_string(dir / "created").value(), "");
}

TEST(Fs, CreateDirAndCreateDirAll) {
  TempDir dir;

  EXPECT_TRUE(rtk::fs::create_dir(dir / "d").is_ok());

  // existing directory: AlreadyExists / EEXIST
  auto dup = rtk::fs::create_dir(dir / "d");
  ASSERT_TRUE(dup.is_err());
  EXPECT_EQ(dup.error().to_string(), "File exists (os error 17)");
  EXPECT_EQ(kind_of(dup.error()), IoErrorKind::AlreadyExists);
  EXPECT_EQ(raw_os_of(dup.error()), EEXIST);

  // existing file
  EXPECT_TRUE(rtk::fs::write(dir / "f", "x").is_ok());
  auto over_file = rtk::fs::create_dir(dir / "f");
  ASSERT_TRUE(over_file.is_err());
  EXPECT_EQ(kind_of(over_file.error()), IoErrorKind::AlreadyExists);

  // missing parent: NotFound
  auto deep = rtk::fs::create_dir(dir / "no/such/dir");
  ASSERT_TRUE(deep.is_err());
  EXPECT_EQ(deep.error().to_string(), "No such file or directory (os error 2)");
  EXPECT_EQ(kind_of(deep.error()), IoErrorKind::NotFound);

  // create_dir_all makes every level and is Ok when they already exist
  EXPECT_TRUE(rtk::fs::create_dir_all(dir / "a/b/c").is_ok());
  EXPECT_TRUE(rtk::fs::create_dir_all(dir / "a/b/c").is_ok());
  EXPECT_TRUE(Path(dir.str() + "/a/b/c").is_dir());

  // ...but a file in the way is AlreadyExists (Rust's DirBuilder)
  auto over = rtk::fs::create_dir_all(dir / "f");
  ASSERT_TRUE(over.is_err());
  EXPECT_EQ(over.error().to_string(), "File exists (os error 17)");
  EXPECT_EQ(kind_of(over.error()), IoErrorKind::AlreadyExists);

  auto through = rtk::fs::create_dir_all(dir / "f/sub");
  ASSERT_TRUE(through.is_err());
  EXPECT_EQ(kind_of(through.error()), IoErrorKind::NotADirectory);
}

TEST(Fs, Remove) {
  TempDir dir;

  EXPECT_TRUE(rtk::fs::write(dir / "f", "x").is_ok());
  EXPECT_TRUE(rtk::fs::remove_file(dir / "f").is_ok());
  EXPECT_FALSE((dir / "f").exists());

  // remove_dir on a file: NotADirectory
  EXPECT_TRUE(rtk::fs::write(dir / "f2", "x").is_ok());
  auto rdf = rtk::fs::remove_dir(dir / "f2");
  ASSERT_TRUE(rdf.is_err());
  EXPECT_EQ(rdf.error().to_string(), "Not a directory (os error 20)");
  EXPECT_EQ(kind_of(rdf.error()), IoErrorKind::NotADirectory);

  // remove_file on a directory: IsADirectory
  EXPECT_TRUE(rtk::fs::create_dir(dir / "d").is_ok());
  auto rfd = rtk::fs::remove_file(dir / "d");
  ASSERT_TRUE(rfd.is_err());
  EXPECT_EQ(rfd.error().to_string(), "Is a directory (os error 21)");
  EXPECT_EQ(kind_of(rfd.error()), IoErrorKind::IsADirectory);

  // remove_dir on a non-empty directory: DirectoryNotEmpty
  EXPECT_TRUE(rtk::fs::write(dir / "d" / "inner", "x").is_ok());
  auto nonempty = rtk::fs::remove_dir(dir / "d");
  ASSERT_TRUE(nonempty.is_err());
  EXPECT_EQ(nonempty.error().to_string(), "Directory not empty (os error 39)");
  EXPECT_EQ(kind_of(nonempty.error()), IoErrorKind::DirectoryNotEmpty);

  // remove_dir_all takes the tree with it
  EXPECT_TRUE(rtk::fs::create_dir_all(dir / "d" / "sub" / "deeper").is_ok());
  EXPECT_TRUE(rtk::fs::write(dir / "d" / "sub" / "deeper" / "f", "x").is_ok());
  EXPECT_TRUE(rtk::fs::remove_dir_all(dir / "d").is_ok());
  EXPECT_FALSE((dir / "d").exists());
}

TEST(Fs, RenameAndCopy) {
  TempDir dir;

  EXPECT_TRUE(rtk::fs::write(dir / "r1", "hello").is_ok());
  EXPECT_TRUE(rtk::fs::write(dir / "r2", "old").is_ok());
  // rename replaces the destination
  EXPECT_TRUE(rtk::fs::rename(dir / "r1", dir / "r2").is_ok());
  EXPECT_FALSE((dir / "r1").exists());
  ASSERT_EQ(rtk::fs::read_to_string(dir / "r2").value(), "hello");

  // renaming a directory works
  EXPECT_TRUE(rtk::fs::create_dir(dir / "adir").is_ok());
  EXPECT_TRUE(rtk::fs::rename(dir / "adir", dir / "adir2").is_ok());
  EXPECT_TRUE((dir / "adir2").is_dir());

  // copy returns the byte count and preserves the source's permissions
  EXPECT_TRUE(rtk::fs::write(dir / "src", "abc").is_ok());
  EXPECT_TRUE(rtk::fs::set_permissions(dir / "src", 0741).is_ok());
  auto copied = rtk::fs::copy(dir / "src", dir / "dst");
  ASSERT_TRUE(copied.is_ok());
  EXPECT_EQ(copied.value(), 3u);
  ASSERT_EQ(rtk::fs::read_to_string(dir / "dst").value(), "abc");
  auto dst_md = rtk::fs::metadata(dir / "dst");
  ASSERT_TRUE(dst_md.is_ok());
  EXPECT_EQ(dst_md.value().mode & 07777, 0741u);

  // copying over an existing file fixes its mode too
  EXPECT_TRUE(rtk::fs::set_permissions(dir / "dst", 0600).is_ok());
  EXPECT_EQ(rtk::fs::copy(dir / "src", dir / "dst").value(), 3u);
  EXPECT_EQ(rtk::fs::metadata(dir / "dst").value().mode & 07777, 0741u);

  // a directory source is InvalidInput with Rust's NOT_FILE_ERROR
  auto bad = rtk::fs::copy(dir / "adir2", dir / "dst2");
  ASSERT_TRUE(bad.is_err());
  EXPECT_EQ(bad.error().to_string(),
            "the source path is neither a regular file nor a symlink to a regular file");
  EXPECT_EQ(kind_of(bad.error()), IoErrorKind::InvalidInput);
  EXPECT_EQ(raw_os_of(bad.error()), 0);
}

TEST(Fs, Permissions) {
  TempDir dir;

  EXPECT_TRUE(rtk::fs::write(dir / "p", "x").is_ok());
  // write() creates with 0666 & ~umask, i.e. 0644 under the usual 022 umask.
  mode_t mask = ::umask(022);
  ::umask(mask);
  uint32_t expected = 0666 & ~static_cast<uint32_t>(mask);
  EXPECT_EQ(rtk::fs::metadata(dir / "p").value().mode & 07777, expected);

  EXPECT_TRUE(rtk::fs::set_permissions(dir / "p", 0640).is_ok());
  EXPECT_EQ(rtk::fs::metadata(dir / "p").value().mode & 07777, 0640u);

  EXPECT_TRUE(rtk::fs::set_permissions(dir / "p", 0777).is_ok());
  EXPECT_EQ(rtk::fs::metadata(dir / "p").value().mode & 07777, 0777u);

  auto by_fd = rtk::fs::open(dir / "p");
  ASSERT_TRUE(by_fd.is_ok());
  auto md = by_fd.value().metadata();
  ASSERT_TRUE(md.is_ok());
  EXPECT_EQ(md.value().mode & 07777, 0777u);
  EXPECT_TRUE(md.value().is_file());
  EXPECT_EQ(md.value().len, 1u);
  EXPECT_FALSE(md.value().is_dir());
  EXPECT_FALSE(md.value().is_symlink());
}

TEST(Fs, MetadataAndFileKinds) {
  TempDir dir;

  EXPECT_TRUE(rtk::fs::write(dir / "f", "12345").is_ok());
  EXPECT_TRUE(rtk::fs::create_dir(dir / "d").is_ok());

  auto f = rtk::fs::metadata(dir / "f");
  ASSERT_TRUE(f.is_ok());
  EXPECT_TRUE(f.value().is_file());
  EXPECT_FALSE(f.value().is_dir());
  EXPECT_EQ(f.value().len, 5u);

  auto d = rtk::fs::metadata(dir / "d");
  ASSERT_TRUE(d.is_ok());
  EXPECT_TRUE(d.value().is_dir());
  EXPECT_FALSE(d.value().is_file());

  // modified is a real timestamp (not the epoch)
  EXPECT_GT(f.value().modified.unix_nanos(), 0);

  // Path's own queries follow symlinks, except is_symlink.
  EXPECT_TRUE((dir / "f").exists());
  EXPECT_TRUE((dir / "f").is_file());
  EXPECT_FALSE((dir / "f").is_dir());
  EXPECT_FALSE((dir / "f").is_symlink());
  EXPECT_TRUE((dir / "d").is_dir());
  EXPECT_FALSE((dir / "missing").exists());
  EXPECT_FALSE((dir / "missing").is_file());
}

TEST(Fs, Symlinks) {
  TempDir dir;

  EXPECT_TRUE(rtk::fs::write(dir / "target", "hello").is_ok());
  EXPECT_TRUE(rtk::fs::symlink(dir / "target", dir / "link").is_ok());

  // symlink again: AlreadyExists / EEXIST
  auto again = rtk::fs::symlink(dir / "target", dir / "link");
  ASSERT_TRUE(again.is_err());
  EXPECT_EQ(again.error().to_string(), "File exists (os error 17)");
  EXPECT_EQ(kind_of(again.error()), IoErrorKind::AlreadyExists);

  // read_link returns the stored target, not the resolved one
  auto link = rtk::fs::read_link(dir / "link");
  ASSERT_TRUE(link.is_ok());
  EXPECT_EQ(link.value().as_str(), (dir / "target").as_str());

  // read_link on a non-link: InvalidInput / EINVAL
  auto notlink = rtk::fs::read_link(dir / "target");
  ASSERT_TRUE(notlink.is_err());
  EXPECT_EQ(notlink.error().to_string(), "Invalid argument (os error 22)");
  EXPECT_EQ(kind_of(notlink.error()), IoErrorKind::InvalidInput);
  EXPECT_EQ(raw_os_of(notlink.error()), EINVAL);

  // metadata follows; symlink_metadata does not
  EXPECT_TRUE(rtk::fs::metadata(dir / "link").value().is_file());
  EXPECT_FALSE(rtk::fs::metadata(dir / "link").value().is_symlink());
  auto lmd = rtk::fs::symlink_metadata(dir / "link");
  ASSERT_TRUE(lmd.is_ok());
  EXPECT_TRUE(lmd.value().is_symlink());
  EXPECT_FALSE(lmd.value().is_file());
  EXPECT_EQ(lmd.value().len, (dir / "target").as_str().size());

  // Path::is_symlink is the lstat view
  EXPECT_TRUE((dir / "link").is_symlink());
  EXPECT_TRUE((dir / "link").is_file());

  // a dangling link: exists() is false, is_symlink() true, canonicalize fails
  EXPECT_TRUE(rtk::fs::symlink(dir / "does-not-exist", dir / "dangling").is_ok());
  EXPECT_FALSE((dir / "dangling").exists());
  EXPECT_TRUE((dir / "dangling").is_symlink());
  auto canon_dangling = rtk::fs::canonicalize(dir / "dangling");
  ASSERT_TRUE(canon_dangling.is_err());
  EXPECT_EQ(kind_of(canon_dangling.error()), IoErrorKind::NotFound);

  // remove_dir_all on a symlink removes the link, not its target
  EXPECT_TRUE(rtk::fs::remove_dir_all(dir / "link").is_ok());
  EXPECT_FALSE((dir / "link").is_symlink());
  EXPECT_TRUE((dir / "target").is_file());
}

// read_link grows its buffer past the initial 256 bytes; a target longer than
// that must come back whole (checked against Rust on the same tree).
TEST(Fs, ReadLinkLongTarget) {
  TempDir dir;
  // A target longer than 256 bytes built from components (no component may
  // exceed NAME_MAX), so read_link has to grow its buffer at least once.
  std::string target = dir.str();
  for (int i = 0; i < 4; ++i) {
    target += "/" + std::string(60, static_cast<char>('a' + i));
    EXPECT_TRUE(rtk::fs::create_dir(target).is_ok());
  }
  ASSERT_GT(target.size(), 256u);
  EXPECT_TRUE(rtk::fs::write(Path(target + "/leaf"), "x").is_ok());
  target += "/leaf";

  EXPECT_TRUE(rtk::fs::symlink(Path(target), dir / "lnk").is_ok());
  auto got = rtk::fs::read_link(dir / "lnk");
  ASSERT_TRUE(got.is_ok());
  EXPECT_EQ(got.value().as_str(), target);
  EXPECT_GT(got.value().as_str().size(), 256u);
}

TEST(Fs, Canonicalize) {
  TempDir dir;
  EXPECT_TRUE(rtk::fs::create_dir_all(dir / "d1" / "d2").is_ok());
  EXPECT_TRUE(rtk::fs::write(dir / "d1" / "f", "x").is_ok());

  // "." and ".." are resolved
  auto p = rtk::fs::canonicalize(Path(dir.str() + "/d1/../d1"));
  ASSERT_TRUE(p.is_ok());
  EXPECT_EQ(p.value().as_str(), dir.str() + "/d1");

  auto q = rtk::fs::canonicalize(Path(dir.str() + "/d1/./d2/.."));
  ASSERT_TRUE(q.is_ok());
  EXPECT_EQ(q.value().as_str(), dir.str() + "/d1");

  // a symlink resolves to its target
  EXPECT_TRUE(rtk::fs::symlink(dir / "d1" / "f", dir / "lnk").is_ok());
  auto r = rtk::fs::canonicalize(dir / "lnk");
  ASSERT_TRUE(r.is_ok());
  EXPECT_EQ(r.value().as_str(), dir.str() + "/d1/f");

  // the result is absolute
  EXPECT_TRUE(rtk::fs::canonicalize(dir / "d1").value().is_absolute());
}

TEST(Fs, ReadDir) {
  TempDir dir;

  EXPECT_TRUE(rtk::fs::write(dir / "f1", "x").is_ok());
  EXPECT_TRUE(rtk::fs::create_dir(dir / "d1").is_ok());
  EXPECT_TRUE(rtk::fs::symlink(dir / "f1", dir / "l1").is_ok());

  auto entries = rtk::fs::read_dir(dir.str());
  ASSERT_TRUE(entries.is_ok());
  // "." and ".." are skipped; the order is the OS's
  ASSERT_EQ(entries.value().size(), 3u);

  std::vector<std::string> names;
  for (const auto& e : entries.value()) {
    names.push_back(e.file_name);
    EXPECT_EQ(e.path.as_str(), dir.str() + "/" + e.file_name);
  }
  std::sort(names.begin(), names.end());
  EXPECT_EQ(names, (std::vector<std::string>{"d1", "f1", "l1"}));
  // entries carry the lstat view, sorted-independent
  for (const auto& e : entries.value()) {
    if (e.file_name == "d1") {
      EXPECT_EQ(e.kind, rtk::fs::FileKind::Dir);
    }
    if (e.file_name == "f1") {
      EXPECT_EQ(e.kind, rtk::fs::FileKind::File);
    }
    if (e.file_name == "l1") {
      EXPECT_EQ(e.kind, rtk::fs::FileKind::Symlink);
    }
  }

  // read_dir on a file: NotADirectory
  auto on_file = rtk::fs::read_dir(dir / "f1");
  ASSERT_TRUE(on_file.is_err());
  EXPECT_EQ(on_file.error().to_string(), "Not a directory (os error 20)");
  EXPECT_EQ(kind_of(on_file.error()), IoErrorKind::NotADirectory);

  // an empty directory yields no entries
  EXPECT_TRUE(rtk::fs::create_dir(dir / "empty").is_ok());
  auto empty = rtk::fs::read_dir(dir / "empty");
  ASSERT_TRUE(empty.is_ok());
  EXPECT_TRUE(empty.value().empty());
}

TEST(Fs, PermissionDenied) {
  if (running_as_root()) GTEST_SKIP() << "running as root: permissions are not enforced";

  TempDir dir;
  EXPECT_TRUE(rtk::fs::create_dir(dir / "locked").is_ok());
  EXPECT_TRUE(rtk::fs::write(dir / "locked" / "f", "x").is_ok());
  EXPECT_TRUE(rtk::fs::set_permissions(dir / "locked", 0).is_ok());

  auto open_it = rtk::fs::open(dir / "locked" / "f");
  ASSERT_TRUE(open_it.is_err());
  EXPECT_EQ(open_it.error().to_string(), "Permission denied (os error 13)");
  EXPECT_EQ(kind_of(open_it.error()), IoErrorKind::PermissionDenied);
  EXPECT_EQ(raw_os_of(open_it.error()), EACCES);

  auto list = rtk::fs::read_dir(dir / "locked");
  ASSERT_TRUE(list.is_err());
  EXPECT_EQ(kind_of(list.error()), IoErrorKind::PermissionDenied);

  auto make = rtk::fs::create_dir(dir / "locked" / "sub");
  ASSERT_TRUE(make.is_err());
  EXPECT_EQ(kind_of(make.error()), IoErrorKind::PermissionDenied);

  // restore so the TempDir destructor can clean up
  EXPECT_TRUE(rtk::fs::set_permissions(dir / "locked", 0755).is_ok());
  EXPECT_TRUE(rtk::fs::remove_dir_all(dir / "locked").is_ok());
}

// Rust's std::fs on a directory: read_to_string/read fail with EISDIR (the
// kernel rejects reads on a directory fd), write fails, but open succeeds and
// metadata works. Expected values printed by a Rust program on the same paths.
TEST(Fs, DirectoryAsFile) {
  TempDir dir;
  EXPECT_TRUE(rtk::fs::create_dir(dir / "d").is_ok());

  auto rts = rtk::fs::read_to_string(dir / "d");
  ASSERT_TRUE(rts.is_err());
  EXPECT_EQ(rts.error().to_string(), "Is a directory (os error 21)");
  EXPECT_EQ(kind_of(rts.error()), IoErrorKind::IsADirectory);
  EXPECT_EQ(raw_os_of(rts.error()), EISDIR);

  auto rd = rtk::fs::read(dir / "d");
  ASSERT_TRUE(rd.is_err());
  EXPECT_EQ(rd.error().to_string(), "Is a directory (os error 21)");

  auto wr = rtk::fs::write(dir / "d", "x");
  ASSERT_TRUE(wr.is_err());
  EXPECT_EQ(wr.error().to_string(), "Is a directory (os error 21)");

  auto cr = rtk::fs::create(dir / "d");
  ASSERT_TRUE(cr.is_err());
  EXPECT_EQ(cr.error().to_string(), "Is a directory (os error 21)");

  // open() itself succeeds on a directory; only reading it fails.
  auto op = rtk::fs::open(dir / "d");
  ASSERT_TRUE(op.is_ok());
  auto md = op.value().metadata();
  ASSERT_TRUE(md.is_ok());
  EXPECT_TRUE(md.value().is_dir());
  EXPECT_TRUE(op.value().read_to_end().is_err());
}

// remove_dir_all on a symlink removes the link and leaves its target alone.
TEST(Fs, RemoveDirAllOnSymlink) {
  TempDir dir;
  EXPECT_TRUE(rtk::fs::create_dir_all(dir / "t").is_ok());
  EXPECT_TRUE(rtk::fs::write(dir / "t" / "f", "x").is_ok());
  EXPECT_TRUE(rtk::fs::symlink(dir / "t", dir / "lnk").is_ok());

  EXPECT_TRUE(rtk::fs::remove_dir_all(dir / "lnk").is_ok());
  EXPECT_FALSE((dir / "lnk").is_symlink());
  EXPECT_TRUE((dir / "t").is_dir());
  EXPECT_TRUE((dir / "t" / "f").is_file());
}

// Every descriptor is opened with O_CLOEXEC, as Rust's File always does.
TEST(Fs, DescriptorsAreCloseOnExec) {
  TempDir dir;
  EXPECT_TRUE(rtk::fs::write(dir / "f", "x").is_ok());

  rtk::fs::File f = rtk::fs::open(dir / "f").value();
  ASSERT_GE(f.fd(), 0);
  EXPECT_EQ(::fcntl(f.fd(), F_GETFD) & FD_CLOEXEC, FD_CLOEXEC);

  rtk::fs::File c = rtk::fs::create(dir / "g").value();
  EXPECT_EQ(::fcntl(c.fd(), F_GETFD) & FD_CLOEXEC, FD_CLOEXEC);

  // append also goes through OpenOptions
  rtk::fs::OpenOptions append;
  append.append = true;
  append.create = true;
  rtk::fs::File a = append.open(dir / "h").value();
  EXPECT_EQ(::fcntl(a.fd(), F_GETFD) & FD_CLOEXEC, FD_CLOEXEC);
}

// A File closes its descriptor exactly once (moving transfers it).
TEST(Fs, FileMoveAndClose) {
  TempDir dir;
  EXPECT_TRUE(rtk::fs::write(dir / "f", "x").is_ok());

  rtk::fs::File f = rtk::fs::open(dir / "f").value();
  int fd = f.fd();
  rtk::fs::File moved(std::move(f));
  EXPECT_EQ(moved.fd(), fd);
  EXPECT_EQ(f.fd(), -1);
  EXPECT_EQ(::fcntl(fd, F_GETFD) != -1, true);

  rtk::fs::File assigned;
  assigned = std::move(moved);
  EXPECT_EQ(assigned.fd(), fd);
  EXPECT_EQ(moved.fd(), -1);

  assigned = rtk::fs::File{};  // closes fd
  EXPECT_EQ(::fcntl(fd, F_GETFD), -1);
  EXPECT_EQ(errno, EBADF);
}

// Edge paths: empty (Rust's open("") is NotFound, but create_dir_all("") is
// Ok), a name longer than NAME_MAX, and a root that cannot be written to.
// Expected values printed by a Rust program on the same paths.
TEST(Fs, EdgePaths) {
  auto empty = Path("");
  EXPECT_EQ(rtk::fs::metadata(empty).error().to_string(), "No such file or directory (os error 2)");
  EXPECT_EQ(rtk::fs::read_to_string(empty).error().to_string(),
            "No such file or directory (os error 2)");
  EXPECT_EQ(rtk::fs::create_dir(empty).error().to_string(), "No such file or directory (os error 2)");
  EXPECT_EQ(rtk::fs::remove_file(empty).error().to_string(), "No such file or directory (os error 2)");
  EXPECT_EQ(rtk::fs::read_dir(empty).error().to_string(), "No such file or directory (os error 2)");
  EXPECT_EQ(rtk::fs::canonicalize(empty).error().to_string(),
            "No such file or directory (os error 2)");
  EXPECT_EQ(rtk::fs::read_link(empty).error().to_string(), "No such file or directory (os error 2)");
  // DirBuilder::create_dir_all("") is Ok: there is nothing to mkdir.
  EXPECT_TRUE(rtk::fs::create_dir_all(empty).is_ok());
  // ...but remove_dir_all("") stats first, and stat("") is ENOENT.
  EXPECT_EQ(rtk::fs::remove_dir_all(empty).error().to_string(),
            "No such file or directory (os error 2)");

  // Longer than NAME_MAX (255).
  Path too_long(std::string(300, 'x'));
  auto e = rtk::fs::metadata(too_long);
  ASSERT_TRUE(e.is_err());
  EXPECT_EQ(e.error().to_string(), "File name too long (os error 36)");
  EXPECT_EQ(kind_of(e.error()), IoErrorKind::Other);  // no IoErrorKind::InvalidFilename
  EXPECT_EQ(raw_os_of(e.error()), ENAMETOOLONG);

  // create_dir_all below a directory that cannot be created: PermissionDenied
  if (!running_as_root()) {
    auto r = rtk::fs::create_dir_all(Path("/rtk-nonexistent-root-x/q"));
    ASSERT_TRUE(r.is_err());
    EXPECT_EQ(r.error().to_string(), "Permission denied (os error 13)");
    EXPECT_EQ(kind_of(r.error()), IoErrorKind::PermissionDenied);
  }
}

TEST(Fs, NullByteInPath) {
  TempDir dir;
  // Rust: "file name contained an unexpected NUL byte", InvalidInput, no errno.
  Path nul{std::string("a\x00b", 3)};
  std::vector<Error> errors;
  errors.push_back(rtk::fs::metadata(nul).error());
  errors.push_back(rtk::fs::open(nul).error());
  errors.push_back(rtk::fs::read_to_string(nul).error());
  errors.push_back(rtk::fs::create_dir(nul).error());
  errors.push_back(rtk::fs::remove_file(nul).error());
  errors.push_back(rtk::fs::read_dir(nul).error());
  errors.push_back(rtk::fs::canonicalize(nul).error());
  for (const Error& e : errors) {
    EXPECT_EQ(e.to_string(), "file name contained an unexpected NUL byte");
    EXPECT_EQ(kind_of(e), IoErrorKind::InvalidInput);
    EXPECT_EQ(raw_os_of(e), 0);
  }
}
