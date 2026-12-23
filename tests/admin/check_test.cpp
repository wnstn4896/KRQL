#include "admin/check.h"

#include <gtest/gtest.h>

#include <functional>
#include <random>
#include <regex>
#include <sstream>

#include "admin/offline_check.h"
#include "admin/session.h"
#include "admin/shell.h"
#include "executor/executor_test_util.h"
#include "executor/row_codec.h"
#include "storage/node_page.h"

namespace krql {
namespace {

// 디스크에 있는 페이지를 고치고 체크섬을 다시 맞춘다.
void edit(SimDisk& disk, PageId id, const std::function<void(Page&)>& change) {
    auto& content = disk.content(SimDisk::kData);
    const auto begin = content.begin() + static_cast<std::ptrdiff_t>(id * kPageSize);
    Page page;
    std::copy_n(begin, kPageSize, page.begin());
    change(page);
    update_checksum(page);
    std::copy(page.begin(), page.end(), begin);
}

// 체크섬을 맞추지 않고 한 바이트를 바꾼다.
void break_page(SimDisk& disk, PageId id) {
    disk.content(SimDisk::kData)[id * kPageSize + 100] ^= 0xFF;
}

// 테이블 [가](행 페이지 여러 개, 인덱스 셋)와 [나], 빈 페이지 3개가 있다.
class CheckTest : public testing::Test {
protected:
    CheckTest() {
        db.run("테이블 [가]를 생성 ([번호] 정수 기본키, [글] 문자열(500), [수] 정수);");
        db.run("[가]의 [글]에 인덱스 [글색인]을 생성;");
        db.run("테이블 [나]를 생성 ([이름] 문자열(5));");
        db.run("[나]에 ('하나')를 삽입;");
        db.run("테이블 [임시]를 생성 ([번호] 정수 기본키);");
        db.run("[임시]에 (1)을 삽입;");
        db.run("시작;");
        for (int i = 0; i < 40; ++i) {
            const std::string number = std::to_string(100 + i);
            db.run("[가]에 (" + number + ", '" + number + repeat("가", 200) + "', 7)을 삽입;");
        }
        db.run("확정;");
        db.run("테이블 [임시]를 제거;");
        db.run("[가]의 [수]에 인덱스 [수색인]을 생성;");
        db.engine().close();
    }

    const TableInfo& table(const std::string& name) {
        return *db.executor().catalog().find_table(name);
    }
    const IndexInfo& index(const std::string& name) {
        return *db.executor().catalog().find_index(name);
    }
    // i번째 행 페이지
    PageId row_page(const std::string& name, std::size_t i) {
        return directory_entry(db.pool().fetch(table(name).directory).page(), i).page;
    }
    PageId child(PageId node, std::size_t i) {
        return NodeView(db.pool().fetch(node).page()).child(i);
    }
    std::size_t row_count(PageId page) {
        const PageGuard guard = db.pool().fetch(page);
        const SlottedPageView view(guard.page());
        std::size_t count = 0;
        for (std::size_t i = 0; i < view.slot_count(); ++i) {
            count += view.read(static_cast<SlotId>(i)) ? 1U : 0U;
        }
        return count;
    }

    CheckReport check() {
        const auto file = db.disk().open_data();
        return check_database(*file, db.engine().wal().end_lsn());
    }

    void expect_problems(const std::vector<std::string>& expected, bool ownership_checked = true) {
        const CheckReport report = check();
        EXPECT_EQ(report.problems, expected);
        EXPECT_EQ(report.problem_count, expected.size());
        EXPECT_EQ(report.ownership_checked, ownership_checked);
    }

