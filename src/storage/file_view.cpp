#include "storage/file_view.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <utility>

namespace krql {
namespace {

constexpr std::size_t kBlockSize = 8192;

}  // namespace

ssize_t ReadOnlyFile::pread(void* buffer, std::size_t size, off_t offset) {
    return base_->pread(buffer, size, offset);
}

ssize_t ReadOnlyFile::pwrite(const void*, std::size_t, off_t) {
    errno = EBADF;
    return -1;
}

int ReadOnlyFile::fsync() {
    errno = EBADF;
    return -1;
}

int ReadOnlyFile::ftruncate(off_t) {
    errno = EBADF;
    return -1;
}

OverlayFile::OverlayFile(File& base)
    : base_(&base), base_size_(static_cast<std::size_t>(file_size(base, "파일"))), size_(base_size_) {}

// 바탕에 없는 부분은 0으로 채운다. 읽지 못하면 errno를 남기고 false를 돌려준다.
bool OverlayFile::read_base(std::size_t index, Block& block) {
    block.assign(kBlockSize, 0);
    const std::size_t begin = index * kBlockSize;
    const std::size_t length = begin < base_size_ ? std::min(kBlockSize, base_size_ - begin) : 0;
    for (std::size_t done = 0; done < length;) {
        const ssize_t n = base_->pread(block.data() + done, length - done,
                                       static_cast<off_t>(begin + done));
        if (n > 0) {
            done += static_cast<std::size_t>(n);
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            return false;
        }
    }
    return true;
}

// 한 번에 한 구간만 처리한다. 나머지는 부르는 쪽이 이어서 한다.
ssize_t OverlayFile::pread(void* buffer, std::size_t size, off_t offset) {
    const auto begin = static_cast<std::size_t>(offset);
    if (begin >= size_) {
        return 0;
    }
    const std::size_t at = begin % kBlockSize;
    const std::size_t n = std::min({size, kBlockSize - at, size_ - begin});
    const std::size_t index = begin / kBlockSize;
    if (const auto found = blocks_.find(index); found != blocks_.end()) {
        std::memcpy(buffer, found->second.data() + at, n);
        return static_cast<ssize_t>(n);
    }
    Block block;
    if (!read_base(index, block)) {
        return -1;
    }
    std::memcpy(buffer, block.data() + at, n);
    return static_cast<ssize_t>(n);
}

ssize_t OverlayFile::pwrite(const void* buffer, std::size_t size, off_t offset) {
    const auto begin = static_cast<std::size_t>(offset);
    const std::size_t at = begin % kBlockSize;
    const std::size_t n = std::min(size, kBlockSize - at);
    const std::size_t index = begin / kBlockSize;
    auto found = blocks_.find(index);
    if (found == blocks_.end()) {
        Block block;
        if (!read_base(index, block)) {
            return -1;
        }
        found = blocks_.emplace(index, std::move(block)).first;
    }
    std::memcpy(found->second.data() + at, buffer, n);
    size_ = std::max(size_, begin + n);
    return static_cast<ssize_t>(n);
}

int OverlayFile::ftruncate(off_t size) {
    size_ = static_cast<std::size_t>(size);
    base_size_ = std::min(base_size_, size_);
    // 잘라 낸 부분은 다시 늘렸을 때 0이어야 한다.
    blocks_.erase(blocks_.lower_bound((size_ + kBlockSize - 1) / kBlockSize), blocks_.end());
    if (const auto last = blocks_.find(size_ / kBlockSize); last != blocks_.end()) {
        std::fill(last->second.begin() + static_cast<std::ptrdiff_t>(size_ % kBlockSize),
                  last->second.end(), std::uint8_t{0});
    }
    return 0;
}

}  // namespace krql
