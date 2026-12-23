#include "recovery/storage_engine.h"

#include <algorithm>
#include <chrono>
#include <random>
#include <stdexcept>
#include <utility>

#include "storage/page_file.h"
#include "storage/storage_error.h"

namespace krql {
namespace {

// 바탕이 될 페이지가 깨졌고 WAL에도 없다.
[[noreturn]] void throw_unrecoverable(PageId page) {
    throw StorageError(StorageErrorCode::S003, page_name(page),
                       "깨진 페이지인데 WAL에 되살릴 내용이 없습니다");
}

}  // namespace

std::uint64_t new_database_id() {
    std::random_device random;
    std::uint64_t id = 0;
    while (id == 0) {
        id = (static_cast<std::uint64_t>(random()) << 32U) | random();
    }
    return id;
}

std::string describe(const RecoveryReport& report) {
    std::string text = "복구: 레코드 " + std::to_string(report.records) + "개 중 " +
                       std::to_string(report.redone) + "개를 다시 실행하고 " +
                       std::to_string(report.undone) + "개를 되돌렸습니다 (" +
                       std::to_string(report.milliseconds) + "ms)";
    if (report.discarded > 0) {
        text += "\n복구: LSN " + std::to_string(report.end_lsn) + "에서 WAL이 끊겨 뒤의 " +
                std::to_string(report.discarded) + "바이트를 버렸습니다";
    }
    return text;
}

std::unique_ptr<StorageEngine> StorageEngine::create(std::unique_ptr<File> data,
                                                     std::unique_ptr<WalStore> wal,
                                                     const Options& options) {
    const std::uint64_t id = new_database_id();
    PageFile file = PageFile::format(std::move(data), id);
    auto log = Wal::create(std::move(wal), {kFirstLsn, id});
    auto pool = std::make_unique<BufferPool>(std::move(file), options.buffer_pages, log.get());
    return std::unique_ptr<StorageEngine>(
        new StorageEngine(std::move(log), std::move(pool), options));
}

std::unique_ptr<StorageEngine> StorageEngine::open(std::unique_ptr<File> data,
                                                   std::unique_ptr<WalStore> wal,
                                                   const Options& options) {
    auto log = Wal::open(std::move(wal));
    const bool clean = log->scan().records == 0 && log->scan().discarded == 0;
    auto pool = clean ? std::make_unique<BufferPool>(PageFile::load(std::move(data)),
                                                     options.buffer_pages, log.get())
                      : BufferPool::open_for_recovery(PageFile::attach(std::move(data)),
                                                      options.buffer_pages, *log);
    std::unique_ptr<StorageEngine> engine(
        new StorageEngine(std::move(log), std::move(pool), options));
    engine->check_database_id();
    if (!clean) {
        engine->recover();
    }
    return engine;
}

std::unique_ptr<StorageEngine> StorageEngine::create(const std::filesystem::path& directory,
                                                     const Options& options) {
    // WAL의 이름을 디스크에 남길 때 데이터 파일의 이름도 함께 남는다.
    auto data = create_data_file(directory);
    return create(std::move(data), std::make_unique<DirectoryWalStore>(directory), options);
}

std::unique_ptr<StorageEngine> StorageEngine::open(const std::filesystem::path& directory,
                                                   const Options& options) {
    // 데이터 파일을 먼저 잠근 뒤에 WAL을 건드린다.
    auto data = open_data_file(directory);
    return open(std::move(data), std::make_unique<DirectoryWalStore>(directory), options);
}

// ---- 트랜잭션 ----

void StorageEngine::commit() {
    pool_->log_changes();
    wal_->commit();
    checkpoint_if_needed();
}

void StorageEngine::rollback() {
    pool_->discard_changes();
    undo(wal_->last_lsn());
    pool_->reload_header();
    checkpoint_if_needed();
}

void StorageEngine::checkpoint_if_needed() {
    if (wal_->size() > options_.wal_limit) {
        checkpoint(CheckpointReason::Limit);
    }
}

void StorageEngine::checkpoint(CheckpointReason reason) {
    if (wal_->size() == 0) {
        return;
    }
    if (wal_->last_lsn() != 0) {
        throw std::logic_error("트랜잭션 중에 체크포인트를 하려고 했습니다");
    }
    const CheckpointReport report = write_checkpoint(reason);
    if (checkpoint_listener_) {
        checkpoint_listener_(report);
    }
}

CheckpointReport StorageEngine::write_checkpoint(CheckpointReason reason) {
    const auto start = std::chrono::steady_clock::now();
    CheckpointReport report;
    report.reason = reason;
    report.wal_size = wal_->size();
    const std::uint64_t writes = pool_->metrics().page_writes;
    wal_->make_durable(wal_->end_lsn());
    pool_->flush();
    report.pages = pool_->metrics().page_writes - writes;
    if (reason == CheckpointReason::Recovery) {
        // 파일이 열 수 있는 상태인지 확인한 뒤에만 WAL을 비운다.
        pool_->check_file();
    }
    wal_->reset();
    report.milliseconds = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - start)
                              .count();
    return report;
}

