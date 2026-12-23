#include "storage/file.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <string>
#include <system_error>
#include <utility>

#include "storage/storage_error.h"

namespace krql {
namespace {

constexpr const char* kDataFileName = "krql.db";
constexpr mode_t kFileMode = 0600;

[[noreturn]] void throw_errno(const std::string& target, const std::string& action, int error) {
    throw StorageError(StorageErrorCode::S006, target,
                       action + ": " + std::system_category().message(error));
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
    off_t size() override {
        struct stat info {};
        return ::fstat(fd_.get(), &info) == 0 ? info.st_size : -1;
    }

private:
    Descriptor fd_;
};

Descriptor open_or_throw(const std::filesystem::path& path, int flags, const std::string& action) {
    while (true) {
        const int fd = ::open(path.c_str(), flags | O_CLOEXEC, kFileMode);
        if (fd >= 0) {
            return Descriptor(fd);
        }
        if (errno != EINTR) {
            throw_errno(path.string(), action, errno);
        }
    }
}

void lock_or_throw(const Descriptor& fd, const std::filesystem::path& path) {
    struct flock lock {};
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;  // l_start와 l_len이 0이면 파일 전체다.
    if (::fcntl(fd.get(), F_SETLK, &lock) == 0) {
        return;
    }
    if (errno == EACCES || errno == EAGAIN) {
        throw StorageError(StorageErrorCode::S009, path.string(),
                           "다른 프로세스가 쓰고 있습니다");
    }
    throw_errno(path.string(), "잠그지 못했습니다", errno);
}

}  // namespace

std::unique_ptr<File> open_data_file(const std::filesystem::path& directory) {
    const auto path = directory / kDataFileName;
    Descriptor fd = open_or_throw(path, O_RDWR, "열지 못했습니다");
    lock_or_throw(fd, path);
    return std::make_unique<PosixFile>(std::move(fd));
}

std::unique_ptr<File> create_data_file(const std::filesystem::path& directory) {
    std::error_code error;
    if (std::filesystem::create_directory(directory, error)) {
        const auto parent = std::filesystem::absolute(directory).lexically_normal();
        sync_directory((parent.has_filename() ? parent : parent.parent_path()).parent_path());
    } else if (error) {
        throw_errno(directory.string(), "폴더를 만들지 못했습니다", error.value());
    }
    const auto path = directory / kDataFileName;
    Descriptor fd = open_or_throw(path, O_RDWR | O_CREAT | O_EXCL, "만들지 못했습니다");
    lock_or_throw(fd, path);
    return std::make_unique<PosixFile>(std::move(fd));
}

void sync_directory(const std::filesystem::path& directory) {
    const Descriptor fd = open_or_throw(directory, O_RDONLY | O_DIRECTORY, "열지 못했습니다");
    while (::fsync(fd.get()) != 0) {
        if (errno != EINTR) {
            throw_errno(directory.string(), "fsync에 실패했습니다", errno);
        }
    }
}

}  // namespace krql
