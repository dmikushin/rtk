// Reads MSBuild binary log files and extracts errors and test results.

#include "cmds/dotnet/binlog.hpp"

#include "compat/fs.hpp"
#include "compat/regex.hpp"
#include "compat/str.hpp"
#include "core/utils.hpp"

#include <zlib.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rtk::cmds::dotnet::binlog {

namespace {

// `LazyLock<Regex>` is a function returning a reference to a function-local static.
const rtk::Regex& ISSUE_RE_TXT() {
  static const rtk::Regex re(
      R"re((?m)^\s*(?P<file>[^\r\n:(]+)\((?P<line>\d+),(?P<column>\d+)\):\s*(?P<kind>error|warning)\s*(?:(?P<code>[A-Za-z]+\d+)\s*:\s*)?(?P<msg>.*)$)re");
  return re;
}
const rtk::Regex& BUILD_SUMMARY_RE_TXT() {
  static const rtk::Regex re(R"re((?mi)^\s*(?P<count>\d+)\s+(?P<kind>warning|error)\(s\))re");
  return re;
}
const rtk::Regex& ERROR_COUNT_RE_TXT() {
  static const rtk::Regex re(R"re((?i)\b(?P<count>\d+)\s+error\(s\))re");
  return re;
}
const rtk::Regex& WARNING_COUNT_RE_TXT() {
  static const rtk::Regex re(R"re((?i)\b(?P<count>\d+)\s+warning\(s\))re");
  return re;
}
const rtk::Regex& FALLBACK_ERROR_LINE_RE_TXT() {
  static const rtk::Regex re(
      R"re((?mi)^.+\(\d+,\d+\):\s*error(?:\s+[A-Za-z]{2,}\d{3,})?(?:\s*:.*)?$)re");
  return re;
}
const rtk::Regex& FALLBACK_WARNING_LINE_RE_TXT() {
  static const rtk::Regex re(
      R"re((?mi)^.+\(\d+,\d+\):\s*warning(?:\s+[A-Za-z]{2,}\d{3,})?(?:\s*:.*)?$)re");
  return re;
}
const rtk::Regex& DURATION_RE_TXT() {
  static const rtk::Regex re(R"re((?m)^\s*Time Elapsed\s+(?P<duration>[^\r\n]+)$)re");
  return re;
}
const rtk::Regex& TEST_RESULT_RE_TXT() {
  static const rtk::Regex re(
      R"re((?m)(?:Passed!|Failed!)\s*-\s*Failed:\s*(?P<failed>\d+),\s*Passed:\s*(?P<passed>\d+),\s*Skipped:\s*(?P<skipped>\d+),\s*Total:\s*(?P<total>\d+),\s*Duration:\s*(?P<duration>[^\r\n-]+))re");
  return re;
}
const rtk::Regex& TEST_SUMMARY_RE_TXT() {
  static const rtk::Regex re(
      R"re((?mi)^\s*Test summary:\s*total:\s*(?P<total>\d+),\s*failed:\s*(?P<failed>\d+),\s*(?:succeeded|passed):\s*(?P<passed>\d+),\s*skipped:\s*(?P<skipped>\d+),\s*duration:\s*(?P<duration>[^\r\n]+)$)re");
  return re;
}
const rtk::Regex& TEST_RUN_FOR_RE_TXT() {
  static const rtk::Regex re(R"re((?m)^\s*Test run for\s+(?P<dll>[^\r\n(]*\.dll))re");
  return re;
}
const rtk::Regex& FAILED_TEST_HEAD_RE_TXT() {
  static const rtk::Regex re(
      R"re((?m)^\s*Failed\s+(?P<name>[^\r\n\[]+)\s+\[[^\]\r\n]+\]\s*$)re");
  return re;
}
const rtk::Regex& RESTORE_PROJECT_RE_TXT() {
  static const rtk::Regex re(R"re((?m)^\s*Restored\s+.+\.csproj\s*\()re");
  return re;
}
const rtk::Regex& RESTORE_DIAGNOSTIC_RE_TXT() {
  static const rtk::Regex re(
      R"re((?mi)^\s*(?:(?P<file>.+?)\s+:\s+)?(?P<kind>warning|error)\s+(?P<code>[A-Za-z]{2,}\d{3,})\s*:\s*(?P<msg>.+)$)re");
  return re;
}
const rtk::Regex& PROJECT_PATH_RE_TXT() {
  static const rtk::Regex re(R"re((?m)^\s*([A-Za-z]:)?[^\r\n]*\.csproj(?:\s|$))re");
  return re;
}
const rtk::Regex& PRINTABLE_RUN_RE_TXT() {
  static const rtk::Regex re(R"re([\x20-\x7E]{5,})re");
  return re;
}
const rtk::Regex& DIAGNOSTIC_CODE_RE_TXT() {
  static const rtk::Regex re(R"re(^[A-Za-z]{2,}\d{3,}$)re");
  return re;
}
const rtk::Regex& SOURCE_FILE_RE_TXT() {
  static const rtk::Regex re(R"re((?i)([A-Za-z]:)?[/\\][^\s]+\.(cs|vb|fs))re");
  return re;
}
// `SENSITIVE_ENV_VARS` is inlined into the alternation below: the Rust code escapes each
// key and joins them with `|`, and every key here is alphanumeric or `_`, which no regex
// metacharacter covers, so the joined pattern is the escaped one.
const rtk::Regex& SENSITIVE_ENV_RE_TXT() {
  static const rtk::Regex re(R"re((?P<prefix>\b(?:PATH|HOME|USERPROFILE|USERNAME|USER|APPDATA|LOCALAPPDATA|TEMP|TMP|SSH_AUTH_SOCK|SSH_AGENT_LAUNCHER|GH_TOKEN|GITHUB_TOKEN|GITHUB_PAT|NUGET_API_KEY|NUGET_AUTH_TOKEN|VSS_NUGET_EXTERNAL_FEED_ENDPOINTS|AZURE_DEVOPS_TOKEN|AZURE_CLIENT_SECRET|AZURE_TENANT_ID|AZURE_CLIENT_ID|AWS_ACCESS_KEY_ID|AWS_SECRET_ACCESS_KEY|AWS_SESSION_TOKEN|API_TOKEN|AUTH_TOKEN|ACCESS_TOKEN|BEARER_TOKEN|PASSWORD|CONNECTION_STRING|DATABASE_URL|DOCKER_CONFIG|KUBECONFIG)\s*(?:=|:)\s*)(?P<value>[^\s;]+))re");
  return re;
}


/// `struct BinReader`: `Cursor<&[u8]>` over the payload plus the read position. A
/// `Cursor`'s `position()` may sit past the end after a failed read, and `is_eof` is
/// what notices; the position here does the same.
struct BinReader {
  std::string_view bytes;
  size_t position = 0;

