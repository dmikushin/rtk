// Tests for compat/path.hpp. Path stands in for std::path, which has no test
// module of its own in rtk, so these cover std's documented behaviour for the
// methods rtk uses. Every expected value below was printed by a Rust program
// (rustc 1.96.0, the same std this is translated from) run over the same
// inputs, and the UTF-8 cases were cross-checked against Rust's
// String::from_utf8_lossy.

#include "compat/path.hpp"
#include "compat/result.hpp"  // rtk::Panic

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

namespace {

using rtk::Path;

std::string s(const Path& p) { return p.to_string_lossy(); }

}  // namespace

// `components()`: repeated slashes and interior "." dropped, leading "." kept
// as CurDir, root as "/", ".." kept.
TEST(Path, Components) {
  EXPECT_EQ(Path("").components(), (std::vector<std::string>{}));
  EXPECT_EQ(Path("/").components(), (std::vector<std::string>{"/"}));
  EXPECT_EQ(Path("a").components(), (std::vector<std::string>{"a"}));
  EXPECT_EQ(Path("a/").components(), (std::vector<std::string>{"a"}));
  EXPECT_EQ(Path("/a/b/").components(), (std::vector<std::string>{"/", "a", "b"}));
  EXPECT_EQ(Path("a/./b").components(), (std::vector<std::string>{"a", "b"}));
  EXPECT_EQ(Path("a/../b").components(), (std::vector<std::string>{"a", "..", "b"}));
  EXPECT_EQ(Path("./a").components(), (std::vector<std::string>{".", "a"}));
  EXPECT_EQ(Path("..").components(), (std::vector<std::string>{".."}));
  EXPECT_EQ(Path("a.b.c").components(), (std::vector<std::string>{"a.b.c"}));
  EXPECT_EQ(Path(".hidden").components(), (std::vector<std::string>{".hidden"}));
  EXPECT_EQ(Path("dir/.hidden.txt").components(), (std::vector<std::string>{"dir", ".hidden.txt"}));
  EXPECT_EQ(Path("/a//b").components(), (std::vector<std::string>{"/", "a", "b"}));
  EXPECT_EQ(Path(".").components(), (std::vector<std::string>{"."}));
  EXPECT_EQ(Path("./").components(), (std::vector<std::string>{"."}));
  EXPECT_EQ(Path("a//b").components(), (std::vector<std::string>{"a", "b"}));
  EXPECT_EQ(Path("a/..").components(), (std::vector<std::string>{"a", ".."}));
  EXPECT_EQ(Path("a/.").components(), (std::vector<std::string>{"a"}));
  EXPECT_EQ(Path(".//a").components(), (std::vector<std::string>{".", "a"}));
  EXPECT_EQ(Path("//a").components(), (std::vector<std::string>{"/", "a"}));
  EXPECT_EQ(Path("/a/./b/").components(), (std::vector<std::string>{"/", "a", "b"}));
}

// parent: "a" -> Some(""), "/" -> None, "" -> None, "a/b/" -> Some("a")
TEST(Path, Parent) {
  EXPECT_EQ(Path("").parent(), std::nullopt);
  EXPECT_EQ(Path("/").parent(), std::nullopt);
  ASSERT_TRUE(Path("a").parent().has_value());
  EXPECT_EQ(s(*Path("a").parent()), "");
  ASSERT_TRUE(Path("a/").parent().has_value());
  EXPECT_EQ(s(*Path("a/").parent()), "");
  ASSERT_TRUE(Path("/a/b/").parent().has_value());
  EXPECT_EQ(s(*Path("/a/b/").parent()), "/a");
  ASSERT_TRUE(Path("a/./b").parent().has_value());
  EXPECT_EQ(s(*Path("a/./b").parent()), "a");
  ASSERT_TRUE(Path("a/../b").parent().has_value());
  EXPECT_EQ(s(*Path("a/../b").parent()), "a/..");
  ASSERT_TRUE(Path("./a").parent().has_value());
  EXPECT_EQ(s(*Path("./a").parent()), ".");
  ASSERT_TRUE(Path("..").parent().has_value());
  EXPECT_EQ(s(*Path("..").parent()), "");
  ASSERT_TRUE(Path("/a//b").parent().has_value());
  EXPECT_EQ(s(*Path("/a//b").parent()), "/a");
  ASSERT_TRUE(Path(".").parent().has_value());
  EXPECT_EQ(s(*Path(".").parent()), "");
  ASSERT_TRUE(Path("a/..").parent().has_value());
  EXPECT_EQ(s(*Path("a/..").parent()), "a");
  ASSERT_TRUE(Path(".//a").parent().has_value());
  EXPECT_EQ(s(*Path(".//a").parent()), ".");
  ASSERT_TRUE(Path("//a").parent().has_value());
  EXPECT_EQ(s(*Path("//a").parent()), "/");
}

