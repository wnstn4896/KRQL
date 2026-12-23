#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "storage/buffer_pool.h"
#include "storage/page.h"
#include "storage/row_id.h"
#include "storage/slotted_page.h"

namespace krql {

// 순서 없이 행을 담는 테이블. 첫 목록 페이지의 번호로 구분하며 이 번호는 바뀌지 않는다.
// 행은 바이트 묶음으로만 다룬다. BufferPool보다 오래 쓰면 안 된다.
class Table {
public:
    // 빈 테이블을 만들고 첫 목록 페이지의 번호를 돌려준다.
    static PageId create(BufferPool& pool);

    Table(BufferPool& pool, PageId root) : pool_(&pool), root_(root) {}

    // 행이 비었거나 kMaxRowSize보다 길면 S008을 던지고 아무것도 바꾸지 않는다.
    RowId insert(RowBytes row);

    // 행이 없으면 nullopt
    std::optional<std::vector<std::uint8_t>> read(RowId id) const;

    // 행을 바꾸고 새 위치를 돌려준다. 같은 페이지에 들어가면 위치는 그대로다.
    // 행이 없으면 std::logic_error를 던진다.
    RowId update(RowId id, RowBytes row);

    // 행이 없으면 std::logic_error를 던진다.
    void erase(RowId id);

    // 테이블이 쓰던 페이지를 모두 반환한다. 이후에는 이 객체를 쓸 수 없다.
    void drop();

    struct Row {
        RowId id;
        RowBytes bytes;  // 다음 next()를 부르기 전까지만 유효하다.
    };

    // 모든 행을 읽는다. 읽는 동안 테이블을 고치면 안 된다.
    class Cursor {
    public:
        std::optional<Row> next();

    private:
        friend class Table;
        Cursor(BufferPool& pool, PageId root) : pool_(&pool), directory_(root) {}

        BufferPool* pool_;
        PageId directory_;       // 다 읽었으면 kNoPage
        std::size_t entry_ = 0;  // 다음에 읽을 항목
        std::optional<PageGuard> page_;
        std::size_t slot_ = 0;
    };

    Cursor scan() const { return {*pool_, root_}; }

private:
    void set_free_bytes(PageId page, std::size_t free_bytes);

    BufferPool* pool_;  // 소유하지 않는다.
    PageId root_;
};

}  // namespace krql
