#include "storage/node_page.h"

#include <algorithm>
#include <stdexcept>
#include <string_view>

namespace krql {
namespace {

constexpr std::size_t kCountOffset = 20;
constexpr std::size_t kDataStartOffset = 22;
constexpr std::size_t kLinkOffset = 24;
constexpr std::size_t kKeyTypeOffset = 28;
constexpr std::size_t kLevelOffset = 29;

constexpr std::size_t kChildSize = 4;
constexpr std::size_t kRidSize = 6;
constexpr std::size_t kIntKeySize = 8;

struct Slot {
    std::size_t offset;
    std::size_t length;
};

std::size_t slot_offset(std::size_t index) {
    return kNodeSlotsOffset + index * kNodeSlotSize;
}

Slot load_slot(const Page& page, std::size_t index) {
    return {load_u16(page, slot_offset(index)), load_u16(page, slot_offset(index) + 2)};
}

void store_slot(Page& page, std::size_t index, Slot slot) {
    store_u16(page, slot_offset(index), static_cast<std::uint16_t>(slot.offset));
    store_u16(page, slot_offset(index) + 2, static_cast<std::uint16_t>(slot.length));
}

void append_integer(NodeCell& cell, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        cell.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}

void append_entry(NodeCell& cell, const IndexKey& key, RowId rid) {
    append_integer(cell, rid.page, 4);
    append_integer(cell, rid.slot, 2);
    if (const auto* integer = std::get_if<std::int64_t>(&key)) {
        append_integer(cell, static_cast<std::uint64_t>(*integer), kIntKeySize);
    } else {
        const auto& text = std::get<std::string>(key);
        cell.insert(cell.end(), text.begin(), text.end());
    }
}

std::string_view as_text(std::span<const std::uint8_t> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

std::int64_t as_integer(std::span<const std::uint8_t> bytes) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < kIntKeySize; ++i) {
        value |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
    }
    return static_cast<std::int64_t>(value);
}

}  // namespace

NodeCell make_leaf_cell(const IndexKey& key, RowId rid) {
    NodeCell cell;
    append_entry(cell, key, rid);
    return cell;
}

NodeCell make_internal_cell(PageId child, const IndexKey& key, RowId rid) {
    NodeCell cell;
    append_integer(cell, child, kChildSize);
    append_entry(cell, key, rid);
    return cell;
}

void init_node_page(Page& page, PageId id, KeyType key_type, std::uint8_t level) {
    init_common_header(page, id, level == 0 ? PageType::Leaf : PageType::Internal);
    store_u16(page, kDataStartOffset, kPageSize);
    page[kKeyTypeOffset] = static_cast<std::uint8_t>(key_type);
    page[kLevelOffset] = level;
}

// ---- 읽기 ----

NodeView::NodeView(const Page& page) : page_(page) {
    if (page_type(page) != PageType::Leaf && page_type(page) != PageType::Internal) {
        throw std::logic_error("B+Tree 노드가 아닌 페이지를 노드로 열었습니다");
    }
}

std::size_t NodeView::count() const {
    return load_u16(page_, kCountOffset);
}

KeyType NodeView::key_type() const {
    return static_cast<KeyType>(page_[kKeyTypeOffset]);
}

std::uint8_t NodeView::level() const {
    return page_[kLevelOffset];
}

PageId NodeView::link() const {
    return load_u32(page_, kLinkOffset);
}

std::size_t NodeView::rid_offset() const {
    return is_leaf() ? 0 : kChildSize;
}

std::span<const std::uint8_t> NodeView::cell(std::size_t index) const {
    const Slot slot = load_slot(page_, index);
    return std::span(page_).subspan(slot.offset, slot.length);
}

std::span<const std::uint8_t> NodeView::key_bytes(std::size_t index) const {
    return cell(index).subspan(rid_offset() + kRidSize);
}

IndexKey NodeView::key(std::size_t index) const {
    const auto bytes = key_bytes(index);
    if (key_type() == KeyType::Int) {
        return as_integer(bytes);
    }
    return std::string(as_text(bytes));
}

RowId NodeView::rid(std::size_t index) const {
    const std::size_t offset = load_slot(page_, index).offset + rid_offset();
    return {load_u32(page_, offset), load_u16(page_, offset + 4)};
}

PageId NodeView::child(std::size_t position) const {
    return position == 0 ? link() : load_u32(page_, load_slot(page_, position - 1).offset);
}

std::strong_ordering NodeView::compare(std::size_t index, const IndexKey& key, RowId rid) const {
    const auto bytes = key_bytes(index);
    const std::strong_ordering by_key =
        key_type() == KeyType::Int
            ? as_integer(bytes) <=> std::get<std::int64_t>(key)
            : as_text(bytes).compare(std::get<std::string>(key)) <=> 0;
    return by_key != 0 ? by_key : this->rid(index) <=> rid;
}

