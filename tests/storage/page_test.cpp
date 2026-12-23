#include "storage/page.h"

#include <gtest/gtest.h>

#include "storage/crc32c.h"
#include "storage/storage_test_util.h"

namespace krql {
namespace {

TEST(Crc32c, MatchesStandardCheckValue) {
    EXPECT_EQ(crc32c(bytes("123456789")), 0xE3069283U);
    EXPECT_EQ(crc32c({}), 0U);
}

TEST(Page, IntegersAreLittleEndian) {
    Page page{};
    store_u32(page, 100, 0x12345678);
    EXPECT_EQ(page[100], 0x78);
    EXPECT_EQ(page[103], 0x12);
    EXPECT_EQ(load_u32(page, 100), 0x12345678U);
    EXPECT_EQ(load_u16(page, 102), 0x1234U);
    EXPECT_THROW(load_u16(page, kPageSize - 1), std::out_of_range);
}

TEST(PageSpec, HeaderMatchesExample) {
    Page page;
    init_header_page(page);
    update_checksum(page);
    EXPECT_EQ(page, spec_page("page-header"));
    EXPECT_NO_THROW(verify_page(page, 0));
}

TEST(PageSpec, SlottedMatchesExample) {
    Page page;
    init_slotted_page(page, 1);
    SlottedPage slotted(page);
    EXPECT_EQ(slotted.insert(bytes("abc")), SlotId{0});
    EXPECT_EQ(slotted.insert(bytes("가")), SlotId{1});
    update_checksum(page);
    EXPECT_EQ(page, spec_page("page-slotted"));
    EXPECT_NO_THROW(verify_page(page, 1));
}

TEST(PageSpec, FreeMatchesExample) {
    Page page;
    init_free_page(page, 2, kNoPage);
    update_checksum(page);
    EXPECT_EQ(page, spec_page("page-free"));
    EXPECT_NO_THROW(verify_page(page, 2));
}

TEST(PageVerify, ReportsWrongPageId) {
    expect_storage_error(StorageErrorCode::S004,
                         [] { verify_page(spec_page("page-slotted"), 2); });
}

TEST(PageVerify, ErrorMessageFollowsSpecFormat) {
    Page page = spec_page("page-slotted");
    store_u32(page, 0, 0x1a2b3c4d);
    try {
        verify_page(page, 1);
        FAIL();
    } catch (const StorageError& error) {
        EXPECT_STREQ(error.what(),
                     "S003 페이지 1: 체크섬이 맞지 않습니다 "
                     "(저장된 값 1a2b3c4d, 계산한 값 7f7b6d46)");
    }
}

// 체크섬은 맞지만 구조가 잘못된 페이지
TEST(PageVerify, RejectsBrokenStructure) {
    const auto expect_broken = [](PageId id, const Page& original, auto change) {
        Page page = original;
        change(page);
        update_checksum(page);
        expect_storage_error(StorageErrorCode::S010, [&] { verify_page(page, id); });
    };
    const Page header = spec_page("page-header");
    const Page slotted = spec_page("page-slotted");
    const Page free = spec_page("page-free");

    expect_broken(1, slotted, [](Page& p) { p[16] = 0; });                    // 없는 종류
    expect_broken(1, slotted, [](Page& p) { p[16] = 1; });                    // 1번이 파일 헤더
    expect_broken(0, header, [](Page& p) { init_free_page(p, 0, 0); });       // 0번이 빈 페이지
    expect_broken(0, header, [](Page& p) { store_u32(p, 36, 0); });           // 페이지 수 0
    expect_broken(0, header, [](Page& p) { store_u32(p, 40, 1); });           // 없는 빈 페이지
    expect_broken(0, header, [](Page& p) { store_u32(p, 44, 99); });          // 없는 카탈로그 페이지
    expect_broken(0, header, [](Page& p) { store_u32(p, 56, 1); });           // 목록 없이 개수만
    expect_broken(0, header, [](Page& p) {  // 개수 없이 목록만
        store_u32(p, 36, 5);
        store_u32(p, 40, 1);
    });
    expect_broken(0, header, [](Page& p) {  // 0번까지 비었다고 적힘
        store_u32(p, 36, 5);
        store_u32(p, 40, 1);
        store_u32(p, 56, 5);
    });
    expect_broken(2, free, [](Page& p) { store_u32(p, 20, 2); });             // 자기 자신
    expect_broken(1, slotted, [](Page& p) { store_u16(p, 20, 3000); });       // 슬롯이 너무 많음
    expect_broken(1, slotted, [](Page& p) { store_u16(p, 22, 9000); });       // 페이지 밖
    expect_broken(1, slotted, [](Page& p) { store_u16(p, 22, 8000); });       // 첫 행과 다름
    expect_broken(1, slotted, [](Page& p) { store_u16(p, 26, 4); });          // 행이 페이지 밖
    expect_broken(1, slotted, [](Page& p) { store_u16(p, 30, 4); });          // 행끼리 겹침
    expect_broken(1, slotted, [](Page& p) { store_u16(p, 26, 0); });          // 빈 슬롯에 위치
}

// 한 페이지의 65,536비트를 하나씩 모두 뒤집어 본다. 동시에 실행하도록 나눈다.
constexpr std::size_t kShards = 8;
class PageBitFlip : public testing::TestWithParam<std::size_t> {};
INSTANTIATE_TEST_SUITE_P(Shard, PageBitFlip, testing::Range(std::size_t{0}, kShards));

TEST_P(PageBitFlip, EverySingleBitIsDetected) {
    Page page = spec_page("page-slotted");
    for (std::size_t bit = GetParam(); bit < kPageSize * 8; bit += kShards) {
        const auto mask = static_cast<std::uint8_t>(1U << (bit / kShards % 8));
        const std::size_t byte = bit / kShards / 8 + GetParam() * (kPageSize / kShards);
        page[byte] ^= mask;
        expect_storage_error(StorageErrorCode::S003, [&] { verify_page(page, 1); });
        page[byte] ^= mask;
    }
    EXPECT_NO_THROW(verify_page(page, 1));
}

}  // namespace
}  // namespace krql
