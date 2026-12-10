// Filters dotnet CLI output — build, test, and format results.
//
// Mapping notes:
//  * `OsString` is `std::string` (PORTING.md, "Types"), so `run_passthrough` takes
//    `const std::vector<std::string>&` and `help_forward` returns
//    `std::optional<std::vector<std::string>>`.
//  * `static DOTNET_GRAMMAR: Grammar` is an `inline constexpr Grammar` built from named
//    arrays, as `core/arg_tokenizer.hpp` requires: `std::span` cannot be built from a
//    braced list. Rust's `Grammar::new(..)` is `Grammar::new_`.
//  * `enum TestRunnerMode` and `enum MtpProjectKind` carry no data, so they are
//    `enum class`; both are private in Rust but the test module names them and their
//    variants, which is what puts them in `detail`.
//  * `static TEMP_PATH_COUNTER: AtomicU64` is a `std::atomic<uint64_t>`
//    (`inline` so every caller shares the one counter, as the Rust static does).
//  * The `.cpp`'s functions that the test module reaches are declared in `detail`:
//    `help_forward`, `forwarded_dotnet_args`, `has_binlog_arg` and the rest of the flag
//    lookups, the summaries and the formatters. `x_`, `y_` and the rest of the private
//    functions no test names stay in the `.cpp`.
//  * `format_duration_between`/`parse_trx_*` live in `dotnet_trx`, not here.
#pragma once

#include "compat/path.hpp"
#include "compat/result.hpp"
#include "compat/time.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/truncate.hpp"

#include "cmds/dotnet/binlog.hpp"
#include "cmds/dotnet/dotnet_format_report.hpp"
#include "cmds/dotnet/dotnet_trx.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rtk::cmds::dotnet::dotnet_cmd {

using rtk::core::arg_tokenizer::Dialect;
using rtk::core::arg_tokenizer::Flag;
using rtk::core::arg_tokenizer::FlagTable;
using rtk::core::arg_tokenizer::Grammar;
using rtk::core::arg_tokenizer::Token;
using rtk::core::arg_tokenizer::ValueSpec;

