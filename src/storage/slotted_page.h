#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "storage/page.h"
#include "storage/row_id.h"

namespace krql {

using RowBytes = std::span<const std::uint8_t>;

constexpr std::size_t kSlotArrayOffset = 24;
constexpr std::size_t kSlotSize = 4;
constexpr std::size_t kMaxRowSize = kPageSize - kSlotArrayOffset - kSlotSize;

// 행이 비었거나 kMaxRowSize보다 길면 S008을 던진다. target은 오류에 적을 대상이다.
void check_row_size(RowBytes row, const std::string& target);

// 슬롯 페이지를 읽기만 한다. 페이지를 복사하지 않고 가리키므로 페이지보다 오래 쓰면 안 된다.
class SlottedPageView {
public:
    // 슬롯 페이지가 아니면 std::logic_error를 던진다.
    explicit SlottedPageView(const Page& page);

    // 비어 있는 슬롯도 센다.
    std::uint16_t slot_count() const;

    // 행이 없으면 nullopt. 돌려준 범위는 페이지를 고치기 전까지만 유효하다.
    std::optional<RowBytes> read(SlotId slot) const;

    // 슬롯과 행을 뺀 나머지 바이트. 이어져 있지 않을 수 있다.
    std::size_t free_bytes() const;

    // 구조가 올바르면 빈 문자열, 아니면 문제를 설명한다. 디스크에서 읽은 뒤에 쓴다.
    static std::string find_problem(const Page& page);

protected:
    struct Slot {
        std::uint16_t offset;
        std::uint16_t length;
        bool empty() const { return length == 0; }
    };

    static Slot load_slot(const Page& page, std::size_t index);
    static std::uint16_t load_data_start(const Page& page);
    std::size_t contiguous_free_bytes() const;

private:
    const Page& page_;
};

// 슬롯 페이지를 고친다.
class SlottedPage : public SlottedPageView {
public:
    explicit SlottedPage(Page& page);

    // 행을 넣고 슬롯 번호를 돌려준다. 공간이 없으면 페이지를 바꾸지 않고 nullopt를 돌려준다.
    // 행이 비었거나 kMaxRowSize보다 길면 S008을 던진다.
    std::optional<SlotId> insert(RowBytes row);

    // 슬롯 번호를 유지하며 행을 바꾼다. 공간이 없으면 페이지를 바꾸지 않고 false를 돌려준다.
    // 행이 없는 슬롯이면 std::logic_error, 길이가 잘못되면 S008을 던진다.
    [[nodiscard]] bool update(SlotId slot, RowBytes row);

    // 행이 없는 슬롯이면 std::logic_error를 던진다.
    void erase(SlotId slot);

    // 공통 헤더 뒤의 슬롯 헤더를 빈 상태로 만든다.
    static void init_layout(Page& page);

private:
    Slot require_row(SlotId slot) const;
    void store_slot(std::size_t index, Slot slot);
    void place(SlotId slot, RowBytes row);
    void clear(SlotId slot);
    void compact();

    Page& page_;
};

}  // namespace krql
