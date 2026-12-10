// Tests for core/retriever, translated from src/core/retriever.rs's
// `#[cfg(test)] mod tests`.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/fs.hpp"
#include "compat/io.hpp"
#include "compat/path.hpp"
#include "compat/result.hpp"
#include "compat/str.hpp"
#include "core/config.hpp"
#include "core/db.hpp"
#include "core/retriever.hpp"
#include "core/tee_file.hpp"
#include "core/test_isolation.hpp"
#include "core/tracking.hpp"
#include "core/user_env.hpp"

namespace {

namespace retriever = rtk::core::retriever;
namespace detaild = rtk::core::retriever::detail;
namespace db = rtk::core::db;
using rtk::core::retriever::RecallArgs;
using rtk::core::retriever::RecoveryMode;
using rtk::core::retriever::RetrieverConfig;
using rtk::core::retriever::Saved;
using rtk::core::retriever::Stored;
using rtk::core::retriever::StoredRef;
using rtk::core::retriever::Unavailable;

RetrieverConfig temp_cfg(const rtk::Path& dir) {
  RetrieverConfig cfg;
  cfg.database_path = dir.join(rtk::Path("recall_test.db"));
  return cfg;
}

}  // namespace

TEST(Retriever, recall_writer_retries_interrupted_and_reports_write_zero_and_flush_errors) {
  struct Writer : retriever::detail::Writer {
    std::string written;
    bool interrupt = false;
    bool zero = false;
    bool fail_flush = false;

    rtk::Result<size_t> write(std::string_view data) override {
      if (std::exchange(interrupt, false)) {
        return rtk::Err(rtk::IoError::new_(rtk::IoErrorKind::Interrupted, "interrupted system call"));
      }
      if (zero) {
        return 0;
      }
      written.append(data);
      return data.size();
    }

    rtk::Result<rtk::Unit> flush() override {
      if (fail_flush) {
        return rtk::Err(rtk::IoError::new_(rtk::IoErrorKind::BrokenPipe, "Broken pipe"));
      }
      return rtk::Ok();
    }
  };
  Writer writer;
  writer.interrupt = true;
  const std::string output = std::string("a\xff\n", 3);
  auto [emitted, outcome] = detaild::emit_recall(writer, output);
  outcome.expect("retry interrupted write");
  EXPECT_EQ(emitted, output.size());
  EXPECT_EQ(writer.written, output);

  writer.zero = true;
  auto [emitted2, outcome2] = detaild::emit_recall(writer, "not written");
  EXPECT_EQ(emitted2, 0u);
  // Rust's `io::ErrorKind::WriteZero` has no `rtk::IoErrorKind` variant (see
  // compat/result.hpp): the zero write is Other, with Rust's own message.
  rtk::Error zero_error = std::move(outcome2).expect_err("zero write");
  EXPECT_EQ(zero_error.io()->kind, rtk::IoErrorKind::Other);
  EXPECT_EQ(zero_error.io()->message, "failed to write whole buffer");

  writer.zero = false;
  writer.fail_flush = true;
  auto [emitted3, outcome3] = detaild::emit_recall(writer, "flush fails");
  EXPECT_EQ(emitted3, 11u);
  EXPECT_EQ(std::move(outcome3).expect_err("flush failure").io()->kind, rtk::IoErrorKind::BrokenPipe);
}

TEST(Retriever, recall_records_only_the_partial_output_and_propagates_the_write_error) {
  struct PartialWriter : retriever::detail::Writer {
    explicit PartialWriter(size_t n) : left(n) {}
    size_t left;

    rtk::Result<size_t> write(std::string_view data) override {
      if (left == 0) {
        return rtk::Err(rtk::IoError::new_(rtk::IoErrorKind::BrokenPipe, "Broken pipe"));
      }
      const size_t accepted = std::min(left, data.size());
      left -= accepted;
      return accepted;
    }
    rtk::Result<rtk::Unit> flush() override { rtk::panic("a failed write should not flush"); }
  };

  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef stored = detaild::store_inner(cfg, "first\nsecond\n", "test", 0, 1)
                               .expect("the entry should be stored");
  rtk::core::db::Connection conn =
      detaild::open(cfg).expect("the store should open");
  const RecallArgs args{stored.hash, true, std::nullopt, std::nullopt, std::nullopt, false};
  rtk::core::user_env::with_path("RTK_DB_PATH", std::optional<rtk::PathBuf>(dir.path().join("tracking.db")),
                                 [&] {
                                   PartialWriter writer(5);
                                   rtk::Error error = detaild::recall_from(conn, args, writer)
                                                          .expect_err("partial write");
                                   ASSERT_TRUE(error.io() != nullptr)
                                       << "the write error should be propagated";
                                   EXPECT_EQ(error.io()->kind, rtk::IoErrorKind::BrokenPipe);
                                   auto tracker = rtk::core::tracking::Tracker::new_()
                                                      .expect("tracking");
                                   const auto events = tracker.recall_event_history(10, std::nullopt)
                                                           .expect("events should be readable");
                                   EXPECT_EQ(events.size(), 1u);
                                   EXPECT_EQ(events[0].emitted_bytes, 5);
                                   EXPECT_EQ(events[0].output_tokens, 2);
                                   EXPECT_TRUE(events[0].invoking_id.has_value());
                                   EXPECT_FALSE(events[0].source_capture_id.has_value());
                                 });
  const int64_t recalled = conn
                               .query_row("SELECT recalled FROM recall WHERE hash = ?1",
                                          db::params(stored.hash),
                                          [](const db::Row& row) { return row.get<int64_t>(0); })
                               .expect("the entry should still exist");
  EXPECT_EQ(recalled, 0) << "a failed write must not count as a recall";
}

TEST(Retriever, recall_still_emits_when_tracking_is_unavailable_or_rejects_the_event) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef stored =
      detaild::store_inner(cfg, "first\nsecond\n", "test", 0, 1).expect("the entry should be stored");
  rtk::core::db::Connection conn = detaild::open(cfg).expect("the store should open");
  const RecallArgs args{stored.hash, true, std::nullopt, std::nullopt, std::nullopt, false};

  // A tracking path whose parent is a regular file cannot be created.
  const rtk::Path not_a_dir = dir.path().join(rtk::Path("not-a-dir"));
  rtk::fs::write(not_a_dir, "").expect("file should be written");
  rtk::core::user_env::with_path("RTK_DB_PATH", std::optional<rtk::PathBuf>(not_a_dir.join(rtk::Path("history.db"))),
                                 [&] {
                                   EXPECT_TRUE(rtk::core::tracking::Tracker::new_().is_err());
                                   std::string out;
                                   struct VecWriter : retriever::detail::Writer {
                                     std::string& sink;
                                     explicit VecWriter(std::string& s) : sink(s) {}
                                     rtk::Result<size_t> write(std::string_view data) override {
                                       sink.append(data);
                                       return data.size();
                                     }
                                     rtk::Result<rtk::Unit> flush() override { return rtk::Ok(); }
                                   } writer(out);
                                   EXPECT_EQ(detaild::recall_from(conn, args, writer)
                                                 .expect("recall without tracking"),
                                             0);
                                   EXPECT_EQ(out, "first\nsecond\n");
                                 });
  const int64_t recalled = conn
                               .query_row("SELECT recalled FROM recall WHERE hash = ?1",
                                          db::params(stored.hash),
                                          [](const db::Row& row) { return row.get<int64_t>(0); })
                               .expect("the entry should still exist");
  EXPECT_EQ(recalled, 1) << "a delivered recall counts";

  // A tracking database that refuses the recall event. That recall_from
  // attempts the insert after a successful write is pinned by
  // `repeated_filtered_reads_count_actual_stdout_and_stay_unattributed`.
  const rtk::PathBuf tracking_db = dir.path().join(rtk::Path("tracking.db"));
  rtk::core::user_env::with_path("RTK_DB_PATH", std::optional<rtk::PathBuf>(tracking_db), [&] {
    EXPECT_TRUE(rtk::core::tracking::Tracker::new_().is_ok());
    db::Connection::open(tracking_db)
        .expect("tracking should open")
        .execute_batch(
            "CREATE TRIGGER reject_recall_events BEFORE INSERT ON recall_events\n"
            "                     BEGIN SELECT RAISE(ABORT, 'rejected'); END;")
        .expect("trigger should be created");
    auto tracker = rtk::core::tracking::Tracker::new_().expect("tracking should open");
    tracker.record_recall_event(1, std::nullopt, std::nullopt)
        .expect_err("the trigger should reject a recall event");
    std::string out;
    struct VecWriter2 : retriever::detail::Writer {
      std::string& sink;
      explicit VecWriter2(std::string& s) : sink(s) {}
      rtk::Result<size_t> write(std::string_view data) override {
        sink.append(data);
        return data.size();
      }
      rtk::Result<rtk::Unit> flush() override { return rtk::Ok(); }
    } writer(out);
    EXPECT_EQ(detaild::recall_from(conn, args, writer).expect("recall despite a rejected event"), 0);
    EXPECT_EQ(out, "first\nsecond\n");
    const int64_t events = db::Connection::open(tracking_db)
                               .expect("tracking should open")
                               .query_row("SELECT COUNT(*) FROM recall_events", db::Params{},
                                          [](const db::Row& row) { return row.get<int64_t>(0); })
                               .expect("events should be countable");
    EXPECT_EQ(events, 0) << "the trigger must have rejected the event";
  });
}

