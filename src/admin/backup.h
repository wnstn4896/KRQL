#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include "recovery/storage_engine.h"
#include "recovery/wal_store.h"
#include "storage/file.h"

namespace krql {

// 백업본을 둘 곳. 임시 폴더에 만들고 마지막에 이름을 바꾼다.
// 실패하면 StorageError를 던진다. 테스트에서는 실패와 중단을 흉내 내는 데 쓴다.
class BackupTarget {
public:
    BackupTarget() = default;
    BackupTarget(const BackupTarget&) = delete;
    BackupTarget& operator=(const BackupTarget&) = delete;
    virtual ~BackupTarget() = default;

    virtual bool exists() = 0;   // 같은 이름의 백업이 있다.
    virtual void prepare() = 0;  // 빈 임시 폴더를 만든다. 만들다 만 백업의 파일은 지운다.
    virtual std::unique_ptr<File> create_data() = 0;
    virtual std::unique_ptr<WalStore> wal_store() = 0;
    virtual void publish() = 0;           // 임시 폴더가 백업이 된다. 안의 파일은 닫혀 있어야 한다.
    virtual void discard() noexcept = 0;  // 임시 폴더를 지운다. 못 지우면 다음 백업이 지운다.
};

// root/이름에 만든다. 임시 폴더는 root/.이름.tmp다. 준비할 때부터 사라질 때까지 root/.lock을
// 잠가, 여러 krql이 같은 root에 동시에 백업하지 못하게 한다.
class DirectoryBackupTarget final : public BackupTarget {
public:
    DirectoryBackupTarget(std::filesystem::path root, const std::string& name);

    bool exists() override;
    void prepare() override;
    std::unique_ptr<File> create_data() override;
    std::unique_ptr<WalStore> wal_store() override;
    void publish() override;
    void discard() noexcept override;

private:
    std::filesystem::path root_;
    std::filesystem::path final_;
    std::filesystem::path temporary_;
    std::unique_ptr<File> lock_;
};

struct BackupReport {
    std::uint32_t pages = 0;
    double milliseconds = 0;
};

// 폴더 이름으로 쓸 수 없으면 E019를 던진다.
void check_backup_name(const std::string& name);

// 확정된 내용을 target에 복사하고 검사한다. 트랜잭션 중에 부르면 안 된다.
//
// 이미 있으면 E019, 원본이나 복사본에 문제가 있거나 쓰지 못하면 E020을 던진다. 이때 원본은
// 계속 쓸 수 있다. 체크포인트에 실패하면 StorageError가 그대로 나간다.
BackupReport back_up(StorageEngine& engine, BackupTarget& target);

// "310페이지, 2.4MB, 120.4ms"
std::string describe(const BackupReport& report);

}  // namespace krql
