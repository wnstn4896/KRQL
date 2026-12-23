// krql: 데이터베이스를 열고 표준 입력의 KRQL 문장을 실행한다.
// 종료 코드: 0 성공, 1 문장 오류, 2 사용법, 입출력, 저장소 오류

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "admin/log.h"
#include "admin/session.h"
#include "admin/shell.h"
#include "admin/startup.h"
#include "admin/terminal.h"
#include "executor/catalog.h"
#include "executor/executor.h"
#include "recovery/storage_engine.h"

namespace {

struct Options {
    bool create = false;
    krql::StorageEngine::Options engine;
    std::chrono::milliseconds slow_time = krql::Session::kDefaultSlowTime;
    std::filesystem::path directory = "data";
};

// min 이상인 정수가 아니면 nullopt
std::optional<std::size_t> parse_number(std::string_view text, std::size_t min) {
    std::size_t value = 0;
    const char* end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc() || stop != end || value < min) {
        return std::nullopt;
    }
    return value;
}

// 사용법에 맞지 않으면 nullopt
std::optional<Options> parse_options(const std::vector<std::string>& arguments) {
    constexpr std::size_t kMegabyte = 1U << 20U;
    constexpr std::size_t kMaxValue = std::numeric_limits<std::uint32_t>::max();
    Options options;
    std::size_t next = 0;
    if (!arguments.empty() && arguments[0] == "--create") {
        options.create = true;
        ++next;
    }
    while (!options.create && next + 1 < arguments.size() && arguments[next].starts_with("--")) {
        const std::string& name = arguments[next];
        const std::string& value = arguments[next + 1];
        if (name == "--buffer-pages") {
            const auto pages = parse_number(value, krql::Executor::kMinBufferPages);
            if (!pages) {
                return std::nullopt;
            }
            options.engine.buffer_pages = *pages;
        } else if (name == "--wal-limit") {
            const auto megabytes = parse_number(value, 1);
            if (!megabytes || *megabytes > kMaxValue) {
                return std::nullopt;
            }
            options.engine.wal_limit = *megabytes * kMegabyte;
        } else if (name == "--slow-ms") {
            const auto milliseconds = parse_number(value, 0);
            if (!milliseconds || *milliseconds > kMaxValue) {
                return std::nullopt;
            }
            options.slow_time = std::chrono::milliseconds(*milliseconds);
        } else {
            return std::nullopt;
        }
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
    const auto engine = krql::StorageEngine::create(options.directory, options.engine);
    krql::Catalog::create(engine->pool());
    engine->commit();
    engine->close();
    std::cout << "데이터베이스 생성: " << options.directory.string() << std::endl;
    return krql::kExitOk;
}

int run_input(krql::Session& session) {
    if (krql::input_is_terminal()) {
        return krql::run_interactive(session, krql::terminal_input(), std::cout, std::cerr);
    }
    std::string source{std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>()};
    if (std::cin.bad()) {
        std::cerr << "krql: 표준 입력을 읽지 못했습니다\n";
        return krql::kExitFailure;
    }
    return krql::run_batch(session, std::move(source), std::cout, std::cerr);
}

int run_session(const Options& options, krql::Log* log) {
    const auto engine = krql::StorageEngine::open(options.directory, options.engine);
    if (engine->recovery()) {
        std::cerr << krql::describe(*engine->recovery()) << std::endl;
    }
    if (log != nullptr) {
        krql::log_engine(*log, *engine);
    }
    if (krql::is_inside_onedrive(options.directory)) {
        const std::string warning =
            "데이터 폴더가 OneDrive 안에 있습니다. 동기화가 데이터를 손상할 수 있으니 다른 폴더를 "
            "쓰세요";
        std::cerr << "경고: " << warning << std::endl;
        if (log != nullptr) {
            log->write(krql::LogLevel::Warning, warning);
        }
    }
    krql::Executor executor(*engine);
    krql::Session session(*engine, executor, log, options.slow_time);
    const int code = run_input(session);
    if (code != krql::kExitFailure) {
        engine->close();
    }
    return code;
}

int run(const Options& options) {
    if (krql::input_is_terminal() && krql::has_no_database(options.directory) &&
        krql::ask_to_create(options.directory, krql::terminal_input(), std::cout)) {
        create(options);
    }
    // 데이터베이스가 없는 폴더에 로그만 남기지 않는다.
    std::optional<krql::Log> log;
    std::error_code ignored;
    if (std::filesystem::exists(options.directory / "krql.db", ignored)) {
        log.emplace(options.directory / "krql.log", std::cerr);
    }
    const auto write = [&log](krql::LogLevel level, const char* message) {
        if (log) {
            log->write(level, message);
        }
    };
    try {
        const int code = run_session(options, log ? &*log : nullptr);
        if (code == krql::kExitFailure) {
            write(krql::LogLevel::Error, "비정상 종료");
        } else {
            write(krql::LogLevel::Info, "정상 종료");
        }
        return code;
    } catch (const std::exception& error) {
        write(krql::LogLevel::Error, error.what());
        write(krql::LogLevel::Error, "비정상 종료");
        throw;
    }
}

int run_program(const std::vector<std::string>& arguments) {
    const auto options = parse_options(arguments);
    if (!options) {
        std::cerr << "사용법: krql --create [데이터 폴더]\n"
                     "        krql [--buffer-pages 페이지수] [--wal-limit MB] [--slow-ms 밀리초]\n"
                     "             [데이터 폴더]\n"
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

}  // namespace

int main(int argc, char** argv) {
    const int code = run_program({argv + 1, argv + argc});
    if (code != krql::kExitOk) {
        krql::wait_before_window_closes();
    }
    return code;
}
