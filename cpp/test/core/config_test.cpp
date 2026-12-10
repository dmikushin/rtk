// The Rust module's `#[cfg(test)] mod tests`, translated one `#[test]` per
// `TEST(Config, …)` with the same corpus and assertions.

#include "core/config.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using rtk::core::config::Config;
using rtk::core::retriever::RecoveryMode;

/// `Config::from_toml(content).expect(..)`, the file's own entry point (not the
/// serde `from_toml(const toml::table&)` it overloads).
Config parse(const std::string& content) {
  auto parsed = Config::from_toml(std::string_view(content));
  EXPECT_TRUE(parsed.is_ok()) << (parsed.is_ok() ? "" : parsed.error().to_string());
  return std::move(parsed).unwrap_or_default();
}

}  // namespace

TEST(Config, test_hooks_config_deserialize) {
  const std::string toml = R"(
[hooks]
exclude_commands = ["curl", "gh"]
)";
  Config config = parse(toml);
  EXPECT_EQ(config.hooks.exclude_commands, (std::vector<std::string>{"curl", "gh"}));
}

TEST(Config, test_hooks_config_default_empty) {
  Config config{};
  EXPECT_TRUE(config.hooks.exclude_commands.empty());
  EXPECT_TRUE(config.hooks.transparent_prefixes.empty());
}

TEST(Config, test_hooks_config_transparent_prefixes_deserialize) {
  const std::string toml = R"(
[hooks]
transparent_prefixes = ["direnv exec .", "nix develop --command"]
)";
  Config config = parse(toml);
  EXPECT_EQ(config.hooks.transparent_prefixes,
            (std::vector<std::string>{"direnv exec .", "nix develop --command"}));
}

TEST(Config, test_hooks_config_transparent_prefixes_missing_is_empty) {
  // Older configs that predate this field must still parse.
  const std::string toml = R"(
[hooks]
exclude_commands = ["curl"]
)";
  Config config = parse(toml);
  EXPECT_EQ(config.hooks.exclude_commands, (std::vector<std::string>{"curl"}));
  EXPECT_TRUE(config.hooks.transparent_prefixes.empty());
}

TEST(Config, test_config_without_hooks_section_is_valid) {
  const std::string toml = R"(
[tracking]
enabled = true
history_days = 90
)";
  Config config = parse(toml);
  EXPECT_TRUE(config.hooks.exclude_commands.empty());
}

TEST(Config, test_config_with_removed_settings_still_loads) {
  // Configs written before telemetry, agent instructions and the hook
  // installer were removed carry these settings.
  const std::string toml = R"(
[telemetry]
enabled = true
consent_given = false

[awareness]
level = "full"

[hooks]
exclude_commands = ["curl"]
suppress_hook_warning = true
wrap_fish_scripts = true
)";
  auto parsed = Config::from_toml(std::string_view(toml));
  ASSERT_TRUE(parsed.is_ok()) << "a removed setting must not break the config";
  EXPECT_EQ(parsed.value().hooks.exclude_commands, (std::vector<std::string>{"curl"}));
}

TEST(Config, test_legacy_tee_disabled_maps_to_disabled_mode) {
  const std::string toml = R"(
[tee]
enabled = false
)";
  Config config = parse(toml);
  EXPECT_EQ(config.retriever.mode, RecoveryMode::Disabled);
}

TEST(Config, test_legacy_tee_never_mode_maps_to_disabled_mode) {
  const std::string toml = R"(
[tee]
mode = "never"
)";
  Config config = parse(toml);
  EXPECT_EQ(config.retriever.mode, RecoveryMode::Disabled);
}

TEST(Config, test_legacy_tee_section_maps_to_tee_mode_with_fields) {
  const std::string toml = R"(
[tee]
enabled = true
mode = "failures"
max_files = 7
max_file_size = 4096
directory = "/custom/tee"
)";
  Config config = parse(toml);
  EXPECT_EQ(config.retriever.mode, RecoveryMode::Tee);
  EXPECT_EQ(config.retriever.tee_max_files, 7u);
  EXPECT_EQ(config.retriever.tee_max_file_size, 4096u);
  ASSERT_TRUE(config.retriever.tee_directory.has_value());
  EXPECT_EQ(config.retriever.tee_directory->as_str(), "/custom/tee");
}

TEST(Config, test_retriever_section_wins_over_legacy_tee) {
  const std::string toml = R"(
[retriever]
mode = "sqlite"

[tee]
enabled = false
)";
  Config config = parse(toml);
  EXPECT_EQ(config.retriever.mode, RecoveryMode::Sqlite);
}

