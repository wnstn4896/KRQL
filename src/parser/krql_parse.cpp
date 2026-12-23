// krql-parse: KRQL을 읽어 문장마다 AST를 JSON 한 줄로 출력한다.
// 종료 코드: 0 성공, 1 KRQL 오류, 2 사용법 또는 입출력 오류

#include <array>
#include <fstream>
#include <iostream>
#include <istream>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "parser/ast_json.h"
#include "parser/parser.h"

namespace {

constexpr int kSyntaxFailure = 1;
constexpr int kUsageOrIoFailure = 2;

std::optional<std::string> read_all(std::istream& in) {
    std::string text;
    std::array<char, 65536> buffer{};
    while (in.read(buffer.data(), buffer.size()) || in.gcount() > 0) {
        text.append(buffer.data(), static_cast<std::size_t>(in.gcount()));
    }
    if (in.bad()) {
        return std::nullopt;
    }
    return text;
}

int run(std::string source) {
    krql::Parser parser(std::move(source));
    while (true) {
        const krql::ParseResult result = parser.next();
        if (const auto* statement = std::get_if<krql::Statement>(&result)) {
            std::cout << krql::to_json(*statement) << '\n';
            continue;
        }
        if (!std::cout.flush()) {
            std::cerr << "krql-parse: 결과를 출력하지 못했습니다\n";
            return kUsageOrIoFailure;
        }
        if (const auto* error = std::get_if<krql::SyntaxError>(&result)) {
            std::cerr << krql::format_error(*error) << '\n';
            return kSyntaxFailure;
        }
        return 0;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 2) {
        std::cerr << "사용법: krql-parse [파일]\n파일을 생략하면 표준 입력을 읽습니다.\n";
        return kUsageOrIoFailure;
    }

    std::optional<std::string> source;
    if (argc == 2) {
        std::ifstream file(argv[1], std::ios::binary);
        if (file) {
            source = read_all(file);
        }
    } else {
        source = read_all(std::cin);
    }
    if (!source) {
        std::cerr << "krql-parse: 입력을 읽지 못했습니다: "
                  << (argc == 2 ? argv[1] : "표준 입력") << '\n';
        return kUsageOrIoFailure;
    }
    return run(std::move(*source));
}