// file_name: None for paths ending in "..", "a/b/" -> "b", "/" -> None.
TEST(Path, FileName) {
  EXPECT_EQ(Path("").file_name(), std::nullopt);
  EXPECT_EQ(Path("/").file_name(), std::nullopt);
  EXPECT_EQ(Path("a").file_name(), "a");
  EXPECT_EQ(Path("a/").file_name(), "a");
  EXPECT_EQ(Path("/a/b/").file_name(), "b");
  EXPECT_EQ(Path("a/./b").file_name(), "b");
  EXPECT_EQ(Path("a/../b").file_name(), "b");
  EXPECT_EQ(Path("a/..").file_name(), std::nullopt);
  EXPECT_EQ(Path("..").file_name(), std::nullopt);
  EXPECT_EQ(Path(".").file_name(), std::nullopt);
  EXPECT_EQ(Path(".hidden").file_name(), ".hidden");
  EXPECT_EQ(Path("dir/.hidden.txt").file_name(), ".hidden.txt");
  EXPECT_EQ(Path("a//b").file_name(), "b");
  EXPECT_EQ(Path("//a").file_name(), "a");
  EXPECT_EQ(Path("/a/./b/").file_name(), "b");
}

// file_stem / extension: ".bashrc" has stem ".bashrc" and no extension,
// "a.tar.gz" -> stem "a.tar", ext "gz".
TEST(Path, FileStemAndExtension) {
  EXPECT_EQ(Path("a.b.c").file_stem(), "a.b");
  EXPECT_EQ(Path("a.b.c").extension(), "c");

  EXPECT_EQ(Path(".hidden").file_stem(), ".hidden");
  EXPECT_EQ(Path(".hidden").extension(), std::nullopt);

  EXPECT_EQ(Path("dir/.hidden.txt").file_stem(), ".hidden");
  EXPECT_EQ(Path("dir/.hidden.txt").extension(), "txt");

  EXPECT_EQ(Path("foo.tar.gz").file_stem(), "foo.tar");
  EXPECT_EQ(Path("foo.tar.gz").extension(), "gz");

  // "a." has an empty extension
  EXPECT_EQ(Path("a.").file_stem(), "a");
  EXPECT_EQ(Path("a.").extension(), "");

  EXPECT_EQ(Path(".a.b").file_stem(), ".a");
  EXPECT_EQ(Path(".a.b").extension(), "b");

  EXPECT_EQ(Path("a").file_stem(), "a");
  EXPECT_EQ(Path("a").extension(), std::nullopt);

  EXPECT_EQ(Path("").file_stem(), std::nullopt);
  EXPECT_EQ(Path("").extension(), std::nullopt);
  EXPECT_EQ(Path("/").file_stem(), std::nullopt);
  EXPECT_EQ(Path("/").extension(), std::nullopt);
  EXPECT_EQ(Path("..").file_stem(), std::nullopt);
  EXPECT_EQ(Path("..").extension(), std::nullopt);
  EXPECT_EQ(Path("a/..").file_stem(), std::nullopt);
  EXPECT_EQ(Path("a/..").extension(), std::nullopt);
}

