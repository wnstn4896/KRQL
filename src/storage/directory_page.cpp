#include "storage/directory_page.h"

#include <stdexcept>

namespace krql {
namespace {

constexpr std::size_t kCountOffset = 20;
constexpr std::size_t kNextOffset = 24;

std::size_t entry_offset(std::size_t index) {
    return kDirectoryEntriesOffset + index * kDirectoryEntrySize;
}

}  // namespace

void init_directory_page(Page& page, PageId id) {
    init_common_header(page, id, PageType::Directory);
}

std::size_t directory_count(const Page& page) {
    return load_u16(page, kCountOffset);
}

DirectoryEntry directory_entry(const Page& page, std::size_t index) {
    const std::size_t offset = entry_offset(index);
    return {load_u32(page, offset), load_u16(page, offset + 4)};
}

void set_directory_free_bytes(Page& page, std::size_t index, std::uint16_t free_bytes) {
    store_u16(page, entry_offset(index) + 4, free_bytes);
}

void append_directory_entry(Page& page, DirectoryEntry entry) {
    const std::size_t count = directory_count(page);
    if (count >= kMaxDirectoryEntries) {
        throw std::logic_error("가득 찬 목록 페이지에 항목을 추가하려고 했습니다");
    }
    store_u32(page, entry_offset(count), entry.page);
    set_directory_free_bytes(page, count, entry.free_bytes);
    store_u16(page, kCountOffset, static_cast<std::uint16_t>(count + 1));
}

PageId directory_next(const Page& page) {
    return load_u32(page, kNextOffset);
}

void set_directory_next(Page& page, PageId next) {
    store_u32(page, kNextOffset, next);
}

std::string find_directory_problem(const Page& page) {
    if (directory_count(page) > kMaxDirectoryEntries) {
        return "목록 페이지의 항목이 너무 많습니다";
    }
    if (directory_next(page) == page_id(page)) {
        return "목록 페이지가 자기 자신을 가리킵니다";
    }
    return "";
}

}  // namespace krql
