// Parses .trx test result files (Visual Studio XML format) into compact summaries.

#include "cmds/dotnet/dotnet_trx.hpp"

#include "compat/fs.hpp"
#include "compat/str.hpp"
#include "compat/time.hpp"
#include "core/utils.hpp"

#include <pugixml.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::dotnet::dotnet_trx {

namespace {

/// Text from the TRX made safe to print. A CR written as `&#xD;` survives XML
/// line-ending normalization, so every CR becomes a line break; any other control
/// character (an `&#x1B;` escape sequence, a backspace) is dropped.
std::string terminal_text(std::string_view text) {
  const std::string lf = rtk::str::replace(text, "\r\n", "\n");
  return rtk::core::utils::sanitize_for_terminal(rtk::str::replace(lf, "\r", "\n"));
}

/// `QName::local_name`: the name with any namespace prefix stripped (`ns:t` → `t`).
std::string_view local_name(std::string_view name) {
  const std::optional<size_t> colon = rtk::str::find(name, ':');
  if (!colon) return name;
  return name.substr(*colon + 1);
}

/// `u32::from_str_radix(s, 16)`, which quick-xml's `parse_number` uses for the `&#x..;`
/// form. `rtk::str::parse` is radix 10 only, so the hex branch is written out here with
/// the same rules: no sign, no surrounding whitespace, no empty string, no overflow.
std::optional<uint32_t> parse_hex_u32(std::string_view s) {
  if (s.empty()) return std::nullopt;
  if (s[0] == '+' || s[0] == '-') return std::nullopt;
  uint64_t result = 0;
  for (char c : s) {
    std::optional<uint32_t> digit = rtk::str::to_digit(static_cast<char32_t>(c), 16);
    if (!digit) return std::nullopt;
    result = result * 16 + *digit;
    if (result > std::numeric_limits<uint32_t>::max()) return std::nullopt;
  }
  return static_cast<uint32_t>(result);
}

/// `quick_xml::escape::parse_number`: `&#x..;` is hexadecimal, `&#..;` decimal, and a
/// sign, a zero codepoint or a value that is not a `char` is an error.
std::optional<char32_t> parse_number(std::string_view num) {
  std::optional<uint32_t> parsed;
  if (const std::optional<std::string_view> hex = rtk::str::strip_prefix(num, 'x')) {
    parsed = parse_hex_u32(*hex);
  } else {
    parsed = rtk::str::parse<uint32_t>(num);
  }
  if (!parsed) return std::nullopt;
  const uint32_t code = *parsed;
  // `char::from_u32`: not zero, not a surrogate, not past the last scalar value.
  if (code == 0) return std::nullopt;
  if (code >= 0xD800 && code <= 0xDFFF) return std::nullopt;
  if (code > 0x10FFFF) return std::nullopt;
  return static_cast<char32_t>(code);
}

/// `BytesRef::resolve_char_ref`.
std::optional<char32_t> resolve_char_ref(std::string_view reference) {
  const std::optional<std::string_view> num = rtk::str::strip_prefix(reference, '#');
  if (!num) return std::nullopt;
  return parse_number(*num);
}

/// `quick_xml::escape::resolve_predefined_entity` (`resolve_xml_entity`, the
/// `escape-html` feature off).
std::optional<std::string_view> resolve_predefined_entity(std::string_view entity) {
  if (entity == "lt") return "<";
  if (entity == "gt") return ">";
  if (entity == "amp") return "&";
  if (entity == "apos") return "'";
  if (entity == "quot") return "\"";
  return std::nullopt;
}

/// One step of the attribute-value normalization's EOL rule: `\r\n` and a lone `\r`
/// collapse into one `ch`, `\n` becomes `ch`, and the byte index to continue at comes
/// back.
size_t normalize_eol_step(std::string& normalized, std::string_view text, size_t index, char ch) {
  if (text[index] == '\r') {
    normalized.push_back(ch);
    if (index + 1 < text.size() && text[index + 1] == '\n') return index + 2;
    return index + 1;
  }
  normalized.push_back(ch);
  return index + 1;
}

/// `Attribute::normalized_value(XmlVersion::Implicit1_0)`: character references
/// resolved, predefined entities resolved, `\t`/`\r`/`\n` as spaces. `None` where
/// quick-xml reports an error — an unterminated or unknown reference — which
/// `extract_attr_value` skips the attribute on, as its `if let Ok(value)` does.
std::optional<std::string> normalize_attribute_value(std::string_view value) {
  std::string normalized;
  size_t pos = 0;
  while (pos < value.size()) {
    const char byte = value[pos];
    if (byte == '&') {
      const size_t start = pos + 1;
      const std::optional<size_t> semi = rtk::str::find(value.substr(start), ';');
      if (!semi) return std::nullopt;
      const std::string_view pat = value.substr(start, *semi);
      if (const std::optional<std::string_view> number = rtk::str::strip_prefix(pat, '#')) {
        const std::optional<char32_t> codepoint = parse_number(*number);
        if (!codepoint) return std::nullopt;
        normalized += rtk::str::from_char(*codepoint);
      } else if (pat == "amp") {
        // Special case: '&amp;' resolves to '&'; following the algorithm without it
        // reads the replacement text as an unterminated entity.
        normalized.push_back('&');
      } else if (const std::optional<std::string_view> resolved = resolve_predefined_entity(pat)) {
        normalized += *resolved;
      } else {
        return std::nullopt;
      }
      pos = start + *semi + 1;
    } else if (byte == '\t') {
      normalized.push_back(' ');
      pos += 1;
    } else if (byte == '\r' || byte == '\n') {
      pos = normalize_eol_step(normalized, value, pos, ' ');
    } else {
      // "For another character, append the character to the normalized value."
      normalized.push_back(byte);
      pos += 1;
    }
  }
  return normalized;
}

/// The first attribute whose local name is `key`, normalized. An attribute whose value
/// quick-xml cannot normalize is skipped and the loop continues, as
/// `for attr in start.attributes().flatten()` does.
std::optional<std::string> extract_attr_value(const pugi::xml_node& element, std::string_view key) {
  for (pugi::xml_attribute attr : element.attributes()) {
    if (local_name(attr.name()) != key) continue;

    if (std::optional<std::string> value = normalize_attribute_value(attr.value())) {
      return value;
    }
  }

  return std::nullopt;
}

size_t parse_usize_attr(const pugi::xml_node& element, std::string_view key) {
  const std::optional<std::string> value = extract_attr_value(element, key);
  if (!value) return 0;
  const std::optional<size_t> parsed = rtk::str::parse<size_t>(*value);
  return parsed ? *parsed : 0;
}

std::optional<std::string> format_duration_between(rtk::chrono::DateTime start_dt,
                                                   rtk::chrono::DateTime finish_dt) {
  const int64_t millis = finish_dt.signed_millis_since(start_dt);
  if (millis <= 0) {
    return std::nullopt;
  }

  if (millis >= 1'000) {
    const double seconds = static_cast<double>(millis) / 1'000.0;
    return fmt::format("{:.1f} s", seconds);
  }

  return fmt::format("{} ms", millis);
}

std::optional<std::string> parse_trx_duration(std::string_view start, std::string_view finish) {
  const std::optional<rtk::chrono::DateTime> start_dt =
      rtk::chrono::DateTime::parse_from_rfc3339(start);
  if (!start_dt) return std::nullopt;
  const std::optional<rtk::chrono::DateTime> finish_dt =
      rtk::chrono::DateTime::parse_from_rfc3339(finish);
  if (!finish_dt) return std::nullopt;
  return format_duration_between(*start_dt, *finish_dt);
}

/// Emits the `Text` and `GeneralRef` events quick-xml's reader produces for one run of
/// character data. A reference runs from `&` to the next `;`, unless another `&` comes
/// first or there is none: then, with `allow_dangling_amp`, the `&` is text and the run
/// continues after it.
bool emit_content(std::string_view content, const std::function<bool(const XmlEvent&)>& visit) {
  size_t pos = 0;
  while (pos < content.size()) {
    const std::optional<size_t> amp = rtk::str::find(content.substr(pos), '&');
    if (!amp) {
      return visit(XmlEvent{XmlEvent::Kind::Text, {}, content.substr(pos), {}});
    }
    const size_t index = pos + *amp;
    if (index > pos &&
        !visit(XmlEvent{XmlEvent::Kind::Text, {}, content.substr(pos, index - pos), {}})) {
      return false;
    }

    const std::optional<size_t> semi = rtk::str::find(content.substr(index + 1), ';');
    const std::optional<size_t> next_amp = rtk::str::find(content.substr(index + 1), '&');
    if (!semi || (next_amp && *next_amp < *semi)) {
      // A bare `&`: text, and the run continues after it.
      if (!visit(XmlEvent{XmlEvent::Kind::Text, {}, content.substr(index, 1), {}})) return false;
      pos = index + 1;
      continue;
    }

    if (!visit(
            XmlEvent{XmlEvent::Kind::GeneralRef, {}, content.substr(index + 1, *semi), {}})) {
      return false;
    }
    pos = index + 1 + *semi + 1;
  }
  return true;
}

/// Emits `parent`'s children in quick-xml's order. pugixml does not record whether a tag
/// was written `<b/>` or `<b></b>`, so an element is always walked as `Start`, its
/// children, `End`; a `Start`/`End` pair with no children is what quick-xml's `Empty`
/// event stands for here.
bool walk_children(const pugi::xml_node& parent,
                   const std::function<bool(const XmlEvent&)>& visit) {
  for (pugi::xml_node child : parent.children()) {
    switch (child.type()) {
      case pugi::node_element: {
        const std::string_view name = local_name(child.name());
        if (!visit(XmlEvent{XmlEvent::Kind::Start, name, {}, child})) return false;
        if (!walk_children(child, visit)) return false;
        if (!visit(XmlEvent{XmlEvent::Kind::End, name, {}, {}})) return false;
        break;
      }
      case pugi::node_pcdata: {
        if (!emit_content(child.value(), visit)) return false;
        break;
      }
      case pugi::node_cdata: {
        if (!visit(XmlEvent{XmlEvent::Kind::CData, {}, child.value(), {}})) return false;
        break;
      }
      default:
        break;
    }
  }
  return true;
}

}  // namespace

