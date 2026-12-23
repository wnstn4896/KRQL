// krql-wal: WAL의 내용을 보여 준다. 파일을 고치지 않는다.
// 종료 코드: 0 정상, 1 중간에 끊겨 있음, 2 사용법, 입출력, 형식 오류

#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "recovery/wal_dump.h"
#include "storage/file.h"

int main(int argc, char** argv) {
    constexpr int kBroken = 1;
    constexpr int kFailure = 2;
    std::vector<std::string> arguments(argv + 1, argv + argc);
    bool show_bytes = false;
    if (!arguments.empty() && arguments.front() == "--bytes") {
        show_bytes = true;
        arguments.erase(arguments.begin());
    }
    if (arguments.size() > 1 || (!arguments.empty() && arguments[0].starts_with("-"))) {
        std::cerr << "사용법: krql-wal [--bytes] [데이터 폴더]\n"
                     "데이터 폴더를 생략하면 data를 씁니다.\n";
        return kFailure;
    }
    const std::filesystem::path directory = arguments.empty() ? "data" : arguments[0];
    try {
        const auto file = krql::open_wal_file(directory, true);
        if (!file) {
            std::cerr << "S011 " << directory.string() << ": krql.wal이 없습니다\n";
            return kFailure;
        }
        const bool complete = krql::dump_wal(*file, std::cout, show_bytes);
        if (!std::cout.flush()) {
            std::cerr << "krql-wal: 결과를 출력하지 못했습니다\n";
            return kFailure;
        }
        return complete ? 0 : kBroken;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return kFailure;
    }
}
