#include "admin/status.h"

#include <gtest/gtest.h>

#include "admin/session.h"
#include "executor/executor_test_util.h"

namespace krql {
namespace {

TEST(Status, FormatMatchesSpec) {
    StatusReport report;
    report.uptime_seconds = 3725;
    report.pool = {1024, 310, 12, 311, 4};
    report.storage = {9953, 297, 5, 298, 6, 7, 8};
    report.wal = {820, 1258291, 410, 9};
    report.wal_size = 1258291;
    report.wal_limit = 16U << 20U;
    EXPECT_EQ(describe(report),
              "연 뒤 지난 시간: 3725초\n"
              "버퍼 풀: 1024페이지 중 310페이지 사용, 12페이지 바뀜\n"
              "버퍼 풀 요청: 10250회, 적중률 97.1%\n"
              "내보낸 페이지: 5\n"
              "데이터 파일: 311페이지 (2.4MB), 빈 페이지 4개\n"
              "데이터 파일 입출력: 읽기 298, 쓰기 6, fsync 7\n"
              "체크섬 오류: 8\n"
              "WAL: 1.2MB / 한도 16.0MB\n"
              "WAL 기록: 레코드 820, 1.2MB, fsync 410\n"
              "체크포인트: 9\n"
              "트랜잭션: 없음");
    report.storage = {};
    report.in_transaction = true;
    const std::string text = describe(report);
    EXPECT_NE(text.find("버퍼 풀 요청: 0회, 적중률 -\n"), std::string::npos);
    EXPECT_TRUE(text.ends_with("트랜잭션: 진행 중"));
}

TEST(Status, ReflectsKnownActions) {
    Database db({64, StorageEngine::kDefaultWalLimit});
    db.run("테이블 [표]를 생성 ([번호] 정수 기본키);");
    db.close_and_reopen();
    Session session(db.engine(), db.executor());
    const StatusReport opened = session.status();
    EXPECT_EQ(opened.pool.capacity, 64U);
    EXPECT_EQ(opened.pool.dirty, 0U);
    EXPECT_EQ(opened.pool.pages, db.pool().page_count());
    EXPECT_EQ(opened.wal_size, 0U);
    EXPECT_EQ(opened.wal_limit, StorageEngine::kDefaultWalLimit);
    EXPECT_FALSE(opened.in_transaction);

    session.execute(parse_one("시작;"));
    session.execute(parse_one("[표]에 (1)을 삽입;"));
    EXPECT_TRUE(session.status().in_transaction);
    session.execute(parse_one("확정;"));
    const StatusReport inserted = session.status();
    // 0번(페이지 수), 새 행 페이지, 목록 페이지, 기본키 인덱스
    EXPECT_EQ(inserted.pool.dirty, 4U);
    EXPECT_EQ(inserted.pool.pages, opened.pool.pages + 1);
    EXPECT_EQ(inserted.wal.records, 9U);  // 페이지마다 전체와 변경, 그리고 확정
    EXPECT_EQ(inserted.wal.fsyncs, 1U);
    EXPECT_EQ(inserted.wal_size, inserted.wal.bytes);

    db.engine().checkpoint(CheckpointReason::Close);
    const StatusReport written = session.status();
    EXPECT_EQ(written.pool.dirty, 0U);
    EXPECT_EQ(written.storage.page_writes, 4U);
    EXPECT_EQ(written.wal.checkpoints, 1U);
    EXPECT_EQ(written.wal_size, 0U);

    session.execute(parse_one("테이블 [표]를 제거;"));
    EXPECT_EQ(session.status().pool.free_pages, 3U);  // 목록, 행, 인덱스
}

TEST(Status, DoesNotChangeWhatItMeasures) {
    Database db;
    db.run("테이블 [표]를 생성 ([번호] 정수 기본키);");
    db.run("[표]에 (1)을 삽입;");
    Session session(db.engine(), db.executor());
    const auto text = [&session] {
        const auto result = std::get<std::string>(session.execute(parse_one("상태 조회;")));
        return result.substr(result.find('\n'));  // 시간은 뺀다.
    };
    const auto disk = db.snapshot();
    const std::string first = text();
    EXPECT_EQ(text(), first);
    EXPECT_TRUE(db.snapshot() == disk);
}

TEST(Status, FreeCountFollowsRollbackAndRecovery) {
    Database db;
    db.run("테이블 [표]를 생성 ([번호] 정수 기본키);");
    db.run("테이블 [둘]을 생성 ([번호] 정수 기본키);");
    db.run("테이블 [둘]을 제거;");
    const auto free_pages = db.pool().state().free_pages;
    EXPECT_GT(free_pages, 0U);
    db.run("시작;");
    db.run("테이블 [표]를 제거;");
    EXPECT_GT(db.pool().state().free_pages, free_pages);
    db.run("취소;");
    EXPECT_EQ(db.pool().state().free_pages, free_pages);
    db.check_consistency();
    db.reopen();
    EXPECT_EQ(db.pool().state().free_pages, free_pages);
    db.check_consistency();
}

}  // namespace
}  // namespace krql
