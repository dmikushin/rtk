// `src/core/db.rs`'s `mod tests`, translated test for test.

#include "core/db.hpp"

#include "core/test_isolation.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace rtk::core::db;  // NOLINT: `use super::*;`
/// Rust's `super::testing`, spelled apart from googletest's `::testing`.
namespace dbtesting = rtk::core::db::testing;

/// `#[derive(Clone, Copy, Debug)] enum Versions { First = 1, Second = 2 }`
enum class Versions : int32_t { First = 1, Second = 2 };

constexpr int64_t number(Versions v) { return static_cast<int64_t>(v); }

constexpr int32_t TEST_ID = 0x52544B01;
/// The recall kind's tag, another rtk database's to the tracking schema.
constexpr int32_t OTHER_ID = 0x52544B02;
/// A tag no rtk database writes.
constexpr int32_t FOREIGN_ID = 0x12345678;

rtk::Result<rtk::Unit> create_owned_table(const rtk::core::db::Connection& conn) {
  RTK_TRY_VOID(conn.execute("CREATE TABLE owned (x INTEGER)", Params{}));
  return rtk::Ok();
}

const std::vector<std::pair<Versions, Migration>> OWNED = {{Versions::First, create_owned_table}};


Schema<Versions> schema(const std::vector<std::pair<Versions, Migration>>& steps,
                        bool owns_untagged_stamps) {
  return Schema<Versions>{DbKind::Tracking, owns_untagged_stamps, &steps};
}

namespace {

rtk::Result<rtk::Unit> create_first_table(const Connection& conn) {
  RTK_TRY_VOID(conn.execute("CREATE TABLE IF NOT EXISTS first (x INTEGER)", Params{}));
  return rtk::Ok();
}

rtk::Result<rtk::Unit> create_second_table(const Connection& conn) {
  RTK_TRY_VOID(conn.execute("CREATE TABLE IF NOT EXISTS second (x INTEGER)", Params{}));
  return rtk::Ok();
}

const std::vector<std::pair<Versions, Migration>> FIRST_STEP = {
    {Versions::First, create_first_table}};

const std::vector<std::pair<Versions, Migration>> TWO_STEPS = {
    {Versions::First, create_first_table}, {Versions::Second, create_second_table}};

OpenFlags read_only_flags() {
  return OpenFlags::kReadOnly() | OpenFlags::kUri() | OpenFlags::kNoMutex();
}

/// `claim` on a connection that SQLite opened read-only.
rtk::Result<Opened> claim_read_only(const rtk::Path& path,
                                    const Schema<Versions>& schema,
                                    MigrationMode mode) {
  Connection conn = RTK_TRY(detail::open_db(path, read_only_flags(), "test"));
  detail::Identity identity = RTK_TRY(detail::read_identity(conn, "test"));
  return detail::claim(std::move(conn), identity, path, schema, mode, read_only_flags());
}

/// A database file stamped at the first step only, by a build that knew just it.
rtk::PathBuf stale_db(const rtk::Path& dir) {
  rtk::Path path = dir.join(rtk::Path("history.db"));
  Connection conn = Connection::open(path).expect("open should succeed");
  apply_migrations(conn, schema(FIRST_STEP, false), MigrationMode::Always)
      .expect("seeding should succeed");
  return path;
}

}  // namespace

/// Opens `path` with the open that creates a missing file, or the one that only
/// takes a file that is there.
rtk::Result<Connection> open_ours(bool creating, const rtk::Path& path) {
  Schema<Versions> s = schema(OWNED, true);
  MigrationMode mode = MigrationMode::GatedByVersion;
  if (creating) {
    rtk::Result<Opened> opened = open_and_migrate(path, s, mode);
    if (opened.is_err()) return rtk::Err(std::move(opened).error());
    return std::move(opened).value().conn;
  }
  rtk::Result<std::optional<Opened>> opened = open_existing_and_migrate(path, s, mode);
  if (opened.is_err()) return rtk::Err(std::move(opened).error());
  return std::move(opened).value().value().conn;
}

/// A throwaway directory, removed when the test ends. Rust's `TempDir` drops
/// itself; here the test holds one.
class Tmp {
 public:
  Tmp() : dir_(rtk::core::test_isolation::tempdir()) {}
  const rtk::Path& path() const { return dir_.path(); }

 private:
  rtk::core::test_isolation::TempDir dir_;
};

}  // namespace

TEST(Db, TestAddColumnIfMissingMatchesNamesLikeSqlite) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  conn.execute("CREATE TABLE t (Exec_Time_Ms INTEGER)", Params{}).expect("table should be created");

  add_column_if_missing(conn, "t", "exec_time_ms", "INTEGER DEFAULT 0")
      .expect("a column differing only in case is already there");
}

TEST(Db, TestStepRolledBackBySqliteIsNotStamped) {
  // What SQLite can do on its own after SQLITE_IOERR or SQLITE_FULL.
  auto rolled_back_step = [](const Connection& conn) -> rtk::Result<rtk::Unit> {
    RTK_TRY_VOID(conn.execute_batch("ROLLBACK"));
    RTK_TRY_VOID(conn.execute("CREATE TABLE after_rollback (x INTEGER)", Params{}));
    return rtk::Ok();
  };
  Connection conn = Connection::open_in_memory().expect("open should succeed");

  const std::vector<std::pair<Versions, Migration>> steps = {
      {Versions::First, +rolled_back_step}};
  rtk::Error err =
      apply_migrations(conn, schema(steps, false), MigrationMode::GatedByVersion)
          .expect_err("a rolled-back step should fail");
  EXPECT_EQ(dbtesting::user_version(conn), 0);
  EXPECT_TRUE(err.to_string_alternate().find("rolled back") != std::string::npos)
      << "error should say the step was rolled back: " << err.to_string_alternate();
}

TEST(Db, TestDbSidecarsAreSiblingsNotChildren) {
  std::vector<rtk::PathBuf> got = db_sidecars(rtk::Path("/data/rtk/history.db"));
  std::vector<rtk::PathBuf> want = {rtk::PathBuf("/data/rtk/history.db-wal"),
                                    rtk::PathBuf("/data/rtk/history.db-shm")};
  ASSERT_EQ(got.size(), want.size());
  for (size_t i = 0; i < got.size(); ++i) {
    EXPECT_EQ(got[i].as_str(), want[i].as_str())
        << "PathBuf::push would yield history.db/-wal and silently harden nothing";
  }
}

TEST(Db, TestRestrictSidecarsCoversTheWalFilesOnly) {
  Tmp tmp;
  rtk::Path db = tmp.path().join(rtk::Path("history.db"));
  rtk::Path wal = tmp.path().join(rtk::Path("history.db-wal"));
  rtk::Path shm = tmp.path().join(rtk::Path("history.db-shm"));
  for (const rtk::Path* p : {&db, &wal, &shm}) {
    rtk::fs::write(*p, "x").expect("write");
    dbtesting::chmod(*p, 0644);
  }

  detail::restrict_sidecars(db);

  for (const rtk::Path* p : {&wal, &shm}) {
    EXPECT_EQ(dbtesting::mode_bits(*p), 0600) << "expected 0600 on " << p->display();
  }
  EXPECT_EQ(dbtesting::mode_bits(db), 0644) << "the main file is claim's to restrict";
}

