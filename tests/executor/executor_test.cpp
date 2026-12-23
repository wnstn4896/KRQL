#include "executor/executor.h"

#include <gtest/gtest.h>

#include "executor/execute_error.h"
#include "executor/executor_test_util.h"
#include "parser/spec_examples.h"

namespace krql {
namespace {

using Rows = std::vector<Row>;

std::int64_t operator""_i(unsigned long long value) {
    return static_cast<std::int64_t>(value);
}

constexpr const char* kCreateStudents =
    "테이블 [학생]을 생성 ([학번] 정수 기본키, [이름] 문자열(20), [학과] 문자열(30));";

void add_students(Database& db) {
    db.run(kCreateStudents);
    db.run("[학생]에 (1, '김하늘', '수학')을 삽입;");
    db.run("[학생]에 (2, '이바다', '통계학')을 삽입;");
    db.run("[학생]에 (3, '박구름', '수학')을 삽입;");
    db.run("[학생]의 [학과]에 인덱스 [학과_색인]을 생성;");
}

TEST(Executor, RunsEverySupportedSpecExample) {
    // 예시 문장은 이어서 실행할 수 있는 순서로 적혀 있다.
    Database db;
    int supported = 0;
    int unsupported = 0;
    for (const std::string& line : spec_lines("krql-ok")) {
        if (line == "취소;") {
            db.run("시작;");  // 예시에서는 바로 앞의 `확정`이 트랜잭션을 끝냈다.
        }
        try {
            db.run(line);
            ++supported;
        } catch (const ExecuteError& error) {
            EXPECT_EQ(error.code(), ExecuteErrorCode::E013) << line << ": " << error.what();
            ++unsupported;
        }
        db.check_consistency();
    }
    EXPECT_EQ(supported, 19);
    EXPECT_EQ(unsupported, 3);  // 상태, 점검, 백업은 admin이 처리한다.
}

TEST(Executor, SelectsRowsAndColumns) {
    Database db;
    add_students(db);
    EXPECT_EQ(db.rows("[학생]에서 모든 행을 조회;"),
              (Rows{{1_i, "김하늘", "수학"}, {2_i, "이바다", "통계학"}, {3_i, "박구름", "수학"}}));
    EXPECT_EQ(db.rows("[학생]에서 [학과] = '수학'인 [이름], [학번], [이름]을 조회;"),
              (Rows{{"김하늘", 1_i, "김하늘"}, {"박구름", 3_i, "박구름"}}));
    EXPECT_EQ(db.rows("[학생]에서 [학번] = 2 그리고 [학과] = '수학'인 행을 조회;"), Rows{});
    EXPECT_EQ(db.rows("[학생]에서 [학번] = 2 또는 [이름] < '나'인 [학번]을 조회;"),
              (Rows{{1_i}, {2_i}}));
    const auto result = std::get<QueryResult>(db.run("[학생]에서 [이름], [학번]을 조회;"));
    EXPECT_EQ(result.columns, (std::vector<std::string>{"이름", "학번"}));
}

TEST(Executor, ReportsNumberOfChangedRows) {
    Database db;
    EXPECT_EQ(db.message(kCreateStudents), "테이블 [학생] 생성");
    EXPECT_EQ(db.message("[학생]에 (1, 'a', 'x')을 삽입;"), "1행 삽입");
    EXPECT_EQ(db.message("[학생]에 (2, 'b', 'x')을 삽입;"), "1행 삽입");
    EXPECT_EQ(db.message("[학생]의 [학과]에 인덱스 [색인]을 생성;"), "인덱스 [색인] 생성");
    EXPECT_EQ(db.message("[학생]에서 모든 행의 [학과]를 'y'로 수정;"), "2행 수정");
    EXPECT_EQ(db.message("[학생]에서 [학과] = 'x'인 행의 [학과]를 'z'로 수정;"), "0행 수정");
    EXPECT_EQ(db.message("[학생]에서 [학번] = 1인 행을 삭제;"), "1행 삭제");
    EXPECT_EQ(db.message("[학생]에서 [학번] = 1인 행을 삭제;"), "0행 삭제");
    EXPECT_EQ(db.message("인덱스 [색인]을 제거;"), "인덱스 [색인] 제거");
    EXPECT_EQ(db.message("테이블 [학생]을 제거;"), "테이블 [학생] 제거");
}

TEST(Executor, KeepsDataAfterReopen) {
    Database db;
    add_students(db);
    db.run("[학생]에서 [학번] = 1인 행의 [학과]를 '물리학'으로 수정;");
    db.run("[학생]에서 [학번] = 3인 행을 삭제;");
    db.reopen();
    db.check_consistency();
    EXPECT_EQ(db.rows("[학생]에서 모든 행을 조회;"),
              (Rows{{1_i, "김하늘", "물리학"}, {2_i, "이바다", "통계학"}}));
    EXPECT_EQ(db.rows("[학생]에서 [학과] = '물리학'인 [학번]을 조회;"), (Rows{{1_i}}));
}

// ---- 오류 ----

struct ErrorCase {
    ExecuteErrorCode code;
    std::string statement;
    std::string message;  // 비어 있으면 확인하지 않는다.
};

TEST(ExecutorError, EachCodeLeavesEverythingUnchanged) {
    using enum ExecuteErrorCode;
    const std::vector<ErrorCase> cases{
        {E001, "[학샘]에서 모든 행을 조회;", "테이블 [학샘]이 없습니다"},
        {E001, "[학교]에 (1)을 삽입;", "테이블 [학교]가 없습니다"},
        {E001, "[abc]에서 모든 행을 삭제;", "테이블 [abc]이(가) 없습니다"},
        {E001, "[없음]에서 모든 행의 [가]를 1로 수정;", ""},
        {E001, "[없음]의 [가]에 인덱스 [나]를 생성;", ""},
        {E001, "테이블 [없음]을 제거;", ""},
        {E002, "[학생]에서 [나이]를 조회;", "테이블 [학생]에 열 [나이]가 없습니다"},
        {E002, "[학생]에서 [나이] = 1인 행을 조회;", ""},
        {E002, "[학생]에서 [나이] = 1인 행을 삭제;", ""},
        {E002, "[학생]에서 모든 행의 [나이]를 1로 수정;", ""},
        {E002, "[빈표]에서 [없음] = 1인 행을 조회;", ""},  // 행이 없어도 검사한다.
        {E002, "[학생]의 [나이]에 인덱스 [나]를 생성;", ""},
        {E003, "인덱스 [없는_색인]을 제거;", "인덱스 [없는_색인]이 없습니다"},
        {E004, "테이블 [학생]을 생성 ([가] 정수);", "테이블 [학생]이 이미 있습니다"},
        {E005, "[학생]의 [이름]에 인덱스 [학과_색인]을 생성;", "인덱스 [학과_색인]이 이미 있습니다"},
        {E006, "테이블 [새표]를 생성 ([가] 정수, [가] 문자열(5));", ""},
        {E006, "[학생]에서 모든 행의 [이름]을 'a'로, [이름]을 'b'로 수정;", ""},
        {E007, "테이블 [새표]를 생성 ([가] 정수 기본키, [나] 정수 기본키);", ""},
        {E008, "[학생]에 (4, 'a')을 삽입;", "테이블 [학생]의 열은 3개인데 값은 2개입니다"},
        {E008, "[학생]에 (4, 'a', 'b', 'c')을 삽입;", ""},
        {E009, "[학생]에 ('4', 'a', 'b')을 삽입;",
         "열 [학번]의 자료형은 정수인데 문자열을 썼습니다"},
        {E009, "[학생]에 (4, 5, 'b')을 삽입;", "열 [이름]의 자료형은 문자열인데 정수를 썼습니다"},
        {E009, "[학생]에서 모든 행의 [이름]을 1로 수정;", ""},
        {E009, "[학생]에서 [학번] = '1'인 행을 조회;", ""},
        {E009, "[학생]에서 [학번] = 1 또는 [이름] = 1인 행을 조회;", ""},
        {E010, "[학생]에 (4, '" + repeat("가", 21) + "', 'b')을 삽입;",
         "열 [이름]의 최대 길이는 20자인데 21자를 썼습니다"},
        {E010, "[학생]에서 모든 행의 [이름]을 '" + repeat("a", 21) + "'로 수정;", ""},
        {E011, "[학생]에 (1, 'a', 'b')을 삽입;", "기본키 [학번]에 1 값이 이미 있습니다"},
        {E011, "[학생]에서 [학번] = 1인 행의 [학번]을 2로 수정;", ""},
        {E011, "[학생]에서 [학과] = '수학'인 행의 [학번]을 9로 수정;", ""},
        {E012, "테이블 [새표]를 생성 ([가] 문자열(501) 기본키);", ""},
        {E012, "[빈표]의 [본문]에 인덱스 [새색인]을 생성;", ""},
        {E001, "실행계획 [없음]에서 모든 행을 조회;", ""},
        {E002, "실행계획 [학생]에서 [없음] = 1인 행을 조회;", ""},
        {E013, "상태 조회;", "아직 지원하지 않는 문장입니다"},
        {E013, "점검;", ""},
        {E013, "'b1'로 백업;", ""},
        {E014, create_wide_table("큰표", 85), ""},
        {E016, "확정;", "시작한 트랜잭션이 없습니다"},
        {E016, "취소;", ""},
    };

    Database db;
    add_students(db);
    db.run("테이블 [빈표]를 생성 ([본문] 문자열(501));");
    const auto content = db.snapshot();
    for (const ErrorCase& c : cases) {
        try {
            db.run(c.statement);
            ADD_FAILURE() << "오류가 나야 합니다: " << c.statement;
        } catch (const ExecuteError& error) {
            EXPECT_EQ(error.code(), c.code) << c.statement << ": " << error.what();
            if (!c.message.empty()) {
                EXPECT_EQ(error.what(), c.message);
            }
        }
        // 메모리에서도 바뀐 것이 없으면 확정해도 디스크가 그대로다.
        ASSERT_TRUE(db.snapshot() == content) << c.statement;
    }
    db.check_consistency();
}

TEST(ExecutorError, FormatIncludesCodeAndStatementNumber) {
    EXPECT_EQ(format_error(ExecuteError(ExecuteErrorCode::E001, "설명"), 2),
              "E001 2번째 문장: 설명");
    EXPECT_EQ(format_error(ExecuteError(ExecuteErrorCode::E014, "설명"), 11),
              "E014 11번째 문장: 설명");
}

TEST(ExecutorError, TooLongRowIsS008AndChangesNothing) {
    Database db;
    db.run("테이블 [글]을 생성 ([번호] 정수 기본키, [가] 문자열(1000), [나] 문자열(1000), "
           "[다] 문자열(1000));");
    const std::string full = "'" + repeat("가", 1000) + "'";
    db.run("[글]에 (1, 'a', 'b', 'c')을 삽입;");
    db.run("[글]에 (2, " + full + ", " + full + ", 'c')을 삽입;");
    const auto content = db.snapshot();
    for (const std::string& statement :
         {"[글]에 (3, " + full + ", " + full + ", " + full + ")을 삽입;",
          // 1번 행은 들어가지만 2번 행이 너무 길어진다. 1번도 바뀌면 안 된다.
          "[글]에서 모든 행의 [다]를 " + full + "로 수정;"}) {
        expect_storage_error(StorageErrorCode::S008, [&] { db.run(statement); });
        EXPECT_TRUE(db.snapshot() == content);
    }
}

TEST(ExecutorError, WriteFailureIsPassedOn) {
    Database db;
    add_students(db);
    db.disk().write_error = EIO;
    expect_storage_error(StorageErrorCode::S006,
                         [&] { db.run("[학생]에 (4, 'a', 'b')을 삽입;"); });
}

TEST(ExecutorError, IndexPointingToMissingRowIsS010) {
    Database db;
    add_students(db);
    const TableInfo* table = db.executor().catalog().find_table("학생");
    auto cursor = Table(db.pool(), table->directory).scan();
    const RowId first = cursor.next()->id;
    Table(db.pool(), table->directory).erase(first);
    expect_storage_error(StorageErrorCode::S010,
                         [&] { db.run("[학생]에서 [학번] = 1인 행을 조회;"); });
}

// ---- 제약과 경계 ----

TEST(Executor, LimitsAreInclusive) {
    Database db;
    db.run("테이블 [표]를 생성 ([키] 문자열(500) 기본키, [값] 문자열(3));");
    const std::string key = repeat("😀", 500);  // 글자당 4바이트로 가장 긴 키
    db.run("[표]에 ('" + key + "', '가나다')을 삽입;");
    db.run("[표]에 ('', '')을 삽입;");
    db.check_consistency();
    EXPECT_EQ(db.rows("[표]에서 [키] = '" + key + "'인 [값]을 조회;"), (Rows{{"가나다"}}));
    EXPECT_EQ(db.rows("[표]에서 [키] = ''인 [값]을 조회;"), (Rows{{""}}));
    // 조건의 값은 열보다 길어도 된다.
    EXPECT_EQ(db.rows("[표]에서 [키] < '" + repeat("😀", 600) + "'인 [키]를 조회;").size(), 2U);

    const std::string widest = repeat("표", 30);
    db.run(create_wide_table(widest, 84));
    db.reopen();
    EXPECT_EQ(db.executor().catalog().find_table(widest)->columns.size(), 84U);
}

TEST(Executor, PrimaryKeyCanBeUpdatedOneRowAtATime) {
    Database db;
    add_students(db);
    EXPECT_EQ(db.message("[학생]에서 [학번] = 1인 행의 [학번]을 1로 수정;"), "1행 수정");
    EXPECT_EQ(db.message("[학생]에서 [학번] = 1인 행의 [학번]을 9로 수정;"), "1행 수정");
    EXPECT_EQ(db.message("[학생]에서 [학번] = 5인 행의 [학번]을 2로 수정;"), "0행 수정");
    EXPECT_EQ(db.rows("[학생]에서 [학번] = 9인 [이름]을 조회;"), (Rows{{"김하늘"}}));
    EXPECT_EQ(db.message("[학생]에 (1, 'a', 'b')을 삽입;"), "1행 삽입");
    db.check_consistency();
}

TEST(Executor, TableWithoutPrimaryKeyAllowsDuplicates) {
    Database db;
    db.run("테이블 [기록]을 생성 ([값] 정수);");
    db.run("[기록]에 (7)을 삽입;");
    db.run("[기록]에 (7)을 삽입;");
    EXPECT_EQ(db.rows("[기록]에서 [값] = 7인 행을 조회;").size(), 2U);
}

TEST(Executor, SeveralIndexesOnSameColumn) {
    Database db;
    add_students(db);
    db.run("[학생]의 [학과]에 인덱스 [학과_색인2]를 생성;");
    db.run("[학생]에서 [학번] = 1인 행의 [학과]를 '통계학'으로 수정;");
    db.check_consistency();
    db.run("인덱스 [학과_색인]을 제거;");
    EXPECT_EQ(db.rows("[학생]에서 [학과] = '통계학'인 [학번]을 조회;"), (Rows{{1_i}, {2_i}}));
}

TEST(Executor, GrowingRowsMoveOnceAndStayIndexed) {
    Database db;
    db.run("테이블 [글]을 생성 ([번호] 정수 기본키, [분류] 문자열(10), [본문] 문자열(1000));");
    db.run("[글]의 [분류]에 인덱스 [분류_색인]을 생성;");
    for (int i = 0; i < 300; ++i) {
        db.run("[글]에 (" + std::to_string(i) + ", '가', 'x')을 삽입;");
    }
    // 고치는 열이 조건에도 쓰여, 옮긴 행을 다시 읽으면 개수가 달라진다.
    EXPECT_EQ(db.message("[글]에서 [분류] >= '가'인 행의 [분류]를 '나'로, [본문]을 '" +
                         repeat("나", 1000) + "'로 수정;"),
              "300행 수정");
    db.check_consistency();
    EXPECT_EQ(db.rows("[글]에서 [분류] = '나'인 [번호]를 조회;").size(), 300U);
    EXPECT_EQ(db.rows("[글]에서 [분류] = '가'인 [번호]를 조회;").size(), 0U);
    EXPECT_EQ(db.rows("[글]에서 [번호] = 299인 [본문]을 조회;"), (Rows{{repeat("나", 1000)}}));

    EXPECT_EQ(db.message("[글]에서 [번호] < 150인 행을 삭제;"), "150행 삭제");
    db.check_consistency();
}

TEST(Executor, DroppedPagesAreReused) {
    Database db;
    const auto fill = [&db] {
        add_students(db);
        for (int i = 10; i < 700; ++i) {
            db.run("[학생]에 (" + std::to_string(i) + ", '이름', '학과')을 삽입;");
        }
    };
    fill();
    const auto pages = db.pool().page_count();
    db.run("테이블 [학생]을 제거;");
    db.check_consistency();
    EXPECT_EQ(db.executor().catalog().find_index("학과_색인"), nullptr);
    fill();
    EXPECT_EQ(db.pool().page_count(), pages);
}

}  // namespace
}  // namespace krql