XmlReader xml_reader(std::string_view content) {
  XmlReader reader;
  // Every normalization pugixml would apply on its own is off: `parse_escapes` drops
  // `&#0;` where quick-xml keeps it, and both it and `parse_wconv_attribute` resolve
  // attribute references that quick-xml may reject. `push_content` and
  // `normalize_attribute_value` do those transformations with quick-xml's rules.
  // `parse_ws_pcdata` keeps whitespace-only character data as its own node, which is what
  // a quick-xml `Text` event carries too.
  reader.result = reader.document.load_buffer(content.data(), content.size(),
                                              pugi::parse_cdata | pugi::parse_ws_pcdata);
  return reader;
}

bool for_each_xml_event(const XmlReader& reader,
                        const std::function<bool(const XmlEvent&)>& visit) {
  const bool walked = walk_children(reader.document, visit);
  // quick-xml reports a malformed construct from `read_event`; pugixml reports it once,
  // after parsing. Either way the events produced before the failure are the ones the
  // reader had already handed out, and `false` is Rust's `Err(_)`.
  return walked && static_cast<bool>(reader.result);
}

void push_content(const XmlEvent& event, std::string& out) {
  switch (event.kind) {
    case XmlEvent::Kind::Text:
    case XmlEvent::Kind::CData:
      // `xml10_content()`: `\r\n` and a lone `\r` are one `\n`.
      out += rtk::str::replace(rtk::str::replace(event.content, "\r\n", "\n"), "\r", "\n");
      return;
    case XmlEvent::Kind::GeneralRef: {
      if (const std::optional<char32_t> resolved = resolve_char_ref(event.content)) {
        out += rtk::str::from_char(*resolved);
      } else if (const std::optional<std::string_view> resolved_entity =
                     resolve_predefined_entity(event.content)) {
        out += *resolved_entity;
      } else {
        out.push_back('&');
        out += event.content;
        out.push_back(';');
      }
      return;
    }
    case XmlEvent::Kind::Start:
    case XmlEvent::Kind::Empty:
    case XmlEvent::Kind::End:
      return;
  }
}