  explicit BinReader(std::string_view data) : bytes(data) {}

  bool is_eof() const { return position >= bytes.size(); }

  rtk::Result<std::string_view> read_exact(size_t len) {
    const size_t start = position;
    const size_t end = start + len;
    if (end < start) {
      // `saturating_add` then a bounds check: a wrapped sum is always past the end.
      RTK_BAIL("unexpected end of stream");
    }
    if (end > bytes.size()) {
      RTK_BAIL("unexpected end of stream");
    }
    position = end;
    return bytes.substr(start, len);
  }

  rtk::Result<rtk::Unit> skip(size_t len) {
    RTK_TRY_VOID(read_exact(len));
    return rtk::Ok();
  }

  rtk::Result<uint8_t> read_u8() { return static_cast<uint8_t>(RTK_TRY(read_exact(1))[0]); }

  rtk::Result<bool> read_bool() { return RTK_TRY(read_u8()) != 0; }

  rtk::Result<int32_t> read_i32_le() {
    const std::string_view b = RTK_TRY(read_exact(4));
    return static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint8_t>(b[0])) |
                                (static_cast<uint32_t>(static_cast<uint8_t>(b[1])) << 8) |
                                (static_cast<uint32_t>(static_cast<uint8_t>(b[2])) << 16) |
                                (static_cast<uint32_t>(static_cast<uint8_t>(b[3])) << 24));
  }

  rtk::Result<int64_t> read_i64_le() {
    const std::string_view b = RTK_TRY(read_exact(8));
    uint64_t value = 0;
    for (size_t index = 0; index < 8; index++) {
      value |= static_cast<uint64_t>(static_cast<uint8_t>(b[index])) << (8 * index);
    }
    return static_cast<int64_t>(value);
  }

  rtk::Result<int32_t> read_7bit_i32() {
    uint32_t value = 0;
    int shift = 0;
    while (true) {
      const uint8_t byte = RTK_TRY(read_u8());
      value |= static_cast<uint32_t>(byte & 0x7F) << shift;
      if ((byte & 0x80) == 0) {
        return static_cast<int32_t>(value);
      }

      shift += 7;
      if (shift >= 35) {
        RTK_BAIL("invalid 7-bit encoded integer");
      }
    }
  }

  rtk::Result<std::string> read_dotnet_string() {
    const int32_t len = RTK_TRY(read_7bit_i32());
    if (len < 0) {
      RTK_BAIL("negative string length: {}", len);
    }
    const std::string_view raw = RTK_TRY(read_exact(static_cast<size_t>(len)));
    // `String::from_utf8(bytes.to_vec())`
    if (!rtk::str::is_valid_utf8(raw)) {
      return rtk::Err(rtk::Error::msg("invalid UTF-8 string"));
    }
    return std::string(raw);
  }
};

/// `#[derive(Default)] struct ParsedBinlog`.
struct ParsedBinlog {
  std::vector<std::string> string_records;
  std::vector<std::string> messages;
  std::unordered_set<std::string> project_files;
  std::vector<BinlogIssue> errors;
  std::vector<BinlogIssue> warnings;
  std::optional<bool> build_succeeded;
  std::optional<int64_t> build_started_ticks;
  std::optional<int64_t> build_finished_ticks;
};

/// `#[derive(Default)] struct ParsedEventFields`.
struct ParsedEventFields {
  std::optional<std::string> message;
  std::optional<int64_t> timestamp_ticks;
};

rtk::Result<std::string> gunzip(std::string_view data) {
  z_stream stream{};
  // `GzDecoder` accepts only the gzip wrapper, which `15 + 16` asks for.
  if (inflateInit2(&stream, 15 + 16) != Z_OK) {
    return rtk::Err(rtk::Error::msg("gzip decode failed"));
  }
  struct End {
    z_stream* stream;
    ~End() { inflateEnd(stream); }
  } end{&stream};

  std::string out;
  char buffer[16384];
  size_t fed = 0;
  while (true) {
    if (stream.avail_in == 0 && fed < data.size()) {
      const size_t chunk = std::min<size_t>(data.size() - fed, 0xffffffffu);
      stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data() + fed));
      stream.avail_in = static_cast<uInt>(chunk);
      fed += chunk;
    }
    stream.next_out = reinterpret_cast<Bytef*>(buffer);
    stream.avail_out = sizeof buffer;
    const int code = inflate(&stream, Z_NO_FLUSH);
    if (code != Z_OK && code != Z_STREAM_END) {
      return rtk::Err(rtk::Error::msg("gzip decode failed"));
    }
    out.append(buffer, sizeof buffer - stream.avail_out);
    if (code == Z_STREAM_END) break;
    if (stream.avail_in == 0 && fed >= data.size() && code == Z_OK && stream.avail_out != 0) {
      // Truncated stream: zlib has no more input and asked for none.
      return rtk::Err(rtk::Error::msg("gzip decode failed"));
    }
  }
  return out;
}

