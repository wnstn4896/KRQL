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
    if (pool_->log_ != nullptr && !frame.before) {
        frame.before = std::make_unique<Page>(frame.page);
    }
    frame.dirty = true;
    return frame.page;
}

Page& PageGuard::mutable_logged_page() {
    BufferPool::Frame& frame = pool_->frames_[frame_];
    if (frame.before) {
        throw std::logic_error("기록하지 않은 변경이 있는 페이지에 기록된 변경을 적용하려고 했습니다");
    }
    frame.dirty = true;
    return frame.page;
}

// ---- BufferPool ----

namespace {

template <typename Frame>
void sort_by_id(std::vector<Frame*>& frames) {
    std::sort(frames.begin(), frames.end(),
              [](const Frame* a, const Frame* b) { return a->id < b->id; });
}

}  // namespace

BufferPool::BufferPool(PageFile file, std::size_t capacity, PageLog* log)
    : BufferPool(Unread{}, std::move(file), capacity, log) {
    reload_header();
}

std::unique_ptr<BufferPool> BufferPool::open_for_recovery(PageFile file, std::size_t capacity,
                                                          PageLog& log) {
    return std::unique_ptr<BufferPool>(new BufferPool(Unread{}, std::move(file), capacity, &log));
}

BufferPool::BufferPool(Unread, PageFile file, std::size_t capacity, PageLog* log)
    : file_(std::move(file)), log_(log) {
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
}

void BufferPool::check_running() const {
    file_.check_running();
    if (log_ != nullptr) {
        log_->check_running();
    }
}

PageGuard BufferPool::fetch(PageId id) {
    check_running();
    if (id >= page_count_) {
        throw StorageError(StorageErrorCode::S005, page_name(id),
                           "없는 페이지입니다 (전체 " + std::to_string(page_count_) + "개)");
    }
    return load(id);
}

std::optional<PageGuard> BufferPool::try_fetch(PageId id) {
    check_running();
    try {
        return load(id);
    } catch (const StorageError& error) {
        switch (error.code()) {
            case StorageErrorCode::S003:
            case StorageErrorCode::S004:
            case StorageErrorCode::S005:
            case StorageErrorCode::S010: return std::nullopt;
            default: throw;
        }
    }
}

