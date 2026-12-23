#include "storage/slotted_page.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <map>
#include <random>

#include "storage/storage_test_util.h"

namespace krql {
namespace {

class SlottedPageTest : public testing::Test {
protected:
    SlottedPageTest() { init_slotted_page(page_, 1); }

    std::string read(SlotId slot) {
        const auto row = SlottedPageView(page_).read(slot);
        return row ? text(*row) : "(없음)";
    }

    Page page_;
};

std::string filled(std::size_t size, char c) {
    return std::string(size, c);
}

TEST_F(SlottedPageTest, ReusesSmallestEmptySlotAndKeepsOtherIds) {
    SlottedPage page(page_);
    for (const char* row : {"a", "b", "c", "d"}) {
        ASSERT_TRUE(page.insert(bytes(row)));
    }
    page.erase(2);
    page.erase(1);
    EXPECT_EQ(read(0), "a");
    EXPECT_EQ(read(1), "(없음)");
    EXPECT_EQ(read(3), "d");
    EXPECT_EQ(page.slot_count(), 4);
    EXPECT_EQ(page.insert(bytes("e")), SlotId{1});
    EXPECT_EQ(page.insert(bytes("f")), SlotId{2});
    EXPECT_EQ(page.insert(bytes("g")), SlotId{4});
    EXPECT_EQ(read(99), "(없음)");
}

TEST_F(SlottedPageTest, RowSizeLimits) {
    SlottedPage page(page_);
    expect_storage_error(StorageErrorCode::S008, [&] { page.insert({}); });
    expect_storage_error(StorageErrorCode::S008,
                         [&] { page.insert(bytes(filled(kMaxRowSize + 1, 'x'))); });
    EXPECT_EQ(kMaxRowSize, 8164U);
    ASSERT_EQ(page.insert(bytes(filled(kMaxRowSize, 'x'))), SlotId{0});
    EXPECT_EQ(page.free_bytes(), 0U);
    expect_storage_error(StorageErrorCode::S008, [&] { (void)page.update(0, {}); });
}

TEST_F(SlottedPageTest, FullPageIsUnchangedWhenInsertFails) {
    SlottedPage page(page_);
    while (page.insert(bytes(filled(100, 'x')))) {
    }
    const Page before = page_;
    EXPECT_EQ(page.insert(bytes(filled(100, 'y'))), std::nullopt);
    EXPECT_FALSE(page.update(0, bytes(filled(300, 'y'))));
    EXPECT_EQ(page_, before);
}

TEST_F(SlottedPageTest, UpdateKeepsSlotWhenShrinkingAndGrowing) {
    SlottedPage page(page_);
    page.insert(bytes("aaaa"));
    page.insert(bytes("bbbb"));
    ASSERT_TRUE(page.update(0, bytes("AA")));
    EXPECT_EQ(read(0), "AA");
    ASSERT_TRUE(page.update(0, bytes("AAAAAAAA")));
    EXPECT_EQ(read(0), "AAAAAAAA");
    EXPECT_EQ(read(1), "bbbb");
}

TEST_F(SlottedPageTest, CompactsWhenFreeSpaceIsFragmented) {
    SlottedPage page(page_);
    for (const char c : {'a', 'b', 'c', 'd'}) {
        ASSERT_TRUE(page.insert(bytes(filled(2000, c))));
    }
    page.erase(0);
    page.erase(2);
    // 2000바이트 구멍 두 개로는 이어서 넣을 수 없어 정리가 필요하다.
    EXPECT_EQ(page.insert(bytes(filled(4000, 'E'))), SlotId{0});
    EXPECT_EQ(read(0), filled(4000, 'E'));
    EXPECT_EQ(read(1), filled(2000, 'b'));
    EXPECT_EQ(read(3), filled(2000, 'd'));
}

TEST_F(SlottedPageTest, AcceptsRowThatPointsIntoSamePage) {
    SlottedPage page(page_);
    for (const char c : {'a', 'b', 'c'}) {
        ASSERT_TRUE(page.insert(bytes(filled(2500, c))));
    }
    page.erase(1);
    EXPECT_EQ(page.insert(*page.read(0)), SlotId{1});  // 정리하면서 원본이 옮겨진다.
    EXPECT_EQ(read(1), filled(2500, 'a'));
}

TEST_F(SlottedPageTest, ErasingEverythingLeavesOnlyZeros) {
    SlottedPage page(page_);
    page.insert(bytes("secret"));
    page.insert(bytes("data"));
    page.erase(0);
    page.erase(1);
    EXPECT_EQ(load_u16(page_, 22), kPageSize);
    EXPECT_TRUE(std::all_of(page_.begin() + 24, page_.end(), [](auto b) { return b == 0; }));
}

TEST_F(SlottedPageTest, MisuseIsLogicError) {
    SlottedPage page(page_);
    EXPECT_THROW(page.erase(0), std::logic_error);
    EXPECT_THROW((void)page.update(0, bytes("a")), std::logic_error);
    Page header;
    init_header_page(header);
    EXPECT_THROW(SlottedPageView{header}, std::logic_error);
}

// 단순한 std::map과 같은 작업을 하며 내용을 비교한다. 모두 10만 번이다.
constexpr unsigned kShards = 8;
constexpr int kOperationsPerShard = 100'000 / kShards;
class SlottedPageRandom : public testing::TestWithParam<unsigned> {};
INSTANTIATE_TEST_SUITE_P(Shard, SlottedPageRandom, testing::Range(0U, kShards));

TEST_P(SlottedPageRandom, BehavesLikeSimpleModel) {
    std::mt19937 random(GetParam());
    const auto below = [&random](std::size_t n) {
        return std::uniform_int_distribution<std::size_t>(0, n - 1)(random);
    };
    // 조각마다 행의 크기를 달리해 슬롯이 많은 경우와 정리가 잦은 경우를 모두 만든다.
    const std::size_t max_size = std::array<std::size_t, 4>{20, 200, 1500, 5000}[GetParam() % 4];

    Page raw;
    init_slotted_page(raw, 1);
    SlottedPage page(raw);
    std::map<SlotId, std::vector<std::uint8_t>> model;
    std::size_t slots = 0;

    const auto used = [&] {
        std::size_t total = kSlotArrayOffset + slots * kSlotSize;
        for (const auto& [slot, row] : model) {
            total += row.size();
        }
        return total;
    };

    for (int i = 0; i < kOperationsPerShard; ++i) {
        std::vector<std::uint8_t> row(below(max_size) + 1);
        for (auto& b : row) {
            b = static_cast<std::uint8_t>(below(255) + 1);  // 0이 아닌 값
        }
        const std::size_t action = below(10);
        if (action < 5 || model.empty()) {
            SlotId expected = 0;
            while (model.contains(expected)) {
                ++expected;
            }
            const std::size_t extra = expected == slots ? kSlotSize : 0;
            const auto slot = page.insert(row);
            if (used() + row.size() + extra <= kPageSize) {
                ASSERT_EQ(slot, expected);
                slots = std::max<std::size_t>(slots, expected + 1U);
                model[expected] = row;
            } else {
                ASSERT_EQ(slot, std::nullopt);
            }
        } else {
            const auto target = std::next(model.begin(), static_cast<long>(below(model.size())));
            if (action < 8) {
                const bool fits = used() - target->second.size() + row.size() <= kPageSize;
                ASSERT_EQ(page.update(target->first, row), fits);
                if (fits) {
                    target->second = row;
                }
            } else {
                page.erase(target->first);
                model.erase(target);
            }
        }

        ASSERT_EQ(page.slot_count(), slots);
        ASSERT_EQ(page.free_bytes(), kPageSize - used());
        if (i % 20 == 0) {
            ASSERT_EQ(SlottedPageView::find_problem(raw), "");
            for (std::size_t s = 0; s < slots; ++s) {
                const auto found = page.read(static_cast<SlotId>(s));
                const auto expected = model.find(static_cast<SlotId>(s));
                ASSERT_EQ(found.has_value(), expected != model.end());
                if (found) {
                    ASSERT_TRUE(std::equal(found->begin(), found->end(), expected->second.begin(),
                                           expected->second.end()));
                }
            }
            // 쓰지 않는 바이트는 모두 0이므로, 0이 아닌 바이트는 행의 길이만큼만 있다.
            const std::size_t row_area = kSlotArrayOffset + slots * kSlotSize;
            const auto zeros = std::count(raw.begin() + static_cast<long>(row_area), raw.end(), 0);
            ASSERT_EQ(static_cast<std::size_t>(zeros), page.free_bytes());
        }
    }
}

}  // namespace
}  // namespace krql
