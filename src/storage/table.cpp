#include "storage/table.h"

#include <stdexcept>
#include <string>
#include <utility>

#include "storage/directory_page.h"
#include "storage/storage_error.h"

namespace krql {
namespace {

PageGuard fetch_expecting(BufferPool& pool, PageId id, PageType type, const char* message) {
    PageGuard guard = pool.fetch(id);
    if (page_type(guard.page()) != type) {
        throw StorageError(StorageErrorCode::S010, page_name(id), message);
    }
    return guard;
}

PageGuard fetch_directory(BufferPool& pool, PageId id) {
    return fetch_expecting(pool, id, PageType::Directory, "목록 페이지가 아닙니다");
}

PageGuard fetch_rows(BufferPool& pool, PageId id) {
    return fetch_expecting(pool, id, PageType::Slotted, "행을 담는 페이지가 아닙니다");
}

std::uint16_t free_bytes_of(const PageGuard& guard) {
    return static_cast<std::uint16_t>(SlottedPageView(guard.page()).free_bytes());
}

void require_row(const PageGuard& guard, SlotId slot) {
    if (!SlottedPageView(guard.page()).read(slot)) {
        throw std::logic_error("없는 행을 수정하거나 삭제하려고 했습니다");
    }
}

}  // namespace

PageId Table::create(BufferPool& pool) {
    PageGuard guard = pool.allocate();
    init_directory_page(guard.mutable_page(), guard.id());
    return guard.id();
}

RowId Table::insert(RowBytes row) {
    check_row_size(row, "행");
    const std::size_t needed = row.size() + kSlotSize;

    PageId last = root_;
    for (PageId id = root_; id != kNoPage;) {
        PageGuard directory = fetch_directory(*pool_, id);
        const std::size_t count = directory_count(directory.page());
        for (std::size_t i = 0; i < count; ++i) {
            const DirectoryEntry entry = directory_entry(directory.page(), i);
            if (entry.free_bytes < needed) {
                continue;
            }
            PageGuard rows = fetch_rows(*pool_, entry.page);
            const auto slot = SlottedPage(rows.mutable_page()).insert(row);
            if (!slot) {
                throw StorageError(StorageErrorCode::S010, page_name(entry.page),
                                   "목록에 적힌 것보다 남은 공간이 적습니다");
            }
            set_directory_free_bytes(directory.mutable_page(), i, free_bytes_of(rows));
            return {entry.page, *slot};
        }
        last = id;
        id = directory_next(directory.page());
    }

    // 들어갈 곳이 없으므로 새 페이지를 목록의 끝에 붙인다.
    PageGuard directory = fetch_directory(*pool_, last);
    if (directory_count(directory.page()) == kMaxDirectoryEntries) {
        PageGuard added = pool_->allocate();
        init_directory_page(added.mutable_page(), added.id());
        set_directory_next(directory.mutable_page(), added.id());
        directory = std::move(added);
    }
    PageGuard rows = pool_->allocate();
    const auto slot = SlottedPage(rows.mutable_page()).insert(row);
    append_directory_entry(directory.mutable_page(), {rows.id(), free_bytes_of(rows)});
    return {rows.id(), slot.value()};
}

std::optional<std::vector<std::uint8_t>> Table::read(RowId id) const {
    const PageGuard guard = fetch_rows(*pool_, id.page);
    const auto row = SlottedPageView(guard.page()).read(id.slot);
    if (!row) {
        return std::nullopt;
    }
    return std::vector<std::uint8_t>(row->begin(), row->end());
}

RowId Table::update(RowId id, RowBytes row) {
    check_row_size(row, "행");
    {
        PageGuard rows = fetch_rows(*pool_, id.page);
        require_row(rows, id.slot);
        if (SlottedPage(rows.mutable_page()).update(id.slot, row)) {
            const std::size_t free_bytes = free_bytes_of(rows);
            set_free_bytes(id.page, free_bytes);
            return id;
        }
    }
    erase(id);
    return insert(row);
}

void Table::erase(RowId id) {
    PageGuard rows = fetch_rows(*pool_, id.page);
    require_row(rows, id.slot);
    SlottedPage(rows.mutable_page()).erase(id.slot);
    set_free_bytes(id.page, free_bytes_of(rows));
}

void Table::drop() {
    for (PageId id = root_; id != kNoPage;) {
        std::vector<PageId> pages;
        PageId next = kNoPage;
        {
            const PageGuard directory = fetch_directory(*pool_, id);
            for (std::size_t i = 0; i < directory_count(directory.page()); ++i) {
                pages.push_back(directory_entry(directory.page(), i).page);
            }
            next = directory_next(directory.page());
        }
        for (const PageId page : pages) {
            pool_->free_page(page);
        }
        pool_->free_page(id);
        id = next;
    }
}

void Table::set_free_bytes(PageId page, std::size_t free_bytes) {
    for (PageId id = root_; id != kNoPage;) {
        PageGuard directory = fetch_directory(*pool_, id);
        const std::size_t count = directory_count(directory.page());
        for (std::size_t i = 0; i < count; ++i) {
            if (directory_entry(directory.page(), i).page == page) {
                set_directory_free_bytes(directory.mutable_page(), i,
                                         static_cast<std::uint16_t>(free_bytes));
                return;
            }
        }
        id = directory_next(directory.page());
    }
    throw StorageError(StorageErrorCode::S010, page_name(page), "테이블의 목록에 없는 페이지입니다");
}

std::optional<Table::Row> Table::Cursor::next() {
    while (true) {
        if (page_) {
            const SlottedPageView rows(page_->page());
            while (slot_ < rows.slot_count()) {
                const auto slot = static_cast<SlotId>(slot_++);
                if (const auto bytes = rows.read(slot)) {
                    return Row{{page_->id(), slot}, *bytes};
                }
            }
            page_.reset();
        }
        if (directory_ == kNoPage) {
            return std::nullopt;
        }
        const PageGuard directory = fetch_directory(*pool_, directory_);
        if (entry_ < directory_count(directory.page())) {
            page_ = fetch_rows(*pool_, directory_entry(directory.page(), entry_++).page);
            slot_ = 0;
        } else {
            directory_ = directory_next(directory.page());
            entry_ = 0;
        }
    }
}

}  // namespace krql
