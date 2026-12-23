#include <gtest/gtest.h>

#include <cstdio>
#include <regex>

#include "executor/executor_test_util.h"

namespace krql {
namespace {

struct Explained {
    std::string path;  // 방법과 범위
    int rows_read = -1;
    int rows_found = -1;
    int requests = -1;
    int hits = -1;
    int reads = -1;
};

Explained explain(Database& db, const std::string& query) {
    static const std::regex kFormat(
        "((?:.|\\n)*)\\n읽은 행: (\\d+)\\n결과 행: (\\d+)\\n페이지 요청: (\\d+) \\(버퍼 풀 (\\d+), "
        "파일 (\\d+)\\)\\n시간: \\d+\\.\\dms");
    const std::string text = db.message("실행계획 " + query);
    std::smatch match;
    if (!std::regex_match(text, match, kFormat)) {
        ADD_FAILURE() << text;
        return {};
    }
    const auto number = [&match](int i) { return std::stoi(match[i]); };
    return {match[1], number(2), number(3), number(4), number(5), number(6)};
}

// [번호]는 0~99, [묶음]은 번호를 10으로 나눈 몫, [이름]은 "이름N", [메모]는 인덱스가 없다.
void fill(Database& db) {
    db.run("테이블 [표]를 생성 ([번호] 정수 기본키, [묶음] 정수, [이름] 문자열(20), [메모] 정수);");
    for (int i = 0; i < 100; ++i) {
        const std::string n = std::to_string(i);
        db.run("[표]에 (" + n + ", " + std::to_string(i / 10) + ", '이름" + n + "', " + n +
               ")을 삽입;");
    }
    db.run("[표]의 [묶음]에 인덱스 [묶음_색인]을 생성;");
    db.run("[표]의 [이름]에 인덱스 [이름_색인]을 생성;");
}

TEST(Explain, ShowsPathRangeAndRows) {
    Database db({64, StorageEngine::kDefaultWalLimit});
    fill(db);
    const struct {
        std::string where;
        std::string path;
        int rows_read;
        int rows_found;
    } cases[] = {
        {"[번호] = 7인 행을", "방법: 기본키\n범위: [번호] = 7", 1, 1},
        {"[묶음] = 3 그리고 [메모] < 35인 행을", "방법: 인덱스 [묶음_색인]\n범위: [묶음] = 3", 10, 5},
        {"[번호] >= 20 그리고 [번호] < 50 그리고 [메모] != 30인 행을",
         "방법: 기본키\n범위: 20 <= [번호] < 50", 30, 29},
        {"[번호] > 20 그리고 [번호] <= 50인 행을", "방법: 기본키\n범위: 20 < [번호] <= 50", 30, 30},
        {"[번호] >= 90인 행을", "방법: 기본키\n범위: [번호] >= 90", 10, 10},
        {"[묶음] > 7인 행을", "방법: 인덱스 [묶음_색인]\n범위: [묶음] > 7", 20, 20},
        {"[묶음] <= 1인 행을", "방법: 인덱스 [묶음_색인]\n범위: [묶음] <= 1", 20, 20},
        {"[번호] < 3인 행을", "방법: 기본키\n범위: [번호] < 3", 3, 3},
        {"[이름] = '이름5'인 행을", "방법: 인덱스 [이름_색인]\n범위: [이름] = '이름5'", 1, 1},
        {"[이름] = 'it''s'인 행을", "방법: 인덱스 [이름_색인]\n범위: [이름] = 'it''s'", 0, 0},
        {"[번호] >= 5 그리고 [번호] < 5인 행을", "방법: 기본키\n범위: 5 <= [번호] < 5", 0, 0},
        {"[메모] = 5인 행을", "방법: 전체 읽기", 100, 1},
        {"[번호] = 1 또는 [번호] = 2인 행을", "방법: 전체 읽기", 100, 2},
        {"모든 행을", "방법: 전체 읽기", 100, 100},
    };
    for (const auto& c : cases) {
        const std::string query = "[표]에서 " + c.where + " 조회;";
        const Explained result = explain(db, query);
        EXPECT_EQ(result.path, c.path) << query;
        EXPECT_EQ(result.rows_read, c.rows_read) << query;
        EXPECT_EQ(result.rows_found, c.rows_found) << query;
        EXPECT_EQ(db.rows(query).size(), static_cast<std::size_t>(c.rows_found)) << query;
    }
}

TEST(Explain, CountsPageRequests) {
    Database db({64, StorageEngine::kDefaultWalLimit});
    fill(db);
    db.close_and_reopen();
    // 행과 인덱스 항목이 모두 한 페이지에 들어간다. 처음에는 파일에서, 다음부터는 메모리에서 읽는다.
    const Explained first = explain(db, "[표]에서 [번호] = 7인 행을 조회;");
    EXPECT_GT(first.reads, 0);
    EXPECT_EQ(first.requests, first.hits + first.reads);

    const auto before = db.pool().metrics();
    const Explained again = explain(db, "[표]에서 [번호] = 7인 행을 조회;");
    const auto after = db.pool().metrics();
    EXPECT_EQ(again.reads, 0);
    EXPECT_EQ(again.requests, first.requests);
    EXPECT_EQ(static_cast<std::uint64_t>(again.hits), after.hits - before.hits);

    const auto plain_before = db.pool().metrics();
    db.run("[표]에서 [번호] = 7인 행을 조회;");
    const auto plain_after = db.pool().metrics();
    EXPECT_EQ(static_cast<std::uint64_t>(again.requests), plain_after.hits - plain_before.hits);
}

TEST(Explain, PageRequestsMatchHandCount) {
    Database db({64, StorageEngine::kDefaultWalLimit});
    fill(db);  // 행, 목록, 인덱스가 모두 한 페이지씩이다.
    // 인덱스 열기 1, 리프 찾기 1, 찾은 항목마다 행 페이지 1
    EXPECT_EQ(explain(db, "[표]에서 [번호] = 7인 행을 조회;").requests, 3);
    EXPECT_EQ(explain(db, "[표]에서 [묶음] = 3인 행을 조회;").requests, 12);
    // 목록 1, 행 페이지 1, 더 없는지 목록 1
    EXPECT_EQ(explain(db, "[표]에서 모든 행을 조회;").requests, 3);
}

TEST(Explain, ChangesNothingAndWorksInTransaction) {
    Database db;
    fill(db);
    const auto before = db.snapshot();
    explain(db, "[표]에서 모든 행을 조회;");
    EXPECT_TRUE(db.snapshot() == before);

    db.run("시작;");
    db.run("[표]에 (100, 10, '이름100', 100)을 삽입;");
    EXPECT_EQ(explain(db, "[표]에서 [번호] = 100인 행을 조회;").rows_found, 1);
    EXPECT_TRUE(db.executor().in_transaction());
    db.run("취소;");
    EXPECT_EQ(explain(db, "[표]에서 [번호] = 100인 행을 조회;").rows_found, 0);
}

}  // namespace
}  // namespace krql
