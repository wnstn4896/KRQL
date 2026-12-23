#include "recovery/wal.h"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>

#include "storage/storage_error.h"

namespace krql {
namespace {

const std::string kTarget = "WAL";
constexpr std::size_t kMaxPendingBytes = 1U << 20U;

}  // namespace

std::unique_ptr<Wal> Wal::create(std::unique_ptr<WalStore> store, const WalHeader& header) {
    std::unique_ptr<Wal> wal(new Wal(std::move(store)));
    wal->replace_file(header);
    return wal;
}

std::unique_ptr<Wal> Wal::open(std::unique_ptr<WalStore> store) {
    std::unique_ptr<Wal> wal(new Wal(std::move(store)));
    wal->store_->remove_new();
    wal->file_ = wal->store_->open();
    if (!wal->file_) {
        throw StorageError(StorageErrorCode::S011, kTarget,
                           "krql.wal이 없습니다. 확정된 변경이 WAL에만 있었을 수 있어 열지 않습니다");
    }

    WalReader reader(*wal->file_);
    wal->header_ = reader.header();
    Scan& scan = wal->scan_;
    while (const auto record = reader.next()) {
        ++scan.records;
        const bool finished =
            record->type == WalRecordType::Commit || record->type == WalRecordType::Rollback;
        scan.unfinished = finished ? 0 : record->lsn;
        wal->transaction_ = record->transaction;
    }
    scan.end_lsn = reader.position();
    scan.discarded = reader.remaining();
    wal->end_ = scan.end_lsn;
    wal->last_ = scan.unfinished;

    if (scan.discarded > 0) {
        // 남겨 두면 새로 쓴 레코드 뒤에서 옛 레코드가 올바른 것처럼 읽힐 수 있다.
        const auto size =
            static_cast<off_t>(scan.end_lsn - wal->header_.start_lsn + kWalHeaderSize);
        if (wal->file_->ftruncate(size) != 0) {
            throw StorageError(StorageErrorCode::S006, kTarget, "끊긴 뒤를 잘라 내지 못했습니다");
        }
    }
    if (scan.records > 0 || scan.discarded > 0) {
        // 읽은 내용이 아직 디스크에 없을 수 있다. 이것으로 데이터 페이지를 고치기 전에 남긴다.
        ++wal->metrics_.fsyncs;
        sync_file(*wal->file_, kTarget);
    }
    wal->durable_ = wal->end_;
    return wal;
}

void Wal::check_running() const {
    if (stopped_) {
        throw StorageError(StorageErrorCode::S006, kTarget,
                           "앞선 실패로 멈춘 상태입니다. 다시 시작하세요");
    }
}

Lsn Wal::log_change(PageId id, const Page& before, const Page& after) {
    std::vector<ByteChange> changes = find_changes(before, after);
    if (changes.empty()) {
        return page_lsn(before);
    }
    // 체크포인트 뒤 처음 바뀌는 페이지다. 절반만 쓰여도 고칠 수 있도록 바탕을 남긴다.
    if (page_lsn(before) <= header_.start_lsn) {
        WalRecord image;
        image.type = WalRecordType::PageImage;
        image.page = id;
        if (std::any_of(before.begin(), before.end(), [](std::uint8_t b) { return b != 0; })) {
            image.image.assign(before.begin(), before.end());
            std::fill_n(image.image.begin(), 4, std::uint8_t{0});  // checksum
        }
        append(std::move(image));
    }
    WalRecord change;
    change.type = WalRecordType::Change;
    change.page = id;
    change.changes = std::move(changes);
    return append(std::move(change));
}

void Wal::commit() {
    if (last_ == 0) {
        return;
    }
    append({});  // 기본값이 확정 레코드다.
    make_durable(end_);
    last_ = 0;
}

Lsn Wal::log_undo(const WalRecord& change) {
    WalRecord undo;
    undo.type = WalRecordType::Undo;
    undo.page = change.page;
    undo.undo_next = change.prev_lsn;
    for (const ByteChange& range : change.changes) {
        undo.changes.push_back({range.offset, {}, range.before});
    }
    return append(std::move(undo));
}

void Wal::finish_rollback() {
    if (last_ == 0) {
        return;
    }
    WalRecord record;
    record.type = WalRecordType::Rollback;
    append(std::move(record));
    last_ = 0;
}

// 레코드의 끝 LSN을 돌려준다.
Lsn Wal::append(WalRecord record) {
    check_running();
    if (last_ == 0) {
        ++transaction_;
    }
    record.lsn = end_;
    record.prev_lsn = last_;
    record.transaction = transaction_;
    const std::vector<std::uint8_t> bytes = encode_wal_record(record);
    if (pending_.size() + bytes.size() > kMaxPendingBytes) {
        write_pending();
    }
    pending_.insert(pending_.end(), bytes.begin(), bytes.end());
    last_ = end_;
    end_ += bytes.size();
    ++metrics_.records;
    metrics_.bytes += bytes.size();
    return end_;
}

void Wal::write_pending() {
    if (pending_.empty()) {
        return;
    }
    const Lsn begin = end_ - pending_.size();
    write_all(*file_, pending_,
              static_cast<off_t>(begin - header_.start_lsn + kWalHeaderSize), kTarget);
    pending_.clear();
}

void Wal::make_durable(Lsn lsn) {
    check_running();
    if (lsn <= durable_) {
        return;
    }
    write_pending();
    ++metrics_.fsyncs;
    try {
        sync_file(*file_, kTarget);
    } catch (const StorageError&) {
        stopped_ = true;
        throw;
    }
    durable_ = end_;
}

WalReader Wal::reader() {
    write_pending();
    return WalReader(*file_);
}

WalRecord Wal::read(Lsn lsn) {
    auto record = reader().read(lsn);
    if (!record) {
        throw StorageError(StorageErrorCode::S010, "WAL LSN " + std::to_string(lsn),
                           "되돌릴 레코드를 읽지 못했습니다");
    }
    return std::move(*record);
}

void Wal::reset() {
    check_running();
    if (last_ != 0) {
        throw std::logic_error("트랜잭션이 끝나지 않았는데 WAL을 비우려고 했습니다");
    }
    replace_file({end_, header_.database_id});
    ++metrics_.checkpoints;
}

void Wal::replace_file(const WalHeader& header) {
    // 도중에 실패하면 어느 파일이 WAL인지 알 수 없으므로 멈춘다.
    stopped_ = true;
    std::unique_ptr<File> file = store_->create_new();
    write_all(*file, encode_wal_header(header), 0, kTarget);
    ++metrics_.fsyncs;
    sync_file(*file, kTarget);
    store_->publish_new();
    file_ = std::move(file);
    header_ = header;
    pending_.clear();
    end_ = header.start_lsn;
    durable_ = end_;
    transaction_ = 0;
    stopped_ = false;
}

}  // namespace krql
