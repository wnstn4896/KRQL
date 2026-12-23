#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <system_error>
#include <vector>

#include "storage/platform.h"
#include "storage/storage_error.h"

namespace krql {
namespace {

static_assert(sizeof(off_t) == 8, "2GB를 넘는 파일을 쓰려면 _FILE_OFFSET_BITS=64가 필요하다");

// errno에 Windows의 오류 번호를 남길 때 더하는 값. errno의 번호와 겹치지 않는다.
constexpr int kWindowsError = 1'000'000;

// 잠금은 다른 프로그램의 읽기도 막으므로 데이터가 있을 수 없는 위치의 1바이트를 잠근다.
constexpr DWORD kLockOffsetHigh = 0x7FFFFFFF;

// 백신 등이 잠깐 잡은 파일을 기다리는 시간
constexpr int kRenameTries = 100;
constexpr DWORD kRenameWaitMs = 10;

// 오래된 SDK 헤더에 없는 FileRenameInfoEx와 그 옵션
constexpr auto kFileRenameInfoEx = static_cast<FILE_INFO_BY_HANDLE_CLASS>(22);
constexpr DWORD kReplaceIfExists = 0x1;
constexpr DWORD kPosixSemantics = 0x2;

// 이름 바꾸기와 삭제까지 허용해야 열린 WAL을 새것으로 바꿀 수 있다.
constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

int last_error() {
    return kWindowsError + static_cast<int>(::GetLastError());
}

[[noreturn]] void throw_error(const std::filesystem::path& path, const std::string& action,
                              int error) {
    throw StorageError(StorageErrorCode::S006, path.string(),
                       action + ": " + error_message(error));
}

// 핸들을 소유하고 사라질 때 닫는다. 잠금도 이때 풀린다.
class Handle {
public:
    explicit Handle(HANDLE handle) : handle_(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (valid()) {
            ::CloseHandle(handle_);  // 내용은 닫기 전에 fsync로 확인한다.
        }
    }
    bool valid() const { return handle_ != INVALID_HANDLE_VALUE; }
    HANDLE get() const { return handle_; }

private:
    HANDLE handle_;
};

OVERLAPPED at_offset(off_t offset) {
    const auto value = static_cast<std::uint64_t>(offset);
    OVERLAPPED position{};
    position.Offset = static_cast<DWORD>(value & 0xFFFFFFFFU);
    position.OffsetHigh = static_cast<DWORD>(value >> 32U);
    return position;
}

DWORD transfer_size(std::size_t size) {
    return static_cast<DWORD>(std::min<std::size_t>(size, 1U << 30U));
}

class WindowsFile final : public File {
public:
    explicit WindowsFile(HANDLE handle) : handle_(handle) {}

    ssize_t pread(void* buffer, std::size_t size, off_t offset) override {
        OVERLAPPED position = at_offset(offset);
        DWORD done = 0;
        if (::ReadFile(handle_.get(), buffer, transfer_size(size), &done, &position) == 0) {
            if (::GetLastError() == ERROR_HANDLE_EOF) {
                return 0;
            }
            return fail();
        }
        return static_cast<ssize_t>(done);
    }
    ssize_t pwrite(const void* buffer, std::size_t size, off_t offset) override {
        OVERLAPPED position = at_offset(offset);
        DWORD done = 0;
        if (::WriteFile(handle_.get(), buffer, transfer_size(size), &done, &position) == 0) {
            return fail();
        }
        return static_cast<ssize_t>(done);
    }
    int fsync() override { return ::FlushFileBuffers(handle_.get()) != 0 ? 0 : fail(); }
    int ftruncate(off_t size) override {
        FILE_END_OF_FILE_INFO info{};
        info.EndOfFile.QuadPart = size;
        return ::SetFileInformationByHandle(handle_.get(), FileEndOfFileInfo, &info,
                                            sizeof info) != 0
                   ? 0
                   : fail();
    }
    off_t size() override {
        LARGE_INTEGER size{};
        return ::GetFileSizeEx(handle_.get(), &size) != 0 ? size.QuadPart : fail();
    }

    HANDLE handle() const { return handle_.get(); }

private:
    static int fail() {
        errno = last_error();
        return -1;
    }

