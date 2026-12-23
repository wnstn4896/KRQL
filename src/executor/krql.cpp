// krql: 데이터베이스를 열고 표준 입력의 KRQL 문장을 실행한다.
// 종료 코드: 0 성공, 1 문장 오류, 2 사용법, 입출력, 저장소 오류

#include <unistd.h>

#include <charconv>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "executor/catalog.h"
#include "executor/executor.h"
#include "executor/shell.h"
#include "storage/buffer_pool.h"
#include "storage/page_file.h"

namespace {

struct Options {
    bool create = false;
    std::size_t buffer_pages = krql::BufferPool::kDefaultCapacity;
    std::filesystem::path directory = "data";
};

std::optional<std::size_t> parse_buffer_pages(std::string_view text) {
    std::size_t value = 0;
    const char* end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc() || stop != end || value < krql::Executor::kMinBufferPages) {
        return std::nullopt;
    }
    return value;
}

// 사용법에 맞지 않으면 nullopt
std::optional<Options> parse_options(const std::vector<std::string>& arguments) {
    Options options;
    std::size_t next = 0;
    if (next < arguments.size() && arguments[next] == "--create") {
        options.create = true;
        ++next;
    } else if (next < arguments.size() && arguments[next] == "--buffer-pages") {
        if (next + 1 == arguments.size()) {
            return std::nullopt;
        }
        const auto pages = parse_buffer_pages(arguments[next + 1]);
        if (!pages) {
            return std::nullopt;
        }
        options.buffer_pages = *pages;
        next += 2;
    }
    if (next < arguments.size()) {
        if (arguments[next].empty() || arguments[next].starts_with("-")) {
            return std::nullopt;
        }
        options.directory = arguments[next];
        ++next;
    }
    return next == arguments.size() ? std::optional(options) : std::nullopt;
}

int create(const Options& options) {
    krql::BufferPool pool(krql::create_database(options.directory),
                          krql::Executor::kMinBufferPages);
    krql::Catalog::create(pool);
    pool.flush();
    std::cout << "데이터베이스 생성: " << options.directory.string() << std::endl;
    return krql::kExitOk;
}

int run(const Options& options) {
    krql::BufferPool pool(krql::open_database(options.directory), options.buffer_pages);
    krql::Executor executor(pool);
    if (::isatty(STDIN_FILENO) == 1) {
        return krql::run_interactive(executor, std::cin, std::cout, std::cerr);
    }
    std::string source{std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>()};
    if (std::cin.bad()) {
        std::cerr << "krql: 표준 입력을 읽지 못했습니다\n";
        return krql::kExitFailure;
    }
    return krql::run_batch(executor, std::move(source), std::cout, std::cerr);
}

}  // namespace

int main(int argc, char** argv) {
    const auto options = parse_options({argv + 1, argv + argc});
    if (!options) {
        std::cerr << "사용법: krql --create [데이터 폴더]\n"
                     "        krql [--buffer-pages 페이지수] [데이터 폴더]\n"
                     "데이터 폴더를 생략하면 data를 씁니다. 페이지 수는 "
                  << krql::Executor::kMinBufferPages << " 이상이어야 합니다.\n";
        return krql::kExitFailure;
    }
    try {
        return options->create ? create(*options) : run(*options);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return krql::kExitFailure;
    }
}
