#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace krql {

using Value = std::variant<std::int64_t, std::string>;

enum class CompareOp { Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual };

struct Comparison {
    std::string column;
    CompareOp op;
    Value value;
};

// 문법에 괄호가 없으므로 모든 조건은 "그리고로 묶은 비교들을 또는으로 이은 것"이다.
// 트리 대신 목록으로 두어 조건이 아주 길어도 재귀가 깊어지지 않는다.
struct Condition {
    using AndGroup = std::vector<Comparison>;  // 비어 있지 않다.
    std::vector<AndGroup> or_groups;           // 비어 있지 않다.
};

enum class ColumnType { Int, String };

struct ColumnDefinition {
    std::string name;
    ColumnType type;
    int length;  // String일 때만 의미가 있는 글자 수(1~1000)
    bool primary_key;
};

struct Assignment {
    std::string column;
    Value value;
};

struct CreateTable {
    std::string table;
    std::vector<ColumnDefinition> columns;
};

struct CreateIndex {
    std::string table;
    std::string column;
    std::string index;
};

struct DropTable {
    std::string name;
};

struct DropIndex {
    std::string name;
};

struct Insert {
    std::string table;
    std::vector<Value> values;
};

struct Select {
    std::string table;
    std::optional<std::vector<std::string>> columns;  // 없으면 행 전체
    std::optional<Condition> where;                   // 없으면 모든 행
};

struct Update {
    std::string table;
    std::optional<Condition> where;
    std::vector<Assignment> set;
};

struct Delete {
    std::string table;
    std::optional<Condition> where;
};

struct Explain {
    Select query;
};

struct Begin {};
struct Commit {};
struct Rollback {};
struct Status {};
struct Check {};

struct Backup {
    std::string name;
};

using Statement = std::variant<CreateTable, CreateIndex, DropTable, DropIndex, Insert, Select,
                               Update, Delete, Explain, Begin, Commit, Rollback, Status, Check,
                               Backup>;

}  // namespace krql
