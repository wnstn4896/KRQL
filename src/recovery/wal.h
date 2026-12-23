#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "recovery/wal_record.h"
#include "recovery/wal_store.h"
#include "storage/file.h"
#include "storage/page_log.h"

namespace krql {

struct WalMetrics {
    std::uint64_t records = 0;
    std::uint64_t bytes = 0;
    std::uint64_t fsyncs = 0;
    std::uint64_t checkpoints = 0;  // WAL을 비운 횟수
};

// WAL에 레코드를 쓴다. 동시에 실행되는 트랜잭션은 하나뿐이며, 첫 레코드를 쓸 때 시작된다.
//
// 레코드는 메모리에 모았다가 디스크에 남겨야 할 때 쓴다. fsync가 실패하면 멈춘다.
class Wal final : public PageLog {
public:
    // 열 때 읽어서 알아낸 상태
    struct Scan {
        std::uint64_t records = 0;
        std::uint64_t discarded = 0;  // 끊긴 곳 뒤의 바이트 수
        Lsn end_lsn = 0;
        Lsn unfinished = 0;  // 끝나지 않은 트랜잭션의 마지막 레코드. 없으면 0
    };

    // 새 데이터베이스의 빈 WAL을 만든다.
    static std::unique_ptr<Wal> create(std::unique_ptr<WalStore> store, const WalHeader& header);

    // 이미 있는 WAL을 끝까지 읽고, 끊긴 뒤를 잘라 낸다. 없거나 WAL이 아니면 S011을 던진다.
    // database_id는 부르는 쪽이 확인한다.
    static std::unique_ptr<Wal> open(std::unique_ptr<WalStore> store);

    const Scan& scan() const { return scan_; }
    const WalHeader& header() const { return header_; }

    // PageLog
    void check_running() const override;
    Lsn log_change(PageId id, const Page& before, const Page& after) override;
    void make_durable(Lsn lsn) override;
    Lsn end_lsn() const override { return end_; }

    // 이 트랜잭션이 마지막으로 쓴 레코드. 쓴 것이 없으면 0
    Lsn last_lsn() const { return last_; }

    // 확정 레코드를 쓰고 디스크에 남긴다. 쓴 레코드가 없으면 아무것도 하지 않는다.
    void commit();

    // change를 되돌렸다고 기록하고, 페이지에 적을 LSN을 돌려준다.
    Lsn log_undo(const WalRecord& change);

    // 모두 되돌렸다고 기록한다. 쓴 레코드가 없으면 아무것도 하지 않는다.
    void finish_rollback();

    // 레코드 하나를 다시 읽는다. 읽을 수 없으면 S010을 던진다.
    WalRecord read(Lsn lsn);

    // 앞에서부터 다시 읽는다.
    WalReader reader();

    // 모든 페이지가 데이터 파일에 남은 뒤에 불러 WAL을 비운다.
    void reset();

    std::uint64_t size() const { return end_ - header_.start_lsn; }
    const WalMetrics& metrics() const { return metrics_; }

private:
    explicit Wal(std::unique_ptr<WalStore> store) : store_(std::move(store)) {}

    Lsn append(WalRecord record);
    void write_pending();
    void replace_file(const WalHeader& header);

    std::unique_ptr<WalStore> store_;
    std::unique_ptr<File> file_;
    WalHeader header_;
    Scan scan_;
    std::vector<std::uint8_t> pending_;  // 아직 파일에 쓰지 않은 끝부분
    Lsn end_ = 0;
    Lsn durable_ = 0;  // 이 앞은 디스크에 남아 있다.
    Lsn last_ = 0;
    std::uint32_t transaction_ = 0;  // 마지막으로 쓴 번호
    bool stopped_ = false;
    WalMetrics metrics_;
};

}  // namespace krql