rtk::Result<rtk::Unit> skip_build_event_context(BinReader& reader, int32_t file_format_version);
rtk::Result<rtk::Unit> skip_string_dictionary(BinReader& reader, int32_t file_format_version);
rtk::Result<std::optional<std::string>> read_deduplicated_string(BinReader& reader,
                                                                 const ParsedBinlog& parsed);
rtk::Result<std::string> read_optional_string(BinReader& reader, const ParsedBinlog& parsed);
rtk::Result<ParsedEventFields> read_event_fields(BinReader& reader, int32_t file_format_version,
                                                 const ParsedBinlog& parsed, bool read_importance);
rtk::Result<rtk::Unit> parse_event_record(int32_t kind, BinReader& reader, int32_t file_format_version,
                                          ParsedBinlog& parsed);

rtk::Result<std::optional<std::string>> read_deduplicated_string(BinReader& reader,
                                                                 const ParsedBinlog& parsed) {
  const int32_t index = RTK_TRY(reader.read_7bit_i32());
  if (index == 0) {
    return std::optional<std::string>();
  }
  if (index == 1) {
    return std::optional<std::string>(std::string());
  }
  if (index < detail::STRING_RECORD_START_INDEX) {
    return std::optional<std::string>();
  }
  const size_t record_idx = static_cast<size_t>(index - detail::STRING_RECORD_START_INDEX);
  if (record_idx >= parsed.string_records.size()) {
    RTK_BAIL("invalid string record index {}", index);
  }
  return std::optional<std::string>(parsed.string_records[record_idx]);
}

rtk::Result<std::string> read_optional_string(BinReader& reader, const ParsedBinlog& parsed) {
  std::optional<std::string> value = RTK_TRY(read_deduplicated_string(reader, parsed));
  return value.value_or(std::string());
}

rtk::Result<rtk::Unit> skip_build_event_context(BinReader& reader, int32_t file_format_version) {
  const int32_t count = file_format_version > 1 ? 7 : 6;
  for (int32_t index = 0; index < count; index++) {
    (void)RTK_TRY(reader.read_7bit_i32());
  }
  return rtk::Ok();
}

rtk::Result<rtk::Unit> skip_string_dictionary(BinReader& reader, int32_t file_format_version) {
  if (file_format_version < 10) {
    RTK_BAIL("legacy dictionary format is unsupported");
  }

  (void)RTK_TRY(reader.read_7bit_i32());
  return rtk::Ok();
}

rtk::Result<ParsedEventFields> read_event_fields(BinReader& reader, int32_t file_format_version,
                                                 const ParsedBinlog& parsed, bool read_importance) {
  const int32_t flags = RTK_TRY(reader.read_7bit_i32());
  ParsedEventFields result;

  if ((flags & detail::FLAG_MESSAGE) != 0) {
    result.message = RTK_TRY(read_deduplicated_string(reader, parsed));
  }

  if ((flags & detail::FLAG_BUILD_EVENT_CONTEXT) != 0) {
    RTK_TRY_VOID(skip_build_event_context(reader, file_format_version));
  }

  if ((flags & detail::FLAG_TIMESTAMP) != 0) {
    result.timestamp_ticks = RTK_TRY(reader.read_i64_le());
    (void)RTK_TRY(reader.read_7bit_i32());
  }

  if ((flags & detail::FLAG_EXTENDED) != 0) {
    (void)RTK_TRY(read_optional_string(reader, parsed));
    RTK_TRY_VOID(skip_string_dictionary(reader, file_format_version));
    (void)RTK_TRY(read_optional_string(reader, parsed));
  }

  if ((flags & detail::FLAG_ARGUMENTS) != 0) {
    const int32_t count = std::max<int32_t>(RTK_TRY(reader.read_7bit_i32()), 0);
    for (int32_t index = 0; index < count; index++) {
      (void)RTK_TRY(read_deduplicated_string(reader, parsed));
    }
  }

  if ((file_format_version < 13 && read_importance) || (flags & detail::FLAG_IMPORTANCE) != 0) {
    (void)RTK_TRY(reader.read_7bit_i32());
  }

  return result;
}

