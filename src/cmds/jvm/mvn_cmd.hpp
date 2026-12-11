// Port of src/cmds/jvm/mvn_cmd.rs — Apache Maven filter: Surefire/Failsafe block collapse,
// compile error/warning dedup, package/install pipeline with mode-toggle.
//
// `MvnRoute::Filtered(MvnPhase)` is an enum with data in Rust; C++ spells it as a tagged class
// whose static functions carry the Rust variant names, as `RunMode`/`FilterMode` do.
#pragma once

#include "compat/process.hpp"
#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/truncate.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rtk::cmds::jvm::mvn_cmd {

/// Cap on emitted failing test-class blocks and `[ERROR] Failures:` summary
/// entries — test-failure cap class, same binding as pytest/rspec/rake/runner.
inline constexpr size_t MAX_MVN_FAILING_CLASSES = rtk::core::truncate::CAP_WARNINGS;

/// Hard cap on [`Lanes`] growth. Real reactors have a bounded module count
/// (dozens, not thousands); 256 is generous headroom above any real build.
/// Invariant: `Lanes::route`'s linear scan is O(`MAX_LANES`), never
/// O(distinct tags seen) — once the cap is hit, no further tag mints a new
/// lane, so neither the lane count nor the per-line scan can grow with a
/// pathological input (e.g. thousands of uniquely-tagged log lines).
inline constexpr size_t MAX_LANES = 256;

/// `pub enum MvnPhase` — `Test`, `Compile`, `Package`, `Passthrough`.
enum class MvnPhase {
  Test,         // test, integration-test (Failsafe = Surefire shape)
  Compile,      // compile, test-compile
  Package,      // package, install, verify, deploy
  Passthrough,  // clean, site, plugin goals, version/help, empty
};

/// The last goal decides the filter (`clean install` is a package build). Empty,
/// plugin-form (`:`), or `clean`/`site` → Passthrough.
MvnPhase detect_phase(const std::vector<std::string>& args);

/// Buffered single-pass filter for `mvn test` / `mvn integration-test`.
std::string filter_surefire(std::string_view raw, bool daemon);

/// Buffered single-pass filter for `mvn compile` / `test-compile`.
std::string filter_compile(std::string_view raw, bool daemon);

/// Buffered single-pass filter for `mvn package`/`install`/`verify`/`deploy`.
std::string filter_package(std::string_view raw, bool daemon);

/// Filter for `mvn -q` invocations.
std::string filter_quiet(std::string_view raw, bool daemon);

/// `pub fn run` — `rtk mvn`.
rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose);

/// `rtk mvnd` — Maven Daemon.
rtk::Result<int32_t> run_daemon(const std::vector<std::string>& args, uint8_t verbose);

namespace detail {

// test-visible: private in Rust
/// Maven's grammar. Its CLI is Apache commons-cli, whose short options are whole
/// multi-character words (`-pl`, `-gs`, `-amd`) that never cluster, so each option is one
/// atomic flag under both its names. The value-taking ones are those `mvn --help` (3.9.16)
/// declares `<arg>`.
const rtk::core::arg_tokenizer::Grammar& MVN_GRAMMAR();

// test-visible: private in Rust
/// `[INFO] Running com.example.app.FooTest`
const rtk::Regex& RUNNING();

// test-visible: private in Rust
/// Surefire/Failsafe per-class close line. Captures `Failures` and `Errors`.
const rtk::Regex& CLOSE();

// test-visible: private in Rust
/// Surefire/Failsafe plugin execution banner specifically.
const rtk::Regex& TEST_PLUGIN_BANNER();

// test-visible: private in Rust
/// Compile-error coordinate substring to strip when deduping warnings/errors.
const rtk::Regex& FILE_COORD();

// test-visible: private in Rust
/// Whether `core` is a genuine Maven/mvnd module-establishing line.
bool is_lane_opener(std::string_view core);

// test-visible: private in Rust
/// Which filter, if any, wraps a run. `Raw` is unfiltered passthrough.
struct MvnRoute {
  enum class Tag {
    Raw,
    Quiet,
    Filtered,
  };

  static MvnRoute Raw() { return MvnRoute(Tag::Raw, MvnPhase::Passthrough); }
  static MvnRoute Quiet() { return MvnRoute(Tag::Quiet, MvnPhase::Passthrough); }
  static MvnRoute Filtered(MvnPhase phase) { return MvnRoute(Tag::Filtered, phase); }

  Tag tag() const { return tag_; }
  /// The payload of `Filtered`; `MvnPhase::Passthrough` for another variant.
  MvnPhase phase() const { return phase_; }

  bool operator==(const MvnRoute& other) const {
    return tag_ == other.tag_ && phase_ == other.phase_;
  }

 private:
  MvnRoute(Tag tag, MvnPhase phase) : tag_(tag), phase_(phase) {}
  Tag tag_;
  MvnPhase phase_;
};

// test-visible: private in Rust
std::vector<std::string_view> goals(const std::vector<std::string>& args);

// test-visible: private in Rust
MvnRoute route(const std::vector<std::string>& args);

// test-visible: private in Rust
bool is_quiet(const std::vector<std::string>& args);

// test-visible: private in Rust
std::string mvn_binary(bool daemon);

// test-visible: private in Rust
rtk::Command new_mvn_command(const std::vector<std::string>& args, bool daemon);

// test-visible: private in Rust
/// Module tags are artifactIds — non-empty and whitespace-free — so a bracketed
/// fragment that holds whitespace, or that is itself a log level, is left alone.
std::string_view strip_module_tag(std::string_view line, bool daemon);

// test-visible: private in Rust
std::pair<std::optional<std::string_view>, std::string_view> split_lane(std::string_view line,
                                                                       bool daemon);

// test-visible: private in Rust
bool is_log_level(std::string_view tag);

// test-visible: private in Rust
/// `Consumed`, `FailingClose { running, lines, close }`, `Passthrough`.
struct SurefireStep {
  enum class Tag {
    /// Inner machine consumed the line; outer loop should `continue;`.
    Consumed,
    /// A CLOSE line with `Failures > 0` or `Errors > 0` was reached. Outer
    /// loop decides whether to commit (via [`SurefireBlock::commit_failing`]).
    FailingClose,
    /// Inner machine did not handle the line; outer loop applies its own
    /// outside-block keep logic.
    Passthrough,
  };

