// Parses dotnet format JSON reports into compact summaries.

#include "cmds/dotnet/dotnet_format_report.hpp"

#include "compat/fs.hpp"
#include "compat/json.hpp"
#include "compat/str.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rtk::cmds::dotnet::dotnet_format_report {

namespace {

/// `#[derive(Debug, Deserialize)] #[serde(rename_all = "PascalCase")] struct FileChange`.
struct FileChange {
  uint32_t line_number = 0;
  uint32_t char_number = 0;
  std::string diagnostic_id;
  std::string format_description;

  static rtk::Result<FileChange> from_json(const rtk::json::Value& v) {
    RTK_TRY_VOID(rtk::json::expect_object(v));
    FileChange change;
    change.line_number = RTK_TRY(rtk::json::field<uint32_t>(v, "LineNumber"));
    change.char_number = RTK_TRY(rtk::json::field<uint32_t>(v, "CharNumber"));
    change.diagnostic_id = RTK_TRY(rtk::json::field<std::string>(v, "DiagnosticId"));
    change.format_description = RTK_TRY(rtk::json::field<std::string>(v, "FormatDescription"));
    return change;
  }
};

/// `#[derive(Debug, Deserialize)] #[serde(rename_all = "PascalCase")] struct
/// FormatReportEntry`.
struct FormatReportEntry {
  std::string file_path;
  std::vector<FileChange> file_changes;

  static rtk::Result<FormatReportEntry> from_json(const rtk::json::Value& v) {
    RTK_TRY_VOID(rtk::json::expect_object(v));
    FormatReportEntry entry;
    entry.file_path = RTK_TRY(rtk::json::field<std::string>(v, "FilePath"));
    entry.file_changes = RTK_TRY(rtk::json::field_or_default<std::vector<FileChange>>(
        v, "FileChanges", std::vector<FileChange>{}));
    return entry;
  }
};

}  // namespace

rtk::Result<FormatSummary> parse_format_report(const rtk::Path& path) {
  rtk::fs::File file = RTK_TRY(rtk::fs::open(path).with_context([&] {
    return fmt::format("Failed to read dotnet format report at {}", path.display());
  }));
  // `BufReader::new(file)` only buffers: the whole document is serialized at once either
  // way, so the read is one call into `rtk::json::from_str`.
  std::string text = RTK_TRY(std::move(file).read_to_end().with_context([&] {
    return fmt::format("Failed to read dotnet format report at {}", path.display());
  }));

  const rtk::json::Value* parsed = nullptr;
  rtk::Result<rtk::json::Value> json = rtk::json::from_str(text);
  if (json.is_err()) {
    return rtk::Err(std::move(json).error().context(
        fmt::format("Failed to parse dotnet format report JSON at {}", path.display())));
  }
  parsed = &json.value();

  if (rtk::json::as_array(*parsed) == nullptr) {
    return rtk::Err(rtk::Error::msg(fmt::format(
        "Failed to parse dotnet format report JSON at {}", path.display())));
  }

  std::vector<FormatReportEntry> entries;
  for (const rtk::json::Value& item : *rtk::json::as_array(*parsed)) {
    rtk::Result<FormatReportEntry> entry = FormatReportEntry::from_json(item);
    if (entry.is_err()) {
      return rtk::Err(std::move(entry).error().context(
          fmt::format("Failed to parse dotnet format report JSON at {}", path.display())));
    }
    entries.push_back(std::move(entry).value());
  }

  const size_t total_files = entries.size();
  std::vector<FileWithChanges> files_with_changes;
  for (FormatReportEntry& entry : entries) {
    if (entry.file_changes.empty()) continue;

    std::vector<ChangeDetail> changes;
    for (FileChange& change : entry.file_changes) {
      changes.push_back(ChangeDetail{
          change.line_number,
          change.char_number,
          std::move(change.diagnostic_id),
          std::move(change.format_description),
      });
    }

    files_with_changes.push_back(FileWithChanges{
        std::move(entry.file_path),
        std::move(changes),
    });
  }

  const size_t files_unchanged =
      total_files > files_with_changes.size() ? total_files - files_with_changes.size() : 0;

  FormatSummary summary;
  summary.files_with_changes = std::move(files_with_changes);
  summary.files_unchanged = files_unchanged;
  summary.total_files = total_files;
  return summary;
}

}  // namespace rtk::cmds::dotnet::dotnet_format_report
