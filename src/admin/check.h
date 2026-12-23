#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "storage/file.h"
#include "storage/page.h"
#include "storage/storage_error.h"

namespace krql {

struct CheckReport {
    static constexpr std::size_t kMaxListed = 100;

    std::uint32_t pages = 0;
    std::size_t tables = 0;
    std::size_t indexes = 0;
    std::uint64_t rows = 0;  // 해석한 행
    double milliseconds = 0;
    std::vector<std::string> problems;  // 앞의 kMaxListed개
    std::size_t problem_count = 0;
    bool ownership_checked = false;

    bool ok() const { return problem_count == 0; }
    void add_problem(std::string problem);
};

// 오류 코드를 뺀 설명
std::string problem_text(const StorageError& error);

// 데이터 파일을 읽기만 하며 검사한다. 문제를 찾아도 나머지를 계속 검사한다.
// 파일을 읽는 것 자체가 실패하면 S006을 던진다.
//
// wal_end가 있으면 그보다 나중의 변경이 든 페이지도 문제로 본다.
// report에 이미 있는 문제 뒤에 이어서 적는다.
CheckReport check_database(File& file, std::optional<Lsn> wal_end, CheckReport report = {});

// "310페이지, 테이블 2개, 인덱스 3개, 행 1520개 (85.2ms)"
std::string summarize(const CheckReport& report);

// 사용자에게 보여 줄 여러 줄
std::string describe(const CheckReport& report);

}  // namespace krql
