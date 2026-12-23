#include "storage/btree.h"

#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include "storage/storage_error.h"

namespace krql {
namespace {

constexpr RowId kMinRowId{0, 0};
constexpr RowId kMaxRowId{std::numeric_limits<PageId>::max(), std::numeric_limits<SlotId>::max()};

[[noreturn]] void throw_broken(PageId id, const std::string& message) {
    throw StorageError(StorageErrorCode::S010, page_name(id), message);
}

PageGuard fetch_node(BufferPool& pool, PageId id, KeyType key_type) {
    PageGuard guard = pool.fetch(id);
    const PageType type = page_type(guard.page());
    if (type != PageType::Leaf && type != PageType::Internal) {
        throw_broken(id, "B+Tree 노드가 아닙니다");
    }
    if (NodeView(guard.page()).key_type() != key_type) {
        throw_broken(id, "노드의 키 종류가 트리와 다릅니다");
    }
    return guard;
}

PageGuard fetch_child(BufferPool& pool, const NodeView& parent, std::size_t position) {
    const PageId id = parent.child(position);
    PageGuard guard = fetch_node(pool, id, parent.key_type());
    if (NodeView(guard.page()).level() + 1 != parent.level()) {
        throw_broken(id, "노드의 높이가 부모와 맞지 않습니다");
    }
    return guard;
}

// 부르는 쪽이 공간을 확인했으므로 실패하면 버그다.
void append(Node& node, const NodeCell& cell) {
    if (!node.insert(node.count(), cell)) {
        throw std::logic_error("나눈 노드에 항목이 들어가지 않습니다");
    }
}

// 두 노드의 바이트 수가 가장 비슷해지는 위치. 왼쪽은 [0, 위치)다.
// 내부 노드에서는 그 위치의 항목이 부모로 올라가므로 오른쪽에 하나를 더 남긴다.
std::size_t choose_split(const std::vector<NodeCell>& cells, bool leaf) {
    std::size_t total = 0;
    for (const NodeCell& cell : cells) {
        total += cell.size() + kNodeSlotSize;
    }
    const std::size_t last = leaf ? cells.size() - 1 : cells.size() - 2;
    std::size_t best = 1;
    std::size_t best_difference = std::numeric_limits<std::size_t>::max();
    std::size_t left = 0;
    for (std::size_t i = 1; i <= last; ++i) {
        left += cells[i - 1].size() + kNodeSlotSize;
        const std::size_t right = total - left - (leaf ? 0 : cells[i].size() + kNodeSlotSize);
        const std::size_t difference = left > right ? left - right : right - left;
        if (difference < best_difference) {
            best = i;
            best_difference = difference;
        }
    }
    return best;
}

}  // namespace

PageId BTree::create(BufferPool& pool, KeyType key_type) {
    PageGuard guard = pool.allocate();
    init_node_page(guard.mutable_page(), guard.id(), key_type, 0);
    return guard.id();
}

BTree::BTree(BufferPool& pool, PageId root) : pool_(&pool), root_(root) {
    const PageGuard guard = pool.fetch(root);
    const PageType type = page_type(guard.page());
    if (type != PageType::Leaf && type != PageType::Internal) {
        throw_broken(root, "B+Tree 노드가 아닙니다");
    }
    key_type_ = NodeView(guard.page()).key_type();
}

void BTree::check_key(const IndexKey& key) const {
    if (std::holds_alternative<std::int64_t>(key) != (key_type_ == KeyType::Int)) {
        throw std::logic_error("인덱스와 종류가 다른 키입니다");
    }
}

// (key, rid)가 있어야 할 리프를 찾는다.
PageGuard BTree::descend(const IndexKey& key, RowId rid, std::vector<Step>* path) const {
    PageGuard guard = fetch_node(*pool_, root_, key_type_);
    while (true) {
        const NodeView node(guard.page());
        if (node.is_leaf()) {
            return guard;
        }
        const std::size_t position = node.upper_bound(key, rid);
        if (path != nullptr) {
            path->push_back({guard.id(), position});
        }
        guard = fetch_child(*pool_, node, position);
    }
}

void BTree::insert(const IndexKey& key, RowId rid) {
    check_key(key);
    if (const auto* text = std::get_if<std::string>(&key);
        text != nullptr && text->size() > kMaxKeySize) {
        throw std::logic_error("인덱스 키가 너무 깁니다");
    }
    std::vector<Step> path;
    std::optional<Separator> separator;
    {
        PageGuard leaf = descend(key, rid, &path);
        const NodeView node(leaf.page());
        const std::size_t index = node.lower_bound(key, rid);
        if (index < node.count() && node.compare(index, key, rid) == 0) {
            throw std::logic_error("이미 있는 인덱스 항목입니다");
        }
        separator = insert_into(std::move(leaf), index, make_leaf_cell(key, rid));
    }
    // 노드가 나뉘었으면 새 노드의 첫 항목을 부모에 올린다. 부모도 가득 차면 되풀이한다.
    while (separator) {
        const Step step = path.back();
        path.pop_back();
        separator = insert_into(fetch_node(*pool_, step.page, key_type_), step.position,
                                make_internal_cell(separator->right, separator->key,
                                                   separator->rid));
    }
}

// 노드에 항목을 넣는다. 나뉘었고 루트가 아니면 부모에 올릴 항목을 돌려준다.
std::optional<BTree::Separator> BTree::insert_into(PageGuard guard, std::size_t index,
                                                   const NodeCell& cell) {
    Node node(guard.mutable_page());
    if (node.insert(index, cell)) {
        return std::nullopt;
    }

    const bool leaf = node.is_leaf();
    const std::uint8_t level = node.level();
    const PageId old_link = node.link();
    std::vector<NodeCell> cells;
    for (std::size_t i = 0; i < node.count(); ++i) {
        const auto bytes = node.cell(i);
        cells.emplace_back(bytes.begin(), bytes.end());
    }
    cells.insert(cells.begin() + static_cast<std::ptrdiff_t>(index), cell);
    const std::size_t split = choose_split(cells, leaf);

    PageGuard right_guard = pool_->allocate();
    init_node_page(right_guard.mutable_page(), right_guard.id(), key_type_, level);
    Node right(right_guard.mutable_page());
    for (std::size_t i = split; i < cells.size(); ++i) {
        append(right, cells[i]);
    }
    Separator separator{right.key(0), right.rid(0), right_guard.id()};
    if (leaf) {
        right.set_link(old_link);
    } else {
        // 첫 항목은 부모로 올라가고, 그 자식이 오른쪽 노드의 맨 왼쪽 자식이 된다.
        right.set_link(right.child(1));
        right.erase(0);
    }

    // 루트의 번호를 유지하기 위해, 루트가 나뉠 때는 왼쪽 절반도 새 페이지로 옮긴다.
    const bool is_root = guard.id() == root_;
    std::optional<PageGuard> moved;
    if (is_root) {
        moved = pool_->allocate();
    }
    PageGuard& left_guard = is_root ? *moved : guard;
    init_node_page(left_guard.mutable_page(), left_guard.id(), key_type_, level);
    Node left(left_guard.mutable_page());
    left.set_link(leaf ? right_guard.id() : old_link);
    for (std::size_t i = 0; i < split; ++i) {
        append(left, cells[i]);
    }
    if (!is_root) {
        return separator;
    }

    init_node_page(guard.mutable_page(), root_, key_type_, static_cast<std::uint8_t>(level + 1));
    Node root(guard.mutable_page());
    root.set_link(left_guard.id());
    append(root, make_internal_cell(separator.right, separator.key, separator.rid));
    return std::nullopt;
}

void BTree::erase(const IndexKey& key, RowId rid) {
    check_key(key);
    PageGuard leaf = descend(key, rid, nullptr);
    const NodeView node(leaf.page());
    const std::size_t index = node.lower_bound(key, rid);
    if (index == node.count() || node.compare(index, key, rid) != 0) {
        throw std::logic_error("없는 인덱스 항목을 지우려고 했습니다");
    }
    Node(leaf.mutable_page()).erase(index);
}

void BTree::drop() {
    drop_node(root_);
}

// 재귀의 깊이는 트리의 높이와 같다.
void BTree::drop_node(PageId id) {
    std::vector<PageId> children;
    {
        const PageGuard guard = fetch_node(*pool_, id, key_type_);
        const NodeView node(guard.page());
        if (!node.is_leaf()) {
            for (std::size_t i = 0; i <= node.count(); ++i) {
                children.push_back(node.child(i));
            }
        }
    }
    for (const PageId child : children) {
        drop_node(child);
    }
    pool_->free_page(id);
}

BTreeStats BTree::inspect() const {
    BTreeStats stats;
    PageId expected_leaf = kNoPage;  // 앞 리프가 가리킨 다음 리프

    // 자식이 부모의 구분 항목 사이에 있는지 확인하며 왼쪽부터 내려간다.
    // 페이지를 붙잡은 채 재귀하지 않도록 필요한 값을 복사해 둔다.
    const auto visit = [&](const auto& self, PageId id, int parent_level,
                           const std::optional<IndexEntry>& low,
                           const std::optional<IndexEntry>& high) -> void {
        std::vector<PageId> children;
        std::vector<IndexEntry> entries;
        std::uint8_t level = 0;
        {
            const PageGuard guard = fetch_node(*pool_, id, key_type_);
            const NodeView node(guard.page());
            level = node.level();
            if (parent_level >= 0 && level + 1 != parent_level) {
                throw_broken(id, "노드의 높이가 부모와 맞지 않습니다");
            }
            const std::size_t count = node.count();
            if (count > 0 && ((low && node.compare(0, low->key, low->rid) < 0) ||
                              (high && node.compare(count - 1, high->key, high->rid) >= 0))) {
                throw_broken(id, "부모가 정한 범위를 벗어난 항목이 있습니다");
            }
            if (node.is_leaf()) {
                if (stats.leaf_pages > 0 && expected_leaf != id) {
                    throw_broken(id, "앞 리프와 연결되어 있지 않습니다");
                }
                expected_leaf = node.link();
                ++stats.leaf_pages;
                stats.entries += count;
                return;
            }
            ++stats.internal_pages;
            for (std::size_t i = 0; i < count; ++i) {
                entries.push_back({node.key(i), node.rid(i)});
            }
            for (std::size_t i = 0; i <= count; ++i) {
                children.push_back(node.child(i));
            }
        }
        for (std::size_t i = 0; i < children.size(); ++i) {
            self(self, children[i], level, i == 0 ? low : std::optional(entries[i - 1]),
                 i == entries.size() ? high : std::optional(entries[i]));
        }
    };

    stats.height = NodeView(fetch_node(*pool_, root_, key_type_).page()).level() + 1U;
    visit(visit, root_, -1, std::nullopt, std::nullopt);
    if (expected_leaf != kNoPage) {
        throw_broken(expected_leaf, "마지막 리프 뒤에 연결이 남아 있습니다");
    }
    return stats;
}

// ---- 범위 검색 ----

BTree::Cursor BTree::search(KeyRange range) const {
    for (const auto* bound : {&range.lower, &range.upper}) {
        if (*bound) {
            check_key((*bound)->key);
        }
    }
    return {*this, std::move(range)};
}

BTree::Cursor::Cursor(const BTree& tree, KeyRange range)
    : pool_(tree.pool_), key_type_(tree.key_type_), upper_(std::move(range.upper)) {
    if (range.lower) {
        // 포함이면 같은 키의 맨 앞, 제외면 같은 키의 맨 뒤에서 시작한다.
        const RowId rid = range.lower->inclusive ? kMinRowId : kMaxRowId;
        leaf_ = tree.descend(range.lower->key, rid, nullptr);
        index_ = NodeView(leaf_->page()).upper_bound(range.lower->key, rid);
        return;
    }
    leaf_ = fetch_node(*pool_, tree.root_, key_type_);
    while (!NodeView(leaf_->page()).is_leaf()) {
        leaf_ = fetch_child(*pool_, NodeView(leaf_->page()), 0);
    }
}

std::optional<IndexEntry> BTree::Cursor::next() {
    while (leaf_) {
        const NodeView node(leaf_->page());
        if (index_ < node.count()) {
            if (upper_) {
                const RowId rid = upper_->inclusive ? kMaxRowId : kMinRowId;
                if (node.compare(index_, upper_->key, rid) > 0) {
                    leaf_.reset();
                    return std::nullopt;
                }
            }
            IndexEntry entry{node.key(index_), node.rid(index_)};
            ++index_;
            return entry;
        }
        const PageId next = node.link();
        index_ = 0;
        if (next == kNoPage) {
            leaf_.reset();
        } else {
            leaf_ = fetch_node(*pool_, next, key_type_);
            if (!NodeView(leaf_->page()).is_leaf()) {
                throw_broken(next, "리프가 리프가 아닌 노드를 가리킵니다");
            }
        }
    }
    return std::nullopt;
}

}  // namespace krql
