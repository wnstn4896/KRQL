#include "parser/lexer.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <fstream>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <variant>
#include <vector>

namespace krql {
namespace {

using enum TokenType;

struct Lexed {
    std::vector<Token> tokens;  // End는 넣지 않는다.
    std::optional<SyntaxError> error;
};

Lexed lex(const std::string& source) {
    Lexer lexer(source);
    Lexed out;
    while (true) {
        LexResult result = lexer.next();
        if (const auto* error = std::get_if<SyntaxError>(&result)) {
            out.error = *error;
            return out;
        }
        const Token& token = std::get<Token>(result);
        if (token.type == End) {
            return out;
        }
        out.tokens.push_back(token);
    }
}

void expect_types(const std::string& source, const std::vector<TokenType>& expected) {
    SCOPED_TRACE(source);
    const Lexed out = lex(source);
    ASSERT_FALSE(out.error) << format_error(*out.error);
    std::vector<TokenType> actual;
    for (const Token& token : out.tokens) {
        actual.push_back(token.type);
    }
    EXPECT_EQ(actual, expected);
}

// "K004 1:14"처럼 코드와 위치만 비교한다.
void expect_error(const std::string& source, const std::string& expected) {
    SCOPED_TRACE(source);
    const Lexed out = lex(source);
    ASSERT_TRUE(out.error) << "오류가 나야 하는 입력입니다";
    const std::string text = format_error(*out.error);
    EXPECT_EQ(text.substr(0, text.find(": ")), expected) << text;
}

std::string repeat(const std::string& text, int count) {
    std::string out;
    for (int i = 0; i < count; ++i) {
        out += text;
    }
    return out;
}

// 명세에서 ```이름 블록의 줄을 모두 모은다.
std::vector<std::string> spec_lines(const std::string& block) {
    std::ifstream file(KRQL_PARSER_SPEC);
    std::vector<std::string> lines;
    std::string line;
    bool inside = false;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.starts_with("```")) {
            inside = line == "```" + block;
        } else if (inside && !line.empty()) {
            lines.push_back(line);
        }
    }
    return lines;
}

// ---- 명세의 예시 ----

TEST(LexerSpec, AcceptsEveryValidExample) {
    const auto lines = spec_lines("krql-ok");
    ASSERT_EQ(lines.size(), 22U);
    for (const std::string& line : lines) {
        const Lexed out = lex(line);
        EXPECT_FALSE(out.error) << line << "\n" << format_error(*out.error);
    }
}

TEST(LexerSpec, ReportsExpectedCodeForInvalidExamples) {
    const auto lines = spec_lines("krql-err");
    ASSERT_EQ(lines.size(), 15U);
    for (const std::string& line : lines) {
        const std::string code = line.substr(0, 4);
        const std::string source = line.substr(line.find("| ") + 2);
        const Lexed out = lex(source);
        if (code.starts_with("K0")) {
            ASSERT_TRUE(out.error) << line;
            EXPECT_EQ(format_error(*out.error).substr(0, 4), code) << line;
        } else {
            // K1xx는 구문 분석의 몫이므로 토큰화는 통과해야 한다.
            EXPECT_FALSE(out.error) << line;
        }
    }
}

// ---- 정상 입력 ----

TEST(Lexer, EmptyInputKeepsReturningEnd) {
    Lexer lexer("");
    for (int i = 0; i < 3; ++i) {
        const LexResult result = lexer.next();
        ASSERT_TRUE(std::holds_alternative<Token>(result));
        EXPECT_EQ(std::get<Token>(result).type, End);
    }
}

TEST(Lexer, RecognizesEveryKeyword) {
    expect_types("테이블 인덱스 생성 제거 삽입 조회 수정 삭제 시작 확정 취소",
                 {KwTable, KwIndex, KwCreate, KwDrop, KwInsert, KwSelect, KwUpdate, KwDelete,
                  KwBegin, KwCommit, KwRollback});
    expect_types("실행계획 상태 백업 점검 정수 문자열 기본키 행 모든 그리고 또는",
                 {KwExplain, KwStatus, KwBackup, KwCheck, KwInt, KwString, KwPrimaryKey, KwRow,
                  KwAll, KwAnd, KwOr});
}

TEST(Lexer, RecognizesEveryParticle) {
    expect_types("을 를 로 으로 에서 에 의 인",
                 {ParticleObj, ParticleObj, ParticleDir, ParticleDir, ParticleFrom, ParticleTo,
                  ParticleOf, ParticleIs});
}

TEST(Lexer, RecognizesEverySymbol) {
    expect_types("( ) , ; = != < <= > >=",
                 {LeftParen, RightParen, Comma, Semicolon, Equal, NotEqual, Less, LessEqual,
                  Greater, GreaterEqual});
    expect_types("<==>>=", {LessEqual, Equal, Greater, GreaterEqual});
}

