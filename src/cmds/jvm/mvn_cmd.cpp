// Port of src/cmds/jvm/mvn_cmd.rs.
#include "cmds/jvm/mvn_cmd.hpp"

#include "compat/path.hpp"
#include "compat/process.hpp"
#include "compat/regex.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/runner.hpp"
#include "core/shell.hpp"
#include "core/truncate.hpp"
#include "core/utils.hpp"

#include <fmt/format.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rtk::cmds::jvm::mvn_cmd {

namespace {

// ── Shared regex patterns ────────────────────────────────────────────────────

/// Genuine mvnd module opener shape for `Running`: Surefire emits `"Running "
/// " + clazz.getName()` — a single whitespace-free dotted FQCN, never
/// whitespace (a Java class name cannot contain a space). Confirmed against
/// all 22 `Running` lines across all 16 real fixtures. Used only in
/// [`is_lane_opener`] to narrow the never-seen-tag admission case; every
/// other `RUNNING` call site (block open/reset) is untouched — an app log
/// merely shaped `[main] [INFO] Running the widget pipeline` (multi-word
/// argument) no longer qualifies as a lane opener.
const rtk::Regex& RUNNING_MODULE_HEADER() {
  static const rtk::Regex re(R"(^\[INFO\] Running \S+\s*$)");
  return re;
}

/// Final BUILD footer.
const rtk::Regex& BUILD_FOOT() {
  static const rtk::Regex re(R"(^\[(?:INFO|ERROR)\] BUILD (?:SUCCESS|FAILURE)$)");
  return re;
}

/// `[INFO] Results:` separator before the aggregate.
const rtk::Regex& RESULTS() {
  static const rtk::Regex re(R"(^\[INFO\] Results:\s*$)");
  return re;
}

/// Aggregate counts line (no `Time elapsed`, no ` - in `).
const rtk::Regex& AGG() {
  static const rtk::Regex re(
      R"(^\[(?:INFO|ERROR)\] Tests run: \d+, Failures: \d+, Errors: \d+, Skipped: \d+\s*$)");
  return re;
}

/// Plugin banner line: `[INFO] --- plugin:goal (id) @ module ---`.
const rtk::Regex& PLUGIN_BANNER() {
  static const rtk::Regex re(R"(^\[INFO\] --- .* @ .* ---$)");
  return re;
}

/// A genuine mvnd reactor module header: `Building <name> <version>
/// [n/m]` — the trailing `[n/m]` reactor-position counter is what a real
/// module's own `Building` line always carries (confirmed against
/// `mvnd_reactor_pass_raw.txt` / `mvnd_reactor_fail_raw.txt`) and an app log
/// coincidentally shaped `[pool-1] [INFO] Building segment N of the data
/// pipeline` never does.
const rtk::Regex& BUILDING_MODULE_HEADER() {
  static const rtk::Regex re(R"(^\[INFO\] Building .*\[\d+/\d+\]\s*$)");
  return re;
}

/// Module banner with project name in brackets.
const rtk::Regex& MODULE_BANNER() {
  static const rtk::Regex re(R"(^\[INFO\] -+< .+ >-+$)");
  return re;
}

/// Reactor summary header that opens the per-module pass/fail block at
/// the end of a multi-module build.
const rtk::Regex& REACTOR_SUMMARY() {
  static const rtk::Regex re(R"(^\[INFO\] Reactor Summary for )");
  return re;
}

// ── Argument grammar ────────────────────────────────────────────────────────

inline constexpr std::string_view PROFILE_NAMES[] = {"P", "activate-profiles"};
inline constexpr std::string_view BUILDER_NAMES[] = {"b", "builder"};
inline constexpr std::string_view COLOR_NAMES[] = {"color"};
inline constexpr std::string_view DEFINE_NAMES[] = {"D", "define"};
inline constexpr std::string_view EMP_NAMES[] = {"emp", "encrypt-master-password"};
inline constexpr std::string_view EP_NAMES[] = {"ep", "encrypt-password"};
inline constexpr std::string_view FILE_NAMES[] = {"f", "file"};
inline constexpr std::string_view GS_NAMES[] = {"gs", "global-settings"};
inline constexpr std::string_view GT_NAMES[] = {"gt", "global-toolchains"};
inline constexpr std::string_view LOG_FILE_NAMES[] = {"l", "log-file"};
inline constexpr std::string_view PL_NAMES[] = {"pl", "projects"};
inline constexpr std::string_view RF_NAMES[] = {"rf", "resume-from"};
inline constexpr std::string_view SETTINGS_NAMES[] = {"s", "settings"};
inline constexpr std::string_view THREADS_NAMES[] = {"T", "threads"};
inline constexpr std::string_view TOOLCHAINS_NAMES[] = {"t", "toolchains"};

/// Maven's grammar. Its CLI is Apache commons-cli, whose short options are whole
/// multi-character words (`-pl`, `-gs`, `-amd`) that never cluster, so each option is one
/// atomic flag under both its names. The value-taking ones are those `mvn --help` (3.9.16)
/// declares `<arg>`.
/// One named array per `&[Flag]` of the Rust grammar's single table.
inline constexpr rtk::core::arg_tokenizer::Flag MVN_FLAGS[] = {
    rtk::core::arg_tokenizer::Flag::atomic(PROFILE_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(BUILDER_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(COLOR_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(DEFINE_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(EMP_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(EP_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(FILE_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(GS_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(GT_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(LOG_FILE_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(PL_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(RF_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(SETTINGS_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(THREADS_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
    rtk::core::arg_tokenizer::Flag::atomic(TOOLCHAINS_NAMES).takes(
        rtk::core::arg_tokenizer::ValueSpec::value()),
};

/// The grammar's list of tables: one, holding [`MVN_FLAGS`].
inline constexpr rtk::core::arg_tokenizer::FlagTable MVN_TABLES[] = {MVN_FLAGS};

std::vector<rtk::core::arg_tokenizer::Token> mvn_tokens(const std::vector<std::string>& args) {
  return rtk::core::arg_tokenizer::tokenize_grammar(args, detail::MVN_GRAMMAR());
}

/// True if any of `names` (Maven's long and short spelling of one option) is set.
bool has_option(const std::vector<std::string>& args,
                const std::vector<std::string_view>& names) {
  const std::vector<rtk::core::arg_tokenizer::Token> tokens = mvn_tokens(args);
  const std::span<const rtk::core::arg_tokenizer::Token> scoped =
      rtk::core::arg_tokenizer::before_dashdash(tokens);
  for (std::string_view name : names) {
    if (rtk::core::arg_tokenizer::has_flag(scoped, detail::MVN_GRAMMAR(), name)) {
      return true;
    }
  }
  return false;
}

// ── Stack-frame deny-list ────────────────────────────────────────────────────

/// Boilerplate `[ERROR]` lines Maven emits after `Failed to execute goal` —
/// pure noise pointing at log files and help URLs, no signal for the user/LLM.
/// Deliberately excludes `[ERROR] After correcting the problems` and
/// `[ERROR]   mvn <args> -rf :…` (the resume hint is actionable signal for a
/// multi-module build) and `[ERROR] Failed to execute goal` (signal).
constexpr std::string_view BOILER_PREFIXES[] = {
    "[ERROR] See ", "[ERROR] -> [Help", "[ERROR] To see the full stack trace",
    "[ERROR] Re-run Maven", "[ERROR] For more information", "[ERROR] [Help",
};

/// Post-failure help boilerplate, plus the bare `[ERROR]` divider lines Maven
/// emits between boilerplate blocks (same drop rules as `filter_quiet`).
bool is_boilerplate(std::string_view line) {
  for (std::string_view p : BOILER_PREFIXES) {
    if (rtk::str::starts_with(line, p)) {
      return true;
    }
  }
  return rtk::str::trim_end(line) == "[ERROR]";
}

/// Blank separator line as emitted by both binaries: plain `mvn` writes a
/// truly empty line between a Surefire failure trail and the next section;
/// `mvnd` routes everything through the daemon logger, which prefixes even
/// blank lines with `[INFO] ` (see `mvnd_test_fail_raw.txt`). Both terminate
/// (or bridge, in the re-arm state) a failure trail.
bool is_blank_separator(std::string_view line) {
  return line.empty() || rtk::str::trim_end(line) == "[INFO]";
}

/// `[ERROR] FQN.method -- Time elapsed: 0.030 s <<< FAILURE!` (or `<<< ERROR!`).
/// Distinguished from CLOSE by call position: only consulted when
/// `in_block == false` (CLOSE only occurs while a block is open). A
/// CLOSE-shaped line outside a block would match too — acceptable: the
/// disarm-on-take guard limits the effect to one stray line.
/// Note: the `[ERROR]   Class.test:25 …` failures-summary entries (3-space
/// indent, no `<<<` marker) do NOT match.
bool is_per_test_subline(std::string_view line) {
  return rtk::str::starts_with(line, "[ERROR] ") &&
         (rtk::str::contains(line, "<<< FAILURE!") || rtk::str::contains(line, "<<< ERROR!"));
}

// ── English-footer guard ────────────────────────────────────────────────────

bool has_english_footer(std::string_view stripped) {
  for (std::string_view l : rtk::str::lines(stripped)) {
    const std::string_view t = rtk::str::trim(l);
    if (rtk::str::ends_with(t, " BUILD SUCCESS") || rtk::str::ends_with(t, " BUILD FAILURE")) {
      return true;
    }
  }
  return false;
}

/// Multi-module reactor summary keeper. Reads `in_reactor_summary` and toggles
/// it on `[INFO] Reactor Summary for …` (enter) and `BUILD SUCCESS`/`BUILD
/// FAILURE` (exit). Returns `true` for every line while the flag is set so the
/// per-module status rows (`[INFO] foo ...... SUCCESS [  1.234 s]`, plain
/// `[INFO]` separators inside the summary, etc.) survive. Returns `false`
/// otherwise — the caller's outside-block keep-list still applies.
///
/// Designed to be called **before** `keep_outside_block` so the `BUILD_FOOT`
/// clears-flag side effect always runs regardless of `||` short-circuit.
bool reactor_summary_keep(std::string_view line, bool& in_reactor_summary) {
  if (REACTOR_SUMMARY().is_match(line)) {
    in_reactor_summary = true;
    return true;
  }
  if (BUILD_FOOT().is_match(line)) {
    in_reactor_summary = false;
    return false;
  }
  return in_reactor_summary;
}

/// `gate_building` narrows the `[INFO] Building ` keeper to
/// [`BUILDING_MODULE_HEADER`]'s reactor-numbered `[n/m]` shape. Callers pass
/// `daemon && is_tag_prefixed(line, core)`: a line that arrived under a
/// module tag can never be plain `mvn`'s own single-module `Building` header,
/// so requiring the real shape there rejects `[pool-1] [INFO] Building
/// segment N of the data pipeline` app logs while leaving untagged headers
/// (plain `mvn`, and mvnd's own unprefixed output) on the unconditional
/// check. `Building war:`/`jar:`/`ear:` are artifact-packaging lines, a
/// different shape entirely, and are never gated.
bool is_tag_prefixed(std::string_view line, std::string_view core) {
  return core.size() != line.size();
}

bool keep_outside_block(std::string_view line, bool gate_building) {
  // Help boilerplate must be rejected before the `[ERROR]` catch-all below
  // (non-quiet parity with `filter_quiet`'s boilerplate stripping).
  if (is_boilerplate(line)) {
    return false;
  }
  return RESULTS().is_match(line) || AGG().is_match(line) || BUILD_FOOT().is_match(line) ||
         MODULE_BANNER().is_match(line) ||
         rtk::str::starts_with(line, "[INFO] Total time:") ||
         rtk::str::starts_with(line, "[INFO] Finished at:") ||
         (rtk::str::starts_with(line, "[INFO] Building ") &&
          (!gate_building || BUILDING_MODULE_HEADER().is_match(line))) ||
         rtk::str::starts_with(line, "[INFO] Scanning ") ||
         rtk::str::starts_with(line, "[INFO] Installing ") ||
         rtk::str::starts_with(line, "[ERROR] Failures:") ||
         rtk::str::starts_with(line, "[ERROR] Errors:") ||
         (rtk::str::starts_with(line, "[ERROR]") &&
          !rtk::str::starts_with(line, "[ERROR] Tests run:")) ||
         rtk::str::starts_with(line, "[INFO] Building war:") ||
         rtk::str::starts_with(line, "[INFO] Building jar:") ||
         rtk::str::starts_with(line, "[INFO] Building ear:");
}

}  // namespace

namespace detail {

const rtk::core::arg_tokenizer::Grammar& MVN_GRAMMAR() {
  static const rtk::core::arg_tokenizer::Grammar grammar =
      rtk::core::arg_tokenizer::Grammar::new_(
          rtk::core::arg_tokenizer::Dialect::CommonsCli,
          rtk::cmds::jvm::mvn_cmd::MVN_TABLES);
  return grammar;
}

// The private helpers Rust's module scope holds; C++ keeps them in the file's anonymous
// namespace, so `detail` reaches them through the module namespace.
using rtk::cmds::jvm::mvn_cmd::is_blank_separator;
using rtk::cmds::jvm::mvn_cmd::is_boilerplate;
using rtk::cmds::jvm::mvn_cmd::is_per_test_subline;
using rtk::cmds::jvm::mvn_cmd::is_tag_prefixed;
using rtk::cmds::jvm::mvn_cmd::keep_outside_block;
using rtk::cmds::jvm::mvn_cmd::reactor_summary_keep;

// Rust declares these in source order, so `split_lane` calls `lane_rest_level` and the block
// machine calls `is_framework_frame` before their definitions; C++ needs them named first.
std::optional<std::string_view> lane_rest_level(std::string_view rest);
bool is_framework_frame(std::string_view trimmed);

/// `[INFO] Running com.example.app.FooTest`
const rtk::Regex& RUNNING() {
  static const rtk::Regex re(R"(^\[INFO\] Running )");
  return re;
}

/// Surefire/Failsafe per-class close line. Captures `Failures` and `Errors`.
/// Tolerates the optional `<<< FAILURE!` / `<<< ERROR!` marker (3.5.5 emits
/// `<<< FAILURE!` even for errors-only classes — see
/// `mvn_test_multifail_slice_raw.txt`; `ERROR!` accepted defensively for
/// other Surefire versions; failure detection is via the captured counts,
/// not the marker). Separator is `-` (Surefire 2.x) or `--` (Surefire 3.x).
/// Prefix INFO/ERROR/WARNING (3.x emits WARNING for classes with only
/// skipped tests).
const rtk::Regex& CLOSE() {
  static const rtk::Regex re(
      R"(^\[(?:INFO|ERROR|WARNING)\] Tests run: \d+, Failures: (\d+), Errors: (\d+), Skipped: \d+, Time elapsed: [^ ]+ s(?:\s+<<<\s*(?:FAILURE|ERROR)!)?\s+--?\s+in (.+)$)");
  return re;
}

/// Surefire/Failsafe plugin execution banner specifically — captures the
/// *plugin family* (`surefire` or `failsafe`) from
/// `[INFO] --- <plugin>:<version>:<goal> (<execution-id>) @ <module> ---`,
/// so a unit-test → integration-test transition can be detected independent
/// of lane/module identity (see
/// [`FailuresSummaryCap::observe_plugin_banner`]).
///
/// The family is the whole key on purpose: version, goal and execution id
/// are all per-module configuration, so keying on them would make two
/// modules that merely pin different Surefire versions — or name their
/// executions differently — look like separate phases and each collect a
/// fresh budget. Both coordinate spellings normalize to the same family, so
/// `maven-surefire-plugin:2.22.2:test` (Maven ≤3.8 / mvnd 0.x) and
/// `surefire:3.5.5:test` are one phase, not two.
///
/// Deliberately narrower than [`PLUGIN_BANNER`], which matches *any*
/// plugin's banner (`compiler:…`, `resources:…`, `clean:…`, …) — those never
/// open a failures summary and must never trigger a budget reset.
const rtk::Regex& TEST_PLUGIN_BANNER() {
  static const rtk::Regex re(
      R"(^\[INFO\] --- (?:maven-)?(surefire|failsafe)(?:-plugin)?:\S+ \([^)]*\) @ .* ---$)");
  return re;
}

/// Compile-error coordinate substring to strip when deduping warnings/errors.
const rtk::Regex& FILE_COORD() {
  static const rtk::Regex re(R"(/[^:]+\.java:\[\d+,\d+\])");
  return re;
}

// ── Parallel-reactor lanes ──────────────────────────────────────────────────

/// mvnd parallel reactors prefix per-module log lines with `[module] ` while
/// stack traces stay raw and reactor-level lines stay unprefixed — and lines
/// from different modules interleave freely (see
/// `mvnd_reactor_fail_raw.txt`). Classification must therefore happen on the
/// prefix-stripped view, and Surefire block state must be tracked per module.
///
/// Exhaustive contract, in order:
///
/// - `[tag] [LEVEL] …` (tag non-empty and not itself a level, second bracket
///   a genuine level) → `(Some(tag), core)`, lane-keyed. An *empty* tag
///   (`[] [LEVEL] …`) is excluded and falls to the raw case below — `""` is
///   the root lane's reserved key ([`Lanes::new`] seeds it there), so an
///   empty tag would impersonate root-keyed routing and bypass `raw_owner`
///   the same way the non-level-shaped cases below do; mvnd never emits an
///   empty module tag. [`Lanes::route`] resolves the ambiguity using state
///   this function doesn't have: a **never-seen** tag is only admitted as a new
///   lane when its line is also a genuine module-establishing line
///   ([`is_lane_opener`]); otherwise it falls back to ownership rules like a
///   raw line.
/// - `[LEVEL] …` (single bracket, Maven's own unprefixed output — the tag
///   itself is the level, with more content after it) → `(Some(""), line)`,
///   root-keyed.
/// - bare `[LEVEL]` (trailing whitespace tolerated; no `"] "` substring at
///   all — the daemon-prefixed trail terminator, e.g. `[INFO] ` or, once
///   `"] "` is absent, just `[INFO]`) → `(Some(""), line)`, root-keyed.
///   Keeps the root lane's blank-terminator contract (`is_blank_separator`)
///   intact.
/// - any other `[`-leading line (bracket-shaped but neither of the above —
///   e.g. `[boom] weird bracket assertion line`, `[1, 2] != [1, 3]`, or a
///   bare `[1, 2]`/`[boom]` with no `"] "` substring at all — a
///   bracket-leading fragment of a multi-line assertion message, not
///   Maven's own output) → `(None, line)`, raw. `Lanes::raw_owner` decides
///   ownership like any other raw line.
/// - non-bracket-leading line → `(None, line)`, raw (checked first, below).
///
/// `daemon` gates this whole lane layer: plain `mvn` never interleaves module output.
std::pair<std::optional<std::string_view>, std::string_view> split_lane(std::string_view line,
                                                                       bool daemon) {
  if (!daemon) {
    return {std::optional<std::string_view>(std::string_view("")), line};
  }
  if (!rtk::str::starts_with(line, '[')) {
    return {std::nullopt, line};
  }
  if (std::optional<size_t> end = rtk::str::find(line, "] ")) {
    const std::string_view tag = rtk::str::slice(line, 1, *end);
    const std::string_view rest = rtk::str::slice(line, *end + 2, line.size());
    if (tag.empty()) {
      // `""` is the root lane's reserved key (`Lanes::new` seeds it
      // there) — an empty tag would impersonate root-keyed routing
      // and bypass `raw_owner` entirely. mvnd never emits an empty
      // module tag, so `[] [LEVEL] …` is raw, not root-keyed.
      return {std::nullopt, line};
    }
    if (!is_log_level(tag)) {
      if (lane_rest_level(rest).has_value()) {
        return {std::optional<std::string_view>(tag), rest};
      }
      return {std::nullopt, line};
    }
    return {std::optional<std::string_view>(std::string_view("")), line};
  }
  // No "] " substring: root-key only Maven's own bare `[LEVEL]` blank
  // (the daemon-prefixed trail terminator, trailing whitespace tolerated)
  // — everything else `[`-leading with no "] " (e.g. `[1, 2]`, `[boom]`,
  // a bracketed fragment of a multi-line assertion diff) is raw, not
  // Maven's own output, so `Lanes::raw_owner` decides ownership.
  const std::string_view bare = rtk::str::trim_end(line);
  if (std::optional<std::string_view> inner = rtk::str::strip_prefix(bare, '[')) {
    if (std::optional<std::string_view> closed = rtk::str::strip_suffix(*inner, ']');
        closed.has_value() && is_log_level(*closed)) {
      return {std::optional<std::string_view>(std::string_view("")), line};
    }
  }
  return {std::nullopt, line};
}

bool is_log_level(std::string_view tag) {
  return tag == "INFO" || tag == "ERROR" || tag == "WARNING" || tag == "DEBUG" || tag == "FATAL";
}

/// The bracketed tag at the start of `rest`, if it's a real log level —
/// i.e. `rest` looks like `[LEVEL] …` or (the no-trailing-space blank
/// spelling, `[tag] [INFO]` with nothing after) exactly `[LEVEL]`. Used to
/// confirm a candidate lane tag is genuinely followed by a level bracket,
/// not just any `[...]` — both spellings must be recognized so
/// `is_blank_separator`'s `[INFO]`-blank contract holds for a tagged lane
/// regardless of whether the daemon's trailing space survived.
std::optional<std::string_view> lane_rest_level(std::string_view rest) {
  std::optional<std::string_view> stripped = rtk::str::strip_prefix(rest, '[');
  if (!stripped.has_value()) {
    return std::nullopt;
  }
  rest = *stripped;
  std::string_view level;
  if (std::optional<size_t> end = rtk::str::find(rest, "] ")) {
    level = rtk::str::slice(rest, 0, *end);
  } else {
    std::optional<std::string_view> closed = rtk::str::strip_suffix(rest, ']');
    if (!closed.has_value()) {
      return std::nullopt;
    }
    level = *closed;
  }
  if (!is_log_level(level)) {
    return std::nullopt;
  }
  return level;
}

/// Whether `core` (the tag-stripped remainder of a candidate lane-keyed
/// line) is a genuine Maven/mvnd module-establishing line: a test class
/// starting ([`RUNNING_MODULE_HEADER`]), a plugin or module banner, a
/// `Building` line, a per-class result (`CLOSE`), or a genuine compiler
/// diagnostic — a `file.java:[line,col]`-coordinate `[ERROR]` line
/// ([`FILE_COORD`]; compiler errors are always the first line mvnd emits for
/// a module that fails to compile — there is no `RUNNING`/`Building` line
/// first).
///
/// Lane growth itself is bounded by [`MAX_LANES`] regardless, so an
/// adversarial run of uniquely-tagged opener-shaped lines can mint at most
/// that many lanes, keeping `route`'s scan O(`MAX_LANES`) regardless of how
/// many distinct tags the input contains.
bool is_lane_opener(std::string_view core) {
  return RUNNING_MODULE_HEADER().is_match(core) || CLOSE().is_match(core) ||
         MODULE_BANNER().is_match(core) || PLUGIN_BANNER().is_match(core) ||
         BUILDING_MODULE_HEADER().is_match(core) ||
         (rtk::str::starts_with(core, "[ERROR]") && FILE_COORD().is_match(core));
}

// ── Surefire block filter ───────────────────────────────────────────────────

SurefireBlock SurefireBlock::new_() {
  return SurefireBlock{{},
                       std::nullopt,
                       false,
                       false,
                       false,
                       std::nullopt};
}

/// Matching is done on `core` (the module-prefix-stripped view of the
/// line — identical to `line` outside mvnd parallel reactors); `line` is
/// the original, which is what gets buffered and emitted so module
/// identity survives in the output. `keyed` is whether this line was
/// routed by its own module tag (see [`Lanes::route`]) rather than
/// falling back to ownership rules; `is_root` is whether this lane is
/// the root (untagged) lane, the only one plain `mvn` ever uses.
SurefireStep SurefireBlock::step(std::string_view line, std::string_view core, bool keyed,
                                 bool is_root, std::string& out) {
  // PLUGIN_BANNER/RUNNING/CLOSE only mean anything as *this lane's own*
  // state transitions. A fallback-routed line (keyed == false) landed
  // here via raw-line ownership rules, not because it's genuinely
  // this lane's banner/class-start/class-end — treating its core as
  // one anyway (e.g. a lane-cap-overflow module's own `Running`/close
  // line, misrouted to an unrelated lane) would flush or discard that
  // lane's real open block, or open a block that never closes. Not
  // keyed: fall through and treat it as ordinary content instead.
  if (keyed && PLUGIN_BANNER().is_match(core)) {
    return SurefireStep{SurefireStep::Tag::Consumed};
  }

  if (keyed && RUNNING().is_match(core)) {
    if (in_block) {
      flush_open_block_as_keep(out);
    }
    block_lines.clear();
    block_running = line;
    in_block = true;
    failure_trail = false;
    // Load-bearing: a capped multi-failure class followed by a kept
    // class must not re-arm into the new class's trail decision.
    trail_rearm = std::nullopt;
    return SurefireStep{SurefireStep::Tag::Consumed};
  }

  // A `[ERROR] Failures:` / `[ERROR] Errors:` summary header can never
  // legitimately appear while a per-class block is genuinely still
  // open — Maven only emits it after every class in the module has
  // already closed (see `mvnd_reactor_fail_raw.txt`: the last class's
  // own close line always precedes it). If one reaches here anyway —
  // nothing closed the last class explicitly — swallowing it (and the
  // entries/AGG that follow) into `block_lines` would dump the whole
  // summary uncapped at end-of-stream, bypassing `FailuresSummaryCap`
  // entirely. Flush the stale block as keep (the same recovery
  // `RUNNING` already gets, right above) and fall through to
  // `Passthrough` so the header actually reaches the summary-cap
  // machinery.
  if (keyed && in_block &&
      (rtk::str::starts_with(core, "[ERROR] Failures:") ||
       rtk::str::starts_with(core, "[ERROR] Errors:"))) {
    flush_open_block_as_keep(out);
    return SurefireStep{SurefireStep::Tag::Passthrough};
  }

  if (in_block) {
    if (keyed) {
      if (std::optional<rtk::Captures> caps = CLOSE().captures(core)) {
        const bool fail = [&] {
          std::optional<rtk::Match> m = caps->get(1);
          return m.has_value() && m->as_str() != "0";
        }();
        const bool err = [&] {
          std::optional<rtk::Match> m = caps->get(2);
          return m.has_value() && m->as_str() != "0";
        }();
        if (fail || err) {
          SurefireStep result;
          result.tag = SurefireStep::Tag::FailingClose;
          result.lines = std::move(block_lines);
          block_lines = std::vector<std::string_view>();
          result.running = block_running;
          block_running.reset();
          in_block = false;
          result.close = line;
          return result;
        }
        block_lines.clear();
        block_running.reset();
        in_block = false;
        return SurefireStep{SurefireStep::Tag::Consumed};
      }
    }
    block_lines.push_back(line);
    return SurefireStep{SurefireStep::Tag::Consumed};
  }

  if (failure_trail) {
    // Invariant: a trail terminates on a blank line only when that
    // blank is genuinely this lane's own — keyed (a tagged lane's
    // `[tag] [INFO] ` blank, or any other keyed line reaching here)
    // or the root lane (plain `mvn`'s terminator is *always* a raw,
    // unkeyed empty line — mvnd is the only binary that prefixes
    // blanks, so a tagged lane's real terminator is always keyed).
    // A raw blank landing in a *tagged* lane's trail is foreign
    // (another module's stray blank println, or a blank line inside
    // a multi-line assertion message) and must not end the trail —
    // it's just more trail content.
    if (is_blank_separator(core) && (keyed || is_root)) {
      if (!drop_trail) {
        out.push_back('\n');
      }
      // Arm re-entry: a following per-test subline belongs to the
      // same class and must inherit this trail's keep/drop decision.
      trail_rearm = drop_trail;
      failure_trail = false;
      drop_trail = false;
      return SurefireStep{SurefireStep::Tag::Consumed};
    }
    const std::string_view t = rtk::str::trim_start(core);
    if (rtk::str::starts_with(t, "at ") && is_framework_frame(t)) {
      return SurefireStep{SurefireStep::Tag::Consumed};
    }
    if (drop_trail) {
      return SurefireStep{SurefireStep::Tag::Consumed};
    }
    out += line;
    out.push_back('\n');
    return SurefireStep{SurefireStep::Tag::Consumed};
  }

  if (trail_rearm.has_value()) {
    const bool dropped = *trail_rearm;
    if (is_blank_separator(core)) {
      // Tolerate extra blanks between per-test blocks: stay armed,
      // let the blank fall through (outer keep-lists drop it).
      return SurefireStep{SurefireStep::Tag::Passthrough};
    }
    if (keyed) {
      // Only the lane's own keyed lines disarm (load-bearing for
      // the sequential stale-rearm case: `[INFO] Results:` etc.).
      trail_rearm = std::nullopt;
      if (is_per_test_subline(core)) {
        failure_trail = true;
        drop_trail = dropped;
        if (!dropped) {
          out += line;
          out.push_back('\n');
        }
        return SurefireStep{SurefireStep::Tag::Consumed};
      }
      // Keyed non-subline: trail is over; already disarmed — fall
      // through.
    }
    // Raw line: leave the rearm armed. A raw line reached this lane
    // only via the routing fallback; per-test sublines are always
    // keyed, so a raw stray can neither be the re-entry line nor
    // prove the trail is over — letting it disarm would drop (kept
    // class) or leak (capped class) every detail block after it.
  }

  return SurefireStep{SurefireStep::Tag::Passthrough};
}

/// Mark a `FailingClose` as dropped (cap exceeded). The block itself is
/// already extracted by `step()`; this sets `failure_trail` so the
/// post-close trail (per-test subline, exception, user frames) is
/// consumed and silently dropped until the next blank line.
void SurefireBlock::drop_failing() {
  failure_trail = true;
  drop_trail = true;
  // Belt-and-suspenders: a CLOSE can only follow a RUNNING (which
  // already cleared `trail_rearm`), but keep the invariant local too.
  trail_rearm = std::nullopt;
}

/// Commit a `FailingClose` to `out`: writes `running`, then `lines` (with
/// framework frames stripped), then `close`. Enables `failure_trail` so
/// the post-close exception/user-frame trail is preserved.
void SurefireBlock::commit_failing(std::string& out, std::optional<std::string_view> running,
                                   const std::vector<std::string_view>& lines,
                                   std::string_view close) {
  if (running.has_value()) {
    out += *running;
    out.push_back('\n');
  }
  for (std::string_view l : lines) {
    const std::string_view t = rtk::str::trim_start(l);
    if (rtk::str::starts_with(t, "at ") && is_framework_frame(t)) {
      continue;
    }
    out += l;
    out.push_back('\n');
  }
  out += close;
  out.push_back('\n');
  failure_trail = true;
  // Belt-and-suspenders: see `drop_failing`.
  trail_rearm = std::nullopt;
}

/// End-of-stream flush: if a block opened and never closed (truncated
/// output), surface what we have rather than dropping it silently.
void SurefireBlock::finish(std::string& out) {
  if (in_block) {
    flush_open_block_as_keep(out);
  }
}

void SurefireBlock::flush_open_block_as_keep(std::string& out) {
  if (block_running.has_value()) {
    out += *block_running;
    out.push_back('\n');
    block_running.reset();
  }
  for (std::string_view l : block_lines) {
    out += l;
    out.push_back('\n');
  }
  block_lines.clear();
  in_block = false;
}

// ── Failing class cap ───────────────────────────────────────────────────────

FailingClassCap FailingClassCap::new_(size_t cap) {
  FailingClassCap result;
  result.cap = cap;
  result.emitted = 0;
  result.dropped = 0;
  return result;
}

/// `true` when the next failing class still fits under the cap.
bool FailingClassCap::admit() {
  if (emitted < cap) {
    emitted += 1;
    return true;
  }
  dropped += 1;
  return false;
}

void FailingClassCap::finish(std::string& out) const {
  if (dropped > 0) {
    out += fmt::format("\n… +{} more failing test classes\n", dropped);
  }
}

// ── Failures summary cap ────────────────────────────────────────────────────

FailuresSummaryCap FailuresSummaryCap::new_(size_t cap, bool daemon) {
  FailuresSummaryCap result;
  result.cap = cap;
  result.emitted = 0;
  result.daemon = daemon;
  result.phase = std::nullopt;
  return result;
}

/// If `core` is an `[ERROR]   ` entry inside the calling lane's failures
/// summary, write `line` (the original, module prefix included) — or
/// increment `dropped` (the calling lane's own pending-drop count) —
/// and return `true` so the caller skips its own keep-list. Returns
/// `false` otherwise. `emitted` is the only thing that decides
/// keep-vs-drop; `dropped` only tracks *whose* tail reports the drop.
bool FailuresSummaryCap::handle_entry(bool in_summary, size_t& dropped, std::string_view core,
                                      std::string_view line, std::string& out) {
  if (!in_summary || !rtk::str::starts_with(core, "[ERROR]   ")) {
    return false;
  }
  // Per core cap policy, `0` means summary-only: no entries, tail still counts.
  if (emitted < cap) {
    out += line;
    out.push_back('\n');
    emitted += 1;
  } else {
    dropped += 1;
  }
  return true;
}

/// Detect the `[ERROR] Failures:` or `[ERROR] Errors:` header so
/// subsequent `[ERROR]   ` lines get capped — a run whose failures are
/// all thrown exceptions (no assertion failures) gets an `Errors:`-only
/// summary with no `Failures:` header at all, and must be capped the
/// same way. Caller is responsible for writing the header to `out`.
///
/// Plain `mvn` (`!self.daemon`): every header resets `emitted` and the
/// caller's `dropped` unconditionally — base parity, see the struct doc.
/// mvnd: no reset here at all — generation boundaries are driven
/// exclusively by [`FailuresSummaryCap::observe_plugin_banner`]. The
/// `*in_summary` guard above already prevents a mid-block `Errors:`
/// header (Maven can emit `Failures:` then `Errors:` as two sections of
/// one summary) from being treated as a new generation at all.
void FailuresSummaryCap::handle_header(std::string_view line, bool& in_summary,
                                       size_t& dropped) {
  const bool is_header = rtk::str::starts_with(line, "[ERROR] Failures:") ||
                         rtk::str::starts_with(line, "[ERROR] Errors:");
  if (!is_header || in_summary) {
    return;
  }
  in_summary = true;
  if (!daemon) {
    emitted = 0;
    dropped = 0;
  }
}

/// mvnd only (no-op for plain `mvn`): `family` is the plugin family
/// captured from a Surefire/Failsafe banner (see
/// [`TEST_PLUGIN_BANNER`]). Entering a family other than the one
/// currently tracked is a genuine unit → integration phase boundary and
/// starts a fresh reactor-wide budget; every module's banner within one
/// phase carries the same family, so repeated banners across modules
/// never reset, regardless of the versions or execution ids those
/// modules configure.
void FailuresSummaryCap::observe_plugin_banner(std::string_view family) {
  if (!daemon) {
    return;
  }
  if (!phase.has_value() || *phase != family) {
    phase = std::string(family);
    emitted = 0;
  }
}

/// Pre-emit the calling lane's own `… +N more failures` tail (from
/// `dropped`, that lane's own pending-drop count — never another lane's)
/// when the aggregate `[ERROR] Tests run:` line is about to be written,
/// then close this lane's summary and zero its `dropped`. Caller writes
/// the AGG line itself afterwards.
void FailuresSummaryCap::handle_aggregate(std::string_view line, size_t& dropped,
                                          std::string& out, bool& in_summary) {
  if (!in_summary || !AGG().is_match(line)) {
    return;
  }
  if (dropped > 0) {
    out += fmt::format("\n… +{} more failures\n", dropped);
    dropped = 0;
  }
  in_summary = false;
}

// ── Lanes ───────────────────────────────────────────────────────────────────

SurefireLane SurefireLane::new_() { return SurefireLane{}; }

Lanes Lanes::new_() {
  Lanes result;
  result.lanes.emplace_back("", SurefireLane::new_());
  result.hot = 0;
  return result;
}

SurefireLane& Lanes::get(size_t idx) { return lanes[idx].second; }

/// Lane index for a line, plus whether it was routed *by its own key*
/// (`true`) or fell back to ownership rules (`false`) — the latter must
/// be treated exactly like a raw line by callers (it may disarm a claim
/// or re-enter a trail only a genuinely keyed line for that lane may
/// touch). Keyed routing creates the lane on first sight, but only for a
/// tag whose line is a genuine module-establishing line per
/// [`is_lane_opener`] *and* only while under [`MAX_LANES`]; a never-seen
/// tag on an ordinary line falls back to ownership rules, since it may
/// be an application log line whose bracketed thread/timestamp only
/// looks like a module tag. `None` means the line's ownership is
/// genuinely ambiguous (a raw line with no unique claimant, or a
/// confirmed new module that can't be routed because the lane cap is
/// full) and the caller must preserve it verbatim rather than guess a
/// lane that may drop or corrupt it.
std::optional<std::pair<size_t, bool>> Lanes::route(std::optional<std::string_view> key,
                                                    std::string_view core) {
  if (key.has_value()) {
    const std::string_view k = *key;
    for (size_t i = 0; i < lanes.size(); ++i) {
      if (lanes[i].first == k) {
        return std::pair<size_t, bool>(i, true);
      }
    }
    if (!is_lane_opener(core)) {
      // Never-seen tag on an ordinary line: not a confirmed
      // module — fall back to ownership rules instead of
      // minting a phantom lane that would divert this line
      // away from whichever lane's block/trail it actually
      // belongs to.
      std::optional<size_t> owner = raw_owner();
      if (!owner.has_value()) {
        return std::nullopt;
      }
      return std::pair<size_t, bool>(*owner, false);
    }
    if (lanes.size() < MAX_LANES) {
      lanes.emplace_back(k, SurefireLane::new_());
      return std::pair<size_t, bool>(lanes.size() - 1, true);
    }
    // A confirmed new module, but the lane cap is already full:
    // preserve verbatim rather than guess an owner via
    // raw_owner. Unlike the phantom-tag case above, this line's
    // core genuinely looks like a state transition (`Running`,
    // a close, a banner) — routing it onto an unrelated
    // existing lane would corrupt that lane's block/trail, not
    // just misattribute a bystander line. Ceiling cost: a 257th
    // genuine module's own lines are preserved but ungrouped
    // (over-keep), never dropped or misattributed onto another
    // module's block (never data loss).
    return std::nullopt;
  }
  std::optional<size_t> owner = raw_owner();
  if (!owner.has_value()) {
    return std::nullopt;
  }
  return std::pair<size_t, bool>(*owner, false);
}

/// Lane owning an unprefixed raw line (stack trace, stray stdout — mvnd
/// emits these without a module tag even in parallel builds).
///
/// One rule, applied literally: a raw line is routed only when its owner
/// is **unique** — exactly one lane in a failure trail (trails outrank
/// open blocks: that's where actionable diagnostics land), else exactly
/// one lane with an open block. Any tie is genuine ambiguity → `None`,
/// and the caller preserves the line verbatim rather than guessing a lane
/// that may drop it. With nothing open at all there is no block or trail
/// to misroute into, so the hot lane's outside-block keep-list decides.
std::optional<size_t> Lanes::raw_owner() const {
  std::optional<size_t> armed;
  {
    size_t count = 0;
    for (size_t i = 0; i < lanes.size(); ++i) {
      if (!lanes[i].second.keep_continuation) {
        continue;
      }
      count += 1;
      if (count == 1) {
        armed = i;
      } else {
        return std::nullopt;
      }
    }
    if (count == 0) {
      armed = std::nullopt;
    }
  }
  {
    std::optional<size_t> trails;
    size_t count = 0;
    for (size_t i = 0; i < lanes.size(); ++i) {
      if (!lanes[i].second.block.failure_trail) {
        continue;
      }
      count += 1;
      trails = i;
      if (count == 2) {
        break;
      }
    }
    if (count >= 1) {
      if (count == 1 && !armed.has_value()) {
        return trails;
      }
      return std::nullopt;
    }
  }
  {
    std::optional<size_t> open;
    size_t count = 0;
    for (size_t i = 0; i < lanes.size(); ++i) {
      if (!lanes[i].second.block.in_block) {
        continue;
      }
      count += 1;
      open = i;
      if (count == 2) {
        break;
      }
    }
    if (count == 1 && !armed.has_value()) {
      return open;
    }
    if (count >= 2) {
      return std::nullopt;
    }
    // Nothing open: the unique armed lane's continuation handling,
    // else the hot lane's outside-block keep-list, decides.
    return armed.has_value() ? armed : std::optional<size_t>(hot);
  }
}

/// End-of-stream flush of every lane's block machine, in lane order.
void Lanes::finish(std::string& out) {
  for (auto& entry : lanes) {
    entry.second.block.finish(out);
  }
}

/// End-of-stream flush of every lane's own pending failures-summary
/// `dropped` count — covers truncated output where a lane's `[ERROR]
/// Failures:` block opened, entries were capped, but its own AGG line
/// never arrived. Per-lane, in lane order — see the attribution
/// invariant on [`FailuresSummaryCap`].
void Lanes::finish_summaries(std::string& out) {
  for (auto& entry : lanes) {
    SurefireLane& lane = entry.second;
    if (lane.dropped > 0) {
      out += fmt::format("\n… +{} more failures\n", lane.dropped);
      lane.dropped = 0;
    }
  }
}

// ── Line driver ─────────────────────────────────────────────────────────────

/// Shared per-line front half of `filter_surefire_with_cap` and
/// `filter_package_with_cap`: route the line to its lane, drive the lane's
/// Surefire block machine, and commit/drop failing closes against the
/// reactor-wide class cap. Returns `Some((lane index, core, keyed))` when
/// the line fell through to the caller's outside-block keep-list — `keyed`
/// is whether the line was routed *by its own module tag* (see
/// [`Lanes::route`]) or fell back to ownership rules, whether raw or a
/// never-established tag; callers must only disarm a lane's armed
/// continuation on that lane's own keyed lines, since a raw line reached
/// the lane *because of* the claim. `None` when the line was consumed — or
/// preserved verbatim on ambiguous raw-line ownership.
std::optional<std::tuple<size_t, std::string_view, bool>> drive_surefire_line(
    Lanes& lanes, std::string_view line, FailingClassCap& classes,
    FailuresSummaryCap& summary, bool daemon, std::string& out) {
  const std::pair<std::optional<std::string_view>, std::string_view> split =
      split_lane(line, daemon);
  const std::optional<std::string_view> key = split.first;
  const std::string_view core = split.second;
  std::optional<std::pair<size_t, bool>> routed = lanes.route(key, core);
  if (!routed.has_value()) {
    // Ambiguous ownership: preserve rather than risk dropping a
    // failing module's diagnostics into a passing block.
    out += line;
    out.push_back('\n');
    return std::nullopt;
  }
  const size_t idx = routed->first;
  const bool keyed = routed->second;

  // Surefire/Failsafe plugin banners are swallowed silently by
  // `block.step()` below (never surface to the outer loop's keep-list),
  // so this is the only point that can observe a phase transition —
  // needed before the swallow so `FailuresSummaryCap` can reset the
  // budget at an unambiguous boundary instead of inferring one from lane
  // repetition.
  if (keyed) {
    if (std::optional<rtk::Captures> caps = TEST_PLUGIN_BANNER().captures(core)) {
      std::optional<rtk::Match> family = caps->get(1);
      summary.observe_plugin_banner(family.has_value() ? family->as_str() : std::string_view(""));
    }
  }

  SurefireStep step =
      lanes.get(idx).block.step(line, core, keyed, idx == Lanes::ROOT_LANE, out);
  // A lane inside a Surefire block has no pending javac continuations:
  // entering a block retires any stale armed claim, so a single lane can't
  // hold a permanent armed-vs-block tie against raw-line routing.
  if (lanes.get(idx).block.in_block) {
    lanes.get(idx).keep_continuation = false;
  }
  switch (step.tag) {
    case SurefireStep::Tag::Consumed:
      return std::nullopt;
    case SurefireStep::Tag::FailingClose: {
      if (classes.admit()) {
        lanes.get(idx).block.commit_failing(out, step.running, step.lines, step.close);
      } else {
        lanes.get(idx).block.drop_failing();
      }
      // While the trail is active, raw_owner routes by trail uniqueness;
      // `hot` claims only the nothing-open fallback for stray raw lines
      // after the trail ends.
      lanes.hot = idx;
      lanes.get(idx).keep_continuation = false;
      return std::nullopt;
    }
    case SurefireStep::Tag::Passthrough:
      return std::tuple<size_t, std::string_view, bool>(idx, core, keyed);
  }
  return std::nullopt;
}

// ── Stack-frame deny-list ────────────────────────────────────────────────────

constexpr std::string_view FRAMEWORK_FRAME_PREFIXES[] = {
    "at org.junit.",
    "at junit.",
    "at org.apache.maven.surefire.",
    "at sun.reflect.",
    "at jdk.internal.reflect.",
    "at jdk.proxy",
    "at java.base/",
    "at java.lang.reflect.",
    "at java.util.",
};

bool is_framework_frame(std::string_view trimmed) {
  for (std::string_view p : FRAMEWORK_FRAME_PREFIXES) {
    if (rtk::str::starts_with(trimmed, p)) {
      return true;
    }
  }
  return false;
}

// ── Surefire filter ─────────────────────────────────────────────────────────

std::string filter_surefire_with_cap(std::string_view raw, size_t cap, bool daemon) {
  const std::string stripped = rtk::core::utils::strip_ansi(raw);
  if (!has_english_footer(stripped)) {
    return stripped;
  }

  std::string out;
  Lanes lanes = Lanes::new_();
  FailingClassCap classes = FailingClassCap::new_(cap);
  FailuresSummaryCap summary = FailuresSummaryCap::new_(cap, daemon);
  bool in_reactor_summary = false;

  for (std::string_view line : rtk::str::lines(stripped)) {
    std::optional<std::tuple<size_t, std::string_view, bool>> driven =
        drive_surefire_line(lanes, line, classes, summary, daemon, out);
    if (!driven.has_value()) {
      continue;
    }
    const size_t idx = std::get<0>(*driven);
    const std::string_view core = std::get<1>(*driven);
    const bool keyed = std::get<2>(*driven);
    if (lanes.get(idx).keep_continuation &&
        (rtk::str::starts_with(core, ' ') || rtk::str::starts_with(core, '\t'))) {
      out += line;
      out.push_back('\n');
      continue;
    }

    // Failures-summary cap: gate `[ERROR]   ` entries, emit `+N more` tail
    // before AGG. The helper consumes only summary entries — other lines
    // (header, AGG) fall through to the keep-list below.
    {
      SurefireLane& lane = lanes.get(idx);
      if (summary.handle_entry(lane.in_summary, lane.dropped, core, line, out)) {
        continue;
      }
    }

    // Order matters: call reactor_summary_keep first so its BUILD_FOOT
    // clears-flag side effect always runs regardless of `||` short-circuit.
    const bool reactor_keep = reactor_summary_keep(core, in_reactor_summary);
    if (reactor_keep || keep_outside_block(core, daemon && is_tag_prefixed(line, core))) {
      SurefireLane& lane = lanes.get(idx);
      // Pre-emit this lane's own summary tail when we're about to
      // write its own AGG (never another lane's — see the attribution
      // invariant on `FailuresSummaryCap`).
      summary.handle_aggregate(core, lane.dropped, out, lane.in_summary);
      // Detect summary header so subsequent `[ERROR]   ` entries get capped.
      summary.handle_header(core, lane.in_summary, lane.dropped);
      out += line;
      out.push_back('\n');
      // The armed per-lane flag is an owner claim in its own right:
      // raw_owner routes (or verbatim-preserves) the raw indented
      // continuations by scanning all lanes for it. Only this lane's
      // own keyed lines may rewrite the claim (a kept raw line can't
      // arm anyway — starting with `[ERROR]` would have keyed it).
      if (keyed) {
        // Invariant: on the root (untagged) lane, any `[ERROR]` line
        // arms the claim — plain `mvn` never mints tagged lanes, so
        // there is no phantom-tag risk there, and this preserves the
        // pre-PR arming behavior exactly. On a tagged (mvnd module)
        // lane, only a genuine compiler diagnostic
        // (`file.java:[line,col]`) arms it — an `[ERROR]`-shaped app
        // log (or the Surefire summary/close lines excluded below)
        // can open a lane but can never arm it, so a one-off stray
        // line can't hold a claim open.
        lanes.get(idx).keep_continuation =
            rtk::str::starts_with(core, "[ERROR]") &&
            !rtk::str::starts_with(core, "[ERROR] Tests run:") &&
            !rtk::str::starts_with(core, "[ERROR] Failures:") &&
            !rtk::str::starts_with(core, "[ERROR] Errors:") &&
            (idx == Lanes::ROOT_LANE || FILE_COORD().is_match(core));
      }
      continue;
    }
    // Dropped keyed line (e.g. help boilerplate): reset so a stale flag
    // can't keep an indented line that follows a dropped `[ERROR]` line.
    // Parity with filter_package's fall-through reset. On a *tagged*
    // (mvnd module) lane, raw fall-through lines never disarm: a raw
    // line only routed here *because of* the armed claim, so letting it
    // clear that claim would drop the `symbol:` / `location:`
    // continuations whenever another module's stray stdout lands in the
    // arm window. The root (untagged) lane has no such ambiguity — it's
    // the only lane a plain `mvn` run ever uses, so every raw line is
    // genuinely this lane's own content — and disarms on any
    // fall-through line, keyed or not: this is pre-d602a3b behavior,
    // restored so a stale root-lane claim can't survive an intervening
    // raw line (e.g. an exception message) and wrongly keep unrelated
    // indented lines (e.g. stack frames) that follow it.
    if (keyed || idx == Lanes::ROOT_LANE) {
      lanes.get(idx).keep_continuation = false;
    }
  }

  lanes.finish(out);
  lanes.finish_summaries(out);
  classes.finish(out);
  return out;
}

// ── Compile filter ──────────────────────────────────────────────────────────

/// Buffered single-pass filter for `mvn compile` / `test-compile`.
///
/// Keeps module banners, `[INFO] Building …`, `[INFO] BUILD …`, totals, finish
/// time, scanning line, install lines, and `[ERROR]` blocks with indented
/// continuation (`  symbol:`, `  ^`, `  required:`). Deduplicates `[WARNING]`
/// lines by normalised message (strip file coordinates).
std::string filter_compile(std::string_view raw, bool daemon) {
  const std::string stripped = rtk::core::utils::strip_ansi(raw);
  if (!has_english_footer(stripped)) {
    return stripped;
  }

  std::string out;
  // Continuation ownership is per module: javac emits `symbol:` / `location:`
  // as raw indented lines *after* the `[ERROR] … cannot find symbol` line, and
  // mvnd interleaves reactor modules, so a `[child-b] [INFO]` line landing in
  // between must not clear the flag armed by `[child-a] [ERROR]`. Compile
  // never opens Surefire blocks, so `route` resolves raw lines to the unique
  // armed lane (or preserves them verbatim when several lanes are armed).
  // `daemon` gates the whole lane layer — see `split_lane`.
  Lanes lanes = Lanes::new_();
  std::unordered_set<std::string> seen_warnings;

  for (std::string_view line : rtk::str::lines(stripped)) {
    // Classify on the module-prefix-stripped view; emit the original so
    // module identity survives in mvnd parallel reactors.
    const std::pair<std::optional<std::string_view>, std::string_view> split =
        split_lane(line, daemon);
    std::optional<std::pair<size_t, bool>> routed = lanes.route(split.first, split.second);
    if (!routed.has_value()) {
      // Reachable when two modules are armed concurrently (a tie):
      // preserve the raw line verbatim rather than guess an owner.
      out += line;
      out.push_back('\n');
      continue;
    }
    const size_t idx = routed->first;
    const bool keyed = routed->second;
    const std::string_view core = split.second;
    if (MODULE_BANNER().is_match(core)) {
      out += line;
      out.push_back('\n');
      // Uniform with every other disarm site: only this lane's own
      // keyed line may rewrite its claim. Provably unreachable with
      // `keyed == false` today (`is_lane_opener` already requires a
      // `MODULE_BANNER` match to establish a lane), but guarded here
      // too so that invariant doesn't have to hold forever for safety.
      if (keyed) {
        lanes.get(idx).keep_continuation = false;
      }
      continue;
    }
    // `[INFO] Building ` gated the same way as `keep_outside_block` —
    // see the cold-preclear finding on that function's doc comment.
    if (BUILD_FOOT().is_match(core) ||
        (rtk::str::starts_with(core, "[INFO] Building ") &&
         (!(daemon && is_tag_prefixed(line, core)) || BUILDING_MODULE_HEADER().is_match(core))) ||
        rtk::str::starts_with(core, "[INFO] Total time:") ||
        rtk::str::starts_with(core, "[INFO] Finished at:") ||
        rtk::str::starts_with(core, "[INFO] Scanning ")) {
      out += line;
      out.push_back('\n');
      if (keyed) {
        lanes.get(idx).keep_continuation = false;
      }
      continue;
    }
    // Help boilerplate: drop before the `[ERROR]` catch-all (parity with
    // keep_outside_block / filter_quiet). Raw boilerplate must not
    // disarm the claim that routed it here — see the fall-through reset.
    if (is_boilerplate(core)) {
      if (keyed) {
        lanes.get(idx).keep_continuation = false;
      }
      continue;
    }
    if (rtk::str::starts_with(core, "[ERROR]")) {
      out += line;
      out.push_back('\n');
      // Armed flag is an owner claim scanned by raw_owner — no `hot`
      // bookkeeping needed. Root lane: any `[ERROR]` arms (pre-PR
      // behavior, no phantom-tag risk on plain `mvn`). Tagged lane:
      // only a genuine compiler diagnostic (`file.java:[line,col]`)
      // arms — see the matching invariant on the Surefire/package arm
      // sites. Only this lane's own keyed line may rewrite its claim
      // (parity with every other disarm/arm site in this function): a
      // never-established tag's `[ERROR]` app log (e.g. `[main]
      // [ERROR] connection pool exhausted`) reaches here via
      // `raw_owner`'s fallback with `keyed == false` whenever this
      // lane is the uniquely armed one, and rewriting the claim on
      // that raw-routed line would silently disarm it, dropping the
      // `symbol:`/`location:` continuations that follow.
      if (keyed) {
        lanes.get(idx).keep_continuation = idx == Lanes::ROOT_LANE || FILE_COORD().is_match(core);
      }
      continue;
    }
    if (lanes.get(idx).keep_continuation &&
        (rtk::str::starts_with(core, ' ') || rtk::str::starts_with(core, '\t'))) {
      out += line;
      out.push_back('\n');
      continue;
    }
    if (rtk::str::starts_with(core, "[WARNING]")) {
      const std::string_view payload = rtk::str::strip_prefix(core, "[WARNING] ").value_or(core);
      const std::string norm = FILE_COORD().replace_all(payload, "");
      if (seen_warnings.insert(norm).second) {
        out += line;
        out.push_back('\n');
      }
      // Only this lane's own keyed line may rewrite its claim — a
      // `[tag] [WARNING] …` line for a never-established tag routes
      // here (via raw_owner's fallback) with `keyed == false` when
      // this lane happens to be armed, and clearing the claim on that
      // raw-routed line would drop the `symbol:` / `location:`
      // continuations that follow. See the fall-through reset below.
      if (keyed) {
        lanes.get(idx).keep_continuation = false;
      }
      continue;
    }
    // Drop everything else. On a *tagged* lane, only keyed lines disarm:
    // a raw stray only routed to this lane because of its armed claim,
    // and clearing it would drop the `symbol:` / `location:`
    // continuations that follow. The root lane disarms on any
    // fall-through line — see the matching comment in
    // `filter_surefire_with_cap`.
    if (keyed || idx == Lanes::ROOT_LANE) {
      lanes.get(idx).keep_continuation = false;
    }
  }

  return out;
}

// ── Package filter ──────────────────────────────────────────────────────────

std::string filter_package_with_cap(std::string_view raw, size_t cap, bool daemon) {
  const std::string stripped = rtk::core::utils::strip_ansi(raw);
  if (!has_english_footer(stripped)) {
    return stripped;
  }

  std::string out;
  // Per-module lanes + raw-line routing: see drive_surefire_line.
  Lanes lanes = Lanes::new_();
  FailingClassCap classes = FailingClassCap::new_(cap);
  FailuresSummaryCap summary = FailuresSummaryCap::new_(cap, daemon);
  bool in_reactor_summary = false;
  // Warning dedup is deliberately global: the same warning surfacing from
  // several reactor modules is still the same warning.
  std::unordered_set<std::string> seen_warnings;

  for (std::string_view line : rtk::str::lines(stripped)) {
    std::optional<std::tuple<size_t, std::string_view, bool>> driven =
        drive_surefire_line(lanes, line, classes, summary, daemon, out);
    if (!driven.has_value()) {
      continue;
    }
    const size_t idx = std::get<0>(*driven);
    const std::string_view core = std::get<1>(*driven);
    const bool keyed = std::get<2>(*driven);
    // Failures-summary cap (see filter_surefire_with_cap for details).
    {
      SurefireLane& lane = lanes.get(idx);
      if (summary.handle_entry(lane.in_summary, lane.dropped, core, line, out)) {
        continue;
      }
    }

    // Order matters: call reactor_summary_keep first so its BUILD_FOOT
    // clears-flag side effect always runs regardless of `||` short-circuit.
    const bool reactor_keep = reactor_summary_keep(core, in_reactor_summary);
    // Outside any Surefire block: compile-keep AND surefire-outside-keep merge.
    if (reactor_keep || MODULE_BANNER().is_match(core) ||
        keep_outside_block(core, daemon && is_tag_prefixed(line, core))) {
      SurefireLane& lane = lanes.get(idx);
      summary.handle_aggregate(core, lane.dropped, out, lane.in_summary);
      summary.handle_header(core, lane.in_summary, lane.dropped);
      out += line;
      out.push_back('\n');
      // Armed flag is an owner claim scanned by raw_owner; only keyed
      // lines rewrite it — see filter_surefire_with_cap.
      if (keyed) {
        // Invariant: on the root (untagged) lane, any `[ERROR]` line
        // arms the claim — plain `mvn` never mints tagged lanes, so
        // there is no phantom-tag risk there, and this preserves the
        // pre-PR arming behavior exactly. On a tagged (mvnd module)
        // lane, only a genuine compiler diagnostic
        // (`file.java:[line,col]`) arms it — an `[ERROR]`-shaped app
        // log (or the Surefire summary/close lines excluded below)
        // can open a lane but can never arm it, so a one-off stray
        // line can't hold a claim open.
        lanes.get(idx).keep_continuation =
            rtk::str::starts_with(core, "[ERROR]") &&
            !rtk::str::starts_with(core, "[ERROR] Tests run:") &&
            !rtk::str::starts_with(core, "[ERROR] Failures:") &&
            !rtk::str::starts_with(core, "[ERROR] Errors:") &&
            (idx == Lanes::ROOT_LANE || FILE_COORD().is_match(core));
      }
      continue;
    }
    if (lanes.get(idx).keep_continuation &&
        (rtk::str::starts_with(core, ' ') || rtk::str::starts_with(core, '\t'))) {
      out += line;
      out.push_back('\n');
      continue;
    }
    if (rtk::str::starts_with(core, "[WARNING]")) {
      const std::string_view payload = rtk::str::strip_prefix(core, "[WARNING] ").value_or(core);
      const std::string norm = FILE_COORD().replace_all(payload, "");
      if (seen_warnings.insert(norm).second) {
        out += line;
        out.push_back('\n');
      }
      // Only this lane's own keyed line may rewrite its claim — a
      // `[tag] [WARNING] …` line for a never-established tag reaches
      // here via raw_owner's fallback (`keyed == false`) whenever this
      // lane is the one currently armed, and clearing the claim on
      // that raw-routed line would drop the `symbol:` / `location:`
      // continuations that follow. See the fall-through reset below.
      if (keyed) {
        lanes.get(idx).keep_continuation = false;
      }
      continue;
    }
    // Tagged-lane raw fall-through lines never disarm; the root lane
    // disarms on any fall-through line — see filter_surefire_with_cap.
    if (keyed || idx == Lanes::ROOT_LANE) {
      lanes.get(idx).keep_continuation = false;
    }
  }

  lanes.finish(out);
  lanes.finish_summaries(out);
  classes.finish(out);
  return out;
}

// ── Quiet-mode filter ───────────────────────────────────────────────────────

/// Strip an mvnd module prefix (`[module] `) so quiet-mode classification
/// sees the same line shape it does for unprefixed output. Module tags are
/// artifactIds — non-empty and whitespace-free — so a bracketed fragment
/// that holds whitespace, or that is itself a log level, is left alone.
/// Callers always emit the *original* line; this only decides how the line
/// is classified.
///
/// Gated on `daemon` for the same reason [`split_lane`] is: `[tag] [LEVEL] …`
/// is byte-identical whether `tag` is an mvnd module or an application thread
/// name from `[%thread] [%level]` logging, and only the daemon emits the
/// former. Applying the heuristic to plain `mvn` would let ordinary test
/// stdout be classified — and therefore dropped — as Maven's own boilerplate.
std::string_view strip_module_tag(std::string_view line, bool daemon) {
  if (!daemon) {
    return line;
  }
  std::optional<std::string_view> rest = rtk::str::strip_prefix(line, '[');
  if (!rest.has_value()) {
    return line;
  }
  std::optional<size_t> end = rtk::str::find(*rest, "] ");
  if (!end.has_value()) {
    return line;
  }
  const std::string_view tag = rtk::str::slice(*rest, 0, *end);
  if (tag.empty() ||
      rtk::str::contains_if(tag, [](char32_t c) { return rtk::str::is_whitespace(c); }) ||
      is_log_level(tag)) {
    return line;
  }
  return rtk::str::slice(*rest, *end + 2, rest->size());
}

/// Filter for `mvn -q` invocations.
///
/// Under `-q`, Maven 3.x suppresses all `[INFO]` lines, so the standard
/// `filter_surefire` / `filter_compile` / `filter_package` pipelines (which
/// key off the English `BUILD SUCCESS` footer and `[INFO] Running` markers)
/// can't fire. This filter handles the residual `-q` output shape:
///
/// - Green run: input is empty → output is empty (0 → 0, no overhead).
/// - Failure run: keeps the Surefire close-line (`[ERROR] Tests run: …
///   <<< FAILURE! -- in FQN`), the per-test failure subline, exception class,
///   user-code stack frames, the failure summary block (`[ERROR] Failures:`,
///   indented entries, aggregate `Tests run: N, Failures: F, …`), and the
///   `[ERROR] Failed to execute goal` terminator. Drops framework stack
///   frames and the post-failure boilerplate block (`See …`, `[Help 1]`,
///   `Re-run Maven`, `To see the full stack trace`, etc.).
std::string filter_quiet(std::string_view raw, bool daemon) {
  const std::string stripped = rtk::core::utils::strip_ansi(raw);
  if (rtk::str::trim(stripped).empty()) {
    return std::string();
  }

  std::string out;
  bool failure_trail = false;

  for (std::string_view line : rtk::str::lines(stripped)) {
    // mvnd prefixes each parallel module's own log lines with `[module] `;
    // classify on the unprefixed shape, emit the line as it arrived.
    const std::string_view core = strip_module_tag(line, daemon);

    // Surefire close-line for a failed class — keep + enter failure trail.
    if (CLOSE().is_match(core)) {
      out += line;
      out.push_back('\n');
      failure_trail =
          rtk::str::contains(core, "<<< FAILURE!") || rtk::str::contains(core, "<<< ERROR!");
      continue;
    }

    // Per-test failure subline: `[ERROR] FQN.method -- Time elapsed: … <<< FAILURE!`
    // (or `<<< ERROR!` for thrown exceptions).
    if (is_per_test_subline(core)) {
      out += line;
      out.push_back('\n');
      failure_trail = true;
      continue;
    }

    // Failure-trail body: exception class, user-code frames; drop framework frames.
    if (failure_trail) {
      // A module's own blank line terminates its trail. mvnd's
      // terminator carries the module prefix and is emitted as it
      // arrived; plain `mvn`'s is a bare blank line, and base parity
      // means emitting exactly that — including when the terminator is
      // whitespace-only rather than empty.
      if (rtk::str::trim(core).empty()) {
        if (daemon) {
          out += line;
        }
        out.push_back('\n');
        failure_trail = false;
        continue;
      }
      const std::string_view t = rtk::str::trim_start(core);
      if (rtk::str::starts_with(t, "at ") && is_framework_frame(t)) {
        continue;
      }
      out += line;
      out.push_back('\n');
      continue;
    }

    // Failure summary keepers.
    if (rtk::str::starts_with(core, "[ERROR] Tests run:") ||
        rtk::str::starts_with(core, "[ERROR] Failures:") ||
        rtk::str::starts_with(core, "[ERROR] Errors:") ||
        rtk::str::starts_with(core, "[ERROR]   ") ||
        rtk::str::starts_with(core, "[ERROR] Failed to execute goal")) {
      out += line;
      out.push_back('\n');
      continue;
    }

    // Drop post-failure help boilerplate and bare `[ERROR]` dividers
    // (shared with the non-quiet filters — see BOILER_PREFIXES).
    if (is_boilerplate(core)) {
      continue;
    }

    // Safety net: keep anything else (unexpected output under `-q` is rare;
    // do not silently drop signal we haven't classified).
    out += line;
    out.push_back('\n');
  }

  return out;
}

// ── Wrapper detection ───────────────────────────────────────────────────────

/// Maven Daemon (`mvnd`) has no project-local wrapper of its own, so it is
/// never substituted by `./mvnw`: the user asked for the daemon explicitly.
std::string mvn_binary(bool daemon) {
  if (daemon) {
    return "mvnd";
  }
  if (rtk::Path("./mvnw").exists()) {
    return "./mvnw";
  }
  return "mvn";
}

rtk::Command new_mvn_command(const std::vector<std::string>& args, bool daemon) {
  rtk::Command cmd = [&]() -> rtk::Command {
    if (daemon) {
      return rtk::core::utils::resolved_command("mvnd");
    }
    if (rtk::Path("./mvnw").exists()) {
      return rtk::Command(std::string("./mvnw"));
    }
    return rtk::core::utils::resolved_command("mvn");
  }();
  cmd.args(args);
  return cmd;
}

// ── Argument reading ────────────────────────────────────────────────────────

/// `mvn -q` / `mvn --quiet` suppresses all `[INFO]` lines: no `BUILD SUCCESS`
/// footer, no `[INFO] Running` markers, no module banners. A passing run emits
/// **zero bytes**; a failing run emits only `[ERROR]`-prefixed lines plus the
/// stack trace. The standard filters key off `[INFO]` markers and the footer
/// guard, so they can't fire here — `filter_quiet` handles this case instead.
bool is_quiet(const std::vector<std::string>& args) {
  return has_option(args, {"q", "quiet"});
}

/// The goals in `args`, in order — including everything past `--`, which
/// `DashDashRole::EndsOptions` has already made positionals.
std::vector<std::string_view> goals(const std::vector<std::string>& args) {
  std::vector<std::string_view> result;
  for (const rtk::core::arg_tokenizer::Token& t : mvn_tokens(args)) {
    if (t.is_free_positional()) {
      result.push_back(t.text);
    }
  }
  return result;
}

/// `-X`/`-e` mean the user asked for the full output, so nothing is filtered.
bool is_verbose(const std::vector<std::string>& args) {
  return has_option(args, {"X", "debug", "e", "errors"});
}

MvnRoute route(const std::vector<std::string>& args) {
  if (is_verbose(args)) {
    return MvnRoute::Raw();
  }
  const MvnPhase phase = detect_phase(args);
  if (phase != MvnPhase::Passthrough && is_quiet(args)) {
    return MvnRoute::Quiet();
  }
  return MvnRoute::Filtered(phase);
}

}  // namespace detail

// ── Entry point ─────────────────────────────────────────────────────────────

MvnPhase detect_phase(const std::vector<std::string>& args) {
  const std::vector<std::string_view> goals = detail::goals(args);
  const std::string_view last = goals.empty() ? std::string_view("") : goals.back();

  if (last.empty() || rtk::str::contains(last, ':')) {
    return MvnPhase::Passthrough;
  }
  if (last == "clean" || last == "site" || last == "site-deploy") {
    return MvnPhase::Passthrough;
  }
  if (last == "test" || last == "integration-test") {
    return MvnPhase::Test;
  }
  if (last == "compile" || last == "test-compile") {
    return MvnPhase::Compile;
  }
  if (last == "package" || last == "install" || last == "verify" || last == "deploy") {
    return MvnPhase::Package;
  }
  return MvnPhase::Passthrough;
}

std::string filter_surefire(std::string_view raw, bool daemon) {
  return detail::filter_surefire_with_cap(raw, MAX_MVN_FAILING_CLASSES, daemon);
}

std::string filter_package(std::string_view raw, bool daemon) {
  return detail::filter_package_with_cap(raw, MAX_MVN_FAILING_CLASSES, daemon);
}

std::string filter_compile(std::string_view raw, bool daemon) {
  return detail::filter_compile(raw, daemon);
}

std::string filter_quiet(std::string_view raw, bool daemon) {
  return detail::filter_quiet(raw, daemon);
}

namespace {

rtk::Result<int32_t> run_tool(const std::vector<std::string>& args, bool daemon,
                              uint8_t verbose) {
  const std::string tool = detail::mvn_binary(daemon);
  const std::string args_display = rtk::core::shell::display_args(args);

  const detail::MvnRoute route = detail::route(args);
  if (route.tag() == detail::MvnRoute::Tag::Raw ||
      (route.tag() == detail::MvnRoute::Tag::Filtered && route.phase() == MvnPhase::Passthrough)) {
    const std::vector<std::string> osargs(args.begin(), args.end());
    return rtk::core::runner::run_passthrough(tool, osargs, verbose);
  }
  if (route.tag() == detail::MvnRoute::Tag::Quiet) {
    return rtk::core::runner::run_filtered(
        detail::new_mvn_command(args, daemon), tool, args_display,
        [daemon](std::string_view raw) { return rtk::cmds::jvm::mvn_cmd::filter_quiet(raw, daemon); },
        rtk::core::runner::RunOptions::with_tee("mvn_quiet"));
  }
  switch (route.phase()) {
    case MvnPhase::Test:
      return rtk::core::runner::run_filtered(
          detail::new_mvn_command(args, daemon), tool, args_display,
          [daemon](std::string_view raw) {
            return rtk::cmds::jvm::mvn_cmd::filter_surefire(raw, daemon);
          },
          rtk::core::runner::RunOptions::with_tee("mvn_test"));
    case MvnPhase::Compile:
      return rtk::core::runner::run_filtered(
          detail::new_mvn_command(args, daemon), tool, args_display,
          [daemon](std::string_view raw) {
            return rtk::cmds::jvm::mvn_cmd::filter_compile(raw, daemon);
          },
          rtk::core::runner::RunOptions::with_tee("mvn_compile"));
    case MvnPhase::Package:
      return rtk::core::runner::run_filtered(
          detail::new_mvn_command(args, daemon), tool, args_display,
          [daemon](std::string_view raw) {
            return rtk::cmds::jvm::mvn_cmd::filter_package(raw, daemon);
          },
          rtk::core::runner::RunOptions::with_tee("mvn_package"));
    case MvnPhase::Passthrough:
      break;
  }
  return 0;
}

}  // namespace

rtk::Result<int32_t> run(const std::vector<std::string>& args, uint8_t verbose) {
  return run_tool(args, false, verbose);
}

rtk::Result<int32_t> run_daemon(const std::vector<std::string>& args, uint8_t verbose) {
  return run_tool(args, true, verbose);
}

}  // namespace rtk::cmds::jvm::mvn_cmd
