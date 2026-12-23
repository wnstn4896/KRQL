// 모든 쓰기, fsync, 이름 바꾸기 지점에서 전원을 끄고 복구한다.
// 확정됐다고 알린 변경은 모두 남고, 확정하지 않은 변경은 하나도 남지 않아야 한다.

#include <gtest/gtest.h>

#include <algorithm>
#include <random>

#include "admin/check.h"
#include "admin/offline_check.h"
#include "executor/executor_test_util.h"

namespace krql {
namespace {

constexpr StorageEngine::Options kOptions{Executor::kMinBufferPages, 96 * 1024};
constexpr Survival kSurvivals[] = {Survival::None, Survival::All, Survival::Sectors,
                                   Survival::TornLast};

// 자동 확정, 버퍼 풀보다 큰 확정과 취소, 정의의 변경, 체크포인트가 모두 들어 있다.
std::vector<std::string> script() {
    const auto insert = [](int key, std::size_t length) {
        return "[표]에 (" + std::to_string(key) + ", '" + repeat("가", length) + "')을 삽입;";
    };
    std::vector<std::string> statements{
        "테이블 [표]를 생성 ([번호] 정수 기본키, [글] 문자열(1000));",
        insert(1, 3),
        insert(2, 900),
        "시작;",
        "[표]의 [번호]에 인덱스 [색인]을 생성;",
        insert(3, 10),
        "확정;",
        "시작;",
    };
    for (int i = 10; i < 34; ++i) {
        statements.push_back(insert(i, 1000));
    }
    statements.insert(statements.end(), {"취소;", insert(4, 20), "시작;"});
    for (int i = 40; i < 64; ++i) {
        statements.push_back(insert(i, 1000));
    }
    statements.insert(statements.end(),
                      {"[표]에서 [번호] < 50인 행의 [글]을 '짧게'로 수정;", "확정;",
                       "[표]에서 [번호] >= 50인 행을 삭제;", "시작;", "테이블 [표]를 제거;",
                       "테이블 [새표]를 생성 ([가] 정수);", "취소;", "인덱스 [색인]을 제거;",
                       insert(5, 500), "테이블 [표]를 제거;",
                       "테이블 [표]를 생성 ([이름] 문자열(10) 기본키);",
                       "[표]에 ('끝')을 삽입;"});
    return statements;
}

struct Expected {
    std::vector<std::string> committed;  // i번째 문장까지 실행했을 때 확정된 내용
    int create_operations = 0;
    int operations = 0;
};

Expected run_without_loss(const std::vector<std::string>& statements) {
    Database db(std::make_unique<SimDisk>(), kOptions);
    db.create();
    Expected expected;
    expected.create_operations = db.disk().operations;
    expected.committed.push_back(db.dump());
    for (const std::string& statement : statements) {
        db.run(statement);
        expected.committed.push_back(db.executor().in_transaction() ? expected.committed.back()
                                                                    : db.dump());
    }
    // 내용을 읽으면 페이지를 내보내는 시점이 달라지므로 동작은 따로 센다.
    Database counted(std::make_unique<SimDisk>(), kOptions);
    counted.create();
    for (const std::string& statement : statements) {
        counted.run(statement);
    }
    counted.engine().close();
    expected.operations = counted.disk().operations;
    return expected;
}

// point번째 동작에서 전원을 끄고, 그때까지 성공한 문장 수를 돌려준다.
std::size_t run_until_loss(Database& db, const std::vector<std::string>& statements, int point) {
    db.create();
    db.disk().power_loss_at = point;
    std::size_t done = 0;
    try {
        for (; done < statements.size(); ++done) {
            db.run(statements[done]);
        }
        db.engine().close();
    } catch (const PowerLoss&) {
        return done;
    }
    ADD_FAILURE() << point << "번째 동작까지 가지 못했습니다";
    return done;
}

// 끊긴 문장은 확정됐을 수도, 아닐 수도 있다. 그 밖의 결과는 틀린 것이다.
void check_recovered(Database& db, const Expected& expected, std::size_t done) {
    const std::string actual = db.dump();
    const std::string& before = expected.committed[done];
    const std::string& after =
        expected.committed[std::min(done + 1, expected.committed.size() - 1)];
    ASSERT_TRUE(actual == before || actual == after) << done << "번째 문장 뒤";
    ASSERT_NO_FATAL_FAILURE(db.check_consistency());
}

// 열지 않고 검사해도 문제가 없고, 디스크의 내용이 바뀌지 않아야 한다.
void check_before_open(SimDisk& disk) {
    const auto data = disk.content(SimDisk::kData);
    const auto wal = disk.content(SimDisk::kWal);
    const OfflineCheck result = check_offline(*disk.open_data(), disk.wal_store()->open().get());
    ASSERT_TRUE(result.ok) << result.text;
    ASSERT_TRUE(disk.content(SimDisk::kData) == data && disk.content(SimDisk::kWal) == wal);
}

constexpr int kShards = 8;
class PowerLossTest : public testing::TestWithParam<int> {};
INSTANTIATE_TEST_SUITE_P(Shard, PowerLossTest, testing::Range(0, kShards));

TEST_P(PowerLossTest, EveryPointKeepsExactlyCommittedChanges) {
    const auto statements = script();
    const Expected expected = run_without_loss(statements);
    std::mt19937 random(static_cast<unsigned>(GetParam()));
    int recovered = 0;
    for (int point = expected.create_operations + 1 + GetParam(); point <= expected.operations;
         point += kShards) {
        Database db(std::make_unique<SimDisk>(), kOptions);
        const std::size_t done = run_until_loss(db, statements, point);
        for (const Survival survival : kSurvivals) {
            Database after(db.disk().after_power_loss(survival, random), kOptions);
            ASSERT_NO_FATAL_FAILURE(check_before_open(after.disk())) << point;
            ASSERT_NO_THROW(after.open()) << point;
            const CheckReport report =
                check_database(*after.disk().open_data(), after.engine().wal().end_lsn());
            ASSERT_TRUE(report.ok()) << point << "\n" << describe(report);
            ASSERT_NO_FATAL_FAILURE(check_recovered(after, expected, done)) << point;
            recovered += after.engine().recovery() ? 1 : 0;
            // 복구한 뒤에도 계속 쓸 수 있다.
            after.run("테이블 [뒤]를 생성 ([가] 정수 기본키);");
            after.run("[뒤]에 (1)을 삽입;");
            after.reopen();
            ASSERT_NO_FATAL_FAILURE(after.check_consistency());
        }
    }
    EXPECT_GT(recovered, 0);
}

TEST_P(PowerLossTest, EveryPointDuringRecovery) {
    const auto statements = script();
    const Expected expected = run_without_loss(statements);
    std::mt19937 random(static_cast<unsigned>(GetParam()) + 100);
    int interrupted = 0;
    // 첫 정전 지점은 일부만 고르고, 복구 중의 지점은 모두 시험한다.
    for (int point = expected.create_operations + 3 + GetParam() * 5;
         point <= expected.operations; point += kShards * 5) {
        Database db(std::make_unique<SimDisk>(), kOptions);
        const std::size_t done = run_until_loss(db, statements, point);
        const Survival first = kSurvivals[random() % 4];
        const unsigned seed = random();
        for (int second = 1;; ++second) {
            std::mt19937 same(seed);
            Database broken(db.disk().after_power_loss(first, same), kOptions);
            broken.disk().power_loss_at = second;
            try {
                broken.open();
                break;  // 복구가 끊기지 않고 끝났다.
            } catch (const PowerLoss&) {
                ++interrupted;
            }
            const Survival again = kSurvivals[random() % 4];
            Database after(broken.disk().after_power_loss(again, random), kOptions);
            ASSERT_NO_FATAL_FAILURE(check_before_open(after.disk())) << point << ", " << second;
            ASSERT_NO_THROW(after.open()) << point << ", " << second;
            ASSERT_NO_FATAL_FAILURE(check_recovered(after, expected, done))
                << point << ", " << second;
        }
    }
    EXPECT_GT(interrupted, 0);
}

TEST(PowerLossCreate, IncompleteDatabaseIsRejectedOrEmpty) {
    const int total = [] {
        Database db(std::make_unique<SimDisk>(), kOptions);
        db.create();
        return db.disk().operations;
    }();
    std::mt19937 random(1);
    for (int point = 1; point <= total; ++point) {
        Database db(std::make_unique<SimDisk>(), kOptions);
        db.disk().power_loss_at = point;
        EXPECT_THROW(db.create(), PowerLoss);
        for (const Survival survival : kSurvivals) {
            auto disk = db.disk().after_power_loss(survival, random);
            if (!disk->exists(SimDisk::kData)) {
                continue;
            }
            Database after(std::move(disk), kOptions);
            try {
                after.open();
                EXPECT_EQ(after.dump(), "");
            } catch (const StorageError&) {
                // 만들다 만 데이터베이스는 지우고 다시 만든다.
            }
        }
    }
}

}  // namespace
}  // namespace krql
