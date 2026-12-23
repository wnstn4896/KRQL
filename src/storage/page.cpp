#include "storage/page.h"

#include <algorithm>
#include <cstdio>
#include <span>

#include "storage/crc32c.h"
#include "storage/directory_page.h"
#include "storage/node_page.h"
#include "storage/slotted_page.h"
#include "storage/storage_error.h"

namespace krql {
namespace {

// 공통 헤더
constexpr std::size_t kChecksumOffset = 0;
constexpr std::size_t kPageIdOffset = 4;
constexpr std::size_t kLsnOffset = 8;
constexpr std::size_t kTypeOffset = 16;

// 파일 헤더
constexpr std::size_t kMagicOffset = 20;
constexpr std::array<std::uint8_t, 8> kMagic{'K', 'R', 'Q', 'L', 'D', 'B', 0, 0};
constexpr std::size_t kFormatVersionOffset = 28;
constexpr std::size_t kPageSizeOffset = 32;
constexpr std::size_t kPageCountOffset = 36;
constexpr std::size_t kFreeHeadOffset = 40;
constexpr std::size_t kCatalogRootOffset = 44;
constexpr std::size_t kDatabaseIdOffset = 48;
constexpr std::size_t kFreeCountOffset = 56;

// 빈 페이지
constexpr std::size_t kNextFreeOffset = 20;

std::uint32_t compute_checksum(const Page& page) {
    return crc32c(std::span(page).subspan(kPageIdOffset));
}

std::string hex(std::uint32_t value) {
    std::array<char, 9> buffer{};
    std::snprintf(buffer.data(), buffer.size(), "%08lx", static_cast<unsigned long>(value));
    return buffer.data();
}

}  // namespace

std::uint16_t load_u16(const Page& page, std::size_t offset) {
    return static_cast<std::uint16_t>(page.at(offset) | (page.at(offset + 1) << 8));
}

std::uint32_t load_u32(const Page& page, std::size_t offset) {
    return static_cast<std::uint32_t>(load_u16(page, offset)) |
           (static_cast<std::uint32_t>(load_u16(page, offset + 2)) << 16U);
}

void store_u16(Page& page, std::size_t offset, std::uint16_t value) {
    page.at(offset) = static_cast<std::uint8_t>(value & 0xFFU);
    page.at(offset + 1) = static_cast<std::uint8_t>(value >> 8U);
}

void store_u32(Page& page, std::size_t offset, std::uint32_t value) {
    store_u16(page, offset, static_cast<std::uint16_t>(value & 0xFFFFU));
    store_u16(page, offset + 2, static_cast<std::uint16_t>(value >> 16U));
}

std::uint64_t load_u64(const Page& page, std::size_t offset) {
    return static_cast<std::uint64_t>(load_u32(page, offset)) |
           (static_cast<std::uint64_t>(load_u32(page, offset + 4)) << 32U);
}

void store_u64(Page& page, std::size_t offset, std::uint64_t value) {
    store_u32(page, offset, static_cast<std::uint32_t>(value));
    store_u32(page, offset + 4, static_cast<std::uint32_t>(value >> 32U));
}

void init_common_header(Page& page, PageId id, PageType type) {
    page.fill(0);
    store_u32(page, kPageIdOffset, id);
    page[kTypeOffset] = static_cast<std::uint8_t>(type);
}

PageId page_id(const Page& page) {
    return load_u32(page, kPageIdOffset);
}

Lsn page_lsn(const Page& page) {
    return load_u64(page, kLsnOffset);
}

void set_page_lsn(Page& page, Lsn lsn) {
    store_u64(page, kLsnOffset, lsn);
}

void init_header_page(Page& page) {
    init_common_header(page, kHeaderPageId, PageType::Header);
    std::copy(kMagic.begin(), kMagic.end(), page.begin() + kMagicOffset);
    store_u32(page, kFormatVersionOffset, kFormatVersion);
    store_u32(page, kPageSizeOffset, kPageSize);
    store_u32(page, kPageCountOffset, 1);
    store_u32(page, kFreeHeadOffset, kNoPage);
}

void init_free_page(Page& page, PageId id, PageId next_free) {
    init_common_header(page, id, PageType::Free);
    store_u32(page, kNextFreeOffset, next_free);
}

void init_slotted_page(Page& page, PageId id) {
    init_common_header(page, id, PageType::Slotted);
    SlottedPage::init_layout(page);
}

PageType page_type(const Page& page) {
    return static_cast<PageType>(page[kTypeOffset]);
}

bool has_magic(const Page& page) {
    return std::equal(kMagic.begin(), kMagic.end(), page.begin() + kMagicOffset);
}

std::uint32_t header_format_version(const Page& page) {
    return load_u32(page, kFormatVersionOffset);
}

std::uint32_t header_page_size(const Page& page) {
    return load_u32(page, kPageSizeOffset);
}

std::uint32_t header_page_count(const Page& page) {
    return load_u32(page, kPageCountOffset);
}

void set_header_page_count(Page& page, std::uint32_t count) {
    store_u32(page, kPageCountOffset, count);
}

PageId header_free_head(const Page& page) {
    return load_u32(page, kFreeHeadOffset);
}

void set_header_free_head(Page& page, PageId id) {
    store_u32(page, kFreeHeadOffset, id);
}

std::uint32_t header_free_count(const Page& page) {
    return load_u32(page, kFreeCountOffset);
}

void set_header_free_count(Page& page, std::uint32_t count) {
    store_u32(page, kFreeCountOffset, count);
}

PageId header_catalog_root(const Page& page) {
    return load_u32(page, kCatalogRootOffset);
}

void set_header_catalog_root(Page& page, PageId id) {
    store_u32(page, kCatalogRootOffset, id);
}

std::uint64_t header_database_id(const Page& page) {
    return load_u64(page, kDatabaseIdOffset);
}

void set_header_database_id(Page& page, std::uint64_t id) {
    store_u64(page, kDatabaseIdOffset, id);
}

PageId free_page_next(const Page& page) {
    return load_u32(page, kNextFreeOffset);
}

void update_checksum(Page& page) {
    store_u32(page, kChecksumOffset, compute_checksum(page));
}

void verify_page(const Page& page, PageId expected_id) {
    const std::uint32_t stored = load_u32(page, kChecksumOffset);
    const std::uint32_t computed = compute_checksum(page);
    if (stored != computed) {
        throw StorageError(StorageErrorCode::S003, page_name(expected_id),
                           "체크섬이 맞지 않습니다 (저장된 값 " + hex(stored) + ", 계산한 값 " +
                               hex(computed) + ")");
    }
    const PageId id = load_u32(page, kPageIdOffset);
    if (id != expected_id) {
        throw StorageError(StorageErrorCode::S004, page_name(expected_id),
                           "이 자리에 페이지 " + std::to_string(id) + "의 내용이 있습니다");
    }

    std::string problem;
    switch (page_type(page)) {
        case PageType::Header:
            if (id != kHeaderPageId) {
                problem = "파일 헤더가 0번이 아닌 페이지에 있습니다";
            } else if (header_page_count(page) == 0 ||
                       header_free_head(page) >= header_page_count(page) ||
                       header_catalog_root(page) >= header_page_count(page)) {
                problem = "파일 헤더의 페이지 수나 페이지 번호가 올바르지 않습니다";
            } else if (header_free_count(page) >= header_page_count(page) ||
                       (header_free_count(page) == 0) != (header_free_head(page) == kNoPage)) {
                problem = "파일 헤더의 빈 페이지 수가 올바르지 않습니다";
            }
            break;
        case PageType::Free:
            if (free_page_next(page) == id) {
                problem = "빈 페이지가 자기 자신을 가리킵니다";
            }
            break;
        case PageType::Slotted: problem = SlottedPageView::find_problem(page); break;
        case PageType::Directory: problem = find_directory_problem(page); break;
        case PageType::Leaf:
        case PageType::Internal: problem = NodeView::find_problem(page); break;
        default:
            problem = "알 수 없는 페이지 종류입니다 (" +
                      std::to_string(static_cast<int>(page_type(page))) + ")";
    }
    if (problem.empty() && id == kHeaderPageId && page_type(page) != PageType::Header) {
        problem = "0번 페이지가 파일 헤더가 아닙니다";
    }
    if (!problem.empty()) {
        throw StorageError(StorageErrorCode::S010, page_name(id), problem);
    }
}

std::string page_name(PageId id) {
    return "페이지 " + std::to_string(id);
}

}  // namespace krql
