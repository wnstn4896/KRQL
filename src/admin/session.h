#pragma once

#include <chrono>

#include "admin/status.h"
#include "executor/executor.h"
#include "parser/ast.h"
#include "recovery/storage_engine.h"

namespace krql {

// 연 데이터베이스 하나에 문장을 실행한다. 운용 문장은 직접 처리하고 나머지는 Executor에 넘긴다.
// engine과 executor보다 오래 쓰면 안 된다.
class Session {
public:
    Session(StorageEngine& engine, Executor& executor)
        : engine_(&engine), executor_(&executor), start_(std::chrono::steady_clock::now()) {}

    // 오류와 내구성은 Executor::execute와 같다.
    ExecuteResult execute(const Statement& statement);

    bool in_transaction() const { return executor_->in_transaction(); }
    bool cancel_open_transaction() { return executor_->cancel_open_transaction(); }

    // 페이지를 읽지 않으므로 지표를 바꾸지 않는다.
    StatusReport status() const;

private:
    StorageEngine* engine_;
    Executor* executor_;
    std::chrono::steady_clock::time_point start_;
};

}  // namespace krql
