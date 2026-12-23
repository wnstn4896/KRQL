#include "storage/slotted_page.h"

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "storage/storage_error.h"

namespace krql {
namespace {

constexpr std::size_t kPageIdOffset = 4;
constexpr std::size_t kSlotCountOffset = 20;
constexpr std::size_t kDataStartOffset = 22;

std::size_t slot_offset(std::size_t index) {
    return kSlotArrayOffset + index * kSlotSize;
}

}  // namespace

// ---- 읽기 ----

SlottedPageView::SlottedPageView(const Page& page) : page_(page) {
    if (page_type(page) != PageType::Slotted) {
        throw std::logic_error("슬롯 페이지가 아닌 페이지를 슬롯 페이지로 열었습니다");
    }
}

std::uint16_t SlottedPageView::slot_count() const {
    return load_u16(page_, kSlotCountOffset);
}

SlottedPageView::Slot SlottedPageView::load_slot(const Page& page, std::size_t index) {
    const std::size_t offset = slot_offset(index);
    return {load_u16(page, offset), load_u16(page, offset + 2)};
}

std::uint16_t SlottedPageView::load_data_start(const Page& page) {
    return load_u16(page, kDataStartOffset);
}

std::optional<RowBytes> SlottedPageView::read(SlotId slot) const {
    if (slot >= slot_count()) {
        return std::nullopt;
    }
    const Slot found = load_slot(page_, slot);
    if (found.empty()) {
        return std::nullopt;
    }
    return RowBytes(page_).subspan(found.offset, found.length);
}

std::size_t SlottedPageView::free_bytes() const {
    const std::size_t count = slot_count();
    std::size_t used = slot_offset(count);
    for (std::size_t i = 0; i < count; ++i) {
        used += load_slot(page_, i).length;
    }
    return kPageSize - used;
}

std::size_t SlottedPageView::contiguous_free_bytes() const {
    return load_data_start(page_) - slot_offset(slot_count());
}

std::string SlottedPageView::find_problem(const Page& page) {
    const std::size_t count = load_u16(page, kSlotCountOffset);
    const std::size_t data_start = load_data_start(page);
    if (data_start > kPageSize || slot_offset(count) > data_start) {
        return "슬롯과 행 영역이 겹치거나 페이지를 벗어났습니다";
    }
    std::vector<Slot> rows;
    for (std::size_t i = 0; i < count; ++i) {
        const Slot slot = load_slot(page, i);
        if (slot.empty()) {
            if (slot.offset != 0) {
                return "비어 있는 슬롯 " + std::to_string(i) + "에 위치가 적혀 있습니다";
            }
        } else if (slot.offset < data_start || slot.offset + slot.length > kPageSize) {
            return "슬롯 " + std::to_string(i) + "의 행이 행 영역을 벗어났습니다";
        } else {
            rows.push_back(slot);
        }
    }
    std::sort(rows.begin(), rows.end(),
              [](const Slot& a, const Slot& b) { return a.offset < b.offset; });
    if ((rows.empty() ? kPageSize : rows.front().offset) != data_start) {
        return "행 영역의 시작이 첫 행의 위치와 다릅니다";
    }
    for (std::size_t i = 1; i < rows.size(); ++i) {
        if (rows[i - 1].offset + rows[i - 1].length > rows[i].offset) {
            return "행끼리 겹칩니다";
        }
    }
    return "";
}

// ---- 쓰기 ----

SlottedPage::SlottedPage(Page& page) : SlottedPageView(page), page_(page) {}

void SlottedPage::init_layout(Page& page) {
    store_u16(page, kSlotCountOffset, 0);
    store_u16(page, kDataStartOffset, kPageSize);
}

std::optional<SlotId> SlottedPage::insert(RowBytes row) {
    check_row_size(row);
    const std::size_t count = slot_count();
    std::size_t slot = 0;
    while (slot < count && !load_slot(page_, slot).empty()) {
        ++slot;
    }
    const bool new_slot = slot == count;
    const std::size_t needed = row.size() + (new_slot ? kSlotSize : 0);
    if (free_bytes() < needed) {
        return std::nullopt;
    }

    const auto id = static_cast<SlotId>(slot);
    if (contiguous_free_bytes() >= needed) {
        if (new_slot) {
            store_u16(page_, kSlotCountOffset, static_cast<std::uint16_t>(count + 1));
        }
        place(id, row);
    } else {
        // row가 이 페이지를 가리키고 있어도 안전하도록 복사해 둔다.
        const std::vector<std::uint8_t> copy(row.begin(), row.end());
        compact();
        if (new_slot) {
            store_u16(page_, kSlotCountOffset, static_cast<std::uint16_t>(count + 1));
        }
        place(id, copy);
    }
    return id;
}

bool SlottedPage::update(SlotId slot, RowBytes row) {
    check_row_size(row);
    const Slot old = require_row(slot);
    if (row.size() > old.length && free_bytes() + old.length < row.size()) {
        return false;
    }

    const std::vector<std::uint8_t> copy(row.begin(), row.end());
    if (copy.size() <= old.length) {
        const auto begin = page_.begin() + old.offset;
        std::copy(copy.begin(), copy.end(), begin);
        std::fill(begin + static_cast<std::ptrdiff_t>(copy.size()), begin + old.length,
                  std::uint8_t{0});
        store_slot(slot, {old.offset, static_cast<std::uint16_t>(copy.size())});
        return true;
    }
    clear(slot);
    if (contiguous_free_bytes() < copy.size()) {
        compact();
    }
    place(slot, copy);
    return true;
}

void SlottedPage::erase(SlotId slot) {
    require_row(slot);
    clear(slot);
}

void SlottedPage::check_row_size(RowBytes row) const {
    if (row.empty() || row.size() > kMaxRowSize) {
        throw StorageError(StorageErrorCode::S008, page_name(load_u32(page_, kPageIdOffset)),
                           "행은 1~" + std::to_string(kMaxRowSize) + "바이트여야 합니다 (현재 " +
                               std::to_string(row.size()) + ")");
    }
}

SlottedPageView::Slot SlottedPage::require_row(SlotId slot) const {
    if (!read(slot)) {
        throw std::logic_error("행이 없는 슬롯을 수정하거나 삭제하려고 했습니다");
    }
    return load_slot(page_, slot);
}

void SlottedPage::store_slot(std::size_t index, Slot slot) {
    const std::size_t offset = slot_offset(index);
    store_u16(page_, offset, slot.offset);
    store_u16(page_, offset + 2, slot.length);
}

// 이어진 빈 공간의 끝에 행을 쓴다. 공간이 충분한지는 부르는 쪽이 확인한다.
void SlottedPage::place(SlotId slot, RowBytes row) {
    const std::size_t offset = load_data_start(page_) - row.size();
    std::copy(row.begin(), row.end(), page_.begin() + static_cast<std::ptrdiff_t>(offset));
    store_u16(page_, kDataStartOffset, static_cast<std::uint16_t>(offset));
    store_slot(slot, {static_cast<std::uint16_t>(offset), static_cast<std::uint16_t>(row.size())});
}

// 행을 0으로 지우고 슬롯을 비운 뒤 행 영역의 시작을 다시 구한다.
void SlottedPage::clear(SlotId slot) {
    const Slot old = load_slot(page_, slot);
    std::fill_n(page_.begin() + old.offset, old.length, std::uint8_t{0});
    store_slot(slot, {0, 0});

    std::size_t data_start = kPageSize;
    for (std::size_t i = 0; i < slot_count(); ++i) {
        const Slot other = load_slot(page_, i);
        if (!other.empty()) {
            data_start = std::min<std::size_t>(data_start, other.offset);
        }
    }
    store_u16(page_, kDataStartOffset, static_cast<std::uint16_t>(data_start));
}

// 행을 페이지 끝으로 모아 빈 공간을 하나로 잇는다. 슬롯 번호는 바뀌지 않는다.
void SlottedPage::compact() {
    const Page old = page_;
    const std::size_t count = slot_count();
    std::fill(page_.begin() + static_cast<std::ptrdiff_t>(slot_offset(count)), page_.end(),
              std::uint8_t{0});
    store_u16(page_, kDataStartOffset, kPageSize);
    for (std::size_t i = 0; i < count; ++i) {
        const Slot slot = load_slot(old, i);
        if (!slot.empty()) {
            place(static_cast<SlotId>(i), RowBytes(old).subspan(slot.offset, slot.length));
        }
    }
}

}  // namespace krql
