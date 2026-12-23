#pragma once

#include <iosfwd>
#include <string>

#include "executor/executor.h"

namespace krql {

// krql 프로그램의 종료 코드
constexpr int kExitOk = 0;
constexpr int kExitStatementError = 1;  // K, E, S008
constexpr int kExitFailure = 2;         // 사용법, 출력 실패, 그 밖의 S

// 둘 다 확정하지 않은 트랜잭션이 남은 채 끝나면 취소하고 err에 알린다.

// 문장을 차례로 실행하고 첫 오류에서 멈춘다.
int run_batch(Executor& executor, std::string source, std::ostream& out, std::ostream& err);

// 한 줄씩 읽어 문장이 `;`로 끝나면 실행한다. K, E, S008 오류가 나도 계속한다.
int run_interactive(Executor& executor, std::istream& in, std::ostream& out, std::ostream& err);

}  // namespace krql