rtk::Result<rtk::Unit> parse_event_record(int32_t kind, BinReader& reader,
                                          int32_t file_format_version, ParsedBinlog& parsed) {
  if (kind == detail::RECORD_BUILD_STARTED) {
    const ParsedEventFields fields =
        RTK_TRY(read_event_fields(reader, file_format_version, parsed, false));
    parsed.build_started_ticks = fields.timestamp_ticks;
  } else if (kind == detail::RECORD_BUILD_FINISHED) {
    const ParsedEventFields fields =
        RTK_TRY(read_event_fields(reader, file_format_version, parsed, false));
    parsed.build_finished_ticks = fields.timestamp_ticks;
    parsed.build_succeeded = RTK_TRY(reader.read_bool());
  } else if (kind == detail::RECORD_PROJECT_STARTED) {
    const ParsedEventFields fields =
        RTK_TRY(read_event_fields(reader, file_format_version, parsed, false));
    (void)fields;
    if (RTK_TRY(reader.read_bool())) {
      RTK_TRY_VOID(skip_build_event_context(reader, file_format_version));
    }
    std::optional<std::string> project_file = RTK_TRY(read_optional_string(reader, parsed));
    if (!project_file->empty()) {
      parsed.project_files.insert(std::move(*project_file));
    }
  } else if (kind == detail::RECORD_PROJECT_FINISHED) {
    const ParsedEventFields fields =
        RTK_TRY(read_event_fields(reader, file_format_version, parsed, false));
    (void)fields;
    std::optional<std::string> project_file = RTK_TRY(read_optional_string(reader, parsed));
    if (!project_file->empty()) {
      parsed.project_files.insert(std::move(*project_file));
    }
    (void)RTK_TRY(reader.read_bool());
  } else if (kind == detail::RECORD_ERROR || kind == detail::RECORD_WARNING) {
    const ParsedEventFields fields =
        RTK_TRY(read_event_fields(reader, file_format_version, parsed, false));

    (void)RTK_TRY(read_optional_string(reader, parsed));
    const std::string code = RTK_TRY(read_optional_string(reader, parsed));
    const std::string file = RTK_TRY(read_optional_string(reader, parsed));
    (void)RTK_TRY(read_optional_string(reader, parsed));
    const uint32_t line =
        static_cast<uint32_t>(std::max<int32_t>(RTK_TRY(reader.read_7bit_i32()), 0));
    const uint32_t column =
        static_cast<uint32_t>(std::max<int32_t>(RTK_TRY(reader.read_7bit_i32()), 0));
    (void)RTK_TRY(reader.read_7bit_i32());
    (void)RTK_TRY(reader.read_7bit_i32());

    const BinlogIssue issue{
        code,
        file,
        line,
        column,
        fields.message.value_or(std::string()),
    };

    if (kind == detail::RECORD_ERROR) {
      parsed.errors.push_back(issue);
    } else {
      parsed.warnings.push_back(issue);
    }
  } else if (kind == detail::RECORD_MESSAGE) {
    const ParsedEventFields fields =
        RTK_TRY(read_event_fields(reader, file_format_version, parsed, true));
    if (fields.message) {
      parsed.messages.push_back(*fields.message);
    }
  } else if (kind == detail::RECORD_CRITICAL_BUILD_MESSAGE) {
    const ParsedEventFields fields =
        RTK_TRY(read_event_fields(reader, file_format_version, parsed, false));
    if (fields.message) {
      parsed.messages.push_back(*fields.message);
    }
  }

  return rtk::Ok();
}

rtk::Result<ParsedBinlog> parse_events_from_binlog(const rtk::Path& path) {
  const std::string bytes = RTK_TRY(rtk::fs::read(path).with_context(
      [&] { return fmt::format("Failed to read binlog at {}", path.display()); }));
  if (bytes.empty()) {
    RTK_BAIL("Failed to parse binlog at {}: empty file", path.display());
  }

  const std::string payload = RTK_TRY(gunzip(bytes).with_context([&] {
    return fmt::format("Failed to parse binlog at {}: gzip decode failed", path.display());
  }));

  BinReader reader(payload);
  const int32_t file_format_version = RTK_TRY(
      reader.read_i32_le().context("binlog header missing file format version"));
  const int32_t _minimum_reader_version = RTK_TRY(
      reader.read_i32_le().context("binlog header missing minimum reader version"));
  (void)_minimum_reader_version;

  if (file_format_version < 18) {
    RTK_BAIL("Failed to parse binlog at {}: unsupported binlog format {}", path.display(),
             file_format_version);
  }

  ParsedBinlog parsed;

  while (!reader.is_eof()) {
    const int32_t kind = RTK_TRY(reader.read_7bit_i32().context("failed to read record kind"));
    if (kind == detail::RECORD_END_OF_FILE) {
      break;
    }

    if (kind == detail::RECORD_STRING) {
      const std::string text =
          RTK_TRY(reader.read_dotnet_string().context("failed to read string record"));
      parsed.string_records.push_back(text);
    } else if (kind == detail::RECORD_NAME_VALUE_LIST ||
               kind == detail::RECORD_PROJECT_IMPORT_ARCHIVE) {
      const int32_t len = RTK_TRY(reader.read_7bit_i32().context("failed to read record length"));
      if (len < 0) {
        RTK_BAIL("negative record length: {}", len);
      }
      RTK_TRY_VOID(reader.skip(static_cast<size_t>(len)).context(
          "failed to skip auxiliary record payload"));
    } else {
      const int32_t len = RTK_TRY(reader.read_7bit_i32().context("failed to read event length"));
      if (len < 0) {
        RTK_BAIL("negative event length: {}", len);
      }

      const std::string_view event_payload =
          RTK_TRY(reader.read_exact(static_cast<size_t>(len)).context(
              "failed to read event payload"));
      BinReader event_reader(event_payload);
      // `let _ = parse_event_record(..)`: a malformed event does not fail the file.
      (void)parse_event_record(kind, event_reader, file_format_version, parsed);
    }
  }

  return parsed;
}

std::string format_ticks_duration(int64_t ticks) {
  // `div_euclid`/`rem_euclid`: the quotient rounds toward negative infinity, so a
  // negative tick count still splits into a non-negative remainder.
  const int64_t total_seconds = ticks / 10'000'000 - ((ticks % 10'000'000) < 0 ? 1 : 0);
  const int64_t remainder = ticks % 10'000'000 + ((ticks % 10'000'000) < 0 ? 10'000'000 : 0);
  const int64_t centiseconds = remainder / 100'000;
  const int64_t hours = total_seconds / 3600;
  const int64_t minutes = (total_seconds % 3600) / 60;
  const int64_t seconds = total_seconds % 60;
  return fmt::format("{:02}:{:02}:{:02}.{:02}", hours, minutes, seconds, centiseconds);
}

/// `(code, file, line, column, message)`: the key both de-duplicating scans insert into.
/// Rust's `HashSet` only answers `insert`'s bool here, so a `std::set` of the tuple keeps
/// the same answer without inventing a hash for it.
using IssueKey = std::tuple<std::string, std::string, uint32_t, uint32_t, std::string>;

IssueKey issue_key(const BinlogIssue& issue) {
  return IssueKey(issue.code, issue.file, issue.line, issue.column, issue.message);
}

