// Parses .trx test result files (Visual Studio XML format) into compact summaries.
//
// Mapping notes — quick-xml to pugixml:
//  * quick-xml is an event (pull) parser; pugixml is a DOM parser. Both walkers below
//    were state machines over the event stream, so the stream is kept: `xml_reader`
//    parses the document once and `for_each_xml_event` replays it in quick-xml's event
//    order (Start, the children in document order, End), and the `match
//    e.local_name()` arms are unchanged. That is the shape pugixml forces: a reader
//    cannot be pulled from, so the "reader" is a parsed document plus a walk, and the
//    event carries the pugixml node so `extract_attr_value` can still read attributes.
//  * pugixml does not record whether a tag was written `<b/>` or `<b></b>`, so every
//    element is walked as `Start`, children, `End`. quick-xml's separate `Empty` arm in
//    `parse_trx_content` becomes the `Start`+`End` pair for the same tag, whose body is
//    the `End` arm's — the same `FailedTest` results, as the two arms compute it.
//  * The document is parsed with normalization switched OFF
//    (`parse_cdata | parse_ws_pcdata`): pugixml's `parse_escapes` drops `&#0;` where
//    quick-xml keeps it as written, and it also resolves attribute references, which
//    quick-xml's `normalized_value` may reject. Both transformations are done by hand
//    (`push_content`, `extract_attr_value`) with quick-xml's rules over the same bytes.
//  * `Reader::read_event`'s `Err` arm has no pugixml equivalent: pugixml reports one
//    result after parsing the whole document and keeps the tree it managed to build.
//    `for_each_xml_event` returns false for that case (Rust's `Err(_)`); the events
//    produced before the failure are still visited, as the reader had already produced
//    them. Callers that returned `None` on `Err(_)` do the same here.
//  * `chrono::DateTime<FixedOffset>` is `rtk::chrono::DateTime` (compat/time.hpp);
//    `signed_duration_since(..).num_milliseconds()` is `signed_millis_since`.
//  * `terminal_text`, `extract_attr_value`, `parse_usize_attr`, `parse_trx_duration` and
//    `format_duration_between` are private in Rust and no test reaches them, so they stay
//    in the `.cpp`.
//  * `parse_trx_content`, `parse_trx_time_bounds` and `find_recent_trx_in_dir` are private
//    but the test module calls them: `namespace detail`.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"
#include "compat/time.hpp"

#include "cmds/dotnet/binlog.hpp"

#include <pugixml.hpp>

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rtk::cmds::dotnet::dotnet_trx {

using binlog::FailedTest;
using binlog::TestSummary;

/// One event of the document, in the order quick-xml's reader emits them.
struct XmlEvent {
  /// quick-xml's `Event` variants this reader produces. `Empty` is never emitted:
  /// pugixml cannot tell it from `Start`+`End` (see the header comment).
  enum class Kind { Start, Empty, Text, CData, GeneralRef, End };
  Kind kind = Kind::Start;
  /// `e.local_name()`: the tag name with any namespace prefix stripped.
  std::string_view name;
  /// `text.xml10_content()`/`cdata.xml10_content()` replace this with the normalized
  /// form; `Text`/`CData` carry the characters as written, `GeneralRef` the reference
  /// between `&` and `;`.
  std::string_view content;
  /// The element a `Start`/`Empty` event stands for, for `extract_attr_value`. Null for
  /// every other kind.
  pugi::xml_node element;
};

/// What `xml_reader` hands back: the parsed document and how the parse ended.
struct XmlReader {
  pugi::xml_document document;
  pugi::xml_parse_result result;
};

/// A reader for the XML files dotnet tooling and hand edits produce, shared with the
/// MSBuild property scan. A bare `&` in text is read as text: ill-formed, but common
/// enough in third-party TRX writers and edited project files that rejecting it would
/// discard a whole file over one character.
///
/// quick-xml's `Reader::from_str(content)` with `allow_dangling_amp = true`: every
/// normalization pugixml would do on its own is switched off, because [`push_content`]
/// and the attribute reader do it with quick-xml's rules instead.
XmlReader xml_reader(std::string_view content);

/// Replays `reader` in quick-xml's event order. `visit` returns false to stop, as `break`
/// does. Returns true when the document parsed cleanly, false when pugixml stopped at a
/// malformed construct — Rust's `Err(_)` arm.
bool for_each_xml_event(const XmlReader& reader,
                        const std::function<bool(const XmlEvent&)>& visit);

/// Appends the character data `event` carries. Text and CDATA come with XML 1.0 line
/// endings; a reference is resolved, or kept as written when it is not a valid character
/// (`&#0;`) or names an entity declared in a DTD, which this reader does not load. A
/// resolved reference can be any character, controls included: text bound for the
/// terminal goes through [`terminal_text`].
void push_content(const XmlEvent& event, std::string& out);

/// Parse TRX (Visual Studio Test Results) file to extract test summary.
/// Returns None if the file doesn't exist or isn't a valid TRX file.
std::optional<TestSummary> parse_trx_file(const rtk::Path& path);

std::optional<TestSummary> parse_trx_file_since(const rtk::Path& path, rtk::SystemTime since);

std::optional<TestSummary> parse_trx_files_in_dir(const rtk::Path& dir);

std::optional<TestSummary> parse_trx_files_in_dir_since(const rtk::Path& dir,
                                                        std::optional<rtk::SystemTime> since);

std::optional<rtk::PathBuf> find_recent_trx_in_testresults();

// ---------------------------------------------------------------------------
// Test-visible private items (`#[cfg(test)] mod tests` reaches these)
// ---------------------------------------------------------------------------

namespace detail {

// test-visible: private in Rust
std::optional<rtk::PathBuf> find_recent_trx_in_dir(const rtk::Path& dir);

// test-visible: private in Rust
std::optional<TestSummary> parse_trx_content(std::string_view content);

// test-visible: private in Rust
std::optional<std::pair<rtk::chrono::DateTime, rtk::chrono::DateTime>> parse_trx_time_bounds(
    std::string_view content);

}  // namespace detail

}  // namespace rtk::cmds::dotnet::dotnet_trx