TEST(Config, test_migrated_flag_set_only_on_legacy_migration) {
  Config migrated = parse("[tee]\nenabled = true\n");
  EXPECT_TRUE(migrated.migrated_from_legacy_tee);
  Config explicit_ = parse("[retriever]\nmode = \"tee\"\n\n[tee]\nenabled = true\n");
  EXPECT_FALSE(explicit_.migrated_from_legacy_tee);
  Config fresh = parse("");
  EXPECT_FALSE(fresh.migrated_from_legacy_tee);
}

TEST(Config, test_coexisting_tee_fields_merge_as_fallback) {
  const std::string toml =
      "[retriever]\nretention_days = 90\nmode = \"tee\"\n\n[tee]\nmax_files = 100\ndirectory = "
      "\"/mnt/big-disk/tee\"\n";
  Config config = parse(toml);
  EXPECT_EQ(config.retriever.mode, RecoveryMode::Tee);
  EXPECT_EQ(config.retriever.retention_days, 90u);
  EXPECT_EQ(config.retriever.tee_max_files, 100u);
  ASSERT_TRUE(config.retriever.tee_directory.has_value());
  EXPECT_EQ(config.retriever.tee_directory->as_str(), "/mnt/big-disk/tee");
  EXPECT_FALSE(config.migrated_from_legacy_tee);
}

TEST(Config, test_explicit_retriever_field_beats_legacy_tee_field) {
  const std::string toml = "[retriever]\ntee_max_files = 5\n\n[tee]\nmax_files = 100\n";
  Config config = parse(toml);
  EXPECT_EQ(config.retriever.tee_max_files, 5u);
}

TEST(Config, test_legacy_always_is_preserved_not_downgraded) {
  Config config = parse("[tee]\nmode = \"always\"\n");
  EXPECT_EQ(config.retriever.mode, RecoveryMode::Tee);
  EXPECT_TRUE(config.retriever.tee_on_success)
      << "legacy always must keep archiving successful runs";
  Config failures = parse("[tee]\nmode = \"failures\"\n");
  EXPECT_FALSE(failures.retriever.tee_on_success);
  std::string rewritten =
      rtk::core::config::detail::apply_recall_mode("[tee]\nmode = \"always\"\n", RecoveryMode::Tee)
          .expect("valid rewrite");
  EXPECT_TRUE(parse(rewritten).retriever.tee_on_success)
      << "rtk config recall must carry the always intent over too";
}

TEST(Config, test_notice_flags_track_migration_outcome) {
  Config disabled = parse("[tee]\nenabled = false\n");
  EXPECT_FALSE(disabled.migrated_from_legacy_tee)
      << "a user who disabled tee must not get the file-mode-kept notice";
  Config kept = parse("[tee]\nenabled = true\n");
  EXPECT_TRUE(kept.migrated_from_legacy_tee);
  Config merged = parse("[retriever]\nretention_days = 90\n\n[tee]\nmax_files = 100\n");
  EXPECT_TRUE(merged.legacy_tee_fields_merged)
      << "coexisting legacy values still in effect must be disclosed";
  EXPECT_FALSE(merged.migrated_from_legacy_tee);
  Config clean = parse("[retriever]\nmode = \"sqlite\"\n");
  EXPECT_FALSE(clean.legacy_tee_fields_merged);
}

TEST(Config, test_migration_paths_agree_on_every_legacy_shape) {
  const std::vector<std::string> modes = {
      "",
      "mode = \"failures\"\n",
      "mode = \"always\"\n",
      "mode = \"never\"\n",
  };
  const std::vector<std::string> enableds = {"", "enabled = true\n", "enabled = false\n"};
  const std::vector<std::string> retrievers = {
      "",
      "[retriever]\nretention_days = 90\n\n",
      "[retriever]\ntee_max_files = 5\n\n",
  };
  for (const std::string& m : modes) {
    for (const std::string& e : enableds) {
      for (const std::string& r : retrievers) {
        const std::string orig =
            r + "[tee]\n" + m + e + "max_files = 100\ndirectory = \"/big\"\n";
        auto loaded_result = Config::from_toml(std::string_view(orig));
        ASSERT_TRUE(loaded_result.is_ok()) << orig;
        const auto loaded = loaded_result.value().retriever;
        auto rewritten_result =
            rtk::core::config::detail::apply_recall_mode(orig, loaded.mode);
        ASSERT_TRUE(rewritten_result.is_ok()) << orig;
        const std::string& rewritten = rewritten_result.value();
        auto reloaded_result = Config::from_toml(std::string_view(rewritten));
        ASSERT_TRUE(reloaded_result.is_ok()) << rewritten;
        const auto reloaded = reloaded_result.value().retriever;
        EXPECT_EQ(loaded.mode, reloaded.mode) << "Config::load and rtk config recall must agree on: " << orig;
        EXPECT_EQ(loaded.tee_max_files, reloaded.tee_max_files)
            << "Config::load and rtk config recall must agree on: " << orig;
        EXPECT_EQ(loaded.tee_max_file_size, reloaded.tee_max_file_size)
            << "Config::load and rtk config recall must agree on: " << orig;
        EXPECT_EQ(loaded.tee_directory, reloaded.tee_directory)
            << "Config::load and rtk config recall must agree on: " << orig;
      }
    }
  }
}

