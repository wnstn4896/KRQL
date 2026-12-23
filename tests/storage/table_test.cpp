#include "storage/table.h"

#include <gtest/gtest.h>

#include <array>
#include <map>
#include <random>
#include <set>

#include "storage/directory_page.h"
#include "storage/storage_test_util.h"

namespace krql {
namespace {

constexpr std::size_t kSmallestPool = 8;

using Bytes = std::vector<std::uint8_t>;
using Model = std::map<RowId, Bytes>;

Model read_all(const Table& table) {
    Model rows;
    auto cursor = table.scan();
    while (const auto row = cursor.next()) {
        EXPECT_TRUE(rows.emplace(row->id, Bytes(row->bytes.begin(), row->bytes.end())).second);
    }
    return rows;
}

// 목록에 적힌 남은 바이트가 실제와 같은지 보고, 테이블이 쓰는 페이지 수를 돌려준다.
std::size_t check_directory(BufferPool& pool, PageId root) {
    std::set<PageId> pages;
    for (PageId id = root; id != kNoPage;) {
        EXPECT_TRUE(pages.insert(id).second);
        const PageGuard directory = pool.fetch(id);
        for (std::size_t i = 0; i < directory_count(directory.page()); ++i) {
            const DirectoryEntry entry = directory_entry(directory.page(), i);
            EXPECT_TRUE(pages.insert(entry.page).second);
            const PageGuard rows = pool.fetch(entry.page);
            EXPECT_EQ(SlottedPageView(rows.page()).free_bytes(), entry.free_bytes);
        }
        id = directory_next(directory.page());
    }
    return pages.size();
}

TEST(DirectoryPage, MatchesSpecExample) {
    Page page;
    init_directory_page(page, 1);
    append_directory_entry(page, {2, 8100});
    append_directory_entry(page, {5, 12});
    update_checksum(page);
    EXPECT_EQ(page, spec_page("page-directory"));
    EXPECT_NO_THROW(verify_page(page, 1));
}

TEST(DirectoryPage, RejectsBrokenStructure) {
    for (const auto& [offset, value] : {std::pair{20, 1361U}, std::pair{24, 1U}}) {
        Page page = spec_page("page-directory");
        store_u32(page, static_cast<std::size_t>(offset), value);
        update_checksum(page);
        expect_storage_error(StorageErrorCode::S010, [&] { verify_page(page, 1); });
    }
}

TEST(Table, ReadsBackRowsAfterReopen) {
    const auto disk = new_disk();
    PageId root = 0;
    RowId first;
    {
        const auto pool = open_pool(disk, kSmallestPool);
        root = Table::create(*pool);
        Table table(*pool, root);
        first = table.insert(bytes("하나"));
        table.insert(bytes("둘"));
        pool->flush();
    }
    const auto pool = open_pool(disk, kSmallestPool);
    const Table table(*pool, root);
    EXPECT_EQ(table.read(first), bytes("하나"));
    EXPECT_EQ(table.read({first.page, 9}), std::nullopt);
    EXPECT_EQ(read_all(table).size(), 2U);
}

TEST(Table, FillsEarlierPagesFirst) {
    const auto pool = open_pool(new_disk(), kSmallestPool);
    Table table(*pool, Table::create(*pool));
    const RowId a = table.insert(Bytes(5000, 'a'));
    const RowId b = table.insert(Bytes(5000, 'b'));
    EXPECT_NE(a.page, b.page);
    EXPECT_EQ(table.insert(Bytes(3000, 'c')).page, a.page);
    table.erase(a);
    EXPECT_EQ(table.insert(Bytes(5000, 'd')), a);
}

TEST(Table, UpdateMovesRowOnlyWhenItDoesNotFit) {
    const auto pool = open_pool(new_disk(), kSmallestPool);
    Table table(*pool, Table::create(*pool));
    const RowId a = table.insert(Bytes(3000, 'a'));
    const RowId b = table.insert(Bytes(3000, 'b'));
    EXPECT_EQ(table.update(a, Bytes(4000, 'A')), a);
    const RowId moved = table.update(b, Bytes(6000, 'B'));
    EXPECT_NE(moved, b);
    EXPECT_EQ(table.read(b), std::nullopt);
    EXPECT_EQ(table.read(moved), Bytes(6000, 'B'));
    EXPECT_EQ(read_all(table).size(), 2U);
}

TEST(Table, RowSizeErrorChangesNothing) {
    const auto pool = open_pool(new_disk(), kSmallestPool);
    Table table(*pool, Table::create(*pool));
    const RowId row = table.insert(bytes("a"));
    const auto pages = pool->page_count();
    expect_storage_error(StorageErrorCode::S008, [&] { table.insert({}); });
    expect_storage_error(StorageErrorCode::S008, [&] { table.insert(Bytes(kMaxRowSize + 1)); });
    expect_storage_error(StorageErrorCode::S008, [&] { table.update(row, Bytes(9000)); });
    EXPECT_EQ(pool->page_count(), pages);
    EXPECT_EQ(table.read(row), bytes("a"));
    EXPECT_NO_THROW(table.insert(Bytes(kMaxRowSize, 'x')));
}

TEST(Table, MissingRowIsLogicError) {
    const auto pool = open_pool(new_disk(), kSmallestPool);
    Table table(*pool, Table::create(*pool));
    const RowId row = table.insert(bytes("a"));
    table.erase(row);
    EXPECT_THROW(table.erase(row), std::logic_error);
    EXPECT_THROW(table.update(row, bytes("b")), std::logic_error);
}

// 한 페이지에 한 행만 들어가게 해서 목록 페이지가 여러 개가 되도록 한다.
TEST(Table, UsesSeveralDirectoryPagesAndReturnsAllPages) {
    const auto pool = open_pool(new_disk(), 64);
    const PageId root = Table::create(*pool);
    Table table(*pool, root);
    const std::size_t count = kMaxDirectoryEntries * 2 + 1;
    RowId last;
    for (std::size_t i = 0; i < count; ++i) {
        last = table.insert(Bytes(kMaxRowSize, 'x'));
    }
    EXPECT_EQ(check_directory(*pool, root), count + 3);
    EXPECT_EQ(table.update(last, Bytes(10, 'y')), last);  // 마지막 목록 페이지의 항목
    EXPECT_EQ(read_all(table).size(), count);

    const auto pages = pool->page_count();
    table.drop();
    EXPECT_EQ(count_free_pages(*pool), pages - 1);
    Table again(*pool, Table::create(*pool));
    again.insert(bytes("a"));
    EXPECT_EQ(pool->page_count(), pages);  // 반환된 페이지를 다시 쓴다.
}

TEST(Table, DirectoryPointingToOtherPageTypeIsS010) {
    const auto pool = open_pool(new_disk(), kSmallestPool);
    const PageId root = Table::create(*pool);
    append_directory_entry(pool->fetch(root).mutable_page(), {root, 8000});
    Table table(*pool, root);
    expect_storage_error(StorageErrorCode::S010, [&] { table.insert(bytes("a")); });
    expect_storage_error(StorageErrorCode::S010, [&] { table.scan().next(); });
}

// 모두 10만 번의 작업을 단순한 모델과 비교한다.
constexpr unsigned kShards = 8;
constexpr int kOperationsPerShard = 100'000 / kShards;
class TableRandom : public testing::TestWithParam<unsigned> {};
INSTANTIATE_TEST_SUITE_P(Shard, TableRandom, testing::Range(0U, kShards));

TEST_P(TableRandom, BehavesLikeSimpleModel) {
    std::mt19937 random(GetParam());
    const auto below = [&random](std::size_t n) {
        return std::uniform_int_distribution<std::size_t>(0, n - 1)(random);
    };
    const std::size_t max_size = std::array<std::size_t, 4>{30, 300, 3000, 8164}[GetParam() % 4];
    const auto disk = new_disk();
    auto pool = open_pool(disk, kSmallestPool);
    const PageId root = Table::create(*pool);
    Model model;

    for (int i = 0; i < kOperationsPerShard; ++i) {
        Table table(*pool, root);
        const Bytes row(below(max_size) + 1, static_cast<std::uint8_t>(below(255) + 1));
        const std::size_t action = below(100);
        // 행이 많아지면 삭제를 늘려 크기를 일정하게 유지한다.
        const std::size_t insert_until = model.size() < 300 ? 50 : 30;
        if (action < insert_until || model.empty()) {
            ASSERT_TRUE(model.emplace(table.insert(row), row).second);
        } else {
            const auto target = std::next(model.begin(), static_cast<long>(below(model.size())));
            if (action < 65) {
                const RowId moved = table.update(target->first, row);
                model.erase(target);
                ASSERT_TRUE(model.emplace(moved, row).second);
            } else {
                ASSERT_EQ(table.read(target->first), target->second);
                table.erase(target->first);
                model.erase(target);
            }
        }
        if (i % 1000 == 999) {
            ASSERT_EQ(read_all(table), model);
            const std::size_t pages = check_directory(*pool, root);
            ASSERT_EQ(pages, pool->page_count() - 1);
            pool->flush();
            pool = open_pool(disk, kSmallestPool);
        }
    }
    ASSERT_EQ(read_all(Table(*pool, root)), model);
}

}  // namespace
}  // namespace krql
