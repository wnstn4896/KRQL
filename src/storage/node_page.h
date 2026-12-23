#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "storage/page.h"
#include "storage/row_id.h"

namespace krql {

enum class KeyType : std::uint8_t {
    Int = 1,
    String = 2,
};

// 문자열은 부호 없는 바이트 순서로 비교한다. 완성형 한글에서는 가나다순과 같다.
using IndexKey = std::variant<std::int64_t, std::string>;

constexpr std::size_t kMaxKeySize = 2000;
constexpr std::size_t kNodeSlotsOffset = 32;
constexpr std::size_t kNodeSlotSize = 4;

using NodeCell = std::vector<std::uint8_t>;

NodeCell make_leaf_cell(const IndexKey& key, RowId rid);
NodeCell make_internal_cell(PageId child, const IndexKey& key, RowId rid);

void init_node_page(Page& page, PageId id, KeyType key_type, std::uint8_t level);

// B+Tree 노드를 읽기만 한다. 페이지보다 오래 쓰면 안 된다.
class NodeView {
public:
    // 노드가 아니면 std::logic_error를 던진다.
    explicit NodeView(const Page& page);

    std::size_t count() const;
    KeyType key_type() const;
    std::uint8_t level() const;
    bool is_leaf() const { return level() == 0; }

    // 리프: 다음 리프. 내부: 맨 왼쪽 자식.
    PageId link() const;

    IndexKey key(std::size_t index) const;
    RowId rid(std::size_t index) const;

    // 내부 노드에서 position번째 자식. 0은 맨 왼쪽 자식이고, i는 i-1번 항목의 자식이다.
    PageId child(std::size_t position) const;

    std::span<const std::uint8_t> cell(std::size_t index) const;

    // (키, RID)가 (key, rid) 이상인 / 보다 큰 첫 항목의 번호. 없으면 count()
    std::size_t lower_bound(const IndexKey& key, RowId rid) const;
    std::size_t upper_bound(const IndexKey& key, RowId rid) const;

    // index번 항목을 (key, rid)와 비교한다.
    std::strong_ordering compare(std::size_t index, const IndexKey& key, RowId rid) const;

    std::size_t free_bytes() const;

    static std::string find_problem(const Page& page);

private:
    std::size_t rid_offset() const;
    std::span<const std::uint8_t> key_bytes(std::size_t index) const;

    const Page& page_;
};

// B+Tree 노드를 고친다.
class Node : public NodeView {
public:
    explicit Node(Page& page) : NodeView(page), page_(page) {}

    void set_link(PageId link);

    // index번 자리에 항목을 끼워 넣는다. 공간이 없으면 바꾸지 않고 false를 돌려준다.
    [[nodiscard]] bool insert(std::size_t index, std::span<const std::uint8_t> cell);

    void erase(std::size_t index);

private:
    void place(std::size_t index, std::span<const std::uint8_t> cell);
    void compact();

    Page& page_;
};

}  // namespace krql
