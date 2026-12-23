#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "storage/buffer_pool.h"
#include "storage/node_page.h"
#include "storage/page.h"
#include "storage/row_id.h"

namespace krql {

struct IndexEntry {
    IndexKey key;
    RowId rid;

    auto operator<=>(const IndexEntry&) const = default;
};

struct KeyBound {
    IndexKey key;
    bool inclusive = true;
};

// 비어 있는 쪽은 제한이 없다.
struct KeyRange {
    std::optional<KeyBound> lower;
    std::optional<KeyBound> upper;
};

struct BTreeStats {
    std::size_t entries = 0;
    std::size_t leaf_pages = 0;
    std::size_t internal_pages = 0;
    std::size_t height = 0;  // 리프만 있으면 1
};

// (키, RID)를 정렬해 보관하는 인덱스. 루트 페이지의 번호로 구분하며 이 번호는 바뀌지 않는다.
// 키의 유일성은 검사하지 않는다. BufferPool보다 오래 쓰면 안 된다.
class BTree {
public:
    // 빈 트리를 만들고 루트 페이지의 번호를 돌려준다.
    static PageId create(BufferPool& pool, KeyType key_type);

    BTree(BufferPool& pool, PageId root);

    // 이미 있는 (키, RID)이거나 키의 종류나 길이가 맞지 않으면 std::logic_error를 던진다.
    void insert(const IndexKey& key, RowId rid);

    // 없는 (키, RID)이면 std::logic_error를 던진다.
    void erase(const IndexKey& key, RowId rid);

    // 모든 노드를 반환한다. 이후에는 이 객체를 쓸 수 없다.
    void drop();

    // 트리 전체의 구조를 검사하고 크기를 센다. 문제가 있으면 S010을 던진다.
    BTreeStats inspect() const;

    // 범위 안의 항목을 키 순서로 읽는다. 읽는 동안 트리를 고치면 안 된다.
    class Cursor {
    public:
        std::optional<IndexEntry> next();

    private:
        friend class BTree;
        Cursor(const BTree& tree, KeyRange range);

        BufferPool* pool_;
        KeyType key_type_;
        std::optional<KeyBound> upper_;
        std::optional<PageGuard> leaf_;  // 다 읽었으면 비어 있다.
        std::size_t index_ = 0;
    };

    Cursor search(KeyRange range) const;

private:
    // 루트에서 리프까지 내려가며 거친 내부 노드와, 그 안에서 고른 자식의 위치
    struct Step {
        PageId page;
        std::size_t position;
    };

    struct Separator {
        IndexKey key;
        RowId rid;
        PageId right;
    };

    void check_key(const IndexKey& key) const;
    PageGuard descend(const IndexKey& key, RowId rid, std::vector<Step>* path) const;
    std::optional<Separator> insert_into(PageGuard node, std::size_t index, const NodeCell& cell);
    void drop_node(PageId id);

    BufferPool* pool_;  // 소유하지 않는다.
    PageId root_;
    KeyType key_type_;
};

}  // namespace krql
