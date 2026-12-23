#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "storage/page.h"

namespace krql {

// 목록 페이지: 테이블이 쓰는 슬롯 페이지와 각 페이지의 남은 바이트를 적는다.

struct DirectoryEntry {
    PageId page = 0;
    std::uint16_t free_bytes = 0;

    bool operator==(const DirectoryEntry&) const = default;
};

constexpr std::size_t kDirectoryEntriesOffset = 28;
constexpr std::size_t kDirectoryEntrySize = 6;
constexpr std::size_t kMaxDirectoryEntries =
    (kPageSize - kDirectoryEntriesOffset) / kDirectoryEntrySize;

void init_directory_page(Page& page, PageId id);

std::size_t directory_count(const Page& page);
DirectoryEntry directory_entry(const Page& page, std::size_t index);
void set_directory_free_bytes(Page& page, std::size_t index, std::uint16_t free_bytes);

// 가득 차 있으면 std::logic_error를 던진다.
void append_directory_entry(Page& page, DirectoryEntry entry);

PageId directory_next(const Page& page);
void set_directory_next(Page& page, PageId next);

// 구조가 올바르면 빈 문자열, 아니면 문제를 설명한다.
std::string find_directory_problem(const Page& page);

}  // namespace krql
