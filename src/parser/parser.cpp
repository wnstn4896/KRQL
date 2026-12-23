#include "parser/parser.h"

#include <cstdint>
#include <utility>

namespace krql {
namespace {

constexpr std::int64_t kMinStringLength = 1;
constexpr std::int64_t kMaxStringLength = 1000;

// 깊은 곳에서 난 오류를 Parser::next()까지 한 번에 올린다. 이 파일 밖으로는 나가지 않는다.
struct ParseFailure {
    SyntaxError error;
};

[[noreturn]] void fail(ErrorCode code, Position pos, std::string message) {
    throw ParseFailure{SyntaxError{code, pos, std::move(message)}};
}

// 끝 글자의 받침에 맞춰 "이"나 "가"를 붙인다. 한글이 아니면 "이(가)"를 붙인다.
std::string with_subject_particle(std::string text) {
    std::string_view word = text;
    if (word.ends_with('\'')) {
        word.remove_suffix(1);
    }
    if (word.size() >= 3) {
        const auto byte = [&word](std::size_t from_end) {
            return static_cast<unsigned char>(word[word.size() - from_end]);
        };
        if ((byte(3) & 0xF0U) == 0xE0U) {
            const std::uint32_t c =
                ((byte(3) & 0x0FU) << 12U) | ((byte(2) & 0x3FU) << 6U) | (byte(1) & 0x3FU);
            if (c >= 0xAC00 && c <= 0xD7A3) {
                return text + ((c - 0xAC00) % 28 == 0 ? "가" : "이");
            }
        }
    }
    return text + "이(가)";
}

std::string describe(const Token& token) {
    switch (token.type) {
        case TokenType::Identifier: return "'[" + token.text + "]'";
        case TokenType::String: return "문자열";
        case TokenType::Integer: return "정수 '" + token.text + "'";
        default: return "'" + token.text + "'";
    }
}

bool is_compare_op(TokenType type) {
    switch (type) {
        case TokenType::Equal:
        case TokenType::NotEqual:
        case TokenType::Less:
        case TokenType::LessEqual:
        case TokenType::Greater:
        case TokenType::GreaterEqual: return true;
        default: return false;
    }
}

}  // namespace

Parser::Parser(std::string source) : lexer_(std::move(source)) {}

ParseResult Parser::next() {
    if (error_) {
        return *error_;
    }
    try {
        if (at(TokenType::End)) {
            return EndOfInput{};
        }
        // 첫 토큰만 미리 읽은 상태이고, `;`를 가져온 뒤에는 미리 읽은 토큰이 없다.
        const std::size_t begin = lexer_.word_begin();
        Statement statement = parse_statement();
        expect(TokenType::Semicolon, "';'");
        text_ = lexer_.source().substr(begin, lexer_.word_end() - begin);
        return statement;
    } catch (const ParseFailure& failure) {
        error_ = failure.error;
        return failure.error;
    }
}

// ---- 토큰 다루기 ----

const Token& Parser::peek(std::size_t ahead) {
    while (lookahead_.size() <= ahead) {
        LexResult result = lexer_.next();
        if (auto* error = std::get_if<SyntaxError>(&result)) {
            throw ParseFailure{std::move(*error)};
        }
        lookahead_.push_back(std::get<Token>(std::move(result)));
    }
    return lookahead_[ahead];
}

bool Parser::at(TokenType type) {
    return peek().type == type;
}

Token Parser::take() {
    peek();
    Token token = std::move(lookahead_.front());
    lookahead_.pop_front();
    return token;
}

bool Parser::accept(TokenType type) {
    if (!at(type)) {
        return false;
    }
    take();
    return true;
}

Token Parser::expect(TokenType type, std::string_view expected) {
    if (!at(type)) {
        fail_expected(expected);
    }
    return take();
}

void Parser::fail_expected(std::string_view expected) {
    const Token& token = peek();
    if (token.type == TokenType::End) {
        std::string message = "';' 없이 입력이 끝났습니다";
        if (expected != "';'") {
            message += ". 다음에 올 것: " + std::string(expected);
        }
        fail(ErrorCode::K102, token.pos, std::move(message));
    }
    fail(ErrorCode::K101, token.pos,
         std::string(expected) + " 자리에 " + with_subject_particle(describe(token)) +
             " 왔습니다");
}

// ---- 문장 ----

Statement Parser::parse_statement() {
    switch (peek().type) {
        case TokenType::KwTable: return parse_table_statement();
        case TokenType::KwIndex: return parse_drop_index();
        case TokenType::Identifier: return parse_table_target();
        case TokenType::KwExplain: return parse_explain();
        case TokenType::String: return parse_backup();
        case TokenType::KwBegin: take(); return Begin{};
        case TokenType::KwCommit: take(); return Commit{};
        case TokenType::KwRollback: take(); return Rollback{};
        case TokenType::KwCheck: take(); return Check{};
        case TokenType::KwStatus:
            take();
            expect(TokenType::KwSelect, "'조회'");
            return Status{};
        default: fail_expected("문장의 시작");
    }
}

// 테이블 [이름]을 생성 (...) | 테이블 [이름]을 제거
Statement Parser::parse_table_statement() {
    take();
    std::string name = parse_identifier();
    expect(TokenType::ParticleObj, "'을/를'");
    if (accept(TokenType::KwDrop)) {
        return DropTable{std::move(name)};
    }
    expect(TokenType::KwCreate, "'생성' 또는 '제거'");
    expect(TokenType::LeftParen, "'('");
    std::vector<ColumnDefinition> columns;
    do {
        columns.push_back(parse_column_definition());
    } while (accept(TokenType::Comma));
    expect(TokenType::RightParen, "',' 또는 ')'");
    return CreateTable{std::move(name), std::move(columns)};
}

// 인덱스 [이름]을 제거
Statement Parser::parse_drop_index() {
    take();
    std::string name = parse_identifier();
    expect(TokenType::ParticleObj, "'을/를'");
    expect(TokenType::KwDrop, "'제거'");
    return DropIndex{std::move(name)};
}

// 테이블 이름으로 시작하는 문장은 뒤의 조사로 구분한다.
Statement Parser::parse_table_target() {
    std::string table = parse_identifier();
    if (accept(TokenType::ParticleOf)) {
        return parse_create_index(std::move(table));
    }
    if (accept(TokenType::ParticleTo)) {
        return parse_insert(std::move(table));
    }
    expect(TokenType::ParticleFrom, "'에서', '에', '의'");
    return parse_row_statement(std::move(table), false);
}

// [테이블]의 | [열]에 인덱스 [이름]을 생성
Statement Parser::parse_create_index(std::string table) {
    std::string column = parse_identifier();
    expect(TokenType::ParticleTo, "'에'");
    expect(TokenType::KwIndex, "'인덱스'");
    std::string index = parse_identifier();
    expect(TokenType::ParticleObj, "'을/를'");
    expect(TokenType::KwCreate, "'생성'");
    return CreateIndex{std::move(table), std::move(column), std::move(index)};
}

// [테이블]에 | (값, ...)을 삽입
Statement Parser::parse_insert(std::string table) {
    expect(TokenType::LeftParen, "'('");
    std::vector<Value> values;
    do {
        values.push_back(parse_value());
    } while (accept(TokenType::Comma));
    expect(TokenType::RightParen, "',' 또는 ')'");
    expect(TokenType::ParticleObj, "'을/를'");
    expect(TokenType::KwInsert, "'삽입'");
    return Insert{std::move(table), std::move(values)};
}

// [테이블]에서 | 조회, 수정, 삭제. 셋은 앞부분이 같아서 함께 읽다가 갈라진다.
Statement Parser::parse_row_statement(std::string table, bool select_only) {
    const Position target_pos = peek().pos;
    std::optional<Condition> where;

    if (accept(TokenType::KwAll)) {
        if (!at(TokenType::KwRow)) {
            fail_expected("'행'");
        }
    } else if (at(TokenType::KwRow)) {
        fail(ErrorCode::K103, target_pos,
             "조건 없이 행을 지정했습니다. 전체를 다루려면 '모든 행'이라고 쓰세요");
    } else if (!at(TokenType::Identifier)) {
        fail_expected("조건, 열 이름, '모든 행'");
    } else if (is_compare_op(peek(1).type)) {
        where = parse_condition();
        expect(TokenType::ParticleIs, "'인', '그리고', '또는'");
    }

    if (accept(TokenType::KwRow)) {
        if (!select_only && accept(TokenType::ParticleOf)) {
            return parse_update(std::move(table), std::move(where));
        }
        expect(TokenType::ParticleObj, select_only ? "'을/를'" : "'을/를' 또는 '의'");
        if (!select_only && accept(TokenType::KwDelete)) {
            return Delete{std::move(table), std::move(where)};
        }
        expect(TokenType::KwSelect, select_only ? "'조회'" : "'조회' 또는 '삭제'");
        return Select{std::move(table), std::nullopt, std::move(where)};
    }

    const Position columns_pos = peek().pos;
    if (!at(TokenType::Identifier)) {
        fail_expected("'행' 또는 열 이름");
    }
    std::vector<std::string> columns = parse_column_list();
    expect(TokenType::ParticleObj, "',' 또는 '을/를'");
    if (!select_only && at_value()) {
        // `[열]을 값으로 수정`인데 어느 행인지 쓰지 않았다.
        if (where) {
            fail(ErrorCode::K101, columns_pos,
                 "'인' 다음에 '행의'가 필요합니다. 예: ...인 행의 [열]을 값으로 수정");
        }
        fail(ErrorCode::K103, columns_pos,
             "수정할 행을 지정하지 않았습니다. 조건을 쓰거나 '모든 행의'라고 쓰세요");
    }
    expect(TokenType::KwSelect, "'조회'");
    return Select{std::move(table), std::move(columns), std::move(where)};
}

// [테이블]에서 ... 행의 | [열]을 값으로, ... 수정
Statement Parser::parse_update(std::string table, std::optional<Condition> where) {
    std::vector<Assignment> set;
    do {
        std::string column = parse_identifier();
        expect(TokenType::ParticleObj, "'을/를'");
        Value value = parse_value();
        expect(TokenType::ParticleDir, "'로/으로'");
        set.push_back(Assignment{std::move(column), std::move(value)});
    } while (accept(TokenType::Comma));
    expect(TokenType::KwUpdate, "',' 또는 '수정'");
    return Update{std::move(table), std::move(where), std::move(set)};
}

// 실행계획 | 조회문
Statement Parser::parse_explain() {
    take();
    std::string table = parse_identifier();
    expect(TokenType::ParticleFrom, "'에서'");
    Statement query = parse_row_statement(std::move(table), true);
    return Explain{std::get<Select>(std::move(query))};
}

// '이름'으로 백업
Statement Parser::parse_backup() {
    std::string name = take().text;
    expect(TokenType::ParticleDir, "'로/으로'");
    expect(TokenType::KwBackup, "'백업'");
    return Backup{std::move(name)};
}

// ---- 문장의 부분 ----

std::string Parser::parse_identifier() {
    return expect(TokenType::Identifier, "식별자").text;
}

ColumnDefinition Parser::parse_column_definition() {
    ColumnDefinition column{parse_identifier(), ColumnType::Int, 0, false};
    if (accept(TokenType::KwString)) {
        column.type = ColumnType::String;
        expect(TokenType::LeftParen, "'('");
        const Token length = expect(TokenType::Integer, "문자열의 길이");
        if (length.integer < kMinStringLength || length.integer > kMaxStringLength) {
            fail(ErrorCode::K104, length.pos,
                 "문자열 길이는 1~1000이어야 합니다 (현재 " + std::to_string(length.integer) +
                     ")");
        }
        column.length = static_cast<int>(length.integer);
        expect(TokenType::RightParen, "')'");
    } else {
        expect(TokenType::KwInt, "'정수' 또는 '문자열'");
    }
    column.primary_key = accept(TokenType::KwPrimaryKey);
    return column;
}

std::vector<std::string> Parser::parse_column_list() {
    std::vector<std::string> columns;
    do {
        columns.push_back(parse_identifier());
    } while (accept(TokenType::Comma));
    return columns;
}

// `그리고`가 `또는`보다 먼저 묶인다.
Condition Parser::parse_condition() {
    Condition condition;
    do {
        Condition::AndGroup group;
        do {
            group.push_back(parse_comparison());
        } while (accept(TokenType::KwAnd));
        condition.or_groups.push_back(std::move(group));
    } while (accept(TokenType::KwOr));
    return condition;
}

Comparison Parser::parse_comparison() {
    std::string column = parse_identifier();
    const CompareOp op = parse_compare_op();
    return Comparison{std::move(column), op, parse_value()};
}

CompareOp Parser::parse_compare_op() {
    CompareOp op{};
    switch (peek().type) {
        case TokenType::Equal: op = CompareOp::Equal; break;
        case TokenType::NotEqual: op = CompareOp::NotEqual; break;
        case TokenType::Less: op = CompareOp::Less; break;
        case TokenType::LessEqual: op = CompareOp::LessEqual; break;
        case TokenType::Greater: op = CompareOp::Greater; break;
        case TokenType::GreaterEqual: op = CompareOp::GreaterEqual; break;
        default: fail_expected("비교 기호");
    }
    take();
    return op;
}

bool Parser::at_value() {
    return at(TokenType::Integer) || at(TokenType::String);
}

Value Parser::parse_value() {
    if (!at_value()) {
        fail_expected("값");
    }
    Token token = take();
    if (token.type == TokenType::Integer) {
        return token.integer;
    }
    return std::move(token.text);
}

}  // namespace krql
