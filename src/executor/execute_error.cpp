#include "executor/execute_error.h"

namespace krql {

std::string format_error(const ExecuteError& error, std::size_t statement) {
    // E001부터 순서대로 정의했으므로 번호는 순서와 같다.
    const std::string number = std::to_string(static_cast<int>(error.code()) + 1);
    return "E" + std::string(3 - number.size(), '0') + number + " " + std::to_string(statement) +
           "번째 문장: " + error.what();
}

}  // namespace krql
