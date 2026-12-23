#pragma once

#include <stdexcept>
#include <string>

namespace krql {

enum class StorageErrorCode {
    S001,  // KRQL 데이터 파일이 아님
    S002,  // 지원하지 않는 형식 버전 또는 페이지 크기
    S003,  // 체크섬 불일치
    S004,  // 페이지 번호 불일치
    S005,  // 파일이 잘렸거나 없는 페이지를 요청함
    S006,  // 파일 입출력 실패
    S007,  // 모든 페이지가 고정되어 버퍼 풀에 자리가 없음
    S008,  // 행이 비었거나 너무 김
    S009,  // 다른 프로세스가 데이터 파일을 쓰고 있음
    S010,  // 체크섬은 맞지만 페이지나 WAL 레코드의 구조가 올바르지 않음
    S011,  // WAL이 없거나 이 데이터베이스의 WAL이 아님
    S012,  // 페이지에 WAL보다 나중의 변경이 들어 있음
};

// 저장 모듈의 오류. what()은 "S003 페이지 12: 설명" 형식이다.
// 잘못된 호출(프로그램의 버그)에는 이 대신 std::logic_error를 쓴다.
class StorageError : public std::runtime_error {
public:
    StorageError(StorageErrorCode code, const std::string& target, const std::string& message);

    StorageErrorCode code() const { return code_; }

private:
    StorageErrorCode code_;
};

}  // namespace krql