TEST(Retriever, test_reset_stats_clears_counters_and_lets_reads_count_again) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef stored = detaild::store_inner(cfg, "a\nb\nc\n", "vitest", 1, 1).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  detaild::mark_recalled(conn, stored.hash, "vitest");
  detaild::record_tee_recall_on(conn, "vitest", "/tmp/vitest.log");
  EXPECT_FALSE(detaild::stats_snapshot_with(cfg).unwrap().empty());

  conn = db::Connection();
  detaild::reset_stats_with(cfg).unwrap();
  EXPECT_TRUE(detaild::stats_snapshot_with(cfg).unwrap().empty())
      << "reset must zero every counter";

  db::Connection again = detaild::open(cfg).unwrap();
  detaild::mark_recalled(again, stored.hash, "vitest");
  const auto stats = detaild::stats_snapshot_with(cfg).unwrap();
  const auto found = std::find_if(stats.begin(), stats.end(), [](const auto& s) {
    return s.slug == "vitest" && s.mode == "sqlite";
  });
  ASSERT_TRUE(found != stats.end()) << "a read after the reset counts again";
  EXPECT_EQ(found->recalls, 1);
}

TEST(Retriever, test_reset_stats_keeps_the_stored_output_recoverable) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef stored = detaild::store_inner(cfg, "a\nb\nc\n", "vitest", 1, 1).unwrap();
  detaild::reset_stats_with(cfg).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  EXPECT_TRUE(detaild::load_by_hash(conn, stored.hash).unwrap().has_value())
      << "reset clears counters, never the recoverable output";
}

TEST(Retriever, test_reset_stats_never_creates_the_store) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  detaild::reset_stats_with(cfg).unwrap();
  EXPECT_FALSE(cfg.database_path->exists());
}

TEST(Retriever, test_count_lines) {
  EXPECT_EQ(detaild::count_lines(""), 0u);
  EXPECT_EQ(detaild::count_lines("abc"), 1u);
  EXPECT_EQ(detaild::count_lines("a\nb\nc"), 3u);
  EXPECT_EQ(detaild::count_lines("a\nb\nc\n"), 3u);
  EXPECT_EQ(detaild::count_lines("\n"), 1u);
}

TEST(Retriever, test_slice_from_line) {
  const std::string_view b = "l1\nl2\nl3\n";
  EXPECT_EQ(detaild::slice_from_line(b, 1), b);
  EXPECT_EQ(detaild::slice_from_line(b, 2), "l2\nl3\n");
  EXPECT_EQ(detaild::slice_from_line(b, 3), "l3\n");
  EXPECT_EQ(detaild::slice_from_line(b, 4), "");
  EXPECT_EQ(detaild::slice_from_line(b, 99), "");
}

TEST(Retriever, test_slice_first_lines) {
  const std::string_view b = "l1\nl2\nl3\n";
  EXPECT_EQ(detaild::slice_first_lines(b, 0), "");
  EXPECT_EQ(detaild::slice_first_lines(b, 1), "l1\n");
  EXPECT_EQ(detaild::slice_first_lines(b, 2), "l1\nl2\n");
  EXPECT_EQ(detaild::slice_first_lines(b, 99), b);
}

TEST(Retriever, test_content_hash_deterministic) {
  const std::string a = detaild::content_hash("cmd", "output");
  EXPECT_EQ(a, detaild::content_hash("cmd", "output"));
  EXPECT_EQ(a.size(), detaild::HASH_HEX_LEN);
  EXPECT_NE(a, detaild::content_hash("cmd2", "output"));
  EXPECT_NE(a, detaild::content_hash("cmd", "output2"));
}

TEST(Retriever, test_store_keeps_outputs_sharing_a_48_bit_hash_prefix) {
  // SHA-256("cmd\0out-25833387") and SHA-256("cmd\0out-36334097") both
  // start with 4ce95baf880e.
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef first = detaild::store_inner(cfg, "out-25833387", "cmd", 1, 1).unwrap();
  const StoredRef second = detaild::store_inner(cfg, "out-36334097", "cmd", 1, 1).unwrap();
  EXPECT_EQ(first.hash, "4ce95baf880ee759");
  EXPECT_EQ(second.hash, "4ce95baf880e306f");

  db::Connection conn = detaild::open(cfg).unwrap();
  const std::pair<const StoredRef*, std::string_view> pairs[] = {
      {&first, "out-25833387"}, {&second, "out-36334097"}};
  for (const auto& [stored, content] : pairs) {
    const std::optional<detaild::Row> row = detaild::load_by_hash(conn, stored->hash).unwrap();
    ASSERT_TRUE(row.has_value()) << "row";
    EXPECT_EQ(detaild::decode(*row).unwrap(), std::string(content));
  }
}

TEST(Retriever, test_12_char_hint_resolves_after_the_same_output_is_stored_again) {
  // A row stored before the key was widened keeps its 12-char key; the
  // same output stored again gets the 16-char key that starts with it.
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef stored = detaild::store_inner(cfg, "same output", "cmd", 1, 1).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::string old_key = stored.hash.substr(0, 12);
  conn.execute("UPDATE recall SET hash = ?1 WHERE hash = ?2", db::params(old_key, stored.hash))
      .unwrap();
  const StoredRef again = detaild::store_inner(cfg, "same output", "cmd", 1, 1).unwrap();
  EXPECT_NE(again.hash, old_key);

  for (const std::string& hint : {old_key, again.hash}) {
    const std::optional<detaild::Row> row = detaild::load_by_hash(conn, hint).unwrap();
    ASSERT_TRUE(row.has_value()) << "row";
    EXPECT_EQ(row->hash, hint);
    EXPECT_EQ(detaild::decode(*row).unwrap(), "same output");
  }
}

TEST(Retriever, test_grep_match_all_roundtrips_byte_exact) {
  const std::string input = "a\nb\nc\n";
  EXPECT_EQ(detaild::grep_bytes(input, "^"), input);
  const std::string no_trailing = "a\nb\nno-eol";
  EXPECT_EQ(detaild::grep_bytes(no_trailing, "^"), no_trailing);
}

TEST(Retriever, test_grep_bytes) {
  const std::string_view input = "alpha\nbeta\ngamma\n";
  EXPECT_EQ(detaild::grep_bytes(input, "et"), "beta\n");
  EXPECT_EQ(detaild::grep_bytes(input, "^g"), "gamma\n");
}

TEST(Retriever, test_gzip_roundtrip_arbitrary_bytes) {
  std::string all_bytes;
  for (int i = 0; i <= 255; ++i) all_bytes.push_back(static_cast<char>(i));
  const std::vector<std::string> cases = {
      "hello\n",
      std::string("\xff\xfe\x00\x01\x80", 5),
      "crlf\r\nline\r\n",
      "lone\rcr",
      "emoji\U0001F600漢字",
      "no trailing newline",
      all_bytes,
  };
  for (const std::string& c : cases) {
    const std::string z = detaild::gzip(c).expect("gzip");
    EXPECT_EQ(detaild::gunzip(z).expect("gunzip"), c) << "gzip must be byte-exact";
  }
}

TEST(Retriever, test_store_fetch_byte_faithful) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  std::string nasty;
  nasty += "line1\r\n";
  nasty += std::string("\xff\x00\xfe", 3);
  nasty += "漢字\n";
  nasty += "no-eol-tail";

  const StoredRef stored = detaild::store_inner(cfg, nasty, "nasty-cmd", 0, 1).expect("store");
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::optional<detaild::Row> row = detaild::load_by_hash(conn, stored.hash).unwrap();
  ASSERT_TRUE(row.has_value()) << "row";
  EXPECT_EQ(detaild::decode(*row).unwrap(), nasty) << "stored bytes must round-trip exactly";
}

TEST(Retriever, test_store_fetch_raw_codec) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.compression = false;
  const std::string data = std::string("\x00\x01\x02\xff\nx", 6);
  const StoredRef stored = detaild::store_inner(cfg, data, "c", 0, 1).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::optional<detaild::Row> row = detaild::load_by_hash(conn, stored.hash).unwrap().value();
  ASSERT_TRUE(row.has_value());
  EXPECT_EQ(row->codec, "raw");
  EXPECT_EQ(detaild::decode(*row).unwrap(), data);
}

TEST(Retriever, test_delta_recall_returns_only_missed) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const std::string_view content = "i1\ni2\ni3\ni4\ni5\n";
  const StoredRef stored = detaild::store_inner(cfg, content, "list", 0, 3).unwrap();
  EXPECT_EQ(stored.hidden_lines, 3u);
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::optional<detaild::Row> row = detaild::load_by_hash(conn, stored.hash).unwrap().value();
  ASSERT_TRUE(row.has_value());
  const std::string full = detaild::decode(*row).unwrap();
  EXPECT_EQ(detaild::slice_from_line(full, row->shown_upto), "i3\ni4\ni5\n");
}