  Tag tag = Tag::Passthrough;
  std::optional<std::string_view> running{};
  std::vector<std::string_view> lines{};
  std::string_view close{};
};

// test-visible: private in Rust
/// Shared state machine driving the inner Surefire block + failure-trail
/// behaviour for `filter_surefire` and `filter_package`.
struct SurefireBlock {
  std::vector<std::string_view> block_lines;
  std::optional<std::string_view> block_running;
  bool in_block = false;
  bool failure_trail = false;
  /// When set together with `failure_trail`, consumes the trail (per-test
  /// `<<< FAILURE!` subline, exception, user frames) without writing it to
  /// `out`. Used when the caller capped a failing block via `drop_failing`.
  bool drop_trail = false;
  /// Set when a trail ends at a blank line; holds the `drop_trail` value so
  /// the next per-test subline of the same class re-enters the trail with
  /// the same keep/drop decision.
  std::optional<bool> trail_rearm;

  static SurefireBlock new_();

  SurefireStep step(std::string_view line, std::string_view core, bool keyed, bool is_root,
                    std::string& out);

  void drop_failing();

  void commit_failing(std::string& out, std::optional<std::string_view> running,
                      const std::vector<std::string_view>& lines, std::string_view close);

  void finish(std::string& out);

  void flush_open_block_as_keep(std::string& out);
};

// test-visible: private in Rust
/// Per-module filter state for parallel reactors.
struct SurefireLane {
  SurefireBlock block{};
  bool keep_continuation = false;
  bool in_summary = false;
  /// Entries dropped (cap exceeded) while *this* lane's failures summary
  /// was open, not yet reported in a `… +N more failures` tail.
  size_t dropped = 0;

  static SurefireLane new_();
};

// test-visible: private in Rust
/// The set of per-module lanes plus the "hot" lane raw lines fall back to
/// when no block, trail, or armed continuation exists anywhere.
struct Lanes {
  std::vector<std::pair<std::string_view, SurefireLane>> lanes;
  size_t hot = 0;

  static Lanes new_();

  SurefireLane& get(size_t idx);

  /// Lane index for a line, plus whether it was routed *by its own key*
  /// (`true`) or fell back to ownership rules (`false`).
  std::optional<std::pair<size_t, bool>> route(std::optional<std::string_view> key,
                                               std::string_view core);

  std::optional<size_t> raw_owner() const;

  /// Index of the root (untagged, `""`) lane — always 0, by construction of
  /// [`Lanes::new`]; never reassigned since lanes are only ever appended.
  static constexpr size_t ROOT_LANE = 0;

  /// End-of-stream flush of every lane's block machine, in lane order.
  void finish(std::string& out);

  /// End-of-stream flush of every lane's own pending failures-summary
  /// `dropped` count.
  void finish_summaries(std::string& out);
};

// test-visible: private in Rust
/// Reactor-wide cap on emitted failing test classes, with the
/// `… +N more failing test classes` tail.
struct FailingClassCap {
  size_t cap = 0;
  size_t emitted = 0;
  size_t dropped = 0;

  static FailingClassCap new_(size_t cap);
  /// `true` when the next failing class still fits under the cap.
  bool admit();
  void finish(std::string& out) const;
};

// test-visible: private in Rust
/// `[ERROR] Failures:` summary block cap.
struct FailuresSummaryCap {
  size_t cap = 0;
  size_t emitted = 0;
  /// `false` for plain `mvn`: every header resets unconditionally. `true` for mvnd:
  /// resets only at a plugin-banner phase transition.
  bool daemon = false;
  /// mvnd only: the plugin family (`surefire` / `failsafe`) captured from the most recent
  /// test-plugin banner. `None` until the first banner is seen.
  std::optional<std::string> phase;

  static FailuresSummaryCap new_(size_t cap, bool daemon);
  bool handle_entry(bool in_summary, size_t& dropped, std::string_view core,
                    std::string_view line, std::string& out);
  void handle_header(std::string_view line, bool& in_summary, size_t& dropped);
  void observe_plugin_banner(std::string_view family);
  void handle_aggregate(std::string_view line, size_t& dropped, std::string& out,
                        bool& in_summary);
};

// test-visible: private in Rust
/// Shared per-line front half of `filter_surefire_with_cap` and
/// `filter_package_with_cap`.
std::optional<std::tuple<size_t, std::string_view, bool>> drive_surefire_line(
    Lanes& lanes, std::string_view line, FailingClassCap& classes,
    FailuresSummaryCap& summary, bool daemon, std::string& out);

// test-visible: private in Rust
std::string filter_surefire_with_cap(std::string_view raw, size_t cap, bool daemon);

// test-visible: private in Rust
std::string filter_package_with_cap(std::string_view raw, size_t cap, bool daemon);

}  // namespace detail
}  // namespace rtk::cmds::jvm::mvn_cmd
