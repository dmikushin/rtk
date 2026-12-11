//! Filters Prisma CLI output by stripping ASCII art and verbose decoration.
#include "cmds/js/prisma_cmd.hpp"

#include "compat/io.hpp"
#include "compat/process.hpp"
#include "compat/str.hpp"
#include "core/guard.hpp"
#include "core/stream.hpp"
#include "core/tracking.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace rtk::cmds::js::prisma_cmd {

namespace {

// The filters Rust declares below the `run_*` helpers are forward-declared
// here because C++ needs them named before the call; their definitions keep
// the Rust file's order.
std::string filter_migrate_deploy(std::string_view output);

std::string filter_db_push(std::string_view output);

std::optional<std::string> extract_table_name(std::string_view line);

std::optional<std::string> extract_index_name(std::string_view line);

// `fn create_prisma_command() -> Command` — private in Rust.
/// Create a Command that will run prisma (tries global first, then npx)
rtk::Command create_prisma_command() {
  if (rtk::core::utils::tool_exists("prisma")) {
    return rtk::core::utils::resolved_command("prisma");
  } else {
    rtk::Command c = rtk::core::utils::resolved_command("npx");
    c.arg("prisma");
    return c;
  }
}

rtk::Result<int32_t> run_generate(const std::vector<std::string>& args, uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::Command cmd = create_prisma_command();
  cmd.arg("generate");

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: prisma generate");
  }

  rtk::core::stream::CaptureResult result = RTK_TRY(rtk::core::stream::exec_capture(cmd).context(
      "Failed to run prisma generate (try: npm install -g prisma)"));

  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

  if (!result.success()) {
    if (!rtk::str::trim(result.stdout).empty()) {
      rtk::io::eprint("{}", result.stdout);
    }
    if (!rtk::str::trim(result.stderr).empty()) {
      rtk::io::eprint("{}", result.stderr);
    }
    timer.track("prisma generate", "rtk prisma generate", raw, raw);
    return result.exit_code;
  }

  const std::string filtered = detail::filter_prisma_generate(raw);
  const std::string_view shown = rtk::core::guard::never_worse(raw, filtered);
  rtk::io::println("{}", shown);
  timer.track("prisma generate", "rtk prisma generate", raw, shown);

  return 0;
}

rtk::Result<int32_t> run_migrate(const MigrateSubcommand& subcommand,
                                 const std::vector<std::string>& args, uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::Command cmd = create_prisma_command();
  cmd.arg("migrate");

  std::string_view cmd_name;
  if (const MigrateSubcommand::Dev* dev = std::get_if<MigrateSubcommand::Dev>(&subcommand.value)) {
    cmd.arg("dev");
    if (dev->name) {
      cmd.arg("--name").arg(*dev->name);
    }
    cmd_name = "prisma migrate dev";
  } else if (std::holds_alternative<MigrateSubcommand::Status>(subcommand.value)) {
    cmd.arg("status");
    cmd_name = "prisma migrate status";
  } else {
    // MigrateSubcommand::Deploy
    cmd.arg("deploy");
    cmd_name = "prisma migrate deploy";
  }

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: {}", cmd_name);
  }

  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run prisma migrate"));

  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

  if (!result.success()) {
    if (!rtk::str::trim(result.stdout).empty()) {
      rtk::io::eprint("{}", result.stdout);
    }
    if (!rtk::str::trim(result.stderr).empty()) {
      rtk::io::eprint("{}", result.stderr);
    }
    timer.track(cmd_name, fmt::format("rtk {}", cmd_name), raw, raw);
    return result.exit_code;
  }

  std::string filtered;
  if (std::holds_alternative<MigrateSubcommand::Dev>(subcommand.value)) {
    filtered = detail::filter_migrate_dev(raw);
  } else if (std::holds_alternative<MigrateSubcommand::Status>(subcommand.value)) {
    filtered = detail::filter_migrate_status(raw);
  } else {
    filtered = filter_migrate_deploy(raw);
  }

  const std::string_view shown = rtk::core::guard::never_worse(raw, filtered);
  rtk::io::println("{}", shown);
  timer.track(cmd_name, fmt::format("rtk {}", cmd_name), raw, shown);

  return 0;
}

rtk::Result<int32_t> run_db_push(const std::vector<std::string>& args, uint8_t verbose) {
  const rtk::core::tracking::TimedExecution timer = rtk::core::tracking::TimedExecution::start();

  rtk::Command cmd = create_prisma_command();
  cmd.arg("db").arg("push");

  for (const std::string& arg : args) {
    cmd.arg(arg);
  }

  if (verbose > 0) {
    rtk::io::eprintln("Running: prisma db push");
  }

  rtk::core::stream::CaptureResult result =
      RTK_TRY(rtk::core::stream::exec_capture(cmd).context("Failed to run prisma db push"));

  const std::string raw = fmt::format("{}\n{}", result.stdout, result.stderr);

  if (!result.success()) {
    if (!rtk::str::trim(result.stdout).empty()) {
      rtk::io::eprint("{}", result.stdout);
    }
    if (!rtk::str::trim(result.stderr).empty()) {
      rtk::io::eprint("{}", result.stderr);
    }
    timer.track("prisma db push", "rtk prisma db push", raw, raw);
    return result.exit_code;
  }

  const std::string filtered = filter_db_push(raw);
  const std::string_view shown = rtk::core::guard::never_worse(raw, filtered);
  rtk::io::println("{}", shown);
  timer.track("prisma db push", "rtk prisma db push", raw, shown);

  return 0;
}

