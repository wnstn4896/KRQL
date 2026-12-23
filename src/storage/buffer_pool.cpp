#include "storage/buffer_pool.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include "storage/storage_error.h"

namespace krql {

// ---- PageGuard ----

PageGuard::PageGuard(PageGuard&& other) noexcept
    : pool_(std::exchange(other.pool_, nullptr)), frame_(other.frame_) {}

PageGuard& PageGuard::operator=(PageGuard&& other) noexcept {
    if (this != &other) {
        release();
        pool_ = std::exchange(other.pool_, nullptr);
        frame_ = other.frame_;
    }
    return *this;
}

PageGuard::~PageGuard() {
    release();
}

void PageGuard::release() noexcept {
    if (pool_ != nullptr) {
        std::exchange(pool_, nullptr)->unpin(frame_);
    }
}

PageId PageGuard::id() const {
    return pool_->frames_[frame_].id;
}

const Page& PageGuard::page() const {
    return pool_->frames_[frame_].page;
}

Page& PageGuard::mutable_page() {
    BufferPool::Frame& frame = pool_->frames_[frame_];
    frame.dirty = true;
    return frame.page;
}

// ---- BufferPool ----

BufferPool::BufferPool(PageFile file, std::size_t capacity) : file_(std::move(file)) {
    if (capacity < kMinCapacity) {
        throw std::invalid_argument("버퍼 풀은 " + std::to_string(kMinCapacity) +
                                    "페이지 이상이어야 합니다");
    }
    frames_.resize(capacity);
    unused_.reserve(capacity);
    for (std::size_t i = capacity; i > 0; --i) {
        unused_.push_back(i - 1);
        not_evictable_.push_front(i - 1);
        frames_[i - 1].node = not_evictable_.begin();
    }
    page_count_ = header_page_count(fetch(kHeaderPageId).page());
}

PageGuard BufferPool::fetch(PageId id) {
    file_.check_running();
    if (id >= page_count_) {
        throw StorageError(StorageErrorCode::S005, page_name(id),
                           "없는 페이지입니다 (전체 " + std::to_string(page_count_) + "개)");
    }
    if (const auto found = table_.find(id); found != table_.end()) {
        ++hits_;
        return pin(found->second);
    }

    ++misses_;
    const std::size_t index = acquire_frame();
    Frame& frame = frames_[index];
    try {
        file_.read(id, frame.page);
        table_.emplace(id, index);
    } catch (...) {
        unused_.push_back(index);
        throw;
    }
    frame.id = id;
    frame.dirty = false;
    frame.pins = 1;
    return PageGuard(*this, index);
}

PageGuard BufferPool::allocate_slotted() {
    PageGuard header = fetch(kHeaderPageId);
    const PageId free_head = header_free_head(header.page());
    if (free_head != kNoPage) {
        PageGuard guard = fetch(free_head);
        const PageId next =
            page_type(guard.page()) == PageType::Free ? free_page_next(guard.page()) : free_head;
        if (next == free_head || next >= page_count_) {
            throw StorageError(StorageErrorCode::S010, page_name(free_head),
                               "빈 페이지 목록이 올바르지 않습니다");
        }
        set_header_free_head(header.mutable_page(), next);
        init_slotted_page(guard.mutable_page(), free_head);
        return guard;
    }

    if (page_count_ == std::numeric_limits<std::uint32_t>::max()) {
        throw StorageError(StorageErrorCode::S005, "데이터 파일", "페이지를 더 늘릴 수 없습니다");
    }
    const PageId id = page_count_;
    const std::size_t index = acquire_frame();
    try {
        table_.emplace(id, index);
    } catch (...) {
        unused_.push_back(index);
        throw;
    }
    Frame& frame = frames_[index];
    init_slotted_page(frame.page, id);
    frame.id = id;
    frame.dirty = true;
    frame.pins = 1;
    ++page_count_;
    set_header_page_count(header.mutable_page(), page_count_);
    return PageGuard(*this, index);
}

void BufferPool::free_page(PageId id) {
    if (id == kHeaderPageId) {
        throw std::logic_error("파일 헤더는 반환할 수 없습니다");
    }
    PageGuard header = fetch(kHeaderPageId);
    PageGuard guard = fetch(id);
    if (frames_[guard.frame_].pins != 1) {
        throw std::logic_error("쓰고 있는 페이지를 반환하려고 했습니다");
    }
    if (page_type(guard.page()) == PageType::Free) {
        throw std::logic_error("이미 반환한 페이지를 다시 반환하려고 했습니다");
    }
    init_free_page(guard.mutable_page(), id, header_free_head(header.page()));
    set_header_free_head(header.mutable_page(), id);
}

void BufferPool::flush() {
    file_.check_running();
    std::vector<Frame*> dirty;
    for (const auto& [id, index] : table_) {
        if (frames_[index].dirty) {
            dirty.push_back(&frames_[index]);
        }
    }
    std::sort(dirty.begin(), dirty.end(),
              [](const Frame* a, const Frame* b) { return a->id < b->id; });
    for (Frame* frame : dirty) {
        file_.write(frame->id, frame->page);
        // 고정된 페이지는 flush 뒤에도 고쳐질 수 있으므로 표시를 남겨 나중에 다시 쓴다.
        frame->dirty = frame->pins > 0;
    }
    file_.sync();
}

StorageMetrics BufferPool::metrics() const {
    const FileMetrics& file = file_.metrics();
    return {hits_,           misses_,     evictions_,            file.page_reads,
            file.page_writes, file.fsyncs, file.checksum_failures};
}

PageGuard BufferPool::pin(std::size_t index) {
    Frame& frame = frames_[index];
    if (frame.pins == 0) {
        not_evictable_.splice(not_evictable_.end(), lru_, frame.node);
    }
    ++frame.pins;
    return PageGuard(*this, index);
}

void BufferPool::unpin(std::size_t index) noexcept {
    Frame& frame = frames_[index];
    if (--frame.pins == 0) {
        lru_.splice(lru_.end(), not_evictable_, frame.node);
    }
}

// 쓸 수 있는 프레임을 하나 얻는다. 필요하면 가장 오래된 페이지를 내보낸다.
std::size_t BufferPool::acquire_frame() {
    if (!unused_.empty()) {
        const std::size_t index = unused_.back();
        unused_.pop_back();
        return index;
    }
    if (lru_.empty()) {
        throw StorageError(StorageErrorCode::S007, "버퍼 풀",
                           "모든 페이지(" + std::to_string(frames_.size()) +
                               "개)를 쓰고 있어 자리가 없습니다");
    }
    const std::size_t index = lru_.front();
    Frame& frame = frames_[index];
    if (frame.dirty) {
        // 실패하면 여기서 예외가 나가고, 페이지는 메모리에 그대로 남는다.
        file_.write(frame.id, frame.page);
        frame.dirty = false;
    }
    not_evictable_.splice(not_evictable_.end(), lru_, frame.node);
    table_.erase(frame.id);
    ++evictions_;
    return index;
}

}  // namespace krql
