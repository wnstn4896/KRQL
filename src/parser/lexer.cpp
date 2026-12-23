#include "parser/lexer.h"

#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <system_error>
#include <utility>

namespace krql {
namespace {

constexpr std::size_t kMaxIdentifierLength = 30;
constexpr std::string_view kBom = "\xEF\xBB\xBF";

struct Word {
    std::string_view text;
    TokenType type;
};

constexpr std::array kKeywords{
    Word{"테이블", TokenType::KwTable},     Word{"인덱스", TokenType::KwIndex},
    Word{"생성", TokenType::KwCreate},      Word{"제거", TokenType::KwDrop},
    Word{"삽입", TokenType::KwInsert},      Word{"조회", TokenType::KwSelect},
    Word{"수정", TokenType::KwUpdate},      Word{"삭제", TokenType::KwDelete},
    Word{"시작", TokenType::KwBegin},       Word{"확정", TokenType::KwCommit},
    Word{"취소", TokenType::KwRollback},    Word{"실행계획", TokenType::KwExplain},
    Word{"상태", TokenType::KwStatus},      Word{"백업", TokenType::KwBackup},
    Word{"점검", TokenType::KwCheck},       Word{"정수", TokenType::KwInt},
    Word{"문자열", TokenType::KwString},    Word{"기본키", TokenType::KwPrimaryKey},
    Word{"행", TokenType::KwRow},           Word{"모든", TokenType::KwAll},
    Word{"그리고", TokenType::KwAnd},       Word{"또는", TokenType::KwOr},
};

constexpr std::array kParticles{
    Word{"을", TokenType::ParticleObj},     Word{"를", TokenType::ParticleObj},
    Word{"로", TokenType::ParticleDir},     Word{"으로", TokenType::ParticleDir},
    Word{"에서", TokenType::ParticleFrom},  Word{"에", TokenType::ParticleTo},
    Word{"의", TokenType::ParticleOf},      Word{"인", TokenType::ParticleIs},
};

template <std::size_t N>
std::optional<TokenType> find_word(const std::array<Word, N>& words, std::string_view text) {
    for (const Word& word : words) {
        if (word.text == text) {
            return word.type;
        }
    }
    return std::nullopt;
}

bool in_range(char32_t c, char32_t first, char32_t last) {
    return first <= c && c <= last;
}

bool is_digit(char32_t c) {
    return in_range(c, U'0', U'9');
}

bool is_hangul_syllable(char32_t c) {
    return in_range(c, 0xAC00, 0xD7A3);
}

bool is_word_char(char32_t c) {
    return in_range(c, U'A', U'Z') || in_range(c, U'a', U'z') || is_hangul_syllable(c);
}

bool is_identifier_char(char32_t c) {
    return is_word_char(c) || is_digit(c) || c == U'_';
}

bool is_conjoining_jamo(char32_t c) {
    return in_range(c, 0x1100, 0x11FF) || in_range(c, 0xA960, 0xA97F) ||
           in_range(c, 0xD7B0, 0xD7FF);
}

bool is_control(char32_t c) {
    return c < 0x20 || in_range(c, 0x7F, 0x9F);
}

// 유효한 UTF-8 조각의 글자 수. 이어지는 바이트(10xxxxxx)는 세지 않는다.
std::size_t count_chars(std::string_view text) {
    std::size_t count = 0;
    for (const char c : text) {
        if ((static_cast<unsigned char>(c) & 0xC0U) != 0x80U) {
            ++count;
        }
    }
    return count;
}

std::string code_point_name(char32_t c) {
    std::array<char, 16> buffer{};
    std::snprintf(buffer.data(), buffer.size(), "U+%04lX", static_cast<unsigned long>(c));
    return buffer.data();
}

}  // namespace

std::string format_error(const SyntaxError& error) {
    std::string_view code;
    switch (error.code) {
        case ErrorCode::K001: code = "K001"; break;
        case ErrorCode::K002: code = "K002"; break;
        case ErrorCode::K003: code = "K003"; break;
        case ErrorCode::K004: code = "K004"; break;
        case ErrorCode::K005: code = "K005"; break;
    }
    return std::string(code) + " " + std::to_string(error.pos.line) + ":" +
           std::to_string(error.pos.column) + ": " + error.message;
}

Lexer::Lexer(std::string source) : source_(std::move(source)) {
    if (source_.starts_with(kBom)) {
        offset_ = kBom.size();
    }
    current_ = decode(offset_);
}

LexResult Lexer::next() {
    if (error_) {
        return *error_;
    }
    if (pending_) {
        Token token = std::move(*pending_);
        pending_.reset();
        return token;
    }
    LexResult result = scan();
    if (const auto* error = std::get_if<SyntaxError>(&result)) {
        error_ = *error;
    }
    return result;
}

// ---- 글자 읽기 ----

Lexer::Char Lexer::decode(std::size_t offset) const {
    if (offset >= source_.size()) {
        return {CharKind::End, 0, 0};
    }
    const auto byte = [this](std::size_t i) { return static_cast<unsigned char>(source_[i]); };
    const char32_t first = byte(offset);

    if (first < 0x80) {
        if (first == U'\r' && offset + 1 < source_.size() && source_[offset + 1] == '\n') {
            return {CharKind::Normal, U'\n', 2};
        }
        return {CharKind::Normal, first, 1};
    }

    constexpr Char kInvalid{CharKind::InvalidUtf8, 0, 1};
    std::size_t length = 0;
    char32_t value = 0;
    char32_t minimum = 0;  // 이보다 작으면 필요 이상으로 길게 쓴 것이라 거부한다.
    if ((first & 0xE0U) == 0xC0U) {
        length = 2;
        value = first & 0x1FU;
        minimum = 0x80;
    } else if ((first & 0xF0U) == 0xE0U) {
        length = 3;
        value = first & 0x0FU;
        minimum = 0x800;
    } else if ((first & 0xF8U) == 0xF0U) {
        length = 4;
        value = first & 0x07U;
        minimum = 0x10000;
    } else {
        return kInvalid;
    }
    if (source_.size() - offset < length) {
        return kInvalid;
    }
    for (std::size_t i = 1; i < length; ++i) {
        const char32_t next = byte(offset + i);
        if ((next & 0xC0U) != 0x80U) {
            return kInvalid;
        }
        value = (value << 6U) | (next & 0x3FU);
    }
    if (value < minimum || value > 0x10FFFF || in_range(value, 0xD800, 0xDFFF)) {
        return kInvalid;
    }
    return {is_conjoining_jamo(value) ? CharKind::ConjoiningJamo : CharKind::Normal, value,
            length};
}

void Lexer::advance() {
    if (at(U'\n')) {
        ++pos_.line;
        pos_.column = 1;
    } else {
        ++pos_.column;
    }
    offset_ += current_.length;
    current_ = decode(offset_);
}

bool Lexer::at(char32_t value) const {
    return current_.kind == CharKind::Normal && current_.value == value;
}

bool Lexer::at_line_end() const {
    return current_.kind == CharKind::End || at(U'\n');
}

bool Lexer::at_bad_char() const {
    return current_.kind == CharKind::InvalidUtf8 || current_.kind == CharKind::ConjoiningJamo;
}

char Lexer::byte_after_current() const {
    const std::size_t next = offset_ + current_.length;
    return next < source_.size() ? source_[next] : '\0';
}

std::string_view Lexer::slice(std::size_t begin) const {
    return std::string_view(source_).substr(begin, offset_ - begin);
}

SyntaxError Lexer::bad_char_error() const {
    std::string message;
    if (current_.kind == CharKind::InvalidUtf8) {
        message = "잘못된 UTF-8 바이트입니다";
    } else if (current_.kind == CharKind::ConjoiningJamo) {
        message = "조합형 한글은 쓸 수 없습니다. 완성형(NFC)으로 입력하세요";
    } else if (is_control(current_.value)) {
        message = "허용되지 않은 제어 문자입니다 (" + code_point_name(current_.value) + ")";
    } else {
        message = "허용되지 않은 문자입니다: '" + source_.substr(offset_, current_.length) + "' (" +
                  code_point_name(current_.value) + ")";
    }
    return {ErrorCode::K001, pos_, std::move(message)};
}

// ---- 토큰 읽기 ----

LexResult Lexer::scan() {
    // 공백과 주석을 건너뛴다.
    while (true) {
        if (at(U' ') || at(U'\t') || at(U'\n')) {
            advance();
        } else if (at(U'-') && byte_after_current() == '-') {
            while (!at_line_end()) {
                if (at_bad_char()) {
                    return bad_char_error();
                }
                advance();
            }
        } else {
            break;
        }
    }

    if (current_.kind == CharKind::End) {
        return Token{TokenType::End, pos_, "", 0};
    }
    if (at_bad_char()) {
        return bad_char_error();
    }
    if (at(U'[')) {
        return scan_identifier();
    }
    if (at(U'\'')) {
        return scan_string();
    }
    if (is_digit(current_.value) ||
        (at(U'-') && is_digit(static_cast<unsigned char>(byte_after_current())))) {
        return scan_integer();
    }
    if (is_word_char(current_.value)) {
        return scan_word();
    }
    return scan_symbol();
}

LexResult Lexer::scan_identifier() {
    const Position start = pos_;
    advance();  // [
    const std::size_t begin = offset_;
    const bool starts_with_digit = is_digit(current_.value);
    std::size_t length = 0;
    bool has_disallowed_char = false;

    while (!at(U']')) {
        if (at_line_end() || at(U'[')) {
            return SyntaxError{ErrorCode::K002, start, "'['가 닫히지 않았습니다"};
        }
        if (at_bad_char()) {
            return bad_char_error();
        }
        if (!is_identifier_char(current_.value)) {
            has_disallowed_char = true;
        }
        ++length;
        advance();
    }
    std::string name(slice(begin));
    advance();  // ]

    if (length == 0) {
        return SyntaxError{ErrorCode::K003, start, "식별자가 비어 있습니다"};
    }
    if (has_disallowed_char) {
        return SyntaxError{ErrorCode::K003, start,
                           "식별자에는 완성형 한글, 영문, 숫자, '_'만 쓸 수 있습니다"};
    }
    if (starts_with_digit) {
        return SyntaxError{ErrorCode::K003, start, "식별자는 숫자로 시작할 수 없습니다"};
    }
    if (length > kMaxIdentifierLength) {
        return SyntaxError{ErrorCode::K003, start,
                           "식별자는 30자까지 쓸 수 있습니다 (현재 " + std::to_string(length) +
                               "자)"};
    }
    return Token{TokenType::Identifier, start, std::move(name), 0};
}

LexResult Lexer::scan_string() {
    const Position start = pos_;
    advance();  // 여는 따옴표
    std::string value;

    while (true) {
        if (at_line_end()) {
            return SyntaxError{ErrorCode::K002, start, "작은따옴표가 닫히지 않았습니다"};
        }
        if (at(U'\'')) {
            advance();
            if (!at(U'\'')) {
                return Token{TokenType::String, start, std::move(value), 0};
            }
            // ''는 작은따옴표 하나다. 아래에서 두 번째 것을 값에 넣는다.
        }
        if (at_bad_char() || (is_control(current_.value) && !at(U'\t'))) {
            return bad_char_error();
        }
        value.append(source_, offset_, current_.length);
        advance();
    }
}

LexResult Lexer::scan_integer() {
    const Position start = pos_;
    const std::size_t begin = offset_;
    do {
        advance();
    } while (current_.kind == CharKind::Normal && is_digit(current_.value));

    const std::string_view text = slice(begin);
    std::int64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{}) {
        return SyntaxError{ErrorCode::K005, start, "정수가 64비트 범위를 벗어났습니다"};
    }
    return Token{TokenType::Integer, start, std::string(text), value};
}

