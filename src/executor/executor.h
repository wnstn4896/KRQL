#pragma once

#include <functional>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "executor/catalog.h"
#include "executor/row_codec.h"
#include "parser/ast.h"
#include "storage/buffer_pool.h"

namespace krql {

struct QueryResult {
    std::vector<std::string> columns;
    std::vector<Row> rows;
};

// 조회는 QueryResult, 나머지는 "1행 삽입" 같은 한 줄 설명
using ExecuteResult = std::variant<QueryResult, std::string>;

// 문장을 하나씩 실행한다. BufferPool보다 오래 쓰면 안 된다.
//
// ExecuteError와 S008은 아무것도 바꾸기 전에 난다. 그 밖의 StorageError가 나면 메모리의
// 페이지가 일부만 바뀐 상태일 수 있으므로 flush하지 말고 끝내야 한다.
class Executor {
public:
    // 노드를 나눌 때 여러 페이지를 동시에 고정한다.
    static constexpr std::size_t kMinBufferPages = 8;

    explicit Executor(BufferPool& pool) : pool_(&pool), catalog_(pool) {}

    // 바꾼 것이 있으면 디스크에 쓰고 나서 돌아온다.
    ExecuteResult execute(const Statement& statement);

    const Catalog& catalog() const { return catalog_; }

private:
    ExecuteResult run(const CreateTable& statement);
    ExecuteResult run(const CreateIndex& statement);
    ExecuteResult run(const DropTable& statement);
    ExecuteResult run(const DropIndex& statement);
    ExecuteResult run(const Insert& statement);
    ExecuteResult run(const Select& statement);
    ExecuteResult run(const Update& statement);
    ExecuteResult run(const Delete& statement);

    const TableInfo& require_table(const std::string& name) const;

    // 조건에 맞는 행마다 visit을 부른다. visit 안에서 데이터를 고치면 안 된다.
    void for_each_match(const TableInfo& table, const std::optional<Condition>& where,
                        const std::function<void(RowId, Row&)>& visit) const;

    Row read_row(const TableInfo& table, RowId id) const;
    void check_unique(const TableInfo& table, const Value& key) const;

    BufferPool* pool_;  // 소유하지 않는다.
    Catalog catalog_;
};

}  // namespace krql
