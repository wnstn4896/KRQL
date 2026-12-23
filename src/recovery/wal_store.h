#pragma once

#include <filesystem>
#include <memory>
#include <utility>

#include "storage/file.h"

namespace krql {

// WAL 파일을 열고 새것으로 바꾸는 방법. 테스트에서는 정전을 흉내 내는 데 쓴다.
class WalStore {
public:
    WalStore() = default;
    WalStore(const WalStore&) = delete;
    WalStore& operator=(const WalStore&) = delete;
    virtual ~WalStore() = default;

    virtual std::unique_ptr<File> open() = 0;        // 없으면 nullptr
    virtual std::unique_ptr<File> create_new() = 0;  // 아직 이름을 바꾸지 않은 빈 파일
    virtual void publish_new() = 0;                  // 새 파일이 WAL이 된다.
    virtual void remove_new() = 0;                   // 바꾸다 만 파일을 지운다.
};

class DirectoryWalStore final : public WalStore {
public:
    explicit DirectoryWalStore(std::filesystem::path directory)
        : directory_(std::move(directory)) {}

    std::unique_ptr<File> open() override { return open_wal_file(directory_, false); }
    std::unique_ptr<File> create_new() override { return create_new_wal_file(directory_); }
    void publish_new() override { publish_new_wal_file(directory_); }
    void remove_new() override { remove_new_wal_file(directory_); }

private:
    std::filesystem::path directory_;
};

}  // namespace krql
