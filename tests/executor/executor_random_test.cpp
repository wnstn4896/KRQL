// 무작위 문장을 실행한 결과를 단순한 모델과 비교한다.
// 같은 문장을 인덱스가 없는 데이터베이스와 여러 개인 데이터베이스에서 함께 실행한다.

#include <gtest/gtest.h>

#include <functional>
#include <optional>
#include <random>

#include "executor/execute_error.h"
#include "executor/executor_test_util.h"

namespace krql {
namespace {

using Predicate = std::function<bool(const Row&)>;

struct RandomCondition {
    std::string text;  // 비어 있으면 모든 행
    Predicate matches;
};

const std::vector<std::string> kColumns{"번호", "분류", "값", "본문"};

class Generator {
public:
    explicit Generator(unsigned seed) : random_(seed) {}

    std::size_t below(std::size_t n) {
        return std::uniform_int_distribution<std::size_t>(0, n - 1)(random_);
    }

    Value value(std::size_t column) {
        static const std::vector<std::string> words{"", "가", "가나", "나", "다", "수학", "통계학"};
        switch (column) {
            case 0: return static_cast<std::int64_t>(below(150));
            case 1: return words[below(words.size())];
            case 2: return static_cast<std::int64_t>(below(21)) - 10;
            // 대부분 짧지만 가끔 3000바이트까지 길어져 행이 다른 페이지로 옮겨진다.
            default: return repeat("글", below(5) == 0 ? below(1001) : below(20));
        }
    }

    RandomCondition condition() {
        if (below(12) == 0) {
            return {"", [](const Row&) { return true; }};
        }
        RandomCondition all;
        std::vector<std::vector<Predicate>> groups(below(4) == 0 ? 2 : 1);
        for (std::size_t g = 0; g < groups.size(); ++g) {
            const std::size_t terms = below(3) + 1;
            for (std::size_t t = 0; t < terms; ++t) {
                all.text += t > 0 ? " 그리고 " : g > 0 ? " 또는 " : "";
                groups[g].push_back(comparison(all.text));
            }
        }
        all.matches = [groups](const Row& row) {
            for (const auto& group : groups) {
                bool every = true;
                for (const Predicate& predicate : group) {
                    every = every && predicate(row);
                }
                if (every) {
                    return true;
                }
            }
            return false;
        };
        return all;
    }

private:
    Predicate comparison(std::string& text);

