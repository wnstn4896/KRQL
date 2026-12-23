#include "admin/shell.h"

#include <gtest/gtest.h>

#include <sstream>

#include "executor/executor_test_util.h"

namespace krql {
namespace {

struct Output {
    int code;
    std::string out;
    std::string err;
};

Output batch(Database& db, const std::string& input) {
    std::ostringstream out;
    std::ostringstream err;
    Session session(db.engine(), db.executor());
    const int code = run_batch(session, input, out, err);
    return {code, out.str(), err.str()};
}

Output interactive(Database& db, const std::string& input) {
    std::istringstream in(input);
    std::ostringstream out;
    std::ostringstream err;
    Session session(db.engine(), db.executor());
    const int code = run_interactive(session, in, out, err);
    return {code, out.str(), err.str()};
}

TEST(Shell, PrintsResultsLikeSpec) {
    Database db;
    const Output result = batch(db,
                                "테이블 [학생]을 생성 ([학번] 정수 기본키, [이름] 문자열(20));\n"
                                "[학생]에 (20230001, '김하늘')을 삽입;\n"
                                "[학생]에서 모든 행을 조회;\n"
                                "[학생]에서 [학번] = 1인 [이름]을 조회;\n");
    EXPECT_EQ(result.code, kExitOk);
    EXPECT_EQ(result.out,
              "테이블 [학생] 생성\n1행 삽입\n학번 | 이름\n20230001 | 김하늘\n(1행)\n이름\n(0행)\n");
    EXPECT_EQ(result.err, "");
}

TEST(Shell, BatchStopsAtFirstError) {
    Database db;
    const Output result = batch(db,
                                "테이블 [표]를 생성 ([가] 정수);\n[없음]에서 모든 행을 조회;\n"
                                "[표]에 (1)을 삽입;");
    EXPECT_EQ(result.code, kExitStatementError);
    EXPECT_EQ(result.out, "테이블 [표] 생성\n");
    EXPECT_EQ(result.err, "E001 2번째 문장: 테이블 [없음]이 없습니다\n");

    const Output syntax = batch(db, "[표]에 (1)을 삽입; [표]에 ()을 삽입;");
    EXPECT_EQ(syntax.code, kExitStatementError);
    EXPECT_EQ(syntax.out, "1행 삽입\n");
    EXPECT_TRUE(syntax.err.starts_with("K101 1:")) << syntax.err;
    EXPECT_EQ(db.rows("[표]에서 모든 행을 조회;").size(), 1U);
}

TEST(Shell, InteractiveContinuesAfterErrors) {
    Database db;
    const std::string full = "'" + repeat("가", 1000) + "'";
    const Output result = interactive(
        db, "테이블 [표]를 생성\n([가] 문자열(1000), [나] 문자열(1000), [다] 문자열(1000));\n"
            "\n"
            "[표]에 @;\n"
            "[없음]에서 모든 행을 조회;\n"
            "[표]에 (" + full + ", " + full + ", " + full + ")을 삽입;\n"
            "[표]에 ('a', 'b', 'c')을 삽입; [표]에서 모든 행을 조회;\n");
    EXPECT_EQ(result.code, kExitOk);
    EXPECT_EQ(result.out,
              "krql>   ... 테이블 [표] 생성\nkrql> krql> krql> krql> krql> "
              "1행 삽입\n가 | 나 | 다\na | b | c\n(1행)\nkrql> \n");
    std::istringstream errors(result.err);
    for (const std::string prefix : {"K001 1:", "E001 1번째", "S008 "}) {
        std::string line;
        std::getline(errors, line);
        EXPECT_TRUE(line.starts_with(prefix)) << line;
    }
}

TEST(Shell, InteractiveRunsNothingWhenInputHasSyntaxError) {
    Database db;
    db.run("테이블 [표]를 생성 ([가] 정수);");
    interactive(db, "[표]에 (1)을 삽입; [표]에 ()을 삽입;\n");
    EXPECT_EQ(db.rows("[표]에서 모든 행을 조회;").size(), 0U);
    interactive(db, "[표]에 (1)을 삽입");  // `;` 없이 끝난 입력은 실행하지 않는다.
    EXPECT_EQ(db.rows("[표]에서 모든 행을 조회;").size(), 0U);
}

TEST(Shell, InteractiveDropsRestOfInputAfterError) {
    Database db;
    db.run("테이블 [표]를 생성 ([가] 정수);");
    const Output result = interactive(
        db, "[표]에 (1)을 삽입; [없음]에서 모든 행을 조회; [표]에 (2)을 삽입;\n[표]에 (3)을 삽입;\n");
    EXPECT_TRUE(result.err.starts_with("E001 2번째 문장")) << result.err;
    EXPECT_EQ(db.rows("[표]에서 모든 행을 조회;"),
              (std::vector<Row>{{std::int64_t{1}}, {std::int64_t{3}}}));
}

TEST(Shell, StorageFailureEndsProgram) {
    for (const bool is_batch : {true, false}) {
        Database db;
        db.run("테이블 [표]를 생성 ([가] 정수);");
        db.disk().fsync_error = EIO;
        const std::string input = "[표]에 (1)을 삽입;\n[표]에서 모든 행을 조회;\n";
        const Output result = is_batch ? batch(db, input) : interactive(db, input);
        EXPECT_EQ(result.code, kExitFailure);
        EXPECT_TRUE(result.err.starts_with("S006 ")) << result.err;
        EXPECT_EQ(result.out.find("행)"), std::string::npos);
    }
}

}  // namespace
}  // namespace krql
