#include <gtest/gtest.h>

#include <sstream>

#include "admin/session.h"
#include "admin/shell.h"
#include "executor/execute_error.h"
#include "executor/executor_test_util.h"

namespace krql {
namespace {

std::string insert(int key, const std::string& text) {
    return "[표]에 (" + std::to_string(key) + ", '" + text + "')을 삽입;";
}

void create_table(Database& db) {
    db.run("테이블 [표]를 생성 ([번호] 정수 기본키, [글] 문자열(1000));");
    db.run("[표]의 [번호]에 인덱스 [번호_색인]을 생성;");
}

void expect_error(Database& db, const std::string& text, ExecuteErrorCode code) {
    try {
        db.run(text);
        ADD_FAILURE() << "오류가 나야 합니다: " << text;
    } catch (const ExecuteError& error) {
        EXPECT_EQ(error.code(), code) << error.what();
    }
}

TEST(Transaction, CommitKeepsAndRollbackDiscards) {
    Database db;
    create_table(db);
    EXPECT_EQ(db.message("시작;"), "트랜잭션 시작");
    db.run(insert(1, "가"));
    EXPECT_EQ(db.message("확정;"), "트랜잭션 확정");
    const std::string committed = db.dump();
    db.run("시작;");
    db.run(insert(2, "나"));
    db.run("[표]에서 [번호] = 1인 행의 [글]을 '다'로 수정;");
    EXPECT_NE(db.dump(), committed);  // 자기 변경은 보인다.
    EXPECT_EQ(db.message("취소;"), "트랜잭션 취소");
    EXPECT_EQ(db.dump(), committed);
    db.check_consistency();
    db.reopen();
    EXPECT_EQ(db.dump(), committed);
}

TEST(Transaction, ErrorsKeepTransactionOpen) {
    Database db;
    create_table(db);
    db.run("시작;");
    db.run(insert(1, "가"));
    expect_error(db, "시작;", ExecuteErrorCode::E015);
    expect_error(db, insert(1, "나"), ExecuteErrorCode::E011);
    expect_error(db, "[없음]에서 모든 행을 조회;", ExecuteErrorCode::E001);
    EXPECT_TRUE(db.executor().in_transaction());
    db.run(insert(2, "나"));
    db.run("확정;");
    expect_error(db, "확정;", ExecuteErrorCode::E016);
    db.reopen();
    EXPECT_EQ(db.rows("[표]에서 모든 행을 조회;").size(), 2U);
}

TEST(Transaction, DefinitionsCanBeRolledBack) {
    Database db;
    create_table(db);
    db.run(insert(1, "가"));
    const std::string before = db.dump();
    const auto pages = db.pool().page_count();
    db.run("시작;");
    db.run("인덱스 [번호_색인]을 제거;");
    db.run("테이블 [표]를 제거;");
    db.run("테이블 [표]를 생성 ([다른열] 문자열(5));");
    db.run("테이블 [새표]를 생성 ([가] 정수 기본키);");
    db.run("취소;");
    EXPECT_EQ(db.dump(), before);
    EXPECT_EQ(db.pool().page_count(), pages);
    db.check_consistency();
    db.run(insert(2, "나"));  // 되돌린 정의로 계속 쓸 수 있다.
    db.check_consistency();
}

TEST(Transaction, LargerThanBufferPool) {
    Database db;
    create_table(db);
    for (const bool commit : {false, true}) {
        const std::string before = db.dump();
        const auto writes = db.pool().metrics().page_writes;
        db.run("시작;");
        for (int i = 0; i < 120; ++i) {
            db.run(insert(i, repeat("가", 1000)));
        }
        EXPECT_GT(db.pool().metrics().page_writes, writes);  // 확정 전에 내보낸 페이지가 있다.
        const std::string changed = db.dump();
        db.run(commit ? "확정;" : "취소;");
        EXPECT_EQ(db.dump(), commit ? changed : before);
        db.check_consistency();
    }
    const std::string committed = db.dump();
    db.reopen();
    EXPECT_EQ(db.dump(), committed);
    db.check_consistency();
}

TEST(Transaction, ReadsAndUnloggedRollbackWriteNothing) {
    Database db;
    create_table(db);
    const auto before = db.snapshot();
    db.run("시작;");
    db.run("[표]에서 모든 행을 조회;");
    db.run("확정;");
    db.run("시작;");
    db.run(insert(1, "가"));
    db.run("취소;");
    EXPECT_TRUE(db.snapshot() == before);
}

TEST(Transaction, CommitSyncsWalOnceAndWritesNoPages) {
    Database db({64, StorageEngine::kDefaultWalLimit});
    create_table(db);
    const auto wal = db.engine().wal().metrics();
    const auto data = db.pool().metrics();
    db.run("시작;");
    for (int i = 0; i < 50; ++i) {
        db.run(insert(i, "가"));
    }
    db.run("확정;");
    EXPECT_EQ(db.engine().wal().metrics().fsyncs, wal.fsyncs + 1);
    EXPECT_EQ(db.pool().metrics().page_writes, data.page_writes);
    EXPECT_EQ(db.pool().metrics().fsyncs, data.fsyncs);
}

TEST(Checkpoint, RunsWhenWalExceedsLimitButNotInsideTransaction) {
    constexpr std::uint64_t kLimit = 64 * 1024;
    Database db({64, kLimit});
    create_table(db);
    const auto checkpoints = [&db] { return db.engine().wal().metrics().checkpoints; };
    for (int i = 0; i < 100; ++i) {
        db.run(insert(i, repeat("가", 500)));
        ASSERT_LE(db.engine().wal().size(), kLimit);
    }
    const auto before = checkpoints();
    EXPECT_GT(before, 1U);
    db.run("시작;");
    for (int i = 100; i < 200; ++i) {
        db.run(insert(i, repeat("가", 500)));
    }
    db.run("[표]에서 모든 행을 삭제;");
    EXPECT_EQ(checkpoints(), before);
    db.run("확정;");
    EXPECT_EQ(checkpoints(), before + 1);
    EXPECT_EQ(db.engine().wal().size(), 0U);
    db.engine().close();  // WAL이 비어 있으면 아무것도 하지 않는다.
    EXPECT_EQ(checkpoints(), before + 1);
}

// ---- 버퍼 풀과 WAL ----

struct EngineOnDisk {
    explicit EngineOnDisk(std::size_t pages)
        : engine(StorageEngine::create(disk.create_data(), disk.wal_store(),
                                       {pages, StorageEngine::kDefaultWalLimit})) {}