rtk::Result<int32_t> run_build(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_test(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_restore(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_format(const std::vector<std::string>& args, uint8_t verbose);

rtk::Result<int32_t> run_passthrough(const std::vector<std::string>& args, uint8_t verbose);

// The one named array per `&[Flag]` row of `DOTNET_GRAMMAR`'s single table. Rust writes
// each row inline in the `&[&[Flag]]` literal; a `std::span` over a braced list would
// point into a temporary, so every atomic flag is its own `constexpr` and the table names
// them (see `core/arg_tokenizer.hpp`).
//
// The value-taking flags that matter for RTK's own decisions, not every flag dotnet
// accepts: a missing entry leaves the value as a free positional, which
// `detect_test_runner_mode`'s project-path scan then has to filter by extension for
// exactly that reason. Under the MSBuild dialect `-c`, `--c` and `/c` are all the `Long`
// flag `c`, so every row is an atomic flag listing each name dotnet gives the option
// (`-c` and `--configuration` are one flag).

namespace detail {

// test-visible: private in Rust
inline constexpr std::string_view ARCH_NAMES[] = {"a", "arch"};
// test-visible: private in Rust
inline constexpr Flag ARCH = Flag::atomic(ARCH_NAMES).takes(ValueSpec::value());
// test-visible: private in Rust
inline constexpr std::string_view CONFIGURATION_NAMES[] = {"c", "configuration"};
// test-visible: private in Rust
inline constexpr Flag CONFIGURATION = Flag::atomic(CONFIGURATION_NAMES).takes(ValueSpec::value());
// test-visible: private in Rust
inline constexpr std::string_view FILTER_NAMES[] = {"filter"};
// test-visible: private in Rust
inline constexpr Flag FILTER = Flag::atomic(FILTER_NAMES).takes(ValueSpec::value());
// test-visible: private in Rust
inline constexpr std::string_view FRAMEWORK_NAMES[] = {"f", "framework"};
// test-visible: private in Rust
inline constexpr Flag FRAMEWORK = Flag::atomic(FRAMEWORK_NAMES).takes(ValueSpec::value());
// test-visible: private in Rust
inline constexpr std::string_view LOGGER_NAMES[] = {"l", "logger"};
// test-visible: private in Rust
inline constexpr Flag LOGGER = Flag::atomic(LOGGER_NAMES).takes(ValueSpec::value());
// test-visible: private in Rust
inline constexpr std::string_view OS_NAMES[] = {"os"};
// test-visible: private in Rust
inline constexpr Flag OS = Flag::atomic(OS_NAMES).takes(ValueSpec::value());
// test-visible: private in Rust
inline constexpr std::string_view REPORT_NAMES[] = {"report"};
// test-visible: private in Rust
inline constexpr Flag REPORT = Flag::atomic(REPORT_NAMES).takes(ValueSpec::value());
// test-visible: private in Rust
inline constexpr std::string_view RESULTS_DIRECTORY_NAMES[] = {"results-directory"};
// test-visible: private in Rust
inline constexpr Flag RESULTS_DIRECTORY =
    Flag::atomic(RESULTS_DIRECTORY_NAMES).takes(ValueSpec::value());
// test-visible: private in Rust
inline constexpr std::string_view RUNTIME_NAMES[] = {"r", "runtime"};
// test-visible: private in Rust
inline constexpr Flag RUNTIME = Flag::atomic(RUNTIME_NAMES).takes(ValueSpec::value());

// test-visible: private in Rust
inline constexpr Flag DOTNET_FLAGS[] = {ARCH,          CONFIGURATION,     FILTER, FRAMEWORK, LOGGER,
                                        OS,            REPORT,            RESULTS_DIRECTORY, RUNTIME};
// test-visible: private in Rust
inline constexpr FlagTable DOTNET_TABLES[] = {DOTNET_FLAGS};

// test-visible: private in Rust
inline constexpr Grammar DOTNET_GRAMMAR = Grammar::new_(Dialect::Msbuild, DOTNET_TABLES);

/// How the targeted test project(s) run tests — determines which TRX injection strategy
/// to use.
// test-visible: private in Rust
enum class TestRunnerMode {
  /// Classic VSTest runner. Inject `--logger trx --results-directory`.
  Classic,
  /// Native MTP runner (`UseMicrosoftTestingPlatformRunner`, `UseTestingPlatformRunner`,
  /// or global.json MTP mode). `--logger trx` breaks the run; inject `--report-trx`
  /// directly.
  MtpNative,
  /// VSTest bridge for MTP (`TestingPlatformDotnetTestSupport=true`). `--logger trx` is
  /// silently ignored; MTP args must come after `--`. Inject `-- --report-trx`.
  MtpVsTestBridge,
};

/// Which MTP-related property a single MSBuild file declares.
// test-visible: private in Rust
enum class MtpProjectKind {
  None,
  VsTestBridge,  // UseMicrosoftTestingPlatformRunner | UseTestingPlatformRunner |
                 // TestingPlatformDotnetTestSupport
};

// test-visible: private in Rust
inline constexpr std::string_view DOTNET_CLI_UI_LANGUAGE = "DOTNET_CLI_UI_LANGUAGE";
// test-visible: private in Rust
inline constexpr std::string_view DOTNET_CLI_UI_LANGUAGE_VALUE = "en-US";
// test-visible: private in Rust
inline std::atomic<uint64_t> TEMP_PATH_COUNTER{0};

/// The subcommand RTK routed on, then the caller's own arguments: what the child would
/// have seen without the binlog injection.
// test-visible: private in Rust
std::optional<std::vector<std::string>> help_forward(std::string_view subcommand,
                                                     const std::vector<std::string>& args);

// test-visible: private in Rust
std::vector<std::string> forwarded_dotnet_args(std::string_view subcommand,
                                               const std::vector<std::string>& args);

// test-visible: private in Rust
rtk::PathBuf build_binlog_path(std::string_view subcommand);

// test-visible: private in Rust
rtk::PathBuf build_trx_results_dir();

// test-visible: private in Rust
std::string unique_temp_suffix();

// test-visible: private in Rust
std::pair<std::optional<rtk::PathBuf>, bool> resolve_trx_results_dir(
    std::string_view subcommand, std::span<const Token> tokens, TestRunnerMode runner_mode);

// test-visible: private in Rust
rtk::PathBuf build_format_report_path();

// test-visible: private in Rust
std::pair<std::optional<rtk::PathBuf>, bool> resolve_format_report_path(
    std::span<const Token> tokens);

// test-visible: private in Rust
std::vector<std::string> build_effective_dotnet_format_args(const std::vector<std::string>& args,
                                                            std::span<const Token> tokens,
                                                            const rtk::Path* report_path);

// test-visible: private in Rust
std::string format_report_summary_or_raw(const rtk::Path* report_path, bool check_mode,
                                         std::string_view raw, rtk::SystemTime command_started_at);

// test-visible: private in Rust
std::string format_dotnet_format_output(const dotnet_format_report::FormatSummary& summary,
                                        bool check_mode);

// test-visible: private in Rust
void cleanup_temp_file(const rtk::Path& path);

// test-visible: private in Rust
void cleanup_temp_dir(const rtk::Path& path);

// test-visible: private in Rust
binlog::TestSummary merge_test_summary_from_trx(binlog::TestSummary summary,
                                                const rtk::Path* trx_results_dir,
                                                std::optional<rtk::PathBuf> fallback_trx_path,
                                                const std::vector<rtk::PathBuf>& reported_trx_paths,
                                                rtk::SystemTime command_started_at);

// test-visible: private in Rust
std::vector<rtk::PathBuf> find_reported_trx_paths(std::string_view raw);

// test-visible: private in Rust
std::optional<binlog::TestSummary> parse_reported_trx_files(
    const std::vector<rtk::PathBuf>& paths, rtk::SystemTime command_started_at);

// test-visible: private in Rust
std::vector<std::string> build_effective_dotnet_args(std::string_view subcommand,
                                                     const std::vector<std::string>& args,
                                                     std::span<const Token> tokens,
                                                     const rtk::Path& binlog_path,
                                                     const rtk::Path* trx_results_dir,
                                                     TestRunnerMode runner_mode);

// test-visible: private in Rust
bool has_binlog_arg(std::span<const Token> tokens);

// test-visible: private in Rust
bool has_verbosity_arg(std::span<const Token> tokens);

// test-visible: private in Rust
bool has_test_discovery_arg(std::span<const Token> tokens);

// test-visible: private in Rust
MtpProjectKind scan_mtp_kind_in_file(const rtk::Path& path);

// test-visible: private in Rust
bool parse_global_json_mtp_mode(const rtk::Path& path);

// test-visible: private in Rust
bool is_global_json_mtp_mode(const rtk::Path& start_dir);

// test-visible: private in Rust
TestRunnerMode detect_test_runner_mode(std::span<const Token> tokens);

// test-visible: private in Rust
TestRunnerMode detect_test_runner_mode_in_dir(std::span<const Token> tokens,
                                              const rtk::Path& scan_dir);

// test-visible: private in Rust
//
// Declared for `std::vector<std::string>` only, with the initializer-list overload
// deleted: `Token::text` is a `string_view` into `args`, so a call such as
// `tokenize_dotnet_args({"--results-directory", "/tmp/x"})` would return tokens borrowing
// a temporary that dies at the end of the statement. Rust's `&[String]` borrow checker
// rejects the same call; every real call site keeps its `args` alive, which the deleted
// overload forces a braced call to do too.
std::vector<Token> tokenize_dotnet_args(const std::vector<std::string>& args);
std::vector<Token> tokenize_dotnet_args(std::initializer_list<std::string_view>) = delete;

// test-visible: private in Rust
std::span<const Token> dotnet_own_tokens(std::span<const Token> tokens);

// test-visible: private in Rust
std::optional<std::string_view> dotnet_double_dash_flag_value(std::span<const Token> tokens,
                                                              std::string_view name);

// test-visible: private in Rust
bool dotnet_has_flag(std::span<const Token> tokens, std::string_view name);

// test-visible: private in Rust
bool dotnet_has_loose_flag(std::span<const Token> tokens, std::string_view name);

// test-visible: private in Rust
bool dotnet_has_bare_loose_flag(std::span<const Token> tokens, std::string_view name);

// test-visible: private in Rust
bool dotnet_has_bare_double_dash_flag(std::span<const Token> tokens, std::string_view name);

// test-visible: private in Rust
bool has_nologo_arg(std::span<const Token> tokens);

// test-visible: private in Rust
bool has_trx_logger_arg(std::span<const Token> tokens);

// test-visible: private in Rust
std::span<const Token> results_directory_scope(std::span<const Token> tokens,
                                               TestRunnerMode runner_mode);

// test-visible: private in Rust
bool has_results_directory_arg(std::span<const Token> tokens, TestRunnerMode runner_mode);

// test-visible: private in Rust
bool has_report_arg(std::span<const Token> tokens);

// test-visible: private in Rust
bool has_report_trx_arg(std::span<const Token> tokens);

// test-visible: private in Rust
std::vector<std::string> inject_report_trx_into_args(const std::vector<std::string>& args,
                                                     std::span<const Token> tokens);

// test-visible: private in Rust
std::optional<rtk::PathBuf> extract_report_arg(std::span<const Token> tokens);

// test-visible: private in Rust
bool has_verify_no_changes_arg(std::span<const Token> tokens);

/// Rust returns `impl Iterator<Item = &'t Token<'a>>`; a C++ equivalent would be a view
/// holding the tokens, so the matches are handed back collected, as
/// `arg_tokenizer::double_dash_flag_values` does. `const Token*` into the caller's slice.
// test-visible: private in Rust
std::vector<const Token*> write_override_tokens(std::span<const Token> tokens);

// test-visible: private in Rust
bool has_write_mode_override(std::span<const Token> tokens);

// test-visible: private in Rust
std::optional<rtk::PathBuf> extract_results_directory_arg(std::span<const Token> tokens,
                                                          TestRunnerMode runner_mode);

// test-visible: private in Rust
binlog::BuildSummary normalize_build_summary(binlog::BuildSummary summary, bool command_success);

// test-visible: private in Rust
binlog::BuildSummary merge_build_summaries(binlog::BuildSummary binlog_summary,
                                           binlog::BuildSummary raw_summary);

// test-visible: private in Rust
binlog::TestSummary normalize_test_summary(binlog::TestSummary summary, bool command_success);

// test-visible: private in Rust
binlog::TestSummary merge_test_summaries(binlog::TestSummary binlog_summary,
                                         binlog::TestSummary raw_summary);

// test-visible: private in Rust
binlog::RestoreSummary normalize_restore_summary(binlog::RestoreSummary summary,
                                                 bool command_success);

// test-visible: private in Rust
binlog::RestoreSummary merge_restore_summaries(binlog::RestoreSummary binlog_summary,
                                               binlog::RestoreSummary raw_summary);

// test-visible: private in Rust
std::string format_issue(const binlog::BinlogIssue& issue, std::string_view kind);

// test-visible: private in Rust
std::string format_build_output(const binlog::BuildSummary& summary, const rtk::Path& _binlog_path);

// test-visible: private in Rust
bool test_needs_raw_fallback(const binlog::TestSummary& summary);

// test-visible: private in Rust
std::string compose_failure_output(bool command_success, bool needs_raw_fallback,
                                   std::string_view stdout_, std::string_view stderr,
                                   std::string_view filtered);

// test-visible: private in Rust
std::string format_test_output(const binlog::TestSummary& summary,
                               const std::vector<binlog::BinlogIssue>& errors,
                               const std::vector<binlog::BinlogIssue>& warnings,
                               const rtk::Path& _binlog_path);

// test-visible: private in Rust
std::string format_restore_output(const binlog::RestoreSummary& summary,
                                  const std::vector<binlog::BinlogIssue>& errors,
                                  const std::vector<binlog::BinlogIssue>& warnings,
                                  const rtk::Path& _binlog_path);

}  // namespace detail

}  // namespace rtk::cmds::dotnet::dotnet_cmd