TEST(Db, TestAFreshDatabaseIsTaggedWithItsStamp) {
  for (MigrationMode mode : {MigrationMode::GatedByVersion, MigrationMode::Always}) {
    Connection conn = Connection::open_in_memory().expect("open should succeed");
    apply_migrations(conn, schema(OWNED, false), mode).expect("migration should apply");
    detail::Identity got = dbtesting::identity(conn);
    EXPECT_EQ(got.first, TEST_ID);
    EXPECT_EQ(got.second, static_cast<int64_t>(Versions::First));
  }
}

TEST(Db, TestApplicationIdsArePinned) {
  EXPECT_EQ(application_id(DbKind::Tracking), 0x52544B01);
  EXPECT_EQ(application_id(DbKind::Recall), 0x52544B02);
  for (const detail::KindInfo& entry : detail::KINDS) {
    std::optional<DbKind> found = from_application_id(application_id(entry.kind));
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(*found, entry.kind);
  }
  EXPECT_FALSE(from_application_id(FOREIGN_ID).has_value());
  EXPECT_FALSE(from_application_id(0x52544B00).has_value());
}

TEST(Db, TestAnotherDatabasesTagIsRefusedBeforeAnyStep) {
  struct Case {
    int32_t tag;
    std::string shape;
  };
  const std::vector<Case> cases = {
      {OTHER_ID,
       "is the rtk recall database, not the tracking one; set RTK_DB_PATH or [tracking] "
       "database_path to another file"},
      {FOREIGN_ID,
       "belongs to another application; set RTK_DB_PATH or [tracking] database_path to another "
       "file"},
      {application_id(DbKind::Next),
       "is a newer rtk database, not the tracking one; set RTK_DB_PATH or [tracking] database_path "
       "to another file"},
      {0x52544B00,
       "belongs to another application; set RTK_DB_PATH or [tracking] database_path to another "
       "file"},
  };
  for (const Case& c : cases) {
    for (MigrationMode mode : {MigrationMode::GatedByVersion, MigrationMode::Always}) {
      Connection conn = Connection::open_in_memory().expect("open should succeed");
      conn.pragma_update(std::nullopt, "application_id", Value(c.tag)).expect("tag should be set");

      rtk::Error err = apply_migrations(conn, schema(OWNED, true), mode)
                           .expect_err("a foreign file should be refused");
      EXPECT_TRUE(err.to_string_alternate().find(c.shape) != std::string::npos)
          << "error should read `" << c.shape << "`: " << err.to_string_alternate();
      detail::Identity got = dbtesting::identity(conn);
      EXPECT_EQ(got.first, c.tag);
      EXPECT_EQ(got.second, 0) << "nothing is written";
      EXPECT_FALSE(table_exists(conn, "owned")) << "no step runs";
    }
  }
}

TEST(Db, TestTheOtherDatabasesSettingIsNamedForRecall) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  conn.pragma_update(std::nullopt, "application_id", Value(TEST_ID)).expect("tag should be set");
  Schema<Versions> recall{DbKind::Recall, false, &OWNED};

  rtk::Error err = apply_migrations(conn, recall, MigrationMode::GatedByVersion)
                       .expect_err("a tracking file is not a recall store");
  EXPECT_TRUE(err.to_string_alternate().find(
                  "is the rtk tracking database, not the recall one; set RTK_RECALL_DB or "
                  "[retriever] database_path to another file") != std::string::npos)
      << err.to_string_alternate();
}

TEST(Db, TestAnUntaggedStampIsAcceptedOnlyByTheDatabaseThatNeverTagged) {
  for (auto [owns_untagged_stamps, accepted] : {std::pair{true, true}, std::pair{false, false}}) {
    for (MigrationMode mode : {MigrationMode::GatedByVersion, MigrationMode::Always}) {
      Connection conn = Connection::open_in_memory().expect("open should succeed");
      conn.pragma_update(std::nullopt, "user_version", Value(7)).expect("stamp should be set");

      rtk::Result<rtk::Unit> outcome =
          apply_migrations(conn, schema(OWNED, owns_untagged_stamps), mode);
      EXPECT_EQ(outcome.is_ok(), accepted) << "owns untagged: " << owns_untagged_stamps;
      if (!accepted) {
        detail::Identity got = dbtesting::identity(conn);
        EXPECT_EQ(got.first, 0);
        EXPECT_EQ(got.second, 7) << "nothing is written";
        rtk::Error err = std::move(outcome).expect_err("refused");
        EXPECT_TRUE(err.to_string_alternate().find(
                        "is not the tracking database (it is an older rtk database or another "
                        "application's file)") != std::string::npos)
            << err.to_string_alternate();
      }
    }
  }
}

TEST(Db, TestAGatedOpenWithNothingToApplyDoesNotWriteTheTag) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  conn.pragma_update(std::nullopt, "user_version", Value(static_cast<int64_t>(Versions::First)))
      .expect("stamp should be set");

  apply_migrations(conn, schema(OWNED, true), MigrationMode::GatedByVersion)
      .expect("a current untagged file opens");
  detail::Identity got = dbtesting::identity(conn);
  EXPECT_EQ(got.first, 0);
  EXPECT_EQ(got.second, static_cast<int64_t>(Versions::First));
  EXPECT_FALSE(table_exists(conn, "owned"));

  apply_migrations(conn, schema(OWNED, true), MigrationMode::Always)
      .expect("the init run migrates");
  EXPECT_EQ(dbtesting::identity(conn).first, TEST_ID) << "a migrating write tags the file";
}

TEST(Db, TestTheTagIsReadAgainUnderTheLock) {
  // The migrator reads an untagged, unversioned file without the lock, then
  // waits for it while another process tags the file as someone else's: the tag
  // is read again under the lock, in either mode.
  for (MigrationMode mode : {MigrationMode::GatedByVersion, MigrationMode::Always}) {
    Tmp tmp;
    rtk::Path path = tmp.path().join(rtk::Path("shared.db"));
    Connection tagger = Connection::open(path).expect("open should succeed");
    dbtesting::enable_wal(tagger);
    tagger.execute_batch("BEGIN IMMEDIATE").expect("lock should succeed");

    auto migrator = dbtesting::spawn_waiter<rtk::Result<rtk::Unit>>(
        path, [mode](const Connection& conn) {
          return apply_migrations(conn, schema(OWNED, false), mode);
        });
    migrator.wait_until_blocked();
    tagger.pragma_update(std::nullopt, "application_id", Value(OTHER_ID)).expect("tag should be set");
    tagger.execute_batch("COMMIT").expect("commit should succeed");

    rtk::Error err = migrator.join().expect_err("the file was tagged while the migrator waited");
    EXPECT_TRUE(err.to_string_alternate().find("is the rtk recall database") != std::string::npos)
        << err.to_string_alternate();
    detail::Identity got = dbtesting::identity(tagger);
    EXPECT_EQ(got.first, OTHER_ID);
    EXPECT_EQ(got.second, 0);
    EXPECT_FALSE(table_exists(tagger, "owned"));
  }
}

