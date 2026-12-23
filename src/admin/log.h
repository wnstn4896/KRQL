#pragma once

#include <chrono>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <string_view>

#include "recovery/storage_engine.h"
#include "storage/platform.h"

namespace krql {

enum class LogLevel { Info, Warning, Error };

// 로그 파일 끝에 한 줄씩 덧붙인다.
//
// 열거나 쓰지 못하면 err에 한 번만 알리고, 예외를 던지지 않는다. 그 뒤에도 계속 쓰기를
// 시도하므로 디스크의 자리가 다시 생기면 로그도 이어진다.
class Log {
public:
    // err는 소유하지 않는다.
    Log(std::filesystem::path path, std::ostream& err);
    Log(const Log&) = delete;
    Log& operator=(const Log&) = delete;

    // 줄바꿈을 비롯한 제어 문자는 빈칸으로 바꾼다.
    void write(LogLevel level, std::string_view message);

private:
    void report_failure(int error);

    std::filesystem::path path_;
    std::ostream* err_;
    AppendFile file_;
    bool reported_ = false;
    bool line_is_broken_ = false;  // 앞 줄을 끝까지 쓰지 못했다.
};

// "2026-12-24T10:15:02.120+09:00"
std::string format_log_time(std::chrono::system_clock::time_point time);

// max바이트를 넘으면 글자가 깨지지 않게 자르고 `…`를 붙인다.
std::string shorten(std::string_view text, std::size_t max);

// 엔진을 연 것과 복구한 것을 적고, 앞으로의 체크포인트를 적게 한다.
// log는 engine보다 오래 살아야 한다.
void log_engine(Log& log, StorageEngine& engine);

}  // namespace krql
