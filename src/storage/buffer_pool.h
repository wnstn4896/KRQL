#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <unordered_map>
#include <vector>

#include "storage/page.h"
#include "storage/page_file.h"

namespace krql {

class BufferPool;

// 고정(pin)된 페이지 하나. 사라질 때 고정이 풀린다. BufferPool보다 오래 살아 있으면 안 된다.
class PageGuard {
public:
    PageGuard(PageGuard&& other) noexcept;
    PageGuard& operator=(PageGuard&& other) noexcept;
    PageGuard(const PageGuard&) = delete;
    PageGuard& operator=(const PageGuard&) = delete;
    ~PageGuard();

    PageId id() const;
    const Page& page() const;

    // 고칠 때만 부른다. 부르는 순간 바뀐 페이지로 표시한다.
    Page& mutable_page();

private:
    friend class BufferPool;
    PageGuard(BufferPool& pool, std::size_t frame) : pool_(&pool), frame_(frame) {}
    void release() noexcept;

    BufferPool* pool_;  // 소유하지 않는다. 옮겨진 뒤에는 nullptr다.
    std::size_t frame_;
};

struct StorageMetrics {
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t evictions = 0;
    std::uint64_t page_reads = 0;
    std::uint64_t page_writes = 0;
    std::uint64_t fsyncs = 0;
    std::uint64_t checksum_failures = 0;
};

// 페이지를 메모리에 두고 LRU로 교체한다. 페이지 할당과 반환도 맡는다.
//
// 소멸자는 파일에 쓰지 않는다. 쓰기 실패를 알릴 방법이 없기 때문이다.
// 정상 종료할 때는 flush()를 직접 불러야 한다.
class BufferPool {
public:
    static constexpr std::size_t kDefaultCapacity = 1024;
    // 할당과 반환은 파일 헤더와 대상 페이지를 동시에 고정한다.
    static constexpr std::size_t kMinCapacity = 2;

    explicit BufferPool(PageFile file, std::size_t capacity = kDefaultCapacity);
    BufferPool(const BufferPool&) = delete;
    BufferPool& operator=(const BufferPool&) = delete;
    ~BufferPool() = default;

    PageGuard fetch(PageId id);

    // 새 페이지를 받는다. 반환된 페이지가 있으면 먼저 쓴다.
    // 빈 슬롯 페이지 상태이며, 다른 종류가 필요하면 그 종류의 init 함수로 바꿔 쓴다.
    PageGuard allocate();

    // 페이지를 빈 페이지 목록에 넣는다. 0번이거나, 고정 중이거나, 이미 빈 페이지면
    // std::logic_error를 던진다.
    void free_page(PageId id);

    // 바뀐 페이지를 번호 순서로 모두 쓰고 한 번 fsync한다.
    void flush();

    std::uint32_t page_count() const { return page_count_; }
    StorageMetrics metrics() const;

private:
    friend class PageGuard;

    struct Frame {
        Page page{};
        PageId id = 0;
        std::size_t pins = 0;
        bool dirty = false;
        std::list<std::size_t>::iterator node;  // lru_나 not_evictable_ 중 한 곳에 있다.
    };

    PageGuard pin(std::size_t frame);
    void unpin(std::size_t frame) noexcept;
    std::size_t acquire_frame();

    PageFile file_;
    std::vector<Frame> frames_;
    std::vector<std::size_t> unused_;                // 페이지가 없는 프레임
    std::unordered_map<PageId, std::size_t> table_;  // 페이지 번호 → 프레임
    // 목록의 칸은 처음에 모두 만들고 두 목록 사이에서 옮기기만 한다.
    // 고정을 푸는 소멸자에서 메모리 할당이 실패하는 일이 없다.
    std::list<std::size_t> lru_;            // 내보낼 수 있는 프레임. 앞이 가장 오래됐다.
    std::list<std::size_t> not_evictable_;  // 고정됐거나 페이지가 없는 프레임
    std::uint32_t page_count_ = 1;                   // 파일 헤더 값의 사본
    std::uint64_t hits_ = 0;
    std::uint64_t misses_ = 0;
    std::uint64_t evictions_ = 0;
};

}  // namespace krql
