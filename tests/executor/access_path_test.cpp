#include "executor/access_path.h"

#include <gtest/gtest.h>

#include "executor/executor_test_util.h"

namespace krql {
namespace {

// [번호]는 기본키, [가]와 [나]에는 인덱스가 있고 [다]에는 없다. 결과를 "인덱스 범위"로 적는다.
std::string choose(const std::string& where) {
    const TableInfo table{"표",
                          1,
                          {{"번호", ColumnType::Int, 0, true},
                           {"가", ColumnType::Int, 0, false},
                           {"나", ColumnType::Int, 0, false},
                           {"다", ColumnType::Int, 0, false}},
                          {}};
    const IndexInfo a{"가_색인", "표", 1, 1, false, {1, 0}};
    const IndexInfo primary{"표.기본키", "표", 0, 1, true, {1, 1}};
    const IndexInfo b{"나_색인", "표", 2, 1, false, {1, 2}};
    const Statement statement = parse_one("[표]에서 " + where + " 조회;");
    const AccessPath path =
        choose_access_path(table, {&a, &primary, &b}, std::get<Select>(statement).where);
    if (path.index == nullptr) {
        return "전체";
    }
    std::string text = path.index->name + " ";
    const auto key = [](const KeyBound& bound) {
        return std::to_string(std::get<std::int64_t>(bound.key));
    };
    if (path.range.lower) {
        text += (path.range.lower->inclusive ? "[" : "(") + key(*path.range.lower);
    }
    text += "~";
    if (path.range.upper) {
        text += key(*path.range.upper) + (path.range.upper->inclusive ? "]" : ")");
    }
    return text;
}

TEST(AccessPath, FollowsFixedOrder) {
    EXPECT_EQ(choose("모든 행을"), "전체");
    EXPECT_EQ(choose("[다] = 1인 행을"), "전체");
    EXPECT_EQ(choose("[가] = 1 그리고 [번호] = 2인 행을"), "표.기본키 [2~2]");
    EXPECT_EQ(choose("[번호] > 2 그리고 [나] = 1인 행을"), "나_색인 [1~1]");
    EXPECT_EQ(choose("[가] > 1 그리고 [번호] < 2인 행을"), "표.기본키 ~2)");
    EXPECT_EQ(choose("[다] = 1 그리고 [나] >= 3인 행을"), "나_색인 [3~");
    EXPECT_EQ(choose("[나] = 1 그리고 [가] = 2인 행을"), "가_색인 [2~2]");  // 먼저 놓인 인덱스
}

TEST(AccessPath, OrAndNotEqualReadWholeTable) {
    EXPECT_EQ(choose("[번호] = 1 또는 [번호] = 2인 행을"), "전체");
    EXPECT_EQ(choose("[번호] != 1인 행을"), "전체");
    EXPECT_EQ(choose("[번호] != 1 그리고 [가] <= 5인 행을"), "가_색인 ~5]");
}

TEST(AccessPath, KeepsNarrowestRange) {
    EXPECT_EQ(choose("[가] > 1 그리고 [가] >= 3 그리고 [가] < 9 그리고 [가] <= 7인 행을"),
              "가_색인 [3~7]");
    EXPECT_EQ(choose("[가] >= 3 그리고 [가] > 3 그리고 [가] <= 7 그리고 [가] < 7인 행을"),
              "가_색인 (3~7)");
    EXPECT_EQ(choose("[가] > 3 그리고 [가] >= 3 그리고 [가] < 7 그리고 [가] <= 7인 행을"),
              "가_색인 (3~7)");
    EXPECT_EQ(choose("[가] = 5 그리고 [가] > 1인 행을"), "가_색인 [5~5]");
}

}  // namespace
}  // namespace krql