/// Filter migrate deploy output
std::string filter_migrate_deploy(std::string_view output) {
  int32_t deployed = 0;
  std::vector<std::string> errors;

  for (std::string_view line : rtk::str::lines(output)) {
    if (rtk::str::contains(line, "applied") || rtk::str::contains(line, "✓")) {
      deployed += 1;
    }
    if (rtk::str::contains(line, "error") || rtk::str::contains(line, "ERROR")) {
      errors.push_back(std::string(rtk::str::trim(line)));
    }
  }

  std::string result;

  if (errors.empty()) {
    result += fmt::format("{} migration(s) deployed\n", deployed);
  } else {
    result += "[FAIL] Deployment failed:\n";
    for (size_t i = 0; i < errors.size() && i < 5; ++i) {
      result += fmt::format("  {}\n", errors[i]);
    }
  }

  return std::string(rtk::str::trim(result));
}

/// Filter db push output
std::string filter_db_push(std::string_view output) {
  int32_t tables_added = 0;
  int32_t columns_modified = 0;
  int32_t dropped = 0;

  for (std::string_view line : rtk::str::lines(output)) {
    if (rtk::str::contains(line, "CREATE TABLE")) {
      tables_added += 1;
    }
    if (rtk::str::contains(line, "ALTER") || rtk::str::contains(line, "ADD COLUMN")) {
      columns_modified += 1;
    }
    if (rtk::str::contains(line, "DROP")) {
      dropped += 1;
    }
  }

  std::string result;
  result += "Schema pushed to database\n";

  if (tables_added > 0 || columns_modified > 0 || dropped > 0) {
    result += fmt::format("  + {} tables, ~ {} columns, - {} dropped\n", tables_added,
                          columns_modified, dropped);
  }

  return std::string(rtk::str::trim(result));
}

/// Extract table name from SQL
std::optional<std::string> extract_table_name(std::string_view line) {
  if (rtk::str::contains(line, "TABLE")) {
    const std::vector<std::string_view> parts = rtk::str::split_whitespace(line);
    for (size_t i = 0; i < parts.size(); ++i) {
      if (parts[i] == "TABLE" && i + 1 < parts.size()) {
        return std::string(rtk::str::trim_matches_if(parts[i + 1], [](char32_t c) {
          return c == '`' || c == '"' || c == ';';
        }));
      }
    }
  }
  return std::nullopt;
}

/// Extract index name from SQL
std::optional<std::string> extract_index_name(std::string_view line) {
  if (rtk::str::contains(line, "INDEX")) {
    const std::vector<std::string_view> parts = rtk::str::split_whitespace(line);
    for (size_t i = 0; i < parts.size(); ++i) {
      if (parts[i] == "INDEX" && i + 1 < parts.size()) {
        return std::string(rtk::str::trim_matches_if(parts[i + 1], [](char32_t c) {
          return c == '`' || c == '"' || c == ';';
        }));
      }
    }
  }
  return std::nullopt;
}

}  // namespace

rtk::Result<int32_t> run(PrismaCommand cmd, const std::vector<std::string>& args,
                         uint8_t verbose) {
  if (std::holds_alternative<PrismaCommand::Generate>(cmd.value)) {
    return run_generate(args, verbose);
  } else if (const PrismaCommand::Migrate* migrate =
                 std::get_if<PrismaCommand::Migrate>(&cmd.value)) {
    return run_migrate(migrate->subcommand, args, verbose);
  } else {
    // PrismaCommand::DbPush
    return run_db_push(args, verbose);
  }
}

