#pragma once

#include <optional>
#include <string>
#include <vector>

#include "executor/catalog.h"
#include "parser/ast.h"
#include "storage/btree.h"

namespace krql {

// 조건에 맞을 수 있는 행을 찾는 방법. 찾은 행은 전체 조건으로 다시 검사해야 한다.
struct AccessPath {
    const IndexInfo* index = nullptr;  // nullptr이면 테이블 전체를 읽는다.
    KeyRange range;
};

// 통계 없이 정해진 순서로 고른다: 기본키 `=`, 인덱스 `=`, 기본키 범위, 인덱스 범위, 전체 읽기.
// 조건의 열 이름과 자료형은 이미 확인했어야 한다.
AccessPath choose_access_path(const TableInfo& table, const std::vector<const IndexInfo*>& indexes,
                              const std::optional<Condition>& where);

// `실행계획`에 쓰는 설명. 방법 한 줄과, 인덱스를 쓰면 범위 한 줄
std::string describe(const AccessPath& path, const TableInfo& table);

}  // namespace krql
