#include "storage/file.h"

#include <cerrno>
#include <string>
#include <system_error>

#include "storage/platform.h"
#include "storage/storage_error.h"

namespace krql {
namespace {

constexpr const char* kDataFileName = "krql.db";
constexpr const char* kWalFileName = "krql.wal";
constexpr const char* kNewWalFileName = "krql.wal.new";

[[noreturn]] void throw_failed(const std::string& target, const std::string& action,
                               const std::string& reason) {
    throw StorageError(StorageErrorCode::S006, target, action + ": " + reason);
}

[[noreturn]] void throw_errno(const std::string& target, const std::string& action, int error) {
    throw_failed(target, action, error_message(error));
}

}  // namespace

std::unique_ptr<File> open_data_file(const std::filesystem::path& directory, bool read_only) {
    return open_file(directory / kDataFileName,
                     read_only ? OpenMode::ReadOnly : OpenMode::ReadWrite,
                     read_only ? FileLock::Shared : FileLock::Exclusive);
}

std::unique_ptr<File> create_data_file(const std::filesystem::path& directory) {
    std::error_code error;
    if (std::filesystem::create_directory(directory, error)) {
        const auto parent = std::filesystem::absolute(directory).lexically_normal();
        sync_directory((parent.has_filename() ? parent : parent.parent_path()).parent_path());
    } else if (error) {
        throw_failed(directory.string(), "폴더를 만들지 못했습니다", error.message());
    }
    return open_file(directory / kDataFileName, OpenMode::CreateNew, FileLock::Exclusive);
}

std::unique_ptr<File> open_wal_file(const std::filesystem::path& directory, bool read_only) {
    const auto path = directory / kWalFileName;
    std::error_code error;
    if (!std::filesystem::exists(path, error) && !error) {
        return nullptr;
    }
    return open_file(path, read_only ? OpenMode::ReadOnly : OpenMode::ReadWrite);
}

std::unique_ptr<File> create_new_wal_file(const std::filesystem::path& directory) {
    return open_file(directory / kNewWalFileName, OpenMode::CreateOrTruncate);
}

void publish_new_wal_file(const std::filesystem::path& directory) {
    rename_file(directory / kNewWalFileName, directory / kWalFileName);
    sync_directory(directory);
}

void remove_new_wal_file(const std::filesystem::path& directory) {
    std::error_code error;
    std::filesystem::remove(directory / kNewWalFileName, error);
    if (error) {
        throw_failed((directory / kNewWalFileName).string(), "지우지 못했습니다", error.message());
    }
}

std::size_t read_up_to(File& file, std::span<std::uint8_t> out, off_t offset,
                       const std::string& target) {
    std::size_t done = 0;
    while (done < out.size()) {
        const ssize_t n =
            file.pread(out.data() + done, out.size() - done, offset + static_cast<off_t>(done));
        if (n > 0) {
            done += static_cast<std::size_t>(n);
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            throw_errno(target, "읽지 못했습니다", errno);
        }
    }
    return done;
}

void write_all(File& file, std::span<const std::uint8_t> data, off_t offset,
               const std::string& target) {
    std::size_t done = 0;
    while (done < data.size()) {
        const ssize_t n = file.pwrite(data.data() + done, data.size() - done,
                                      offset + static_cast<off_t>(done));
        if (n > 0) {
            done += static_cast<std::size_t>(n);
        } else if (n == 0) {
            throw_errno(target, "쓰지 못했습니다", EIO);
        } else if (errno != EINTR) {
            throw_errno(target, "쓰지 못했습니다", errno);
        }
    }
}

void sync_file(File& file, const std::string& target) {
    while (file.fsync() != 0) {
        if (errno != EINTR) {
            throw_errno(target, "fsync에 실패해 저장소를 멈춥니다. 다시 시작하세요", errno);
        }
    }
}

off_t file_size(File& file, const std::string& target) {
    const off_t size = file.size();
    if (size < 0) {
        throw_errno(target, "크기를 확인하지 못했습니다", errno);
    }
    return size;
}

}  // namespace krql