TEST(Path, WithExtension) {
  EXPECT_EQ(s(Path("").with_extension("txt")), "");
  EXPECT_EQ(s(Path("/").with_extension("txt")), "/");
  EXPECT_EQ(s(Path("a").with_extension("txt")), "a.txt");
  EXPECT_EQ(s(Path("a").with_extension("")), "a");
  EXPECT_EQ(s(Path("a/").with_extension("txt")), "a.txt");
  EXPECT_EQ(s(Path("/a/b/").with_extension("txt")), "/a/b.txt");
  EXPECT_EQ(s(Path("a/./b").with_extension("txt")), "a/./b.txt");
  EXPECT_EQ(s(Path("a/../b").with_extension("txt")), "a/../b.txt");
  EXPECT_EQ(s(Path("..").with_extension("txt")), "..");
  EXPECT_EQ(s(Path(".").with_extension("txt")), ".");
  EXPECT_EQ(s(Path("./").with_extension("txt")), "./");
  EXPECT_EQ(s(Path("a.b.c").with_extension("txt")), "a.b.txt");
  EXPECT_EQ(s(Path("a.b.c").with_extension("")), "a.b");
  EXPECT_EQ(s(Path(".hidden").with_extension("txt")), ".hidden.txt");
  EXPECT_EQ(s(Path("dir/.hidden.txt").with_extension("txt")), "dir/.hidden.txt");
  EXPECT_EQ(s(Path("dir/.hidden.txt").with_extension("")), "dir/.hidden");
  EXPECT_EQ(s(Path("a//b").with_extension("txt")), "a//b.txt");
  EXPECT_EQ(s(Path("//a").with_extension("txt")), "//a.txt");
  EXPECT_EQ(s(Path("/a/./b/").with_extension("txt")), "/a/./b.txt");
  EXPECT_EQ(s(Path("a.").with_extension("txt")), "a.txt");
  EXPECT_EQ(s(Path(".a.b").with_extension("txt")), ".a.txt");

  // std's documented multi-extension cases
  EXPECT_EQ(s(Path("foo.tar.gz").with_extension("xz")), "foo.tar.xz");
  EXPECT_EQ(s(Path("foo").with_extension("rs")), "foo.rs");
}

TEST(Path, WithFileName) {
  EXPECT_EQ(s(Path("").with_file_name("x")), "x");
  EXPECT_EQ(s(Path("/").with_file_name("x")), "/x");
  EXPECT_EQ(s(Path("a").with_file_name("x")), "x");
  EXPECT_EQ(s(Path("a/").with_file_name("x")), "x");
  EXPECT_EQ(s(Path("/a/b/").with_file_name("x")), "/a/x");
  EXPECT_EQ(s(Path("a/./b").with_file_name("x")), "a/x");
  EXPECT_EQ(s(Path("a/../b").with_file_name("x")), "a/../x");
  EXPECT_EQ(s(Path("../b").with_file_name("x")), "../x");
  EXPECT_EQ(s(Path("./a").with_file_name("x")), "./x");
  EXPECT_EQ(s(Path("..").with_file_name("x")), "../x");
  EXPECT_EQ(s(Path(".").with_file_name("x")), "./x");
  EXPECT_EQ(s(Path("a/..").with_file_name("x")), "a/../x");
  EXPECT_EQ(s(Path(".//a").with_file_name("x")), "./x");
  EXPECT_EQ(s(Path("//a").with_file_name("x")), "/x");
  EXPECT_EQ(s(Path("/a/./b/").with_file_name("x")), "/a/x");
  EXPECT_EQ(s(Path("dir/.hidden.txt").with_file_name("x")), "dir/x");

  // std's documented case: the new name may contain separators
  EXPECT_EQ(s(Path("/").with_file_name("../b/c.txt")), "/../b/c.txt");
}