size_t count_projects(std::string_view text) {
  // Count projects, not lines that mention one: restore warnings name a project's .csproj
  // once per warning, and a fresh restore names it again in a `Restored <csproj>` line. Each
  // test assembly the run executes prints one `Test run for <dll>` line with its full path, so
  // those lines are counted when present. Output without them falls back to the DISTINCT lines
  // naming a .csproj, keyed by the path token — `Restored <path> (in 1.2 sec).` and
  // `<path> : warning NU1900: …` name the same project once (#4844; the keying #4846 uses).
  std::unordered_set<std::string> projects;
  for (const rtk::Captures& captures : TEST_RUN_FOR_RE_TXT().captures_iter(text)) {
    if (const std::optional<rtk::Match> dll = captures.name("dll")) {
      projects.insert(std::string(dll->as_str()));
    }
  }
  if (!projects.empty()) {
    return projects.size();
  }
  std::unordered_set<std::string> csprojs;
  for (const rtk::Captures& captures : PROJECT_PATH_RE_TXT().captures_iter(text)) {
    // The key is the last whitespace-separated token of the match, which is the whole path
    // when the path has no spaces; a leading `Restored ` stays out of it.
    if (const std::optional<rtk::Match> whole = captures.get(0)) {
      const std::vector<std::string_view> tokens = rtk::str::split_whitespace(whole->as_str());
      if (!tokens.empty()) {
        csprojs.insert(std::string(tokens.back()));
      }
    }
  }
  return csprojs.size();
}

std::optional<std::string> extract_duration(std::string_view text) {
  const std::optional<rtk::Captures> captures = DURATION_RE_TXT().captures(text);
  if (!captures) return std::nullopt;
  const std::optional<rtk::Match> duration = captures->name("duration");
  if (!duration) return std::nullopt;
  return std::string(rtk::str::trim(duration->as_str()));
}

std::vector<std::string> extract_printable_runs(std::string_view text) {
  std::vector<std::string> runs;
  for (const rtk::Captures& captures : PRINTABLE_RUN_RE_TXT().captures_iter(text)) {
    const std::optional<rtk::Match> matched = captures.get(0);
    if (!matched) {
      continue;
    }

    const std::string_view run = rtk::str::trim(matched->as_str());
    if (run.size() < 5) {
      continue;
    }
    runs.emplace_back(run);
  }
  return runs;
}

}  // namespace

std::string scrub_sensitive_env_vars(std::string_view input) {
  return SENSITIVE_ENV_RE_TXT().replace_all(input, "${prefix}[REDACTED]");
}

rtk::Result<BuildSummary> parse_build(const rtk::Path& binlog_path) {
  const ParsedBinlog parsed = RTK_TRY(parse_events_from_binlog(binlog_path).with_context(
      [&] { return fmt::format("Failed to parse binlog at {}", binlog_path.display()); }));
  const std::string strings_blob = rtk::str::join(parsed.string_records, "\n");
  const BuildSummary text_fallback = parse_build_from_text(strings_blob);

  std::optional<std::string> duration_text;
  if (parsed.build_started_ticks && parsed.build_finished_ticks &&
      *parsed.build_finished_ticks >= *parsed.build_started_ticks) {
    duration_text = format_ticks_duration(*parsed.build_finished_ticks - *parsed.build_started_ticks);
  }

  const size_t parsed_project_count = parsed.project_files.size();

  BuildSummary summary;
  summary.succeeded = parsed.build_succeeded.value_or(false);
  summary.project_count =
      parsed_project_count > 0 ? parsed_project_count : text_fallback.project_count;
  summary.errors = detail::select_best_issues(parsed.errors, text_fallback.errors);
  summary.warnings = detail::select_best_issues(parsed.warnings, text_fallback.warnings);
  summary.duration_text = duration_text;
  return summary;
}

