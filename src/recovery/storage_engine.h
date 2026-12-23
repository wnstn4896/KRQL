#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "recovery/wal.h"
#include "recovery/wal_store.h"
#include "storage/buffer_pool.h"
#include "storage/file.h"

namespace krql {

enum class CheckpointReason {
    Limit,  // WAL이 한도를 넘음
    Close,
    Recovery,
    Check,
    Backup,
};

struct CheckpointReport {
    CheckpointReason reason = CheckpointReason::Close;
    std::uint64_t pages = 0;     // 데이터 파일에 쓴 페이지
    std::uint64_t wal_size = 0;  // 비우기 전의 레코드 바이트 수
    double milliseconds = 0;
};

struct RecoveryReport {
    std::uint64_t records = 0;    // 읽은 레코드
    std::uint64_t redone = 0;     // 다시 실행한 레코드
    std::uint64_t undone = 0;     // 되돌린 레코드
    std::uint64_t discarded = 0;  // 끊긴 곳 뒤의 바이트 수
    Lsn end_lsn = 0;              // 읽은 레코드의 끝
    std::int64_t milliseconds = 0;
    CheckpointReport checkpoint;  // 마지막 단계
};

// 사용자에게 보여 줄 한 줄 또는 두 줄
std::string describe(const RecoveryReport& report);

// 데이터 파일과 WAL의 짝을 확인하는 무작위 번호. 0은 나오지 않는다.
std::uint64_t new_database_id();

// 버퍼 풀과 WAL을 묶어 트랜잭션, 체크포인트, 복구를 맡는다.
//
// 페이지를 고치면 트랜잭션이 시작된 것으로 본다. commit이나 rollback으로 끝내야 한다.
// 소멸자는 아무것도 쓰지 않는다. close()를 부르지 않고 사라지면 다음에 열 때 복구한다.
class StorageEngine {
public:
    static constexpr std::uint64_t kDefaultWalLimit = 16U << 20U;

    struct Options {
        std::size_t buffer_pages = BufferPool::kDefaultCapacity;
        std::uint64_t wal_limit = kDefaultWalLimit;  // 넘으면 체크포인트를 한다.
    };

    // 빈 데이터베이스를 만든다. 카탈로그는 부르는 쪽이 만들고 commit과 close를 한다.
    static std::unique_ptr<StorageEngine> create(std::unique_ptr<File> data,
                                                 std::unique_ptr<WalStore> wal,
                                                 const Options& options);

    // 이미 있는 데이터베이스를 연다. WAL에 남은 것이 있으면 복구한다.
    static std::unique_ptr<StorageEngine> open(std::unique_ptr<File> data,
                                               std::unique_ptr<WalStore> wal,
                                               const Options& options);

    // 데이터 폴더의 데이터베이스를 만들거나 연다.
    static std::unique_ptr<StorageEngine> create(const std::filesystem::path& directory,
                                                 const Options& options);
    static std::unique_ptr<StorageEngine> open(const std::filesystem::path& directory,
                                               const Options& options);

    BufferPool& pool() { return *pool_; }
    const Wal& wal() const { return *wal_; }
    const Options& options() const { return options_; }

    // 복구했을 때만 있다.
    const std::optional<RecoveryReport>& recovery() const { return recovery_; }

    // 지금까지 바꾼 것을 디스크에 남긴다. 바꾼 것이 없으면 아무것도 쓰지 않는다.
    void commit();

    // 마지막 commit 뒤에 바꾼 것을 모두 되돌린다.
    void rollback();

    // 바뀐 페이지를 모두 데이터 파일에 쓰고 WAL을 비운다. 트랜잭션 중에는 부르면 안 된다.
    void checkpoint(CheckpointReason reason);

    // 체크포인트를 마칠 때마다 부를 함수. 열면서 한 것은 recovery()에 있다.
    void on_checkpoint(std::function<void(const CheckpointReport&)> listener) {
        checkpoint_listener_ = std::move(listener);
    }

    // 정상 종료. 이후에는 이 객체를 쓸 수 없다.
    void close() { checkpoint(CheckpointReason::Close); }

private:
    StorageEngine(std::unique_ptr<Wal> wal, std::unique_ptr<BufferPool> pool,
                  const Options& options)
        : wal_(std::move(wal)), pool_(std::move(pool)), options_(options) {}

    void recover();
    void check_database_id();
    std::uint64_t redo();
    std::uint64_t undo(Lsn from);
    void checkpoint_if_needed();
    CheckpointReport write_checkpoint(CheckpointReason reason);

    std::unique_ptr<Wal> wal_;  // pool_이 가리키므로 먼저 만들고 나중에 없앤다.
    std::unique_ptr<BufferPool> pool_;
    Options options_;
    std::optional<RecoveryReport> recovery_;
    std::function<void(const CheckpointReport&)> checkpoint_listener_;
};

}  // namespace krql
