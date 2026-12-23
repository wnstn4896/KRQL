#pragma once

#include <cstdint>
#include <string>

#include "recovery/wal.h"
#include "storage/buffer_pool.h"

namespace krql {

// `상태 조회`가 보여 줄 값. 횟수는 데이터베이스를 연 뒤부터 센 것이다.
struct StatusReport {
    std::int64_t uptime_seconds = 0;
    BufferPoolState pool;
    StorageMetrics storage;
    WalMetrics wal;
    std::uint64_t wal_size = 0;
    std::uint64_t wal_limit = 0;
    bool in_transaction = false;
};

// 항목마다 한 줄. 끝에는 줄바꿈이 없다.
std::string describe(const StatusReport& report);

}  // namespace krql
