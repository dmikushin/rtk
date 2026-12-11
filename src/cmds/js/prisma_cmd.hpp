//! Filters Prisma CLI output by stripping ASCII art and verbose decoration.
//
// `PrismaCommand` and `MigrateSubcommand` carry data, so each is a
// `std::variant` of structs named after its variants, wrapped in a class so the
// variant names stay usable unqualified (`PrismaCommand::Generate{}`) as they
// are in Rust.
#pragma once

#include "compat/process.hpp"
#include "compat/result.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::cmds::js::prisma_cmd {

/// `MigrateSubcommand::Dev { name }`, `Status`, `Deploy`.
class MigrateSubcommand {
 public:
  struct Dev {
    std::optional<std::string> name;
  };
  struct Status {};
  struct Deploy {};

  using Value = std::variant<Dev, Status, Deploy>;

  MigrateSubcommand(Dev v) : value(std::move(v)) {}         // NOLINT: MigrateSubcommand::Dev
  MigrateSubcommand(Status v) : value(std::move(v)) {}      // NOLINT: MigrateSubcommand::Status
  MigrateSubcommand(Deploy v) : value(std::move(v)) {}      // NOLINT: MigrateSubcommand::Deploy

  Value value;
};

/// `PrismaCommand::Generate`, `Migrate { subcommand }`, `DbPush`.
class PrismaCommand {
 public:
  struct Generate {};
  struct Migrate {
    MigrateSubcommand subcommand;
  };
  struct DbPush {};

  using Value = std::variant<Generate, Migrate, DbPush>;

  PrismaCommand(Generate v) : value(std::move(v)) {}  // NOLINT: PrismaCommand::Generate
  PrismaCommand(Migrate v) : value(std::move(v)) {}   // NOLINT: PrismaCommand::Migrate
  PrismaCommand(DbPush v) : value(std::move(v)) {}    // NOLINT: PrismaCommand::DbPush

  Value value;
};

rtk::Result<int32_t> run(PrismaCommand cmd, const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// Filter prisma generate output - strip ASCII art, extract counts
std::string filter_prisma_generate(std::string_view output);

// test-visible: private in Rust
/// Filter migrate dev output - extract migration changes
std::string filter_migrate_dev(std::string_view output);

// test-visible: private in Rust
/// Filter migrate status output
std::string filter_migrate_status(std::string_view output);

// `filter_migrate_deploy`, `filter_db_push`, `extract_table_name` and
// `extract_index_name` are private in Rust and reached by nothing outside the
// module, so they stay in the `.cpp`'s anonymous namespace.

// test-visible: private in Rust
/// Extract first number from a line
std::optional<size_t> extract_number(std::string_view line);

}  // namespace detail

}  // namespace rtk::cmds::js::prisma_cmd
