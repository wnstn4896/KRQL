#include "admin/log.h"

#include <gtest/gtest.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif

#include <csignal>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <regex>
#include <sstream>

#include "admin/session.h"
#include "admin/shell.h"
#include "executor/executor_test_util.h"
#include "storage/platform_test_util.h"

namespace krql {
namespace {

constexpr std::chrono::milliseconds kNever{1'000'000};
constexpr std::chrono::milliseconds kAlways{0};

class LogTest : public testing::Test {
protected:
    // 시각을 빼고, 측정한 값은 N으로 바꾼 줄들
    std::vector<std::string> lines() const {
        static const std::regex kTime(
            "\\d{4}-\\d\\d-\\d\\dT\\d\\d:\\d\\d:\\d\\d\\.\\d{3}[+-]\\d\\d:\\d\\d (.*)");
        std::ifstream file(path_);
        std::vector<std::string> result;
        for (std::string line; std::getline(file, line);) {
            std::smatch match;
            EXPECT_TRUE(std::regex_match(line, match, kTime)) << line;
            result.push_back(std::regex_replace(std::string(match[1]),
                                                std::regex("\\d+(\\.\\d)?ms"), "Nms"));
        }
        return result;
    }

    TempDirectory directory_;
    std::filesystem::path path_ = directory_.path() / "krql.log";
    std::ostringstream err_;
};

TEST_F(LogTest, TimeHasLocalOffset) {
    const char* old = std::getenv("TZ");
    const std::string saved = old != nullptr ? old : "";
    const auto format = [](const char* zone) {
        set_environment("TZ", zone);
        ::tzset();
        return format_log_time(std::chrono::system_clock::time_point(
            std::chrono::milliseconds(1'798'074'902'007)));
    };
    EXPECT_EQ(format("UTC0"), "2026-12-24T01:15:02.007+00:00");
    EXPECT_EQ(format("KST-9"), "2026-12-24T10:15:02.007+09:00");
    EXPECT_EQ(format("XXX3:30"), "2026-12-23T21:45:02.007-03:30");
    set_environment("TZ", saved);
    ::tzset();
}

TEST_F(LogTest, ShortenKeepsWholeCharacters) {
    EXPECT_EQ(shorten("가나다", 9), "가나다");
    EXPECT_EQ(shorten("가나다", 8), "가나…");
    EXPECT_EQ(shorten("가나다", 7), "가나…");
    EXPECT_EQ(shorten("가나다", 6), "가나…");
    EXPECT_EQ(shorten("abc", 2), "ab…");
}

TEST_F(LogTest, AppendsLinesWithoutControlCharacters) {
    {
        Log log(path_, err_);
        log.write(LogLevel::Info, "하나\n둘\t셋\r넷\x7F");
    }
    Log log(path_, err_);
    log.write(LogLevel::Warning, "다시");
    log.write(LogLevel::Error, "끝");
    EXPECT_EQ(lines(), (std::vector<std::string>{"정보 하나 둘 셋 넷 ", "경고 다시", "오류 끝"}));
    EXPECT_EQ(err_.str(), "");
}

TEST_F(LogTest, FailureIsReportedOnce) {
    std::filesystem::create_directory(path_);  // 폴더라서 열 수 없다.
    {
        Log log(path_, err_);
        log.write(LogLevel::Info, "하나");
        log.write(LogLevel::Info, "둘");
    }
    const std::string text = err_.str();
    EXPECT_TRUE(text.starts_with("krql: 로그를 쓰지 못했습니다")) << text;
    EXPECT_EQ(std::count(text.begin(), text.end(), '\n'), 1);

    if (std::filesystem::exists("/dev/full")) {
        std::ostringstream full_err;
        Log log("/dev/full", full_err);
        EXPECT_EQ(full_err.str(), "");
        log.write(LogLevel::Info, "하나");
        log.write(LogLevel::Info, "둘");
        const std::string full = full_err.str();
        EXPECT_EQ(std::count(full.begin(), full.end(), '\n'), 1);
    }
}

#ifndef _WIN32  // Windows에는 파일 크기 제한이 없다. 이어 쓰는 코드는 두 곳에서 같다.
// 파일 크기 제한으로 줄의 중간에서 디스크가 찬 상황을 만든다.
TEST_F(LogTest, ContinuesOnNewLineAfterPartialWrite) {
    Log log(path_, err_);
    log.write(LogLevel::Info, "하나");
    const auto size = std::filesystem::file_size(path_);
    struct rlimit saved {};
    ASSERT_EQ(::getrlimit(RLIMIT_FSIZE, &saved), 0);
    const auto old_handler = std::signal(SIGXFSZ, SIG_IGN);
    struct rlimit limited = saved;
    limited.rlim_cur = size + 10;
    ASSERT_EQ(::setrlimit(RLIMIT_FSIZE, &limited), 0);
    log.write(LogLevel::Info, "잘린 줄");
    log.write(LogLevel::Info, "못 쓴 줄");
    ASSERT_EQ(::setrlimit(RLIMIT_FSIZE, &saved), 0);
    std::signal(SIGXFSZ, old_handler);
    log.write(LogLevel::Info, "둘");
    log.write(LogLevel::Info, "셋");

    std::ifstream file(path_);
    std::vector<std::string> raw;
    for (std::string line; std::getline(file, line);) {
        raw.push_back(line);
    }
    ASSERT_EQ(raw.size(), 4U);
    EXPECT_TRUE(raw[0].ends_with(" 정보 하나"));
    EXPECT_EQ(raw[1].size(), 10U);
    EXPECT_TRUE(raw[2].ends_with(" 정보 둘"));
    EXPECT_TRUE(raw[3].ends_with(" 정보 셋"));
    const std::string text = err_.str();
    EXPECT_EQ(std::count(text.begin(), text.end(), '\n'), 1);
}
#endif

TEST_F(LogTest, RecordsEngineEvents) {
    Database db({64, 1U << 20U});
    db.run("테이블 [표]를 생성 ([번호] 정수 기본키, [글] 문자열(1000));");
    db.reopen();
    Log log(path_, err_);
    log_engine(log, db.engine());
    const auto opened = lines();
    ASSERT_EQ(opened.size(), 3U);
    EXPECT_EQ(opened[0], "정보 열기: " + std::to_string(db.pool().page_count()) +
                             "페이지, 버퍼 풀 64페이지, WAL 한도 1.0MB");
    EXPECT_TRUE(opened[1].starts_with("경고 복구: 레코드 ")) << opened[1];
    EXPECT_TRUE(std::regex_match(
        opened[2], std::regex("정보 체크포인트\\(복구\\): [1-9]\\d*페이지, WAL 0\\.0MB, Nms")))
        << opened[2];

    db.run("시작;");
    for (int i = 0; i < 400; ++i) {
        db.run("[표]에 (" + std::to_string(i) + ", '" + repeat("가", 1000) + "')을 삽입;");
    }
    const auto before = db.pool().metrics().page_writes;
    const auto dirty = db.pool().state().dirty;
    db.run("확정;");
    EXPECT_EQ(db.pool().metrics().page_writes, before + dirty);
    db.run("[표]에서 [번호] = 1인 행을 삭제;");
    db.engine().close();
    db.engine().close();  // 할 일이 없으면 기록하지 않는다.
    const auto all = lines();
    ASSERT_EQ(all.size(), 5U);
    EXPECT_TRUE(std::regex_match(
        all[3], std::regex("정보 체크포인트\\(한도 초과\\): " + std::to_string(dirty) +
                           "페이지, WAL [1-9]\\.\\dMB, Nms")))
        << all[3];
    EXPECT_TRUE(all[4].starts_with("정보 체크포인트(종료): ")) << all[4];
}

TEST_F(LogTest, RecoveryWithBrokenTailTakesTwoLines) {
    Database db;
    db.run("테이블 [표]를 생성 ([번호] 정수);");
    db.disk().content(SimDisk::kWal).push_back(1);
    db.reopen();
    Log log(path_, err_);
    log_engine(log, db.engine());
    const auto all = lines();
    ASSERT_EQ(all.size(), 4U);
    EXPECT_TRUE(all[2].starts_with("경고 복구: LSN ")) << all[2];
}

TEST_F(LogTest, SlowStatementsKeepSourceText) {
    Database db;
    Log log(path_, err_);
    Session session(db.engine(), db.executor(), &log, kAlways);
    std::ostringstream out;
    const std::string long_row = "[표]에 (1, '" + repeat("가", 900) + "')을 삽입;";
    EXPECT_EQ(run_batch(session,
                        "테이블 [표]를 생성\n\t([번호] 정수 기본키, [글] 문자열(1000)); -- 주석\n" +
                            long_row + " [표]에 (1, '')을 삽입;",
                        out, err_),
              kExitStatementError);
    std::istringstream in("시작; [표]에서\n모든 행을 조회;\n확정;\n");
    EXPECT_EQ(run_interactive(session, in, out, err_), kExitOk);

    const auto all = lines();
    ASSERT_EQ(all.size(), 6U);
    const auto expect_slow = [&all](std::size_t i, const std::string& text) {
        const std::regex format("경고 느린 문장: Nms, 페이지 요청 \\d+, 파일 읽기 \\d+: ((?:.)*)");
        std::smatch match;
        ASSERT_TRUE(std::regex_match(all[i], match, format)) << all[i].substr(0, 200);
        EXPECT_EQ(match[1], text);
    };
    expect_slow(0, "테이블 [표]를 생성  ([번호] 정수 기본키, [글] 문자열(1000));");
    expect_slow(1, shorten(long_row, 1000));
    EXPECT_TRUE(all[1].ends_with("가…"));
    expect_slow(2, "[표]에 (1, '')을 삽입;");  // 기본키 중복으로 실패한 문장도 남는다.
    expect_slow(3, "시작;");
    expect_slow(4, "[표]에서 모든 행을 조회;");
    expect_slow(5, "확정;");
}

TEST_F(LogTest, SlowStatementCountsItsOwnPages) {
    Database db({64, StorageEngine::kDefaultWalLimit});
    db.run("테이블 [표]를 생성 ([번호] 정수);");
    db.run("[표]에 (1)을 삽입;");
    db.close_and_reopen();
    Log log(path_, err_);
    Session session(db.engine(), db.executor(), &log, kAlways);
    const std::string text = "[표]에서 모든 행을 조회;";
    session.execute(parse_one(text), text);
    session.execute(parse_one(text), text);
    // 목록, 행 페이지, 다시 목록. 두 번째에는 모두 메모리에 있다.
    EXPECT_EQ(lines(), (std::vector<std::string>{
                           "경고 느린 문장: Nms, 페이지 요청 3, 파일 읽기 2: " + text,
                           "경고 느린 문장: Nms, 페이지 요청 3, 파일 읽기 0: " + text}));
}

TEST_F(LogTest, OnlyStorageErrorsAndCancelledTransactionsAreRecorded) {
    Database db;
    Log log(path_, err_);
    Session session(db.engine(), db.executor(), &log, kNever);
    std::ostringstream out;
    // K, E, S008은 사용자의 입력 문제다.
    std::string wide = "테이블 [넓음]을 생성 (";
    std::string row = "[넓음]에 (";
    for (int i = 0; i < 9; ++i) {
        wide += (i > 0 ? ", [열" : "[열") + std::to_string(i) + "] 문자열(1000)";
        row += (i > 0 ? ", '" : "'") + repeat("a", 1000) + "'";
    }
    std::istringstream in("잘못;\n[없음]에서 모든 행을 조회;\n" + wide + ");\n" + row +
                          ")을 삽입;\n시작;\n취소;\n");
    EXPECT_EQ(run_interactive(session, in, out, err_), kExitOk);
    for (const char* code : {"K004 ", "E001 ", "S008 "}) {
        EXPECT_NE(err_.str().find(code), std::string::npos) << code;
    }
    EXPECT_EQ(lines(), std::vector<std::string>{});

    EXPECT_EQ(run_batch(session, "시작;", out, err_), kExitOk);
    EXPECT_EQ(lines(),
              std::vector<std::string>{"경고 확정하지 않은 트랜잭션을 취소했습니다"});

    db.disk().fsync_error = EIO;
    EXPECT_EQ(run_batch(session, "테이블 [표]를 생성 ([번호] 정수);", out, err_), kExitFailure);
    const auto all = lines();
    ASSERT_EQ(all.size(), 2U);
    EXPECT_TRUE(all[1].starts_with("오류 S006 WAL: ")) << all[1];
}

}  // namespace
}  // namespace krql
