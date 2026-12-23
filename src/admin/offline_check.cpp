#include "admin/offline_check.h"

#include <cstddef>
#include <memory>
#include <optional>

#include "admin/check.h"
#include "recovery/storage_engine.h"
#include "recovery/wal_record.h"
#include "recovery/wal_store.h"
#include "storage/file_view.h"
#include "storage/page_file.h"

namespace krql {
namespace {

// 내보낸 페이지도 메모리에 남으므로 클 필요가 없다.
constexpr std::size_t kBufferPages = 64;

// 바꾼 내용을 메모리에만 둔다.
class MemoryWalStore final : public WalStore {
public:
    explicit MemoryWalStore(File& base) : base_(&base) {}

    std::unique_ptr<File> open() override { return std::make_unique<OverlayFile>(*base_); }
    std::unique_ptr<File> create_new() override { return std::make_unique<OverlayFile>(); }
    void publish_new() override {}
    void remove_new() override {}

private:
    File* base_;
};

// 헤더의 형식 정보가 깨졌을 뿐이면 넘어간다. 검사하면서 체크섬 오류로 나온다.
void check_format(File& data) {
    Page header{};
    const std::size_t length = read_up_to(data, header, 0, page_name(kHeaderPageId));
    if (!has_magic(header)) {
        throw StorageError(StorageErrorCode::S001, "데이터 파일", "KRQL 데이터 파일이 아닙니다");
    }
    Page summed = header;
    update_checksum(summed);
    if (length == kPageSize && summed == header &&
        (header_format_version(header) != kFormatVersion || header_page_size(header) != kPageSize)) {
        throw StorageError(StorageErrorCode::S002, "데이터 파일",
                           "지원하지 않는 형식입니다 (버전 " +
                               std::to_string(header_format_version(header)) + ", 페이지 크기 " +
                               std::to_string(header_page_size(header)) + ")");
    }
}

bool needs_recovery(File& wal) {
    WalReader reader(wal);
    return reader.next().has_value() || reader.remaining() > 0;
}

// 남은 것이 없는 WAL의 끝. 다른 데이터베이스의 WAL이면 S011을 던진다.
Lsn empty_wal_end(File& data, File& wal) {
    const WalHeader header = WalReader(wal).header();
    if (PageFile::attach(std::make_unique<ReadOnlyFile>(data)).read_database_id() !=
        header.database_id) {
        throw StorageError(StorageErrorCode::S011, "WAL", "다른 데이터베이스의 WAL입니다");
    }
    return header.start_lsn;
}

}  // namespace

OfflineCheck check_offline(File& data, File* wal) {
    check_format(data);
    std::unique_ptr<StorageEngine> engine;  // 복구했을 때만 있다.
    std::optional<Lsn> wal_end;
    std::string heading;
    CheckReport report;
    try {
        if (wal == nullptr) {
            throw StorageError(StorageErrorCode::S011, "WAL", "krql.wal이 없습니다");
        }
        if (needs_recovery(*wal)) {
            engine = StorageEngine::open(std::make_unique<OverlayFile>(data),
                                         std::make_unique<MemoryWalStore>(*wal),
                                         {kBufferPages, StorageEngine::kDefaultWalLimit});
            wal_end = engine->wal().end_lsn();
            heading = describe(*engine->recovery()) + "\n";
        } else {
            wal_end = empty_wal_end(data, *wal);
        }
    } catch (const StorageError& error) {
        if (error.code() == StorageErrorCode::S006) {
            throw;
        }
        report.add_problem(problem_text(error));
        heading = "WAL을 반영하지 않은 결과입니다\n";
    }
    const auto file = engine ? engine->pool().read_only_file() : std::make_unique<ReadOnlyFile>(data);
    report = check_database(*file, wal_end, std::move(report));
    return {report.ok(), heading + describe(report)};
}

}  // namespace krql
