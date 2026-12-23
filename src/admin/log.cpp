#include "admin/log.h"

#include <cerrno>
#include <ctime>
#include <ostream>
#include <sstream>
#include <utility>

#include "admin/format.h"

namespace krql {
namespace {

const char* level_name(LogLevel level) {
    switch (level) {
        case LogLevel::Info: return "정보";
        case LogLevel::Warning: return "경고";
        case LogLevel::Error: return "오류";
    }
    return "";
}

const char* reason_name(CheckpointReason reason) {
    switch (reason) {
        case CheckpointReason::Limit: return "한도 초과";
        case CheckpointReason::Close: return "종료";
        case CheckpointReason::Recovery: return "복구";
        case CheckpointReason::Check: return "점검";
        case CheckpointReason::Backup: return "백업";
    }
    return "";
}

void log_checkpoint(Log& log, const CheckpointReport& report) {
    log.write(LogLevel::Info, "체크포인트(" + std::string(reason_name(report.reason)) + "): " +
                                  std::to_string(report.pages) + "페이지, WAL " +
                                  megabytes(report.wal_size) + ", " +
                                  one_decimal(report.milliseconds) + "ms");
}

}  // namespace

Log::Log(std::filesystem::path path, std::ostream& err)
    : path_(std::move(path)), err_(&err), file_(path_) {
    if (!file_.is_open()) {
        report_failure(errno);
    }
}

void Log::write(LogLevel level, std::string_view message) {
    if (!file_.is_open()) {
        return;
    }
    std::string line = line_is_broken_ ? "\n" : "";
    line += format_log_time(std::chrono::system_clock::now()) + " " + level_name(level) + " ";
    for (const char c : message) {
        const auto byte = static_cast<unsigned char>(c);
        line += byte < 0x20 || byte == 0x7F ? ' ' : c;
    }
    line += '\n';

    std::size_t done = 0;
    while (done < line.size()) {
        const ssize_t n = file_.append(line.data() + done, line.size() - done);
        if (n > 0) {
            done += static_cast<std::size_t>(n);
        } else if (n == 0 || errno != EINTR) {
            line_is_broken_ = line_is_broken_ || done > 0;
            report_failure(n == 0 ? EIO : errno);
            return;
        }
    }
    line_is_broken_ = false;
}

void Log::report_failure(int error) {
    if (!reported_) {
        reported_ = true;
        *err_ << "krql: 로그를 쓰지 못했습니다. 로그 없이 계속합니다 (" << path_.string() << ": "
              << error_message(error) << ")" << std::endl;
    }
}

std::string format_log_time(std::chrono::system_clock::time_point time) {
    const auto seconds = std::chrono::floor<std::chrono::seconds>(time);
    const auto milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(time - seconds).count();
    const std::time_t value = std::chrono::system_clock::to_time_t(seconds);
    const std::tm local = local_time(value);
    char date[64];
    char zone[16];
    std::strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", &local);
    std::strftime(zone, sizeof zone, "%z", &local);  // "+0900"
    std::string offset = zone;
    offset.insert(offset.size() - 2, ":");
    const std::string digits = std::to_string(1000 + milliseconds);  // 앞자리를 0으로 채운다.
    return date + ("." + digits.substr(1)) + offset;
}

std::string shorten(std::string_view text, std::size_t max) {
    if (text.size() <= max) {
        return std::string(text);
    }
    std::size_t end = max;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
        --end;  // 글자의 중간이다.
    }
    return std::string(text.substr(0, end)) + "…";
}

void log_engine(Log& log, StorageEngine& engine) {
    const BufferPoolState pool = engine.pool().state();
    log.write(LogLevel::Info, "열기: " + std::to_string(pool.pages) + "페이지, 버퍼 풀 " +
                                  std::to_string(pool.capacity) + "페이지, WAL 한도 " +
                                  megabytes(engine.options().wal_limit));
    if (engine.recovery()) {
        std::istringstream lines(describe(*engine.recovery()));
        for (std::string line; std::getline(lines, line);) {
            log.write(LogLevel::Warning, line);
        }
        log_checkpoint(log, engine.recovery()->checkpoint);
    }
    engine.on_checkpoint([&log](const CheckpointReport& report) { log_checkpoint(log, report); });
}

}  // namespace krql
