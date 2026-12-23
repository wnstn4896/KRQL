#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "storage/page.h"
#include "storage/page_file.h"
#include "storage/page_log.h"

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

    // WAL에 이미 있는 변경을 적용할 때(복구, 취소)만 쓴다. 다시 기록되지 않는다.
    Page& mutable_logged_page();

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

// 횟수가 아니라 지금의 상태
struct BufferPoolState {
    std::size_t capacity = 0;
    std::size_t used = 0;   // 메모리에 있는 페이지
    std::size_t dirty = 0;  // 그중 데이터 파일보다 새로운 페이지
    std::uint32_t pages = 0;  // 데이터베이스 전체의 페이지
    std::uint32_t free_pages = 0;
};

// 페이지를 메모리에 두고 LRU로 교체한다. 페이지 할당과 반환도 맡는다.
//
// PageLog가 있으면 페이지를 처음 고치기 직전의 사본을 두었다가, 확정하거나 내보낼 때
// 바뀐 부분을 기록한다. 기록이 디스크에 있어야만 페이지를 파일에 쓴다.
//
// 소멸자는 파일에 쓰지 않는다. 쓰기 실패를 알릴 방법이 없기 때문이다.
// 정상 종료할 때는 flush()를 직접 불러야 한다.
class BufferPool {
public:
    static constexpr std::size_t kDefaultCapacity = 1024;
    // 할당과 반환은 파일 헤더와 대상 페이지를 동시에 고정한다.
    static constexpr std::size_t kMinCapacity = 2;

    // log는 소유하지 않으며 BufferPool보다 오래 살아야 한다.
    explicit BufferPool(PageFile file, std::size_t capacity = kDefaultCapacity,
                        PageLog* log = nullptr);

    // 복구를 위해 0번 페이지를 읽지 않고 연다. reload_header()를 부르기 전에는
    // try_fetch와 fetch_blank만 쓸 수 있다.
    static std::unique_ptr<BufferPool> open_for_recovery(PageFile file, std::size_t capacity,
                                                         PageLog& log);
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
    // PageLog가 있으면 먼저 log_changes()나 discard_changes()로 변경을 정리해야 한다.
    void flush();

    // 아직 기록하지 않은 변경을 모두 PageLog에 넘긴다. 고정된 페이지가 바뀌어 있으면
    // std::logic_error를 던진다.
    void log_changes();

    // 아직 기록하지 않은 변경을 모두 버린다. 이후 reload_header()를 불러야 한다.
    void discard_changes();

    // 전체와 빈 페이지 수를 파일 헤더에서 다시 읽고, 그보다 뒤의 페이지는 메모리에서 버린다.
    void reload_header();

    // 페이지 수를 확인하지 않고 읽는다. 파일에 없거나 깨졌으면 nullopt
    std::optional<PageGuard> try_fetch(PageId id);

    // 파일을 읽지 않고 0으로 채운 페이지를 준다.
    PageGuard fetch_blank(PageId id);

    // 디스크에 있는 데이터 파일이 열 수 있는 상태인지 검사한다.
    void check_file() { file_.check_file(); }
    std::uint64_t read_database_id() { return file_.read_database_id(); }

    // 버퍼 풀을 거치지 않고 데이터 파일을 읽는다. 지표에도 들어가지 않는다.
    std::unique_ptr<File> read_only_file() { return file_.read_only_file(); }

    std::uint32_t page_count() const { return page_count_; }
    StorageMetrics metrics() const;

    // 페이지를 읽지 않으므로 지표를 바꾸지 않는다.
    BufferPoolState state() const;

private:
    friend class PageGuard;

    struct Frame {
        Page page{};
        PageId id = 0;
        std::size_t pins = 0;
        bool dirty = false;            // 파일보다 새롭다.
        std::unique_ptr<Page> before;  // 아직 기록하지 않은 변경이 있으면 바뀌기 전의 사본
        std::list<std::size_t>::iterator node;  // lru_나 not_evictable_ 중 한 곳에 있다.
    };

    struct Unread {};
    BufferPool(Unread, PageFile file, std::size_t capacity, PageLog* log);

    void check_running() const;
    PageGuard pin(std::size_t frame);
    void unpin(std::size_t frame) noexcept;
    std::size_t acquire_frame();
    PageGuard load(PageId id);
    void write_frame(Frame& frame);
    std::vector<Frame*> changed_frames();
    void log_frames(const std::vector<Frame*>& frames);

    PageFile file_;
    PageLog* log_;
    std::vector<Frame> frames_;
    std::vector<std::size_t> unused_;                // 페이지가 없는 프레임
    std::unordered_map<PageId, std::size_t> table_;  // 페이지 번호 → 프레임
    // 목록의 칸은 처음에 모두 만들고 두 목록 사이에서 옮기기만 한다.
    // 고정을 푸는 소멸자에서 메모리 할당이 실패하는 일이 없다.
    std::list<std::size_t> lru_;            // 내보낼 수 있는 프레임. 앞이 가장 오래됐다.
    std::list<std::size_t> not_evictable_;  // 고정됐거나 페이지가 없는 프레임
    std::uint32_t page_count_ = 0;                   // 파일 헤더 값의 사본
    std::uint32_t free_count_ = 0;                   // 파일 헤더 값의 사본
    std::uint64_t hits_ = 0;
    std::uint64_t misses_ = 0;
    std::uint64_t evictions_ = 0;
};

}  // namespace krql