TEST(Retriever, test_truncation_cap_flagged) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entry_bytes = 10;
  const std::string big(100, 'a');
  const StoredRef stored = detaild::store_inner(cfg, big, "big", 0, 1).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::optional<detaild::Row> row = detaild::load_by_hash(conn, stored.hash).unwrap().value();
  ASSERT_TRUE(row.has_value());
  EXPECT_TRUE(row->truncated);
  EXPECT_EQ(detaild::decode(*row).unwrap().size(), 10u);
}

TEST(Retriever, test_hidden_lines_equal_recallable_lines_under_truncation) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entry_bytes = 200;
  std::string content;
  for (int i = 0; i < 100; ++i) content += fmt::format("line {:03} padding\n", i);
  const StoredRef stored = detaild::store_inner(cfg, content, "cmd", std::nullopt, 5).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::optional<detaild::Row> row = detaild::load_by_hash(conn, stored.hash).unwrap().value();
  ASSERT_TRUE(row.has_value());
  const size_t recallable =
      detaild::count_lines(detaild::slice_from_line(detaild::decode(*row).unwrap(), row->shown_upto));
  EXPECT_EQ(stored.hidden_lines, recallable) << "the hint must promise exactly what recall can return";
}

TEST(Retriever, test_truncation_prefers_hidden_over_already_shown) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entry_bytes = 400;
  std::string content;
  for (int i = 0; i < 200; ++i) content += fmt::format("line {:03} padding padding\n", i);
  const StoredRef stored = detaild::store_inner(cfg, content, "cmd", std::nullopt, 150).unwrap();
  EXPECT_GT(stored.hidden_lines, 0u)
      << "a cap that cannot hold the shown prefix must still store the hidden tail";
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::optional<detaild::Row> row = detaild::load_by_hash(conn, stored.hash).unwrap().value();
  ASSERT_TRUE(row.has_value());
  const std::string delta =
      std::string(detaild::slice_from_line(detaild::decode(*row).unwrap(), row->shown_upto));
  EXPECT_EQ(detaild::count_lines(delta), stored.hidden_lines) << "promise must equal what recall returns";
  EXPECT_TRUE(rtk::str::starts_with(delta, "line 149"))
      << "stored window must begin at the first hidden line, got: "
      << rtk::str::from_utf8_lossy(delta.substr(0, std::min<size_t>(30, delta.size())));
}

TEST(Retriever, test_list_reports_true_size_not_just_stored) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entry_bytes = 400;
  std::string content;
  for (int i = 0; i < 300; ++i) content += fmt::format("line {:03} padding padding\n", i);
  const StoredRef stored = detaild::store_inner(cfg, content, "cmd", std::nullopt, 20).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  const int64_t byte_size =
      conn
          .query_row("SELECT byte_size FROM recall WHERE hash = ?1", db::params(stored.hash),
                     [](const db::Row& r) { return r.get<int64_t>(0); })
          .unwrap();
  EXPECT_EQ(byte_size, static_cast<int64_t>(content.size()))
      << "byte_size must keep the true original size for --list to surface";
}

TEST(Retriever, test_tiny_cap_still_yields_a_recallable_hidden_line) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entry_bytes = 40;
  std::string content;
  for (int i = 0; i < 100; ++i) content += fmt::format("line {:03} padding\n", i);
  const StoredRef stored = detaild::store_inner(cfg, content, "cmd", std::nullopt, 50).unwrap();
  EXPECT_GT(stored.hidden_lines, 0u)
      << "even a tiny cap keeps hidden content, so callers never see a None hint";
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::optional<detaild::Row> row = detaild::load_by_hash(conn, stored.hash).unwrap().value();
  ASSERT_TRUE(row.has_value());
  const std::string delta =
      std::string(detaild::slice_from_line(detaild::decode(*row).unwrap(), row->shown_upto));
  EXPECT_EQ(detaild::count_lines(delta), stored.hidden_lines);
}

TEST(Retriever, test_truncation_cuts_at_line_boundary) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entry_bytes = 12;
  const StoredRef stored = detaild::store_inner(cfg, "aaaa\nbbbb\ncccc\n", "cmd", 0, 1).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::optional<detaild::Row> row = detaild::load_by_hash(conn, stored.hash).unwrap().value();
  ASSERT_TRUE(row.has_value());
  EXPECT_TRUE(row->truncated);
  EXPECT_EQ(detaild::decode(*row).unwrap(), "aaaa\nbbbb\n");
}

TEST(Retriever, test_truncation_single_giant_line_falls_back_to_byte_cut) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entry_bytes = 10;
  const std::string big(100, 'a');
  const StoredRef stored = detaild::store_inner(cfg, big, "big", 0, 1).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::optional<detaild::Row> row = detaild::load_by_hash(conn, stored.hash).unwrap().value();
  ASSERT_TRUE(row.has_value());
  EXPECT_TRUE(row->truncated);
  EXPECT_EQ(detaild::decode(*row).unwrap().size(), 10u);
}

TEST(Retriever, test_read_paths_never_create_the_db) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::Path db_file = dir.path().join(rtk::Path("recall_test.db"));
  const auto stats = detaild::stats_snapshot_with(cfg).expect("snapshot on missing db");
  EXPECT_TRUE(stats.empty());
  EXPECT_FALSE(db_file.exists()) << "reading stats must never create the database file";
}

TEST(Retriever, test_stored_hash_always_resolves_immediately) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entries = 10;
  cfg.retention_days = 0;
  for (int i = 0; i < 6; ++i) {
    detaild::store_inner(cfg, fmt::format("o{}\n", i), "cmd", 1, 1).unwrap();
  }
  cfg.max_entries = 3;
  const StoredRef stored = detaild::store_inner(cfg, "o0\n", "cmd", 1, 1).expect("re-store");
  db::Connection conn = detaild::open(cfg).unwrap();
  EXPECT_TRUE(detaild::load_by_hash(conn, stored.hash).unwrap().has_value())
      << "a hash returned by store() must resolve immediately";
}

TEST(Retriever, test_refreshed_entry_outlives_stale_ones) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entries = 5;
  cfg.retention_days = 0;
  const StoredRef old = detaild::store_inner(cfg, "first\n", "cmd", 1, 1).unwrap();
  for (int i = 1; i < 5; ++i) {
    detaild::store_inner(cfg, fmt::format("mid{}\n", i), "cmd", 1, 1).unwrap();
  }
  db::Connection conn = detaild::open(cfg).unwrap();
  conn.execute("UPDATE recall SET created_at = created_at - 100 WHERE hash != ?1",
               db::params(old.hash))
      .unwrap();
  conn.execute("UPDATE recall SET created_at = created_at + 50 WHERE hash = ?1",
               db::params(old.hash))
      .unwrap();
  conn = db::Connection();
  detaild::store_inner(cfg, "newest\n", "cmd", 1, 1).unwrap();
  db::Connection reopened = detaild::open(cfg).unwrap();
  EXPECT_TRUE(detaild::load_by_hash(reopened, old.hash).unwrap().has_value())
      << "a refreshed (recent created_at) entry must not be evicted before stale ones";
}

void insert_row(const db::Connection& conn, std::string_view hash, std::string_view command) {
  conn.execute(
          "INSERT INTO recall (hash, command, created_at, total_lines, shown_upto, byte_size, "
          "truncated, codec, blob)\n"
          "             VALUES (?1, ?2, 1, 1, 1, 1, 0, 'raw', x'61')",
          db::params(hash, command))
      .unwrap();
}

TEST(Retriever, test_eviction_same_second_keeps_newest_insertions) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entries = 2;
  cfg.retention_days = 0;
  db::Connection conn = detaild::open(cfg).unwrap();
  insert_row(conn, "zzz999999999", "old1");
  insert_row(conn, "yyy888888888", "old2");
  insert_row(conn, "aaa111111111", "newest");
  detaild::evict(conn, cfg, "aaa111111111");
  const int64_t newest = conn
                             .query_row("SELECT COUNT(*) FROM recall WHERE hash = 'aaa111111111'",
                                        db::Params{},
                                        [](const db::Row& r) { return r.get<int64_t>(0); })
                             .unwrap();
  EXPECT_EQ(newest, 1) << "the just-inserted row must survive same-second eviction ties";
}

TEST(Retriever, test_fifo_count_eviction) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entries = 3;
  cfg.retention_days = 0;
  for (int i = 0; i < 5; ++i) {
    const std::string content = fmt::format("output-{}", i);
    detaild::store_inner(cfg, content, fmt::format("cmd{}", i), 0, 1).unwrap();
  }
  db::Connection conn = detaild::open(cfg).unwrap();
  const int64_t count = conn
                            .query_row("SELECT COUNT(*) FROM recall", db::Params{},
                                       [](const db::Row& r) { return r.get<int64_t>(0); })
                            .unwrap();
  EXPECT_EQ(count, 3) << "FIFO cap should retain only max_entries";
}

TEST(Retriever, test_dedup_same_content_same_hash) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef a = detaild::store_inner(cfg, "same output\n", "cmd", 0, 1).unwrap();
  const StoredRef b = detaild::store_inner(cfg, "same output\n", "cmd", 0, 1).unwrap();
  EXPECT_EQ(a.hash, b.hash);
  db::Connection conn = detaild::open(cfg).unwrap();
  const int64_t count = conn
                            .query_row("SELECT COUNT(*) FROM recall", db::Params{},
                                       [](const db::Row& r) { return r.get<int64_t>(0); })
                            .unwrap();
  EXPECT_EQ(count, 1) << "identical output must dedupe to one row";
}

