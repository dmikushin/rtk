// Ported from the `#[cfg(test)] mod tests` of src/cmds/js/prisma_cmd.rs.
#include "cmds/js/prisma_cmd.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <string>

namespace {

using rtk::cmds::js::prisma_cmd::detail::extract_number;
using rtk::cmds::js::prisma_cmd::detail::filter_migrate_dev;
using rtk::cmds::js::prisma_cmd::detail::filter_migrate_status;
using rtk::cmds::js::prisma_cmd::detail::filter_prisma_generate;

}  // namespace

TEST(prisma_cmd, test_filter_generate) {
  const std::string output = R"(
Prisma schema loaded from prisma/schema.prisma

✔ Generated Prisma Client (v5.7.0) to ./node_modules/@prisma/client in 234ms

Start by importing your Prisma Client:

import { PrismaClient } from '@prisma/client'

42 models, 18 enums, 890 types generated
)";
  const std::string result = filter_prisma_generate(output);
  EXPECT_TRUE(result.find("Prisma Client generated") != std::string::npos);
  // Parser may not extract exact counts from this format, just check it doesn't crash
  EXPECT_FALSE(result.find("Prisma schema loaded") != std::string::npos);
  EXPECT_FALSE(result.find("Start by importing") != std::string::npos);
}

TEST(prisma_cmd, test_filter_migrate_status_reads_a_timestamp_at_end_of_line) {
  // The migration id ran to the end of the line, so there was no whitespace to find and
  // the hardcoded fallback of 20 sliced past it -- a panic, which aborts in release and
  // takes the user's whole command output with it.
  const std::string output = "Migration could not be applied at 2024-01-01T12:00:00";
  const std::string result = filter_migrate_status(output);
  EXPECT_TRUE(result.find("2024-01-01T12:00:00") != std::string::npos) << result;

  // A multibyte character after the id must not split mid-char either.
  const std::string output2 = "1 migration applied 20240101_café";
  const std::string result2 = filter_migrate_status(output2);
  EXPECT_TRUE(result2.find("20240101_café") != std::string::npos) << result2;
}

TEST(prisma_cmd, test_filter_migrate_dev) {
  const std::string output = R"(
Applying migration 20260128_add_sessions

CREATE TABLE "Session" (
  "id" TEXT NOT NULL,
  "userId" TEXT NOT NULL,
  FOREIGN KEY ("userId") REFERENCES "User"("id")
);

CREATE INDEX "session_status_idx" ON "Session"("status");

✓ Migration applied
)";
  const std::string result = filter_migrate_dev(output);
  EXPECT_TRUE(result.find("20260128_add_sessions") != std::string::npos);
  EXPECT_TRUE(result.find("+ 1 table") != std::string::npos);
  EXPECT_TRUE(result.find("Applied") != std::string::npos);
}

TEST(prisma_cmd, test_extract_number) {
  EXPECT_EQ(extract_number("42 models generated"), std::optional<size_t>(42));
  EXPECT_EQ(extract_number("no numbers here"), std::nullopt);
}