BuildSummary parse_build_from_text(std::string_view text) {
  const std::string lf = rtk::str::replace(text, "\r\n", "\n");
  const std::string clean = rtk::text::strip_ansi(lf);
  const std::string scrubbed = scrub_sensitive_env_vars(clean);
  std::set<IssueKey> seen_errors;
  std::set<IssueKey> seen_warnings;
  BuildSummary summary;
  summary.succeeded = rtk::str::contains(scrubbed, "Build succeeded") &&
                      !rtk::str::contains(scrubbed, "Build FAILED");
  summary.project_count = count_projects(scrubbed);
  summary.duration_text = extract_duration(scrubbed);

  for (const rtk::Captures& captures : ISSUE_RE_TXT().captures_iter(scrubbed)) {
    BinlogIssue issue;
    if (const std::optional<rtk::Match> code = captures.name("code")) {
      issue.code = std::string(code->as_str());
    }
    if (const std::optional<rtk::Match> file = captures.name("file")) {
      issue.file = std::string(file->as_str());
    }
    if (const std::optional<rtk::Match> line = captures.name("line")) {
      const std::optional<uint32_t> parsed = rtk::str::parse<uint32_t>(line->as_str());
      issue.line = parsed ? *parsed : 0;
    }
    if (const std::optional<rtk::Match> column = captures.name("column")) {
      const std::optional<uint32_t> parsed = rtk::str::parse<uint32_t>(column->as_str());
      issue.column = parsed ? *parsed : 0;
    }
    if (const std::optional<rtk::Match> msg = captures.name("msg")) {
      const std::string_view trimmed = rtk::str::trim(msg->as_str());
      if (trimmed.empty()) {
        issue.message = "diagnostic without message";
      } else {
        issue.message = std::string(trimmed);
      }
    }

    const IssueKey key = issue_key(issue);

    // this avoid needing to clone the key for the second case
    const std::optional<rtk::Match> kind = captures.name("kind");
    if (kind && kind->as_str() == "error") {
      if (seen_errors.insert(key).second) {
        summary.errors.push_back(issue);
      }
    } else if (kind && kind->as_str() == "warning") {
      if (seen_warnings.insert(key).second) {
        summary.warnings.push_back(issue);
      }
    }
  }

  if (summary.errors.empty() || summary.warnings.empty()) {
    size_t warning_count_from_summary = 0;
    size_t error_count_from_summary = 0;

    for (const rtk::Captures& captures : BUILD_SUMMARY_RE_TXT().captures_iter(scrubbed)) {
      size_t count = 0;
      if (const std::optional<rtk::Match> matched = captures.name("count")) {
        const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
        count = parsed ? *parsed : 0;
      }

      const std::optional<rtk::Match> kind = captures.name("kind");
      if (kind) {
        const std::string lowered = rtk::str::to_lowercase(kind->as_str());
        if (lowered == "warning") {
          warning_count_from_summary = std::max(warning_count_from_summary, count);
        } else if (lowered == "error") {
          error_count_from_summary = std::max(error_count_from_summary, count);
        }
      }
    }

    size_t inline_error_count = 0;
    for (const rtk::Captures& captures : ERROR_COUNT_RE_TXT().captures_iter(scrubbed)) {
      if (const std::optional<rtk::Match> matched = captures.name("count")) {
        const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
        if (parsed) inline_error_count = std::max(inline_error_count, *parsed);
      }
    }
    size_t inline_warning_count = 0;
    for (const rtk::Captures& captures : WARNING_COUNT_RE_TXT().captures_iter(scrubbed)) {
      if (const std::optional<rtk::Match> matched = captures.name("count")) {
        const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
        if (parsed) inline_warning_count = std::max(inline_warning_count, *parsed);
      }
    }

    warning_count_from_summary = std::max(warning_count_from_summary, inline_warning_count);
    error_count_from_summary = std::max(error_count_from_summary, inline_error_count);

    if (summary.errors.empty()) {
      for (size_t idx = 0; idx < error_count_from_summary; idx++) {
        summary.errors.push_back(BinlogIssue{
            std::string(),
            std::string(),
            0,
            0,
            fmt::format("Build error #{} (details omitted)", idx + 1),
        });
      }
    }

    if (summary.warnings.empty()) {
      for (size_t idx = 0; idx < warning_count_from_summary; idx++) {
        summary.warnings.push_back(BinlogIssue{
            std::string(),
            std::string(),
            0,
            0,
            fmt::format("Build warning #{} (details omitted)", idx + 1),
        });
      }
    }

    if (summary.errors.empty()) {
      const size_t fallback_error_lines = FALLBACK_ERROR_LINE_RE_TXT().captures_iter(scrubbed).size();
      for (size_t idx = 0; idx < fallback_error_lines; idx++) {
        summary.errors.push_back(BinlogIssue{
            std::string(),
            std::string(),
            0,
            0,
            fmt::format("Build error #{} (details omitted)", idx + 1),
        });
      }
    }

    if (summary.warnings.empty()) {
      const size_t fallback_warning_lines =
          FALLBACK_WARNING_LINE_RE_TXT().captures_iter(scrubbed).size();
      for (size_t idx = 0; idx < fallback_warning_lines; idx++) {
        summary.warnings.push_back(BinlogIssue{
            std::string(),
            std::string(),
            0,
            0,
            fmt::format("Build warning #{} (details omitted)", idx + 1),
        });
      }
    }
  }

  bool has_error_signal = rtk::str::contains(scrubbed, "Build FAILED") ||
                          rtk::str::contains(scrubbed, ": error ");
  if (!has_error_signal) {
    for (const rtk::Captures& captures : BUILD_SUMMARY_RE_TXT().captures_iter(scrubbed)) {
      const std::optional<rtk::Match> kind = captures.name("kind");
      const bool is_error = kind && rtk::str::to_lowercase(kind->as_str()) == "error";
      size_t count = 0;
      if (const std::optional<rtk::Match> matched = captures.name("count")) {
        const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
        count = parsed ? *parsed : 0;
      }
      if (is_error && count > 0) {
        has_error_signal = true;
        break;
      }
    }
  }

  if (summary.errors.empty() || summary.warnings.empty()) {
    const auto [diagnostic_errors, diagnostic_warnings] = parse_restore_issues_from_text(scrubbed);

    if (summary.errors.empty()) {
      summary.errors = diagnostic_errors;
    }

    if (summary.warnings.empty()) {
      summary.warnings = diagnostic_warnings;
    }
  }

  if (summary.errors.empty() && !summary.succeeded && has_error_signal) {
    summary.errors = detail::extract_binary_like_issues(scrubbed);
  }

  if (summary.project_count == 0 &&
      (rtk::str::contains(scrubbed, "Build succeeded") ||
       rtk::str::contains(scrubbed, "Build FAILED") || rtk::str::contains(scrubbed, " -> "))) {
    summary.project_count = 1;
  }

  return summary;
}

