#pragma once

#include <cstdint>
#include <string>

#include "parser/error.h"

namespace krql {

enum class TokenType {
    End,  // 입력의 끝

    Identifier,
    Integer,
    String,

    LeftParen,
    RightParen,
    Comma,
    Semicolon,
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,

    KwTable,       // 테이블
    KwIndex,       // 인덱스
    KwCreate,      // 생성
    KwDrop,        // 제거
    KwInsert,      // 삽입
    KwSelect,      // 조회
    KwUpdate,      // 수정
    KwDelete,      // 삭제
    KwBegin,       // 시작
    KwCommit,      // 확정
    KwRollback,    // 취소
    KwExplain,     // 실행계획
    KwStatus,      // 상태
    KwBackup,      // 백업
    KwCheck,       // 점검
    KwInt,         // 정수
    KwString,      // 문자열
    KwPrimaryKey,  // 기본키
    KwRow,         // 행
    KwAll,         // 모든
    KwAnd,         // 그리고
    KwOr,          // 또는

    ParticleObj,   // 을, 를
    ParticleDir,   // 로, 으로
    ParticleFrom,  // 에서
    ParticleTo,    // 에
    ParticleOf,    // 의
    ParticleIs,    // 인
};

struct Token {
    TokenType type = TokenType::End;
    Position pos;
    // 식별자는 괄호를 뺀 이름, 문자열은 '' 처리를 마친 값, 나머지는 입력에 적힌 그대로다.
    std::string text;
    // type이 Integer일 때만 의미가 있다.
    std::int64_t integer = 0;
};

}  // namespace krql