namespace detail {

std::string filter_prisma_generate(std::string_view output) {
  int32_t models = 0;
  int32_t enums = 0;
  int32_t types = 0;
  std::string output_path;

  for (std::string_view line : rtk::str::lines(output)) {
    // Skip ASCII art and box drawing
    if (rtk::str::contains(line, "█") || rtk::str::contains(line, "▀") ||
        rtk::str::contains(line, "▄") || rtk::str::contains(line, "┌") ||
        rtk::str::contains(line, "└") || rtk::str::contains(line, "│")) {
      continue;
    }

    // Extract counts
    if (rtk::str::contains(line, "model") && rtk::str::contains(line, "generated")) {
      if (const std::optional<size_t> num = extract_number(line)) {
        models = static_cast<int32_t>(*num);
      }
    }
    if (rtk::str::contains(line, "enum")) {
      if (const std::optional<size_t> num = extract_number(line)) {
        enums = static_cast<int32_t>(*num);
      }
    }
    if (rtk::str::contains(line, "type")) {
      if (const std::optional<size_t> num = extract_number(line)) {
        types = static_cast<int32_t>(*num);
      }
    }

    // Extract output path
    if (rtk::str::contains(line, "node_modules") && rtk::str::contains(line, "@prisma")) {
      output_path = std::string(rtk::str::trim(line));
    }
  }

  std::string result;
  result += "Prisma Client generated\n";

  if (models > 0 || enums > 0 || types > 0) {
    result += fmt::format("  • {} models, {} enums, {} types\n", models, enums, types);
  }

  if (!output_path.empty()) {
    result += "  • Output: node_modules/@prisma/client\n";
  }

  return std::string(rtk::str::trim(result));
}

std::string filter_migrate_dev(std::string_view output) {
  std::string migration_name;
  int32_t tables_added = 0;
  int32_t tables_modified = 0;
  std::vector<std::string> relations;
  std::vector<std::string> indexes;
  bool applied = false;

  for (std::string_view line : rtk::str::lines(output)) {
    // Extract migration name
    if (rtk::str::contains(line, "migration") && rtk::str::contains(line, "_")) {
      if (const std::optional<size_t> pos = rtk::str::find(line, "202")) {
        const std::string_view tail = rtk::str::slice(line, *pos);
        const std::optional<size_t> found =
            rtk::str::find_if(tail, [](char32_t c) { return rtk::str::is_whitespace(c); });
        const size_t end = found.value_or(line.size() - *pos);
        migration_name = std::string(rtk::str::slice(line, *pos, *pos + end));
      }
    }

    // Count changes
    if (rtk::str::contains(line, "CREATE TABLE")) {
      tables_added += 1;
    }
    if (rtk::str::contains(line, "ALTER TABLE")) {
      tables_modified += 1;
    }
    if (rtk::str::contains(line, "FOREIGN KEY") || rtk::str::contains(line, "REFERENCES")) {
      if (const std::optional<std::string> table = extract_table_name(line)) {
        relations.push_back(*table);
      }
    }
    if (rtk::str::contains(line, "CREATE INDEX") ||
        rtk::str::contains(line, "CREATE UNIQUE INDEX")) {
      if (const std::optional<std::string> idx = extract_index_name(line)) {
        indexes.push_back(*idx);
      }
    }

    if (rtk::str::contains(line, "applied") || rtk::str::contains(line, "✓")) {
      applied = true;
    }
  }

  std::string result;

  if (!migration_name.empty()) {
    result += fmt::format("Migration: {}\n", migration_name);
  }

  result += "Changes:\n";
  if (tables_added > 0) {
    result += fmt::format("  + {} table(s)\n", tables_added);
  }
  if (tables_modified > 0) {
    result += fmt::format("  ~ {} table(s) modified\n", tables_modified);
  }
  if (!relations.empty()) {
    result += fmt::format("  + {} relation(s)\n", relations.size());
  }
  if (!indexes.empty()) {
    result += fmt::format("  ~ {} index(es)\n", indexes.size());
  }

  result.push_back('\n');
  if (applied) {
    result += "Applied | Pending: 0\n";
  }

  return std::string(rtk::str::trim(result));
}

std::string filter_migrate_status(std::string_view output) {
  int32_t applied_count = 0;
  int32_t pending_count = 0;
  std::string latest_migration;

  for (std::string_view line : rtk::str::lines(output)) {
    if (rtk::str::contains(line, "applied")) {
      applied_count += 1;
      if (latest_migration.empty() && rtk::str::contains(line, "202")) {
        if (const std::optional<size_t> pos = rtk::str::find(line, "202")) {
          const std::string_view tail = rtk::str::slice(line, *pos);
          const std::optional<size_t> found =
              rtk::str::find_if(tail, [](char32_t c) { return rtk::str::is_whitespace(c); });
          const size_t end = found.value_or(line.size() - *pos);
          latest_migration = std::string(rtk::str::slice(line, *pos, *pos + end));
        }
      }
    }
    if (rtk::str::contains(line, "pending") || rtk::str::contains(line, "unapplied")) {
      pending_count += 1;
    }
  }

  std::string result;
  result += fmt::format("Migrations: {} applied, {} pending\n", applied_count, pending_count);

  if (!latest_migration.empty()) {
    result += fmt::format("Latest: {}\n", latest_migration);
  }

  return std::string(rtk::str::trim(result));
}

std::optional<size_t> extract_number(std::string_view line) {
  for (std::string_view word : rtk::str::split_whitespace(line)) {
    const std::optional<size_t> parsed = rtk::str::parse<size_t>(word);
    if (parsed) return parsed;
  }
  return std::nullopt;
}

}  // namespace detail

}  // namespace rtk::cmds::js::prisma_cmd
