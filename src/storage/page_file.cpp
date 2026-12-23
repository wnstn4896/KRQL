#include "storage/page_file.h"

#include <string>
#include <utility>

#include "storage/storage_error.h"

namespace krql {
namespace {

const std::string kFileTarget = "데이터 파일";

off_t page_offset(PageId id) {
    return static_cast<off_t>(id) * static_cast<off_t>(kPageSize);
}

}  // namespace

PageFile::PageFile(std::unique_ptr<File> file) : file_(std::move(file)) {}

PageFile PageFile::format(std::unique_ptr<File> file, std::uint64_t database_id) {
    PageFile result(std::move(file));
    Page header;
    init_header_page(header);
    set_header_database_id(header, database_id);
    result.write(kHeaderPageId, header);
    result.sync();
    return result;
}

PageFile PageFile::load(std::unique_ptr<File> file) {
    PageFile result(std::move(file));
    result.check_file();
    return result;
}

PageFile PageFile::attach(std::unique_ptr<File> file) {
    return PageFile(std::move(file));
}

std::uint64_t PageFile::read_database_id() {
    Page header{};
    read_up_to(*file_, header, 0, page_name(kHeaderPageId));
    return header_database_id(header);
}

void PageFile::check_file() {
    Page header{};
    const std::size_t length = read_up_to(*file_, header, 0, page_name(kHeaderPageId));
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
    ++metrics_.page_reads;
    verify(header, kHeaderPageId);

    const off_t size = file_size(*file_, kFileTarget);
    // 더 큰 것은 페이지를 늘리다 멈춘 흔적이므로 받아들인다.
    if (size < page_offset(header_page_count(header))) {
        throw StorageError(StorageErrorCode::S005, kFileTarget,
                           "파일이 잘렸습니다 (페이지 " +
                               std::to_string(header_page_count(header)) + "개가 필요하지만 " +
                               std::to_string(size) + "바이트입니다)");
    }
}

void PageFile::read(PageId id, Page& page) {
    check_running();
    if (read_up_to(*file_, page, page_offset(id), page_name(id)) < kPageSize) {
        throw StorageError(StorageErrorCode::S005, page_name(id), "파일이 이 페이지 앞에서 끝납니다");
    }
    ++metrics_.page_reads;
    verify(page, id);
}

void PageFile::write(PageId id, Page& page) {
    check_running();
    update_checksum(page);
    write_all(*file_, page, page_offset(id), page_name(id));
    ++metrics_.page_writes;
}

void PageFile::sync() {
    check_running();
    ++metrics_.fsyncs;
    try {
        sync_file(*file_, kFileTarget);
    } catch (const StorageError&) {
        stopped_ = true;
        throw;
    }
}

void PageFile::check_running() const {
    if (stopped_) {
        throw StorageError(StorageErrorCode::S006, kFileTarget,
                           "앞선 fsync 실패로 멈춘 상태입니다. 다시 시작하세요");
    }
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