TEST(Retriever, test_stats_elision_counted_on_store) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  detaild::store_inner(cfg, "out1\n", "cargo-test", 1, 1).unwrap();
  detaild::store_inner(cfg, "out2\n", "cargo-test", 1, 1).unwrap();
  const auto stats = detaild::stats_snapshot_with(cfg).unwrap();
  const auto found = std::find_if(stats.begin(), stats.end(), [](const auto& s) {
    return s.slug == "cargo-test" && s.mode == "sqlite";
  });
  ASSERT_TRUE(found != stats.end()) << "stat row";
  EXPECT_EQ(found->elisions, 2);
  EXPECT_EQ(found->recalls, 0);
}

TEST(Retriever, test_stats_modes_never_merge) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  db::Connection conn = detaild::open(cfg).unwrap();
  detaild::bump_stat(conn, "docker-images", "sqlite", "elisions");
  detaild::bump_stat(conn, "docker-images", "tee", "elisions");
  detaild::bump_stat(conn, "docker-images", "tee", "recalls");
  const auto stats = detaild::stats_snapshot_with(cfg).unwrap();
  const auto sqlite = std::find_if(stats.begin(), stats.end(), [](const auto& s) {
    return s.slug == "docker-images" && s.mode == "sqlite";
  });
  const auto tee = std::find_if(stats.begin(), stats.end(), [](const auto& s) {
    return s.slug == "docker-images" && s.mode == "tee";
  });
  ASSERT_TRUE(sqlite != stats.end()) << "sqlite row";
  ASSERT_TRUE(tee != stats.end()) << "tee row";
  EXPECT_EQ(sqlite->elisions, 1);
  EXPECT_EQ(sqlite->recalls, 0);
  EXPECT_EQ(tee->elisions, 1);
  EXPECT_EQ(tee->recalls, 1);
}

TEST(Retriever, test_stats_recall_deduped_per_entry) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef stored = detaild::store_inner(cfg, "x\ny\n", "vitest", 1, 1).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  detaild::mark_recalled(conn, stored.hash, "vitest");
  detaild::mark_recalled(conn, stored.hash, "vitest");
  detaild::mark_recalled(conn, stored.hash, "vitest");
  const auto stats = detaild::stats_snapshot_with(cfg).unwrap();
  const auto s = std::find_if(stats.begin(), stats.end(), [](const auto& row) {
    return row.slug == "vitest" && row.mode == "sqlite";
  });
  ASSERT_TRUE(s != stats.end()) << "row";
  EXPECT_EQ(s->elisions, 1) << "re-reading the same entry must not inflate the rate";
  EXPECT_EQ(s->recalls, 1) << "re-reading the same entry must not inflate the rate";
}

TEST(Retriever, test_record_tee_recall_respects_kill_switch) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  rtk::core::user_env::with_vars({{"RTK_RECALL", std::optional<std::string_view>("0")}}, [&] {
    detaild::record_tee_recall_with(cfg, "grep", "/tee/1_grep.log");
  });
  EXPECT_FALSE(dir.path().join(rtk::Path("recall_test.db")).exists())
      << "RTK_RECALL=0 must prevent any recall.db write from the hook path";
  RetrieverConfig disabled = temp_cfg(dir.path());
  disabled.mode = RecoveryMode::Disabled;
  detaild::record_tee_recall_with(disabled, "grep", "/tee/1_grep.log");
  EXPECT_FALSE(dir.path().join(rtk::Path("recall_test.db")).exists());
}

TEST(Retriever, test_tee_recall_deduped_per_file) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  db::Connection conn = detaild::open(cfg).unwrap();
  detaild::record_tee_recall_on(conn, "docker-images", "/tee/1_docker-images.log");
  detaild::record_tee_recall_on(conn, "docker-images", "/tee/1_docker-images.log");
  detaild::record_tee_recall_on(conn, "docker-images", "/tee/2_docker-images.log");
  const auto stats = detaild::stats_snapshot_with(cfg).unwrap();
  const auto s = std::find_if(stats.begin(), stats.end(), [](const auto& row) {
    return row.slug == "docker-images" && row.mode == "tee";
  });
  ASSERT_TRUE(s != stats.end()) << "row";
  EXPECT_EQ(s->recalls, 2) << "one count per distinct tee file";
}

TEST(Retriever, test_force_path_stores_null_exit_code) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef stored =
      detaild::store_inner(cfg, "trimmed list\n", "docker-images", std::nullopt, 2).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::optional<int64_t> exit =
      conn
          .query_row("SELECT exit_code FROM recall WHERE hash = ?1", db::params(stored.hash),
                     [](const db::Row& r) { return r.get<std::optional<int64_t>>(0); })
          .unwrap();
  EXPECT_FALSE(exit.has_value()) << "unknown exit codes must be stored as NULL, not 0";
}

TEST(Retriever, test_identical_restore_preserves_recalled_flag) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef stored = detaild::store_inner(cfg, "same fail\n", "cargo_test", 1, 1).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  detaild::mark_recalled(conn, stored.hash, "cargo_test");
  detaild::store_inner(cfg, "same fail\n", "cargo_test", 1, 1).unwrap();
  detaild::mark_recalled(conn, stored.hash, "cargo_test");
  const auto stats = detaild::stats_snapshot_with(cfg).unwrap();
  const auto s = std::find_if(stats.begin(), stats.end(), [](const auto& row) {
    return row.slug == "cargo_test" && row.mode == "sqlite";
  });
  ASSERT_TRUE(s != stats.end()) << "row";
  EXPECT_EQ(s->recalls, 1) << "identical re-store must not reset recalled and re-count reads";
}

TEST(Retriever, test_stats_recall_counted_on_read) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef stored = detaild::store_inner(cfg, "a\nb\nc\n", "gh-prs", 0, 2).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::optional<detaild::Row> row = detaild::load_by_hash(conn, stored.hash).unwrap().value();
  ASSERT_TRUE(row.has_value());
  detaild::bump_stat(conn, row->command, "sqlite", "recalls");
  const auto stats = detaild::stats_snapshot_with(cfg).unwrap();
  const auto s = std::find_if(stats.begin(), stats.end(), [](const auto& stat) {
    return stat.slug == "gh-prs" && stat.mode == "sqlite";
  });
  ASSERT_TRUE(s != stats.end()) << "row";
  EXPECT_EQ(s->elisions, 1);
  EXPECT_EQ(s->recalls, 1);
}

TEST(Retriever, test_stats_survive_entry_eviction) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  RetrieverConfig cfg = temp_cfg(dir.path());
  cfg.max_entries = 1;
  cfg.retention_days = 0;
  for (int i = 0; i < 4; ++i) {
    detaild::store_inner(cfg, fmt::format("o{}\n", i), "find", 1, 1).unwrap();
  }
  db::Connection conn = detaild::open(cfg).unwrap();
  const int64_t entries = conn
                              .query_row("SELECT COUNT(*) FROM recall", db::Params{},
                                         [](const db::Row& r) { return r.get<int64_t>(0); })
                              .unwrap();
  EXPECT_EQ(entries, 1);
  const auto stats = detaild::stats_snapshot_with(cfg).unwrap();
  const auto s = std::find_if(stats.begin(), stats.end(), [](const auto& row) {
    return row.slug == "find" && row.mode == "sqlite";
  });
  ASSERT_TRUE(s != stats.end()) << "row";
  EXPECT_EQ(s->elisions, 4) << "stats must survive FIFO eviction";
}

TEST(Retriever, test_old_schema_db_gains_recalled_column) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::PathBuf path = detaild::db_path(cfg).unwrap();
  rtk::fs::create_dir_all(*path.parent()).unwrap();
  {
    db::Connection conn = db::Connection::open(path).unwrap();
    conn.execute_batch(
            "CREATE TABLE recall (\n"
            "                hash TEXT PRIMARY KEY, command TEXT NOT NULL, cwd TEXT,\n"
            "                exit_code INTEGER, created_at INTEGER NOT NULL,\n"
            "                total_lines INTEGER NOT NULL, shown_upto INTEGER NOT NULL,\n"
            "                byte_size INTEGER NOT NULL, truncated INTEGER NOT NULL,\n"
            "                codec TEXT NOT NULL, blob BLOB NOT NULL\n"
            "            );")
        .unwrap();
  }

  const StoredRef stored =
      detaild::store_inner(cfg, "x\ny\n", "vitest", 1, 1).expect("store on old schema");
  db::Connection conn = detaild::open(cfg).unwrap();
  detaild::mark_recalled(conn, stored.hash, "vitest");
  const auto stats = detaild::stats_snapshot_with(cfg).unwrap();
  const auto s = std::find_if(stats.begin(), stats.end(), [](const auto& row) {
    return row.slug == "vitest" && row.mode == "sqlite";
  });
  ASSERT_TRUE(s != stats.end()) << "row";
  EXPECT_EQ(s->recalls, 1) << "recalled column must be added to old DBs";
}

