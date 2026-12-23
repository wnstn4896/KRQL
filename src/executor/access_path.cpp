#include "executor/access_path.h"

#include <utility>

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

}  // namespace krql
