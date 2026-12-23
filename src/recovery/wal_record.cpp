#include "recovery/wal_record.h"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>
#include <string_view>

#include "storage/crc32c.h"
#include "storage/storage_error.h"

namespace krql {
namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::string_view kMagic("KRQLWAL\0", 8);
constexpr std::uint32_t kWalFormatVersion = 1;
constexpr std::size_t kChecksumSize = 4;
constexpr std::size_t kPageHeaderSize = 8;   // page_id, 개수, 0
constexpr std::size_t kChangeHeaderSize = 4;  // 위치, 길이
constexpr std::size_t kLsnBegin = 8;
constexpr std::size_t kLsnEnd = 16;
// 사이의 같은 바이트가 이만큼이면 구간을 나누는 것과 크기가 같거나 작다.
constexpr std::size_t kMaxGap = 2;

void put(Bytes& out, std::uint64_t value, std::size_t size) {
    std::array<std::uint8_t, 8> bytes{};
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<std::uint8_t>(value >> (8 * i));
    }
    out.insert(out.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size));
}

void put(Bytes& out, std::span<const std::uint8_t> bytes) {
    out.insert(out.end(), bytes.begin(), bytes.end());
}

std::uint64_t get(std::span<const std::uint8_t> bytes, std::size_t offset, std::size_t size) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < size; ++i) {
        value |= static_cast<std::uint64_t>(bytes[offset + i]) << (8 * i);
    }
    return value;
}

void seal(Bytes& bytes) {
    const std::uint32_t checksum = crc32c(std::span(bytes).subspan(kChecksumSize));
    for (std::size_t i = 0; i < kChecksumSize; ++i) {
        bytes[i] = static_cast<std::uint8_t>(checksum >> (8 * i));
    }
}

bool is_sealed(std::span<const std::uint8_t> bytes) {
    return get(bytes, 0, 4) == crc32c(bytes.subspan(kChecksumSize));
}

// 레코드의 내용을 앞에서부터 읽으며 형식에 맞는지 확인한다.
class Body {
public:
    Body(std::span<const std::uint8_t> bytes, Lsn lsn) : rest_(bytes), lsn_(lsn) {}

    std::uint64_t integer(std::size_t size) { return get(take(size), 0, size); }

    Bytes bytes(std::size_t size) {
        const auto taken = take(size);
        return {taken.begin(), taken.end()};
    }

    void expect(bool ok) const {
        if (!ok) {
            throw StorageError(StorageErrorCode::S010, "WAL LSN " + std::to_string(lsn_),
                               "레코드의 내용이 올바르지 않습니다");
        }
    }

    bool empty() const { return rest_.empty(); }

private:
    std::span<const std::uint8_t> take(std::size_t size) {
        expect(size <= rest_.size());
        const auto taken = rest_.first(size);
        rest_ = rest_.subspan(size);
        return taken;
    }

    std::span<const std::uint8_t> rest_;
    Lsn lsn_;
};

std::vector<ByteChange> decode_changes(Body& body, std::size_t count, bool has_before) {
    body.expect(count > 0);
    std::vector<ByteChange> changes;
    std::size_t end = kChecksumSize;  // 앞 구간의 끝
    for (std::size_t i = 0; i < count; ++i) {
        ByteChange change;
        change.offset = static_cast<std::uint16_t>(body.integer(2));
        const std::size_t length = body.integer(2);
        const std::size_t begin = change.offset;
        body.expect(length > 0 && begin >= end && begin + length <= kPageSize);
        body.expect(begin >= kLsnEnd || begin + length <= kLsnBegin);
        if (has_before) {
            change.before = body.bytes(length);
        }
        change.after = body.bytes(length);
        end = begin + length;
        changes.push_back(std::move(change));
    }
    return changes;
}

WalRecord decode(std::span<const std::uint8_t> bytes) {
    WalRecord record;
    record.lsn = get(bytes, 8, 8);
    record.end_lsn = record.lsn + bytes.size();
    record.prev_lsn = get(bytes, 16, 8);
    record.transaction = static_cast<std::uint32_t>(get(bytes, 28, 4));
    Body body(bytes.subspan(kWalRecordHeaderSize), record.lsn);
    body.expect(bytes[24] >= 1 && bytes[24] <= 5 && get(bytes, 25, 3) == 0);
    body.expect(record.prev_lsn < record.lsn);
    record.type = static_cast<WalRecordType>(bytes[24]);

    if (record.type != WalRecordType::Commit && record.type != WalRecordType::Rollback) {
        record.page = static_cast<PageId>(body.integer(4));
        const std::size_t count = body.integer(2);
        body.expect(body.integer(2) == 0);
        if (record.type == WalRecordType::PageImage) {
            body.expect(count == 0 || count == kPageSize);
            record.image = body.bytes(count);
        } else {
            if (record.type == WalRecordType::Undo) {
                record.undo_next = body.integer(8);
                body.expect(record.undo_next < record.lsn);
            }
            record.changes = decode_changes(body, count, record.type == WalRecordType::Change);
        }
    }
    body.expect(body.empty());
    return record;
}

}  // namespace

std::vector<std::uint8_t> encode_wal_header(const WalHeader& header) {
    Bytes out;
    out.reserve(kWalRecordHeaderSize);
    put(out, 0, kChecksumSize);  // 끝에서 채운다.
    out.insert(out.end(), kMagic.begin(), kMagic.end());
    put(out, kWalFormatVersion, 4);
    put(out, header.start_lsn, 8);
    put(out, header.database_id, 8);
    seal(out);
    return out;
}

