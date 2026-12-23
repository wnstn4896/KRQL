#include "executor/access_path.h"

#include <cstdint>
#include <string>
#include <utility>
#include <variant>

namespace krql {
namespace {

// 더 좁은 쪽만 남긴다. 같은 값이면 값을 포함하지 않는 쪽이 더 좁다.
void raise_lower(KeyRange& range, KeyBound bound) {
    if (!range.lower || bound.key > range.lower->key ||
        (bound.key == range.lower->key && !bound.inclusive)) {
        range.lower = std::move(bound);
    }
}

void reduce_upper(KeyRange& range, KeyBound bound) {
    if (!range.upper || bound.key < range.upper->key ||
        (bound.key == range.upper->key && !bound.inclusive)) {
        range.upper = std::move(bound);
    }
}

void narrow(KeyRange& range, const Comparison& comparison) {
    switch (comparison.op) {
        case CompareOp::Equal:
            raise_lower(range, {comparison.value, true});
            reduce_upper(range, {comparison.value, true});
            break;
        case CompareOp::Less: reduce_upper(range, {comparison.value, false}); break;
        case CompareOp::LessEqual: reduce_upper(range, {comparison.value, true}); break;
        case CompareOp::Greater: raise_lower(range, {comparison.value, false}); break;
        case CompareOp::GreaterEqual: raise_lower(range, {comparison.value, true}); break;
        case CompareOp::NotEqual: break;
    }
}

// 문장에 쓰는 모양. 문자열 안의 작은따옴표는 두 번 쓴다.
std::string literal(const Value& value) {
    if (const auto* number = std::get_if<std::int64_t>(&value)) {
        return std::to_string(*number);
    }
    std::string text = "'";
    for (const char c : std::get<std::string>(value)) {
        text += c;
        if (c == '\'') {
            text += c;
        }
    }
    return text + "'";
}

std::string describe_range(const KeyRange& range, const std::string& column) {
    const auto& [lower, upper] = range;
    if (lower && upper) {
        if (lower->key == upper->key && lower->inclusive && upper->inclusive) {
            return column + " = " + literal(lower->key);
        }
        return literal(lower->key) + (lower->inclusive ? " <= " : " < ") + column +
               (upper->inclusive ? " <= " : " < ") + literal(upper->key);
    }
    return lower ? column + (lower->inclusive ? " >= " : " > ") + literal(lower->key)
                 : column + (upper->inclusive ? " <= " : " < ") + literal(upper->key);
}

}  // namespace

AccessPath choose_access_path(const TableInfo& table, const std::vector<const IndexInfo*>& indexes,
                              const std::optional<Condition>& where) {
    AccessPath best;
    if (!where || where->or_groups.size() != 1) {
        return best;
    }
    const Condition::AndGroup& group = where->or_groups.front();

    int best_rank = 5;  // 전체 읽기
    for (const IndexInfo* index : indexes) {
        const std::string& column = table.columns[index->column].name;
        KeyRange range;
        bool equal = false;
        for (const Comparison& comparison : group) {
            if (comparison.column == column) {
                narrow(range, comparison);
                equal = equal || comparison.op == CompareOp::Equal;
            }
        }
        if (!range.lower && !range.upper) {
            continue;
        }
        const int rank = (equal ? 1 : 3) + (index->primary ? 0 : 1);
        if (rank < best_rank) {
            best_rank = rank;
            best = {index, std::move(range)};
        }
    }
    return best;
}

std::string describe(const AccessPath& path, const TableInfo& table) {
    if (path.index == nullptr) {
        return "방법: 전체 읽기";
    }
    return "방법: " + (path.index->primary ? "기본키" : "인덱스 [" + path.index->name + "]") +
           "\n범위: " +
           describe_range(path.range, "[" + table.columns[path.index->column].name + "]");
}

}  // namespace krql