PageGuard BufferPool::load(PageId id) {
    if (const auto found = table_.find(id); found != table_.end()) {
        ++hits_;
        return pin(found->second);
    }

    ++misses_;
    const std::size_t index = acquire_frame();
    Frame& frame = frames_[index];
    try {
        file_.read(id, frame.page);
        if (log_ != nullptr && page_lsn(frame.page) > log_->end_lsn()) {
            throw StorageError(StorageErrorCode::S012, page_name(id),
                               "WAL보다 나중의 변경이 들어 있습니다 (페이지 LSN " +
                                   std::to_string(page_lsn(frame.page)) + ", WAL의 끝 " +
                                   std::to_string(log_->end_lsn()) + ")");
        }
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

PageGuard BufferPool::fetch_blank(PageId id) {
    check_running();
    if (const auto found = table_.find(id); found != table_.end()) {
        PageGuard guard = pin(found->second);
        frames_[found->second].page.fill(0);
        return guard;
    }
    const std::size_t index = acquire_frame();
    try {
        table_.emplace(id, index);
    } catch (...) {
        unused_.push_back(index);
        throw;
    }
    Frame& frame = frames_[index];
    frame.page.fill(0);
    frame.id = id;
    frame.dirty = false;
    frame.pins = 1;
    return PageGuard(*this, index);
}

PageGuard BufferPool::allocate() {
    PageGuard header = fetch(kHeaderPageId);
    const PageId free_head = header_free_head(header.page());
    if (free_head != kNoPage) {
        PageGuard guard = fetch(free_head);
        const PageId next =
            page_type(guard.page()) == PageType::Free ? free_page_next(guard.page()) : free_head;
        if (next == free_head || next >= page_count_ ||
            (next == kNoPage) != (free_count_ == 1)) {
            throw StorageError(StorageErrorCode::S010, page_name(free_head),
                               "빈 페이지 목록이 올바르지 않습니다");
        }
        Page& header_page = header.mutable_page();
        set_header_free_head(header_page, next);
        set_header_free_count(header_page, --free_count_);
        init_slotted_page(guard.mutable_page(), free_head);
        return guard;
    }

    if (page_count_ == std::numeric_limits<std::uint32_t>::max()) {
        throw StorageError(StorageErrorCode::S005, "데이터 파일", "페이지를 더 늘릴 수 없습니다");
    }
    const PageId id = page_count_;
    PageGuard guard = fetch_blank(id);
    init_slotted_page(guard.mutable_page(), id);
    ++page_count_;
    set_header_page_count(header.mutable_page(), page_count_);
    return guard;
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
    Page& header_page = header.mutable_page();
    set_header_free_head(header_page, id);
    set_header_free_count(header_page, ++free_count_);
}

void BufferPool::flush() {
    check_running();
    if (!changed_frames().empty()) {
        throw std::logic_error("기록하지 않은 변경이 있는데 데이터 파일에 쓰려고 했습니다");
    }
    std::vector<Frame*> dirty;
    for (const auto& [id, index] : table_) {
        if (frames_[index].dirty) {
            dirty.push_back(&frames_[index]);
        }
    }
    sort_by_id(dirty);
    for (Frame* frame : dirty) {
        write_frame(*frame);
        // 고정된 페이지는 flush 뒤에도 고쳐질 수 있으므로 표시를 남겨 나중에 다시 쓴다.
        frame->dirty = frame->pins > 0;
    }
    file_.sync();
}

// WAL 규칙: 페이지를 쓰기 전에 그 페이지의 변경 기록이 디스크에 있어야 한다.
void BufferPool::write_frame(Frame& frame) {
    if (log_ != nullptr) {
        log_->make_durable(page_lsn(frame.page));
    }
    file_.write(frame.id, frame.page);
}

std::vector<BufferPool::Frame*> BufferPool::changed_frames() {
    std::vector<Frame*> changed;
    for (const auto& [id, index] : table_) {
        if (frames_[index].before) {
            changed.push_back(&frames_[index]);
        }
    }
    sort_by_id(changed);
    return changed;
}

void BufferPool::log_frames(const std::vector<Frame*>& frames) {
    for (Frame* frame : frames) {
        set_page_lsn(frame->page, log_->log_change(frame->id, *frame->before, frame->page));
        frame->before.reset();
    }
}

void BufferPool::log_changes() {
    check_running();
    const std::vector<Frame*> changed = changed_frames();
    for (const Frame* frame : changed) {
        if (frame->pins > 0) {
            throw std::logic_error("고치고 있는 페이지를 기록하려고 했습니다");
        }
    }
    log_frames(changed);
}

void BufferPool::discard_changes() {
    for (Frame* frame : changed_frames()) {
        if (frame->pins > 0) {
            throw std::logic_error("고치고 있는 페이지를 되돌리려고 했습니다");
        }
        frame->page = *frame->before;
        frame->before.reset();
    }
}

void BufferPool::reload_header() {
    page_count_ = std::max(page_count_, 1U);  // 0번 페이지는 항상 있다.
    {
        const PageGuard header = fetch(kHeaderPageId);
        page_count_ = header_page_count(header.page());
        free_count_ = header_free_count(header.page());
    }
    for (auto entry = table_.begin(); entry != table_.end();) {
        const std::size_t index = entry->second;
        Frame& frame = frames_[index];
        if (frame.id < page_count_) {
            ++entry;
            continue;
        }
        if (frame.pins > 0) {
            throw std::logic_error("없어진 페이지를 쓰고 있습니다");
        }
        frame.dirty = false;
        not_evictable_.splice(not_evictable_.end(), lru_, frame.node);
        entry = table_.erase(entry);
        unused_.push_back(index);
    }
}

StorageMetrics BufferPool::metrics() const {
    const FileMetrics& file = file_.metrics();
    return {hits_,           misses_,     evictions_,            file.page_reads,
            file.page_writes, file.fsyncs, file.checksum_failures};
}

BufferPoolState BufferPool::state() const {
    const auto dirty = std::count_if(table_.begin(), table_.end(),
                                     [this](const auto& e) { return frames_[e.second].dirty; });
    return {frames_.size(), table_.size(), static_cast<std::size_t>(dirty), page_count_,
            free_count_};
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
        if (frame.before) {
            // 지금까지 바뀐 페이지를 함께 기록해 두면 다음 페이지를 내보낼 때 fsync가 필요 없다.
            std::vector<Frame*> changed = changed_frames();
            std::erase_if(changed, [](const Frame* f) { return f->pins > 0; });
            log_frames(changed);
        }
        write_frame(frame);
        frame.dirty = false;
    }
    not_evictable_.splice(not_evictable_.end(), lru_, frame.node);
    table_.erase(frame.id);
    ++evictions_;
    return index;
}

}  // namespace krql