namespace {

/// The path the per-thread connection is cached for.
std::optional<rtk::PathBuf> cached_path() {
  const auto& cache = retriever::detail::CONN_CACHE;
  if (!cache) return std::nullopt;
  return std::get<0>(*cache);
}

/// A connection to a store that exists, as the readers take it.
rtk::Result<std::optional<db::Connection>> open_existing(const RetrieverConfig& cfg) {
  rtk::Result<std::optional<db::Opened>> opened =
      detaild::open_existing_path(RTK_TRY(detaild::db_path(cfg)));
  if (opened.is_err()) return rtk::Err(std::move(opened).error());
  std::optional<db::Opened> value = std::move(opened).value();
  if (!value) return std::optional<db::Connection>{};
  return std::optional<db::Connection>(std::move(value->conn));
}

/// A current store missing a table, which only a step can bring back.
void store_without_tee_reads(const RetrieverConfig& cfg) {
  detaild::open(cfg)
      .expect("a new store should open")
      .execute("DROP TABLE tee_reads", db::Params{})
      .expect("drop should succeed");
}

/// A recall database as every release before `RecallSchema` left it: the
/// tables without `recall.recalled`, `user_version` 0, and one stored row.
void seed_unversioned_db(const rtk::Path& path) {
  db::Connection::open(path)
      .expect("open should succeed")
      .execute_batch(
          "CREATE TABLE recall (\n"
          "                    hash        TEXT PRIMARY KEY,\n"
          "                    command     TEXT NOT NULL,\n"
          "                    cwd         TEXT,\n"
          "                    exit_code   INTEGER,\n"
          "                    created_at  INTEGER NOT NULL,\n"
          "                    total_lines INTEGER NOT NULL,\n"
          "                    shown_upto  INTEGER NOT NULL,\n"
          "                    byte_size   INTEGER NOT NULL,\n"
          "                    truncated   INTEGER NOT NULL,\n"
          "                    codec       TEXT NOT NULL,\n"
          "                    blob        BLOB NOT NULL\n"
          "                );\n"
          "                CREATE TABLE tee_reads (path TEXT PRIMARY KEY);\n"
          "                CREATE INDEX idx_recall_command ON recall(command, created_at DESC);\n"
          "                CREATE INDEX idx_recall_created ON recall(created_at);\n"
          "                CREATE TABLE recall_stats (\n"
          "                    slug     TEXT NOT NULL,\n"
          "                    mode     TEXT NOT NULL,\n"
          "                    elisions INTEGER NOT NULL DEFAULT 0,\n"
          "                    recalls  INTEGER NOT NULL DEFAULT 0,\n"
          "                    PRIMARY KEY (slug, mode)\n"
          "                );\n"
          "                INSERT INTO recall (hash, command, created_at, total_lines, shown_upto, "
          "byte_size, truncated, codec, blob)\n"
          "                VALUES ('abc', 'vitest', 1, 2, 2, 4, 0, 'raw', x'780a790a');")
      .expect("unversioned schema should seed");
}

/// A connection to a store the first step reached.
db::Connection store_at_first_step(const rtk::Path& path) {
  seed_unversioned_db(path);
  db::Connection conn = db::Connection::open(path).expect("open should succeed");
  const std::vector<std::pair<retriever::detail::RecallSchema, db::Migration>> steps = {
      retriever::detail::MIGRATIONS[0]};
  db::Schema<retriever::detail::RecallSchema> first{db::DbKind::Recall,
                                                     false,
                                                    &steps};
  db::apply_migrations(conn, first, db::MigrationMode::GatedByVersion)
      .expect("the Initial step should apply");
  return conn;
}

}  // namespace

TEST(Retriever, test_fresh_recall_db_is_stamped_current_with_all_tables) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  db::Connection conn = detaild::open(temp_cfg(dir.path())).expect("a new store should open");

  EXPECT_EQ(db::testing::user_version(conn), retriever::detail::SCHEMA_VERSION);
  EXPECT_EQ(db::testing::application_id(conn), db::application_id(db::DbKind::Recall));
  for (const char* table : {"recall", "tee_reads", "recall_stats"}) {
    EXPECT_TRUE(db::table_exists(conn, table)) << table << " should exist";
  }
  EXPECT_TRUE(db::column_exists(conn, "recall", "recalled").expect("columns are readable"));
}

TEST(Retriever, test_unversioned_recall_db_upgrades_and_keeps_its_row) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
  seed_unversioned_db(path);

  std::optional<db::Connection> upgraded =
      std::move(open_existing(cfg)).expect("the upgrade should succeed");
  ASSERT_TRUE(upgraded.has_value()) << "an existing database opens";
  db::Connection conn = std::move(*upgraded);
  EXPECT_EQ(db::testing::user_version(conn), retriever::detail::SCHEMA_VERSION);
  EXPECT_EQ(db::testing::application_id(conn), db::application_id(db::DbKind::Recall))
      << "the upgrade tags it";
  using CommandRecalled = std::tuple<std::string, int64_t>;
  const CommandRecalled row =
      conn
          .query_row("SELECT command, recalled FROM recall", db::Params{},
                     [](const db::Row& r) -> rtk::Result<CommandRecalled> {
                       return CommandRecalled(RTK_TRY(r.get<std::string>(0)),
                                              RTK_TRY(r.get<int64_t>(1)));
                     })
          .expect("the stored row should survive with the new column");
  EXPECT_EQ(std::get<0>(row), "vitest");
  EXPECT_EQ(std::get<1>(row), 0);
}

TEST(Retriever, test_migrate_recalled_reports_a_refused_alter) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const rtk::PathBuf path = dir.path().join(rtk::Path("recall_test.db"));
  seed_unversioned_db(path);

  db::Connection conn = db::Connection::open(path).expect("open should succeed");
  conn.execute_batch("PRAGMA query_only = ON;").expect("pragma should be set");
  const rtk::Error err =
      std::move(detaild::migrate_recalled(conn)).expect_err("the refused ALTER should fail the step");
  EXPECT_TRUE(err.to_string_alternate().find("add column recall.recalled") != std::string::npos)
      << "error should name the statement: " << err.to_string_alternate();
}

TEST(Retriever, test_failed_recalled_step_keeps_the_previous_stamp_and_is_retried) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
  db::Connection conn = store_at_first_step(path);
  // A view cannot take a new column, so the Recalled step fails.
  conn.execute_batch("DROP TABLE recall; CREATE VIEW recall AS SELECT 'abc' AS hash;")
      .expect("view should replace the table");

  std::optional<db::Opened> maybe_opened = detaild::open_existing_path(path)
                                               .expect("the failing step should not fail the open");
  ASSERT_TRUE(maybe_opened.has_value()) << "database exists";
  db::Opened opened = std::move(*maybe_opened);
  EXPECT_TRUE(opened.behind.has_value());
  EXPECT_EQ(db::testing::user_version(conn), static_cast<int64_t>(retriever::detail::RecallSchema::Initial));

  conn.execute_batch("DROP VIEW recall; CREATE TABLE recall (hash TEXT PRIMARY KEY);")
      .expect("table should replace the view");
  std::optional<db::Connection> maybe_reopened =
      std::move(open_existing(cfg)).expect("the retry should succeed");
  ASSERT_TRUE(maybe_reopened.has_value()) << "database exists";
  db::Connection reopened = std::move(*maybe_reopened);
  EXPECT_TRUE(db::column_exists(reopened, "recall", "recalled").expect("columns are readable"));
  EXPECT_EQ(db::testing::user_version(reopened), retriever::detail::SCHEMA_VERSION);
}

TEST(Retriever, test_current_recall_db_is_not_migrated_again) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  store_without_tee_reads(cfg);

  std::optional<db::Connection> maybe_conn =
      std::move(open_existing(cfg)).expect("reopen should succeed");
  ASSERT_TRUE(maybe_conn.has_value()) << "database exists";
  db::Connection conn = std::move(*maybe_conn);
  EXPECT_FALSE(db::table_exists(conn, "tee_reads"))
      << "a stamped database applies no step again";
}

TEST(Retriever, test_tee_paths_use_the_cached_connection_and_never_create_the_store) {
  const auto cached_for = [](const rtk::Path& path) {
    return cached_path() == std::optional<rtk::PathBuf>(path);
  };
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");

  retriever::record_tee_elision(cfg, "vitest");
  detaild::record_tee_recall_with(cfg, "vitest", "/tmp/vitest.log");
  EXPECT_FALSE(path.exists()) << "the tee path must not create the store";
  EXPECT_FALSE(cached_for(path));

  (void)detaild::open(cfg).expect("a new store should open");
  retriever::record_tee_elision(cfg, "vitest");
  EXPECT_TRUE(cached_for(path)) << "an elision should use the cached connection";
  retriever::detail::CONN_CACHE.reset();
  detaild::record_tee_recall_with(cfg, "vitest", "/tmp/vitest.log");
  EXPECT_TRUE(cached_for(path)) << "a tee read should use the cached connection";

  const auto stats = detaild::stats_snapshot_with(cfg).expect("snapshot should succeed");
  const auto tee = std::find_if(stats.begin(), stats.end(), [](const auto& s) {
    return s.slug == "vitest" && s.mode == "tee";
  });
  ASSERT_TRUE(tee != stats.end()) << "the tee calls should be counted";
  EXPECT_EQ(tee->elisions, 1);
  EXPECT_EQ(tee->recalls, 1);
}