// push: absolute argument replaces; joining "" adds a trailing "/".
TEST(Path, PushAndJoin) {
  Path b{"/tmp"};
  b.push("file.bk");
  EXPECT_EQ(s(b), "/tmp/file.bk");

  b = Path{"/tmp"};
  b.push("/etc");
  EXPECT_EQ(s(b), "/etc");

  b = Path{""};
  b.push("");
  EXPECT_EQ(s(b), "");

  b = Path{""};
  b.push("a/b");
  EXPECT_EQ(s(b), "a/b");

  b = Path{"a/"};
  b.push("b");
  EXPECT_EQ(s(b), "a/b");

  b = Path{"/"};
  b.push("");
  EXPECT_EQ(s(b), "/");

  b = Path{"a"};
  b.push("");
  EXPECT_EQ(s(b), "a/");

  b = Path{"."};
  b.push("x");
  EXPECT_EQ(s(b), "./x");

  b = Path{"a/b"};
  b.push("../c");
  EXPECT_EQ(s(b), "a/b/../c");

  // join == clone + push
  EXPECT_EQ(s(Path("a").join("b")), "a/b");
  EXPECT_EQ(s(Path("a").join("")), "a/");
  EXPECT_EQ(s(Path("").join("b")), "b");
  EXPECT_EQ(s(Path("").join("")), "");
  EXPECT_EQ(s(Path("a").join("/abs")), "/abs");
  EXPECT_EQ(s(Path("a/b").join("/")), "/");
  EXPECT_EQ(s(Path("/a/b/").join("b")), "/a/b/b");
  EXPECT_EQ(s(Path("a/./b").join("b")), "a/./b/b");
  EXPECT_EQ(s(Path("a/..").join("b")), "a/../b");
}

TEST(Path, Pop) {
  Path p{"/spirited/away.rs"};
  ASSERT_TRUE(p.pop());
  EXPECT_EQ(s(p), "/spirited");
  ASSERT_TRUE(p.pop());
  EXPECT_EQ(s(p), "/");

  struct Case {
    const char* start;
    bool popped;
    const char* result;
  };
  const Case cases[] = {
      {"", false, ""},     {"/", false, "/"},       {"a", true, ""},
      {"a/", true, ""},    {"/a/b/", true, "/a"},   {"a/./b", true, "a"},
      {"a/../b", true, "a/.."}, {"./a", true, "."}, {"..", true, ""},
      {"a/..", true, "a"}, {".//a", true, "."},     {"//a", true, "/"},
      {"/a/./b/", true, "/a"},
  };
  for (const Case& c : cases) {
    Path q{c.start};
    EXPECT_EQ(q.pop(), c.popped) << c.start;
    EXPECT_EQ(s(q), c.result) << c.start;
  }
}

TEST(Path, Ancestors) {
  struct Case {
    const char* start;
    std::vector<std::string> expected;
  };
  const Case cases[] = {
      {"", {""}},
      {"/", {"/"}},
      {"a", {"a", ""}},
      {"/a/b/", {"/a/b/", "/a", "/"}},
      {"a/../b", {"a/../b", "a/..", "a", ""}},
      {"./a", {"./a", ".", ""}},
      {"..", {"..", ""}},
      {"a//b", {"a//b", "a", ""}},
      {"//a", {"//a", "/"}},
  };
  for (const Case& c : cases) {
    std::vector<std::string> got;
    for (const Path& a : Path{c.start}.ancestors()) got.push_back(s(a));
    EXPECT_EQ(got, c.expected) << c.start;
  }

  // std's documented "../foo/bar" chain
  std::vector<std::string> got;
  for (const Path& a : Path("../foo/bar").ancestors()) got.push_back(s(a));
  EXPECT_EQ(got, (std::vector<std::string>{"../foo/bar", "../foo", "..", ""}));
}

TEST(Path, StartsWith) {
  struct Case {
    const char* path;
    const char* base;
    bool expected;
  };
  const Case cases[] = {
      {"/etc/passwd", "/etc", true},
      {"/etc/passwd", "/etc/", true},
      {"/etc/passwd", "/etc/passwd/", true},
      {"/etc/passwd", "/etc/passwd///", true},
      {"/etc/passwd", "/e", false},
      {"/etc/passwd", "/etc/passwd.txt", false},
      {"/etc/foo.rs", "/etc/foo", false},
      {"a/b", "", true},
      {"a/b", ".", false},
      {"./a", "", true},
      {"a//b", "a", true},
      {"a/b", "a//b/", true},
  };
  for (const Case& c : cases) {
    EXPECT_EQ(Path(c.path).starts_with(c.base), c.expected) << c.path << " / " << c.base;
  }
}