TEST(Config, test_no_tee_section_defaults_to_sqlite) {
  Config config = parse("");
  EXPECT_EQ(config.retriever.mode, RecoveryMode::Sqlite);
}

TEST(Config, test_apply_recall_mode_preserves_other_content) {
  const std::string input =
      "# my personal notes\n[hooks]\nexclude_commands = [\"curl\"]\n\n[tee]\nenabled = "
      "true\nmode = \"failures\"\n";
  std::string out = rtk::core::config::detail::apply_recall_mode(input, RecoveryMode::Sqlite)
                        .expect("valid");
  EXPECT_TRUE(out.find("# my personal notes") != std::string::npos);
  EXPECT_TRUE(out.find("exclude_commands = [\"curl\"]") != std::string::npos);
  EXPECT_TRUE(out.find("[tee]") == std::string::npos) << "legacy section must be removed";
  EXPECT_TRUE(out.find("[retriever]") != std::string::npos);
  EXPECT_TRUE(out.find("mode = \"sqlite\"") != std::string::npos);
  Config reparsed = parse(out);
  EXPECT_EQ(reparsed.retriever.mode, RecoveryMode::Sqlite);
}

TEST(Config, test_apply_recall_mode_updates_existing_retriever) {
  const std::string input = "[retriever]\nmode = \"sqlite\"\nmax_entries = 50\n";
  std::string out = rtk::core::config::detail::apply_recall_mode(input, RecoveryMode::Tee)
                        .expect("valid");
  EXPECT_TRUE(out.find("mode = \"tee\"") != std::string::npos);
  EXPECT_TRUE(out.find("max_entries = 50") != std::string::npos) << "sibling keys preserved";
}

TEST(Config, test_apply_recall_mode_replaces_scalar_retriever_key) {
  auto out = rtk::core::config::detail::apply_recall_mode("retriever = \"sqlite\"\n",
                                                          RecoveryMode::Tee);
  ASSERT_TRUE(out.is_ok()) << "must not panic on a scalar retriever key";
  Config reparsed = parse(out.value());
  EXPECT_EQ(reparsed.retriever.mode, RecoveryMode::Tee);
}

TEST(Config, test_apply_recall_mode_from_empty_file) {
  std::string out = rtk::core::config::detail::apply_recall_mode("", RecoveryMode::Disabled)
                        .expect("valid");
  Config reparsed = parse(out);
  EXPECT_EQ(reparsed.retriever.mode, RecoveryMode::Disabled);
}

TEST(Config, test_apply_recall_mode_carries_legacy_tee_fields) {
  const std::string input = "[tee]\nmax_files = 7\ndirectory = \"/custom/tee\"\n";
  std::string out = rtk::core::config::detail::apply_recall_mode(input, RecoveryMode::Tee)
                        .expect("valid");
  Config reparsed = parse(out);
  EXPECT_EQ(reparsed.retriever.mode, RecoveryMode::Tee);
  EXPECT_EQ(reparsed.retriever.tee_max_files, 7u);
  ASSERT_TRUE(reparsed.retriever.tee_directory.has_value());
  EXPECT_EQ(reparsed.retriever.tee_directory->as_str(), "/custom/tee");
}

TEST(Config, test_apply_recall_mode_rejects_negative_legacy_count) {
  EXPECT_TRUE(Config::from_toml(std::string_view("[tee]\nmax_files = -1\n")).is_err());
  auto err = rtk::core::config::detail::apply_recall_mode("[tee]\nmax_files = -1\n",
                                                          RecoveryMode::Tee);
  ASSERT_TRUE(err.is_err()) << "a negative count is rejected, as on load";
  EXPECT_TRUE(err.error().to_string().find("[tee].max_files") != std::string::npos)
      << err.error().to_string();
}