LexResult Lexer::scan_word() {
    const Position start = pos_;
    const std::size_t begin = offset_;
    while (current_.kind == CharKind::Normal && is_word_char(current_.value)) {
        advance();
    }
    const std::string_view word = slice(begin);

    if (const auto type = find_word(kKeywords, word)) {
        return Token{*type, start, std::string(word), 0};
    }
    if (const auto type = find_word(kParticles, word)) {
        return Token{*type, start, std::string(word), 0};
    }
    for (const Word& keyword : kKeywords) {
        if (!word.starts_with(keyword.text)) {
            continue;
        }
        const std::string_view rest = word.substr(keyword.text.size());
        if (const auto type = find_word(kParticles, rest)) {
            const Position rest_pos{start.line, start.column + count_chars(keyword.text)};
            pending_ = Token{*type, rest_pos, std::string(rest), 0};
            return Token{keyword.type, start, std::string(keyword.text), 0};
        }
    }
    return SyntaxError{ErrorCode::K004, start, "알 수 없는 단어입니다: '" + std::string(word) + "'"};
}

LexResult Lexer::scan_symbol() {
    const Position start = pos_;
    const bool followed_by_equal = byte_after_current() == '=';
    TokenType type = TokenType::End;
    std::size_t length = 1;

    switch (current_.value) {
        case U'(': type = TokenType::LeftParen; break;
        case U')': type = TokenType::RightParen; break;
        case U',': type = TokenType::Comma; break;
        case U';': type = TokenType::Semicolon; break;
        case U'=': type = TokenType::Equal; break;
        case U'!':
            if (!followed_by_equal) {
                return bad_char_error();
            }
            type = TokenType::NotEqual;
            length = 2;
            break;
        case U'<':
            type = followed_by_equal ? TokenType::LessEqual : TokenType::Less;
            length = followed_by_equal ? 2 : 1;
            break;
        case U'>':
            type = followed_by_equal ? TokenType::GreaterEqual : TokenType::Greater;
            length = followed_by_equal ? 2 : 1;
            break;
        default: return bad_char_error();
    }

    const std::size_t begin = offset_;
    for (std::size_t i = 0; i < length; ++i) {
        advance();
    }
    return Token{type, start, std::string(slice(begin)), 0};
}

}  // namespace krql