TEST(Lexer, SplitsKeywordAndParticle) {
    const Lexed out = lex("행을 행에서");
    ASSERT_FALSE(out.error);
    ASSERT_EQ(out.tokens.size(), 4U);
    EXPECT_EQ(out.tokens[0].type, KwRow);
    EXPECT_EQ(out.tokens[0].text, "행");
    EXPECT_EQ(out.tokens[1].type, ParticleObj);
    EXPECT_EQ(out.tokens[1].text, "을");
    EXPECT_EQ(out.tokens[1].pos, (Position{1, 2}));
    EXPECT_EQ(out.tokens[3].type, ParticleFrom);
    EXPECT_EQ(out.tokens[3].pos, (Position{1, 5}));
}

TEST(Lexer, IdentifierMayLookLikeKeywordOrParticle) {
    const Lexed out = lex("[경로]로 [행]을 [조회]");
    ASSERT_FALSE(out.error);
    ASSERT_EQ(out.tokens.size(), 5U);
    EXPECT_EQ(out.tokens[0].type, Identifier);
    EXPECT_EQ(out.tokens[0].text, "경로");
    EXPECT_EQ(out.tokens[1].type, ParticleDir);
    EXPECT_EQ(out.tokens[2].text, "행");
    EXPECT_EQ(out.tokens[4].type, Identifier);
}

TEST(Lexer, AcceptsAwkwardParticles) {
    expect_types("[학생]를 '통계학'로", {Identifier, ParticleObj, String, ParticleDir});
}

TEST(Lexer, IdentifierLengthCountsCharacters) {
    EXPECT_FALSE(lex("[" + repeat("가", 30) + "]").error);
    expect_error("[" + repeat("가", 31) + "]", "K003 1:1");
    EXPECT_FALSE(lex("[_a1]").error);
}

TEST(Lexer, ReadsStrings) {
    const Lexed out = lex("'it''s' '' '''' 'ㅋㅋ😀\t-- [@'");
    ASSERT_FALSE(out.error);
    ASSERT_EQ(out.tokens.size(), 4U);
    EXPECT_EQ(out.tokens[0].text, "it's");
    EXPECT_EQ(out.tokens[1].text, "");
    EXPECT_EQ(out.tokens[2].text, "'");
    EXPECT_EQ(out.tokens[3].text, "ㅋㅋ😀\t-- [@");
}

TEST(Lexer, ReadsIntegers) {
    const Lexed out = lex("0 007 -5 9223372036854775807 -9223372036854775808 1-2");
    ASSERT_FALSE(out.error);
    const std::vector<std::int64_t> expected{0,
                                             7,
                                             -5,
                                             std::numeric_limits<std::int64_t>::max(),
                                             std::numeric_limits<std::int64_t>::min(),
                                             1,
                                             -2};
    ASSERT_EQ(out.tokens.size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_EQ(out.tokens[i].type, Integer);
        EXPECT_EQ(out.tokens[i].integer, expected[i]);
    }
}

TEST(Lexer, SeparatesIntegerFromParticle) {
    expect_types("20230001인 행", {Integer, ParticleIs, KwRow});
}

TEST(Lexer, SkipsComments) {
    expect_types("시작; -- 주석 @ ' [ ㅋ\n확정; --끝", {KwBegin, Semicolon, KwCommit, Semicolon});
    expect_types("--5", {});
}

// ---- 위치 ----

TEST(LexerPosition, CountsCodePointsNotBytes) {
    const Lexed out = lex("[학생]에서 '😀'\t[a]\r\n조회\n\n;");
    ASSERT_FALSE(out.error);
    ASSERT_EQ(out.tokens.size(), 6U);
    EXPECT_EQ(out.tokens[1].pos, (Position{1, 5}));
    EXPECT_EQ(out.tokens[2].pos, (Position{1, 8}));
    EXPECT_EQ(out.tokens[3].pos, (Position{1, 12}));
    EXPECT_EQ(out.tokens[4].pos, (Position{2, 1}));
    EXPECT_EQ(out.tokens[5].pos, (Position{4, 1}));
}

TEST(LexerPosition, IgnoresLeadingBomOnly) {
    const Lexed out = lex("\xEF\xBB\xBF시작");
    ASSERT_FALSE(out.error);
    ASSERT_EQ(out.tokens.size(), 1U);
    EXPECT_EQ(out.tokens[0].pos, (Position{1, 1}));
    expect_error("시작\xEF\xBB\xBF", "K001 1:3");
}

// ---- 오류 ----

