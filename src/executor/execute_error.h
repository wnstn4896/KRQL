#pragma once

#include <cstddef>
#include <stdexcept>
#include <string>

namespace krql {

enum class ExecuteErrorCode {
    E001,  // 없는 테이블
    E002,  // 없는 열
    E003,  // 없는 인덱스
    E004,  // 이미 있는 테이블
    E005,  // 이미 있는 인덱스
    E006,  // 열을 두 번 지정함
    E007,  // 기본키가 둘 이상
    E008,  // 삽입하는 값의 개수가 열 수와 다름
    E009,  // 자료형이 맞지 않음
    E010,  // 문자열이 열의 길이보다 긺
    E011,  // 기본키 중복
    E012,  // 기본키나 인덱스로 쓰기에는 열이 너무 긺
    E013,  // 아직 지원하지 않는 문장
    E014,  // 테이블 정의가 너무 큼
    E015,  // 이미 트랜잭션을 시작함
    E016,  // 시작한 트랜잭션이 없음
    E017,  // 트랜잭션 중에 할 수 없는 문장
    E018,  // 점검에서 문제를 찾음
    E019,  // 백업 이름이 올바르지 않거나 이미 있음
    E020,  // 백업에 실패함
};

// 문장을 실행할 수 없는 이유. 이 오류가 나면 문장은 아무것도 바꾸지 않은 상태다.
class ExecuteError : public std::runtime_error {
public:
    ExecuteError(ExecuteErrorCode code, const std::string& message)
        : std::runtime_error(message), code_(code) {}

    ExecuteErrorCode code() const { return code_; }

private:
    ExecuteErrorCode code_;
};

// "E001 2번째 문장: 설명" 형식으로 바꾼다. statement는 1부터 센다.
std::string format_error(const ExecuteError& error, std::size_t statement);

}  // namespace krql