std::size_t NodeView::lower_bound(const IndexKey& key, RowId rid) const {
    std::size_t low = 0;
    std::size_t high = count();
    while (low < high) {
        const std::size_t middle = (low + high) / 2;
        if (compare(middle, key, rid) < 0) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    return low;
}

std::size_t NodeView::upper_bound(const IndexKey& key, RowId rid) const {
    const std::size_t index = lower_bound(key, rid);
    return index < count() && compare(index, key, rid) == 0 ? index + 1 : index;
}

std::size_t NodeView::free_bytes() const {
    std::size_t used = slot_offset(count());
    for (std::size_t i = 0; i < count(); ++i) {
        used += load_slot(page_, i).length;
    }
    return kPageSize - used;
}

std::string NodeView::find_problem(const Page& page) {
    const std::uint8_t type = page[kKeyTypeOffset];
    if (type != static_cast<std::uint8_t>(KeyType::Int) &&
        type != static_cast<std::uint8_t>(KeyType::String)) {
        return "알 수 없는 키 종류입니다";
    }
    const NodeView node(page);
    if (node.is_leaf() != (page_type(page) == PageType::Leaf)) {
        return "노드의 종류와 높이가 맞지 않습니다";
    }
    if (node.link() == page_id(page) || (!node.is_leaf() && node.link() == kNoPage)) {
        return "노드의 연결이 올바르지 않습니다";
    }

    const std::size_t count = node.count();
    const std::size_t data_start = load_u16(page, kDataStartOffset);
    if (data_start > kPageSize || slot_offset(count) > data_start) {
        return "슬롯과 항목 영역이 겹치거나 페이지를 벗어났습니다";
    }
    const std::size_t fixed = node.rid_offset() + kRidSize;
    std::vector<Slot> cells;
    for (std::size_t i = 0; i < count; ++i) {
        const Slot slot = load_slot(page, i);
        const bool length_ok = node.key_type() == KeyType::Int
                                   ? slot.length == fixed + kIntKeySize
                                   : slot.length >= fixed && slot.length <= fixed + kMaxKeySize;
        if (!length_ok || slot.offset < data_start || slot.offset + slot.length > kPageSize) {
            return "항목 " + std::to_string(i) + "의 위치나 길이가 올바르지 않습니다";
        }
        cells.push_back(slot);
    }
    std::sort(cells.begin(), cells.end(),
              [](const Slot& a, const Slot& b) { return a.offset < b.offset; });
    if ((cells.empty() ? kPageSize : cells.front().offset) != data_start) {
        return "항목 영역의 시작이 첫 항목의 위치와 다릅니다";
    }
    for (std::size_t i = 1; i < cells.size(); ++i) {
        if (cells[i - 1].offset + cells[i - 1].length > cells[i].offset) {
            return "항목끼리 겹칩니다";
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (!node.is_leaf() && (node.child(i + 1) == kNoPage || node.child(i + 1) == page_id(page))) {
            return "자식 번호가 올바르지 않습니다";
        }
        if (i > 0 && node.compare(i, node.key(i - 1), node.rid(i - 1)) <= 0) {
            return "항목이 정렬되어 있지 않습니다";
        }
    }
    return "";
}

// ---- 쓰기 ----

void Node::set_link(PageId link) {
    store_u32(page_, kLinkOffset, link);
}

bool Node::insert(std::size_t index, std::span<const std::uint8_t> cell) {
    const std::size_t count = this->count();
    if (free_bytes() < cell.size() + kNodeSlotSize) {
        return false;
    }
    if (load_u16(page_, kDataStartOffset) - slot_offset(count) < cell.size() + kNodeSlotSize) {
        compact();
    }
    for (std::size_t i = count; i > index; --i) {
        store_slot(page_, i, load_slot(page_, i - 1));
    }
    store_u16(page_, kCountOffset, static_cast<std::uint16_t>(count + 1));
    place(index, cell);
    return true;
}

void Node::erase(std::size_t index) {
    const std::size_t count = this->count();
    const Slot old = load_slot(page_, index);
    std::fill_n(page_.begin() + static_cast<std::ptrdiff_t>(old.offset), old.length,
                std::uint8_t{0});
    for (std::size_t i = index + 1; i < count; ++i) {
        store_slot(page_, i - 1, load_slot(page_, i));
    }
    store_slot(page_, count - 1, {0, 0});
    store_u16(page_, kCountOffset, static_cast<std::uint16_t>(count - 1));

    std::size_t data_start = kPageSize;
    for (std::size_t i = 0; i + 1 < count; ++i) {
        data_start = std::min(data_start, load_slot(page_, i).offset);
    }
    store_u16(page_, kDataStartOffset, static_cast<std::uint16_t>(data_start));
}

// 이어진 빈 공간의 끝에 항목을 쓰고 슬롯이 가리키게 한다.
void Node::place(std::size_t index, std::span<const std::uint8_t> cell) {
    const std::size_t offset = load_u16(page_, kDataStartOffset) - cell.size();
    std::copy(cell.begin(), cell.end(), page_.begin() + static_cast<std::ptrdiff_t>(offset));
    store_u16(page_, kDataStartOffset, static_cast<std::uint16_t>(offset));
    store_slot(page_, index, {offset, cell.size()});
}

void Node::compact() {
    const Page old = page_;
    const std::size_t count = this->count();
    std::fill(page_.begin() + static_cast<std::ptrdiff_t>(slot_offset(count)), page_.end(),
              std::uint8_t{0});
    store_u16(page_, kDataStartOffset, kPageSize);
    for (std::size_t i = 0; i < count; ++i) {
        const Slot slot = load_slot(old, i);
        place(i, std::span(old).subspan(slot.offset, slot.length));
    }
}

}  // namespace krql