    std::vector<WalRecord> records() {
        std::vector<WalRecord> all;
        WalReader reader = const_cast<Wal&>(engine->wal()).reader();
        while (auto record = reader.next()) {
            all.push_back(std::move(*record));
        }
        return all;
    }

    SimDisk disk;
    std::unique_ptr<StorageEngine> engine;
};

TEST(EnginePool, NewPageIsLoggedAsChangeFromZeros) {
    EngineOnDisk e(8);
    const PageId id = e.engine->pool().allocate().id();
    e.engine->commit();
    const auto records = e.records();  // 0번과 새 페이지의 페이지 전체와 변경, 확정
    ASSERT_EQ(records.size(), 5U);
    EXPECT_EQ(records[2].type, WalRecordType::PageImage);
    EXPECT_EQ(records[2].page, id);
    EXPECT_TRUE(records[2].image.empty());
    EXPECT_EQ(records[3].type, WalRecordType::Change);
    EXPECT_EQ(records[3].page, id);
}

// 고치고 있는 페이지를 미리 기록하면 그 뒤에 쓴 내용이 WAL에서 빠진다.
TEST(EnginePool, PinnedPageIsNotLoggedByEviction) {
    EngineOnDisk e(3);
    BufferPool& pool = e.engine->pool();
    std::vector<PageId> ids;
    for (int i = 0; i < 4; ++i) {
        ids.push_back(pool.allocate().id());
    }
    e.engine->commit();
    {
        PageGuard held = pool.fetch(ids[0]);
        Page& page = held.mutable_page();
        page[5000] = 1;
        pool.fetch(ids[1]).mutable_page()[5000] = 2;
        pool.fetch(ids[2]);
        pool.fetch(ids[3]);  // ids[1]을 기록하고 내보낸다.
        page[6000] = 3;
    }
    e.engine->commit();
    auto after = StorageEngine::open(e.disk.open_data(), e.disk.wal_store(), {});
    EXPECT_EQ(after->pool().fetch(ids[0]).page()[5000], 1);
    EXPECT_EQ(after->pool().fetch(ids[0]).page()[6000], 3);
    EXPECT_EQ(after->pool().fetch(ids[1]).page()[5000], 2);
}

TEST(EnginePool, RolledBackPagesAreNotWritten) {
    EngineOnDisk e(8);
    e.engine->pool().allocate();
    e.engine->commit();
    e.engine->pool().allocate();
    e.engine->pool().log_changes();  // 취소할 때 WAL에서 되돌려야 하는 상태로 만든다.
    e.engine->rollback();
    e.engine->close();
    EXPECT_EQ(e.engine->pool().page_count(), 2U);
    EXPECT_EQ(e.disk.content(SimDisk::kData).size(), 2 * kPageSize);
}

// ---- 열 때의 검사 ----

TEST(Recovery, ReportsWhatItDid) {
    Database db;
    create_table(db);
    db.engine().close();
    db.run(insert(1, "가"));
    db.run("시작;");
    db.run(insert(2, "나"));
    db.engine().pool().log_changes();  // 확정하지 않은 변경이 WAL에 남은 상태로 만든다.
    const Lsn end = db.engine().wal().end_lsn();
    const_cast<Wal&>(db.engine().wal()).make_durable(end);
    db.disk().content(SimDisk::kWal).insert(db.disk().content(SimDisk::kWal).end(), 9, 1);
    db.reopen();
    ASSERT_TRUE(db.engine().recovery());
    RecoveryReport report = *db.engine().recovery();
    // 첫 삽입: 0번(페이지 수), 새 행 페이지, 목록 페이지, 인덱스 두 개의 페이지 전체와 변경,
    // 그리고 확정 = 11개. 둘째 삽입: 0번을 뺀 네 페이지의 변경 = 4개.
    EXPECT_EQ(report.records, 15U);
    EXPECT_EQ(report.redone, 14U);
    EXPECT_EQ(report.undone, 4U);
    EXPECT_EQ(report.discarded, 9U);
    EXPECT_EQ(report.end_lsn, end);
    EXPECT_EQ(db.rows("[표]에서 모든 행을 조회;").size(), 1U);
    report.milliseconds = 35;
    EXPECT_EQ(describe(report), "복구: 레코드 15개 중 14개를 다시 실행하고 4개를 되돌렸습니다 (35ms)\n"
                                "복구: LSN " + std::to_string(end) +
                                    "에서 WAL이 끊겨 뒤의 9바이트를 버렸습니다");
    db.reopen();
    EXPECT_FALSE(db.engine().recovery());  // 복구가 끝나면 WAL이 비어 있다.
}

TEST(Recovery, WalOfOtherDatabaseIsS011) {
    for (const bool with_records : {false, true}) {
        Database a;
        Database b;
        create_table(b);
        if (!with_records) {
            b.engine().close();
        }
        a.disk().content(SimDisk::kWal) = b.disk().content(SimDisk::kWal);
        const auto data = a.disk().content(SimDisk::kData);
        expect_storage_error(StorageErrorCode::S011, [&] { a.open(); });
        EXPECT_TRUE(a.disk().content(SimDisk::kData) == data);
    }
}

TEST(Recovery, WalOfOtherDatabaseIsS011EvenIfHeaderPageIsDamaged) {
    Database a;
    Database b;
    create_table(b);
    b.run(insert(1, "가"));  // 0번 페이지도 바뀐다.
    a.disk().content(SimDisk::kWal) = b.disk().content(SimDisk::kWal);
    a.disk().content(SimDisk::kData)[100] ^= 1;
    expect_storage_error(StorageErrorCode::S011, [&] { a.open(); });
}

TEST(Recovery, SkipsChangesAlreadyInDataFile) {
    Database db;
    create_table(db);
    db.run(insert(1, "가"));
    const std::string before = db.dump();
    db.pool().flush();
    db.reopen();
    ASSERT_TRUE(db.engine().recovery());
    EXPECT_GT(db.engine().recovery()->records, 0U);
    EXPECT_EQ(db.engine().recovery()->redone, 0U);
    EXPECT_EQ(db.dump(), before);
}

TEST(Recovery, RedoneAndUndonePagesHaveLsnOfLastRecord) {
    for (const bool commit : {true, false}) {
        EngineOnDisk e(8);
        const PageId id = e.engine->pool().allocate().id();
        e.engine->commit();
        e.engine->pool().fetch(id).mutable_page()[5000] = 1;
        e.engine->pool().log_changes();
        const Lsn end = e.engine->wal().end_lsn();
        if (commit) {
            e.engine->commit();
        }
        const_cast<Wal&>(e.engine->wal()).make_durable(end);
        const auto after = StorageEngine::open(e.disk.open_data(), e.disk.wal_store(), {});
        const PageGuard guard = after->pool().fetch(id);
        EXPECT_EQ(guard.page()[5000], commit ? 1 : 0);
        if (commit) {
            EXPECT_EQ(page_lsn(guard.page()), end);
        } else {
            EXPECT_GT(page_lsn(guard.page()), end);  // 되돌림 레코드의 끝
        }
    }
}

// 확정 레코드의 fsync가 끝나기 전에 프로세스만 죽으면, 다음 프로세스는 아직 디스크에 없는
// 레코드를 읽는다. 데이터 페이지보다 먼저 남기는지는 가상 디스크가 쓸 때마다 검사한다.
TEST(Recovery, SyncsWalBeforeUsingItAfterProcessDeath) {
    Database db;
    create_table(db);
    const std::string before = db.dump();
    db.disk().power_loss_at = db.disk().operations + 2;  // 쓰기 다음의 fsync
    EXPECT_THROW(db.run(insert(1, "가")), PowerLoss);
    db.disk().power_loss_at = 0;
    db.reopen();
    EXPECT_NE(db.dump(), before);  // 읽을 수 있었으므로 확정된 것으로 복구한다.
    db.check_consistency();
}

// 체크포인트에서 바꾼 WAL의 이름이 정전 뒤 되돌아온 경우. 이미 반영된 변경을 다시 읽는다.
TEST(Recovery, WalFromBeforeCheckpointGivesSameContent) {
    Database db;
    create_table(db);
    db.run(insert(1, "가"));
    db.run("시작;");
    db.run(insert(2, "나"));
    db.run("취소;");
    db.run(insert(3, "다"));
    const std::string before = db.dump();
    const auto old_wal = db.disk().content(SimDisk::kWal);
    db.engine().checkpoint(CheckpointReason::Close);
    ASSERT_LT(db.disk().content(SimDisk::kWal).size(), old_wal.size());
    db.disk().content(SimDisk::kWal) = old_wal;
    db.reopen();
    ASSERT_TRUE(db.engine().recovery());
    EXPECT_EQ(db.dump(), before);
    db.check_consistency();
}

TEST(Recovery, OlderWalIsS012) {
    Database db;
    create_table(db);
    db.engine().close();
    const auto old_wal = db.disk().content(SimDisk::kWal);
    db.run(insert(1, "가"));
    db.engine().close();
    db.disk().content(SimDisk::kWal) = old_wal;
    expect_storage_error(StorageErrorCode::S012, [&] {
        db.open();
        db.run("[표]에서 모든 행을 조회;");
    });
}

TEST(Recovery, DamagedPageWithoutImageIsS003) {
    Database db;
    create_table(db);
    db.run(insert(1, "가"));
    // 페이지 전체 레코드를 없앤 WAL을 만든다.
    WalReader reader = const_cast<Wal&>(db.engine().wal()).reader();
    SimDisk::Bytes wal = encode_wal_header(reader.header());
    Lsn lsn = reader.header().start_lsn;
    while (auto record = reader.next()) {
        if (record->type != WalRecordType::PageImage) {
            record->lsn = lsn;
            record->prev_lsn = 0;
            const auto bytes = encode_wal_record(*record);
            wal.insert(wal.end(), bytes.begin(), bytes.end());
            lsn += bytes.size();
        }
    }
    db.disk().content(SimDisk::kWal) = wal;
    auto& data = db.disk().content(SimDisk::kData);
    data.resize(kPageSize * 2);
    data[kPageSize + 100] ^= 1;
    expect_storage_error(StorageErrorCode::S003, [&] { db.open(); });
    EXPECT_TRUE(db.disk().content(SimDisk::kWal) == wal);  // 실패하면 WAL을 비우지 않는다.
}

// ---- 셸 ----

TEST(TransactionShell, UnfinishedTransactionIsCancelledWithNotice) {
    const std::string notice = "확정하지 않은 트랜잭션을 취소했습니다\n";
    Database db;
    create_table(db);
    Session session(db.engine(), db.executor());
    std::ostringstream out;
    std::ostringstream err;
    EXPECT_EQ(run_batch(session, "시작; " + insert(1, "가"), out, err), kExitOk);
    EXPECT_EQ(err.str(), notice);
    EXPECT_EQ(db.rows("[표]에서 모든 행을 조회;").size(), 0U);

    err.str("");
    EXPECT_EQ(run_batch(session, "시작; " + insert(1, "가") + "시작;", out, err),
              kExitStatementError);
    EXPECT_EQ(err.str(), "E015 3번째 문장: 이미 트랜잭션을 시작했습니다\n" + notice);
    EXPECT_FALSE(db.executor().in_transaction());
}

TEST(TransactionShell, PromptShowsOpenTransaction) {
    Database db;
    std::istringstream in("시작;\n취소;\n");
    Session session(db.engine(), db.executor());
    std::ostringstream out;
    std::ostringstream err;
    EXPECT_EQ(run_interactive(session, in, out, err), kExitOk);
    EXPECT_EQ(out.str(), "krql> 트랜잭션 시작\nkrql*> 트랜잭션 취소\nkrql> \n");
    EXPECT_EQ(err.str(), "");
}

}  // namespace
}  // namespace krql
