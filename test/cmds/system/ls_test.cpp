// Port of the `#[cfg(test)] mod tests` block of src/cmds/system/ls.rs.

#include "cmds/system/ls.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "compat/str.hpp"
#include "core/arg_tokenizer.hpp"
#include "core/tracking.hpp"
#include "core/truncate.hpp"

namespace {

using rtk::cmds::system::ls::detail::build_child_args;
using rtk::cmds::system::ls::detail::compact_ls;
using rtk::cmds::system::ls::detail::CompactLs;
using rtk::cmds::system::ls::detail::dangling_value_flag;
using rtk::cmds::system::ls::detail::Flavor;
using rtk::cmds::system::ls::detail::hidden_hint;
using rtk::cmds::system::ls::detail::human_size;
using rtk::cmds::system::ls::detail::is_dotdir;
using rtk::cmds::system::ls::detail::LS_DATE_RE;
using rtk::cmds::system::ls::detail::LsPlan;
using rtk::cmds::system::ls::detail::parse_ls_line;
using rtk::cmds::system::ls::detail::perms_to_octal;
using rtk::cmds::system::ls::detail::plan;
using rtk::cmds::system::ls::detail::plan_for;
using rtk::cmds::system::ls::detail::render;
using rtk::cmds::system::ls::detail::resolve_abbrev;
using rtk::cmds::system::ls::detail::shows_dotfiles;
using rtk::core::truncate::CAP_INVENTORY;

using rtk::core::arg_tokenizer::TakesValueRow;
using rtk::core::arg_tokenizer::TokenKind;
using rtk::core::arg_tokenizer::ValueSpec;

/// The long options both flavours share: every one GNU ls has, with the spec each takes.
std::vector<TakesValueRow> LONG_ROWS() {
  return {
      TakesValueRow{TokenKind::Long,
                    {"all", "almost-all", "author", "context", "dereference",
                     "dereference-command-line", "dereference-command-line-symlink-to-dir",
                     "directory", "dired", "escape", "file-type", "full-time",
                     "group-directories-first", "help", "hide-control-chars", "human-readable",
                     "ignore-backups", "inode", "kibibytes", "literal", "no-group",
                     "numeric-uid-gid", "quote-name", "recursive", "reverse",
                     "show-control-chars", "si", "size", "version", "zero"},
                    std::nullopt},
      TakesValueRow{TokenKind::Long, {"classify", "color", "hyperlink"},
                    rtk::cmds::system::ls::detail::WHEN},
      TakesValueRow{TokenKind::Long,
                    {"block-size", "format", "hide", "ignore", "indicator-style",
                     "quoting-style", "sort", "tabsize", "time", "time-style", "width"},
                    rtk::cmds::system::ls::detail::MANDATORY},
  };
}

TEST(ls, test_grammars_match_their_tables) {
  struct Flavour {
    const rtk::core::arg_tokenizer::Grammar* grammar;
    TakesValueRow short_row;
  };
  const Flavour flavours[] = {
      {&rtk::cmds::system::ls::detail::GNU_GRAMMAR,
       TakesValueRow{TokenKind::Short, {"I", "T", "w"}, rtk::cmds::system::ls::detail::MANDATORY}},
      {&rtk::cmds::system::ls::detail::BSD_GRAMMAR,
       TakesValueRow{TokenKind::Short, {"D"}, rtk::cmds::system::ls::detail::MANDATORY}},
  };
  for (const auto& flavour : flavours) {
    std::vector<TakesValueRow> table = LONG_ROWS();
    table.push_back(flavour.short_row);
    rtk::core::arg_tokenizer::assert_takes_value_table(*flavour.grammar, table);
  }
}

TEST(ls, test_compact_basic) {
  std::string input =
      "total 48\n"
      "drwxr-xr-x  2 user  staff    64 Jan  1 12:00 .\n"
      "drwxr-xr-x  2 user  staff    64 Jan  1 12:00 ..\n"
      "drwxr-xr-x  2 user  staff    64 Jan  1 12:00 src\n"
      "-rw-r--r--  1 user  staff  1234 Jan  1 12:00 Cargo.toml\n"
      "-rw-r--r--  1 user  staff  5678 Jan  1 12:00 README.md\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_TRUE(rtk::str::contains(out.entries, "src/"));
  EXPECT_TRUE(rtk::str::contains(out.entries, "Cargo.toml"));
  EXPECT_TRUE(rtk::str::contains(out.entries, "README.md"));
  EXPECT_FALSE(rtk::str::contains(out.entries, "1.2K"));
  EXPECT_FALSE(rtk::str::contains(out.entries, "5.5K"));
  EXPECT_FALSE(rtk::str::contains(out.entries, "drwx"));  // no permissions
  EXPECT_FALSE(rtk::str::contains(out.entries, "staff"));  // no group
  EXPECT_FALSE(rtk::str::contains(out.entries, "total"));  // no total
  EXPECT_FALSE(rtk::str::contains(out.entries, "\n.\n"));  // no . entry
  EXPECT_FALSE(rtk::str::contains(out.entries, "\n..\n"));  // no .. entry
}

TEST(ls, test_compact_filters_noise) {
  std::string input =
      "total 8\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 node_modules\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 .git\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 target\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 src\n"
      "-rw-r--r--  1 user  staff  100 Jan  1 12:00 main.rs\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_FALSE(rtk::str::contains(out.entries, "node_modules"));
  EXPECT_FALSE(rtk::str::contains(out.entries, ".git"));
  EXPECT_FALSE(rtk::str::contains(out.entries, "target"));
  EXPECT_TRUE(rtk::str::contains(out.entries, "src/"));
  EXPECT_TRUE(rtk::str::contains(out.entries, "main.rs"));
}

TEST(ls, test_compact_hidden_noise_dirs) {
  std::string input =
      "total 8\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 node_modules\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 .git\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 target\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 src\n"
      "-rw-r--r--  1 user  staff  100 Jan  1 12:00 main.rs\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_EQ(out.filtered, (std::vector<std::string>{"node_modules/", ".git/", "target/"}))
      << "every noise dir the child printed is recorded";

  CompactLs all = compact_ls(input, true, false);
  EXPECT_TRUE(all.filtered.empty()) << "-a shows noise dirs, nothing hidden";
}

TEST(ls, test_compact_hidden_unparsable_line) {
  // A non-dotdir line the date regex can't parse is silently dropped —
  // it must be collected as hidden so the caller emits a recovery hint.
  std::string input =
      "total 8\n"
      "-rw-r--r--  1 user  staff  100 Jan  1 12:00 main.rs\n"
      "garbage line without date anchor\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_TRUE(rtk::str::contains(out.entries, "main.rs"));
  EXPECT_EQ(out.filtered, (std::vector<std::string>{"garbage line without date anchor"}));
}

TEST(ls, test_compact_hidden_clean_listing) {
  std::string input =
      "total 8\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 src\n"
      "-rw-r--r--  1 user  staff  100 Jan  1 12:00 main.rs\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_TRUE(out.filtered.empty()) << "nothing dropped, no hint expected";
}

TEST(ls, test_compact_only_noise_dirs_keeps_hidden) {
  // Directory containing only noise dirs: output collapses to (empty),
  // but RTK-filtered entries must survive so the agent knows they exist.
  std::string input =
      "total 8\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 node_modules\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 .git\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_EQ(out.entries, "(empty)\n");
  EXPECT_EQ(out.parsed_count, size_t{2});
  EXPECT_EQ(out.filtered, (std::vector<std::string>{"node_modules/", ".git/"}));
}

/// Pins the GNU grammar regardless of the host, so these expectations describe one `ls`
/// rather than whichever one the test machine ships.
LsPlan plan_of(const std::vector<std::string>& args) { return plan_for(args, Flavor::Gnu); }

LsPlan plan_bsd(const std::vector<std::string>& args) { return plan_for(args, Flavor::Bsd); }

TEST(ls, test_shows_dotfiles_flags) {
  EXPECT_TRUE(plan_of({"-a"}).show_all);
  EXPECT_TRUE(plan_of({"-A"}).show_all);
  EXPECT_TRUE(plan_of({"-lA", "."}).show_all);
  EXPECT_TRUE(plan_of({"--all"}).show_all);
  EXPECT_TRUE(plan_of({"--almost-all"}).show_all);
  EXPECT_FALSE(plan_of({"-l", "."}).show_all);
  EXPECT_FALSE(plan_of({"--author"}).show_all);
}

TEST(ls, test_plan_double_dash_makes_following_arg_a_path) {
  LsPlan p = plan_of({"--", "-al"});
  EXPECT_EQ(p.child_args, (std::vector<std::string>{"-l", "--", "-al"}));
  EXPECT_FALSE(p.show_all);
  EXPECT_FALSE(p.show_long);
}

TEST(ls, test_plan_keeps_flag_value_with_its_flag_when_a_path_comes_first) {
  LsPlan p = plan_of({"dir", "-I", "pattern"});
  EXPECT_EQ(p.child_args, (std::vector<std::string>{"-l", "-I", "pattern", "--", "dir"}));
}

TEST(ls, test_plan_flag_value_looking_like_a_flag_is_not_read_as_one) {
  LsPlan p = plan_of({"-I", "-al"});
  EXPECT_EQ(p.child_args, (std::vector<std::string>{"-l", "-I", "-al", "--", "."}));
  EXPECT_FALSE(p.show_all);
  EXPECT_FALSE(p.show_long);
}

TEST(ls, test_plan_separate_format_value_implies_long_listing) {
  EXPECT_TRUE(plan_of({"--format", "long"}).show_long);
  EXPECT_TRUE(plan_of({"--format=long"}).show_long);
  EXPECT_TRUE(plan_of({"--format", "verbose"}).show_long);
  EXPECT_FALSE(plan_of({"--format", "across"}).show_long);
}

TEST(ls, test_plan_numeric_uid_gid_implies_long_listing_in_every_spelling) {
  EXPECT_TRUE(plan_of({"-n"}).show_long);
  EXPECT_TRUE(plan_of({"--numeric-uid-gid"}).show_long);
  EXPECT_TRUE(plan_of({"--numeric"}).show_long);
}

TEST(ls, test_plan_full_time_implies_long_listing) {
  EXPECT_TRUE(plan_of({"--full-time"}).show_long);
  EXPECT_TRUE(plan_bsd({"--full-time"}).show_long);
}

TEST(ls, test_plan_color_optional_value_leaves_next_arg_a_path) {
  // `ls --color always` lists a file named `always`; the value only ever attaches.
  LsPlan p = plan_of({"--color", "always"});
  EXPECT_EQ(p.child_args, (std::vector<std::string>{"-l", "--color", "--", "always"}));
  EXPECT_EQ(plan_of({"--color=always"}).child_args,
            (std::vector<std::string>{"-l", "--color=always", "--", "."}));
}

TEST(ls, test_plan_resolves_unambiguous_long_abbreviation) {
  // Real `ls --sor time` sorts by time, so the value must not become a path.
  LsPlan p = plan_of({"--sor", "time", "dir"});
  EXPECT_EQ(p.child_args, (std::vector<std::string>{"-l", "--sor=time", "--", "dir"}));
  EXPECT_TRUE(plan_of({"--forma", "long"}).show_long);
  EXPECT_TRUE(plan_of({"--alm"}).show_all);
}

TEST(ls, test_plan_leaves_ambiguous_abbreviation_for_ls_to_reject) {
  // `--ign` spans --ignore and --ignore-backups; ls errors, so RTK must not guess.
  LsPlan p = plan_of({"--ign", "beta*"});
  EXPECT_EQ(p.child_args, (std::vector<std::string>{"-l", "--ign", "--", "beta*"}));
}

TEST(ls, test_plan_short_cluster_still_expands) {
  LsPlan p = plan_of({"-la"});
  EXPECT_EQ(p.child_args, (std::vector<std::string>{"-la", "--", "."}));
  EXPECT_TRUE(p.show_all);
  EXPECT_TRUE(p.show_long);
  LsPlan almost = plan_of({"-lA"});
  EXPECT_EQ(almost.child_args, (std::vector<std::string>{"-l", "-A", "--", "."}));
  EXPECT_TRUE(almost.show_all);
  // -h is dropped because RTK renders sizes itself; -1 is a flag, not a digit-run value.
  EXPECT_EQ(plan_of({"-lh1"}).child_args, (std::vector<std::string>{"-l", "-1", "--", "."}));
}

TEST(ls, test_plan_defaults_to_current_dir) {
  EXPECT_EQ(plan_of({}).child_args, (std::vector<std::string>{"-l", "--", "."}));
}

TEST(ls, test_host_flavor_follows_the_target) {
#ifdef __APPLE__
  const Flavor expected = Flavor::Bsd;
#else
  const Flavor expected = Flavor::Gnu;
#endif
  EXPECT_EQ(rtk::cmds::system::ls::detail::HOST_FLAVOR, expected);
}

TEST(ls, test_plan_bsd_boolean_short_flags_do_not_eat_the_path) {
  // -I/-T/-w are booleans on BSD, so the path must stay behind the `--`; ahead of it,
  // BSD's non-permuting getopt would list `--` and the current directory too.
  EXPECT_EQ(plan_bsd({"-lT", "/tmp"}).child_args,
            (std::vector<std::string>{"-l", "-T", "--", "/tmp"}));
  EXPECT_EQ(plan_bsd({"-lw", "/tmp"}).child_args,
            (std::vector<std::string>{"-l", "-w", "--", "/tmp"}));
  EXPECT_EQ(plan_bsd({"-lI", "/tmp"}).child_args,
            (std::vector<std::string>{"-l", "-I", "--", "/tmp"}));
}

TEST(ls, test_plan_bsd_date_format_flag_keeps_its_value) {
  EXPECT_EQ(plan_bsd({"-D", "%F", "/tmp"}).child_args,
            (std::vector<std::string>{"-l", "-D", "%F", "--", "/tmp"}));
}

TEST(ls, test_plan_long_flag_with_a_rejected_value_is_still_forwarded) {
  // `--all=x` is an error real ls reports with exit 2; dropping it as if it were a bare
  // `--all` would turn that into a successful listing.
  EXPECT_EQ(plan_of({"--all=x"}).child_args, (std::vector<std::string>{"-la", "--all=x", "--", "."}));
  EXPECT_EQ(plan_of({"--all"}).child_args, (std::vector<std::string>{"-la", "--", "."}));
}

TEST(ls, test_plan_drops_human_readable_long_aliases) {
  // They pre-format sizes RTK renders itself, leaving `200K` where a byte count belongs.
  EXPECT_EQ(plan_of({"--human-readable", "big.bin"}).child_args,
            (std::vector<std::string>{"-l", "--", "big.bin"}));
  EXPECT_EQ(plan_of({"--si"}).child_args, (std::vector<std::string>{"-l", "--", "."}));
  EXPECT_EQ(plan_of({"-h"}).child_args, (std::vector<std::string>{"-l", "--", "."}));
}

TEST(ls, test_plan_resolves_abbreviated_format_value) {
  EXPECT_TRUE(plan_of({"--format=lon"}).show_long);
  EXPECT_TRUE(plan_of({"--format", "verb"}).show_long);
  EXPECT_FALSE(plan_of({"--format=acr"}).show_long);
  // `ver` spans verbose and vertical: ambiguous, as real ls reports.
  EXPECT_FALSE(plan_of({"--format=ver"}).show_long);
}

TEST(ls, test_plan_flag_awaiting_a_value_goes_last_instead_of_eating_the_boundary) {
  // Ahead of the `--` these swallow it, so ls reports a bad argument value instead of the
  // missing one; last, the child sees no value at all and says so.
  EXPECT_EQ(plan_of({"-a", "--indicator-style"}).child_args,
            (std::vector<std::string>{"-la", ".", "--indicator-style"}));
  EXPECT_EQ(plan_of({"sub", "-I"}).child_args, (std::vector<std::string>{"-l", "sub", "-I"}));
  // An optional-value flag is not waiting for anything.
  EXPECT_EQ(plan_of({"--color"}).child_args, (std::vector<std::string>{"-l", "--color", "--", "."}));
}

TEST(ls, test_compact_records_dot_noise_dir_when_child_printed_it) {
  // Child ran with -A but RTK was told not to show all: the dot noise
  // dir must be recorded, never silently vanish.
  std::string input =
      "total 8\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 .git\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 node_modules\n"
      "-rw-r--r--  1 user  staff  100 Jan  1 12:00 README.md\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_FALSE(rtk::str::contains(out.entries, ".git"));
  EXPECT_EQ(out.filtered, (std::vector<std::string>{".git/", "node_modules/"}));
}

TEST(ls, test_hidden_hint_none_when_empty) {
  EXPECT_FALSE(hidden_hint({}, {}).has_value());
}

TEST(ls, test_hidden_hint_truncation_note_and_one_shot_command) {
  std::vector<std::string> noise = {"node_modules/", "target/"};
  std::optional<std::string> hint = hidden_hint({}, noise);
  ASSERT_TRUE(hint.has_value()) << "hint for hidden entries";
  EXPECT_TRUE(rtk::str::starts_with(*hint, "... (2 filtered)"));
  EXPECT_FALSE(rtk::str::contains(*hint, "use -a"))
      << "standard ls flags are not RTK's job to teach: " << *hint;
  EXPECT_FALSE(rtk::str::contains(*hint, "full output"))
      << "must not point at already-seen output: " << *hint;
  // Recovery availability depends on environment; when present the hint
  // is the standard one-shot retrieval command over the hidden entries.
  if (rtk::str::lines(*hint).size() > 1) {
    EXPECT_TRUE(rtk::str::contains(*hint, "[see remaining: tail -n +1 ") ||
                rtk::str::contains(*hint, "hidden: rtk recall "))
        << "recovery hint must be a standard retrieval form: " << *hint;
  }
}

TEST(ls, test_hidden_hint_note_variants) {
  std::vector<std::string> t = {"x  1B"};
  std::vector<std::string> f = {"target/"};
  EXPECT_TRUE(rtk::str::starts_with(*hidden_hint(t, {}), "... (1 more)"));
  EXPECT_TRUE(rtk::str::starts_with(*hidden_hint({}, f), "... (1 filtered)"));
  EXPECT_TRUE(rtk::str::starts_with(*hidden_hint(t, f), "... (1 more, 1 filtered)"));
}

TEST(ls, test_compact_truncates_past_cap) {
  std::string input = "total 0\n";
  for (int i = 0; i < 60; i++) {
    input += fmt::format("-rw-r--r--  1 user  staff  100 Jan  1 12:00 file{:02}.txt\n", i);
  }
  CompactLs out = compact_ls(input, false, false);
  EXPECT_EQ(rtk::str::lines(out.entries).size(), CAP_INVENTORY);
  EXPECT_EQ(out.truncated.size(), size_t{60} - CAP_INVENTORY);
  EXPECT_TRUE(rtk::str::contains(out.entries, "file00.txt"));
  EXPECT_FALSE(rtk::str::contains(out.entries, "file59.txt"));
  bool recoverable = false;
  for (const auto& l : out.truncated) {
    if (rtk::str::contains(l, "file59.txt")) recoverable = true;
  }
  EXPECT_TRUE(recoverable) << "overflow entries must be recoverable via the tee file";
}

TEST(ls, test_compact_no_truncation_under_cap) {
  std::string input =
      "total 8\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 src\n"
      "-rw-r--r--  1 user  staff  100 Jan  1 12:00 main.rs\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_TRUE(out.truncated.empty());
}

TEST(ls, test_compact_show_all) {
  std::string input =
      "total 8\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 .git\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 src\n";
  CompactLs out = compact_ls(input, true, false);
  EXPECT_TRUE(rtk::str::contains(out.entries, ".git/"));
  EXPECT_TRUE(rtk::str::contains(out.entries, "src/"));
}

TEST(ls, test_compact_empty) {
  std::string input = "total 0\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_EQ(out.entries, "(empty)\n");
}

TEST(ls, test_compact_empty_chinese_locale) {
  std::string input =
      "total 8\n"
      "drwxr-xr-x  2 user user  4096  1月  1 12:00 .\n"
      "drwxr-xr-x 16 user user 20480  1月  1 12:00 ..\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_EQ(out.parsed_count, size_t{0});
  EXPECT_EQ(out.entries, "(empty)\n");
}

TEST(ls, test_compact_empty_english_locale) {
  std::string input =
      "total 0\n"
      "drwxr-xr-x  2 lumin  wheel  64 Apr 23 00:37 .\n"
      "drwxr-xr-x 16 root  wheel 164576 Apr 23 00:37 ..\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_EQ(out.parsed_count, size_t{0});
  EXPECT_EQ(out.entries, "(empty)\n");
}

TEST(ls, test_human_size) {
  EXPECT_EQ(human_size(0), "0B");
  EXPECT_EQ(human_size(500), "500B");
  EXPECT_EQ(human_size(1024), "1.0K");
  EXPECT_EQ(human_size(1234), "1.2K");
  EXPECT_EQ(human_size(1'048'576), "1.0M");
  EXPECT_EQ(human_size(2'500'000), "2.4M");
}

TEST(ls, test_compact_handles_filenames_with_spaces) {
  std::string input =
      "total 8\n"
      "-rw-r--r--  1 user  staff  1234 Jan  1 12:00 my file.txt\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_TRUE(rtk::str::contains(out.entries, "my file.txt"));
}

TEST(ls, test_compact_symlinks) {
  std::string input =
      "total 8\n"
      "lrwxr-xr-x  1 user  staff  10 Jan  1 12:00 link -> target\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_TRUE(rtk::str::contains(out.entries, "link -> target"));
}

TEST(ls, test_entries_no_summary) {
  // No summary line anywhere — pure entries (agent-first output)
  std::string input =
      "total 48\n"
      "drwxr-xr-x  2 user  staff    64 Jan  1 12:00 src\n"
      "-rw-r--r--  1 user  staff  1234 Jan  1 12:00 main.rs\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_FALSE(rtk::str::contains(out.entries, "Summary:")) << "entries must not contain summary";
}

TEST(ls, test_pipe_line_count) {
  // Simulates: rtk ls | wc -l
  // Entries should have exactly 1 line per file/dir, no extra blank or summary
  std::string input =
      "total 48\n"
      "drwxr-xr-x  2 user  staff    64 Jan  1 12:00 src\n"
      "-rw-r--r--  1 user  staff  1234 Jan  1 12:00 main.rs\n"
      "-rw-r--r--  1 user  staff  5678 Jan  1 12:00 lib.rs\n";
  CompactLs out = compact_ls(input, false, false);
  size_t line_count = rtk::str::lines(out.entries).size();
  EXPECT_EQ(line_count, size_t{3})
      << "pipe should see exactly 3 lines (1 dir + 2 files), got " << line_count;
}

// Regression test for #948: owner/group with spaces breaks fixed-column parsing
TEST(ls, test_compact_multiline_group) {
  std::string input =
      "total 8\n"
      "-rw-r--r--  1 fjeanne utilisa. du domaine    0 Mar 31 16:18 empty.txt\n"
      "-rw-r--r--  1 fjeanne utilisa. du domaine 1234 Mar 31 16:18 data.json\n";
  CompactLs out = compact_ls(input, false, true);
  EXPECT_TRUE(rtk::str::contains(out.entries, "empty.txt"))
      << "should contain 'empty.txt', got: " << out.entries;
  EXPECT_TRUE(rtk::str::contains(out.entries, "data.json"))
      << "should contain 'data.json', got: " << out.entries;
  EXPECT_FALSE(rtk::str::contains(out.entries, "16:18"))
      << "time should not leak into filename, got: " << out.entries;
  EXPECT_TRUE(rtk::str::contains(out.entries, "0B"))
      << "empty.txt should show 0B, got: " << out.entries;
  EXPECT_TRUE(rtk::str::contains(out.entries, "1.2K"))
      << "data.json should show 1.2K (1234 bytes), got: " << out.entries;
}

TEST(ls, test_compact_year_format_date) {
  // Some systems show year instead of time for old files
  std::string input =
      "total 8\n"
      "-rw-r--r--  1 user staff  5678 Dec 25  2024 archive.tar\n";
  CompactLs out = compact_ls(input, false, true);
  EXPECT_TRUE(rtk::str::contains(out.entries, "archive.tar"))
      << "should contain filename, got: " << out.entries;
  EXPECT_TRUE(rtk::str::contains(out.entries, "5.5K"))
      << "should show 5.5K, got: " << out.entries;
}

TEST(ls, test_parse_ls_line_basic) {
  std::optional<std::tuple<char, std::string, uint64_t, std::string>> parsed =
      parse_ls_line("-rw-r--r--  1 user staff 1234 Jan  1 12:00 file.txt");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(std::get<0>(*parsed), '-');
  EXPECT_EQ(std::get<1>(*parsed), "-rw-r--r--");
  EXPECT_EQ(std::get<2>(*parsed), uint64_t{1234});
  EXPECT_EQ(std::get<3>(*parsed), "file.txt");
}

TEST(ls, test_parse_ls_line_multiline_group) {
  std::optional<std::tuple<char, std::string, uint64_t, std::string>> parsed = parse_ls_line(
      "-rw-r--r--  1 fjeanne utilisa. du domaine 0 Mar 31 16:18 empty.txt");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(std::get<0>(*parsed), '-');
  EXPECT_EQ(std::get<1>(*parsed), "-rw-r--r--");
  EXPECT_EQ(std::get<2>(*parsed), uint64_t{0});
  EXPECT_EQ(std::get<3>(*parsed), "empty.txt");
}

TEST(ls, test_parse_ls_line_dir_with_space_in_group) {
  std::optional<std::tuple<char, std::string, uint64_t, std::string>> parsed =
      parse_ls_line("drwxr-xr-x  2 fjeanne utilisa. du domaine 64 Mar 31 16:18 my dir");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(std::get<0>(*parsed), 'd');
  EXPECT_EQ(std::get<1>(*parsed), "drwxr-xr-x");
  EXPECT_EQ(std::get<2>(*parsed), uint64_t{64});
  EXPECT_EQ(std::get<3>(*parsed), "my dir");
}

TEST(ls, test_parse_ls_line_symlink) {
  std::optional<std::tuple<char, std::string, uint64_t, std::string>> parsed =
      parse_ls_line("lrwxr-xr-x  1 user staff 10 Jan  1 12:00 link -> target");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(std::get<0>(*parsed), 'l');
  EXPECT_EQ(std::get<1>(*parsed), "lrwxr-xr-x");
  EXPECT_EQ(std::get<2>(*parsed), uint64_t{10});
  EXPECT_EQ(std::get<3>(*parsed), "link -> target");
}

TEST(ls, test_compact_device_files) {
  // Regression test for #844: `rtk ls /dev/ttyACM*` returned "(empty)"
  // because character devices (type 'c') were not handled by compact_ls.
  std::string input = "crw-rw----  1 root  dialout  166, 0 Apr 22 09:46 /dev/ttyACM0\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_TRUE(rtk::str::contains(out.entries, "/dev/ttyACM0"))
      << "should contain device file, got: " << out.entries;
  EXPECT_FALSE(rtk::str::contains(out.entries, "(empty)")) << "should not be empty";
}

TEST(ls, test_compact_device_files_macos_hex_size) {
  // macOS shows device major/minor as hex (e.g. 0x2000000)
  std::string input = "crw-rw-rw-  1 root  wheel  0x2000000 Mar 31 19:25 /dev/tty\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_TRUE(rtk::str::contains(out.entries, "/dev/tty"))
      << "should contain device file, got: " << out.entries;
}

TEST(ls, test_compact_block_device) {
  std::string input = "brw-rw----  1 root  disk  8, 0 Apr 22 09:46 /dev/sda\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_TRUE(rtk::str::contains(out.entries, "/dev/sda"))
      << "should contain block device, got: " << out.entries;
}

TEST(ls, test_parse_ls_line_returns_none_for_total) {
  EXPECT_FALSE(parse_ls_line("total 48").has_value());
}

TEST(ls, test_parse_ls_line_year_format) {
  std::optional<std::tuple<char, std::string, uint64_t, std::string>> parsed =
      parse_ls_line("-rw-r--r--  1 user staff 5678 Dec 25  2024 old.tar.gz");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(std::get<0>(*parsed), '-');
  EXPECT_EQ(std::get<1>(*parsed), "-rw-r--r--");
  EXPECT_EQ(std::get<2>(*parsed), uint64_t{5678});
  EXPECT_EQ(std::get<3>(*parsed), "old.tar.gz");
}

TEST(ls, test_perms_to_octal_common) {
  EXPECT_EQ(perms_to_octal("-rw-r--r--"), std::optional<std::string>("644"));
  EXPECT_EQ(perms_to_octal("-rwxr-xr-x"), std::optional<std::string>("755"));
  EXPECT_EQ(perms_to_octal("drwxr-xr-x"), std::optional<std::string>("755"));
  EXPECT_EQ(perms_to_octal("-rw-------"), std::optional<std::string>("600"));
  EXPECT_EQ(perms_to_octal("-rwxrwxrwx"), std::optional<std::string>("777"));
  EXPECT_EQ(perms_to_octal("----------"), std::optional<std::string>("000"));
  EXPECT_EQ(perms_to_octal("lrwxr-xr-x"), std::optional<std::string>("755"));
}

TEST(ls, test_perms_to_octal_special_bits) {
  // setuid + 755 -> 4755
  EXPECT_EQ(perms_to_octal("-rwsr-xr-x"), std::optional<std::string>("4755"));
  // setuid without execute -> 4644
  EXPECT_EQ(perms_to_octal("-rwSr--r--"), std::optional<std::string>("4644"));
  // setgid + 755 -> 2755
  EXPECT_EQ(perms_to_octal("-rwxr-sr-x"), std::optional<std::string>("2755"));
  // sticky bit on /tmp-style dir -> 1777
  EXPECT_EQ(perms_to_octal("drwxrwxrwt"), std::optional<std::string>("1777"));
  // setuid + setgid + sticky
  EXPECT_EQ(perms_to_octal("-rwsrwsrwt"), std::optional<std::string>("7777"));
}

TEST(ls, test_perms_to_octal_garbage) {
  EXPECT_EQ(perms_to_octal(""), std::nullopt);
  EXPECT_EQ(perms_to_octal("short"), std::nullopt);
}

TEST(ls, test_compact_long_format_includes_octal) {
  std::string input =
      "total 48\n"
      "drwxr-xr-x  2 user  staff    64 Jan  1 12:00 src\n"
      "-rw-r--r--  1 user  staff  1234 Jan  1 12:00 Cargo.toml\n"
      "-rwxr-xr-x  1 user  staff   500 Jan  1 12:00 build.sh\n";
  CompactLs out = compact_ls(input, false, true);
  EXPECT_TRUE(rtk::str::contains(out.entries, "755  src/"))
      << "dir should be prefixed with octal perms, got: " << out.entries;
  EXPECT_TRUE(rtk::str::contains(out.entries, "644  Cargo.toml  1.2K"))
      << "file should be prefixed with octal perms, got: " << out.entries;
  EXPECT_TRUE(rtk::str::contains(out.entries, "755  build.sh  500B"))
      << "executable should show 755, got: " << out.entries;
}

TEST(ls, test_compact_short_format_omits_octal) {
  // Without -l, no octal prefix even though we still parse `ls -la`
  // under the hood.
  std::string input =
      "total 48\n"
      "-rw-r--r--  1 user  staff  1234 Jan  1 12:00 Cargo.toml\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_FALSE(rtk::str::contains(out.entries, "644"))
      << "short format must not include octal perms, got: " << out.entries;
  EXPECT_TRUE(rtk::str::contains(out.entries, "Cargo.toml"));
}

TEST(ls, test_compact_short_format_is_names_only) {
  std::string input =
      "total 48\n"
      "-rw-r--r--  1 user  staff  1234 Jan  1 12:00 Cargo.toml\n"
      "drwxr-xr-x  2 user  staff    64 Jan  1 12:00 src\n"
      "lrwxr-xr-x  1 user  staff    10 Jan  1 12:00 link -> target\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_EQ(out.entries, "src/\nCargo.toml\nlink -> target\n");
}

std::string long_line(char kind, const std::string& name) {
  return fmt::format("{}rw-r--r--  1 user  staff  1234 Jan  1 12:00 {}\n", kind, name);
}

std::string one_per_line(const std::vector<std::string>& names) {
  std::string out;
  for (const auto& name : names) out += fmt::format("{}\n", name);
  return out;
}

TEST(ls, test_render_bare_ls_is_native_when_markers_cost_more) {
  std::string raw;
  for (const char* n : {"src", "docs", "tests", "a.rs"}) {
    std::string name(n);
    raw += long_line(rtk::str::contains(name, ".") ? '-' : 'd', name);
  }
  std::string native = one_per_line({"a.rs", "docs", "src", "tests"});
  EXPECT_EQ(render(raw, native, false, false, 0), native);
}

TEST(ls, test_render_bare_ls_is_native_when_the_hint_costs_more) {
  std::string raw = fmt::format("{}{}{}", long_line('-', "Cargo.toml"), long_line('d', "target"),
                                long_line('-', "README.md"));
  std::string native = one_per_line({"Cargo.toml", "README.md", "target"});
  EXPECT_EQ(render(raw, native, false, false, 0), native);
}

TEST(ls, test_render_bare_ls_keeps_compact_when_it_saves) {
  std::vector<std::string> files;
  for (size_t i = 0; i < CAP_INVENTORY + 40; i++) {
    files.push_back(fmt::format("file_with_a_long_name_{:03}.txt", i));
  }
  std::string raw;
  for (const auto& name : files) raw += long_line('-', name);
  raw += long_line('d', "node_modules");
  std::vector<std::string> names = files;
  names.push_back("node_modules");
  std::string native = one_per_line(names);
  std::string out = render(raw, native, false, false, 0);
  EXPECT_TRUE(rtk::str::starts_with(out, "file_with_a_long_name_000.txt\n")) << out;
  EXPECT_TRUE(rtk::str::contains(out, "... (40 more, 1 filtered)")) << out;
  EXPECT_TRUE(rtk::core::tracking::estimate_tokens(out) <
              rtk::core::tracking::estimate_tokens(native));
}

TEST(ls, test_render_bare_ls_never_exceeds_native) {
  std::vector<std::string> names = {"a", "src", "node_modules", "target", ".git", "x.rs",
                                    "my file"};
  for (size_t n = 0; n <= names.size(); n++) {
    for (uint32_t dirs_mask = 0; dirs_mask < (1u << n); dirs_mask++) {
      std::string raw;
      for (size_t i = 0; i < n; i++) {
        raw += long_line(((dirs_mask >> i) & 1) == 1 ? 'd' : '-', names[i]);
      }
      std::vector<std::string> prefix(names.begin(), names.begin() + n);
      std::string native = one_per_line(prefix);
      std::string out = render(raw, native, false, false, 0);
      EXPECT_TRUE(rtk::core::tracking::estimate_tokens(out) <=
                  rtk::core::tracking::estimate_tokens(native))
          << "rtk ls emitted " << rtk::str::debug(out) << " for native " << rtk::str::debug(native);
    }
  }
}

TEST(ls, test_render_unparsed_listing_is_held_to_native) {
  std::string raw = "Desktop:\ntotal 0\n\ngo:\ntotal 0\n";
  std::string native = "Desktop:\n\ngo:\n";
  EXPECT_EQ(render(raw, native, false, false, 0), native);
  EXPECT_EQ(render(raw, std::nullopt, false, false, 0), raw);
}

TEST(ls, test_render_unrecognised_date_format_is_held_to_native) {
  std::string raw =
      "total 8\n"
      "-rw-r--r--  1 user  staff  1234 Oct 28 16:25:03 2026 Cargo.toml\n"
      "drwxr-xr-x  2 user  staff    64 Oct 28 16:25:03 2026 src\n";
  std::string native = "Cargo.toml\nsrc\n";
  EXPECT_EQ(render(raw, native, false, false, 0), native);
}

TEST(ls, test_render_long_listing_keeps_compact_when_it_saves) {
  std::string raw = fmt::format("{}{}", long_line('d', "src"), long_line('-', "a.rs"));
  std::string compact = "644  src/\n644  a.rs  1.2K\n";
  EXPECT_EQ(render(raw, raw, false, true, 0), compact);
  EXPECT_EQ(render(raw, std::nullopt, false, true, 0), compact);
}

TEST(ls, test_render_long_listing_is_held_to_native) {
  std::string raw = fmt::format("{}{}", long_line('d', "src"), long_line('-', "a.rs"));
  std::string native = "a.rs\n";
  EXPECT_EQ(render(raw, native, false, true, 0), native);
}

TEST(ls, test_render_without_native_keeps_compact) {
  std::string raw = fmt::format("{}{}", long_line('d', "src"), long_line('-', "a.rs"));
  EXPECT_EQ(render(raw, std::nullopt, false, false, 0), "src/\na.rs\n");
}

TEST(ls, test_render_empty_directory_matches_bare_ls) {
  std::string raw =
      "total 0\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 .\n"
      "drwxr-xr-x  2 user  staff  64 Jan  1 12:00 ..\n";
  EXPECT_EQ(render(raw, "", false, false, 0), "");
  EXPECT_EQ(render(raw, std::nullopt, false, true, 0), "(empty)\n");
}

TEST(ls, test_compact_chinese_locale_fallback) {
  std::string input =
      "total 8\n"
      "drwxr-xr-x  2 user staff  64  1月  1 12:00 src\n"
      "-rw-r--r--  1 user staff 1234  1月  1 12:00 main.rs\n";
  CompactLs out = compact_ls(input, false, false);
  EXPECT_EQ(out.parsed_count, size_t{0});
  EXPECT_TRUE(out.entries.empty());
}

}  // namespace
