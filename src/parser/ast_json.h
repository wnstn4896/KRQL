#pragma once

#include <string>

#include "parser/ast.h"

namespace krql {

// 문장을 JSON 한 줄로 바꾼다. 형식의 예는 tests/data/parser_examples.txt에 있다.
std::string to_json(const Statement& statement);

}  // namespace krql
