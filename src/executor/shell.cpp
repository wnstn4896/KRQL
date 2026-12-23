#include "executor/shell.h"

#include <cstddef>
#include <istream>
#include <optional>
#include <ostream>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "executor/execute_error.h"
#include "parser/parser.h"
#include "storage/storage_error.h"

namespace krql {
namespace {

void print(std::ostream& out, const Value& value) {
    std::visit([&out](const auto& v) { out << v; }, value);
}

void print(std::ostream& out, const std::string& text) {
    out << text;
}

template <typename Items>
void print_line(std::ostream& out, const Items& items) {
    const char* separator = "";
    for (const auto& item : items) {
        out << separator;
        print(out, item);
        separator = " | ";
    }
    out << '\n';
}

void print_result(std::ostream& out, const ExecuteResult& result) {
    if (const auto* message = std::get_if<std::string>(&result)) {
        out << *message << '\n';
        return;
    }
    const auto& query = std::get<QueryResult>(result);
    print_line(out, query.columns);
    for (const Row& row : query.rows) {
        print_line(out, row);
    }
    out << '(' << query.rows.size() << "행)\n";
}

// 문장 하나를 실행하고 결과나 오류를 출력한다. number는 오류에 적을 문장 순서다.
int run_statement(Executor& executor, const Statement& statement, std::size_t number,
                  std::ostream& out, std::ostream& err) {
    try {
        print_result(out, executor.execute(statement));
    } catch (const ExecuteError& error) {
        err << format_error(error, number) << '\n';
        return kExitStatementError;
    } catch (const StorageError& error) {
        err << error.what() << '\n';
        return error.code() == StorageErrorCode::S008 ? kExitStatementError : kExitFailure;
    }
    // 결과를 전달하지 못하면 다음 문장을 실행하지 않는다.
    if (!out.flush()) {
        err << "krql: 결과를 출력하지 못했습니다\n";
        return kExitFailure;
    }
    return kExitOk;
}

struct ParsedInput {
    std::vector<Statement> statements;
    std::optional<SyntaxError> error;
};

ParsedInput parse_all(const std::string& source) {
    ParsedInput parsed;
    Parser parser(source);
    while (true) {
        ParseResult result = parser.next();
        if (auto* statement = std::get_if<Statement>(&result)) {
            parsed.statements.push_back(std::move(*statement));
            continue;
        }
        if (auto* error = std::get_if<SyntaxError>(&result)) {
            parsed.error = std::move(*error);
        }
        return parsed;
    }
}

int execute_batch(Executor& executor, std::string source, std::ostream& out, std::ostream& err) {
    Parser parser(std::move(source));
    for (std::size_t number = 1;; ++number) {
        const ParseResult result = parser.next();
        if (const auto* error = std::get_if<SyntaxError>(&result)) {
            err << format_error(*error) << '\n';
            return kExitStatementError;
        }
        const auto* statement = std::get_if<Statement>(&result);
        if (statement == nullptr) {
            return kExitOk;
        }
        if (const int code = run_statement(executor, *statement, number, out, err);
            code != kExitOk) {
            return code;
        }
    }
}

int execute_interactive(Executor& executor, std::istream& in, std::ostream& out, std::ostream& err) {
    std::string input;
    std::string line;
    while (true) {
        out << (!input.empty()               ? "  ... "
                : executor.in_transaction() ? "krql*> "
                                            : "krql> ") << std::flush;
        if (!std::getline(in, line)) {
            out << '\n' << std::flush;
            return kExitOk;
        }
        input += line + '\n';

        // 입력 전체를 먼저 분석한다. `;` 없이 끝났으면 다음 줄을 이어 받는다.
        const ParsedInput parsed = parse_all(input);
        if (parsed.error && parsed.error->code == ErrorCode::K102) {
            continue;
        }
        input.clear();
        if (parsed.error) {
            err << format_error(*parsed.error) << '\n';
            continue;
        }
        for (std::size_t i = 0; i < parsed.statements.size(); ++i) {
            const int code = run_statement(executor, parsed.statements[i], i + 1, out, err);
            if (code == kExitFailure) {
                return code;
            }
            if (code != kExitOk) {
                break;
            }
        }
    }
}

// 확정하지 않은 트랜잭션을 정리한다. 저장소 오류로 끝날 때는 다음에 열 때 복구한다.
int finish(Executor& executor, int code, std::ostream& err) {
    if (code == kExitFailure) {
        return code;
    }
    try {
        if (executor.cancel_open_transaction()) {
            err << "확정하지 않은 트랜잭션을 취소했습니다\n";
        }
    } catch (const StorageError& error) {
        err << error.what() << '\n';
        return kExitFailure;
    }
    return code;
}

}  // namespace

int run_batch(Executor& executor, std::string source, std::ostream& out, std::ostream& err) {
    return finish(executor, execute_batch(executor, std::move(source), out, err), err);
}

int run_interactive(Executor& executor, std::istream& in, std::ostream& out, std::ostream& err) {
    return finish(executor, execute_interactive(executor, in, out, err), err);
}

}  // namespace krql
