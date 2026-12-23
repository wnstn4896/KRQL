#pragma once

#include <filesystem>
#include <iosfwd>

namespace krql {

// 새로 만들어도 되는 폴더인지. krql.wal만 있으면 데이터 파일을 잃은 것이므로 false다.
bool has_no_database(const std::filesystem::path& directory);

// 만들지 묻고 `예`라고 답하면 true
bool ask_to_create(const std::filesystem::path& directory, std::istream& in, std::ostream& out);

// OneDrive가 동기화하는 폴더 안인지. 환경 변수 OneDrive 등으로 판단한다.
bool is_inside_onedrive(const std::filesystem::path& directory);

}  // namespace krql
