#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "storage/file.h"

namespace krql {

// 다른 File을 읽기만 한다. 쓰려고 하면 EBADF로 실패한다. base보다 오래 쓰면 안 된다.
class ReadOnlyFile final : public File {
public:
    explicit ReadOnlyFile(File& base) : base_(&base) {}

    ssize_t pread(void* buffer, std::size_t size, off_t offset) override;
    ssize_t pwrite(const void* buffer, std::size_t size, off_t offset) override;
    int fsync() override;
    int ftruncate(off_t size) override;
    off_t size() override { return base_->size(); }

private:
    File* base_;
};

// 다른 File을 바탕으로 하되, 쓴 내용은 메모리에만 둔다. 바탕이 되는 파일은 바뀌지 않는다.
class OverlayFile final : public File {
public:
    // 빈 파일
    OverlayFile() = default;
    // base보다 오래 쓰면 안 된다. 크기를 알 수 없으면 S006을 던진다.
    explicit OverlayFile(File& base);

    ssize_t pread(void* buffer, std::size_t size, off_t offset) override;
    ssize_t pwrite(const void* buffer, std::size_t size, off_t offset) override;
    int fsync() override { return 0; }
    int ftruncate(off_t size) override;
    off_t size() override { return static_cast<off_t>(size_); }

private:
    using Block = std::vector<std::uint8_t>;

    bool read_base(std::size_t index, Block& block);

    File* base_ = nullptr;
    std::size_t base_size_ = 0;  // 바탕에서 아직 유효한 앞부분
    std::size_t size_ = 0;
    std::map<std::size_t, Block> blocks_;  // 한 번이라도 쓴 구간
};

}  // namespace krql