TEST(LexerError, K001DisallowedCharacter) {
    expect_error("조회 @;", "K001 1:4");
    expect_error("!", "K001 1:1");
    expect_error("-", "K001 1:1");
    expect_error("- 5", "K001 1:1");
    expect_error("+5", "K001 1:1");
    expect_error("ㅋ", "K001 1:1");
    expect_error("시작\r확정", "K001 1:3");
    expect_error("시작\u3000확정", "K001 1:3");
    expect_error("행_", "K001 1:2");
}

TEST(LexerError, K001InvalidUtf8) {
    expect_error("\xFF", "K001 1:1");
    expect_error("\x80", "K001 1:1");
    expect_error("시작 \xEA\xB0", "K001 1:4");      // 중간에 잘린 글자
    expect_error("\xC0\xAF", "K001 1:1");           // 필요 이상으로 긴 표현
    expect_error("\xED\xA0\x80", "K001 1:1");       // 서로게이트
    expect_error("\xF4\x90\x80\x80", "K001 1:1");   // U+10FFFF 초과
    expect_error("['\xFF", "K001 1:3");
    expect_error("'가\xFF'", "K001 1:3");
    expect_error("-- 주석 \xFF", "K001 1:7");
}

TEST(LexerError, K001DecomposedHangul) {
    const std::string decomposed = "\u1112\u1162\u11BC";  // 자모로 나뉜 '행'
    expect_error(decomposed, "K001 1:1");
    expect_error("[" + decomposed + "]", "K001 1:2");
    expect_error("'" + decomposed + "'", "K001 1:2");
    expect_error("--" + decomposed, "K001 1:3");
}

TEST(LexerError, K001ControlCharacterInString) {
    expect_error(std::string("'a\0b'", 5), "K001 1:3");
    expect_error("'a\rb'", "K001 1:3");
    expect_error("'\x7F'", "K001 1:2");
}

TEST(LexerError, K002Unclosed) {
    expect_error("[학생", "K002 1:1");
    expect_error("시작; [학생\n]", "K002 1:5");
    expect_error("[학생에서 [이름]을", "K002 1:1");
    expect_error("'김하늘", "K002 1:1");
    expect_error("시작;\n '김\n하늘'", "K002 2:2");
    expect_error("'김\r\n하늘'", "K002 1:1");
    expect_error("'''", "K002 1:1");
}

TEST(LexerError, K003InvalidIdentifier) {
    expect_error("[]", "K003 1:1");
    expect_error("시작; [1학년]", "K003 1:5");
    expect_error("[학@생]", "K003 1:1");
    expect_error("[학 생]", "K003 1:1");
    expect_error("[ㅋ]", "K003 1:1");
}

TEST(LexerError, K004UnknownWord) {
    expect_error("모든 행을 조회하라;", "K004 1:7");
    expect_error("SELECT", "K004 1:1");
    expect_error("모든행을", "K004 1:1");
    expect_error("을조회", "K004 1:1");
    expect_error("5인행의", "K004 1:2");
    expect_error("행을을", "K004 1:1");
}

TEST(LexerError, K005IntegerOutOfRange) {
    expect_error("9223372036854775808", "K005 1:1");
    expect_error("시작 -9223372036854775809", "K005 1:4");
}

TEST(LexerError, KeepsReturningFirstError) {
    Lexer lexer("@ 시작");
    for (int i = 0; i < 3; ++i) {
        const LexResult result = lexer.next();
        ASSERT_TRUE(std::holds_alternative<SyntaxError>(result));
        EXPECT_EQ(std::get<SyntaxError>(result).pos, (Position{1, 1}));
    }
}

TEST(LexerError, ReturnsTokensBeforeError) {
    const Lexed out = lex("시작; @");
    EXPECT_EQ(out.tokens.size(), 2U);
    EXPECT_TRUE(out.error);
}

// ---- 무작위 입력 ----

TEST(LexerFuzz, TerminatesOnRandomInput) {
    const std::array<std::string, 16> pieces{"[",  "]",  "'",    "--",  "\n",   "\r", "행", "을",
                                             "에", "서", "조회", "123", "\xEA", "-",  "<",  "="};
    std::mt19937 random(20261223);  // 재현할 수 있도록 고정한다.
    std::uniform_int_distribution<int> length(0, 30);
    std::uniform_int_distribution<int> byte(0, 255);
    std::uniform_int_distribution<std::size_t> piece(0, pieces.size() - 1);
    for (int i = 0; i < 100'000; ++i) {
        std::string source;
        const int count = length(random);
        for (int j = 0; j < count; ++j) {
            if (i % 2 == 0) {
                source += static_cast<char>(byte(random));
            } else {
                source += pieces[piece(random)];
            }
        }
        const Lexed out = lex(source);
        // 토큰마다 최소 한 바이트를 소비하므로 토큰 수는 입력 크기를 넘지 못한다.
        ASSERT_LE(out.tokens.size(), source.size());
    }
}

}  // namespace
}  // namespace krql