namespace {

/// The recall and tracking schemas on one file: `Tracker::new_` runs under
/// `RTK_DB_PATH`.
rtk::Error tracker_error(const rtk::Path& path) {
  return rtk::core::user_env::with_path(
      "RTK_DB_PATH", std::optional<rtk::PathBuf>(path), [] {
        return rtk::core::tracking::Tracker::new_()
            .map([](rtk::core::tracking::Tracker&&) { return rtk::Unit{}; })
            .expect_err("the tracker should refuse");
      });
}

}  // namespace

TEST(Retriever, test_the_cache_does_not_serve_another_path) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  RetrieverConfig other;
  other.database_path = dir.path().join(rtk::Path("other.db"));
  detaild::with_open(cfg, [](const db::Connection&) -> rtk::Result<rtk::Unit> { return rtk::Ok(); })
      .expect("a new store should open");
  (void)detaild::open(other).expect("a second store should open");

  const std::optional<std::optional<std::string>> served =
      detaild::with_existing(other, [](const db::Connection& conn) -> rtk::Result<std::optional<std::string>> {
        return conn.path();
      })
          .expect("the second store should open");
  ASSERT_TRUE(served.has_value()) << "the second store exists";
  // SQLite reports the path with symlinks resolved (`/var` is `/private/var`
  // on macOS), so both sides are.
  const auto canonical = [](const rtk::Path& path) {
    return rtk::fs::canonicalize(path).expect("the store's path should resolve");
  };
  EXPECT_EQ(canonical(rtk::Path(served->value_or(""))),
            canonical(detaild::db_path(other).expect("path resolves")))
      << "another path does not get this path's connection";
  EXPECT_EQ(cached_path(), std::optional<rtk::PathBuf>(detaild::db_path(other).expect("path resolves")));
}

TEST(Retriever, test_the_cache_does_not_serve_a_removed_store) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  detaild::with_open(cfg, [](const db::Connection&) -> rtk::Result<rtk::Unit> { return rtk::Ok(); })
      .expect("a new store should open");
  rtk::fs::remove_file(detaild::db_path(cfg).expect("path resolves"))
      .expect("the store should be removed");

  const std::optional<rtk::Unit> served =
      detaild::with_existing(cfg, [](const db::Connection&) -> rtk::Result<rtk::Unit> {
        return rtk::Ok();
      })
          .expect("a missing store is not an error");
  EXPECT_FALSE(served.has_value()) << "a removed store is not served from the cache";
  EXPECT_FALSE(cached_path().has_value()) << "the stale connection is dropped";
}

TEST(Retriever, test_the_cache_does_not_serve_a_store_deleted_and_recreated) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
  detaild::with_open(cfg, [](const db::Connection&) -> rtk::Result<rtk::Unit> { return rtk::Ok(); })
      .expect("a new store should open");
  rtk::fs::remove_file(path).expect("the store should be removed");
  // A new file at the same path, with a row the old, unlinked one lacks.
  db::Connection fresh = detaild::open(cfg).expect("a new store should open");
  detaild::bump_stat(fresh, "vitest", "tee", "elisions");

  const std::optional<int64_t> rows =
      detaild::with_existing(cfg, [](const db::Connection& conn) -> rtk::Result<int64_t> {
        return conn.query_row("SELECT COUNT(*) FROM recall_stats", db::Params{},
                              [](const db::Row& row) { return row.get<int64_t>(0); });
      })
          .expect("the recreated store should open");
  ASSERT_TRUE(rows.has_value()) << "the recreated store exists";
  EXPECT_EQ(*rows, 1) << "the connection is to the new file";
}

TEST(Retriever, test_a_store_replaced_while_it_opens_is_used_once_and_not_cached) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
  (void)detaild::open(cfg).expect("a new store should open");

  // The store is deleted and recreated after the open, before the cache
  // looks at the path again.
  const std::optional<rtk::Unit> opened =
      detaild::with_cached(
          path,
          [](const rtk::Path& p) -> rtk::Result<std::optional<db::Opened>> {
            rtk::Result<std::optional<db::Opened>> conn = detaild::open_existing_path(p);
            if (conn.is_err()) return rtk::Err(std::move(conn).error());
            rtk::fs::remove_file(p).expect("the store should be removed");
            (void)detaild::open_path(p).expect("the store should be recreated");
            return conn;
          },
          [](const db::Connection&) -> rtk::Result<rtk::Unit> { return rtk::Ok(); })
          .expect("the open should succeed");

  EXPECT_TRUE(opened.has_value()) << "the connection is still used once";
  EXPECT_FALSE(cached_path().has_value()) << "but it is not cached for the new file";
}

namespace {

/// `path` as a failed step leaves it: readable, with the step not applied.
db::Opened behind(const rtk::Path& path) {
  db::Opened opened;
  opened.conn = db::Connection::open_with_flags(path, db::OpenFlags::kReadOnly())
                    .expect("the store should open read-only");
  opened.behind = "disk full";
  return opened;
}

/// A statement on a column no store has.
rtk::Result<rtk::Unit> delete_by_missing_column(const db::Connection& conn) {
  RTK_TRY_VOID(conn.execute("DELETE FROM recall WHERE no_such_column = 1", db::Params{}));
  return rtk::Ok();
}

/// What [`delete_by_missing_column`] fails with on a store behind.
constexpr std::string_view MISSING_COLUMN_NOTED =
    "no such column: no_such_column (recall database was not upgraded: disk full)";

/// A store the first step reached, whose `recalled` step cannot run.
rtk::PathBuf stuck_store(const RetrieverConfig& cfg) {
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
  db::Connection conn = store_at_first_step(path);
  conn.execute_batch("DROP TABLE recall; CREATE VIEW recall AS SELECT 'abc' AS hash;")
      .expect("view should replace the table");
  return path;
}

}  // namespace

TEST(Retriever, test_a_store_that_failed_to_upgrade_says_why) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  stuck_store(cfg);

  std::optional<std::string> maybe_note = detaild::not_upgraded_with(cfg);
  ASSERT_TRUE(maybe_note.has_value()) << "the store is behind";
  const std::string note = std::move(*maybe_note);
  EXPECT_TRUE(rtk::str::starts_with(note, "recall database was not upgraded: ")) << note;
}

TEST(Retriever, test_a_current_or_missing_store_has_nothing_to_say) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  EXPECT_FALSE(detaild::not_upgraded_with(cfg).has_value()) << "no store";
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
  EXPECT_FALSE(path.exists()) << "and none is created";

  (void)detaild::open_path(path).expect("the store should be created");
  EXPECT_FALSE(detaild::not_upgraded_with(cfg).has_value()) << "a current store";
}

TEST(Retriever, test_a_reset_gives_the_migration_of_the_store_another_chance) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
  // A store at its first version, without the column the reset clears, that the
  // cached connection found stuck.
  db::Connection conn = store_at_first_step(path);
  detaild::with_cached(
      path,
      [&](const rtk::Path&) -> rtk::Result<std::optional<db::Opened>> {
        db::Opened opened;
        opened.conn = std::move(conn);
        opened.behind = "database is locked";
        return std::optional<db::Opened>(std::move(opened));
      },
      [](const db::Connection&) -> rtk::Result<rtk::Unit> { return rtk::Ok(); })
      .expect("the connection should be cached");

  detaild::reset_stats_with(cfg).expect("the column should be back");
  EXPECT_FALSE(detaild::not_upgraded_with(cfg).has_value()) << "and it is not behind anymore";

  db::Connection reopened = db::Connection::open(path).expect("open should succeed");
  EXPECT_TRUE(db::column_exists(reopened, "recall", "recalled").expect("columns are readable"));
}

TEST(Retriever, test_a_store_behind_serves_what_it_holds) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const rtk::PathBuf path = dir.path().join(rtk::Path("recall_test.db"));
  seed_unversioned_db(path);

  const std::optional<std::string> command =
      detaild::with_cached(
          path, [](const rtk::Path& p) -> rtk::Result<std::optional<db::Opened>> {
            return std::optional<db::Opened>(behind(p));
          },
          [](const db::Connection& conn) -> rtk::Result<std::string> {
            return conn.query_row("SELECT command FROM recall", db::Params{},
                                  [](const db::Row& r) { return r.get<std::string>(0); });
          })
          .expect("what the store holds should be read");
  ASSERT_TRUE(command.has_value()) << "the store should be there";
  EXPECT_EQ(*command, "vitest");
}

TEST(Retriever, test_a_store_behind_says_why_a_column_is_missing) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const rtk::PathBuf path = dir.path().join(rtk::Path("recall_test.db"));
  seed_unversioned_db(path);

  rtk::Error first =
      detaild::with_cached(
          path, [](const rtk::Path& p) -> rtk::Result<std::optional<db::Opened>> {
            return std::optional<db::Opened>(behind(p));
          },
          delete_by_missing_column)
          .expect_err("the column is missing");
  // The same connection, now served from the cache.
  rtk::Error cached = detaild::with_cached(
                              path,
                              [](const rtk::Path&) -> rtk::Result<std::optional<db::Opened>> {
                                rtk::panic("the connection should be cached");
                              },
                              delete_by_missing_column)
                          .expect_err("the column is still missing");
  EXPECT_EQ(first.to_string_alternate(), MISSING_COLUMN_NOTED);
  EXPECT_EQ(cached.to_string_alternate(), MISSING_COLUMN_NOTED);
}

