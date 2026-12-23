#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>
#include <utility>

#include "storage/platform.h"
#include "storage/storage_error.h"

namespace krql {
namespace {

constexpr mode_t kFileMode = 0600;
constexpr mode_t kLogMode = 0644;

[[noreturn]] void throw_errno(const std::filesystem::path& path, const std::string& action,
                              int error) {
    throw StorageError(StorageErrorCode::S006, path.string(),
                       action + ": " + error_message(error));
}

// 파일 디스크립터를 소유하고 사라질 때 닫는다.
class Descriptor {
public:
    explicit Descriptor(int fd) : fd_(fd) {}
    Descriptor(Descriptor&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    Descriptor& operator=(Descriptor&&) = delete;
    ~Descriptor() {
        if (fd_ >= 0) {
            // 소멸자에서는 실패를 알릴 수 없다. 내용은 닫기 전에 fsync로 확인한다.
            ::close(fd_);
        }
    }
    int get() const { return fd_; }

private:
    int fd_;
};

class PosixFile final : public File {
public:
    explicit PosixFile(Descriptor fd) : fd_(std::move(fd)) {}

    ssize_t pread(void* buffer, std::size_t size, off_t offset) override {
        return ::pread(fd_.get(), buffer, size, offset);
    }
    ssize_t pwrite(const void* buffer, std::size_t size, off_t offset) override {
        return ::pwrite(fd_.get(), buffer, size, offset);
    }
    int fsync() override { return ::fsync(fd_.get()); }
    int ftruncate(off_t size) override { return ::ftruncate(fd_.get(), size); }
    off_t size() override {
        struct stat info {};
        return ::fstat(fd_.get(), &info) == 0 ? info.st_size : -1;
    }

private:
    Descriptor fd_;
};

// 신호로 중단되면 다시 연다. 실패하면 -1
int open_retrying(const std::filesystem::path& path, int flags, mode_t mode) {
    int fd = -1;
    do {
        fd = ::open(path.c_str(), flags | O_CLOEXEC, mode);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

int open_flags(OpenMode mode) {
    switch (mode) {
        case OpenMode::ReadOnly: return O_RDONLY;
        case OpenMode::ReadWrite: return O_RDWR;
        case OpenMode::CreateNew: return O_RDWR | O_CREAT | O_EXCL;
        case OpenMode::CreateOrTruncate: return O_RDWR | O_CREAT | O_TRUNC;
        case OpenMode::CreateOrOpen: return O_RDWR | O_CREAT;
    }
    return O_RDONLY;
}

void lock_or_throw(const Descriptor& fd, const std::filesystem::path& path, FileLock kind) {
    struct flock lock {};
    lock.l_type = static_cast<short>(kind == FileLock::Shared ? F_RDLCK : F_WRLCK);
    lock.l_whence = SEEK_SET;  // l_start와 l_len이 0이면 파일 전체다.
    if (::fcntl(fd.get(), F_SETLK, &lock) == 0) {
        return;
    }
    if (errno == EACCES || errno == EAGAIN) {
        throw StorageError(StorageErrorCode::S009, path.string(),
                           "다른 프로세스가 쓰고 있습니다");
    }
    throw_errno(path, "잠그지 못했습니다", errno);
}

}  // namespace

std::unique_ptr<File> open_file(const std::filesystem::path& path, OpenMode mode, FileLock lock) {
    Descriptor fd(open_retrying(path, open_flags(mode), kFileMode));
    if (fd.get() < 0) {
        const bool creates = mode != OpenMode::ReadOnly && mode != OpenMode::ReadWrite;
        throw_errno(path, creates ? "만들지 못했습니다" : "열지 못했습니다", errno);
    }
    if (lock != FileLock::None) {
        lock_or_throw(fd, path, lock);
    }
    return std::make_unique<PosixFile>(std::move(fd));
}

void sync_directory(const std::filesystem::path& directory) {
    const Descriptor fd(open_retrying(directory, O_RDONLY | O_DIRECTORY, 0));
    if (fd.get() < 0) {
        throw_errno(directory, "열지 못했습니다", errno);
    }
    while (::fsync(fd.get()) != 0) {
        if (errno != EINTR) {
            throw_errno(directory, "fsync에 실패했습니다", errno);
        }
    }
}

void rename_file(const std::filesystem::path& from, const std::filesystem::path& to) {
    std::error_code error;
    std::filesystem::rename(from, to, error);
    if (error) {
        throw_errno(from, "이름을 바꾸지 못했습니다", error.value());
    }
}

void rename_directory(const std::filesystem::path& from, const std::filesystem::path& to) {
    rename_file(from, to);
}

class AppendFile::Handle {
public:
    explicit Handle(int descriptor) : fd(descriptor) {}
    Descriptor fd;
};

AppendFile::AppendFile(const std::filesystem::path& path) {
    const int fd = open_retrying(path, O_WRONLY | O_CREAT | O_APPEND, kLogMode);
    if (fd >= 0) {
        file_ = std::make_unique<Handle>(fd);
    }
}

AppendFile::~AppendFile() = default;

ssize_t AppendFile::append(const void* data, std::size_t size) {
    return ::write(file_->fd.get(), data, size);
}

std::string error_message(int error) {
    return std::generic_category().message(error);
}

std::tm local_time(std::time_t time) {
    std::tm result{};
    ::localtime_r(&time, &result);
    return result;
}

}  // namespace krql
