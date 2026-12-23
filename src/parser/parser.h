#pragma once

#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "parser/ast.h"
#include "parser/error.h"
#include "parser/lexer.h"
#include "parser/token.h"

namespace krql {

struct EndOfInput {};

using ParseResult = std::variant<Statement, EndOfInput, SyntaxError>;

// KRQL 텍스트를 앞에서부터 한 문장씩 읽는다.
// 문법은 docs/01_parser_spec.md 4장과 docs/decisions.md를 따른다.
class Parser {
public:
    explicit Parser(std::string source);

    // 다음 문장을 돌려준다. 입력이 끝나면 계속 EndOfInput을,
    // 오류가 난 뒤에는 계속 같은 오류를 돌려준다.
    ParseResult next();

private:
    // 아직 쓰지 않은 토큰을 미리 본다. 필요한 만큼만 Lexer에서 가져온다.
    const Token& peek(std::size_t ahead = 0);
    bool at(TokenType type);
    Token take();
    bool accept(TokenType type);
    Token expect(TokenType type, std::string_view expected);
    [[noreturn]] void fail_expected(std::string_view expected);

    Statement parse_statement();
    Statement parse_table_statement();
    Statement parse_drop_index();
    Statement parse_table_target();
    Statement parse_create_index(std::string table);
    Statement parse_insert(std::string table);
    // select_only면 수정과 삭제를 받지 않는다(실행계획).
    Statement parse_row_statement(std::string table, bool select_only);
    Statement parse_update(std::string table, std::optional<Condition> where);
    Statement parse_explain();
    Statement parse_backup();

    std::string parse_identifier();
    ColumnDefinition parse_column_definition();
    std::vector<std::string> parse_column_list();
    Condition parse_condition();
    Comparison parse_comparison();
    CompareOp parse_compare_op();
    bool at_value();
    Value parse_value();

    Lexer lexer_;
    std::deque<Token> lookahead_;
    std::optional<SyntaxError> error_;
};

}  // namespace krql