TEST(Retriever, test_a_store_behind_says_why_on_a_connection_that_is_not_cached) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const rtk::PathBuf path = dir.path().join(rtk::Path("recall_test.db"));
  seed_unversioned_db(path);

  const rtk::Error err =
      detaild::with_cached(
          path,
          [](const rtk::Path& p) -> rtk::Result<std::optional<db::Opened>> {
            db::Opened opened = behind(p);
            rtk::fs::remove_file(p).expect("the store should be removed");
            return std::optional<db::Opened>(std::move(opened));
          },
          delete_by_missing_column)
          .expect_err("the column is missing");

  EXPECT_EQ(err.to_string_alternate(), MISSING_COLUMN_NOTED);
}

TEST(Retriever, test_only_a_missing_table_on_a_store_behind_gets_the_note) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const rtk::PathBuf path = dir.path().join(rtk::Path("recall_test.db"));
  seed_unversioned_db(path);
  const auto missing = [](const db::Connection& conn) -> rtk::Result<rtk::Unit> {
    RTK_TRY_VOID(conn.execute("DELETE FROM no_such_table", db::Params{}));
    return rtk::Ok();
  };

  db::Opened current;
  current.conn = db::Connection::open(path).expect("open should succeed");
  const rtk::Error err =
      std::move(detaild::query(current, missing)).expect_err("the table is missing");
  EXPECT_EQ(db::missing_object(err), std::optional<std::string_view>("no such table: no_such_table"))
      << "the error is left as it is";

  const rtk::Error corrupt =
      std::move(detaild::query(behind(path), [](const db::Connection&) -> rtk::Result<rtk::Unit> {
        RTK_BAIL("the entry is corrupt");
      }))
          .expect_err("the query fails");
  EXPECT_EQ(corrupt.to_string_alternate(), "the entry is corrupt");
}

TEST(Retriever, test_init_leaves_the_store_alone_without_a_data_directory) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());

  detaild::replay_at(std::nullopt, cfg).expect("no data directory means no store, not a failure");
}

TEST(Retriever, test_init_does_nothing_while_recall_is_disabled) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
  store_without_tee_reads(cfg);
  const auto table_back = [&path] {
    db::Connection conn = db::Connection::open(path).expect("open should succeed");
    return db::table_exists(conn, "tee_reads");
  };

  RetrieverConfig disabled = temp_cfg(dir.path());
  disabled.mode = RecoveryMode::Disabled;
  detaild::ensure_schema_fresh_with(disabled).expect("a disabled replay is a no-op");
  EXPECT_FALSE(table_back()) << "retriever.mode = disabled";
  for (const char* variable : {"RTK_RECALL", "RTK_TEE"}) {
    rtk::core::user_env::with_vars({{variable, std::optional<std::string_view>("0")}}, [&] {
      detaild::ensure_schema_fresh_with(cfg).expect("a disabled replay is a no-op");
    });
    EXPECT_FALSE(table_back()) << variable << "=0";
  }

  detaild::ensure_schema_fresh_with(cfg).expect("an enabled replay works");
  EXPECT_TRUE(table_back());
}

TEST(Retriever, test_readers_share_the_cached_connection_and_never_create_the_store) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
  const auto cached = [](const rtk::Path& p) {
    return cached_path() == std::optional<rtk::PathBuf>(p);
  };

  EXPECT_TRUE(detaild::stats_snapshot_with(cfg).expect("a missing store has no stats").empty());
  detaild::reset_stats_with(cfg).expect("a missing store has nothing to reset");
  EXPECT_FALSE(path.exists());
  EXPECT_FALSE(cached(path));

  (void)detaild::open(cfg).expect("a new store should open");
  detaild::stats_snapshot_with(cfg).expect("snapshot should succeed");
  EXPECT_TRUE(cached(path)) << "a reader should use the cached connection";
}

TEST(Retriever, test_failed_reset_leaves_the_cached_connection_usable) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  store_without_tee_reads(cfg);

  const rtk::Error err =
      std::move(detaild::reset_stats_with(cfg)).expect_err("the reset needs tee_reads");
  EXPECT_TRUE(err.to_string_alternate().find("Failed to clear recall stats") != std::string::npos)
      << err.to_string_alternate();
  const std::optional<bool> idle =
      detaild::with_existing(cfg, [](const db::Connection& conn) -> rtk::Result<bool> {
        return conn.is_autocommit();
      })
          .expect("the store should open");
  ASSERT_TRUE(idle.has_value()) << "the store exists";
  EXPECT_TRUE(*idle) << "a failed reset must not leave a transaction open";
  EXPECT_TRUE(detaild::stats_snapshot_with(cfg).is_ok())
      << "readers still work after the failed reset";
}

TEST(Retriever, test_tracking_refuses_a_recall_file_and_writes_nothing) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  (void)detaild::open(cfg).expect("a new store should open");
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");

  const rtk::Error err = tracker_error(path);
  EXPECT_TRUE(err.to_string_alternate().find(
                  "is the rtk recall database, not the tracking one; set RTK_DB_PATH or [tracking] "
                  "database_path to another file") != std::string::npos)
      << "error should name the database: " << err.to_string_alternate();
  db::Connection conn = db::Connection::open(path).expect("open should succeed");
  EXPECT_EQ(db::testing::application_id(conn), db::application_id(db::DbKind::Recall));
  EXPECT_EQ(db::testing::user_version(conn), retriever::detail::SCHEMA_VERSION);
  EXPECT_FALSE(db::table_exists(conn, "commands"));
}

TEST(Retriever, test_recall_refuses_a_tracking_file_and_writes_nothing) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const rtk::PathBuf path = dir.path().join(rtk::Path("history.db"));
  rtk::core::user_env::with_path("RTK_DB_PATH", std::optional<rtk::PathBuf>(path), [&] {
    (void)rtk::core::tracking::Tracker::new_().expect("a new tracking database should open");
  });
  RetrieverConfig cfg;
  cfg.database_path = path;
  std::pair<int32_t, int64_t> before;
  {
    db::Connection conn = db::Connection::open(path).expect("open should succeed");
    before = {db::testing::application_id(conn), db::testing::user_version(conn)};
  }

  std::vector<rtk::Result<rtk::Unit>> refusals;
  {
    rtk::Result<db::Connection> opened = detaild::open(cfg);
    if (opened.is_ok()) {
      refusals.push_back(rtk::Ok());
    } else {
      refusals.push_back(rtk::Err(std::move(opened).error()));
    }
  }
  {
    rtk::Result<std::optional<rtk::Unit>> opened =
        detaild::with_existing(cfg, [](const db::Connection&) -> rtk::Result<rtk::Unit> {
          return rtk::Ok();
        });
    if (opened.is_ok()) {
      refusals.push_back(rtk::Ok());
    } else {
      refusals.push_back(rtk::Err(std::move(opened).error()));
    }
  }
  {
    rtk::Result<db::Connection> conn = db::Connection::open(path);
    if (conn.is_err()) {
      refusals.push_back(rtk::Err(std::move(conn).error()));
    } else {
      refusals.push_back(db::apply_migrations(conn.value(), retriever::detail::SCHEMA(),
                                              db::MigrationMode::Always));
    }
  }
  for (auto& refusal : refusals) {
    const rtk::Error err = std::move(refusal).expect_err("a tracking file is not a recall store");
    EXPECT_TRUE(err.to_string_alternate().find(
                    "is the rtk tracking database, not the recall one; set RTK_RECALL_DB or "
                    "[retriever] database_path to another file") != std::string::npos)
        << "error should name the database: " << err.to_string_alternate();
  }
  db::Connection conn = db::Connection::open(path).expect("open should succeed");
  EXPECT_EQ(db::testing::application_id(conn), before.first);
  EXPECT_EQ(db::testing::user_version(conn), before.second);
  EXPECT_FALSE(db::table_exists(conn, "recall"));
}

TEST(Retriever, test_recall_refuses_an_untagged_file_with_a_stamp) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const rtk::PathBuf path = dir.path().join(rtk::Path("history.db"));
  rtk::core::user_env::with_path("RTK_DB_PATH", std::optional<rtk::PathBuf>(path), [&] {
    (void)rtk::core::tracking::Tracker::new_().expect("a new tracking database should open");
  });
  // A tracking database from a release that tagged nothing.
  db::Connection::open(path)
      .expect("open should succeed")
      .pragma_update(std::nullopt, "application_id", db::Value(int64_t{0}))
      .expect("tag should be cleared");
  RetrieverConfig cfg;
  cfg.database_path = path;

  const rtk::Error err =
      std::move(detaild::open(cfg)).expect_err("a legacy tracking file is not a recall store");
  EXPECT_TRUE(err.to_string_alternate().find(
                  "is not the recall database (it is an older rtk database or another "
                  "application's file); set RTK_RECALL_DB or [retriever] database_path to another "
                  "file") != std::string::npos)
      << "error should name the database: " << err.to_string_alternate();
  db::Connection conn = db::Connection::open(path).expect("open should succeed");
  EXPECT_EQ(db::testing::application_id(conn), 0);
  EXPECT_FALSE(db::table_exists(conn, "recall"));
}

