#include "storage/btree.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <numeric>
#include <random>
#include <set>

#include "storage/storage_test_util.h"

namespace krql {
namespace {

constexpr std::size_t kSmallestPool = 8;

std::vector<IndexEntry> collect(const BTree& tree, const KeyRange& range = {}) {
    std::vector<IndexEntry> entries;
    auto cursor = tree.search(range);
    while (auto entry = cursor.next()) {
        entries.push_back(std::move(*entry));
    }
    return entries;
}

RowId rid(std::size_t n) {
    return {static_cast<PageId>(n / 100 + 1), static_cast<SlotId>(n % 100)};
}

// ---- 노드 형식 ----

TEST(NodePage, LeafMatchesSpecExample) {
    Page page;
    init_node_page(page, 5, KeyType::String, 0);
    Node node(page);
    node.set_link(6);
    ASSERT_TRUE(node.insert(0, make_leaf_cell("수학", {3, 0})));
    ASSERT_TRUE(node.insert(1, make_leaf_cell("수학", {3, 1})));
    update_checksum(page);
    EXPECT_EQ(page, spec_page("page-leaf"));
    EXPECT_NO_THROW(verify_page(page, 5));
}

TEST(NodePage, InternalMatchesSpecExample) {
    Page page;
    init_node_page(page, 4, KeyType::String, 1);
    Node node(page);
    node.set_link(5);
    ASSERT_TRUE(node.insert(0, make_internal_cell(6, "수학", {3, 1})));
    update_checksum(page);
    EXPECT_EQ(page, spec_page("page-internal"));
    EXPECT_NO_THROW(verify_page(page, 4));
    EXPECT_EQ(node.child(0), 5U);
    EXPECT_EQ(node.child(1), 6U);
}

TEST(NodePage, HoldsDocumentedNumberOfEntries) {
    const auto fill = [](KeyType type, std::uint8_t level, const auto& cell) {
        Page page;
        init_node_page(page, 1, type, level);
        Node node(page);
        std::size_t count = 0;
        while (node.insert(count, cell(count))) {
            ++count;
        }
        return count;
    };
    const std::string longest(kMaxKeySize, 'x');
    EXPECT_EQ(fill(KeyType::Int, 0, [](auto i) { return make_leaf_cell(1, rid(i)); }), 453U);
    EXPECT_EQ(fill(KeyType::Int, 1, [](auto i) { return make_internal_cell(9, 1, rid(i)); }), 370U);
    EXPECT_EQ(fill(KeyType::String, 1,
                   [&](auto i) { return make_internal_cell(9, longest, rid(i)); }),
              4U);
}

// 지운 항목들의 자리가 흩어져 있어도 합쳐서 쓸 수 있어야 한다.
TEST(NodePage, ReusesFragmentedSpace) {
    Page page;
    init_node_page(page, 1, KeyType::String, 0);
    Node node(page);
    for (std::size_t i = 0; i < 8; ++i) {
        ASSERT_TRUE(node.insert(i, make_leaf_cell(std::string(1000, static_cast<char>('a' + i)), rid(i))));
    }
    const std::string big(1900, 'z');
    ASSERT_FALSE(node.insert(8, make_leaf_cell(big, rid(8))));
    node.erase(5);
    node.erase(2);
    ASSERT_TRUE(node.insert(6, make_leaf_cell(big, rid(8))));
    update_checksum(page);
    EXPECT_NO_THROW(verify_page(page, 1));
    EXPECT_EQ(node.key(0), IndexKey(std::string(1000, 'a')));
    EXPECT_EQ(node.key(5), IndexKey(std::string(1000, 'h')));
    EXPECT_EQ(node.key(6), IndexKey(big));
}

TEST(NodePage, RejectsBrokenStructure) {
    const auto expect_broken = [](const char* block, PageId id, auto change) {
        Page page = spec_page(block);
        change(page);
        update_checksum(page);
        expect_storage_error(StorageErrorCode::S010, [&] { verify_page(page, id); });
    };
    expect_broken("page-leaf", 5, [](Page& p) { p[28] = 3; });               // 없는 키 종류
    expect_broken("page-leaf", 5, [](Page& p) { p[28] = 1; });               // 길이가 정수와 다름
    expect_broken("page-leaf", 5, [](Page& p) { p[29] = 1; });               // 높이가 있는 리프
    expect_broken("page-leaf", 5, [](Page& p) { store_u32(p, 24, 5); });     // 자기 자신
    expect_broken("page-leaf", 5, [](Page& p) { store_u16(p, 20, 3000); });  // 항목이 너무 많음
    expect_broken("page-leaf", 5, [](Page& p) { store_u16(p, 22, 8000); });  // 영역의 시작
    expect_broken("page-leaf", 5, [](Page& p) { store_u16(p, 34, 5); });     // RID보다 짧음
    expect_broken("page-leaf", 5, [](Page& p) { store_u16(p, 34, 13); });    // 페이지 밖
    expect_broken("page-leaf", 5, [](Page& p) { store_u16(p, 38, 13); });    // 서로 겹침
    expect_broken("page-leaf", 5, [](Page& p) {                              // 순서가 뒤바뀜
        const auto first = load_u32(p, 32);
        store_u32(p, 32, load_u32(p, 36));
        store_u32(p, 36, first);
    });
    expect_broken("page-internal", 4, [](Page& p) { p[29] = 0; });              // 높이 0
    expect_broken("page-internal", 4, [](Page& p) { store_u32(p, 24, 0); });    // 왼쪽 자식 없음
    expect_broken("page-internal", 4, [](Page& p) { store_u32(p, 8176, 4); });  // 자기 자신
}

// ---- 트리 ----

TEST(BTree, KoreanStringsAreInDictionaryOrder) {
    const auto pool = open_pool(new_disk(), kSmallestPool);
    BTree tree(*pool, BTree::create(*pool, KeyType::String));
    const std::vector<std::string> sorted{"", "A", "가", "가나", "각", "나", "컴퓨터공학", "통계학"};
    for (const std::size_t i : {5, 2, 7, 0, 3, 6, 1, 4}) {
        tree.insert(sorted[i], rid(i));
    }
    std::vector<std::string> actual;
    for (const IndexEntry& entry : collect(tree)) {
        actual.push_back(std::get<std::string>(entry.key));
    }
    EXPECT_EQ(actual, sorted);
}

TEST(BTree, RangeBounds) {
    const auto pool = open_pool(new_disk(), kSmallestPool);
    BTree tree(*pool, BTree::create(*pool, KeyType::Int));
    for (const int key : {-20, 10, 10, 20, 30}) {
        tree.insert(key, rid(collect(tree).size()));
    }
    const auto keys = [&](std::optional<KeyBound> low, std::optional<KeyBound> high) {
        std::vector<std::int64_t> out;
        for (const IndexEntry& entry : collect(tree, {std::move(low), std::move(high)})) {
            out.push_back(std::get<std::int64_t>(entry.key));
        }
        return out;
    };
    using Keys = std::vector<std::int64_t>;
    EXPECT_EQ(keys({}, {}), (Keys{-20, 10, 10, 20, 30}));
    EXPECT_EQ(keys(KeyBound{10, true}, KeyBound{10, true}), (Keys{10, 10}));
    EXPECT_EQ(keys(KeyBound{10, false}, {}), (Keys{20, 30}));
    EXPECT_EQ(keys({}, KeyBound{10, false}), (Keys{-20}));
    EXPECT_EQ(keys(KeyBound{10, false}, KeyBound{30, false}), (Keys{20}));
    EXPECT_EQ(keys(KeyBound{11, true}, KeyBound{19, true}), Keys{});
    EXPECT_EQ(keys(KeyBound{30, true}, KeyBound{10, true}), Keys{});
    EXPECT_EQ(keys(KeyBound{31, true}, {}), Keys{});
}

TEST(BTree, MisuseIsLogicError) {
    const auto pool = open_pool(new_disk(), kSmallestPool);
    BTree tree(*pool, BTree::create(*pool, KeyType::String));
    tree.insert("a", {1, 1});
    EXPECT_THROW(tree.insert("a", {1, 1}), std::logic_error);
    EXPECT_THROW(tree.erase("a", {1, 2}), std::logic_error);
    EXPECT_THROW(tree.insert(5, {1, 1}), std::logic_error);
    EXPECT_THROW(tree.search({KeyBound{5, true}, {}}), std::logic_error);
    EXPECT_THROW(tree.insert(std::string(kMaxKeySize + 1, 'x'), {1, 1}), std::logic_error);
    EXPECT_NO_THROW(tree.insert(std::string(kMaxKeySize, 'x'), {1, 1}));
    EXPECT_EQ(collect(tree).size(), 2U);
}

// 증가하는 순서로 넣으면 왼쪽 노드는 절반(약 227개)이 찬 채로 남는다.
TEST(BTree, SplitsNodesInHalf) {
    const auto pool = open_pool(new_disk(), kSmallestPool);
    BTree tree(*pool, BTree::create(*pool, KeyType::Int));
    for (std::size_t i = 0; i < 1000; ++i) {
        tree.insert(static_cast<std::int64_t>(i), rid(i));
    }
    EXPECT_EQ(tree.inspect().leaf_pages, 4U);
}

TEST(BTree, AnyInsertionOrderGivesBalancedTree) {
    constexpr std::size_t kCount = 20'000;
    std::vector<std::size_t> order(kCount);
    std::iota(order.begin(), order.end(), std::size_t{0});
    for (int round = 0; round < 3; ++round) {
        const auto pool = open_pool(new_disk(), 64);
        const PageId root = BTree::create(*pool, KeyType::Int);
        BTree tree(*pool, root);
        for (const std::size_t i : order) {
            tree.insert(static_cast<std::int64_t>(i), rid(i));
        }
        const BTreeStats stats = tree.inspect();  // 깊이가 다르면 S010이 난다.
        EXPECT_EQ(stats.entries, kCount);
        EXPECT_EQ(stats.height, 2U);
        const auto entries = collect(tree);
        ASSERT_EQ(entries.size(), kCount);
        for (std::size_t i = 0; i < kCount; ++i) {
            ASSERT_EQ(entries[i], (IndexEntry{static_cast<std::int64_t>(i), rid(i)}));
        }
        if (round == 0) {
            std::reverse(order.begin(), order.end());
        } else {
            std::shuffle(order.begin(), order.end(), std::mt19937(1));
        }
    }
}

TEST(BTree, ManyEntriesWithSameKey) {
    const auto pool = open_pool(new_disk(), kSmallestPool);
    BTree tree(*pool, BTree::create(*pool, KeyType::String));
    constexpr std::size_t kCount = 3'000;
    for (std::size_t i = 0; i < kCount; ++i) {
        tree.insert("같은 키", rid(i * 7 % kCount));
    }
    tree.insert("가", rid(1));
    tree.insert("하", rid(1));
    ASSERT_GT(tree.inspect().leaf_pages, 3U);
    const KeyRange same{KeyBound{"같은 키", true}, KeyBound{"같은 키", true}};
    EXPECT_EQ(collect(tree, same).size(), kCount);
    for (std::size_t i = 0; i < kCount; i += 2) {
        tree.erase("같은 키", rid(i));
    }
    const auto left = collect(tree, same);
    ASSERT_EQ(left.size(), kCount / 2);
    for (std::size_t i = 0; i < left.size(); ++i) {
        ASSERT_EQ(left[i].rid, rid(i * 2 + 1));
    }
}

TEST(BTree, KeepsRootAcrossReopenAndReturnsAllPages) {
    const auto disk = new_disk();
    PageId root = 0;
    {
        const auto pool = open_pool(disk, kSmallestPool);
        root = BTree::create(*pool, KeyType::String);
        BTree tree(*pool, root);
        for (std::size_t i = 0; i < 300; ++i) {
            tree.insert(std::string(1900, 'k') + std::to_string(i), rid(i));
        }
        pool->flush();
    }
    const auto pool = open_pool(disk, kSmallestPool);
    BTree tree(*pool, root);
    const BTreeStats stats = tree.inspect();
    EXPECT_EQ(stats.entries, 300U);
    EXPECT_GE(stats.height, 4U);
    EXPECT_EQ(stats.leaf_pages + stats.internal_pages, pool->page_count() - 1);
    tree.drop();
    EXPECT_EQ(count_free_pages(*pool), pool->page_count() - 1);
}

TEST(BTree, DetectsBrokenRelationsBetweenNodes) {
    // 페이지 하나씩은 올바르지만 부모와 자식의 관계가 잘못된 트리
    const auto expect_broken = [](auto change) {
        const auto pool = open_pool(new_disk(), 16);
        const PageId root = BTree::create(*pool, KeyType::Int);
        BTree tree(*pool, root);
        for (std::size_t i = 0; i < 1000; ++i) {
            tree.insert(static_cast<std::int64_t>(i), rid(i));
        }
        tree.inspect();
        PageId child = 0;
        {
            const PageGuard guard = pool->fetch(root);
            child = NodeView(guard.page()).child(1);
        }
        change(*pool, child);
        expect_storage_error(StorageErrorCode::S010, [&] { tree.inspect(); });
    };
    expect_broken([](BufferPool& pool, PageId id) {  // 높이
        init_node_page(pool.fetch(id).mutable_page(), id, KeyType::Int, 1);
    });
    expect_broken([](BufferPool& pool, PageId id) {  // 키 종류
        init_node_page(pool.fetch(id).mutable_page(), id, KeyType::String, 0);
    });
    expect_broken([](BufferPool& pool, PageId id) {  // 리프의 연결
        PageGuard guard = pool.fetch(id);
        Node(guard.mutable_page()).set_link(0);
    });
    expect_broken([](BufferPool& pool, PageId id) {  // 부모의 범위
        PageGuard guard = pool.fetch(id);
        Node node(guard.mutable_page());
        node.erase(0);
        ASSERT_TRUE(node.insert(0, make_leaf_cell(-1, {1, 1})));
    });
}

// 모두 10만 번의 삽입과 삭제를 std::set과 비교한다.
constexpr unsigned kShards = 8;
constexpr int kOperationsPerShard = 100'000 / kShards;
class BTreeRandom : public testing::TestWithParam<unsigned> {};
INSTANTIATE_TEST_SUITE_P(Shard, BTreeRandom, testing::Range(0U, kShards));

TEST_P(BTreeRandom, BehavesLikeSortedModel) {
    std::mt19937 random(GetParam());
    const auto below = [&random](std::size_t n) {
        return std::uniform_int_distribution<std::size_t>(0, n - 1)(random);
    };
    const unsigned kind = GetParam() % 4;
    const auto random_key = [&]() -> IndexKey {
        switch (kind) {
            case 0: return static_cast<std::int64_t>(random()) - (std::int64_t{1} << 31);
            case 1: return static_cast<std::int64_t>(below(20)) - 10;  // 같은 키가 많다.
            case 2: return std::string(below(40), static_cast<char>('a' + below(3)));
            default:
                // 길이가 0~2000으로 섞이고 앞부분이 같은 키
                return std::string(below(kMaxKeySize - 9), 'x') + std::to_string(below(1000));
        }
    };

    const auto disk = new_disk();
    auto pool = open_pool(disk, kSmallestPool);
    const PageId root = BTree::create(*pool, kind < 2 ? KeyType::Int : KeyType::String);
    std::set<IndexEntry> model;

    for (int i = 0; i < kOperationsPerShard; ++i) {
        BTree tree(*pool, root);
        // 늘어나는 구간과 줄어드는 구간을 번갈아 둔다.
        const bool growing = i / 2500 % 2 == 0;
        if (model.empty() || below(100) < (growing ? 80U : 25U)) {
            const IndexEntry entry{random_key(), rid(below(1'000'000))};
            if (model.insert(entry).second) {
                tree.insert(entry.key, entry.rid);
            }
        } else {
            auto target = model.lower_bound({random_key(), {}});
            if (target == model.end()) {
                target = model.begin();
            }
            tree.erase(target->key, target->rid);
            model.erase(target);
        }

        if (i % 500 == 499) {
            ASSERT_EQ(tree.inspect().entries, model.size());
            const bool has_low = below(4) != 0;
            const bool has_high = below(4) != 0;
            const KeyBound low{random_key(), below(2) == 0};
            const KeyBound high{random_key(), below(2) == 0};
            std::vector<IndexEntry> expected;
            for (const IndexEntry& entry : model) {
                const bool above = !has_low || entry.key > low.key ||
                                   (low.inclusive && entry.key == low.key);
                const bool under = !has_high || entry.key < high.key ||
                                   (high.inclusive && entry.key == high.key);
                if (above && under) {
                    expected.push_back(entry);
                }
            }
            ASSERT_EQ(collect(tree, {has_low ? std::optional(low) : std::nullopt,
                                     has_high ? std::optional(high) : std::nullopt}),
                      expected);
        }
        if (i % 2500 == 2499) {
            pool->flush();
            pool = open_pool(disk, kSmallestPool);
        }
    }
    const auto entries = collect(BTree(*pool, root));
    ASSERT_TRUE(std::equal(entries.begin(), entries.end(), model.begin(), model.end()));
}

}  // namespace
}  // namespace krql
