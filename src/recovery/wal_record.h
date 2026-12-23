#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "storage/file.h"
#include "storage/page.h"

namespace krql {

constexpr std::size_t kWalHeaderSize = 32;
constexpr std::size_t kWalRecordHeaderSize = 32;
// 한 페이지의 모든 바이트가 바뀌어도 이보다 짧다.
constexpr std::size_t kMaxWalRecordSize = 4 * kPageSize;
constexpr Lsn kFirstLsn = 32;  // 새 데이터베이스에서는 LSN과 파일 위치가 같다.

struct WalHeader {
    Lsn start_lsn = kFirstLsn;
    std::uint64_t database_id = 0;
};

enum class WalRecordType : std::uint8_t {
    PageImage = 1,  // 바뀌기 직전의 페이지 전체
    Change = 2,     // 바뀐 바이트의 이전 값과 새 값
    Commit = 3,
    Undo = 4,       // Change 하나를 되돌림
    Rollback = 5,   // 모두 되돌렸음
};

struct ByteChange {
    std::uint16_t offset = 0;
    std::vector<std::uint8_t> before;  // Undo에는 없다.
    std::vector<std::uint8_t> after;

    bool operator==(const ByteChange&) const = default;
};

// 종류에 따라 쓰지 않는 항목은 비어 있다.
struct WalRecord {
    WalRecordType type = WalRecordType::Commit;
    Lsn lsn = 0;
    Lsn prev_lsn = 0;  // 같은 트랜잭션의 앞 레코드. 없으면 0
    std::uint32_t transaction = 0;
    PageId page = 0;
    std::vector<std::uint8_t> image;  // 비어 있으면 0으로 채운 페이지
    Lsn undo_next = 0;                // 다음에 되돌릴 레코드. 없으면 0
    std::vector<ByteChange> changes;
    Lsn end_lsn = 0;  // 읽을 때 채워진다.
};

std::vector<std::uint8_t> encode_wal_header(const WalHeader& header);

// 체크섬을 포함한 전체 바이트
std::vector<std::uint8_t> encode_wal_record(const WalRecord& record);

// 두 페이지에서 다른 구간을 찾는다. checksum과 lsn 자리는 보지 않는다.
std::vector<ByteChange> find_changes(const Page& before, const Page& after);

// 구간의 새 값(또는 이전 값)을 페이지에 쓴다.
void apply_after(Page& page, const std::vector<ByteChange>& changes);
void apply_before(Page& page, const std::vector<ByteChange>& changes);

// WAL 파일을 앞에서부터 읽는다. File보다 오래 쓰면 안 된다.
class WalReader {
public:
    // 파일 헤더가 올바르지 않으면 S011을 던진다.
    explicit WalReader(File& file);

    const WalHeader& header() const { return header_; }

    // 끝이거나 레코드가 끊겨 있으면 nullopt. 체크섬은 맞지만 내용이 잘못되면 S010을 던진다.
    std::optional<WalRecord> next();

    // 레코드의 시작 위치를 알 때 하나만 읽는다.
    std::optional<WalRecord> read(Lsn lsn);

    // 다음에 읽을 위치
    Lsn position() const { return position_; }

    // position() 뒤에 남은 바이트 수. next()가 nullopt를 돌려준 뒤 0이 아니면 끊긴 것이다.
    std::uint64_t remaining() const;

private:
    File* file_;
    WalHeader header_;
    Lsn position_ = 0;
};

}  // namespace krql