TEST(Retriever, test_open_restricts_the_database_and_its_sidecars) {
  // Both openers meet a file that exists; a store nobody has created is
  // covered by the umask test below.
  for (const bool via_open_existing : {false, true}) {
    rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
    const RetrieverConfig cfg = temp_cfg(dir.path());
    const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
    // Held open so the sidecars outlive it.
    db::Connection holder = db::Connection::open(path).expect("open should succeed");
    db::testing::enable_wal(holder);
    holder.execute("CREATE TABLE held (x INTEGER)", db::Params{})
        .expect("table should be created");
    std::vector<rtk::Path> files{path};
    for (const rtk::PathBuf& sidecar : db::db_sidecars(path)) files.push_back(sidecar);
    for (const rtk::Path& file : files) {
      db::testing::chmod(file, 0644);
    }

    if (via_open_existing) {
      std::optional<db::Connection> existing =
          std::move(open_existing(cfg)).expect("the open should succeed");
      ASSERT_TRUE(existing.has_value()) << "the store exists";
    } else {
      (void)detaild::open(cfg).expect("the open should succeed");
    }
    for (const rtk::Path& file : files) {
      EXPECT_EQ(db::testing::mode_bits(file), 0600u)
          << "expected 0600 on " << file.display() << " (open_existing: " << via_open_existing << ")";
    }
  }
}

TEST(Retriever, test_a_new_store_and_its_sidecars_are_owner_only_under_umask_022) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
  EXPECT_FALSE(path.exists()) << "this is a store nobody has created";

  // Kept open: the `-wal`/`-shm` this connection created exist only while it does.
  std::optional<db::Connection> opened =
      rtk::core::test_isolation::with_umask(022, [&] { return detaild::open(cfg); }).ok();

  ASSERT_TRUE(opened.has_value()) << "a new store should open";
  std::vector<rtk::Path> files{path};
  for (const rtk::PathBuf& sidecar : db::db_sidecars(path)) files.push_back(sidecar);
  for (const rtk::Path& file : files) {
    EXPECT_EQ(db::testing::mode_bits(file), 0600u) << "expected 0600 on " << file.display();
  }
}

TEST(Retriever, test_a_read_only_store_is_made_writable_and_written) {
  for (const bool unversioned : {false, true}) {
    rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
    const RetrieverConfig cfg = temp_cfg(dir.path());
    const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");
    if (unversioned) {
      seed_unversioned_db(path);
    } else {
      (void)detaild::open(cfg).expect("a new store should open");
    }
    db::testing::chmod(path, 0444);
    {
      rtk::fs::OpenOptions probe;
      probe.write = true;
      if (probe.open(path).is_ok()) {
        rtk::io::eprintln(
            "skipped (unversioned: {}): a 0444 store stays writable for this user (root)",
            unversioned);
        continue;
      }
    }

    const std::optional<int64_t> written =
        detaild::with_existing(cfg, [](const db::Connection& conn) -> rtk::Result<int64_t> {
          RTK_TRY_VOID(
              conn.execute("INSERT INTO tee_reads (path) VALUES ('/tmp/x.log')", db::Params{}));
          return db::testing::user_version(conn);
        })
            .expect("a read-only store should open writable");
    ASSERT_TRUE(written.has_value()) << "the store exists";
    EXPECT_EQ(*written, retriever::detail::SCHEMA_VERSION) << "unversioned: " << unversioned;
    retriever::detail::CONN_CACHE.reset();
  }
}

TEST(Retriever, test_init_replays_the_steps_on_an_existing_store_only) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const rtk::PathBuf path = detaild::db_path(cfg).expect("path resolves");

  detaild::ensure_schema_fresh_with(cfg).expect("a missing store is not an error");
  EXPECT_FALSE(path.exists()) << "a replay must not create the store";

  store_without_tee_reads(cfg);
  detaild::ensure_schema_fresh_with(cfg).expect("the replay should succeed");

  db::Connection conn = db::Connection::open(path).expect("open should succeed");
  EXPECT_TRUE(db::table_exists(conn, "tee_reads")) << "the replay recreates a dropped table";
  EXPECT_EQ(db::testing::user_version(conn), retriever::detail::SCHEMA_VERSION);
}

TEST(Retriever, test_stat_key_canonical_across_elision_and_recall_sides) {
  const std::string_view raw = "helm install a-very-long-release-name ./some/long/chart/path";
  const std::string filename_slug = rtk::core::tee_file::sanitize_slug(raw);
  EXPECT_EQ(detaild::stat_key(raw), detaild::stat_key(filename_slug))
      << "raw slug and tee-filename slug must map to the same stats key";
}

TEST(Retriever, test_stat_key_bounds_toml_raw_command_slugs) {
  const std::string a = detaild::stat_key("helm install myapp ./chart");
  const std::string b = detaild::stat_key("helm install other ./elsewhere --wait");
  EXPECT_EQ(a, b) << "same subcommand family must aggregate";
  EXPECT_TRUE(a.size() <= 24) << "key stays bounded: " << a;
  EXPECT_TRUE(rtk::str::starts_with(a, "helm")) << "key stays readable: " << a;
}

TEST(Retriever, test_bump_stat_uses_canonical_key) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::string_view raw = "helm install a-very-long-release-name ./some/long/chart/path";
  detaild::bump_stat(conn, raw, "tee", "elisions");
  const std::string filename_slug = rtk::core::tee_file::sanitize_slug(raw);
  detaild::bump_stat(conn, filename_slug, "tee", "recalls");
  const auto stats = detaild::stats_snapshot_with(cfg).unwrap();
  std::vector<const retriever::RecallStat*> rows;
  for (const auto& s : stats) {
    if (s.mode == "tee") rows.push_back(&s);
  }
  ASSERT_EQ(rows.size(), 1u) << "one reconciled row, got: "
                             << rows.size();
  EXPECT_EQ(rows[0]->elisions, 1);
  EXPECT_EQ(rows[0]->recalls, 1);
}

TEST(Retriever, test_stat_family_collapses_invocation_slugs) {
  EXPECT_EQ(detaild::stat_family("grep_0__tmp__tmpXYZ"), "grep");
  EXPECT_EQ(detaild::stat_family("grep_9_src_cmds_cloud_wget"), "grep");
  EXPECT_EQ(detaild::stat_family("grep_skipped"), "grep_skipped");
  EXPECT_EQ(detaild::stat_family("docker-images"), "docker-images");
  EXPECT_EQ(detaild::stat_family("aws_s3_ls"), "aws_s3_ls");
  EXPECT_EQ(detaild::stat_family("cargo_test"), "cargo_test");
}

TEST(Retriever, test_stats_snapshot_aggregates_families) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  db::Connection conn = detaild::open(cfg).unwrap();
  detaild::bump_stat(conn, "grep_0__tmp_a", "sqlite", "elisions");
  detaild::bump_stat(conn, "grep_1__tmp_b", "sqlite", "elisions");
  detaild::bump_stat(conn, "grep_1__tmp_b", "sqlite", "recalls");
  const auto stats = detaild::stats_snapshot_with(cfg).unwrap();
  std::vector<const retriever::RecallStat*> greps;
  for (const auto& s : stats) {
    if (s.mode == "sqlite" && s.slug == "grep") greps.push_back(&s);
  }
  ASSERT_EQ(greps.size(), 1u) << "one aggregated family row";
  EXPECT_EQ(greps[0]->elisions, 2);
  EXPECT_EQ(greps[0]->recalls, 1);
}

TEST(Retriever, test_ambiguous_prefix_errors_with_candidates) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  db::Connection conn = detaild::open(cfg).unwrap();
  insert_row(conn, "aaa111111111", "cmd1");
  insert_row(conn, "aaa222222222", "cmd2");
  const std::string msg =
      std::move(detaild::load_by_hash(conn, "aaa")).expect_err("must be ambiguous").to_string();
  EXPECT_TRUE(msg.find("aaa111111111") != std::string::npos) << "candidates listed: " << msg;
  EXPECT_TRUE(msg.find("aaa222222222") != std::string::npos) << "candidates listed: " << msg;
}

TEST(Retriever, test_unique_prefix_still_resolves) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  db::Connection conn = detaild::open(cfg).unwrap();
  insert_row(conn, "aaa111111111", "cmd1");
  insert_row(conn, "bbb222222222", "cmd2");
  EXPECT_TRUE(detaild::load_by_hash(conn, "aaa").unwrap().has_value());
  EXPECT_TRUE(detaild::load_by_hash(conn, "aaa111111111").unwrap().has_value());
  EXPECT_FALSE(detaild::load_by_hash(conn, "ccc").unwrap().has_value());
}

TEST(Retriever, test_load_by_hash_prefix) {
  rtk::core::test_isolation::TempDir dir = rtk::core::test_isolation::tempdir();
  const RetrieverConfig cfg = temp_cfg(dir.path());
  const StoredRef stored = detaild::store_inner(cfg, "hello world\n", "cmd", 0, 1).unwrap();
  db::Connection conn = detaild::open(cfg).unwrap();
  const std::string prefix = stored.hash.substr(0, 6);
  EXPECT_TRUE(detaild::load_by_hash(conn, prefix).unwrap().has_value());
}