std::optional<TestSummary> parse_trx_file(const rtk::Path& path) {
  rtk::Result<std::string> content = rtk::fs::read_to_string(path);
  if (content.is_err()) return std::nullopt;
  return detail::parse_trx_content(content.value());
}

std::optional<TestSummary> parse_trx_file_since(const rtk::Path& path, rtk::SystemTime since) {
  rtk::Result<rtk::fs::Metadata> metadata = rtk::fs::metadata(path);
  if (metadata.is_err()) return std::nullopt;
  const rtk::SystemTime modified = metadata.value().modified;
  if (modified < since) {
    return std::nullopt;
  }

  return parse_trx_file(path);
}

std::optional<TestSummary> parse_trx_files_in_dir(const rtk::Path& dir) {
  return parse_trx_files_in_dir_since(dir, std::nullopt);
}

std::optional<TestSummary> parse_trx_files_in_dir_since(const rtk::Path& dir,
                                                        std::optional<rtk::SystemTime> since) {
  if (!dir.exists() || !dir.is_dir()) {
    return std::nullopt;
  }

  std::vector<TestSummary> summaries;
  std::optional<rtk::chrono::DateTime> min_start;
  std::optional<rtk::chrono::DateTime> max_finish;
  rtk::Result<std::vector<rtk::fs::DirEntry>> entries = rtk::fs::read_dir(dir);
  if (entries.is_err()) return std::nullopt;
  for (const rtk::fs::DirEntry& entry : entries.value()) {
    const rtk::Path& path = entry.path;
    {
      const std::optional<std::string> extension = path.extension();
      if (!extension || !rtk::str::eq_ignore_ascii_case(*extension, "trx")) {
        continue;
      }
    }

    if (since) {
      rtk::Result<rtk::fs::Metadata> metadata = rtk::fs::symlink_metadata(path);
      if (metadata.is_err()) continue;
      const rtk::SystemTime modified = metadata.value().modified;
      if (modified < *since) {
        continue;
      }
    }

    rtk::Result<std::string> read = rtk::fs::read_to_string(path);
    if (read.is_err()) continue;
    const std::string content = std::move(read).value();

    if (const std::optional<std::pair<rtk::chrono::DateTime, rtk::chrono::DateTime>> bounds =
            detail::parse_trx_time_bounds(content)) {
      const rtk::chrono::DateTime& start = bounds->first;
      const rtk::chrono::DateTime& finish = bounds->second;
      min_start = min_start ? std::optional<rtk::chrono::DateTime>(
                                  *min_start < start ? *min_start : start)
                            : std::optional<rtk::chrono::DateTime>(start);
      max_finish = max_finish ? std::optional<rtk::chrono::DateTime>(
                                    *max_finish < finish ? finish : *max_finish)
                              : std::optional<rtk::chrono::DateTime>(finish);
    }

    if (std::optional<TestSummary> summary = detail::parse_trx_content(content)) {
      summaries.push_back(std::move(*summary));
    }
  }

  if (summaries.empty()) {
    return std::nullopt;
  }

  TestSummary merged;
  for (TestSummary& summary : summaries) {
    merged.passed += summary.passed;
    merged.failed += summary.failed;
    merged.skipped += summary.skipped;
    merged.total += summary.total;
    merged.failed_tests.insert(merged.failed_tests.end(),
                               std::make_move_iterator(summary.failed_tests.begin()),
                               std::make_move_iterator(summary.failed_tests.end()));
    merged.project_count += std::max<size_t>(summary.project_count, 1);
    if (!merged.duration_text) {
      merged.duration_text = std::move(summary.duration_text);
    }
  }

  if (min_start && max_finish) {
    merged.duration_text = format_duration_between(*min_start, *max_finish);
  }

  return merged;
}

