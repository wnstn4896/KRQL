#pragma once

#include <string>

#include "parser/ast.h"

namespace krql {

// 문장을 JSON 한 줄로 바꾼다. 형식은 docs/01_parser_spec.md 5장과 docs/decisions.md를 따른다.
std::string to_json(const Statement& statement);

}  // namespace krql
