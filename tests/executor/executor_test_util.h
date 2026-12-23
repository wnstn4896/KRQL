#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "executor/executor.h"
#include "parser/parser.h"
#include "recovery/sim_disk.h"
#include "recovery/storage_engine.h"
#include "storage/btree.h"
#include "storage/directory_page.h"
#include "storage/storage_test_util.h"
#include "storage/table.h"

namespace krql {

inline Statement parse_one(const std::string& text) {
    ParseResult result = Parser(text).next();
    if (const auto* error = std::get_if<SyntaxError>(&result)) {
        throw std::runtime_error(format_error(*error) + " <- " + text);
    }
    return std::get<Statement>(std::move(result));
}

// 가상 디스크 위의 데이터베이스. 버퍼 풀은 허용되는 가장 작은 크기로 둔다.
class Database {
public:
    explicit Database(StorageEngine::Options options = {Executor::kMinBufferPages,
                                                        StorageEngine::kDefaultWalLimit})
        : Database(std::make_unique<SimDisk>(), options) {
        create();
    }

    // 디스크만 준비한다. create()나 open()을 불러야 쓸 수 있다.
    Database(std::unique_ptr<SimDisk> disk, StorageEngine::Options options)
        : disk_(std::move(disk)), options_(options) {}

    void create() {
        engine_ = StorageEngine::create(disk_->create_data(), disk_->wal_store(), options_);
        Catalog::create(engine_->pool());
        engine_->commit();
        engine_->close();
        executor_ = std::make_unique<Executor>(*engine_);
    }

    void open() {
        executor_.reset();
        engine_.reset();
        engine_ = StorageEngine::open(disk_->open_data(), disk_->wal_store(), options_);
        executor_ = std::make_unique<Executor>(*engine_);
    }

    // 정상 종료하지 않고 다시 연다. 확정한 변경이 있으면 WAL에서 복구된다.
    void reopen() { open(); }

    void close_and_reopen() {
        engine_->close();
        open();
        EXPECT_FALSE(engine_->recovery());
    }

    // 디스크의 내용. 메모리에 기록하지 않은 변경이 남아 있으면 드러나도록 먼저 확정한다.
    std::vector<SimDisk::Bytes> snapshot() {
        engine_->commit();
        return {disk_->content(SimDisk::kData), disk_->content(SimDisk::kWal)};
    }

    ExecuteResult run(const std::string& text) { return executor_->execute(parse_one(text)); }

    std::string message(const std::string& text) { return std::get<std::string>(run(text)); }

    // 순서를 보장하지 않으므로 정렬해서 돌려준다.
    std::vector<Row> rows(const std::string& text) {
        auto found = std::get<QueryResult>(run(text)).rows;
        std::sort(found.begin(), found.end());
        return found;
    }

    // 모든 인덱스가 테이블의 행과 일치하고, 어디에도 속하지 않는 페이지가 없는지 확인한다.
    void check_consistency() {
        const std::size_t free_pages = count_free_pages(pool());
        ASSERT_EQ(header_free_count(pool().fetch(0).page()), free_pages);
        ASSERT_EQ(pool().state().free_pages, free_pages);
        std::size_t pages = 1 + free_pages;  // 파일 헤더
        pages += table_pages(header_catalog_root(pool().fetch(0).page()));
        for (const auto& [name, table] : executor_->catalog().tables()) {
            pages += table_pages(table.directory);
            const auto indexes = executor_->catalog().indexes_of(name);
            std::vector<std::vector<IndexEntry>> expected(indexes.size());
            auto cursor = Table(pool(), table.directory).scan();
            while (const auto found = cursor.next()) {
                const Row row = decode_row(found->bytes, table.columns, "테스트");
                for (std::size_t i = 0; i < indexes.size(); ++i) {
                    expected[i].push_back({row[indexes[i]->column], found->id});
                }
            }
            for (std::size_t i = 0; i < indexes.size(); ++i) {
                std::sort(expected[i].begin(), expected[i].end());
                const BTree tree(pool(), indexes[i]->root);
                const BTreeStats stats = tree.inspect();
                pages += stats.leaf_pages + stats.internal_pages;
                std::vector<IndexEntry> actual;
                auto entries = tree.search({});
                while (auto entry = entries.next()) {
                    actual.push_back(std::move(*entry));
                }
                ASSERT_EQ(actual, expected[i]) << indexes[i]->name;
            }
        }
        ASSERT_EQ(pages, pool().page_count());
    }

    // 모든 정의와 행을 글로 적는다. 두 데이터베이스의 내용이 같은지 비교할 때 쓴다.
    std::string dump() {
        std::string text;
        for (const auto& [name, table] : executor_->catalog().tables()) {
            text += "[" + name + "]";
            std::vector<std::string> indexes;
            for (const IndexInfo* index : executor_->catalog().indexes_of(name)) {
                indexes.push_back(" " + index->name);
            }
            std::sort(indexes.begin(), indexes.end());
            for (const std::string& index : indexes) {
                text += index;
            }
            for (const Row& row : rows("[" + name + "]에서 모든 행을 조회;")) {
                text += "\n";
                for (const Value& value : row) {
                    std::visit([&text](const auto& v) {
                        if constexpr (std::is_same_v<std::decay_t<decltype(v)>, std::string>) {
                            text += v + "|";
                        } else {
                            text += std::to_string(v) + "|";
                        }
                    }, value);
                }
            }
            text += "\n";
        }
        return text;
    }

    SimDisk& disk() { return *disk_; }
    StorageEngine& engine() { return *engine_; }
    BufferPool& pool() { return engine_->pool(); }
    Executor& executor() { return *executor_; }

private:
    std::size_t table_pages(PageId root) {
        std::size_t pages = 0;
        for (PageId id = root; id != kNoPage; ++pages) {
            const PageGuard directory = pool().fetch(id);
            pages += directory_count(directory.page());
            id = directory_next(directory.page());
        }
        return pages;
    }

    std::unique_ptr<SimDisk> disk_;
    StorageEngine::Options options_;
    std::unique_ptr<StorageEngine> engine_;
    std::unique_ptr<Executor> executor_;
};

// 같은 글자를 count번 이어 붙인다.
inline std::string repeat(const std::string& letter, std::size_t count) {
    std::string text;
    for (std::size_t i = 0; i < count; ++i) {
        text += letter;
    }
    return text;
}

// 이름이 가장 긴(한글 30자) 열이 count개인 테이블을 만드는 문장
inline std::string create_wide_table(const std::string& name, int count) {
    std::string text = "테이블 [" + name + "]을 생성 (";
    for (int i = 0; i < count; ++i) {
        // 마지막 글자를 `가`부터 차례로 바꿔 이름을 다르게 한다.
        const std::string last{'\xEA', static_cast<char>(0xB0 + i / 64),
                               static_cast<char>(0x80 + i % 64)};
        text += (i == 0 ? "[" : ", [") + repeat("가", 29) + last + "] 정수";
    }
    return text + ");";
}

}  // namespace krql