TEST(Db, TestAPreCreateThatFailsForAnotherReasonChangesNoMode) {
  // A failure to create the file that is not "not found" is reported as it is,
  // and no mode is touched on the way.
  Tmp tmp;
  dbtesting::chmod(tmp.path(), 0755);
  rtk::Path file = tmp.path().join(rtk::Path("plain_file"));
  rtk::fs::write(file, "").expect("file should be written");
  dbtesting::chmod(file, 0644);

  for (const rtk::Path& path : {file.join(rtk::Path("sub")).join(rtk::Path("x.db")),
                                file.join(rtk::Path("x.db"))}) {
    rtk::Error err = open_and_migrate(path, schema(OWNED, false), MigrationMode::GatedByVersion)
                         .expect_err("a path under a file cannot be created");
    const std::string message = err.to_string_alternate();
    EXPECT_TRUE(message.find("Failed to pre-create private tracking DB file") != std::string::npos &&
                message.find("plain_file") != std::string::npos)
        << "error should name the file: " << message;
    EXPECT_EQ(dbtesting::mode_bits(file), 0644);
    EXPECT_EQ(dbtesting::mode_bits(tmp.path()), 0755);
  }
}

TEST(Db, TestADirectoryThatCannotBeCreatedIsNamed) {
  // A directory that cannot be created is named. Skipped for a user who can
  // write into a `0555` directory (root).
  Tmp tmp;
  rtk::Path locked = tmp.path().join(rtk::Path("locked"));
  rtk::fs::create_dir(locked).expect("directory should be created");
  dbtesting::chmod(locked, 0555);
  if (rtk::fs::write(locked.join(rtk::Path("probe")), "").is_ok()) {
    GTEST_SKIP() << "skipped: a 0555 directory is writable for this user (root)";
  }

  rtk::Error err = open_and_migrate(locked.join(rtk::Path("sub")).join(rtk::Path("x.db")),
                                    schema(OWNED, false), MigrationMode::GatedByVersion)
                       .expect_err("a directory under a locked one cannot be created");
  const std::string message = err.to_string_alternate();
  EXPECT_TRUE(message.find("Failed to create the tracking DB directory") != std::string::npos &&
              message.find("sub") != std::string::npos)
      << "error should name the directory: " << message;
  dbtesting::chmod(locked, 0755);
}

TEST(Db, TestAReadOnlyConnectionIsReplacedOnlyForAFileThatCanBeWritten) {
  bool probed = false;
  auto probe = [&probed](bool answer) {
    probed = true;
    return answer;
  };

  EXPECT_TRUE(detail::should_reopen(true, [&] { return probe(true); }));
  EXPECT_FALSE(detail::should_reopen(true, [&] { return probe(false); })) << "nothing to gain";
  probed = false;
  EXPECT_FALSE(detail::should_reopen(false, [&] { return probe(true); }));
  EXPECT_FALSE(probed) << "a writable connection never probes the file";
}

TEST(Db, TestWritableReportsWhatThisProcessCanDo) {
  Tmp tmp;
  rtk::Path file = tmp.path().join(rtk::Path("probe.db"));
  rtk::fs::write(file, "x").expect("file should be written");
  EXPECT_TRUE(detail::writable(file));
  EXPECT_FALSE(detail::writable(tmp.path().join(rtk::Path("absent.db"))));
  {
    dbtesting::chmod(file, 0444);
    rtk::fs::OpenOptions opts;
    opts.write = true;
    const bool still_writable = opts.open(file).is_ok();
    EXPECT_EQ(detail::writable(file), still_writable);
  }
  EXPECT_EQ(rtk::fs::read(file).expect("file should be readable"), "x") << "probing writes nothing";
}

TEST(Db, TestAMissingStoreIsNoneAndNothingIsCreated) {
  Tmp tmp;
  rtk::Path missing_dir = tmp.path().join(rtk::Path("absent"));
  rtk::Path path = missing_dir.join(rtk::Path("x.db"));

  std::optional<Opened> opened =
      open_existing_and_migrate(path, schema(OWNED, false), MigrationMode::GatedByVersion)
          .expect("a missing store is not an error");
  EXPECT_FALSE(opened.has_value());
  EXPECT_FALSE(missing_dir.exists()) << "no directory is created either";
}

TEST(Db, TestAStoreThatCannotBeOpenedIsAnErrorNotNone) {
  Tmp tmp;

  rtk::Error err =
      open_existing_and_migrate(tmp.path(), schema(OWNED, false), MigrationMode::GatedByVersion)
          .expect_err("a directory is not a store");
  EXPECT_TRUE(err.to_string_alternate().find("Failed to open tracking DB") != std::string::npos)
      << err.to_string_alternate();
}

TEST(Db, TestAnRtkIdOfAKindThisBuildDoesNotKnowIsANewerDatabase) {
  EXPECT_TRUE(is_rtk_id(application_id(DbKind::Next)));
  EXPECT_FALSE(is_rtk_id(0x52544B00)) << "kind 0 is no rtk database's";
  EXPECT_FALSE(is_rtk_id(FOREIGN_ID));
}

TEST(Db, TestALockedDirectoryIsGivenBackToItsOwner) {
  // A directory its owner cannot use stops the creation of a new file and the
  // first read of a WAL file, which has to create its sidecars there.
  struct Run {
    bool existing;
    bool creating;
    std::string_view journal;
  };
  for (uint32_t dir_mode : {0555u, 0500u, 0000u}) {
    for (const Run& run : {Run{false, true, "wal"}, Run{true, true, "wal"}, Run{true, false, "wal"},
                           Run{true, true, "delete"}, Run{true, false, "delete"}}) {
      // A store behind a directory that cannot be searched is not seen.
      if (dir_mode == 0 && !run.creating) continue;
      const std::string what = fmt::format("{:o}, existing {}, creating {}, journal {}", dir_mode,
                                           run.existing, run.creating, run.journal);
      Tmp tmp;
      rtk::Path dir = tmp.path().join(rtk::Path("locked"));
      rtk::fs::create_dir(dir).expect("directory should be created");
      rtk::Path path = dir.join(rtk::Path("ours.db"));
      if (run.existing) {
        Connection conn = open_ours(true, path).expect("a new file should open");
        conn.execute_batch(fmt::format("PRAGMA journal_mode = {};", run.journal))
            .expect("journal mode should be set");
      }
      dbtesting::chmod(dir, dir_mode);

      rtk::Result<Connection> opened = open_ours(run.creating, path);
      ASSERT_TRUE(opened.is_ok()) << what << ": " << opened.error().to_string_alternate();
      Connection conn = std::move(opened).value();
      conn.execute_batch("CREATE TABLE written (x INTEGER)").expect("the file should be writable");
      EXPECT_EQ(dbtesting::mode_bits(dir), 0700) << what;
    }
  }
}

TEST(Db, TestAMissingStoreLeavesALockedDirectoryAlone) {
  // A store that is not there is not an error, and is no reason to touch a
  // locked directory, including one that cannot be searched to find that out.
  for (uint32_t dir_mode : {0555u, 0600u, 0000u}) {
    Tmp tmp;
    dbtesting::chmod(tmp.path(), dir_mode);
    std::optional<Opened> opened =
        open_existing_and_migrate(tmp.path().join(rtk::Path("missing.db")),
                                  schema(OWNED, true), MigrationMode::GatedByVersion)
            .expect("a missing store is not an error");
    EXPECT_FALSE(opened.has_value()) << fmt::format("{:o}", dir_mode);
    EXPECT_EQ(dbtesting::mode_bits(tmp.path()), dir_mode) << fmt::format("{:o}", dir_mode);
    dbtesting::chmod(tmp.path(), 0755);
  }
}

