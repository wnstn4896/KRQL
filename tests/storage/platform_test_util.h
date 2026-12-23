#pragma once

// 운영체제마다 다른 시험 도구

#include <stdlib.h>

#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>

#include "storage/storage_error.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace krql {

template <typename Action>
std::optional<StorageErrorCode> storage_error_of(Action action) {
    try {
        action();
    } catch (const StorageError& error) {
        return error.code();
    }
    return std::nullopt;
}

// 다른 프로세스에서 실행했을 때 나는 저장소 오류. 없으면 nullopt
template <typename Action>
std::optional<StorageErrorCode> error_in_other_process(Action action) {
#ifdef _WIN32
    // Windows의 잠금은 핸들 단위라 같은 프로세스에서 열어도 결과가 같다.
    // 실제로 다른 프로세스인 경우는 krql_test.sh에서 확인한다.
    return storage_error_of(action);
#else
    constexpr int kNoError = 100;
    const pid_t child = ::fork();
    if (child == 0) {
        const auto code = storage_error_of(action);
        ::_exit(code ? static_cast<int>(*code) : kNoError);
    }
    int status = 0;
    if (child < 0 || ::waitpid(child, &status, 0) != child || !WIFEXITED(status)) {
        throw std::runtime_error("다른 프로세스를 실행하지 못했습니다");
    }
    const int code = WEXITSTATUS(status);
    return code == kNoError ? std::nullopt : std::optional(static_cast<StorageErrorCode>(code));
#endif
}

// 쓰지 않은 부분이 디스크를 차지하지 않게 한다. Linux에서는 처음부터 그렇다.
inline void make_sparse([[maybe_unused]] const std::filesystem::path& path) {
#ifdef _WIN32
    const HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, 0, nullptr);
    DWORD returned = 0;
    const bool ok = ::DeviceIoControl(file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned,
                                      nullptr) != 0;
    ::CloseHandle(file);
    if (!ok) {
        throw std::runtime_error("희소 파일로 바꾸지 못했습니다");
    }
#endif
}

// value가 비어 있으면 지운다.
inline void set_environment(const std::string& name, const std::string& value) {
#ifdef _WIN32
    const bool ok = ::_putenv_s(name.c_str(), value.c_str()) == 0;
#else
    const bool ok = (value.empty() ? ::unsetenv(name.c_str())
                                   : ::setenv(name.c_str(), value.c_str(), 1)) == 0;
#endif
    if (!ok) {
        throw std::runtime_error("환경 변수를 바꾸지 못했습니다");
    }
}

}  // namespace krql