std::optional<rtk::PathBuf> find_recent_trx_in_testresults() {
  return detail::find_recent_trx_in_dir(rtk::Path("./TestResults"));
}

namespace detail {

std::optional<rtk::PathBuf> find_recent_trx_in_dir(const rtk::Path& dir) {
  if (!dir.exists()) {
    return std::nullopt;
  }

  rtk::Result<std::vector<rtk::fs::DirEntry>> entries = rtk::fs::read_dir(dir);
  if (entries.is_err()) return std::nullopt;

  // `max_by_key(|(modified, _)| *modified)`: the LAST element among equals.
  std::optional<std::pair<rtk::SystemTime, rtk::PathBuf>> best;
  for (const rtk::fs::DirEntry& entry : entries.value()) {
    const rtk::Path& path = entry.path;
    const std::optional<std::string> extension = path.extension();
    const bool is_trx = extension && rtk::str::eq_ignore_ascii_case(*extension, "trx");
    if (!is_trx) {
      continue;
    }

    rtk::Result<rtk::fs::Metadata> metadata = rtk::fs::symlink_metadata(path);
    if (metadata.is_err()) continue;
    const rtk::SystemTime modified = metadata.value().modified;
    if (!best || !(modified < best->first)) {
      best = std::make_pair(modified, path);
    }
  }
  if (!best) return std::nullopt;
  return best->second;
}

std::optional<TestSummary> parse_trx_content(std::string_view content) {
  enum class CaptureField {
    Message,
    StackTrace,
  };

  const XmlReader reader = xml_reader(content);
  TestSummary summary;
  bool saw_test_run = false;
  bool in_failed_result = false;
  bool in_error_info = false;
  std::string failed_test_name;
  std::string message_buf;
  std::string stack_buf;
  std::optional<CaptureField> capture_field;

  const bool clean = for_each_xml_event(reader, [&](const XmlEvent& event) {
    if (event.kind == XmlEvent::Kind::Start) {
      const std::string_view name = event.name;
      if (name == "TestRun") {
        saw_test_run = true;
      } else if (name == "Times") {
        const std::optional<std::string> start = extract_attr_value(event.element, "start");
        const std::optional<std::string> finish = extract_attr_value(event.element, "finish");
        if (start && finish) {
          summary.duration_text = parse_trx_duration(*start, *finish);
        }
      } else if (name == "Counters") {
        summary.total = parse_usize_attr(event.element, "total");
        summary.passed = parse_usize_attr(event.element, "passed");
        summary.failed = parse_usize_attr(event.element, "failed");
      } else if (name == "UnitTestResult") {
        const std::string outcome = extract_attr_value(event.element, "outcome").value_or("Unknown");

        if (outcome == "Failed") {
          in_failed_result = true;
          in_error_info = false;
          capture_field = std::nullopt;
          message_buf.clear();
          stack_buf.clear();
          if (std::optional<std::string> test_name =
                  extract_attr_value(event.element, "testName")) {
            failed_test_name = terminal_text(*test_name);
          } else {
            failed_test_name = "unknown";
          }
        }
        // The self-closing `<UnitTestResult .../>` quick-xml reported as `Event::Empty`
        // has no body at all, so its `End` arm adds the name-only entry: that arm is
        // driven by the `End` event the walk emits right after this one.
      } else if (name == "ErrorInfo" && in_failed_result) {
        in_error_info = true;
      } else if (name == "Message" && in_failed_result && in_error_info) {
        capture_field = CaptureField::Message;
        message_buf.clear();
      } else if (name == "StackTrace" && in_failed_result && in_error_info) {
        capture_field = CaptureField::StackTrace;
        stack_buf.clear();
      }
    } else if (event.kind == XmlEvent::Kind::Text || event.kind == XmlEvent::Kind::CData ||
               event.kind == XmlEvent::Kind::GeneralRef) {
      if (capture_field == CaptureField::Message) {
        push_content(event, message_buf);
      } else if (capture_field == CaptureField::StackTrace) {
        push_content(event, stack_buf);
      }
    } else if (event.kind == XmlEvent::Kind::End) {
      const std::string_view name = event.name;
      if (name == "Message" || name == "StackTrace") {
        capture_field = std::nullopt;
      } else if (name == "ErrorInfo") {
        in_error_info = false;
      } else if (name == "UnitTestResult" && in_failed_result) {
        std::vector<std::string> details;

        const std::string message = terminal_text(message_buf);
        const std::string_view message_trimmed = rtk::str::trim(message);
        if (!message_trimmed.empty()) {
          details.push_back(std::string(message_trimmed));
        }

        const std::string stack = terminal_text(stack_buf);
        const std::string_view stack_trimmed = rtk::str::trim(stack);
        if (!stack_trimmed.empty()) {
          std::vector<std::string_view> stack_lines = rtk::str::lines(stack_trimmed);
          if (stack_lines.size() > 3) stack_lines.resize(3);
          if (!stack_lines.empty()) {
            details.push_back(rtk::str::join(stack_lines, "\n"));
          }
        }

        summary.failed_tests.push_back(FailedTest{
            failed_test_name,
            std::move(details),
        });

        in_failed_result = false;
        in_error_info = false;
        capture_field = std::nullopt;
        message_buf.clear();
        stack_buf.clear();
      }
    }
    return true;
  });
  if (!clean) return std::nullopt;

  if (!saw_test_run) {
    return std::nullopt;
  }

  // Calculate skipped from counters if available
  if (summary.total > 0) {
    const size_t counted = summary.passed + summary.failed;
    summary.skipped = summary.total > counted ? summary.total - counted : 0;
  }

  // Set project count to at least 1 if there were any tests
  if (summary.total > 0) {
    summary.project_count = 1;
  }

  return summary;
}

std::optional<std::pair<rtk::chrono::DateTime, rtk::chrono::DateTime>> parse_trx_time_bounds(
    std::string_view content) {
  const XmlReader reader = xml_reader(content);

  std::optional<std::pair<rtk::chrono::DateTime, rtk::chrono::DateTime>> bounds;
  // The Rust loop `break`s on a `Times` element whose attributes do not parse, which
  // returns `None` — unlike an `Err` from the reader, which also returns `None`. Both
  // stop the walk, so one flag records that the stop was the loop's own and not a parse
  // failure: `for_each_xml_event`'s return value is false for either.
  bool stopped_on_times = false;
  const bool clean = for_each_xml_event(reader, [&](const XmlEvent& event) {
    if (event.kind != XmlEvent::Kind::Start && event.kind != XmlEvent::Kind::Empty) {
      return true;
    }
    if (event.name != "Times") {
      return true;
    }
    // From here on the loop leaves: whether the attributes parse or not, the Rust code
    // returns the `Option` it has, so this is a stop, not a parse failure.
    stopped_on_times = true;

    const std::optional<std::string> start = extract_attr_value(event.element, "start");
    if (!start) return false;
    const std::optional<std::string> finish = extract_attr_value(event.element, "finish");
    if (!finish) return false;
    const std::optional<rtk::chrono::DateTime> start_dt =
        rtk::chrono::DateTime::parse_from_rfc3339(*start);
    if (!start_dt) return false;
    const std::optional<rtk::chrono::DateTime> finish_dt =
        rtk::chrono::DateTime::parse_from_rfc3339(*finish);
    if (!finish_dt) return false;
    bounds = std::make_pair(*start_dt, *finish_dt);
    return false;
  });
  if (!clean && !stopped_on_times) return std::nullopt;

  return bounds;
}

}  // namespace detail

}  // namespace rtk::cmds::dotnet::dotnet_trx