TEST(Db, TestAStoreUnderAPlainFileIsNotThere) {
  Tmp tmp;
  rtk::Path file = tmp.path().join(rtk::Path("plain_file"));
  rtk::fs::write(file, "").expect("file should be written");
  std::optional<Opened> opened =
      open_existing_and_migrate(file.join(rtk::Path("store.db")), schema(OWNED, true),
                                MigrationMode::GatedByVersion)
          .expect("a store under a file is not an error");
  EXPECT_FALSE(opened.has_value());
}

TEST(Db, TestALockedFileIsGivenBackToItsOwner) {
  // A file its owner can neither read nor write does not open at all, and a
  // directory locked along with it (`chmod -R 000`) hides its mode until it is
  // repaired.
  for (auto [file_mode, dir_mode] : {std::pair{0000u, 0700u}, std::pair{0200u, 0700u},
                                     std::pair{0000u, 0000u}}) {
    const std::string what =
        fmt::format("file {:o}, directory {:o}", file_mode, dir_mode);
    Tmp tmp;
    rtk::Path dir = tmp.path().join(rtk::Path("locked"));
    rtk::fs::create_dir(dir).expect("directory should be created");
    rtk::Path path = dir.join(rtk::Path("ours.db"));
    open_ours(true, path).expect("a new file should open");
    dbtesting::chmod(path, file_mode);
    dbtesting::chmod(dir, dir_mode);

    rtk::Result<Connection> opened = open_ours(true, path);
    ASSERT_TRUE(opened.is_ok()) << what << ": " << opened.error().to_string_alternate();
    Connection conn = std::move(opened).value();
    conn.execute_batch("CREATE TABLE written (x INTEGER)").expect("the file should be writable");
    EXPECT_EQ(dbtesting::mode_bits(dir), 0700) << what;
    EXPECT_EQ(dbtesting::mode_bits(path), 0600) << what;
  }
}

TEST(Db, TestAFailurePermissionsDoNotExplainChangesNoMode) {
  // A file that can be read is refused with its locked directory as it was, and
  // a failure with a directory and a file their owner can use changes no mode.
  Tmp tmp;
  rtk::Path path = tmp.path().join(rtk::Path("foreign.db"));
  Connection foreign = Connection::open(path).expect("open should succeed");
  foreign.execute_batch(fmt::format("PRAGMA application_id = {};", FOREIGN_ID))
      .expect("foreign file should be written");
  foreign = Connection();
  dbtesting::chmod(tmp.path(), 0555);
  open_ours(true, path).expect_err("a foreign file is refused");
  EXPECT_EQ(dbtesting::mode_bits(tmp.path()), 0555);
  dbtesting::chmod(tmp.path(), 0755);

  rtk::Path garbage = tmp.path().join(rtk::Path("garbage.db"));
  rtk::fs::write(garbage, std::string(4096, 'x')).expect("file should be written");
  dbtesting::chmod(garbage, 0644);
  open_ours(true, garbage).expect_err("a file that is not a database does not open");
  EXPECT_EQ(dbtesting::mode_bits(garbage), 0644);
  EXPECT_EQ(dbtesting::mode_bits(tmp.path()), 0755);
}

namespace {

/// A read-only file in a read-only directory, as a restored backup leaves it.
void read_only_in_a_read_only_dir(const rtk::Path& dir, const rtk::Path& path) {
  dbtesting::chmod(path, 0444);
  dbtesting::chmod(dir, 0555);
}

}  // namespace

TEST(Db, TestAFileThatIsNotADatabaseKeepsItsModesAndItsDirectoryToo) {
  Tmp tmp;
  rtk::Path dir = tmp.path().join(rtk::Path("configs"));
  rtk::fs::create_dir(dir).expect("mkdir");
  rtk::Path path = dir.join(rtk::Path("settings.conf"));
  rtk::fs::write(path, std::string(4096, 'x')).expect("file should be written");
  read_only_in_a_read_only_dir(dir, path);

  for (bool creating : {true, false}) {
    open_ours(creating, path).expect_err("a file that is not a database does not open");
    EXPECT_EQ(dbtesting::mode_bits(path), 0444);
    EXPECT_EQ(dbtesting::mode_bits(dir), 0555);
  }
  dbtesting::chmod(dir, 0755);
}

TEST(Db, TestAForeignWalFileThatNeedsASidecarIsRefusedWithItsModesKept) {
  Tmp tmp;
  rtk::Path dir = tmp.path().join(rtk::Path("other"));
  rtk::fs::create_dir(dir).expect("mkdir");
  rtk::Path path = dir.join(rtk::Path("other.db"));
  {
    Connection conn = Connection::open(path).expect("open should succeed");
    dbtesting::enable_wal(conn);
    conn.execute_batch(
            fmt::format("PRAGMA application_id = {}; CREATE TABLE theirs (x INTEGER);", FOREIGN_ID))
        .expect("foreign file should be written");
  }
  read_only_in_a_read_only_dir(dir, path);

  for (bool creating : {true, false}) {
    rtk::Error err = open_ours(creating, path).expect_err("a foreign file is refused");
    EXPECT_TRUE(err.to_string_alternate().find("another application") != std::string::npos)
        << err.to_string_alternate();
    EXPECT_EQ(dbtesting::mode_bits(path), 0444);
    EXPECT_EQ(dbtesting::mode_bits(dir), 0555);
  }
  dbtesting::chmod(dir, 0755);
}

namespace {

/// What a WAL-mode file on a read-only mount does to a normal open.
rtk::Result<std::optional<detail::OpenedRaw>> cannot_open() {
  // rusqlite::ffi::Error::new(SQLITE_CANTOPEN) with no message: its Display is
  // "Error code {extended_code}: {sqlite3_errstr}".
  return rtk::Err(
      rtk::Error::from_sqlite(rtk::SqliteError{SQLITE_CANTOPEN, std::nullopt, false},
                              "Error code 14: unable to open database file"));
}

rtk::Result<std::optional<detail::OpenedRaw>> recovered(const rtk::Path& path, bool read_only) {
  return detail::recovering<std::optional<detail::OpenedRaw>>(
      path, DbKind::Tracking, false, "tracking",
      [&] { return cannot_open(); }, [read_only](const rtk::Path&) { return read_only; },
      [](detail::OpenedRaw&& raw) { return std::optional<detail::OpenedRaw>(std::move(raw)); });
}

/// A WAL-mode database with no `-wal` left, holding one row.
void clean_wal_db(const rtk::Path& path) {
  Connection conn = Connection::open(path).expect("open should succeed");
  dbtesting::enable_wal(conn);
  conn.execute_batch("CREATE TABLE kept (x INTEGER); INSERT INTO kept VALUES (7);")
      .expect("the row should be written");
}

}  // namespace