    std::mt19937 random_;
};

std::string literal(const Value& value) {
    if (const auto* integer = std::get_if<std::int64_t>(&value)) {
        return std::to_string(*integer);
    }
    return "'" + std::get<std::string>(value) + "'";
}

Predicate Generator::comparison(std::string& text) {
    static const std::vector<std::string> operators{"=", "!=", "<", "<=", ">", ">="};
    const std::size_t column = below(3) == 0 ? 0 : below(kColumns.size());
    const std::string op = operators[below(3) == 0 ? 0 : below(operators.size())];
    const Value right = value(column);
    text += "[" + kColumns[column] + "] " + op + " " + literal(right);
    return [column, op, right](const Row& row) {
        const Value& left = row[column];
        const bool less = left < right;
        const bool equal = left == right;
        return op == "="    ? equal
               : op == "!=" ? !equal
               : op == "<"  ? less
               : op == "<=" ? less || equal
               : op == ">"  ? !less && !equal
                            : !less;
    };
}

std::string where(const RandomCondition& condition) {
    return condition.text.empty() ? "모든 행" : condition.text + "인 행";
}

constexpr unsigned kShards = 8;
constexpr int kStatements = 500;  // 이와 별도로 시작, 확정, 취소를 섞는다.
class ExecutorRandom : public testing::TestWithParam<unsigned> {};
INSTANTIATE_TEST_SUITE_P(Shard, ExecutorRandom, testing::Range(0U, kShards));

TEST_P(ExecutorRandom, BehavesLikeSimpleModel) {
    Generator random(GetParam());
    const bool has_key = GetParam() % 2 == 0;
    const std::string rest = ", [분류] 문자열(30), [값] 정수, [본문] 문자열(1000));";

    // 기본키가 있으면 기본키 인덱스는 양쪽에 모두 생긴다. 홀수 번호에서는 plain에 인덱스가 없다.
    Database plain;
    Database indexed;
    for (Database* db : {&plain, &indexed}) {
        db->run("테이블 [표]를 생성 ([번호] 정수" + std::string(has_key ? " 기본키" : "") + rest);
    }
    indexed.run("[표]의 [분류]에 인덱스 [분류_색인]을 생성;");
    if (!has_key) {
        indexed.run("[표]의 [번호]에 인덱스 [번호_색인]을 생성;");
    }

    std::vector<Row> model;
    std::optional<std::vector<Row>> saved;  // 트랜잭션 중이면 시작할 때의 모델
    int rejected = 0;
    // 양쪽에서 실행하고, 기대한 결과나 기본키 오류가 같이 나는지 본다.
    const auto change = [&](const std::string& text, const std::string& expected, bool duplicate) {
        for (Database* db : {&plain, &indexed}) {
            try {
                ASSERT_EQ(db->message(text), expected) << text;
                ASSERT_FALSE(duplicate) << text;
            } catch (const ExecuteError& error) {
                ASSERT_EQ(error.code(), ExecuteErrorCode::E011) << text;
                ASSERT_TRUE(duplicate) << text;
            }
        }
        rejected += duplicate ? 1 : 0;
    };

    for (int i = 0; i < kStatements; ++i) {
        if (random.below(12) == 0) {
            const bool commit = random.below(2) == 0;
            const std::string text = !saved ? "시작;" : commit ? "확정;" : "취소;";
            for (Database* db : {&plain, &indexed}) {
                db->run(text);
            }
            if (!saved) {
                saved = model;
            } else {
                model = commit ? model : *saved;
                saved.reset();
            }
        }
        if (i >= kStatements / 2 && !saved &&
            indexed.executor().catalog().find_index("값_색인") == nullptr) {
            // 이미 있는 행으로 인덱스를 만든다.
            indexed.run("[표]의 [값]에 인덱스 [값_색인]을 생성;");
        }
        const std::size_t action = random.below(100);
        const RandomCondition condition = random.condition();
        if (action < 45) {
            Row row;
            std::string text = "[표]에 (";
            for (std::size_t c = 0; c < kColumns.size(); ++c) {
                row.push_back(random.value(c));
                text += (c > 0 ? ", " : "") + literal(row.back());
            }
            const bool duplicate =
                has_key && std::any_of(model.begin(), model.end(),
                                       [&row](const Row& other) { return other[0] == row[0]; });
            change(text + ")을 삽입;", "1행 삽입", duplicate);
            if (!duplicate) {
                model.push_back(row);
            }
        } else if (action < 70) {
            std::vector<Row> next = model;
            std::size_t changed = 0;
            const std::size_t column = random.below(4) == 0 ? 0 : random.below(3) + 1;
            const Value value = random.value(column);
            for (Row& row : next) {
                if (condition.matches(row)) {
                    row[column] = value;
                    ++changed;
                }
            }
            const auto with_key = std::count_if(next.begin(), next.end(), [&value](const Row& row) {
                return row[0] == value;
            });
            const bool duplicate = has_key && column == 0 && changed > 0 && with_key > 1;
            change("[표]에서 " + where(condition) + "의 [" + kColumns[column] + "]을 " +
                       literal(value) + "로 수정;",
                   std::to_string(changed) + "행 수정", duplicate);
            if (!duplicate) {
                model = next;
            }
        } else if (action < 80) {
            const auto erased = std::erase_if(model, condition.matches);
            change("[표]에서 " + where(condition) + "을 삭제;", std::to_string(erased) + "행 삭제",
                   false);
        } else {
            std::vector<Row> expected;
            std::copy_if(model.begin(), model.end(), std::back_inserter(expected),
                         condition.matches);
            std::sort(expected.begin(), expected.end());
            const std::string text = "[표]에서 " + where(condition) + "을 조회;";
            ASSERT_EQ(plain.rows(text), expected) << text;
            ASSERT_EQ(indexed.rows(text), expected) << text;
        }
        if (HasFatalFailure()) {
            return;
        }
        ASSERT_NO_FATAL_FAILURE(plain.check_consistency());
        ASSERT_NO_FATAL_FAILURE(indexed.check_consistency());
        if (i % 50 == 49) {
            // 확정하지 않은 채 다시 열면 시작하기 전으로 돌아간다.
            plain.reopen();
            indexed.reopen();
            model = saved ? *saved : model;
            saved.reset();
        } else if (i % 50 == 24 && !saved) {
            plain.close_and_reopen();
            indexed.close_and_reopen();
        }
    }
    std::sort(model.begin(), model.end());
    EXPECT_EQ(plain.rows("[표]에서 모든 행을 조회;"), model);
    EXPECT_EQ(indexed.rows("[표]에서 모든 행을 조회;"), model);
    EXPECT_EQ(rejected > 0, has_key);  // 기본키 오류도 실제로 시험했는지 확인한다.
}

}  // namespace
}  // namespace krql