TEST(Path, EndsWith) {
  struct Case {
    const char* path;
    const char* child;
    bool expected;
  };
  const Case cases[] = {
      {"/etc/resolv.conf", "resolv.conf", true},
      {"/etc/resolv.conf", "etc/resolv.conf", true},
      {"/etc/resolv.conf", "/etc/resolv.conf", true},
      {"/etc/resolv.conf", "/resolv.conf", false},
      {"/etc/resolv.conf", "conf", false},
      {"a/b", "", true},
      {"a/b", "b/", true},
      {"a/b/", "b", true},
      {"..", "..", true},
      {"a/..", "..", true},
      {"/a/b/", "b", true},
      {"a//b", "b", true},
  };
  for (const Case& c : cases) {
    EXPECT_EQ(Path(c.path).ends_with(c.child), c.expected) << c.path << " / " << c.child;
  }
}

TEST(Path, StripPrefix) {
  struct Case {
    const char* path;
    const char* base;
    bool ok;
    const char* rest;
  };
  const Case cases[] = {
      // std's documented cases
      {"/test/haha/foo.txt", "/", true, "test/haha/foo.txt"},
      {"/test/haha/foo.txt", "/test", true, "haha/foo.txt"},
      {"/test/haha/foo.txt", "/test/", true, "haha/foo.txt"},
      {"/test/haha/foo.txt", "/test/haha/foo.txt", true, ""},
      {"/test/haha/foo.txt", "/test/haha/foo.txt/", true, ""},
      {"/test/haha/foo.txt", "test", false, ""},
      {"/test/haha/foo.txt", "/te", false, ""},
      {"/test/haha/foo.txt", "/haha", false, ""},
      {"a//b/c", "a", true, "b/c"},
      {"a/b/c", "a/b/", true, "c"},
      {"a/b/", "a/b", true, ""},
      {"./a/b", ".", true, "a/b"},
      {"a/b", ".", false, ""},
      {"", "", true, ""},
      {"/", "", true, "/"},
      {"a", "", true, "a"},
      {"a/./b", "", true, "a/./b"},
      {"a//b/c", "", true, "a//b/c"},
  };
  for (const Case& c : cases) {
    auto got = Path(c.path).strip_prefix(c.base);
    EXPECT_EQ(got.has_value(), c.ok) << c.path << " / " << c.base;
    if (got) EXPECT_EQ(s(*got), c.rest) << c.path << " / " << c.base;
  }
}

// operator== is component-wise, so "a/b" == "a//b/".
TEST(Path, Equality) {
  EXPECT_TRUE(Path("a/b") == Path("a//b/"));
  EXPECT_TRUE(Path("a/b") == Path("a/b/"));
  EXPECT_TRUE(Path("a") == Path("a/./"));
  EXPECT_FALSE(Path("./a") == Path("a"));
  EXPECT_FALSE(Path("") == Path("."));
  EXPECT_TRUE(Path("..") == Path("../"));
  EXPECT_TRUE(Path("/a") == Path("/a/"));
  EXPECT_FALSE(Path("a/b") == Path("a/c"));
  EXPECT_TRUE(Path("") == Path(""));
  EXPECT_TRUE(Path(".") == Path("./"));
  EXPECT_TRUE(Path("a/.") == Path("a"));
  EXPECT_TRUE(Path("/a/./b/") == Path("/a/b"));
}

