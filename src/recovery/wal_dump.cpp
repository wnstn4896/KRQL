#include "recovery/wal_dump.h"

#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

#include "recovery/wal_record.h"

namespace krql {
namespace {

void write_hex(std::ostream& out, const std::vector<std::uint8_t>& bytes) {
    constexpr const char* kDigits = "0123456789abcdef";
    for (const std::uint8_t byte : bytes) {
        out << ' ' << kDigits[byte >> 4U] << kDigits[byte & 0x0FU];
    }
}

void write_record(std::ostream& out, const WalRecord& record) {
    out << record.lsn << " T" << record.transaction << ' ';
    const std::string page = " " + std::to_string(record.page) + "번";
    const std::string ranges = " 구간 " + std::to_string(record.changes.size()) + "개";
    switch (record.type) {
        case WalRecordType::PageImage:
            out << "페이지전체" << page
                << (record.image.empty()
                        ? " (0으로 채워짐)"
                        : " (" + std::to_string(record.image.size()) + "바이트)");
            break;
        case WalRecordType::Change: out << "변경" << page << ranges; break;
        case WalRecordType::Commit: out << "확정"; break;
        case WalRecordType::Undo:
            out << "되돌림" << page << ranges << ", 다음 " << record.undo_next;
            break;
        case WalRecordType::Rollback: out << "취소"; break;
    }
    out << '\n';
}

}  // namespace

bool dump_wal(File& file, std::ostream& out, bool show_bytes) {
    WalReader reader(file);
    out << "시작 LSN " << reader.header().start_lsn << '\n';
    while (const auto record = reader.next()) {
        write_record(out, *record);
        if (!show_bytes) {
            continue;
        }
        for (const ByteChange& change : record->changes) {
            out << "  위치 " << change.offset << ':';
            write_hex(out, change.before);
            out << " →";
            write_hex(out, change.after);
            out << '\n';
        }
    }
    if (const std::uint64_t remaining = reader.remaining(); remaining > 0) {
        out << "LSN " << reader.position() << "에서 끊김: " << remaining
            << "바이트가 남아 있음\n";
        return false;
    }
    out << "끝 LSN " << reader.position() << '\n';
    return true;
}

}  // namespace krql