    Handle handle_;
};

// action은 Windows 오류 번호를 돌려준다. 잠깐 막힌 것일 수 있으면 다시 시도하고, 끝내 실패하면
// S006을 던진다.
template <typename Action>
void rename_retrying(const std::filesystem::path& from, Action action) {
    for (int tries = 1;; ++tries) {
        const DWORD error = action();
        if (error == ERROR_SUCCESS) {
            return;
        }
        const bool busy = error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED;
        if (!busy || tries == kRenameTries) {
            throw_error(from, "이름을 바꾸지 못했습니다",
                        kWindowsError + static_cast<int>(error));
        }
        ::Sleep(kRenameWaitMs);
    }
}

}  // namespace

std::unique_ptr<File> open_file(const std::filesystem::path& path, OpenMode mode, FileLock lock) {
    DWORD access = GENERIC_READ | GENERIC_WRITE;
    DWORD disposition = OPEN_EXISTING;
    switch (mode) {
        case OpenMode::ReadOnly: access = GENERIC_READ; break;
        case OpenMode::ReadWrite: break;
        case OpenMode::CreateNew: disposition = CREATE_NEW; break;
        case OpenMode::CreateOrTruncate: disposition = CREATE_ALWAYS; break;
        case OpenMode::CreateOrOpen: disposition = OPEN_ALWAYS; break;
    }
    const HANDLE handle = ::CreateFileW(path.c_str(), access, kShareAll, nullptr, disposition,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throw_error(path, disposition == OPEN_EXISTING ? "열지 못했습니다" : "만들지 못했습니다",
                    last_error());
    }
    auto file = std::make_unique<WindowsFile>(handle);
    if (lock != FileLock::None) {
        OVERLAPPED position{};
        position.OffsetHigh = kLockOffsetHigh;
        const DWORD flags = LOCKFILE_FAIL_IMMEDIATELY |
                            (lock == FileLock::Exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0);
        if (::LockFileEx(file->handle(), flags, 0, 1, 0, &position) == 0) {
            if (::GetLastError() == ERROR_LOCK_VIOLATION) {
                throw StorageError(StorageErrorCode::S009, path.string(),
                                   "다른 프로세스가 쓰고 있습니다");
            }
            throw_error(path, "잠그지 못했습니다", last_error());
        }
    }
    return file;
}

void sync_directory(const std::filesystem::path& directory) {
    // flush에는 쓰기 권한이 필요하다. 폴더에서는 FILE_APPEND_DATA가 하위 폴더를 만드는
    // 권한이라, 파일을 만들 수 없는 C:\에서도 열린다.
    const Handle handle(::CreateFileW(directory.c_str(), FILE_APPEND_DATA, kShareAll, nullptr,
                                      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!handle.valid()) {
        throw_error(directory, "열지 못했습니다", last_error());
    }
    if (::FlushFileBuffers(handle.get()) == 0) {
        throw_error(directory, "fsync에 실패했습니다", last_error());
    }
}

void rename_file(const std::filesystem::path& from, const std::filesystem::path& to) {
    // 일반 MoveFileEx는 열려 있는 파일을 바꾸지 못한다. POSIX 방식은 이전 파일을 연 핸들도
    // 닫을 때까지 이전 내용을 본다.
    const std::wstring target = std::filesystem::absolute(to).wstring();
    const std::size_t bytes = target.size() * sizeof(wchar_t);
    std::vector<std::uint8_t> buffer(sizeof(FILE_RENAME_INFO) + bytes);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
    info->Flags = kReplaceIfExists | kPosixSemantics;
    info->FileNameLength = static_cast<DWORD>(bytes);
    std::memcpy(info->FileName, target.c_str(), bytes);
    rename_retrying(from, [&]() -> DWORD {
        const Handle handle(::CreateFileW(from.c_str(), DELETE | SYNCHRONIZE, kShareAll, nullptr,
                                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (handle.valid() &&
            ::SetFileInformationByHandle(handle.get(), kFileRenameInfoEx, info,
                                         static_cast<DWORD>(buffer.size())) != 0) {
            return ERROR_SUCCESS;
        }
        return ::GetLastError();
    });
}

void rename_directory(const std::filesystem::path& from, const std::filesystem::path& to) {
    rename_retrying(from, [&]() -> DWORD {
        return ::MoveFileExW(from.c_str(), to.c_str(), 0) != 0 ? ERROR_SUCCESS : ::GetLastError();
    });
}

class AppendFile::Handle {
public:
    explicit Handle(HANDLE value) : handle(value) {}
    krql::Handle handle;
};

AppendFile::AppendFile(const std::filesystem::path& path) {
    // FILE_WRITE_DATA 없이 열면 항상 파일 끝에 쓴다.
    const HANDLE handle =
        ::CreateFileW(path.c_str(), FILE_APPEND_DATA | SYNCHRONIZE, kShareAll, nullptr,
                      OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        errno = last_error();
        return;
    }
    file_ = std::make_unique<Handle>(handle);
}

AppendFile::~AppendFile() = default;

ssize_t AppendFile::append(const void* data, std::size_t size) {
    DWORD done = 0;
    if (::WriteFile(file_->handle.get(), data, transfer_size(size), &done, nullptr) == 0) {
        errno = last_error();
        return -1;
    }
    return static_cast<ssize_t>(done);
}

std::string error_message(int error) {
    if (error < kWindowsError) {
        return std::generic_category().message(error);
    }
    const int code = error - kWindowsError;
    std::string text = std::system_category().message(code);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
        text.pop_back();
    }
    return text + " (Windows 오류 " + std::to_string(code) + ")";
}

std::tm local_time(std::time_t time) {
    std::tm result{};
    ::localtime_s(&result, &time);
    return result;
}

}  // namespace krql
