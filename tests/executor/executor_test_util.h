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

// 메모리 디스크 위의 데이터베이스. 버퍼 풀은 허용되는 가장 작은 크기로 둔다.
class Database {
public:
    explicit Database(std::size_t buffer_pages = Executor::kMinBufferPages)
        : disk_(new_disk()), buffer_pages_(buffer_pages) {
        pool_ = open_pool(disk_, buffer_pages_);
        Catalog::create(*pool_);
        pool_->flush();
        executor_ = std::make_unique<Executor>(*pool_);
    }

    // flush하지 않고 연다. 실행기가 문장마다 디스크에 썼는지도 함께 확인된다.
    void reopen() {
        executor_.reset();
        pool_ = open_pool(disk_, buffer_pages_);
        executor_ = std::make_unique<Executor>(*pool_);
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
        std::size_t pages = 1 + count_free_pages(*pool_);  // 파일 헤더
        pages += table_pages(header_catalog_root(pool_->fetch(0).page()));
        for (const auto& [name, table] : executor_->catalog().tables()) {
            pages += table_pages(table.directory);
            const auto indexes = executor_->catalog().indexes_of(name);
            std::vector<std::vector<IndexEntry>> expected(indexes.size());
            auto cursor = Table(*pool_, table.directory).scan();
            while (const auto found = cursor.next()) {
                const Row row = decode_row(found->bytes, table.columns, "테스트");
                for (std::size_t i = 0; i < indexes.size(); ++i) {
                    expected[i].push_back({row[indexes[i]->column], found->id});
                }
            }
            for (std::size_t i = 0; i < indexes.size(); ++i) {
                std::sort(expected[i].begin(), expected[i].end());
                const BTree tree(*pool_, indexes[i]->root);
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
        ASSERT_EQ(pages, pool_->page_count());
    }

    Disk& disk() { return *disk_; }
    BufferPool& pool() { return *pool_; }
    Executor& executor() { return *executor_; }

private:
    std::size_t table_pages(PageId root) {
        std::size_t pages = 0;
        for (PageId id = root; id != kNoPage; ++pages) {
            const PageGuard directory = pool_->fetch(id);
            pages += directory_count(directory.page());
            id = directory_next(directory.page());
        }
        return pages;
    }

    std::shared_ptr<Disk> disk_;
    std::size_t buffer_pages_;
    std::unique_ptr<BufferPool> pool_;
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
