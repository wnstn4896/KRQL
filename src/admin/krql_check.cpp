// krql-check: 닫혀 있는 데이터베이스를 검사한다. 파일을 고치지 않는다.
// 종료 코드: 0 문제 없음, 1 문제가 있음, 2 사용법, 입출력, 형식 오류

#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "admin/offline_check.h"
#include "storage/file.h"

int main(int argc, char** argv) {
    constexpr int kProblems = 1;
    constexpr int kFailure = 2;
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    if (arguments.size() > 1 ||
        (!arguments.empty() && (arguments[0].empty() || arguments[0].starts_with("-")))) {
        std::cerr << "사용법: krql-check [데이터 폴더]\n"
                     "데이터 폴더를 생략하면 data를 씁니다.\n";
        return kFailure;
    }
    const std::filesystem::path directory = arguments.empty() ? "data" : arguments[0];
    try {
        // 데이터 파일을 먼저 잠근 뒤에 WAL을 읽는다.
        const auto data = krql::open_data_file(directory, true);
        const auto wal = krql::open_wal_file(directory, true);
        const krql::OfflineCheck result = krql::check_offline(*data, wal.get());
        std::cout << result.text << '\n';
        if (!std::cout.flush()) {
            std::cerr << "krql-check: 결과를 출력하지 못했습니다\n";
            return kFailure;
        }
        return result.ok ? 0 : kProblems;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return kFailure;
    }
}