// `rtk config` itself: the pretty document `save`/`show_config` print, byte for
// byte against the Rust binary's output for the same configuration.
TEST(Config, to_string_pretty_matches_the_toml_crate) {
  Config config{};
  EXPECT_EQ(rtk::core::config::pretty_document(config),
            "[tracking]\n"
            "enabled = true\n"
            "history_days = 90\n"
            "\n"
            "[display]\n"
            "colors = true\n"
            "emoji = true\n"
            "max_width = 120\n"
            "\n"
            "[filters]\n"
            "ignore_dirs = [\n"
            "    \".git\",\n"
            "    \"node_modules\",\n"
            "    \"target\",\n"
            "    \"__pycache__\",\n"
            "    \".venv\",\n"
            "    \"vendor\",\n"
            "]\n"
            "ignore_files = [\n"
            "    \"*.lock\",\n"
            "    \"*.min.js\",\n"
            "    \"*.min.css\",\n"
            "]\n"
            "\n"
            "[retriever]\n"
            "mode = \"sqlite\"\n"
            "max_entry_bytes = 10485760\n"
            "max_entries = 200\n"
            "retention_days = 30\n"
            "compression = true\n"
            "tee_max_files = 20\n"
            "tee_max_file_size = 1048576\n"
            "tee_on_success = false\n"
            "\n"
            "[hooks]\n"
            "exclude_commands = []\n"
            "transparent_prefixes = []\n"
            "\n"
            "[limits]\n"
            "grep_max_results = 200\n"
            "grep_max_per_file = 25\n"
            "status_max_files = 15\n"
            "status_max_untracked = 10\n"
            "passthrough_max_chars = 2000\n");
}

// Shapes beyond the Rust module's own corpus, checked against the toml_edit
// crate the same way: `rtk config recall` must leave every byte it did not
// change exactly as it found it.
TEST(Config, apply_recall_mode_matches_toml_edit_on_document_shapes) {
  struct Case {
    std::string mode;
    std::string input;
    std::string output;
  };
  const std::vector<Case> cases = {
      // A top-level `retriever` keeps the space between the key and its `=`,
      // which a table header then prints inside the brackets.
      {"tee", "retriever = \"sqlite\" # c\n", "[retriever ]\nmode = \"tee\"\n"},
      {"tee", "retriever=\"sqlite\"\n", "[retriever]\nmode = \"tee\"\n"},
      // A table made where a top-level key was starts with the blank line a
      // new table's header carries.
      {"tee", "foo = 1\nretriever = 5\n", "foo = 1\n\n[retriever ]\nmode = \"tee\"\n"},
      // A key keeps the spacing before its `=`; the value follows one space.
      {"tee", "[retriever]\nmode   =   \"sqlite\"\n", "[retriever]\nmode   = \"tee\"\n"},
      // A header's own indentation and trailing comment survive.
      {"tee", "  [retriever]\n  mode = \"sqlite\"\n", "  [retriever]\n  mode = \"tee\"\n"},
      {"tee", "[retriever] # keep\nmode = \"sqlite\"\n", "[retriever] # keep\nmode = \"tee\"\n"},
      // A table without a prefix prints no blank line before itself.
      {"tee", "[hooks]\nx = 1\n[zzz]\ny = 2\n", "[hooks]\nx = 1\n[zzz]\ny = 2\n\n[retriever]\nmode = \"tee\"\n"},
      // The removed table's prefix goes with it; what followed its body stays.
      {"tee", "[hooks]\nx = 1\n\n[tee]\nenabled = true\n\n# tail\n",
       "[hooks]\nx = 1\n\n[retriever]\nmode = \"tee\"\n\n# tail\n"},
      // An inline table takes the key before its closing brace, preserving the
      // file's own spacing around the braces.
      {"tee", "retriever = { max_entries = 3 }\n",
       "retriever = { max_entries = 3 , mode = \"tee\" }\n"},
      {"tee", "retriever={max_entries=3}\n", "retriever={max_entries=3, mode = \"tee\" }\n"},
      {"tee", "retriever = {}\n", "retriever = { mode = \"tee\" }\n"},
      // A dotted key is a table to the edit: the new key joins it as one.
      {"tee", "retriever.max_entries = 3\n",
       "retriever.max_entries = 3\nretriever.mode = \"tee\"\n"},
      {"tee", "retriever.mode = \"sqlite\"\nretriever.max_entries = 3\n",
       "retriever.mode = \"tee\"\nretriever.max_entries = 3\n"},
      // An implicit `[retriever]` parent is printed just before its first
      // sub-table; a dotted key already is one, so nothing is printed.
      {"tee", "[retriever.sub]\nx = 1\n", "[retriever]\nmode = \"tee\"\n[retriever.sub]\nx = 1\n"},
      {"tee", "retriever.max = 1\n\n[retriever.sub]\nx = 1\n",
       "retriever.max = 1\nretriever.mode = \"tee\"\n\n[retriever.sub]\nx = 1\n"},
      // A top-level `tee` is the legacy section in whatever shape it takes.
      {"tee", "tee = { max_files = 7 }\n", "[retriever]\nmode = \"tee\"\ntee_max_files = 7\n"},
      {"tee", "tee.max_files = 7\n", "[retriever]\nmode = \"tee\"\ntee_max_files = 7\n"},
      {"tee", "tee = 5\n", "[retriever]\nmode = \"tee\"\n"},
      // CRLF input prints LF, as toml_edit normalises it away.
      {"tee", "[hooks]\r\nx = 1\r\n", "[hooks]\nx = 1\n\n[retriever]\nmode = \"tee\"\n"},
  };
  for (const Case& c : cases) {
    RecoveryMode mode = RecoveryMode::Sqlite;
    if (c.mode == "tee") mode = RecoveryMode::Tee;
    if (c.mode == "disabled") mode = RecoveryMode::Disabled;
    auto out = rtk::core::config::detail::apply_recall_mode(c.input, mode);
    ASSERT_TRUE(out.is_ok()) << c.input;
    EXPECT_EQ(out.value(), c.output) << "input: " << c.input;
  }
}

