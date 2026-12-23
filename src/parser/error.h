#pragma once

#include <cstddef>
#include <string>

namespace krql {

// 입력에서의 위치. 둘 다 1부터 세고, 칸은 코드 포인트 단위다.
struct Position {
    std::size_t line = 1;
    std::size_t column = 1;

    bool operator==(const Position&) const = default;
};

enum class ErrorCode {
    K001,  // 허용되지 않은 문자, 잘못된 UTF-8, 조합형 한글
    K002,  // 닫히지 않은 [ 또는 '
    K003,  // 규칙에 맞지 않는 식별자
    K004,  // 알 수 없는 단어
    K005,  // 64비트 범위를 벗어난 정수
    K101,  // 문법과 다른 토큰
    K102,  // `;` 없이 입력이 끝남
    K103,  // `모든` 또는 조건 없이 행을 지정함
    K104,  // 문자열 길이가 1~1000을 벗어남
};

struct SyntaxError {
    ErrorCode code;
    Position pos;
    std::string message;
};

// "K004 1:14: 설명" 형식으로 바꾼다.
std::string format_error(const SyntaxError& error);

}  // namespace krql