TEST(Db, TestACleanWalFileOnAReadOnlyFilesystemIsReadWithoutItsSidecars) {
  Tmp tmp;
  rtk::Path path = tmp.path().join(rtk::Path("it's a #100% file.db"));
  clean_wal_db(path);

  std::optional<detail::OpenedRaw> read =
      recovered(path, true).expect("the file should be read as it is");
  ASSERT_TRUE(read.has_value()) << "the file exists";

  detail::Identity identity = std::get<1>(*read);
  EXPECT_EQ(identity.first, 0);
  EXPECT_EQ(identity.second, 0);
  const Connection& conn = std::get<0>(*read);
  int64_t row = conn.query_row("SELECT x FROM kept", Params{},
                               [](const Row& r) { return r.get<int64_t>(0); })
                    .expect("the row should be readable");
  EXPECT_EQ(row, 7);
  EXPECT_TRUE(conn.is_readonly("main").expect("is_readonly"));
  bool any_sidecar = false;
  for (const rtk::PathBuf& sidecar : db_sidecars(path)) any_sidecar = any_sidecar || sidecar.exists();
  EXPECT_FALSE(any_sidecar) << "the read needs no sidecar";
}

TEST(Db, TestAFileElsewhereKeepsItsFailure) {
  Tmp tmp;
  rtk::Path path = tmp.path().join(rtk::Path("history.db"));
  clean_wal_db(path);
  recovered(path, false).expect_err("another process may be writing it");
  EXPECT_FALSE(detail::on_read_only_filesystem(path));
}

TEST(Db, TestALogHoldingDataKeepsTheFailureRatherThanMissIt) {
  // An immutable read would miss the `-wal` and read half a write past a hot
  // `-journal`. An empty one holds nothing.
  for (std::string_view suffix : {"-wal", "-journal"}) {
    Tmp tmp;
    rtk::Path path = tmp.path().join(rtk::Path("history.db"));
    clean_wal_db(path);
    rtk::Path log = detail::sibling(path, suffix);
    rtk::fs::write(log, "pages").expect("file should be written");
    recovered(path, true).expect_err(std::string(suffix));

    rtk::fs::write(log, "").expect("file should be written");
    recovered(path, true).expect(std::string(suffix));
  }
}

TEST(Db, TestAReadOnlyFileOfAnotherDatabaseIsRefusedOnRecovery) {
  Tmp tmp;
  rtk::Path path = tmp.path().join(rtk::Path("other.db"));
  Connection::open(path)
      .expect("open should succeed")
      .pragma_update(std::nullopt, "application_id", Value(OTHER_ID))
      .expect("tag should be writable");
  rtk::Error err = recovered(path, true).expect_err("a foreign file is refused");
  EXPECT_TRUE(err.to_string_alternate().find("not the tracking one") != std::string::npos)
      << err.to_string_alternate();
}

TEST(Db, TestAPathThatNeedsEscapingMakesAnImmutableUri) {
  std::string uri = detail::immutable_uri(rtk::Path("a b/c#d?e%f.db"));
  EXPECT_EQ(uri, "file:a%20b/c%23d%3Fe%25f.db?immutable=1");
}

TEST(Db, TestAPathThatIsNotUtf8IsReadToo) {
  // A file name that is not UTF-8, which macOS filesystems refuse.
  Tmp tmp;
  rtk::Path path = tmp.path().join(rtk::Path(std::string("history-\xff.db")));
  clean_wal_db(path);

  detail::open_immutable(path, "test").expect("the file should be read");
}

namespace {

/// A file that only `unlock` makes readable, and the refusal that follows.
void assert_refused_with_its_modes_back(const std::function<void(const rtk::Path&)>& content,
                                        uint32_t file_mode, uint32_t dir_mode) {
  Tmp tmp;
  rtk::Path dir = tmp.path().join(rtk::Path("kept"));
  rtk::fs::create_dir(dir).expect("mkdir");
  rtk::Path path = dir.join(rtk::Path("kept.db"));
  content(path);
  // The open that takes only a file that is there cannot see one in a directory
  // it cannot search.
  std::vector<bool> opens = (dir_mode & 0100) == 0 ? std::vector<bool>{true}
                                                   : std::vector<bool>{true, false};
  for (bool creating : opens) {
    dbtesting::chmod(dir, 0700);
    dbtesting::chmod(path, file_mode);
    dbtesting::chmod(dir, dir_mode);

    open_ours(creating, path).expect_err("the file should be refused");

    EXPECT_EQ(dbtesting::mode_bits(dir), dir_mode);
    dbtesting::chmod(dir, 0700);
    EXPECT_EQ(dbtesting::mode_bits(path), file_mode);
  }
}

void foreign_database(const rtk::Path& path) {
  Connection::open(path)
      .expect("open should succeed")
      .execute_batch(
          fmt::format("PRAGMA application_id = {}; CREATE TABLE theirs (x INTEGER);", FOREIGN_ID))
      .expect("foreign file should be written");
}

void not_a_database(const rtk::Path& path) {
  rtk::fs::write(path, std::string(4096, 'x')).expect("file should be written");
}

}  // namespace

TEST(Db, TestARefusedFileItsOwnerCouldNotReadGetsItsModesBack) {
  for (uint32_t file_mode : {0000u, 0200u}) {
    assert_refused_with_its_modes_back(foreign_database, file_mode, 0700);
    assert_refused_with_its_modes_back(not_a_database, file_mode, 0700);
  }
}

TEST(Db, TestARefusedFileInADirectoryItsOwnerCouldNotEnterGetsBothBack) {
  for (uint32_t dir_mode : {0000u, 0300u}) {
    assert_refused_with_its_modes_back(foreign_database, 0000, dir_mode);
    assert_refused_with_its_modes_back(not_a_database, 0000, dir_mode);
  }
}

TEST(Db, TestAPathWithTwoLeadingSlashesIsNotReadAsAHost) {
  Tmp tmp;
  rtk::Path path = tmp.path().join(rtk::Path("history.db"));
  clean_wal_db(path);
  const std::string doubled = fmt::format("/{}", path.display());

  detail::open_immutable(rtk::Path(doubled), "test").expect("the file should be read");
}

TEST(Db, TestOnlyAMissingTableIsAMissingTable) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  conn.execute_batch("CREATE TABLE present (x INTEGER)").expect("create should succeed");
  auto error = [&conn](std::string_view sql) {
    rtk::Result<size_t> executed = conn.execute(sql, Params{});
    return std::move(executed).expect_err(std::string(sql));
  };
  {
    // Rust's `missing_table(&error(..))` borrows from a temporary that lives to
    // the end of the statement; the C++ error it borrows from is named.
    rtk::Error err = error("SELECT x FROM absent");
    std::optional<std::string_view> got = missing_table(err);
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(*got, "no such table: absent");
  }
  EXPECT_FALSE(missing_table(error("SELECT y FROM present")).has_value());
  EXPECT_FALSE(missing_table(error("INSERT INTO present (y) VALUES (1)")).has_value());

  rtk::Error explained = schema(OWNED, false).explain_missing(
      error("SELECT x FROM absent"), std::optional<std::string>("disk full"));
  EXPECT_FALSE(missing_table(explained).has_value()) << "that note says why already";
}

