#include "recovery/wal.h"

#include <gtest/gtest.h>

#include <fstream>
#include <sstream>

#include "recovery/sim_disk.h"
#include "recovery/wal_dump.h"
#include "recovery/wal_record.h"
#include "storage/storage_test_util.h"

namespace krql {
namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint64_t kDatabaseId = 0x1122334455667788;

// tests/data/wal_examples.txt의 ```이름 블록
Bytes example(const std::string& block) {
    std::ifstream file(KRQL_WAL_EXAMPLES);
    Bytes bytes;
    std::string line;
    bool inside = false;
    while (std::getline(file, line)) {
        if (line.starts_with("```")) {
            inside = line == "```" + block;
        } else if (inside) {
            std::istringstream hex(line.substr(6));
            for (std::string byte; hex >> byte;) {
                bytes.push_back(static_cast<std::uint8_t>(std::stoul(byte, nullptr, 16)));
            }
        }
    }
    return bytes;
}

struct WalOnDisk {
    SimDisk disk;
    std::unique_ptr<Wal> wal = Wal::create(disk.wal_store(), {kFirstLsn, kDatabaseId});

    Bytes& content() { return disk.content(SimDisk::kWal); }
};

Page empty_slotted_page() {
    Page page;
    init_slotted_page(page, 3);
    return page;
}

TEST(Wal, CommitMatchesSpecExample) {
    WalOnDisk w;
    EXPECT_EQ(w.wal->log_change(3, Page{}, empty_slotted_page()), 130U);
    w.wal->commit();
    EXPECT_EQ(w.content(), example("wal-commit"));
}

TEST(Wal, RollbackMatchesSpecExample) {
    WalOnDisk w;
    w.wal->log_change(3, Page{}, empty_slotted_page());
    const WalRecord change = w.wal->read(72);
    ASSERT_EQ(change.type, WalRecordType::Change);
    EXPECT_EQ(w.wal->log_undo(change), 193U);
    w.wal->finish_rollback();
    w.wal->make_durable(w.wal->end_lsn());
    const Bytes tail(w.content().begin() + 130, w.content().end());
    EXPECT_EQ(tail, example("wal-rollback"));
}

TEST(Wal, DumpMatchesSpecExample) {
    WalOnDisk w;
    w.content() = example("wal-commit");
    std::ostringstream out;
    EXPECT_TRUE(dump_wal(*w.disk.wal_store()->open(), out, false));
    EXPECT_EQ(out.str(),
              "시작 LSN 32\n32 T1 페이지전체 3번 (0으로 채워짐)\n72 T1 변경 3번 구간 3개\n"
              "130 T1 확정\n끝 LSN 162\n");

    w.content().back() ^= 1;
    std::ostringstream broken;
    EXPECT_FALSE(dump_wal(*w.disk.wal_store()->open(), broken, true));
    EXPECT_NE(broken.str().find("  위치 23: 00 → 20\n"), std::string::npos);
    EXPECT_NE(broken.str().find("LSN 130에서 끊김: 32바이트가 남아 있음\n"), std::string::npos);
}

TEST(Wal, NoChangeWritesNothing) {
    WalOnDisk w;
    Page page = empty_slotted_page();
    set_page_lsn(page, 7);
    Page other = page;
    set_page_lsn(other, 0);  // lsn과 checksum의 차이는 변경이 아니다.
    store_u32(other, 0, 99);
    EXPECT_EQ(w.wal->log_change(3, page, other), 7U);
    w.wal->commit();
    EXPECT_EQ(w.content().size(), kWalHeaderSize);
    EXPECT_EQ(w.wal->metrics().records, 0U);
}

TEST(Wal, WritesWholePageOnlyOnceAfterCheckpoint) {
    WalOnDisk w;
    Page page = empty_slotted_page();
    const auto change = [&](std::uint8_t value) {
        Page next = page;
        next[5000] = value;
        const auto before = w.wal->metrics().records;
        set_page_lsn(next, w.wal->log_change(3, page, next));
        page = next;
        return w.wal->metrics().records - before;
    };
    EXPECT_EQ(change(1), 2U);
    EXPECT_EQ(change(2), 1U);
    w.wal->commit();
    EXPECT_EQ(change(3), 1U);
    w.wal->commit();
    const Lsn end = w.wal->end_lsn();
    w.wal->reset();
    EXPECT_EQ(w.wal->header().start_lsn, end);  // LSN은 다시 쓰이지 않는다.
    EXPECT_EQ(w.content().size(), kWalHeaderSize);
    EXPECT_EQ(change(4), 2U);
    EXPECT_EQ(change(5), 1U);
}

TEST(Wal, ChangesRoundTripForRandomPages) {
    std::mt19937 random(1);
    for (int round = 0; round < 300; ++round) {
        Page before{};
        for (std::uint8_t& byte : before) {
            byte = static_cast<std::uint8_t>(random() % 4);
        }
        Page after = before;
        // 드문드문 바뀐 페이지부터 거의 모두 바뀐 페이지까지
        const unsigned interval = 1U + random() % 40U;
        for (std::uint8_t& byte : after) {
            if (random() % interval == 0) {
                byte = static_cast<std::uint8_t>(random());
            }
        }
        std::copy_n(before.begin(), 4, after.begin());
        std::copy_n(before.begin() + 8, 8, after.begin() + 8);

        WalRecord record;
        record.type = WalRecordType::Change;
        record.lsn = kFirstLsn;
        record.changes = find_changes(before, after);
        if (record.changes.empty()) {
            continue;
        }
        WalOnDisk w;
        const Bytes bytes = encode_wal_record(record);
        w.content().insert(w.content().end(), bytes.begin(), bytes.end());
        const auto file = w.disk.wal_store()->open();
        const auto read = WalReader(*file).next();
        ASSERT_TRUE(read);
        ASSERT_EQ(read->changes, record.changes);
        Page page = before;
        apply_after(page, read->changes);
        ASSERT_EQ(page, after);
        apply_before(page, read->changes);
        ASSERT_EQ(page, before);
    }
}

TEST(Wal, AnyFlippedBitEndsReadingAtThatRecord) {
    const Bytes good = example("wal-commit");
    const std::vector<std::size_t> starts{32, 72, 130, 162};
    WalOnDisk w;
    for (std::size_t bit = 0; bit < good.size() * 8; ++bit) {
        w.content() = good;
        w.content()[bit / 8] ^= static_cast<std::uint8_t>(1U << (bit % 8));
        const auto file = w.disk.wal_store()->open();
        if (bit / 8 < kWalHeaderSize) {
            expect_storage_error(StorageErrorCode::S011, [&] { WalReader reader(*file); });
            continue;
        }
        WalReader reader(*file);
        while (reader.next()) {
        }
        const auto damaged = std::upper_bound(starts.begin(), starts.end(), bit / 8) - 1;
        ASSERT_EQ(reader.position(), *damaged) << bit;
        ASSERT_EQ(reader.remaining(), good.size() - *damaged) << bit;
    }
}

TEST(Wal, OpenCutsBrokenTail) {
    WalOnDisk w;
    const Bytes good = example("wal-commit");
    w.content() = good;
    w.content().insert(w.content().end(), 50, 0xAB);
    const auto wal = Wal::open(w.disk.wal_store());
    EXPECT_EQ(wal->scan().records, 3U);
    EXPECT_EQ(wal->scan().discarded, 50U);
    EXPECT_EQ(wal->scan().unfinished, 0U);
    EXPECT_EQ(wal->end_lsn(), 162U);
    EXPECT_EQ(w.content(), good);

    w.content().resize(140);  // 확정 레코드가 잘렸다.
    const auto cut = Wal::open(w.disk.wal_store());
    EXPECT_EQ(cut->scan().unfinished, 72U);
    EXPECT_EQ(cut->scan().discarded, 10U);
}

TEST(Wal, ValidChecksumWithWrongContentIsS010) {
    const auto expect_broken = [](WalRecord record) {
        record.lsn = kFirstLsn;
        WalOnDisk w;
        const Bytes bytes = encode_wal_record(record);
        w.content().insert(w.content().end(), bytes.begin(), bytes.end());
        const auto file = w.disk.wal_store()->open();
        expect_storage_error(StorageErrorCode::S010, [&] { WalReader(*file).next(); });
    };
    const auto change = [](std::vector<ByteChange> changes) {
        WalRecord record;
        record.type = WalRecordType::Change;
        record.changes = std::move(changes);
        return record;
    };
    expect_broken(change({}));
    expect_broken(change({{0, {1}, {2}}}));                    // checksum 자리
    expect_broken(change({{7, {1, 1}, {2, 2}}}));              // lsn 자리와 겹침
    expect_broken(change({{15, {1}, {2}}}));                   // lsn 자리
    expect_broken(change({{8191, {1, 1}, {2, 2}}}));           // 페이지 밖
    expect_broken(change({{100, {1}, {2}}, {100, {1}, {2}}}));  // 겹침
    expect_broken(change({{100, {}, {2, 2, 2}}}));             // 이전 값이 없음
    WalRecord image;
    image.type = WalRecordType::PageImage;
    image.image.assign(100, 1);
    expect_broken(image);
    WalRecord unknown;
    unknown.type = static_cast<WalRecordType>(6);
    expect_broken(unknown);
}

TEST(Wal, PageAtStartLsnNeedsWholePage) {
    WalOnDisk w;
    Page page = empty_slotted_page();
    set_page_lsn(page, kFirstLsn);
    Page next = page;
    next[5000] = 1;
    w.wal->log_change(3, page, next);
    EXPECT_EQ(w.wal->metrics().records, 2U);
}

TEST(Wal, NearbyChangesAreMerged) {
    const auto count = [](std::size_t gap) {
        Page after{};
        after[100] = 1;
        after[101 + gap] = 1;
        return find_changes(Page{}, after).size();
    };
    EXPECT_EQ(count(2), 1U);
    EXPECT_EQ(count(3), 2U);
}

// 체크섬이 맞아도 다른 위치에 쓰였던 레코드는 받아들이지 않는다.
TEST(Wal, RecordFromOtherPositionEndsReading) {
    WalOnDisk w;
    w.content() = example("wal-commit");
    const Bytes commit(w.content().end() - 32, w.content().end());
    w.content().insert(w.content().end(), commit.begin(), commit.end());
    const auto file = w.disk.wal_store()->open();
    WalReader reader(*file);
    while (reader.next()) {
    }
    EXPECT_EQ(reader.position(), 162U);
    EXPECT_EQ(reader.remaining(), 32U);
}

TEST(Wal, MissingWalIsS011) {
    WalOnDisk w;
    w.disk.remove(SimDisk::kWal);
    expect_storage_error(StorageErrorCode::S011, [&] { Wal::open(w.disk.wal_store()); });
}

TEST(Wal, StopsAfterFailedFsync) {
    WalOnDisk w;
    w.wal->log_change(3, Page{}, empty_slotted_page());
    w.disk.fsync_error = EIO;
    expect_storage_error(StorageErrorCode::S006, [&] { w.wal->commit(); });
    w.disk.fsync_error = 0;
    expect_storage_error(StorageErrorCode::S006, [&] { w.wal->commit(); });
    expect_storage_error(StorageErrorCode::S006, [&] { w.wal->reset(); });
}

}  // namespace
}  // namespace krql
