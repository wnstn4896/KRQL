#pragma once

#include <sys/types.h>

#include <cstddef>
#include <ctime>
#include <filesystem>
#include <memory>
#include <string>

#include "storage/file.h"

namespace krql {

// 운영체제마다 다른 파일 작업. platform_posix.cpp와 platform_windows.cpp 가운데 하나를 빌드한다.
// 따로 적지 않으면 실패할 때 S006을 던진다.

enum class OpenMode {
    ReadOnly,
    ReadWrite,
    CreateNew,         // 이미 있으면 실패한다.
    CreateOrTruncate,  // 이미 있으면 비운다.
    CreateOrOpen
};

enum class FileLock {
    None,
    Shared,    // 함께 읽을 수 있다.
    Exclusive  // 혼자 쓴다.
};

// 다른 프로세스가 맞지 않는 잠금을 가지고 있으면 S009를 던진다.
// 잠금은 File이 사라질 때 풀린다. POSIX에서는 프로세스 단위라는 점에 주의한다(file.h).
std::unique_ptr<File> open_file(const std::filesystem::path& path, OpenMode mode,
                                FileLock lock = FileLock::None);

// to가 이미 있으면 바꾼다. 두 파일이 열려 있어도 된다. 디스크에 남기려면 sync_directory를 부른다.
void rename_file(const std::filesystem::path& from, const std::filesystem::path& to);

// to가 이미 있으면 실패할 수 있다. 안의 파일은 모두 닫혀 있어야 한다.
void rename_directory(const std::filesystem::path& from, const std::filesystem::path& to);

// 파일 끝에 덧붙이기만 한다. 실패하면 예외 대신 -1을 돌려주고 errno에 이유를 남긴다.
class AppendFile {
public:
    explicit AppendFile(const std::filesystem::path& path);  // 실패하면 is_open()이 false다.
    AppendFile(const AppendFile&) = delete;
    AppendFile& operator=(const AppendFile&) = delete;
    ~AppendFile();

    bool is_open() const { return file_ != nullptr; }
    ssize_t append(const void* data, std::size_t size);

private:
    class Handle;
    std::unique_ptr<Handle> file_;
};

// File과 AppendFile이 errno에 남긴 값의 설명
std::string error_message(int error);

std::tm local_time(std::time_t time);

}  // namespace krql
