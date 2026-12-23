#pragma once

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

#include "admin/check.h"
#include "admin/log.h"
#include "admin/status.h"
#include "executor/execute_error.h"
#include "executor/executor.h"
#include "parser/ast.h"
#include "recovery/storage_engine.h"

namespace krql {

// 점검에서 문제를 찾았다(E018). 오류와 함께 점검 결과도 보여 줘야 한다.
class ProblemsFound : public ExecuteError {
public:
    explicit ProblemsFound(const CheckReport& report);

    const std::string& report() const { return report_; }

private:
    std::string report_;
};

// 연 데이터베이스 하나에 문장을 실행한다. 운용 문장은 직접 처리하고 나머지는 Executor에 넘긴다.
// 받은 객체들보다 오래 쓰면 안 된다.
class Session {
public:
    static constexpr std::chrono::milliseconds kDefaultSlowTime{100};

    // 백업은 backup_root 아래에 만든다. log가 있으면 slow_time 이상 걸린 문장과 저장소 오류를 적는다.
    Session(StorageEngine& engine, Executor& executor, Log* log = nullptr,
            std::chrono::milliseconds slow_time = kDefaultSlowTime,
            std::filesystem::path backup_root = "backup")
        : engine_(&engine),
          executor_(&executor),
          log_(log),
          slow_time_(slow_time),
          backup_root_(std::move(backup_root)),
          start_(std::chrono::steady_clock::now()) {}

    // 오류와 내구성은 Executor::execute와 같다. text는 로그에 적을 원문이다.
    ExecuteResult execute(const Statement& statement, std::string_view text = {});

    bool in_transaction() const { return executor_->in_transaction(); }

    // 입력이 끝났을 때 부른다. 확정하지 않은 트랜잭션이 있으면 취소하고 true를 돌려준다.
    bool cancel_open_transaction();

    // 페이지를 읽지 않으므로 지표를 바꾸지 않는다.
    StatusReport status() const;

private:
    ExecuteResult dispatch(const Statement& statement);
    std::string check();
    std::string back_up_as(const std::string& name);

    StorageEngine* engine_;
    Executor* executor_;
    Log* log_;  // 없으면 nullptr
    std::chrono::milliseconds slow_time_;
    std::filesystem::path backup_root_;
    std::chrono::steady_clock::time_point start_;
};

}  // namespace krql