namespace {

/// What a step finds next to the file when it starts writing.
rtk::Result<rtk::Unit> fail_on_a_loose_sidecar(const Connection& conn) {
  std::optional<std::string> path = conn.path();
  if (!path) rtk::panic("the database has a file");
  for (const rtk::PathBuf& sidecar : db_sidecars(rtk::Path(*path))) {
    if (dbtesting::mode_bits(sidecar) != 0600) return rtk::Err(rtk::Error::msg(sidecar.display()));
  }
  return rtk::Ok();
}

}  // namespace

TEST(Db, TestAStepNeverWritesToALooseSidecar) {
  Tmp tmp;
  rtk::Path path = tmp.path().join(rtk::Path("history.db"));
  // The holder stays open, so the sidecars exist, as a restored backup's do.
  Connection holder = Connection::open(path).expect("open should succeed");
  dbtesting::enable_wal(holder);
  holder.execute_batch("CREATE TABLE kept (x INTEGER)").expect("the table should be created");
  for (const rtk::PathBuf& sidecar : db_sidecars(path)) dbtesting::chmod(sidecar, 0644);
  const std::vector<std::pair<Versions, Migration>> steps = {
      {Versions::First, fail_on_a_loose_sidecar}};

  Opened opened =
      open_and_migrate(path, schema(steps, false), MigrationMode::GatedByVersion)
          .expect("the file should open");

  EXPECT_FALSE(opened.behind.has_value());
  holder = Connection();
}

TEST(Db, TestAFailedStepOnAFileThatCannotBeReadAgainIsKeptBehind) {
  // A rollback-journal file whose lock another connection holds cannot be read
  // either, once the step that wanted the lock has given up.
  Tmp tmp;
  rtk::Path path = stale_db(tmp.path());
  Connection holder = Connection::open(path).expect("open should succeed");
  Connection conn = detail::open_db(path, OpenFlags::default_(), "test").expect("open");
  conn.busy_timeout(rtk::Duration::from_nanos(0)).expect("busy timeout should be set");
  detail::Identity identity = detail::read_identity(conn, "test").expect("identity should be readable");
  holder.execute_batch("BEGIN EXCLUSIVE").expect("the lock should be taken");

  Opened opened = detail::claim(std::move(conn), identity, path, schema(TWO_STEPS, false),
                                MigrationMode::GatedByVersion, OpenFlags::default_())
                      .expect("the database is used as it is");

  ASSERT_TRUE(opened.behind.has_value());
  EXPECT_EQ(*opened.behind, "database is locked");
  holder = Connection();
}

TEST(Db, TestTheSidecarsOfASymlinkedFileAreMadePrivate) {
  // SQLite puts the sidecars next to the file a symlink resolves to.
  Tmp tmp;
  rtk::Path real = tmp.path().join(rtk::Path("ours.db.real"));
  rtk::Path link = tmp.path().join(rtk::Path("ours.db"));
  rtk::fs::symlink(real, link).expect("symlink should be created");
  Connection conn = open_ours(true, link).expect("a new file should open");
  conn.execute_batch("CREATE TABLE written (x INTEGER)").expect("the file should be writable");
  std::vector<rtk::PathBuf> sidecars = db_sidecars(real);
  for (const rtk::PathBuf& sidecar : sidecars) dbtesting::chmod(sidecar, 0644);

  open_ours(true, link).expect("the file should open again");

  for (const rtk::PathBuf& sidecar : sidecars) {
    EXPECT_EQ(dbtesting::mode_bits(sidecar), 0600) << sidecar.display();
  }
}

TEST(Db, TestARefusedFileIsLeftAsItWas) {
  // A foreign file is read and refused, not changed: it keeps its rows, its
  // journal mode, its permission bits and its directory's mode, whichever open
  // meets it. Outside WAL it keeps its bytes too: SQLite may checkpoint a WAL
  // file and use its `-shm`, which changes none of the rest.
  auto bytes = [](const rtk::Path& path) { return rtk::fs::read(path).expect("file should be readable"); };
  auto rows_and_journal = [](const rtk::Path& path) {
    Connection conn = Connection::open(path).expect("open should succeed");
    Statement stmt = conn.prepare("SELECT x FROM theirs ORDER BY x").expect("their table should be readable");
    std::vector<int64_t> rows =
        stmt.query_map(Params{}, [](const Row& row) { return row.get<int64_t>(0); })
            .expect("rows should be readable");
    std::string journal = conn.query_row("PRAGMA journal_mode", Params{},
                                         [](const Row& row) { return row.get<std::string>(0); })
                             .expect("journal mode should be readable");
    return std::pair<std::vector<int64_t>, std::string>(rows, journal);
  };

  struct Run {
    std::string_view journal;
    bool creating;
  };
  for (const Run& run : {Run{"delete", true}, Run{"delete", false}, Run{"wal", true},
                         Run{"wal", false}}) {
    const std::string what = fmt::format("{}, creating: {}", run.journal, run.creating);
    Tmp tmp;
    rtk::Path path = tmp.path().join(rtk::Path("foreign.db"));
    Connection foreign = Connection::open(path).expect("open should succeed");
    foreign
        .execute_batch(fmt::format(
            "PRAGMA journal_mode = {};\n                     PRAGMA application_id = {};\n"
            "                     CREATE TABLE theirs (x INTEGER);\n                     INSERT INTO "
            "theirs VALUES (1), (2);",
            run.journal, FOREIGN_ID))
        .expect("foreign file should be written");
    foreign = Connection();
    dbtesting::chmod(path, 0644);
    dbtesting::chmod(tmp.path(), 0755);
    auto before = rows_and_journal(path);
    EXPECT_EQ(before.first, (std::vector<int64_t>{1, 2})) << what;
    EXPECT_EQ(before.second, std::string(run.journal)) << what;
    std::string bytes_before = bytes(path);

    open_ours(run.creating, path).expect_err("a foreign file is refused");

    if (run.journal != "wal") {
      EXPECT_EQ(bytes(path), bytes_before) << what;
    }
    auto after = rows_and_journal(path);
    EXPECT_EQ(after.first, before.first) << what;
    EXPECT_EQ(after.second, before.second) << what;
    EXPECT_EQ(dbtesting::mode_bits(path), 0644) << what;
    EXPECT_EQ(dbtesting::mode_bits(tmp.path()), 0755) << what;
  }
}

TEST(Db, TestOnlyAConfirmedFilesDirectoryIsMadePrivate) {
  for (bool creating : {true, false}) {
    Tmp tmp;
    rtk::Path path = tmp.path().join(rtk::Path("ours.db"));
    open_ours(true, path).expect("a new store should open");
    dbtesting::chmod(tmp.path(), 0755);

    open_ours(creating, path).expect("our own file opens");
    const uint32_t expected = creating ? 0700 : 0755;
    EXPECT_EQ(dbtesting::mode_bits(tmp.path()), expected) << "creating: " << creating;
  }
}

TEST(Db, TestANewStoreInAnExistingDirectoryMakesItPrivate) {
  Tmp tmp;
  dbtesting::chmod(tmp.path(), 0755);

  open_ours(true, tmp.path().join(rtk::Path("new.db"))).expect("a new store should open");

  EXPECT_EQ(dbtesting::mode_bits(tmp.path()), 0700);
}

