#include "admin/session.h"

#include <variant>

namespace krql {

ExecuteResult Session::execute(const Statement& statement) {
    if (std::holds_alternative<Status>(statement)) {
        return describe(status());
    }
    return executor_->execute(statement);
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
