#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "executor/access_path.h"
#include "executor/catalog.h"
#include "executor/row_codec.h"
#include "parser/ast.h"
#include "recovery/storage_engine.h"
#include "storage/buffer_pool.h"

namespace krql {

struct QueryResult {
    std::vector<std::string> columns;
    std::vector<Row> rows;
};

// 조회는 QueryResult, 나머지는 "1행 삽입" 같은 한 줄 설명
using ExecuteResult = std::variant<QueryResult, std::string>;

// 문장을 하나씩 실행한다. StorageEngine보다 오래 쓰면 안 된다.
//
// `시작` 없이 실행한 문장은 하나씩 자동으로 확정한다.
// ExecuteError와 S008은 아무것도 바꾸기 전에 나므로 트랜잭션을 이어 갈 수 있다. 그 밖의
// StorageError가 나면 메모리의 내용을 믿을 수 없으므로 그대로 끝내고 다시 열어 복구해야 한다.
class Executor {
public:
    // 노드를 나눌 때 여러 페이지를 동시에 고정한다.
    static constexpr std::size_t kMinBufferPages = 8;

    explicit Executor(StorageEngine& engine)
        : engine_(&engine), pool_(&engine.pool()), catalog_(engine.pool()) {}

    // 자동으로 확정하는 문장과 `확정`은 바꾼 것이 디스크에 남은 뒤에 돌아온다.
    ExecuteResult execute(const Statement& statement);

    bool in_transaction() const { return in_transaction_; }

    // 확정하지 않은 트랜잭션이 있으면 취소하고 true를 돌려준다.
    bool cancel_open_transaction();

    const Catalog& catalog() const { return catalog_; }

private:
    ExecuteResult run(const Begin& statement);
    ExecuteResult run(const Commit& statement);
    ExecuteResult run(const Rollback& statement);
    ExecuteResult run(const CreateTable& statement);
    ExecuteResult run(const CreateIndex& statement);
    ExecuteResult run(const DropTable& statement);
    ExecuteResult run(const DropIndex& statement);
    ExecuteResult run(const Insert& statement);
    ExecuteResult run(const Select& statement);
    ExecuteResult run(const Update& statement);
    ExecuteResult run(const Delete& statement);
    ExecuteResult run(const Explain& statement);

    const TableInfo& require_table(const std::string& name) const;

    struct Scan {
        AccessPath path;
        std::uint64_t rows_read = 0;  // 조건을 검사한 행
    };

    // 조건에 맞는 행마다 visit을 부른다. visit 안에서 데이터를 고치면 안 된다.
    Scan for_each_match(const TableInfo& table, const std::optional<Condition>& where,
                        const std::function<void(RowId, Row&)>& visit) const;

    // scan이 있으면 읽은 방법을 적는다.
    QueryResult select(const Select& statement, Scan* scan) const;

    Row read_row(const TableInfo& table, RowId id) const;
    void check_unique(const TableInfo& table, const Value& key) const;

    void require_transaction() const;

    StorageEngine* engine_;  // 소유하지 않는다.
    BufferPool* pool_;       // engine_의 버퍼 풀
    Catalog catalog_;
    bool in_transaction_ = false;
};

}  // namespace krql
