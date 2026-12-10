// Parses dotnet format JSON reports into compact summaries.
//
// Mapping notes:
//  * `#[derive(Deserialize)]` structs are private in Rust and nothing outside the `.cpp`
//    names them, so `FormatReportEntry`/`FileChange` stay there with their `from_json`
//    bodies (see `compat/json.hpp`); `#[serde(rename_all = "PascalCase")]` reads the keys
//    as written (`FilePath`, `FileChanges`, …) and `#[serde(default)]` on `file_changes`
//    makes an absent key an empty vector.
//  * `File::open` + `BufReader` + `serde_json::from_reader` is `rtk::fs::open` +
//    `File::read_to_end` + `rtk::json::from_str`: the reader is only a buffering wrapper,
//    and the open error keeps its own context while every later failure gets the JSON one.
//  * `files_unchanged` is `total_files.saturating_sub(files_with_changes.len())`.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rtk::cmds::dotnet::dotnet_format_report {

struct ChangeDetail {
  uint32_t line_number = 0;
  uint32_t char_number = 0;
  std::string diagnostic_id;
  std::string format_description;
};

struct FileWithChanges {
  std::string path;
  std::vector<ChangeDetail> changes;
};

struct FormatSummary {
  std::vector<FileWithChanges> files_with_changes;
  size_t files_unchanged = 0;
  size_t total_files = 0;
};

rtk::Result<FormatSummary> parse_format_report(const rtk::Path& path);

}  // namespace rtk::cmds::dotnet::dotnet_format_report
