#include "admin/shell.h"

#include <cstddef>
#include <istream>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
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

// 문장 하나를 실행하고 결과나 오류를 출력한다. text는 원문, number는 오류에 적을 문장 순서다.
int run_statement(Session& session, const Statement& statement, std::string_view text,
                  std::size_t number, std::ostream& out, std::ostream& err) {
    int code = kExitOk;
    try {
        print_result(out, session.execute(statement, text));
    } catch (const ExecuteError& error) {
        if (const auto* found = dynamic_cast<const ProblemsFound*>(&error)) {
            out << found->report() << '\n' << std::flush;
        }
        err << format_error(error, number) << '\n';
        code = kExitStatementError;
    } catch (const StorageError& error) {
        err << error.what() << '\n';
        return error.code() == StorageErrorCode::S008 ? kExitStatementError : kExitFailure;
    }
    // 결과를 전달하지 못하면 다음 문장을 실행하지 않는다.
    if (!out.flush()) {
        err << "krql: 결과를 출력하지 못했습니다\n";
        return kExitFailure;
    }
    return code;
}

struct ParsedInput {
    struct Item {
        Statement statement;
        std::string text;
    };
    std::vector<Item> statements;
    std::optional<SyntaxError> error;
};

ParsedInput parse_all(const std::string& source) {
    ParsedInput parsed;
    Parser parser(source);
    while (true) {
        ParseResult result = parser.next();
        if (auto* statement = std::get_if<Statement>(&result)) {
            parsed.statements.push_back(
                {std::move(*statement), std::string(parser.statement_text())});
            continue;
        }
        if (auto* error = std::get_if<SyntaxError>(&result)) {
            parsed.error = std::move(*error);
        }
        return parsed;
    }
}

int execute_batch(Session& session, std::string source, std::ostream& out, std::ostream& err) {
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
        if (const int code = run_statement(session, *statement, parser.statement_text(), number, out, err);
            code != kExitOk) {
            return code;
        }
    }
}

int execute_interactive(Session& session, std::istream& in, std::ostream& out, std::ostream& err) {
    std::string input;
    std::string line;
    while (true) {
        out << (!input.empty()               ? "  ... "
                : session.in_transaction() ? "krql*> "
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
            const auto& [statement, text] = parsed.statements[i];
            const int code = run_statement(session, statement, text, i + 1, out, err);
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
int finish(Session& session, int code, std::ostream& err) {
    if (code == kExitFailure) {
        return code;
    }
    try {
        if (session.cancel_open_transaction()) {
            err << "확정하지 않은 트랜잭션을 취소했습니다\n";
        }
    } catch (const StorageError& error) {
        err << error.what() << '\n';
        return kExitFailure;
    }
    return code;
}

}  // namespace

int run_batch(Session& session, std::string source, std::ostream& out, std::ostream& err) {
    return finish(session, execute_batch(session, std::move(source), out, err), err);
}

int run_interactive(Session& session, std::istream& in, std::ostream& out, std::ostream& err) {
    return finish(session, execute_interactive(session, in, out, err), err);
}

}  // namespace krql
