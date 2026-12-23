#pragma once

#include <gtest/gtest.h>
#include <stdlib.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "storage/buffer_pool.h"
#include "storage/file.h"
#include "storage/page.h"
#include "storage/page_file.h"
#include "storage/slotted_page.h"
#include "storage/storage_error.h"

namespace krql {

template <typename Action>
void expect_storage_error(StorageErrorCode code, Action action) {
    try {
        action();
        ADD_FAILURE() << "오류가 나야 합니다";
    } catch (const StorageError& error) {
        EXPECT_EQ(error.code(), code) << error.what();
    }
}

inline std::vector<std::uint8_t> bytes(const std::string& text) {
    return {text.begin(), text.end()};
}

inline std::string text(RowBytes row) {
    return {row.begin(), row.end()};
}

// 메모리에 있는 파일. 여러 File 객체가 같은 내용을 가리켜 "닫았다 다시 열기"를 흉내 낸다.
struct Disk {
    std::vector<std::uint8_t> content;
    int write_error = 0;               // 0이 아니면 pwrite가 이 errno로 실패한다.
    int fsync_error = 0;               // 0이 아니면 fsync가 이 errno로 실패한다.
    std::size_t max_transfer = 1U << 20U;  // 한 번에 처리하는 최대 바이트
    int interrupts = 0;                // 남은 횟수만큼 EINTR로 실패한다.
    std::vector<PageId> writes;        // 페이지의 시작 위치에 쓴 순서
};

class FakeFile final : public File {
public:
    explicit FakeFile(std::shared_ptr<Disk> disk) : disk_(std::move(disk)) {}

    ssize_t pread(void* buffer, std::size_t size, off_t offset) override {
        if (interrupted()) {
            return -1;
        }
        const auto begin = static_cast<std::size_t>(offset);
        if (begin >= disk_->content.size()) {
            return 0;
        }
        const std::size_t n =
            std::min({size, disk_->max_transfer, disk_->content.size() - begin});
        std::memcpy(buffer, disk_->content.data() + begin, n);
        return static_cast<ssize_t>(n);
    }
    ssize_t pwrite(const void* buffer, std::size_t size, off_t offset) override {
        if (interrupted()) {
            return -1;
        }
        if (disk_->write_error != 0) {
            errno = disk_->write_error;
            return -1;
        }
        const auto begin = static_cast<std::size_t>(offset);
        const std::size_t n = std::min(size, disk_->max_transfer);
        if (disk_->content.size() < begin + n) {
            disk_->content.resize(begin + n);
        }
        std::memcpy(disk_->content.data() + begin, buffer, n);
        if (begin % kPageSize == 0) {
            disk_->writes.push_back(static_cast<PageId>(begin / kPageSize));
        }
        return static_cast<ssize_t>(n);
    }
    int fsync() override {
        if (interrupted()) {
            return -1;
        }
        errno = disk_->fsync_error;
        return disk_->fsync_error == 0 ? 0 : -1;
    }
    int ftruncate(off_t size) override {
        disk_->content.resize(static_cast<std::size_t>(size));
        return 0;
    }
    off_t size() override { return static_cast<off_t>(disk_->content.size()); }

private:
    bool interrupted() {
        if (disk_->interrupts > 0) {
            --disk_->interrupts;
            errno = EINTR;
            return true;
        }
        return false;
    }

    std::shared_ptr<Disk> disk_;
};

inline std::unique_ptr<File> open_fake(const std::shared_ptr<Disk>& disk) {
    return std::make_unique<FakeFile>(disk);
}

inline std::shared_ptr<Disk> new_disk() {
    auto disk = std::make_shared<Disk>();
    PageFile::format(open_fake(disk));
    return disk;
}

inline std::unique_ptr<BufferPool> open_pool(const std::shared_ptr<Disk>& disk,
                                             std::size_t capacity) {
    return std::make_unique<BufferPool>(PageFile::load(open_fake(disk)), capacity);
}

// 파일 헤더에서 시작하는 빈 페이지 목록의 길이
inline std::size_t count_free_pages(BufferPool& pool) {
    std::size_t count = 0;
    for (PageId id = header_free_head(pool.fetch(0).page()); id != kNoPage; ++count) {
        id = free_page_next(pool.fetch(id).page());
    }
    return count;
}

// 테스트가 끝나면 지워지는 임시 폴더
class TempDirectory {
public:
    TempDirectory() {
        std::string pattern = (std::filesystem::temp_directory_path() / "krql-XXXXXX").string();
        if (::mkdtemp(pattern.data()) == nullptr) {
            throw std::runtime_error("임시 폴더를 만들지 못했습니다");
        }
        path_ = pattern;
    }
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;
    ~TempDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

// tests/data/page_examples.txt의 ```이름 블록을 페이지로 읽는다. 적히지 않은 바이트는 0이다.
inline Page spec_page(const std::string& block) {
    std::ifstream file(KRQL_PAGE_EXAMPLES);
    Page page{};
    std::string line;
    bool inside = false;
    int lines = 0;
    while (std::getline(file, line)) {
        if (line.starts_with("```")) {
            inside = line == "```" + block;
        } else if (inside) {
            const std::size_t offset = std::stoul(line.substr(0, 4), nullptr, 16);
            for (std::size_t i = 0; i < 16; ++i) {
                page.at(offset + i) =
                    static_cast<std::uint8_t>(std::stoul(line.substr(6 + i * 3, 2), nullptr, 16));
            }
            ++lines;
        }
    }
    if (lines == 0) {
        throw std::runtime_error("page_examples.txt에 " + block + " 블록이 없습니다");
    }
    return page;
}

}  // namespace krql