// ---- 복구 ----

void StorageEngine::check_database_id() {
    if (pool_->read_database_id() != wal_->header().database_id) {
        throw StorageError(StorageErrorCode::S011, "WAL", "다른 데이터베이스의 WAL입니다");
    }
}

void StorageEngine::recover() {
    const auto start = std::chrono::steady_clock::now();
    RecoveryReport report;
    report.records = wal_->scan().records;
    report.discarded = wal_->scan().discarded;
    report.end_lsn = wal_->scan().end_lsn;
    report.redone = redo();
    report.undone = undo(wal_->scan().unfinished);
    pool_->reload_header();
    report.checkpoint = write_checkpoint(CheckpointReason::Recovery);
    report.milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - start)
                              .count();
    recovery_ = report;
}

// 확정되지 않은 것도 포함해 모두 다시 실행하고, 적용한 레코드 수를 돌려준다.
std::uint64_t StorageEngine::redo() {
    std::uint64_t applied = 0;
    WalReader reader = wal_->reader();
    while (const auto record = reader.next()) {
        if (record->type == WalRecordType::Commit || record->type == WalRecordType::Rollback) {
            continue;
        }
        std::optional<PageGuard> guard = pool_->try_fetch(record->page);
        if (guard && page_lsn(guard->page()) >= record->end_lsn) {
            continue;  // 이미 반영됐다.
        }
        if (record->type == WalRecordType::PageImage) {
            guard.reset();
            guard = pool_->fetch_blank(record->page);
            Page& page = guard->mutable_logged_page();
            std::copy(record->image.begin(), record->image.end(), page.begin());
        } else {
            if (!guard) {
                throw_unrecoverable(record->page);
            }
            apply_after(guard->mutable_logged_page(), record->changes);
        }
        set_page_lsn(guard->mutable_logged_page(), record->end_lsn);
        ++applied;
    }
    return applied;
}

// 트랜잭션의 마지막 레코드부터 거꾸로 따라가며 되돌리고, 되돌린 레코드 수를 돌려준다.
std::uint64_t StorageEngine::undo(Lsn from) {
    std::uint64_t undone = 0;
    for (Lsn lsn = from; lsn != 0;) {
        const WalRecord record = wal_->read(lsn);
        switch (record.type) {
            case WalRecordType::PageImage: lsn = record.prev_lsn; break;
            case WalRecordType::Undo: lsn = record.undo_next; break;
            case WalRecordType::Change: {
                std::optional<PageGuard> guard = pool_->try_fetch(record.page);
                if (!guard) {
                    throw_unrecoverable(record.page);
                }
                const Lsn end = wal_->log_undo(record);
                Page& page = guard->mutable_logged_page();
                apply_before(page, record.changes);
                set_page_lsn(page, end);
                ++undone;
                lsn = record.prev_lsn;
                break;
            }
            case WalRecordType::Commit:
            case WalRecordType::Rollback:
                throw StorageError(StorageErrorCode::S010, "WAL LSN " + std::to_string(lsn),
                                   "끝난 트랜잭션을 되돌리려고 했습니다");
        }
    }
    wal_->finish_rollback();
    return undone;
}

}  // namespace krql
