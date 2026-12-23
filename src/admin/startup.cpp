#include "admin/startup.h"

#include <cstdlib>
#include <istream>
#include <ostream>
#include <string>
#include <system_error>

namespace krql {

bool has_no_database(const std::filesystem::path& directory) {
    for (const char* name : {"krql.db", "krql.wal"}) {
        std::error_code error;
        if (std::filesystem::exists(directory / name, error) || error) {
            return false;  // 확인하지 못했으면 열 때 이유를 알린다.
        }
    }
    return true;
}

bool ask_to_create(const std::filesystem::path& directory, std::istream& in, std::ostream& out) {
    out << directory.string() << "에 데이터베이스가 없습니다. 만들까요? (예/아니오) "
        << std::flush;
    std::string answer;
    std::getline(in, answer);
    const std::size_t begin = answer.find_first_not_of(" \t\r");
    const std::size_t end = answer.find_last_not_of(" \t\r");
    return begin != std::string::npos && answer.substr(begin, end - begin + 1) == "예";
}

bool is_inside_onedrive(const std::filesystem::path& directory) {
    std::error_code error;
    const auto start = std::filesystem::canonical(directory, error);
    if (error) {
        return false;
    }
    for (const char* name : {"OneDrive", "OneDriveConsumer", "OneDriveCommercial"}) {
        const char* root = std::getenv(name);
        if (root == nullptr || *root == '\0') {
            continue;
        }
        // 대소문자나 표기가 달라도 같은 폴더를 찾도록 글자가 아니라 파일로 비교한다.
        for (auto path = start;; path = path.parent_path()) {
            if (std::filesystem::equivalent(path, root, error)) {
                return true;
            }
            if (path == path.parent_path()) {
                break;
            }
        }
    }
    return false;
}

}  // namespace krql