TEST(Db, TestAnOpenWaitsForALockHeldOnTheFile) {
  // Another connection holds the file's lock for a moment: the open waits for
  // it, even for the first read.
  Tmp tmp;
  rtk::Path path = tmp.path().join(rtk::Path("ours.db"));
  auto holder = std::make_shared<Connection>(Connection::open(path).expect("open should succeed"));
  holder->execute_batch(fmt::format("PRAGMA application_id = {};\n                 PRAGMA "
                                    "user_version = {};\n                 CREATE TABLE owned (x "
                                    "INTEGER);",
                                    TEST_ID, static_cast<int64_t>(Versions::First)))
      .expect("our file should be written");
  holder->execute_batch("BEGIN EXCLUSIVE").expect("lock should succeed");
  std::thread release([holder] {
    // Rust's `join().expect(..)` re-reads a panic from the thread; std::thread
    // would call `terminate` on one that escapes, so it is caught here.
    try {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      holder->execute_batch("COMMIT").expect("commit should succeed");
    } catch (...) {
    }
  });

  rtk::Result<std::optional<Opened>> opened =
      open_existing_and_migrate(path, schema(OWNED, true), MigrationMode::GatedByVersion);
  const bool ok = opened.is_ok();
  std::string message = ok ? std::string() : opened.error().to_string_alternate();
  release.join();
  ASSERT_TRUE(ok) << "the open waits for the lock instead of failing: " << message;
}

TEST(Db, TestPreCreateMakesAMissingFilePrivateAndLeavesAnExistingOneAlone) {
  Tmp tmp;

  // A missing file in a missing directory is created private, directory first.
  rtk::Path nested = tmp.path().join(rtk::Path("data")).join(rtk::Path("new.db"));
  detail::pre_create(nested, "tracking").expect("a new file is created");
  EXPECT_EQ(dbtesting::mode_bits(nested), 0600);
  ASSERT_TRUE(nested.parent().has_value());
  EXPECT_EQ(dbtesting::mode_bits(*nested.parent()), 0700);

  // A file that is there, whoever made it, is not ours to chmod.
  rtk::Path existing = tmp.path().join(rtk::Path("existing.db"));
  rtk::fs::write(existing, "").expect("file should be written");
  dbtesting::chmod(existing, 0644);
  detail::pre_create(existing, "tracking").expect("an existing file is not an error");
  EXPECT_EQ(dbtesting::mode_bits(existing), 0644);
}


TEST(Db, TestAStaleReadOnlyDatabaseIsKeptBehind) {
  Tmp tmp;
  rtk::Path path = stale_db(tmp.path());

  Opened opened = claim_read_only(path, schema(TWO_STEPS, false), MigrationMode::GatedByVersion)
                      .expect("the database is used as it is");

  ASSERT_TRUE(opened.behind.has_value());
  EXPECT_EQ(*opened.behind, "attempt to write a readonly database");
  EXPECT_EQ(dbtesting::user_version(opened.conn), static_cast<int64_t>(Versions::First));
}

TEST(Db, TestAWritableStaleDatabaseIsMigratedNotKeptBehind) {
  Tmp tmp;
  rtk::Path path = stale_db(tmp.path());
  Opened opened = open_and_migrate(path, schema(TWO_STEPS, false), MigrationMode::GatedByVersion)
                      .expect("a writable stale database migrates");
  EXPECT_FALSE(opened.behind.has_value());
  EXPECT_EQ(dbtesting::user_version(opened.conn), static_cast<int64_t>(Versions::Second));
  EXPECT_TRUE(table_exists(opened.conn, "second"));
}

TEST(Db, TestACurrentOrNewerReadOnlyDatabaseIsNotBehind) {
  Tmp tmp;
  rtk::Path path = stale_db(tmp.path());
  Connection writer = Connection::open(path).expect("open should succeed");
  apply_migrations(writer, schema(TWO_STEPS, false), MigrationMode::Always)
      .expect("seeding should succeed");
  auto behind = [](const rtk::Path& p) {
    return claim_read_only(p, schema(TWO_STEPS, false), MigrationMode::GatedByVersion)
        .expect("a read-only database opens")
        .behind;
  };
  EXPECT_FALSE(behind(path).has_value()) << "stamped at the last step";

  writer.pragma_update(std::nullopt, "user_version", Value(static_cast<int64_t>(Versions::Second) + 1))
      .expect("stamp should be writable");
  EXPECT_FALSE(behind(path).has_value()) << "stamped by a newer build";
}

TEST(Db, TestRtkInitStillFailsOnAReadOnlyDatabase) {
  Tmp tmp;
  rtk::Path path = stale_db(tmp.path());
  rtk::Error err = claim_read_only(path, schema(TWO_STEPS, false), MigrationMode::Always)
                       .expect_err("an open that must migrate reports the refusal");
  EXPECT_EQ(detail::cause(err), "attempt to write a readonly database");
}

TEST(Db, TestAReadOnlyFileIsRefusedBeforeItIsKeptBehind) {
  Tmp tmp;
  auto open = [](const rtk::Path& path, bool owns_untagged_stamps) {
    return claim_read_only(path, schema(TWO_STEPS, owns_untagged_stamps),
                           MigrationMode::GatedByVersion);
  };

  // Another database's file, tagged.
  rtk::Path tagged = tmp.path().join(rtk::Path("tagged.db"));
  Connection conn = Connection::open(tagged).expect("open should succeed");
  conn.pragma_update(std::nullopt, "application_id", Value(OTHER_ID)).expect("tag should be writable");
  conn.pragma_update(std::nullopt, "user_version", Value(1)).expect("stamp should be writable");
  rtk::Error err = open(tagged, true).expect_err("a foreign file is refused");
  EXPECT_TRUE(err.to_string_alternate().find("not the tracking one") != std::string::npos)
      << err.to_string_alternate();

  // An untagged file with a stamp only a database that tags nothing writes.
  rtk::Path untagged = tmp.path().join(rtk::Path("untagged.db"));
  Connection::open(untagged)
      .expect("open should succeed")
      .pragma_update(std::nullopt, "user_version", Value(1))
      .expect("stamp should be writable");
  rtk::Error untagged_err =
      open(untagged, false).expect_err("an untagged stamp is refused by a database that tags");
  EXPECT_TRUE(untagged_err.to_string_alternate().find("is not the tracking database") !=
              std::string::npos)
      << untagged_err.to_string_alternate();
  EXPECT_TRUE(open(untagged, true).expect("the owner of untagged stamps takes it").behind.has_value())
      << "and keeps it behind";

  // An untagged, unversioned file is anyone's.
  rtk::Path empty = tmp.path().join(rtk::Path("empty.db"));
  Connection::open(empty).expect("open should succeed");
  EXPECT_TRUE(open(empty, false).expect("an unversioned file is taken").behind.has_value());
}

namespace {

rtk::Result<rtk::Unit> write_then_fail(const Connection& conn) {
  RTK_TRY_VOID(create_second_table(conn));
  return dbtesting::failing_step(conn);
}

const std::vector<std::pair<Versions, Migration>> FAILS_SECOND = {
    {Versions::First, create_first_table}, {Versions::Second, write_then_fail}};

}  // namespace