std::vector<std::uint8_t> encode_wal_record(const WalRecord& record) {
    Bytes out;
    out.reserve(kWalRecordHeaderSize);
    put(out, 0, kChecksumSize);  // 끝에서 채운다.
    put(out, 0, 4);  // 길이는 끝에서 채운다.
    put(out, record.lsn, 8);
    put(out, record.prev_lsn, 8);
    put(out, static_cast<std::uint8_t>(record.type), 4);
    put(out, record.transaction, 4);
    if (record.type != WalRecordType::Commit && record.type != WalRecordType::Rollback) {
        const bool is_image = record.type == WalRecordType::PageImage;
        put(out, record.page, 4);
        put(out, is_image ? record.image.size() : record.changes.size(), 2);
        put(out, 0, 2);
        put(out, record.image);
        if (record.type == WalRecordType::Undo) {
            put(out, record.undo_next, 8);
        }
        for (const ByteChange& change : record.changes) {
            put(out, change.offset, 2);
            put(out, change.after.size(), 2);
            put(out, change.before);
            put(out, change.after);
        }
    }
    if (out.size() > kMaxWalRecordSize) {
        throw std::logic_error("WAL 레코드가 너무 깁니다");
    }
    for (std::size_t i = 0; i < 4; ++i) {
        out[4 + i] = static_cast<std::uint8_t>(out.size() >> (8 * i));
    }
    seal(out);
    return out;
}

std::vector<ByteChange> find_changes(const Page& before, const Page& after) {
    std::vector<ByteChange> changes;
    const auto scan = [&](std::size_t begin, std::size_t end) {
        std::size_t i = begin;
        while (true) {
            while (i < end && before[i] == after[i]) {
                ++i;
            }
            if (i == end) {
                return;
            }
            const std::size_t first = i;
            std::size_t last = i;  // 지금까지 찾은 마지막으로 다른 바이트
            while (i < end && i - last <= kMaxGap + 1) {
                if (before[i] != after[i]) {
                    last = i;
                }
                ++i;
            }
            const auto range = [first, last](const Page& page) {
                return Bytes(page.begin() + static_cast<std::ptrdiff_t>(first),
                             page.begin() + static_cast<std::ptrdiff_t>(last + 1));
            };
            changes.push_back({static_cast<std::uint16_t>(first), range(before), range(after)});
            i = last + 1;
        }
    };
    scan(kChecksumSize, kLsnBegin);
    scan(kLsnEnd, kPageSize);
    return changes;
}

void apply_after(Page& page, const std::vector<ByteChange>& changes) {
    for (const ByteChange& change : changes) {
        std::copy(change.after.begin(), change.after.end(), page.begin() + change.offset);
    }
}

void apply_before(Page& page, const std::vector<ByteChange>& changes) {
    for (const ByteChange& change : changes) {
        std::copy(change.before.begin(), change.before.end(), page.begin() + change.offset);
    }
}

// ---- WalReader ----

WalReader::WalReader(File& file) : file_(&file) {
    std::array<std::uint8_t, kWalHeaderSize> bytes{};
    const std::size_t length = read_up_to(file, bytes, 0, "WAL");
    const auto magic = std::span(bytes).subspan(kChecksumSize, kMagic.size());
    if (length < bytes.size() || !is_sealed(bytes) ||
        !std::equal(magic.begin(), magic.end(), kMagic.begin(),
                    [](std::uint8_t a, char b) { return a == static_cast<std::uint8_t>(b); })) {
        throw StorageError(StorageErrorCode::S011, "WAL", "WAL 파일이 아니거나 헤더가 깨졌습니다");
    }
    if (get(bytes, 12, 4) != kWalFormatVersion) {
        throw StorageError(StorageErrorCode::S011, "WAL", "지원하지 않는 형식 버전입니다");
    }
    header_ = {get(bytes, 16, 8), get(bytes, 24, 8)};
    position_ = header_.start_lsn;
}

std::optional<WalRecord> WalReader::next() {
    auto record = read(position_);
    if (record) {
        position_ = record->end_lsn;
    }
    return record;
}

std::optional<WalRecord> WalReader::read(Lsn lsn) {
    if (lsn < header_.start_lsn) {
        return std::nullopt;
    }
    const auto offset = static_cast<off_t>(lsn - header_.start_lsn + kWalHeaderSize);
    Bytes bytes(kWalRecordHeaderSize);
    if (read_up_to(*file_, bytes, offset, "WAL") < bytes.size()) {
        return std::nullopt;
    }
    const std::size_t length = get(bytes, 4, 4);
    if (length < kWalRecordHeaderSize || length > kMaxWalRecordSize || get(bytes, 8, 8) != lsn) {
        return std::nullopt;
    }
    bytes.resize(length);
    const auto body = std::span(bytes).subspan(kWalRecordHeaderSize);
    if (read_up_to(*file_, body, offset + static_cast<off_t>(kWalRecordHeaderSize), "WAL") <
            body.size() ||
        !is_sealed(bytes)) {
        return std::nullopt;
    }
    return decode(bytes);
}

std::uint64_t WalReader::remaining() const {
    return static_cast<std::uint64_t>(file_size(*file_, "WAL")) -
           (position_ - header_.start_lsn + kWalHeaderSize);
}

}  // namespace krql