// `Config::from_toml` reports what serde does, path included, so a broken
// config.toml names the key at fault.
TEST(Config, from_toml_reports_serde_errors_with_the_key_path) {
  struct Case {
    std::string input;
    std::string message;
  };
  const std::vector<Case> cases = {
      {"[tracking]\nenabled = true\n", "missing field `history_days`\nin `tracking`"},
      {"[tracking]\nenabled = \"yes\"\nhistory_days = 90\n",
       "invalid type: string \"yes\", expected a boolean\nin `tracking.enabled`"},
      {"tracking = 5\n", "invalid type: integer `5`, expected struct TrackingConfig\nin `tracking`"},
      {"tracking = []\n",
       "invalid length 0, expected struct TrackingConfig with 3 elements\nin `tracking`"},
      {"[display]\ncolors = true\nemoji = true\nmax_width = -1\n",
       "invalid value: integer `-1`, expected usize\nin `display.max_width`"},
      {"[display]\ncolors = true\nemoji = true\nmax_width = 12.5\n",
       "invalid type: floating point `12.5`, expected usize\nin `display.max_width`"},
      {"[display]\ncolors = [1]\n",
       "invalid type: sequence, expected a boolean\nin `display.colors`"},
      {"[tracking]\nenabled = true\nhistory_days = 99999999999\n",
       "invalid value: integer `99999999999`, expected u32\nin `tracking.history_days`"},
      {"[hooks]\nexclude_commands = 5\n",
       "invalid type: integer `5`, expected a sequence\nin `hooks.exclude_commands`"},
      {"[hooks]\nexclude_commands = [1]\n",
       "invalid type: integer `1`, expected a string\nin `hooks.exclude_commands`"},
      {"hooks = [\"curl\"]\n", "invalid type: string \"curl\", expected a sequence\nin `hooks`"},
      {"hooks = 3\n", "invalid type: integer `3`, expected struct HooksConfig\nin `hooks`"},
      {"tee = 3\n", "invalid type: integer `3`, expected struct LegacyTeeConfig\nin `tee`"},
      {"[tee]\nenabled = 3\n", "invalid type: integer `3`, expected a boolean\nin `tee.enabled`"},
      {"[tee]\nmax_files = -1\n", "invalid value: integer `-1`, expected usize\nin `tee.max_files`"},
      {"[tee]\ndirectory = 5\n", "invalid type: integer `5`, expected path string\nin `tee.directory`"},
      {"[tracking]\nenabled = true\nhistory_days = 90\ndatabase_path = 5\n",
       "invalid type: integer `5`, expected path string\nin `tracking.database_path`"},
      {"[limits]\ngrep_max_results = \"x\"\n",
       "invalid type: string \"x\", expected usize\nin `limits.grep_max_results`"},
      {"[filters]\nignore_dirs = \"x\"\n",
       "invalid type: string \"x\", expected a sequence\nin `filters.ignore_dirs`"},
      {"[filters]\nignore_dirs = [\"a\"]\n", "missing field `ignore_files`\nin `filters`"},
  };
  for (const Case& c : cases) {
    auto r = Config::from_toml(std::string_view(c.input));
    ASSERT_TRUE(r.is_err()) << c.input;
    EXPECT_EQ(r.error().to_string(), c.message) << "input: " << c.input;
  }
}
