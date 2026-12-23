#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "parser/error.h"
#include "parser/token.h"

namespace krql {

using LexResult = std::variant<Token, SyntaxError>;

// KRQL 텍스트를 앞에서부터 한 토큰씩 읽는다.
class Lexer {
public:
    // 입력을 복사해 가지므로 호출한 쪽의 문자열이 먼저 사라져도 안전하다.
    explicit Lexer(std::string source);

    // 다음 토큰을 돌려준다. 입력이 끝나면 계속 End를,
    // 오류가 난 뒤에는 계속 같은 오류를 돌려준다.
    LexResult next();

    // 마지막으로 읽은 어절(띄어쓰기나 기호로 나뉜 단위)이 입력에서 차지하는 바이트 범위.
    // 키워드와 붙어 있는 조사는 같은 어절이다.
    std::size_t word_begin() const { return word_begin_; }
    std::size_t word_end() const { return offset_; }

    std::string_view source() const { return source_; }

private:
    enum class CharKind {
        Normal,
        End,
        InvalidUtf8,
        ConjoiningJamo,  // 조합형 한글을 이루는 자모
    };

    // 현재 위치의 글자 하나. CRLF는 '\n' 하나로 읽는다.
    struct Char {
        CharKind kind = CharKind::End;
        char32_t value = 0;
        std::size_t length = 0;  // 바이트 수
    };

    Char decode(std::size_t offset) const;
    void advance();
    bool at(char32_t value) const;
    bool at_line_end() const;
    bool at_bad_char() const;
    char byte_after_current() const;
    std::string_view slice(std::size_t begin) const;

    LexResult scan();
    LexResult scan_identifier();
    LexResult scan_string();
    LexResult scan_integer();
    LexResult scan_word();
    LexResult scan_symbol();
    SyntaxError bad_char_error() const;

    std::string source_;
    std::size_t offset_ = 0;
    std::size_t word_begin_ = 0;
    Position pos_;
    Char current_;
    std::optional<Token> pending_;      // `키워드 + 조사`에서 다음에 돌려줄 조사
    std::optional<SyntaxError> error_;  // 처음 만난 오류
};

}  // namespace krql
