#include "compat/result.hpp"

#include <gtest/gtest.h>

namespace {

rtk::Result<int> parse_positive(int v) {
  if (v < 0) RTK_BAIL("negative: {}", v);
  return v;
}

rtk::Result<int> doubled(int v) {
  int x = RTK_TRY(parse_positive(v).context("parsing"));
  return x * 2;
}

rtk::Result<rtk::Unit> unit_ok() {
  RTK_TRY_VOID(parse_positive(1));
  return rtk::Ok();
}

}  // namespace

TEST(Result, TryPropagatesAndChains) {
  EXPECT_EQ(doubled(3).value(), 6);
  auto r = doubled(-1);
  ASSERT_TRUE(r.is_err());
  EXPECT_EQ(r.error().to_string(), "parsing");
  EXPECT_EQ(r.error().to_string_alternate(), "parsing: negative: -1");
  EXPECT_EQ(r.error().to_string_debug(), "parsing\n\nCaused by:\n    negative: -1");
  EXPECT_TRUE(unit_ok().is_ok());
}

TEST(Result, IoErrorDisplayMatchesRust) {
  auto e = rtk::Error::from_errno(ENOENT);
  EXPECT_EQ(e.to_string(), "No such file or directory (os error 2)");
  ASSERT_NE(e.io(), nullptr);
  EXPECT_EQ(e.io()->kind, rtk::IoErrorKind::NotFound);
}

TEST(Result, UnwrapPanics) {
  EXPECT_THROW((void)doubled(-1).unwrap(), rtk::Panic);
}
