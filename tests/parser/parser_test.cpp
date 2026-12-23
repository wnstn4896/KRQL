#include "parser/parser.h"

#include <gtest/gtest.h>

#include <array>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "parser/ast_json.h"
#include "parser/spec_examples.h"

namespace krql {
namespace {

struct Parsed {
    std::vector<std::string> json;
    std::optional<SyntaxError> error;
};

Parsed parse(const std::string& source) {
    Parser parser(source);
    Parsed out;
    while (true) {
        const ParseResult result = parser.next();
        if (const auto* statement = std::get_if<Statement>(&result)) {
            out.json.push_back(to_json(*statement));
        } else {
            if (const auto* error = std::get_if<SyntaxError>(&result)) {
                out.error = *error;
            }
            return out;
        }
    }
}

void expect_json(const std::string& source, const std::string& expected) {
    SCOPED_TRACE(source);
    const Parsed out = parse(source);
    ASSERT_FALSE(out.error) << format_error(*out.error);
    ASSERT_EQ(out.json.size(), 1U);
    EXPECT_EQ(out.json[0], expected);
}

// "K101 1:14"처럼 코드와 위치만 비교한다.
void expect_error(const std::string& source, const std::string& expected) {
    SCOPED_TRACE(source);
    const Parsed out = parse(source);
    ASSERT_TRUE(out.error) << "오류가 나야 하는 입력입니다";
    const std::string text = format_error(*out.error);
    EXPECT_EQ(text.substr(0, text.find(": ")), expected) << text;
}

void expect_message(const std::string& source, const std::string& expected) {
    SCOPED_TRACE(source);
    const Parsed out = parse(source);
    ASSERT_TRUE(out.error);
    EXPECT_EQ(format_error(*out.error), expected);
}

// ---- 명세의 예시 ----

TEST(ParserSpec, ParsesEveryValidExample) {
    const auto lines = spec_lines("krql-ok");
    ASSERT_EQ(lines.size(), 22U);
    for (const std::string& line : lines) {
        const Parsed out = parse(line);
        EXPECT_FALSE(out.error) << line << "\n" << format_error(*out.error);
        EXPECT_EQ(out.json.size(), 1U) << line;
    }
}

TEST(ParserSpec, MatchesAstExampleExactly) {
    const auto input = spec_lines("krql-ast-in");
    const auto output = spec_lines("krql-ast-out");
    ASSERT_EQ(input.size(), 1U);
    ASSERT_EQ(output.size(), 1U);
    expect_json(input[0], output[0]);
}

TEST(ParserSpec, RejectsEveryInvalidExampleWithItsCode) {
    const auto lines = spec_lines("krql-err");
    ASSERT_EQ(lines.size(), 15U);
    for (const std::string& line : lines) {
        const Parsed out = parse(line.substr(line.find("| ") + 2));
        ASSERT_TRUE(out.error) << line;
        EXPECT_EQ(format_error(*out.error).substr(0, 4), line.substr(0, 4)) << line;
    }
}

TEST(ParserSpec, MatchesErrorMessageExample) {
    expect_message("[학생]에서 [이름]을 삭제;", "K101 1:14: '조회' 자리에 '삭제'가 왔습니다");
}

// ---- 문장별 AST ----

TEST(ParserAst, Tables) {
    expect_json("테이블 [학생]을 생성 ([학번] 정수 기본키, [이름] 문자열(20));",
                R"({"kind":"create_table","table":"학생","columns":[)"
                R"({"name":"학번","type":"int","primary_key":true},)"
                R"({"name":"이름","type":"string","length":20,"primary_key":false}]})");
    expect_json("테이블 [학생]을 제거;", R"({"kind":"drop_table","name":"학생"})");
}

TEST(ParserAst, Indexes) {
    expect_json("[학생]의 [학과]에 인덱스 [학과_색인]을 생성;",
                R"({"kind":"create_index","table":"학생","column":"학과","index":"학과_색인"})");
    expect_json("인덱스 [학과_색인]을 제거;", R"({"kind":"drop_index","name":"학과_색인"})");
}

TEST(ParserAst, Insert) {
    expect_json("[학생]에 (-5, 'it''s', '')을 삽입;",
                R"({"kind":"insert","table":"학생","values":[-5,"it's",""]})");
}

TEST(ParserAst, Select) {
    expect_json("[학생]에서 모든 행을 조회;",
                R"({"kind":"select","table":"학생","columns":"*","where":null})");
    expect_json("[학생]에서 [이름], [학번]을 조회;",
                R"({"kind":"select","table":"학생","columns":["이름","학번"],"where":null})");
    expect_json("[학생]에서 [학번] != 1인 행을 조회;",
                R"({"kind":"select","table":"학생","columns":"*",)"
                R"("where":{"op":"!=","column":"학번","value":1}})");
}

TEST(ParserAst, Update) {
    expect_json("[학생]에서 [학번] = 1인 행의 [이름]을 '김바다'로, [학번]을 2로 수정;",
                R"({"kind":"update","table":"학생","where":{"op":"=","column":"학번","value":1},)"
                R"("set":[{"column":"이름","value":"김바다"},{"column":"학번","value":2}]})");
    expect_json("[학생]에서 모든 행의 [이름]을 'a'로 수정;",
                R"({"kind":"update","table":"학생","where":null,)"
                R"("set":[{"column":"이름","value":"a"}]})");
}

TEST(ParserAst, Delete) {
    expect_json("[학생]에서 모든 행을 삭제;", R"({"kind":"delete","table":"학생","where":null})");
    expect_json("[학생]에서 [학번] < 3인 행을 삭제;",
                R"({"kind":"delete","table":"학생","where":{"op":"<","column":"학번","value":3}})");
}

TEST(ParserAst, Explain) {
    expect_json("실행계획 [학생]에서 [학번] = 1인 [이름]을 조회;",
                R"({"kind":"explain","query":{"kind":"select","table":"학생","columns":["이름"],)"
                R"("where":{"op":"=","column":"학번","value":1}}})");
}

TEST(ParserAst, StatementsWithoutOperands) {
    const Parsed out = parse("시작; 확정; 취소; 상태 조회; 점검; 'backup_01'로 백업;");
    ASSERT_FALSE(out.error);
    const std::vector<std::string> expected{
        R"({"kind":"begin"})",  R"({"kind":"commit"})", R"({"kind":"rollback"})",
        R"({"kind":"status"})", R"({"kind":"check"})",  R"({"kind":"backup","name":"backup_01"})"};
    EXPECT_EQ(out.json, expected);
}

TEST(ParserAst, AndBindsTighterThanOrAndBothNestLeft) {
    const std::string a = R"({"op":"=","column":"a","value":1})";
    const std::string b = R"({"op":"<=","column":"b","value":2})";
    const std::string c = R"({"op":">","column":"c","value":3})";
    const auto node = [](const std::string& op, const std::string& left, const std::string& right) {
        return R"({"op":")" + op + R"(","left":)" + left + R"(,"right":)" + right + "}";
    };
    const auto check = [](const std::string& condition, const std::string& where) {
        expect_json("[t]에서 " + condition + "인 행을 조회;",
                    R"({"kind":"select","table":"t","columns":"*","where":)" + where + "}");
    };
    check("[a]=1 그리고 [b]<=2 그리고 [c]>3", node("and", node("and", a, b), c));
    check("[a]=1 또는 [b]<=2 또는 [c]>3", node("or", node("or", a, b), c));
    check("[a]=1 또는 [b]<=2 그리고 [c]>3", node("or", a, node("and", b, c)));
    check("[a]=1 그리고 [b]<=2 또는 [c]>3", node("or", node("and", a, b), c));
}

TEST(ParserAst, EscapesJsonStrings) {
    expect_json("[t]에 ('\"\\\t한글')을 삽입;",
                R"({"kind":"insert","table":"t","values":["\"\\\t한글"]})");
}

TEST(ParserAst, AcceptsKeywordLikeNamesAndAwkwardParticles) {
    for (const std::string name : {"경로", "행", "조회"}) {
        expect_json("[" + name + "]에서 모든 행를 조회;",
                    R"({"kind":"select","table":")" + name + R"(","columns":"*","where":null})");
    }
    expect_json("[t]에서 모든 행의 [a]를 '통계학'로 수정;",
                R"({"kind":"update","table":"t","where":null,"set":[{"column":"a","value":"통계학"}]})");
}

TEST(ParserAst, LeavesSemanticChecksToExecutor) {
    EXPECT_FALSE(parse("테이블 [t]를 생성 ([a] 정수 기본키, [a] 정수 기본키);").error);
}

// ---- 입력 전체 ----

TEST(Parser, EmptyInputHasNoStatements) {
    for (const std::string source : {"", " \n\t", "-- 주석만"}) {
        const Parsed out = parse(source);
        EXPECT_FALSE(out.error) << source;
        EXPECT_TRUE(out.json.empty()) << source;
    }
}

TEST(Parser, ReturnsStatementsBeforeFirstError) {
    // 첫 문장은 성공, 둘째는 K101. 셋째의 K001은 보고되지 않는다.
    const Parsed out = parse("시작;\n상태;\n@");
    EXPECT_EQ(out.json.size(), 1U);
    ASSERT_TRUE(out.error);
    EXPECT_EQ(out.error->code, ErrorCode::K101);
    EXPECT_EQ(out.error->pos, (Position{2, 3}));
}

TEST(Parser, KeepsReturningFirstErrorAndEnd) {
    Parser failed("; 시작;");
    Parser finished("시작;");
    ASSERT_TRUE(std::holds_alternative<Statement>(finished.next()));
    for (int i = 0; i < 3; ++i) {
        const ParseResult result = failed.next();
        ASSERT_TRUE(std::holds_alternative<SyntaxError>(result));
        EXPECT_EQ(std::get<SyntaxError>(result).pos, (Position{1, 1}));
        EXPECT_TRUE(std::holds_alternative<EndOfInput>(finished.next()));
    }
}

TEST(Parser, HandlesVeryLongConditions) {
    std::string source = "[t]에서 [a]=1";
    for (int i = 0; i < 50'000; ++i) {
        source += i % 2 == 0 ? " 그리고 [a]=1" : " 또는 [a]=1";
    }
    const Parsed out = parse(source + "인 행을 조회;");
    EXPECT_FALSE(out.error);
    EXPECT_EQ(out.json.size(), 1U);
}

// ---- 오류 ----

TEST(ParserError, K101UnexpectedToken) {
    expect_error(";", "K101 1:1");
    expect_error("시작;;", "K101 1:4");
    expect_error("시작 확정;", "K101 1:4");
    expect_error("[학생]을 조회;", "K101 1:5");
    expect_error("인덱스 [a]를 생성;", "K101 1:10");
    expect_error("테이블 [t]를 생성 ();", "K101 1:14");
    expect_error("테이블 [t]를 생성 ([a] 정수,);", "K101 1:21");
    expect_error("테이블 [t]를 생성 ([a] 문자열('a'));", "K101 1:22");
    expect_error("[t]에 (1 2)을 삽입;", "K101 1:9");
    expect_error("[t]에서 [a] 1인 행을 조회;", "K101 1:11");
    expect_error("[t]에서 [a] = [b]인 행을 조회;", "K101 1:13");
    expect_error("[t]에서 [a] = 1 [b]를 조회;", "K101 1:15");
    expect_error("[t]에서 모든 [a]를 조회;", "K101 1:10");
    expect_error("[t]에서 모든 행의 [a]를 1로;", "K101 1:20");
}

TEST(ParserError, K101ExplainAcceptsOnlySelect) {
    expect_error("실행계획 시작;", "K101 1:6");
    expect_error("실행계획 [t]에서 모든 행을 삭제;", "K101 1:18");
    expect_error("실행계획 [t]에서 모든 행의 [a]를 1로 수정;", "K101 1:16");
    expect_error("실행계획 [t]에서 [a]를 1로 수정;", "K101 1:17");
}

TEST(ParserError, K101UpdateWithConditionButWithoutRow) {
    expect_message("[학생]에서 [학과] = '수학'인 [이름]을 '김'으로 수정;",
                   "K101 1:21: '인' 다음에 '행의'가 필요합니다. "
                   "예: ...인 행의 [열]을 값으로 수정");
}

TEST(ParserError, K102InputEndsAnywhere) {
    expect_message("시작", "K102 1:3: ';' 없이 입력이 끝났습니다");
    expect_error("[학생]", "K102 1:5");
    expect_error("[학생]에서", "K102 1:7");
    expect_error("[학생]에서 [학번]", "K102 1:12");
    expect_error("[학생]에서 [학번] =", "K102 1:14");
    expect_error("테이블 [t]를 생성 ([a] 정수", "K102 1:20");
    expect_error("시작;\n확정 -- 끝\n", "K102 3:1");
}

TEST(ParserError, K103PointsAtMissingRowTarget) {
    expect_error("[학생]에서 행을 삭제;", "K103 1:8");
    expect_error("[학생]에서 행의 [이름]을 'a'로 수정;", "K103 1:8");
    expect_error("[학생]에서 [학과]를 '통계학'으로 수정;", "K103 1:8");
    expect_error("[학생]에서 [이름], [학번]을 1로 수정;", "K103 1:8");
}

TEST(ParserError, K104StringLength) {
    const auto create = [](const std::string& n) {
        return "테이블 [t]를 생성 ([a] 문자열(" + n + "));";
    };
    EXPECT_FALSE(parse(create("1")).error);
    EXPECT_FALSE(parse(create("1000")).error);
    expect_error(create("0"), "K104 1:22");
    expect_error(create("1001"), "K104 1:22");
    expect_error(create("-1"), "K104 1:22");
    expect_error(create("9223372036854775808"), "K005 1:22");
}

TEST(ParserError, MessageParticleFollowsFinalConsonant) {
    expect_message("시작 확정;", "K101 1:4: ';' 자리에 '확정'이 왔습니다");
    expect_message("시작 삭제;", "K101 1:4: ';' 자리에 '삭제'가 왔습니다");
    expect_message("시작 'a';", "K101 1:4: ';' 자리에 문자열이 왔습니다");
    expect_message("시작 5;", "K101 1:4: ';' 자리에 정수 '5'이(가) 왔습니다");
}

// ---- 무작위 입력 ----

// 문장 수가 입력 크기를 넘지 않고 끝나는지 본다. 메모리 오류는 ASan과 UBSan이 잡는다.
void expect_terminates(const std::string& source) {
    ASSERT_LE(parse(source).json.size(), source.size());
}

// 종류마다 10만 건이다. 동시에 실행할 수 있도록 시드가 다른 4조각으로 나눈다.
constexpr unsigned kShards = 4;
constexpr int kInputsPerShard = 100'000 / kShards;

class ParserFuzz : public testing::TestWithParam<unsigned> {};
INSTANTIATE_TEST_SUITE_P(Shard, ParserFuzz, testing::Range(0U, kShards));

TEST_P(ParserFuzz, RandomBytes) {
    std::mt19937 random(100 + GetParam());
    std::uniform_int_distribution<int> length(0, 60);
    std::uniform_int_distribution<int> byte(0, 255);
    for (int i = 0; i < kInputsPerShard; ++i) {
        std::string source;
        for (int j = length(random); j > 0; --j) {
            source += static_cast<char>(byte(random));
        }
        expect_terminates(source);
    }
}

TEST_P(ParserFuzz, RandomTokens) {
    const std::array<std::string, 34> tokens{
        "테이블", "인덱스", "생성", "제거",   "삽입", "조회", "수정",   "삭제", "시작",
        "실행계획", "상태", "백업", "정수",   "문자열", "기본키", "행", "모든", "그리고",
        "또는",   "을",     "로",   "에서",   "에",   "의",   "인",     "[a]",  "'b'",
        "1",      "(",      ")",    ",",      ";",    "=",    ">="};
    std::mt19937 random(200 + GetParam());
    std::uniform_int_distribution<int> length(0, 20);
    std::uniform_int_distribution<std::size_t> pick(0, tokens.size() - 1);
    for (int i = 0; i < kInputsPerShard; ++i) {
        std::string source;
        for (int j = length(random); j > 0; --j) {
            source += tokens[pick(random)] + " ";
        }
        expect_terminates(source);
    }
}

// 올바른 문장을 조금만 망가뜨려 문법 깊은 곳까지 들어가게 한다.
TEST_P(ParserFuzz, MutatedExamples) {
    const auto examples = spec_lines("krql-ok");
    ASSERT_FALSE(examples.empty());
    std::mt19937 random(300 + GetParam());
    std::uniform_int_distribution<int> byte(0, 255);
    const auto below = [&random](std::size_t n) {
        return std::uniform_int_distribution<std::size_t>(0, n - 1)(random);
    };
    for (int i = 0; i < kInputsPerShard; ++i) {
        std::string source = examples[below(examples.size())];
        for (std::size_t j = below(3) + 1; j > 0 && !source.empty(); --j) {
            const std::size_t at = below(source.size());
            switch (below(4)) {
                case 0: source.erase(at, below(8) + 1); break;
                case 1: source[at] = static_cast<char>(byte(random)); break;
                case 2: source.insert(at, source.substr(below(source.size()), below(12))); break;
                default: source.resize(at); break;
            }
        }
        expect_terminates(source);
    }
}

TEST(Parser, StatementTextIsExactSource) {
    const std::string bom = "\xEF\xBB\xBF";
    Parser parser(bom + "  -- 설명; 아님\n시작;확정;\r\n\t[학생]에서 -- 가운데\r\n  모든 행을 조회 ; "
                        "'백업;1'로 백업;\n-- 끝");
    std::vector<std::string> texts;
    while (std::holds_alternative<Statement>(parser.next())) {
        texts.emplace_back(parser.statement_text());
    }
    EXPECT_EQ(texts, (std::vector<std::string>{
                         "시작;", "확정;", "[학생]에서 -- 가운데\r\n  모든 행을 조회 ;",
                         "'백업;1'로 백업;"}));
}

// 명세의 모든 문장을 이어 붙여도 문장마다 자기 원문만 돌려준다.
TEST(Parser, StatementTextReparsesToSameStatement) {
    std::string source;
    std::vector<std::string> lines = spec_lines("krql-ok");
    for (const std::string& line : lines) {
        source += "  " + line + "\n";
    }
    Parser parser(source);
    for (const std::string& line : lines) {
        ASSERT_TRUE(std::holds_alternative<Statement>(parser.next()));
        EXPECT_EQ(parser.statement_text(), line);
    }
}

}  // namespace
}  // namespace krql
