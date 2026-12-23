#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace krql {

// 모든 페이지는 체크섬, 번호, LSN, 종류를 담은 20바이트 헤더로 시작한다. 정수는 리틀 엔디언이다.

using PageId = std::uint32_t;
using Lsn = std::uint64_t;  // WAL 전체에서의 바이트 위치

constexpr std::size_t kPageSize = 8192;
constexpr PageId kHeaderPageId = 0;
constexpr PageId kNoPage = 0;  // 다른 페이지를 가리키는 자리에서 "없음"

using Page = std::array<std::uint8_t, kPageSize>;

enum class PageType : std::uint8_t {
    Header = 1,
    Free = 2,
    Slotted = 3,
    Directory = 4,  // 테이블이 쓰는 페이지의 목록
    Leaf = 5,       // B+Tree의 리프 노드
    Internal = 6,   // B+Tree의 내부 노드
};

// 정수를 리틀 엔디언으로 읽고 쓴다. 위치가 페이지를 벗어나면 std::out_of_range가 난다.
std::uint16_t load_u16(const Page& page, std::size_t offset);
std::uint32_t load_u32(const Page& page, std::size_t offset);
std::uint64_t load_u64(const Page& page, std::size_t offset);
void store_u16(Page& page, std::size_t offset, std::uint16_t value);
void store_u32(Page& page, std::size_t offset, std::uint32_t value);
void store_u64(Page& page, std::size_t offset, std::uint64_t value);

// 페이지를 0으로 지우고 종류에 맞는 빈 상태로 만든다. 체크섬은 쓰지 않는다.
void init_header_page(Page& page);
void init_free_page(Page& page, PageId id, PageId next_free);
void init_slotted_page(Page& page, PageId id);

// 페이지를 0으로 지우고 공통 헤더만 쓴다. 위의 함수들과 다른 페이지 종류가 쓴다.
void init_common_header(Page& page, PageId id, PageType type);

PageId page_id(const Page& page);

// 페이지에 마지막으로 적용된 WAL 레코드의 끝 위치
Lsn page_lsn(const Page& page);
void set_page_lsn(Page& page, Lsn lsn);

PageType page_type(const Page& page);

// 파일 헤더(0번 페이지)의 항목
bool has_magic(const Page& page);
std::uint32_t header_format_version(const Page& page);
std::uint32_t header_page_size(const Page& page);
std::uint32_t header_page_count(const Page& page);
void set_header_page_count(Page& page, std::uint32_t count);
PageId header_free_head(const Page& page);
void set_header_free_head(Page& page, PageId id);
std::uint32_t header_free_count(const Page& page);
void set_header_free_count(Page& page, std::uint32_t count);
PageId header_catalog_root(const Page& page);
void set_header_catalog_root(Page& page, PageId id);
std::uint64_t header_database_id(const Page& page);
void set_header_database_id(Page& page, std::uint64_t id);

constexpr std::uint32_t kFormatVersion = 1;

// 빈 페이지의 항목
PageId free_page_next(const Page& page);

// 디스크에 쓰기 직전에 부른다.
void update_checksum(Page& page);

// 디스크에서 읽은 직후에 부른다. 문제가 있으면 S003, S004, S010을 던진다.
void verify_page(const Page& page, PageId expected_id);

// 오류 메시지에 쓰는 "페이지 12"
std::string page_name(PageId id);

}  // namespace krql
