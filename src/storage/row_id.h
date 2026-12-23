#pragma once

#include <compare>
#include <cstdint>

#include "storage/page.h"

namespace krql {

using SlotId = std::uint16_t;

// 행의 위치. 페이지 번호, 슬롯 번호 순으로 비교한다.
struct RowId {
    PageId page = 0;
    SlotId slot = 0;

    auto operator<=>(const RowId&) const = default;
};

}  // namespace krql