TestSummary parse_test_from_text(std::string_view text) {
  const std::string lf = rtk::str::replace(text, "\r\n", "\n");
  const std::string clean = rtk::text::strip_ansi(lf);
  const std::string scrubbed = scrub_sensitive_env_vars(clean);
  TestSummary summary;
  summary.project_count = std::max<size_t>(count_projects(scrubbed), 1);
  summary.duration_text = extract_duration(scrubbed);

  bool found_summary_line = false;
  std::optional<std::string> fallback_duration;
  for (const rtk::Captures& captures : TEST_RESULT_RE_TXT().captures_iter(scrubbed)) {
    found_summary_line = true;
    if (const std::optional<rtk::Match> matched = captures.name("passed")) {
      const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
      summary.passed += parsed ? *parsed : 0;
    }
    if (const std::optional<rtk::Match> matched = captures.name("failed")) {
      const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
      summary.failed += parsed ? *parsed : 0;
    }
    if (const std::optional<rtk::Match> matched = captures.name("skipped")) {
      const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
      summary.skipped += parsed ? *parsed : 0;
    }
    if (const std::optional<rtk::Match> matched = captures.name("total")) {
      const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
      summary.total += parsed ? *parsed : 0;
    }

    if (const std::optional<rtk::Match> duration = captures.name("duration")) {
      fallback_duration = std::string(rtk::str::trim(duration->as_str()));
    }
  }

  if (found_summary_line && !summary.duration_text) {
    summary.duration_text = fallback_duration;
  }

  {
    const std::vector<rtk::Captures> all = TEST_SUMMARY_RE_TXT().captures_iter(scrubbed);
    if (!all.empty()) {
      const rtk::Captures& captures = all.back();
      if (const std::optional<rtk::Match> matched = captures.name("passed")) {
        const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
        if (parsed) summary.passed = *parsed;
      }
      if (const std::optional<rtk::Match> matched = captures.name("failed")) {
        const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
        if (parsed) summary.failed = *parsed;
      }
      if (const std::optional<rtk::Match> matched = captures.name("skipped")) {
        const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
        if (parsed) summary.skipped = *parsed;
      }
      if (const std::optional<rtk::Match> matched = captures.name("total")) {
        const std::optional<size_t> parsed = rtk::str::parse<size_t>(matched->as_str());
        if (parsed) summary.total = *parsed;
      }

      if (const std::optional<rtk::Match> duration = captures.name("duration")) {
        summary.duration_text = std::string(rtk::str::trim(duration->as_str()));
      }
    }
  }

  const std::vector<std::string_view> lines = rtk::str::lines(scrubbed);
  size_t idx = 0;
  while (idx < lines.size()) {
    const std::string_view line = lines[idx];
    if (const std::optional<rtk::Captures> captures = FAILED_TEST_HEAD_RE_TXT().captures(line)) {
      std::string name = "unknown";
      if (const std::optional<rtk::Match> matched = captures->name("name")) {
        name = std::string(rtk::str::trim(matched->as_str()));
      }
      std::vector<std::string> details;
      idx += 1;
      while (idx < lines.size()) {
        const std::string_view detail_line = rtk::str::trim_end(lines[idx]);
        if (FAILED_TEST_HEAD_RE_TXT().is_match(detail_line)) {
          idx = idx > 0 ? idx - 1 : 0;
          break;
        }
        const std::string_view detail_trimmed = rtk::str::trim_start(detail_line);
        if (rtk::str::starts_with(detail_trimmed, "Failed!  -") ||
            rtk::str::starts_with(detail_trimmed, "Passed!  -") ||
            rtk::str::starts_with(detail_trimmed, "Test summary:") ||
            rtk::str::starts_with(detail_trimmed, "Build ")) {
          idx = idx > 0 ? idx - 1 : 0;
          break;
        }

        if (rtk::str::trim(detail_line).empty()) {
          if (!details.empty()) {
            details.emplace_back();
          }
        } else {
          details.emplace_back(rtk::str::trim(detail_line));
        }
        if (details.size() >= 20) {
          break;
        }
        idx += 1;
      }
      summary.failed_tests.push_back(FailedTest{
          name,
          std::move(details),
      });
    }
    idx += 1;
  }

  if (summary.failed == 0) {
    summary.failed = summary.failed_tests.size();
  }
  if (summary.total == 0) {
    summary.total = summary.passed + summary.failed + summary.skipped;
  }

  return summary;
}

RestoreSummary parse_restore_from_text(std::string_view text) {
  const std::string lf = rtk::str::replace(text, "\r\n", "\n");
  const auto [errors, warnings] = parse_restore_issues_from_text(lf);
  const std::string clean = rtk::text::strip_ansi(lf);
  const std::string scrubbed = scrub_sensitive_env_vars(clean);

  RestoreSummary summary;
  summary.restored_projects = RESTORE_PROJECT_RE_TXT().captures_iter(scrubbed).size();
  summary.warnings = warnings.size();
  summary.errors = errors.size();
  summary.duration_text = extract_duration(scrubbed);
  return summary;
}

std::pair<std::vector<BinlogIssue>, std::vector<BinlogIssue>> parse_restore_issues_from_text(
    std::string_view text) {
  const std::string lf = rtk::str::replace(text, "\r\n", "\n");
  const std::string clean = rtk::text::strip_ansi(lf);
  const std::string scrubbed = scrub_sensitive_env_vars(clean);
  std::vector<BinlogIssue> errors;
  std::vector<BinlogIssue> warnings;
  std::set<IssueKey> seen_errors;
  std::set<IssueKey> seen_warnings;

  for (const rtk::Captures& captures : RESTORE_DIAGNOSTIC_RE_TXT().captures_iter(scrubbed)) {
    BinlogIssue issue;
    if (const std::optional<rtk::Match> code = captures.name("code")) {
      issue.code = std::string(rtk::str::trim(code->as_str()));
    }
    if (const std::optional<rtk::Match> file = captures.name("file")) {
      issue.file = std::string(rtk::str::trim(file->as_str()));
    }
    issue.line = 0;
    issue.column = 0;
    if (const std::optional<rtk::Match> msg = captures.name("msg")) {
      issue.message = std::string(rtk::str::trim(msg->as_str()));
    }

    const IssueKey key = issue_key(issue);

    // this avoid needing to clone the key for the second case
    const std::optional<rtk::Match> kind = captures.name("kind");
    if (kind) {
      const std::string lowered = rtk::str::to_lowercase(kind->as_str());
      if (lowered == "error") {
        if (seen_errors.insert(key).second) {
          errors.push_back(issue);
        }
      } else if (lowered == "warning") {
        if (seen_warnings.insert(key).second) {
          warnings.push_back(issue);
        }
      }
    }
  }

  return {errors, warnings};
}

