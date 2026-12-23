#include "admin/session.h"

#include <cstdint>
#include <string>
#include <variant>

#include "admin/backup.h"
#include "admin/format.h"
#include "storage/storage_error.h"

namespace krql {
namespace {

constexpr std::size_t kMaxLoggedText = 1000;

// 끝날 때 오래 걸렸으면 적는다. 오류로 끝나도 적는다.
class SlowStatementTimer {
public:
    SlowStatementTimer(Log* log, const BufferPool& pool, std::chrono::milliseconds slow_time,
                       std::string_view text)
        : log_(log),
          pool_(&pool),
          slow_time_(slow_time),
          text_(text),
          before_(pool.metrics()),
          start_(std::chrono::steady_clock::now()) {}
    SlowStatementTimer(const SlowStatementTimer&) = delete;
    SlowStatementTimer& operator=(const SlowStatementTimer&) = delete;

    ~SlowStatementTimer() {
        const auto elapsed = std::chrono::steady_clock::now() - start_;
        if (log_ == nullptr || elapsed < slow_time_) {
            return;
        }
        const StorageMetrics after = pool_->metrics();
        const std::uint64_t reads = after.misses - before_.misses;
        const std::uint64_t requests = after.hits - before_.hits + reads;
        log_->write(LogLevel::Warning,
                    "느린 문장: " +
                        one_decimal(std::chrono::duration<double, std::milli>(elapsed).count()) +
                        "ms, 페이지 요청 " + std::to_string(requests) + ", 파일 읽기 " +
                        std::to_string(reads) + ": " + shorten(text_, kMaxLoggedText));
    }

private:
    Log* log_;
    const BufferPool* pool_;
    std::chrono::milliseconds slow_time_;
    std::string_view text_;
    StorageMetrics before_;
    std::chrono::steady_clock::time_point start_;
};

void log_error(Log* log, const StorageError& error) {
    if (log != nullptr && error.code() != StorageErrorCode::S008) {
        log->write(LogLevel::Error, error.what());
    }
}

}  // namespace

ProblemsFound::ProblemsFound(const CheckReport& report)
    : ExecuteError(ExecuteErrorCode::E018, "점검에서 문제 " +
                                               std::to_string(report.problem_count) +
                                               "개를 찾았습니다"),
      report_(describe(report)) {}

ExecuteResult Session::execute(const Statement& statement, std::string_view text) {
    try {
        const SlowStatementTimer timer(log_, engine_->pool(), slow_time_, text);
        return dispatch(statement);
    } catch (const StorageError& error) {
        log_error(log_, error);
        throw;
    }
}

bool Session::cancel_open_transaction() {
    try {
        const bool cancelled = executor_->cancel_open_transaction();
        if (cancelled && log_ != nullptr) {
            log_->write(LogLevel::Warning, "확정하지 않은 트랜잭션을 취소했습니다");
        }
        return cancelled;
    } catch (const StorageError& error) {
        log_error(log_, error);
        throw;
    }
}

ExecuteResult Session::dispatch(const Statement& statement) {
    if (std::holds_alternative<Status>(statement)) {
        return describe(status());
    }
    if (std::holds_alternative<Check>(statement)) {
        return check();
    }
    if (const auto* backup = std::get_if<Backup>(&statement)) {
        return back_up_as(backup->name);
    }
    return executor_->execute(statement);
}

std::string Session::back_up_as(const std::string& name) {
    if (in_transaction()) {
        throw ExecuteError(ExecuteErrorCode::E017, "트랜잭션 중에는 백업할 수 없습니다");
    }
    check_backup_name(name);
    const std::string path = (backup_root_ / name).generic_string();
    DirectoryBackupTarget target(backup_root_, name);
    try {
        const std::string text =
            "백업 완료: " + path + " (" + describe(back_up(*engine_, target)) + ")";
        if (log_ != nullptr) {
            log_->write(LogLevel::Info, text);
        }
        return text;
    } catch (const ExecuteError& error) {
        if (log_ != nullptr && error.code() == ExecuteErrorCode::E020) {
            log_->write(LogLevel::Error, path + ": " + error.what());
        }
        throw;
    }
}

std::string Session::check() {
    if (in_transaction()) {
        throw ExecuteError(ExecuteErrorCode::E017, "트랜잭션 중에는 점검할 수 없습니다");
    }
    engine_->checkpoint(CheckpointReason::Check);
    const auto file = engine_->pool().read_only_file();
    const CheckReport report = check_database(*file, engine_->wal().end_lsn());
    if (log_ != nullptr) {
        log_->write(report.ok() ? LogLevel::Info : LogLevel::Error,
                    "점검: " + summarize(report) + ", " +
                        (report.ok() ? "문제 없음"
                                     : "문제 " + std::to_string(report.problem_count) + "개"));
    }
    if (!report.ok()) {
        throw ProblemsFound(report);
    }
    return describe(report);
}

StatusReport Session::status() const {
    const auto uptime = std::chrono::steady_clock::now() - start_;
    return {std::chrono::duration_cast<std::chrono::seconds>(uptime).count(),
            engine_->pool().state(),
            engine_->pool().metrics(),
            engine_->wal().metrics(),
            engine_->wal().size(),
            engine_->options().wal_limit,
            executor_->in_transaction()};
}

}  // namespace krql