    Database db;
};

std::string page(PageId id) {
    return "페이지 " + std::to_string(id);
}

TEST_F(CheckTest, HealthyDatabaseHasNoProblems) {
    expect_problems({});
    const CheckReport report = check();
    EXPECT_EQ(report.pages, db.pool().page_count());
    EXPECT_EQ(report.tables, 2U);
    EXPECT_EQ(report.indexes, 3U);
    EXPECT_EQ(report.rows, 41U);
    EXPECT_TRUE(std::regex_match(
        describe(report),
        std::regex("점검: " + std::to_string(report.pages) +
                   "페이지, 테이블 2개, 인덱스 3개, 행 41개 \\(\\d+\\.\\dms\\)\n문제 없음")));
    // 결함을 심는 테스트가 뜻하는 구조인지 확인한다.
    const PageGuard root = db.pool().fetch(index("글색인").root);
    EXPECT_EQ(NodeView(root.page()).level(), 1);
    EXPECT_GE(NodeView(root.page()).count(), 2U);
    EXPECT_GE(directory_count(db.pool().fetch(table("가").directory).page()), 3U);
    EXPECT_GE(db.pool().state().free_pages, 2U);
}

TEST_F(CheckTest, FindsMissingIndexEntry) {
    const PageId leaf = child(index("글색인").root, 1);
    edit(db.disk(), leaf, [](Page& p) { Node(p).erase(0); });
    edit(db.disk(), index("가.기본키").root, [](Page& p) {
        Node(p).erase(3);
        Node(p).erase(3);
    });
    expect_problems({"인덱스 [가.기본키]: 테이블 [가]의 행 2개가 없습니다",
                     "인덱스 [글색인]: 테이블 [가]의 행 1개가 없습니다"});
}

TEST_F(CheckTest, FindsExtraIndexEntry) {
    const PageId rows = row_page("가", 0);
    edit(db.disk(), index("가.기본키").root, [&](Page& p) {
        Node node(p);
        ASSERT_TRUE(node.insert(node.count(), make_leaf_cell(std::int64_t{500}, {rows, 77})));
        ASSERT_TRUE(node.insert(node.count(), make_leaf_cell(std::int64_t{501}, {9999, 0})));
    });
    expect_problems({"인덱스 [가.기본키]: 테이블 [가]의 행과 맞지 않는 항목이 2개 있습니다"});
}

TEST_F(CheckTest, FindsEntryWithWrongKey) {
    edit(db.disk(), index("가.기본키").root, [](Page& p) {
        Node node(p);
        const RowId rid = node.rid(39);
        node.erase(39);
        ASSERT_TRUE(node.insert(39, make_leaf_cell(std::int64_t{777}, rid)));
    });
    expect_problems({"인덱스 [가.기본키]: 테이블 [가]의 행 1개가 없습니다",
                     "인덱스 [가.기본키]: 테이블 [가]의 행과 맞지 않는 항목이 1개 있습니다"});
}

TEST_F(CheckTest, FindsWrongFreeBytes) {
    const PageId rows = row_page("가", 1);
    std::size_t real = 0;
    edit(db.disk(), table("가").directory, [&](Page& p) {
        real = directory_entry(p, 1).free_bytes;
        set_directory_free_bytes(p, 1, 5);
    });
    expect_problems({page(rows) + ": 목록에는 남은 공간이 5바이트로 적혀 있지만 실제로는 " +
                     std::to_string(real) + "바이트입니다"});
}

TEST_F(CheckTest, FindsLostPage) {
    // 목록의 마지막 항목(테이블 [나]의 유일한 행 페이지)을 지운다.
    const PageId rows = row_page("나", 0);
    edit(db.disk(), table("나").directory, [](Page& p) { store_u16(p, 20, 0); });
    expect_problems({page(rows) + ": 어디에도 속하지 않습니다"});
}

TEST_F(CheckTest, FindsPageInTwoPlaces) {
    const PageId shared = row_page("가", 0);
    edit(db.disk(), table("나").directory, [&](Page& p) { store_u32(p, 28, shared); });
    expect_problems({page(shared) + ": 두 곳에 속해 있습니다 (테이블 [가], 테이블 [나])"}, false);
}

TEST_F(CheckTest, FindsWrongFreeCountAndBrokenFreeList) {
    const std::uint32_t count = db.pool().state().free_pages;
    const PageId head = header_free_head(db.pool().fetch(0).page());
    const PageId second = free_page_next(db.pool().fetch(head).page());
    edit(db.disk(), 0, [&](Page& p) { set_header_free_count(p, count + 1); });
    expect_problems({"페이지 0: 빈 페이지가 " + std::to_string(count + 1) +
                     "개로 적혀 있지만 실제로는 " + std::to_string(count) + "개입니다"});

    edit(db.disk(), 0, [&](Page& p) { set_header_free_count(p, count); });
    const PageId rows = row_page("나", 0);
    edit(db.disk(), head, [&](Page& p) { init_free_page(p, head, rows); });
    expect_problems({page(rows) + ": 두 곳에 속해 있습니다 (테이블 [나], 빈 페이지)"}, false);

    // 순환하는 목록에서도 끝난다.
    edit(db.disk(), head, [&](Page& p) { init_free_page(p, head, second); });
    edit(db.disk(), second, [&](Page& p) { init_free_page(p, second, head); });
    expect_problems({page(head) + ": 두 곳에 속해 있습니다 (빈 페이지, 빈 페이지)"}, false);
}

TEST_F(CheckTest, FindsUndecodableRows) {
    const PageId rows = row_page("나", 0);
    const auto replace = [&](const std::vector<std::uint8_t>& bytes) {
        edit(db.disk(), rows, [&](Page& p) {
            init_slotted_page(p, rows);
            ASSERT_TRUE(SlottedPage(p).insert(bytes));
        });
        const auto free = static_cast<std::uint16_t>(kPageSize - 24 - 4 - bytes.size());
        edit(db.disk(), table("나").directory, [&](Page& p) { set_directory_free_bytes(p, 0, free); });
    };
    const std::string where = "테이블 [나]: " + page(rows) + " 슬롯 0의 행: ";
    replace({9, 0, 'a'});
    expect_problems({where + "행의 내용이 정의보다 짧습니다"});
    replace(encode_row({Value(std::string("가나다라마바"))}));
    expect_problems({where + "열 [이름]의 값이 정의보다 깁니다"});
    replace(encode_row({Value(std::string("가나다라마"))}));
    expect_problems({});
}

TEST_F(CheckTest, IndexEntriesOfUndecodableRowAreNotExtra) {
    const RowId rid = NodeView(db.pool().fetch(index("가.기본키").root).page()).rid(0);
    edit(db.disk(), rid.page, [&](Page& p) {
        SlottedPage slotted(p);
        const RowBytes row = *slotted.read(rid.slot);
        std::vector<std::uint8_t> changed(row.begin(), row.end());
        ++changed[8];  // 번호 8바이트 뒤에 있는 [글]의 길이
        ASSERT_TRUE(slotted.update(rid.slot, changed));
    });
    expect_problems({"테이블 [가]: " + page(rid.page) + " 슬롯 " + std::to_string(rid.slot) +
                     "의 행: 행의 내용이 정의보다 짧습니다"});
}

// 목록이 두 페이지로 나뉜 테이블도 끝까지 따라간다.
TEST_F(CheckTest, FollowsEveryDirectoryPage) {
    const PageId rows = row_page("나", 0);
    const PageId added = header_free_head(db.pool().fetch(0).page());
    const PageId next = free_page_next(db.pool().fetch(added).page());
    DirectoryEntry entry;
    edit(db.disk(), table("나").directory, [&](Page& p) {
        entry = directory_entry(p, 0);
        init_directory_page(p, page_id(p));
        set_directory_next(p, added);
    });
    edit(db.disk(), added, [&](Page& p) {
        init_directory_page(p, added);
        append_directory_entry(p, entry);
    });
    edit(db.disk(), 0, [&](Page& p) {
        set_header_free_head(p, next);
        set_header_free_count(p, header_free_count(p) - 1);
    });
    ASSERT_EQ(entry.page, rows);
    expect_problems({});
    EXPECT_EQ(check().rows, 41U);
}

// 지정한 페이지를 읽을 때 EIO로 실패한다.
class FailingFile final : public File {
public:
    FailingFile(File& base, off_t fail_at) : base_(&base), fail_at_(fail_at) {}
    ssize_t pread(void* buffer, std::size_t size, off_t offset) override {
        if (offset == fail_at_) {
            errno = EIO;
            return -1;
        }
        return base_->pread(buffer, size, offset);
    }
    ssize_t pwrite(const void*, std::size_t, off_t) override { return -1; }
    int fsync() override { return -1; }
    int ftruncate(off_t) override { return -1; }
    off_t size() override { return base_->size(); }

private:
    File* base_;
    off_t fail_at_;
};

// 읽기 실패는 데이터의 문제가 아니므로 검사를 멈춘다.
TEST_F(CheckTest, ReadFailureStopsTheCheck) {
    const auto data = db.disk().open_data();
    const auto wal = db.disk().wal_store()->open();
    FailingFile file(*data, static_cast<off_t>(5 * kPageSize));
    expect_storage_error(StorageErrorCode::S006, [&] { check_database(file, std::nullopt); });
    expect_storage_error(StorageErrorCode::S006, [&] { check_offline(file, wal.get()); });
    // 메모리에서 복구하는 중에도 같다.
    FailingFile broken_wal(*wal, 0);
    expect_storage_error(StorageErrorCode::S006, [&] { check_offline(*data, &broken_wal); });
}

// 읽지 못한 행을 가리키는 인덱스 항목은 따로 문제로 세지 않는다.
TEST_F(CheckTest, UnreadableRowsAreReportedOnce) {
    const PageId rows = row_page("가", 1);
    const std::size_t lost = row_count(rows);
    ASSERT_GT(lost, 0U);
    break_page(db.disk(), rows);
    const CheckReport report = check();
    ASSERT_EQ(report.problems.size(), 1U);
    EXPECT_TRUE(report.problems[0].starts_with(page(rows) + ": 체크섬이 맞지 않습니다 (저장된 값 "));
    EXPECT_EQ(report.rows, 41 - lost);
    EXPECT_TRUE(report.ownership_checked);

    // 목록 페이지를 읽지 못하면 테이블 전체와 소속을 알 수 없다.
    break_page(db.disk(), rows);
    break_page(db.disk(), table("가").directory);
    const CheckReport all = check();
    EXPECT_EQ(all.problem_count, 1U);
    EXPECT_EQ(all.rows, 1U);
    EXPECT_FALSE(all.ownership_checked);
}

TEST_F(CheckTest, UnreadableIndexNodes) {
    const PageId root = index("글색인").root;
    const PageId leaf = child(root, 1);
    const std::size_t entries = NodeView(db.pool().fetch(leaf).page()).count();
    break_page(db.disk(), leaf);
    CheckReport report = check();
    ASSERT_EQ(report.problems.size(), 2U);
    EXPECT_EQ(report.problems[1],
              "인덱스 [글색인]: 테이블 [가]의 행 " + std::to_string(entries) + "개가 없습니다");
    EXPECT_TRUE(report.ownership_checked);  // 리프 아래에는 다른 페이지가 없다.

    break_page(db.disk(), leaf);
    break_page(db.disk(), root);
    report = check();
    ASSERT_EQ(report.problems.size(), 2U);
    EXPECT_EQ(report.problems[1], "인덱스 [글색인]: 테이블 [가]의 행 40개가 없습니다");
    EXPECT_FALSE(report.ownership_checked);
}

TEST_F(CheckTest, FindsBrokenTreeStructure) {
    const PageId root = index("글색인").root;
    const PageId first = child(root, 0);
    const PageId second = child(root, 1);
    const auto original = db.disk().content(SimDisk::kData);
    const auto restore = [&] { db.disk().content(SimDisk::kData) = original; };

    edit(db.disk(), first, [](Page& p) { Node(p).set_link(kNoPage); });
    expect_problems({page(second) + ": 앞 리프(" + page(first) + ")와 연결되어 있지 않습니다"});
    restore();

    const PageId last = child(root, NodeView(db.pool().fetch(root).page()).count());
    edit(db.disk(), last, [&](Page& p) { Node(p).set_link(first); });
    expect_problems({page(last) + ": 마지막 리프 뒤에 연결이 남아 있습니다"});
    restore();

    // 첫 리프의 마지막 키를 다음 리프의 범위로 옮긴다.
    edit(db.disk(), first, [](Page& p) {
        Node node(p);
        const RowId rid = node.rid(node.count() - 1);
        node.erase(node.count() - 1);
        ASSERT_TRUE(node.insert(node.count(), make_leaf_cell(std::string("힣"), rid)));
    });
    expect_problems({page(first) + ": 부모가 정한 범위를 벗어난 항목이 있습니다",
                     "인덱스 [글색인]: 테이블 [가]의 행 1개가 없습니다",
                     "인덱스 [글색인]: 테이블 [가]의 행과 맞지 않는 항목이 1개 있습니다"});
    restore();

    // 둘째 리프의 첫 키를 앞 리프의 범위로 옮긴다.
    edit(db.disk(), second, [](Page& p) {
        Node node(p);
        const RowId rid = node.rid(0);
        node.erase(0);
        ASSERT_TRUE(node.insert(0, make_leaf_cell(std::string("0"), rid)));
    });
    expect_problems({page(second) + ": 부모가 정한 범위를 벗어난 항목이 있습니다",
                     "인덱스 [글색인]: 테이블 [가]의 행 1개가 없습니다",
                     "인덱스 [글색인]: 테이블 [가]의 행과 맞지 않는 항목이 1개 있습니다"});
    restore();

    edit(db.disk(), second, [&](Page& p) { init_node_page(p, second, KeyType::Int, 0); });
    EXPECT_EQ(check().problems.at(0), page(second) + ": 노드의 키 종류가 트리와 다릅니다");
    restore();
    edit(db.disk(), second, [&](Page& p) {
        init_node_page(p, second, KeyType::String, 1);
        Node(p).set_link(first);
    });
    EXPECT_EQ(check().problems.at(0), page(second) + ": 노드의 높이가 부모와 맞지 않습니다");
    restore();
    edit(db.disk(), second, [&](Page& p) { init_slotted_page(p, second); });
    EXPECT_EQ(check().problems.at(0), page(second) + ": B+Tree 노드가 아닙니다");
    restore();
    edit(db.disk(), index("수색인").root, [&](Page& p) {
        init_node_page(p, index("수색인").root, KeyType::String, 0);
    });
    expect_problems({"인덱스 [수색인]: 키의 종류가 열 [수]의 자료형과 다릅니다"});
}

TEST_F(CheckTest, FindsWrongPageTypesAndReferences) {
    const PageId directory = table("나").directory;
    const PageId rows = row_page("나", 0);
    const auto original = db.disk().content(SimDisk::kData);
    edit(db.disk(), rows, [&](Page& p) { init_directory_page(p, rows); });
    expect_problems({page(rows) + ": 행을 담는 페이지가 아닙니다"});
    edit(db.disk(), directory, [&](Page& p) { init_slotted_page(p, directory); });
    expect_problems({page(directory) + ": 목록 페이지가 아닙니다"}, false);
    db.disk().content(SimDisk::kData) = original;
    edit(db.disk(), directory, [](Page& p) { store_u32(p, 28, 9999); });
    expect_problems({page(directory) + ": 없는 페이지를 가리킵니다 (9999번, 전체 " +
                     std::to_string(db.pool().page_count()) + "개)"},
                    false);
    db.disk().content(SimDisk::kData) = original;
    const PageId head = header_free_head(db.pool().fetch(0).page());
    edit(db.disk(), head, [&](Page& p) { init_slotted_page(p, head); });
    expect_problems({page(head) + ": 빈 페이지 목록에 있지만 빈 페이지가 아닙니다"}, false);
    db.disk().content(SimDisk::kData) = original;
    edit(db.disk(), rows, [&](Page& p) { set_page_lsn(p, db.engine().wal().end_lsn() + 1); });
    const CheckReport report = check();
    ASSERT_EQ(report.problem_count, 1U);
    EXPECT_TRUE(report.problems[0].starts_with(page(rows) + ": WAL보다 나중의 변경이"));
}

TEST_F(CheckTest, FindsDuplicatePrimaryKeys) {
    // 두 행의 번호를 100으로 바꾸고 인덱스도 똑같이 맞춘다.
    const auto entry_of = [&](int i) {
        return NodeView(db.pool().fetch(index("가.기본키").root).page()).rid(
            static_cast<std::size_t>(i));
    };
    const RowId moved = entry_of(1);
    edit(db.disk(), moved.page, [&](Page& p) {
        SlottedPage slotted(p);
        auto row = decode_row(*slotted.read(moved.slot), table("가").columns, "");
        row[0] = std::int64_t{100};
        ASSERT_TRUE(slotted.update(moved.slot, encode_row(row)));
    });
    edit(db.disk(), index("가.기본키").root, [&](Page& p) {
        Node node(p);
        node.erase(1);
        const IndexKey key = std::int64_t{100};
        ASSERT_TRUE(node.insert(node.lower_bound(key, moved), make_leaf_cell(key, moved)));
    });
    expect_problems({"테이블 [가]: 기본키가 앞의 행과 같은 행이 1개 있습니다"});
}

TEST_F(CheckTest, FindsBrokenCatalog) {
    const PageId rows = index("수색인").location.page;
    const auto original = db.disk().content(SimDisk::kData);
    const auto with_catalog = [&](const std::function<void(SlottedPage&)>& change) {
        db.disk().content(SimDisk::kData) = original;
        edit(db.disk(), rows, [&](Page& p) {
            SlottedPage slotted(p);
            change(slotted);
            // 남은 바이트가 달라지지 않게 목록도 맞춘다.
            const auto free = static_cast<std::uint16_t>(slotted.free_bytes());
            const PageId root = header_catalog_root(db.pool().fetch(0).page());
            edit(db.disk(), root, [&](Page& d) { set_directory_free_bytes(d, 0, free); });
        });
        return check();
    };
    const auto replace = [](SlottedPage& p, RowId at, const std::vector<std::uint8_t>& bytes) {
        ASSERT_TRUE(p.update(at.slot, bytes));
    };

    // 기본키 인덱스의 정의가 없다. 그 노드는 어디에도 속하지 않는다.
    CheckReport report =
        with_catalog([&](SlottedPage& p) { p.erase(index("가.기본키").location.slot); });
    EXPECT_EQ(report.problems, (std::vector<std::string>{
                                   "테이블 [가]: 기본키 인덱스가 없습니다",
                                   page(index("가.기본키").root) + ": 어디에도 속하지 않습니다"}));

    report = with_catalog([&](SlottedPage& p) {
        IndexInfo info = index("수색인");
        info.table = "다";
        replace(p, info.location, encode_index(info));
    });
    EXPECT_EQ(report.problems,
              std::vector<std::string>{"인덱스 [수색인]: 테이블 [다]의 정의가 없습니다"});

    report = with_catalog([&](SlottedPage& p) {
        IndexInfo info = index("수색인");
        info.column = 9;
        replace(p, info.location, encode_index(info));
    });
    EXPECT_EQ(report.problems,
              std::vector<std::string>{"인덱스 [수색인]: 테이블 [가]에 없는 열을 가리킵니다"});

    report = with_catalog([&](SlottedPage& p) {
        IndexInfo info = index("수색인");
        info.name = "글색인";
        replace(p, info.location, encode_index(info));
    });
    EXPECT_EQ(report.problems, std::vector<std::string>{
                                   page(rows) + ": 카탈로그에 같은 이름의 정의가 두 개 있습니다"});
    EXPECT_FALSE(report.ownership_checked);

    // 해석하지 못한 정의가 있어도 나머지 테이블은 검사한다.
    report = with_catalog(
        [&](SlottedPage& p) { replace(p, index("가.기본키").location, {7, 7, 7}); });
    EXPECT_EQ(report.problems, std::vector<std::string>{
                                   page(rows) + ": 알 수 없는 종류의 카탈로그 정의입니다"});
    EXPECT_EQ(report.rows, 41U);
    EXPECT_FALSE(report.ownership_checked);

    db.disk().content(SimDisk::kData) = original;
    edit(db.disk(), 0, [](Page& p) { set_header_catalog_root(p, kNoPage); });
    expect_problems({"페이지 0: 카탈로그가 없습니다"}, false);
}

TEST_F(CheckTest, ReportsManyProblemsTogether) {
    break_page(db.disk(), row_page("나", 0));
    edit(db.disk(), index("가.기본키").root, [](Page& p) { Node(p).erase(0); });
    edit(db.disk(), 0, [](Page& p) { set_header_free_count(p, header_free_count(p) + 1); });
    const CheckReport report = check();
    EXPECT_EQ(report.problem_count, 3U);
    EXPECT_TRUE(describe(report).ends_with("\n문제 3개"));

    CheckReport many;
    for (int i = 1; i <= 103; ++i) {
        many.add_problem("문제" + std::to_string(i));
    }
    const std::string text = describe(many);
    EXPECT_NE(text.find("문제100\n그 밖의 문제 3개\n페이지의 소속은 검사하지 못했습니다\n문제 103개"),
              std::string::npos);
}

TEST_F(CheckTest, TruncatedFileAndBrokenHeader) {
    auto& content = db.disk().content(SimDisk::kData);
    const auto original = content;
    const PageId last = db.pool().page_count() - 1;
    content.resize(content.size() - 1);
    CheckReport report = check();
    EXPECT_EQ(report.problems.at(0), "데이터 파일: 파일이 잘렸습니다 (페이지 " +
                                         std::to_string(last + 1) + "개가 필요하지만 " +
                                         std::to_string(content.size()) + "바이트입니다)");
    content = original;
    content.resize(content.size() + 5000);  // 늘리다 멈춘 흔적은 문제가 아니다.
    expect_problems({});

    // 파일 헤더를 읽지 못해도 나머지 페이지는 하나씩 검사한다.
    content = original;
    break_page(db.disk(), 0);
    break_page(db.disk(), last);
    report = check();
    ASSERT_EQ(report.problem_count, 2U);
    EXPECT_TRUE(report.problems[0].starts_with("페이지 0: 체크섬"));
    EXPECT_TRUE(report.problems[1].starts_with(page(last) + ": 체크섬"));
    EXPECT_EQ(report.pages, last + 1);
    EXPECT_FALSE(report.ownership_checked);
}

// 오래 걸리는 시험은 나누어 함께 실행한다.
constexpr std::size_t kShards = 4;
class CheckShardTest : public CheckTest, public testing::WithParamInterface<std::size_t> {};
INSTANTIATE_TEST_SUITE_P(Shard, CheckShardTest, testing::Range(std::size_t{0}, kShards));

TEST_P(CheckShardTest, FindsAnyFlippedBit) {
    std::mt19937 random(static_cast<unsigned>(GetParam()));
    auto& content = db.disk().content(SimDisk::kData);
    for (std::size_t block = GetParam() * 256; block < content.size(); block += kShards * 256) {
        const std::size_t at = block + random() % 256;
        const auto bit = static_cast<std::uint8_t>(1U << (random() % 8));
        content[at] ^= bit;
        const CheckReport report = check();
        const std::string name = page(static_cast<PageId>(at / kPageSize)) + ": ";
        ASSERT_TRUE(report.problem_count > 0 && report.problems[0].starts_with(name)) << at;
        content[at] ^= bit;
    }
    expect_problems({});
}

// 구조를 아무렇게나 바꾸고 체크섬을 맞춰도 멈추거나 잘못된 메모리를 읽지 않는다.
TEST_P(CheckShardTest, SurvivesRandomDamageWithValidChecksums) {
    std::mt19937 random(static_cast<unsigned>(GetParam()) + 100);
    auto& content = db.disk().content(SimDisk::kData);
    const auto original = content;
    const PageId pages = db.pool().page_count();
    std::size_t found = 0;
    for (int i = 0; i < 400; ++i) {
        for (std::size_t n = random() % 3 + 1; n > 0; --n) {
            edit(db.disk(), random() % pages, [&](Page& p) {
                const std::size_t at = 16 + random() % (random() % 2 == 0 ? 40 : 8176);
                p[at] = static_cast<std::uint8_t>(random() % 3 == 0 ? random() : random() % 32);
            });
        }
        found += check().ok() ? 0U : 1U;
        content = original;
    }
    EXPECT_GT(found, 130U);
}

// 무작위로 바꾸고, 취소하고, 복구해도 문제가 나오지 않는다.
TEST_F(CheckTest, RandomStatementsLeaveNoProblems) {
    std::mt19937 random(3);
    const auto number = [&random] { return std::to_string(random() % 200); };
    for (int step = 1; step <= 400; ++step) {
        const bool grouped = random() % 4 == 0;
        if (grouped) {
            db.run("시작;");
        }
        for (std::size_t n = grouped ? random() % 20 : 1; n > 0; --n) {
            std::string text;
            switch (random() % 5) {
                case 0: text = "[가]에서 [번호] = " + number() + "인 행을 삭제;"; break;
                case 1: text = "[가]에서 [수] = " + number() + "인 행의 [수]를 " + number() + "로 수정;"; break;
                case 2:
                    text = "[가]에서 [번호] = " + number() + "인 행의 [글]을 '" +
                           repeat("나", random() % 500) + "'로 수정;";
                    break;
                default:
                    text = "[가]에 (" + number() + ", '" + repeat("다", random() % 500) + "', " +
                           number() + ")를 삽입;";
            }
            try {
                db.run(text);
            } catch (const ExecuteError& error) {
                ASSERT_EQ(error.code(), ExecuteErrorCode::E011);  // 기본키 중복
            }
        }
        if (grouped) {
            db.run(random() % 2 == 0 ? "확정;" : "취소;");
        }
        if (step % 20 == 0) {
            if (random() % 2 == 0) {
                db.reopen();
            } else {
                db.engine().close();
            }
            const CheckReport report = check();
            ASSERT_TRUE(report.ok()) << step << "\n" << describe(report);
            ASSERT_EQ(report.rows, db.rows("[가]에서 모든 행을 조회;").size() + 1);
        }
    }
}

TEST_F(CheckTest, StatementReportsAndKeepsRunning) {
    TempDirectory directory;
    std::ostringstream out;
    std::ostringstream err;
    Log log(directory.path() / "krql.log", err);
    log_engine(log, db.engine());
    Session session(db.engine(), db.executor(), &log);
    const auto run = [&](const std::string& text) {
        out.str("");
        err.str("");
        std::istringstream in(text);
        return run_interactive(session, in, out, err);
    };
    // 메모리에만 있던 변경도 파일에 쓴 뒤 검사한다.
    EXPECT_EQ(run("[나]에 ('둘')을 삽입;\n점검;\n"), kExitOk);
    EXPECT_NE(out.str().find("행 42개 ("), std::string::npos) << out.str();
    EXPECT_NE(out.str().find("\n문제 없음\n"), std::string::npos);
    EXPECT_EQ(db.engine().wal().size(), 0U);
    EXPECT_EQ(err.str(), "");

    EXPECT_EQ(run("시작;\n점검;\n취소;\n"), kExitOk);
    EXPECT_EQ(err.str(), "E017 1번째 문장: 트랜잭션 중에는 점검할 수 없습니다\n");

    const auto state = db.pool().state();
    const PageId rows = row_page("나", 0);
    break_page(db.disk(), rows);
    EXPECT_EQ(run("점검;\n[나]에서 모든 행을 조회;\n"), kExitOk);
    EXPECT_NE(out.str().find("\n문제 1개\n"), std::string::npos) << out.str();
    EXPECT_NE(out.str().find("(2행)"), std::string::npos);  // 메모리의 페이지는 그대로 쓴다.
    EXPECT_EQ(err.str(), "E018 1번째 문장: 점검에서 문제 1개를 찾았습니다\n");
    EXPECT_EQ(run_batch(session, "점검; [나]에서 모든 행을 조회;", out, err), kExitStatementError);

    // 버퍼 풀의 내용과 지표를 바꾸지 않는다.
    const auto metrics = db.pool().metrics();
    EXPECT_THROW(session.execute(parse_one("점검;")), ProblemsFound);
    EXPECT_EQ(db.pool().metrics().misses, metrics.misses);
    EXPECT_EQ(db.pool().metrics().page_reads, metrics.page_reads);
    EXPECT_EQ(db.pool().state().used, state.used);

    std::ifstream file(directory.path() / "krql.log");
    const std::string logged{std::istreambuf_iterator<char>(file), {}};
    EXPECT_TRUE(std::regex_search(logged, std::regex(" 정보 체크포인트\\(점검\\): ")));
    EXPECT_TRUE(std::regex_search(
        logged, std::regex(" 정보 점검: \\d+페이지, 테이블 2개, 인덱스 3개, 행 42개 \\([\\d.]+ms\\), 문제 없음\n")));
    EXPECT_TRUE(std::regex_search(
        logged, std::regex(" 오류 점검: \\d+페이지, 테이블 2개, 인덱스 3개, 행 40개 \\([\\d.]+ms\\), 문제 1개\n")));
}

// ---- krql-check ----

// 검사하고, 디스크의 내용이 바뀌지 않았는지 확인한다.
OfflineCheck check_unchanged(SimDisk& disk) {
    const auto data = disk.content(SimDisk::kData);
    const bool has_wal = disk.exists(SimDisk::kWal);
    const auto wal = has_wal ? disk.content(SimDisk::kWal) : SimDisk::Bytes{};
    const int operations = disk.operations;
    const auto data_file = disk.open_data();
    const auto wal_file = disk.wal_store()->open();
    const OfflineCheck result = check_offline(*data_file, wal_file.get());
    EXPECT_TRUE(disk.content(SimDisk::kData) == data);
    EXPECT_EQ(disk.exists(SimDisk::kWal), has_wal);
    EXPECT_TRUE(!has_wal || disk.content(SimDisk::kWal) == wal);
    EXPECT_EQ(disk.operations, operations);
    return result;
}

class OfflineCheckTest : public CheckTest {};

TEST_F(OfflineCheckTest, CleanDatabase) {
    const OfflineCheck result = check_unchanged(db.disk());
    EXPECT_TRUE(result.ok) << result.text;
    EXPECT_TRUE(result.text.starts_with("점검: "));
}

TEST_F(OfflineCheckTest, RecoversOnlyInMemory) {
    db.run("[나]에 ('둘')을 삽입;");
    db.run("시작;");
    for (int i = 0; i < 40; ++i) {  // 버퍼 풀보다 많이 바꿔 확정하지 않은 페이지가 파일에 쓰이게 한다.
        db.run("[가]에 (" + std::to_string(1000 + i) + ", '" + repeat("나", 450) + "', 1)을 삽입;");
    }
    const OfflineCheck result = check_unchanged(db.disk());
    EXPECT_TRUE(result.ok) << result.text;
    EXPECT_TRUE(result.text.starts_with("복구: 레코드 ")) << result.text;
    EXPECT_NE(result.text.find("행 42개 ("), std::string::npos) << result.text;

    // WAL이 끊겨도 남은 데까지 복구한다.
    db.disk().content(SimDisk::kWal).push_back(1);
    const OfflineCheck broken = check_unchanged(db.disk());
    EXPECT_TRUE(broken.ok) << broken.text;
    EXPECT_NE(broken.text.find("WAL이 끊겨"), std::string::npos);
}

TEST_F(OfflineCheckTest, MissingOrForeignWal) {
    const std::string note = "WAL을 반영하지 않은 결과입니다\n점검: ";
    Database other;
    const auto own = db.disk().content(SimDisk::kWal);
    db.disk().content(SimDisk::kWal) = other.disk().content(SimDisk::kWal);
    OfflineCheck result = check_unchanged(db.disk());
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(result.text.starts_with(note)) << result.text;
    EXPECT_TRUE(result.text.ends_with("\nWAL: 다른 데이터베이스의 WAL입니다\n문제 1개"));

    db.disk().content(SimDisk::kWal) = {1, 2, 3};
    result = check_unchanged(db.disk());
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(result.text.starts_with(note));

    db.disk().remove(SimDisk::kWal);
    result = check_unchanged(db.disk());
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(result.text.starts_with(note));
    EXPECT_TRUE(result.text.ends_with("\nWAL: krql.wal이 없습니다\n문제 1개")) << result.text;
}

TEST_F(OfflineCheckTest, BrokenCatalogAndHeader) {
    break_page(db.disk(), index("수색인").location.page);
    OfflineCheck result = check_unchanged(db.disk());
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(result.text.starts_with("점검: ")) << result.text;
    EXPECT_TRUE(result.text.ends_with("\n페이지의 소속은 검사하지 못했습니다\n문제 1개"));

    // 형식 버전의 비트만 바뀌었으면 다른 형식이 아니라 깨진 것이다.
    const Page header = db.pool().fetch(0).page();
    std::size_t version_at = 0;
    for (std::size_t at = 20; at < 60 && version_at == 0; ++at) {
        Page changed = header;
        changed[at] ^= 2;
        version_at = has_magic(changed) && header_format_version(changed) != kFormatVersion ? at : 0;
    }
    ASSERT_NE(version_at, 0U);
    db.disk().content(SimDisk::kData)[version_at] ^= 2;
    result = check_unchanged(db.disk());
    EXPECT_FALSE(result.ok);
    EXPECT_NE(result.text.find("\n페이지 0: 체크섬이 맞지 않습니다"), std::string::npos);

    edit(db.disk(), 0, [](Page&) {});
    expect_storage_error(StorageErrorCode::S002, [&] { check_unchanged(db.disk()); });
    db.disk().content(SimDisk::kData) = {1, 2, 3};
    expect_storage_error(StorageErrorCode::S001, [&] { check_unchanged(db.disk()); });
}

// 복구할 수 없는 페이지가 있으면 파일을 있는 그대로 검사한다.
TEST_F(OfflineCheckTest, UnrecoverablePage) {
    db.run("[나]에 ('둘')을 삽입;");
    db.run("[나]에 ('셋')을 삽입;");
    // 데이터 파일에서 WAL의 첫 레코드가 바탕으로 삼을 페이지 이미지를 못 쓰게 만들 수는 없으므로,
    // WAL보다 나중의 변경이 든 페이지로 복구를 막는다.
    const PageId rows = row_page("나", 0);
    edit(db.disk(), rows, [](Page& p) { set_page_lsn(p, 1ULL << 40U); });
    const OfflineCheck result = check_unchanged(db.disk());
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(result.text.starts_with("WAL을 반영하지 않은 결과입니다\n점검: ")) << result.text;
    EXPECT_NE(result.text.find("\n" + page(rows) + ": WAL보다 나중의 변경이"), std::string::npos);
}

}  // namespace
}  // namespace krql