rtk::Result<TestSummary> parse_test(const rtk::Path& binlog_path) {
  const ParsedBinlog parsed = RTK_TRY(parse_events_from_binlog(binlog_path).with_context(
      [&] { return fmt::format("Failed to parse binlog at {}", binlog_path.display()); }));
  const std::string blob = rtk::str::join(parsed.string_records, "\n");
  TestSummary summary = parse_test_from_text(blob);
  const size_t parsed_project_count = parsed.project_files.size();
  if (parsed_project_count > 0) {
    summary.project_count = parsed_project_count;
  }
  return summary;
}

rtk::Result<RestoreSummary> parse_restore(const rtk::Path& binlog_path) {
  const ParsedBinlog parsed = RTK_TRY(parse_events_from_binlog(binlog_path).with_context(
      [&] { return fmt::format("Failed to parse binlog at {}", binlog_path.display()); }));
  const std::string blob = rtk::str::join(parsed.string_records, "\n");
  RestoreSummary summary = parse_restore_from_text(blob);
  const size_t parsed_project_count = parsed.project_files.size();
  if (parsed_project_count > 0) {
    summary.restored_projects = parsed_project_count;
  }
  return summary;
}

namespace detail {

size_t issue_quality_score(const BinlogIssue& issue) {
  size_t score = 0;
  if (is_contextual_issue(issue)) {
    score += 4;
  }
  if (!issue.code.empty() && is_likely_diagnostic_code(issue.code)) {
    score += 2;
  }
  if (issue.line > 0) {
    score += 1;
  }
  if (issue.column > 0) {
    score += 1;
  }
  if (!issue.message.empty() && issue.message != "Build issue") {
    score += 1;
  }
  return score;
}

size_t issues_quality_score(const std::vector<BinlogIssue>& issues) {
  size_t total = 0;
  for (const BinlogIssue& issue : issues) total += issue_quality_score(issue);
  return total;
}

bool is_contextual_issue(const BinlogIssue& issue) {
  return !issue.file.empty() && !is_likely_diagnostic_code(issue.file);
}

bool is_suspicious_issue(const BinlogIssue& issue) {
  return issue.code.empty() && is_likely_diagnostic_code(issue.file);
}

std::vector<BinlogIssue> select_best_issues(std::vector<BinlogIssue> primary,
                                            std::vector<BinlogIssue> fallback) {
  if (primary.empty()) {
    return fallback;
  }
  if (fallback.empty()) {
    return primary;
  }
  const auto all_suspicious = [](const std::vector<BinlogIssue>& issues) {
    for (const BinlogIssue& issue : issues) {
      if (!is_suspicious_issue(issue)) return false;
    }
    return true;
  };
  const auto any_contextual = [](const std::vector<BinlogIssue>& issues) {
    for (const BinlogIssue& issue : issues) {
      if (is_contextual_issue(issue)) return true;
    }
    return false;
  };
  if (all_suspicious(primary) && any_contextual(fallback)) {
    return fallback;
  }
  if (issues_quality_score(fallback) > issues_quality_score(primary)) {
    return fallback;
  } else {
    return primary;
  }
}

std::vector<BinlogIssue> extract_binary_like_issues(std::string_view text) {
  const std::vector<std::string> runs = extract_printable_runs(text);
  if (runs.empty()) {
    return std::vector<BinlogIssue>();
  }

  std::vector<BinlogIssue> issues;
  std::set<std::tuple<std::string, std::string, std::string>> seen;

  for (size_t idx = 0; idx < runs.size(); idx++) {
    const std::string_view code = rtk::str::trim(runs[idx]);
    if (!DIAGNOSTIC_CODE_RE_TXT().is_match(code) || !is_likely_diagnostic_code(code)) {
      continue;
    }

    std::string message = "Build issue";
    for (int64_t delta = 1; delta <= 4; delta++) {
      if (idx < static_cast<size_t>(delta)) continue;
      const std::string_view candidate = rtk::str::trim(runs[idx - static_cast<size_t>(delta)]);
      const bool has_alpha = rtk::str::contains_if(
          candidate, [](char32_t c) { return rtk::str::is_ascii_alphabetic(c); });
      if (!DIAGNOSTIC_CODE_RE_TXT().is_match(candidate) &&
          !SOURCE_FILE_RE_TXT().is_match(candidate) && has_alpha &&
          rtk::str::contains(candidate, ' ') && !rtk::str::contains(candidate, "Copyright") &&
          !rtk::str::contains(candidate, "Compiler version")) {
        message = std::string(candidate);
        break;
      }
    }

    std::string file;
    for (int64_t delta = 1; delta <= 4; delta++) {
      const size_t at = idx + static_cast<size_t>(delta);
      if (at >= runs.size()) continue;
      const std::string_view candidate = runs[at];
      const std::optional<rtk::Captures> caps = SOURCE_FILE_RE_TXT().captures(candidate);
      if (!caps) continue;
      if (const std::optional<rtk::Match> whole = caps->get(0)) {
        file = std::string(whole->as_str());
        break;
      }
    }

    if (file.empty() && message == "Build issue") {
      continue;
    }

    const std::tuple<std::string, std::string, std::string> key(code, file, message);
    if (!seen.insert(key).second) {
      continue;
    }

    issues.push_back(BinlogIssue{
        std::string(code),
        file,
        0,
        0,
        message,
    });
  }

  return issues;
}

bool is_likely_diagnostic_code(std::string_view code) {
  static const std::vector<std::string_view> ALLOWED_PREFIXES = {
      "CS", "MSB", "NU", "FS", "BC", "CA", "SA", "IDE", "IL", "VB", "AD", "TS", "C", "LNK",
  };

  for (std::string_view prefix : ALLOWED_PREFIXES) {
    if (rtk::str::starts_with(code, prefix)) return true;
  }
  return false;
}

}  // namespace detail

}  // namespace rtk::cmds::dotnet::binlog
