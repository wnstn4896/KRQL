#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>

#include "storage/file.h"
#include "storage/file_view.h"
#include "storage/page.h"

namespace krql {

struct FileMetrics {
    std::uint64_t page_reads = 0;
    std::uint64_t page_writes = 0;
    std::uint64_t fsyncs = 0;
    std::uint64_t checksum_failures = 0;
};

// 데이터 파일을 페이지 단위로 읽고 쓴다. 쓸 때 체크섬을 넣고 읽을 때 검사한다.
class PageFile {
public:
    // 빈 파일에 0번 페이지를 쓰고 fsync한다.
    static PageFile format(std::unique_ptr<File> file, std::uint64_t database_id = 0);

    // 이미 있는 파일을 검사하고 연다. 순서: 형식, 버전, 체크섬, 파일 크기
    static PageFile load(std::unique_ptr<File> file);

    // 검사하지 않고 연다. 0번 페이지도 깨져 있을 수 있는 복구에서만 쓴다.
    static PageFile attach(std::unique_ptr<File> file);

    // 디스크에 있는 파일이 load의 조건에 맞는지 검사한다.
    void check_file();

    // 0번 페이지의 체크섬이 틀려도 읽는다. 만든 뒤 바뀌지 않는 값이라 쓰다 꺼져도 그대로다.
    std::uint64_t read_database_id();

    void read(PageId id, Page& page);
    void write(PageId id, Page& page);

    // 실패하면 저장소를 멈춘다. 이후의 모든 요청은 S006이 된다.
    void sync();

    // 같은 파일을 읽기만 한다. PageFile보다 오래 쓰면 안 된다.
    std::unique_ptr<File> read_only_file() { return std::make_unique<ReadOnlyFile>(*file_); }

    // 멈춘 상태면 S006을 던진다.
    void check_running() const;

    const FileMetrics& metrics() const { return metrics_; }

private:
    explicit PageFile(std::unique_ptr<File> file);

    void verify(const Page& page, PageId id);

    std::unique_ptr<File> file_;
    FileMetrics metrics_;
    bool stopped_ = false;
};

// 데이터 폴더에 새 데이터베이스를 만든다.
PageFile create_database(const std::filesystem::path& directory);

// 데이터 폴더의 데이터베이스를 연다.
PageFile open_database(const std::filesystem::path& directory);

}  // namespace krql