TEST(Db, TestAFailedStepRollsBackAndTheDatabaseIsUsedAsItIs) {
  Tmp tmp;
  rtk::Path path = stale_db(tmp.path());

  Opened opened = open_and_migrate(path, schema(FAILS_SECOND, false), MigrationMode::GatedByVersion)
                      .expect("a failed step does not fail the open");

  ASSERT_TRUE(opened.behind.has_value());
  EXPECT_EQ(*opened.behind, "step failed");
  EXPECT_EQ(dbtesting::user_version(opened.conn), static_cast<int64_t>(Versions::First));
  EXPECT_FALSE(table_exists(opened.conn, "second")) << "rolled back";
  EXPECT_TRUE(table_exists(opened.conn, "first")) << "and the rest is there";
  opened = Opened{};

  // The next open tries again.
  Opened again = open_and_migrate(path, schema(TWO_STEPS, false), MigrationMode::GatedByVersion)
                     .expect("the step works now");
  EXPECT_FALSE(again.behind.has_value());
  EXPECT_EQ(dbtesting::user_version(again.conn), static_cast<int64_t>(Versions::Second));
}

TEST(Db, TestRtkInitStillFailsOnAFailedStep) {
  Tmp tmp;
  rtk::Path path = stale_db(tmp.path());
  rtk::Error err = open_and_migrate(path, schema(FAILS_SECOND, false), MigrationMode::Always)
                       .expect_err("a full replay reports it");
  EXPECT_TRUE(err.to_string_alternate().find("step failed") != std::string::npos)
      << err.to_string_alternate();
}

TEST(Db, TestAFileTaggedAfterTheFirstReadIsRefusedNotKeptBehind) {
  Tmp tmp;
  rtk::Path path = tmp.path().join(rtk::Path("history.db"));
  Connection conn = detail::open_db(path, OpenFlags::default_(), "test").expect("open");
  conn.pragma_update(std::nullopt, "application_id", Value(OTHER_ID)).expect("tag should be writable");

  // What the first read saw: an untagged, unversioned file.
  rtk::Error err =
      detail::claim(std::move(conn), detail::Identity(0, 0), path, schema(TWO_STEPS, false),
                    MigrationMode::GatedByVersion, OpenFlags::default_())
          .expect_err("the step's lock sees the tag");
  EXPECT_TRUE(err.to_string_alternate().find("not the tracking one") != std::string::npos)
      << err.to_string_alternate();
}

TEST(Db, TestTheCauseOfAFailedStepIsWhatSqliteSaid) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  rtk::Error sqlite = conn.execute("NOT SQL", Params{}).expect_err("not sql");
  const std::string said = sqlite.to_string();
  rtk::Error err = std::move(sqlite).context("Failed to backfill").context("Migration failed");
  EXPECT_EQ(detail::cause(err), said);

  rtk::Error other = rtk::Error::msg("rolled back").context("Migration failed");
  EXPECT_EQ(detail::cause(other), "rolled back");
}

TEST(Db, TestARefusalThatOnlyShowsOnWriteKeepsTheConnectionBehind) {
  // `query_only` makes SQLite refuse every write with SQLITE_READONLY on a
  // connection it does not report as read-only.
  Tmp tmp;
  rtk::Path path = stale_db(tmp.path());
  auto open = [&path](MigrationMode mode) {
    Connection conn = detail::open_db(path, OpenFlags::default_(), "test").expect("open");
    conn.pragma_update(std::nullopt, "query_only", Value(true)).expect("query_only should be settable");
    if (conn.is_readonly("main").expect("is_readonly")) rtk::panic("expected a writable connection");
    detail::Identity identity =
        detail::read_identity(conn, "test").expect("identity should be readable");
    return detail::claim(std::move(conn), identity, path, schema(TWO_STEPS, false), mode,
                         OpenFlags::default_());
  };

  Opened opened = open(MigrationMode::GatedByVersion).expect("the connection is kept");
  ASSERT_TRUE(opened.behind.has_value());
  EXPECT_EQ(*opened.behind, "attempt to write a readonly database");
  EXPECT_EQ(dbtesting::user_version(opened.conn), static_cast<int64_t>(Versions::First));

  rtk::Error err = open(MigrationMode::Always).expect_err("an open that must migrate fails");
  EXPECT_EQ(detail::cause(err), "attempt to write a readonly database");
}

TEST(Db, TestALockedDirectoryDoesNotKeepADatabaseBehind) {
  // A directory that stops the first read is not a read-only database: it is
  // given back to its owner and the steps run.
  Tmp tmp;
  rtk::Path dir = tmp.path().join(rtk::Path("locked"));
  rtk::fs::create_dir(dir).expect("mkdir");
  rtk::Path path = dir.join(rtk::Path("history.db"));
  {
    Connection conn = Connection::open(path).expect("open should succeed");
    dbtesting::enable_wal(conn);
    apply_migrations(conn, schema(OWNED, false), MigrationMode::Always)
        .expect("seeding should succeed");
  }
  dbtesting::chmod(dir, 0555);

  Opened opened = open_and_migrate(path, schema(TWO_STEPS, false), MigrationMode::GatedByVersion)
                      .expect("the directory should be given back");

  EXPECT_FALSE(opened.behind.has_value());
  EXPECT_EQ(dbtesting::mode_bits(dir), 0700);
}

TEST(Db, TestAFileThatCanBeMadeWritableIsMigratedNotKeptBehind) {
  Tmp tmp;
  rtk::Path path = stale_db(tmp.path());
  dbtesting::chmod(path, 0444);
  Opened opened = open_and_migrate(path, schema(TWO_STEPS, false), MigrationMode::GatedByVersion)
                      .expect("a restored backup is made writable and migrated");
  EXPECT_FALSE(opened.behind.has_value());
  EXPECT_EQ(dbtesting::user_version(opened.conn), static_cast<int64_t>(Versions::Second));
}

TEST(Db, TestOnlyAMissingTableOrColumnIsAMissingObject) {
  Connection conn = Connection::open_in_memory().expect("open should succeed");
  conn.execute_batch("CREATE TABLE present (x INTEGER)").expect("create should succeed");
  struct Case {
    std::string_view sql;
    std::string_view message;
  };
  for (const Case& c : {Case{"SELECT x FROM absent", "no such table: absent"},
                        Case{"SELECT y FROM present", "no such column: y"},
                        Case{"INSERT INTO present (y) VALUES (1)",
                             "table present has no column named y"}}) {
    rtk::Result<size_t> executed = conn.execute(c.sql, Params{});
    rtk::Error err = std::move(executed).expect_err(std::string(c.sql)).context("query");
    std::optional<std::string_view> got = missing_object(err);
    ASSERT_TRUE(got.has_value()) << c.sql;
    EXPECT_EQ(*got, c.message) << c.sql;
  }

  rtk::Error syntax = conn.execute("NOT SQL", Params{}).expect_err("not sql");
  EXPECT_FALSE(missing_object(syntax).has_value());
  rtk::Error other = rtk::Error::msg("no such table: not from sqlite");
  EXPECT_FALSE(missing_object(other).has_value());
}