TEST(Path, Ordering) {
  EXPECT_FALSE(Path("a/b") < Path("a//b/"));
  EXPECT_FALSE(Path("a/b") < Path("a/b/"));
  EXPECT_FALSE(Path("a") < Path("a/./"));
  EXPECT_TRUE(Path("./a") < Path("a"));
  EXPECT_TRUE(Path("") < Path("."));
  EXPECT_FALSE(Path("a") < Path("."));
  EXPECT_TRUE(Path(".") < Path("a"));
  EXPECT_FALSE(Path("..") < Path("../"));
  EXPECT_FALSE(Path("/a") < Path("/a/"));
  EXPECT_TRUE(Path("a/b") < Path("a/c"));
  EXPECT_TRUE(Path("/a") < Path("/b"));
  EXPECT_TRUE(Path("a") < Path("a/b"));
  EXPECT_FALSE(Path("a/b") < Path("a"));
  EXPECT_TRUE(Path("a/b") < Path("a/b/c"));

  std::vector<Path> v{Path("b"), Path("a/c"), Path("a"), Path("/"), Path(".")};
  std::sort(v.begin(), v.end());
  EXPECT_EQ(s(v[0]), "/");
  EXPECT_EQ(s(v[1]), ".");
  EXPECT_EQ(s(v[2]), "a");
  EXPECT_EQ(s(v[3]), "a/c");
  EXPECT_EQ(s(v[4]), "b");
}

TEST(Path, IsAbsolute) {
  EXPECT_TRUE(Path("/").is_absolute());
  EXPECT_TRUE(Path("/a/b").is_absolute());
  EXPECT_FALSE(Path("").is_absolute());
  EXPECT_FALSE(Path("a").is_absolute());
  EXPECT_FALSE(Path(".").is_absolute());
  EXPECT_TRUE(Path("/").has_root());
  EXPECT_FALSE(Path("a").has_root());
  EXPECT_TRUE(Path("a").is_relative());
}

// to_string_lossy replaces each invalid sequence with U+FFFD (Rust's
// maximal-subpart rule); to_str is nullopt for it.
TEST(Path, ToStringLossyAndToStr) {
  EXPECT_EQ(Path("a/b").to_string_lossy(), "a/b");
  EXPECT_EQ(Path("a/b").to_str(), "a/b");
  EXPECT_EQ(Path("").to_str(), "");
  EXPECT_EQ(Path("/").to_str(), "/");
  EXPECT_EQ(Path("caf\xc3\xa9").to_string_lossy(), "caf\xc3\xa9");
  EXPECT_EQ(Path("caf\xc3\xa9").to_str(), "caf\xc3\xa9");

  // A lone 0xFF, a truncated 3-byte sequence, a bad lead byte, an overlong
  // encoding, a surrogate and a code point past U+10FFFF.
  EXPECT_EQ(Path("a\xff" "b").to_string_lossy(), "a\uFFFDb");
  EXPECT_EQ(Path("a\xff" "b").to_str(), std::nullopt);
  EXPECT_EQ(Path("a\xe2\x82").to_string_lossy(), "a\uFFFD");
  EXPECT_EQ(Path("a\xe2\x82").to_str(), std::nullopt);
  EXPECT_EQ(Path("\xc3\x28").to_string_lossy(), "\uFFFD(");
  EXPECT_EQ(Path("\xc0\xaf").to_string_lossy(), "\uFFFD\uFFFD");
  EXPECT_EQ(Path("\xed\xa0\x80").to_string_lossy(), "\uFFFD\uFFFD\uFFFD");
  EXPECT_EQ(Path("\xf4\x90\x80\x80").to_string_lossy(), "\uFFFD\uFFFD\uFFFD\uFFFD");

  EXPECT_EQ(Path("valid \xf0\x9f\x92\x96").to_string_lossy(), "valid \xf0\x9f\x92\x96");
  // display() is to_string_lossy()
  EXPECT_EQ(Path("a\xff").display(), "a\uFFFD");
}

TEST(Path, SetExtensionPanicsOnSeparator) {
  // validate_extension runs before anything is changed, so the path survives.
  Path p{"a"};
  EXPECT_THROW(p.set_extension("bad/ext"), rtk::Panic);
  EXPECT_EQ(s(p), "a");
}
