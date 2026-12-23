#include "admin/status.h"

#include <cstdio>

#include "storage/page.h"

namespace krql {
namespace {

std::string one_decimal(double value) {
    char text[64];
    std::snprintf(text, sizeof text, "%.1f", value);
    return text;
}

std::string megabytes(std::uint64_t bytes) {
    constexpr double kMegabyte = 1U << 20U;
    return one_decimal(static_cast<double>(bytes) / kMegabyte) + "MB";
}

}  // namespace

std::string describe(const StatusReport& report) {
    const auto text = [](std::uint64_t value) { return std::to_string(value); };
    const BufferPoolState& pool = report.pool;
    const StorageMetrics& storage = report.storage;
    const std::uint64_t requests = storage.hits + storage.misses;
    const std::string hit_rate =
        requests == 0 ? "-"
                      : one_decimal(100.0 * static_cast<double>(storage.hits) /
                                    static_cast<double>(requests)) +
                            "%";
    return "연 뒤 지난 시간: " + std::to_string(report.uptime_seconds) + "초" +
           "\n버퍼 풀: " + text(pool.capacity) + "페이지 중 " + text(pool.used) +
           "페이지 사용, " + text(pool.dirty) + "페이지 바뀜" +
           "\n버퍼 풀 요청: " + text(requests) + "회, 적중률 " + hit_rate +
           "\n내보낸 페이지: " + text(storage.evictions) +
           "\n데이터 파일: " + text(pool.pages) + "페이지 (" +
           megabytes(std::uint64_t{pool.pages} * kPageSize) + "), 빈 페이지 " +
           text(pool.free_pages) + "개" +
           "\n데이터 파일 입출력: 읽기 " + text(storage.page_reads) + ", 쓰기 " +
           text(storage.page_writes) + ", fsync " + text(storage.fsyncs) +
           "\n체크섬 오류: " + text(storage.checksum_failures) +
           "\nWAL: " + megabytes(report.wal_size) + " / 한도 " + megabytes(report.wal_limit) +
           "\nWAL 기록: 레코드 " + text(report.wal.records) + ", " + megabytes(report.wal.bytes) +
           ", fsync " + text(report.wal.fsyncs) +
           "\n체크포인트: " + text(report.wal.checkpoints) +
           "\n트랜잭션: " + (report.in_transaction ? "진행 중" : "없음");
}

}  // namespace krql
