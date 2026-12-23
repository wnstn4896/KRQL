#include "storage/buffer_pool.h"

#include <gtest/gtest.h>

#include <map>
#include <memory>
#include <random>

#include "storage/storage_test_util.h"

namespace krql {
namespace {

// 1번부터 count번까지 "행 번호"가 하나씩 든 페이지를 만들어 저장한다.
std::shared_ptr<Disk> disk_with_pages(PageId count) {
    auto disk = new_disk();
    const auto pool = open_pool(disk, 4);
    for (PageId id = 1; id <= count; ++id) {
        PageGuard guard = pool->allocate();
        EXPECT_EQ(guard.id(), id);
        SlottedPage(guard.mutable_page()).insert(bytes("행 " + std::to_string(id)));
    }
    pool->flush();
    disk->writes.clear();
    return disk;
}

std::string first_row(const PageGuard& guard) {
    const auto row = SlottedPageView(guard.page()).read(0);
    return row ? text(*row) : "(없음)";
}

TEST(BufferPool, PagesSurviveReopen) {
    const auto disk = disk_with_pages(10);
    const auto pool = open_pool(disk, 3);
    EXPECT_EQ(pool->page_count(), 11U);
    for (PageId id = 1; id <= 10; ++id) {
        EXPECT_EQ(first_row(pool->fetch(id)), "행 " + std::to_string(id));
    }
    expect_storage_error(StorageErrorCode::S005, [&] { pool->fetch(11); });
}

TEST(BufferPool, SurvivesReopenOnRealFile) {
    const TempDirectory temp;
    {
        BufferPool pool(create_database(temp.path()), 2);
        for (int i = 0; i < 5; ++i) {
            PageGuard guard = pool.allocate();
            SlottedPage(guard.mutable_page()).insert(bytes("행 " + std::to_string(guard.id())));
        }
        pool.free_page(2);
        pool.flush();
    }
    EXPECT_EQ(std::filesystem::file_size(temp.path() / "krql.db"), 6 * kPageSize);
    BufferPool pool(open_database(temp.path()), 2);
    EXPECT_EQ(first_row(pool.fetch(5)), "행 5");
    EXPECT_EQ(pool.allocate().id(), 2U);
}

TEST(BufferPool, FreeListIsLifoAndPersistent) {
    const auto disk = disk_with_pages(4);
    {
        const auto pool = open_pool(disk, 4);
        pool->free_page(2);
        pool->free_page(4);
        pool->flush();
    }
    const auto pool = open_pool(disk, 4);
    EXPECT_EQ(pool->allocate().id(), 4U);
    PageGuard reused = pool->allocate();
    EXPECT_EQ(reused.id(), 2U);
    EXPECT_EQ(first_row(reused), "(없음)");  // 이전 내용은 남지 않는다.
    EXPECT_EQ(pool->allocate().id(), 5U);
    EXPECT_EQ(pool->page_count(), 6U);
}

// 크기 3인 풀의 동작을 손으로 따라간 결과와 비교한다.
TEST(BufferPool, LruOrderAndMetricsMatchHandTrace) {
    const auto disk = disk_with_pages(5);
    const auto pool = open_pool(disk, 3);
    const StorageMetrics start = pool->metrics();
    const auto touch = [&](PageId id) { pool->fetch(id); };
    const auto check = [&](std::uint64_t hits, std::uint64_t misses, std::uint64_t evictions) {
        const StorageMetrics now = pool->metrics();
        EXPECT_EQ(now.hits - start.hits, hits);
        EXPECT_EQ(now.misses - start.misses, misses);
        EXPECT_EQ(now.evictions - start.evictions, evictions);
        EXPECT_EQ(now.page_reads - start.page_reads, misses);
    };
    // 처음 상태 (오래된 순): 0
    touch(1);  // 0 1
    touch(2);  // 0 1 2
    check(0, 2, 0);
    touch(3);  // 0을 내보냄 → 1 2 3
    check(0, 3, 1);
    touch(1);  // 적중 → 2 3 1
    check(1, 3, 1);
    touch(4);  // 2를 내보냄 → 3 1 4
    check(1, 4, 2);
    touch(1);  // 적중 → 3 4 1
    check(2, 4, 2);
    touch(2);  // 3을 내보냄 → 4 1 2
    check(2, 5, 3);
    touch(4);  // 적중
    check(3, 5, 3);
    touch(3);  // 1을 내보냄
    check(3, 6, 4);
    EXPECT_EQ(pool->metrics().page_writes, start.page_writes);  // 고친 페이지가 없다.
}

TEST(BufferPool, LruUsesTimeOfLastUnpin) {
    const auto disk = disk_with_pages(4);
    const auto pool = open_pool(disk, 3);
    {
        const PageGuard first = pool->fetch(1);
        pool->fetch(2);
    }  // 1번을 2번보다 먼저 읽었지만 고정은 나중에 풀렸다. 오래된 순: 0 2 1
    pool->fetch(3);  // 0을 내보냄
    pool->fetch(4);  // 2를 내보냄
    const std::uint64_t hits = pool->metrics().hits;
    pool->fetch(1);
    EXPECT_EQ(pool->metrics().hits, hits + 1);
}

TEST(BufferPool, PinnedPagesAreNeverEvicted) {
    const auto disk = disk_with_pages(5);
    const auto pool = open_pool(disk, 2);
    PageGuard first = pool->fetch(1);
    const PageGuard again = pool->fetch(1);  // 같은 페이지를 두 번 고정
    {
        const PageGuard second = pool->fetch(2);
        expect_storage_error(StorageErrorCode::S007, [&] { pool->fetch(3); });
    }
    EXPECT_NO_THROW(pool->fetch(3));
    { const PageGuard moved = std::move(first); }  // 하나만 풀려도 아직 고정 상태다.
    pool->fetch(4);
    pool->fetch(5);
    EXPECT_EQ(first_row(again), "행 1");
}

TEST(BufferPool, DirtyPageIsWrittenOnEvictionWithoutFsync) {
    const auto disk = disk_with_pages(3);
    const auto pool = open_pool(disk, 2);
    const StorageMetrics start = pool->metrics();
    {
        PageGuard guard = pool->fetch(1);
        ASSERT_TRUE(SlottedPage(guard.mutable_page()).update(0, bytes("바뀜")));
    }
    pool->fetch(2);
    EXPECT_TRUE(disk->writes.empty());
    pool->fetch(3);
    EXPECT_EQ(disk->writes, std::vector<PageId>{1});
    EXPECT_EQ(pool->metrics().fsyncs, start.fsyncs);
    EXPECT_EQ(first_row(pool->fetch(1)), "바뀜");
}

TEST(BufferPool, FlushWritesDirtyPagesInOrderAndSyncsOnce) {
    const auto disk = disk_with_pages(5);
    const auto pool = open_pool(disk, 8);
    const StorageMetrics start = pool->metrics();
    for (const PageId id : {4U, 1U, 3U}) {
        pool->fetch(id).mutable_page();
    }
    pool->flush();
    EXPECT_EQ(disk->writes, (std::vector<PageId>{1, 3, 4}));
    EXPECT_EQ(pool->metrics().fsyncs - start.fsyncs, 1U);
    pool->flush();
    EXPECT_EQ(disk->writes.size(), 3U);  // 다시 쓸 페이지가 없다.
}

TEST(BufferPool, ChangeMadeThroughGuardHeldAcrossFlushIsNotLost) {
    const auto disk = disk_with_pages(1);
    {
        const auto pool = open_pool(disk, 2);
        PageGuard guard = pool->fetch(1);
        SlottedPage page(guard.mutable_page());
        pool->flush();
        ASSERT_TRUE(page.update(0, bytes("나중")));  // mutable_page()를 다시 부르지 않았다.
        pool->flush();
    }
    EXPECT_EQ(first_row(open_pool(disk, 2)->fetch(1)), "나중");
}

TEST(BufferPool, FailedEvictionKeepsPageInMemory) {
    const auto disk = disk_with_pages(3);
    const auto pool = open_pool(disk, 2);
    {
        PageGuard guard = pool->fetch(1);
        ASSERT_TRUE(SlottedPage(guard.mutable_page()).update(0, bytes("바뀜")));
    }
    pool->fetch(2);
    disk->write_error = ENOSPC;
    expect_storage_error(StorageErrorCode::S006, [&] { pool->fetch(3); });
    EXPECT_EQ(first_row(pool->fetch(1)), "바뀜");
    disk->write_error = 0;
    pool->flush();
    EXPECT_EQ(first_row(open_pool(disk, 2)->fetch(1)), "바뀜");
}

TEST(BufferPool, FailedFlushCanBeRetriedButFailedFsyncCannot) {
    const auto disk = disk_with_pages(1);
    const auto pool = open_pool(disk, 2);
    {
        PageGuard guard = pool->fetch(1);
        ASSERT_TRUE(SlottedPage(guard.mutable_page()).update(0, bytes("바뀜")));
    }
    disk->write_error = EIO;
    expect_storage_error(StorageErrorCode::S006, [&] { pool->flush(); });
    disk->write_error = 0;
    pool->flush();
    EXPECT_EQ(first_row(open_pool(disk, 2)->fetch(1)), "바뀜");

    disk->fsync_error = EIO;
    expect_storage_error(StorageErrorCode::S006, [&] { pool->flush(); });
    disk->fsync_error = 0;
    expect_storage_error(StorageErrorCode::S006, [&] { pool->fetch(1); });  // 메모리에 있어도 거부
    expect_storage_error(StorageErrorCode::S006, [&] { pool->allocate(); });
    expect_storage_error(StorageErrorCode::S006, [&] { pool->flush(); });
}

TEST(BufferPool, DamagedPageIsNotCached) {
    const auto disk = disk_with_pages(2);
    disk->content[kPageSize + 4000] ^= 0x10;
    const auto pool = open_pool(disk, 2);
    for (int i = 0; i < 5; ++i) {  // 실패를 반복해도 프레임이 새지 않는다.
        expect_storage_error(StorageErrorCode::S003, [&] { pool->fetch(1); });
    }
    EXPECT_EQ(pool->metrics().checksum_failures, 5U);
    EXPECT_EQ(first_row(pool->fetch(2)), "행 2");
}

TEST(BufferPool, SwappedPagesAreDetected) {
    const auto disk = disk_with_pages(2);
    std::swap_ranges(disk->content.begin() + kPageSize, disk->content.begin() + 2 * kPageSize,
                     disk->content.begin() + 2 * kPageSize);
    const auto pool = open_pool(disk, 2);
    expect_storage_error(StorageErrorCode::S004, [&] { pool->fetch(1); });
    expect_storage_error(StorageErrorCode::S004, [&] { pool->fetch(2); });
}

TEST(BufferPool, MisuseIsLogicError) {
    const auto disk = disk_with_pages(2);
    const auto pool = open_pool(disk, 4);
    EXPECT_THROW(pool->free_page(0), std::logic_error);
    {
        const PageGuard guard = pool->fetch(1);
        EXPECT_THROW(pool->free_page(1), std::logic_error);
    }
    pool->free_page(1);
    EXPECT_THROW(pool->free_page(1), std::logic_error);
    EXPECT_THROW(open_pool(disk, 1), std::invalid_argument);
}

// 작은 풀에서 할당, 반환, 수정, flush, 다시 열기를 섞어 모델과 비교한다.
class BufferPoolRandom : public testing::TestWithParam<unsigned> {};
INSTANTIATE_TEST_SUITE_P(Shard, BufferPoolRandom, testing::Range(0U, 4U));

TEST_P(BufferPoolRandom, BehavesLikeSimpleModel) {
    std::mt19937 random(GetParam());
    const auto below = [&random](std::size_t n) {
        return std::uniform_int_distribution<std::size_t>(0, n - 1)(random);
    };
    const auto disk = new_disk();
    auto pool = open_pool(disk, 2 + GetParam() * 3);
    std::map<PageId, std::string> model;
    std::vector<PageId> free_pages;

    for (int i = 0; i < 5'000; ++i) {
        const std::size_t action = below(100);
        const std::string row = "값 " + std::to_string(i);
        if (action < 30 || model.empty()) {
            PageGuard guard = pool->allocate();
            if (!free_pages.empty()) {
                ASSERT_EQ(guard.id(), free_pages.back());
                free_pages.pop_back();
            }
            ASSERT_FALSE(model.contains(guard.id()));
            SlottedPage(guard.mutable_page()).insert(bytes(row));
            model[guard.id()] = row;
        } else {
            const auto target = std::next(model.begin(), static_cast<long>(below(model.size())));
            if (action < 55) {
                pool->free_page(target->first);
                free_pages.push_back(target->first);
                model.erase(target);
            } else if (action < 75) {
                PageGuard guard = pool->fetch(target->first);
                ASSERT_TRUE(SlottedPage(guard.mutable_page()).update(0, bytes(row)));
                target->second = row;
            } else if (action < 98) {
                ASSERT_EQ(first_row(pool->fetch(target->first)), target->second);
            } else {
                pool->flush();
                pool = open_pool(disk, 2 + GetParam() * 3);
                ASSERT_EQ(pool->page_count(), 1 + model.size() + free_pages.size());
            }
        }
    }
    pool->flush();
    pool = open_pool(disk, 2);
    for (const auto& [id, row] : model) {
        ASSERT_EQ(first_row(pool->fetch(id)), row);
    }
}

TEST(BufferPool, HeaderCountsFreePages) {
    const auto disk = new_disk();
    const auto pool = open_pool(disk, 8);
    std::vector<PageId> ids;
    for (int i = 0; i < 3; ++i) {
        ids.push_back(pool->allocate().id());
    }
    const auto expect_free = [&pool](std::uint32_t count) {
        EXPECT_EQ(load_u32(pool->fetch(kHeaderPageId).page(), 56), count);
        EXPECT_EQ(pool->state().free_pages, count);
        EXPECT_EQ(count_free_pages(*pool), count);
    };
    expect_free(0);
    pool->free_page(ids[0]);
    pool->free_page(ids[2]);
    expect_free(2);
    pool->allocate();
    expect_free(1);
    pool->flush();
    EXPECT_EQ(open_pool(disk, 8)->state().free_pages, 1U);
    pool->allocate();
    expect_free(0);
    pool->allocate();
    expect_free(0);
    EXPECT_EQ(pool->state().pages, 5U);
}

// 개수보다 목록이 길거나 짧으면 할당할 때 드러난다.
TEST(BufferPool, WrongFreeCountIsS010) {
    for (const std::uint32_t wrong : {1U, 3U}) {
        const auto disk = new_disk();
        {
            const auto pool = open_pool(disk, 8);
            const PageId a = pool->allocate().id();
            const PageId b = pool->allocate().id();
            pool->allocate();
            pool->free_page(a);
            pool->free_page(b);
            set_header_free_count(pool->fetch(kHeaderPageId).mutable_page(), wrong);
            pool->flush();
        }
        const auto pool = open_pool(disk, 8);
        expect_storage_error(StorageErrorCode::S010, [&] {
            pool->allocate();
            pool->allocate();
        });
    }
}

}  // namespace
}  // namespace krql
