#include "storage/page_file.h"

#include <cerrno>
#include <string>
#include <system_error>
#include <utility>

#include "storage/storage_error.h"

namespace krql {
namespace {

const std::string kFileTarget = "데이터 파일";

off_t page_offset(PageId id) {
    return static_cast<off_t>(id) * static_cast<off_t>(kPageSize);
}

StorageError io_error(const std::string& target, const std::string& message, int error) {
    return {StorageErrorCode::S006, target,
            message + ": " + std::system_category().message(error)};
}

}  // namespace

PageFile::PageFile(std::unique_ptr<File> file) : file_(std::move(file)) {}

PageFile PageFile::format(std::unique_ptr<File> file) {
    PageFile result(std::move(file));
    Page header;
    init_header_page(header);
    result.write(kHeaderPageId, header);
    result.sync();
    return result;
}

PageFile PageFile::load(std::unique_ptr<File> file) {
    PageFile result(std::move(file));
    Page header{};
    const std::size_t length = result.read_up_to(kHeaderPageId, header);
    if (!has_magic(header)) {
        throw StorageError(StorageErrorCode::S001, kFileTarget, "KRQL 데이터 파일이 아닙니다");
    }
    if (length < kPageSize) {
        throw StorageError(StorageErrorCode::S005, kFileTarget, "파일 헤더가 잘렸습니다");
    }
    if (header_format_version(header) != kFormatVersion) {
        throw StorageError(StorageErrorCode::S002, kFileTarget,
                           "지원하지 않는 형식 버전입니다 (" +
                               std::to_string(header_format_version(header)) + ")");
    }
    if (header_page_size(header) != kPageSize) {
        throw StorageError(StorageErrorCode::S002, kFileTarget,
                           "지원하지 않는 페이지 크기입니다 (" +
                               std::to_string(header_page_size(header)) + ")");
    }
    ++result.metrics_.page_reads;
    result.verify(header, kHeaderPageId);

    const off_t size = result.file_->size();
    if (size < 0) {
        throw io_error(kFileTarget, "크기를 확인하지 못했습니다", errno);
    }
    // 더 큰 것은 페이지를 늘리다 멈춘 흔적이므로 받아들인다.
    if (size < page_offset(header_page_count(header))) {
        throw StorageError(StorageErrorCode::S005, kFileTarget,
                           "파일이 잘렸습니다 (페이지 " +
                               std::to_string(header_page_count(header)) + "개가 필요하지만 " +
                               std::to_string(size) + "바이트입니다)");
    }
    return result;
}

void PageFile::read(PageId id, Page& page) {
    check_running();
    if (read_up_to(id, page) < kPageSize) {
        throw StorageError(StorageErrorCode::S005, page_name(id), "파일이 이 페이지 앞에서 끝납니다");
    }
    ++metrics_.page_reads;
    verify(page, id);
}

void PageFile::write(PageId id, Page& page) {
    check_running();
    update_checksum(page);
    std::size_t done = 0;
    while (done < kPageSize) {
        const ssize_t n = file_->pwrite(page.data() + done, kPageSize - done,
                                        page_offset(id) + static_cast<off_t>(done));
        if (n > 0) {
            done += static_cast<std::size_t>(n);
        } else if (n == 0) {
            throw io_error(page_name(id), "쓰지 못했습니다", EIO);
        } else if (errno != EINTR) {
            throw io_error(page_name(id), "쓰지 못했습니다", errno);
        }
    }
    ++metrics_.page_writes;
}

void PageFile::sync() {
    check_running();
    ++metrics_.fsyncs;
    while (file_->fsync() != 0) {
        const int error = errno;
        if (error != EINTR) {
            stopped_ = true;
            throw io_error(kFileTarget, "fsync에 실패해 저장소를 멈춥니다. 다시 시작하세요", error);
        }
    }
}

void PageFile::check_running() const {
    if (stopped_) {
        throw StorageError(StorageErrorCode::S006, kFileTarget,
                           "앞선 fsync 실패로 멈춘 상태입니다. 다시 시작하세요");
    }
}

// 파일 끝을 만나면 그때까지 읽은 바이트 수를 돌려준다.
std::size_t PageFile::read_up_to(PageId id, Page& page) {
    std::size_t done = 0;
    while (done < kPageSize) {
        const ssize_t n = file_->pread(page.data() + done, kPageSize - done,
                                       page_offset(id) + static_cast<off_t>(done));
        if (n > 0) {
            done += static_cast<std::size_t>(n);
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            throw io_error(page_name(id), "읽지 못했습니다", errno);
        }
    }
    return done;
}

void PageFile::verify(const Page& page, PageId id) {
    try {
        verify_page(page, id);
    } catch (const StorageError& error) {
        if (error.code() == StorageErrorCode::S003) {
            ++metrics_.checksum_failures;
        }
        throw;
    }
}

PageFile create_database(const std::filesystem::path& directory) {
    PageFile file = PageFile::format(create_data_file(directory));
    sync_directory(directory);
    return file;
}

PageFile open_database(const std::filesystem::path& directory) {
    return PageFile::load(open_data_file(directory));
}

}  // namespace krql
