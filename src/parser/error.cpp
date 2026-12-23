#include "parser/error.h"

#include <string_view>

namespace krql {

std::string format_error(const SyntaxError& error) {
    std::string_view code;
    switch (error.code) {
        case ErrorCode::K001: code = "K001"; break;
        case ErrorCode::K002: code = "K002"; break;
        case ErrorCode::K003: code = "K003"; break;
        case ErrorCode::K004: code = "K004"; break;
        case ErrorCode::K005: code = "K005"; break;
        case ErrorCode::K101: code = "K101"; break;
        case ErrorCode::K102: code = "K102"; break;
        case ErrorCode::K103: code = "K103"; break;
        case ErrorCode::K104: code = "K104"; break;
    }
    return std::string(code) + " " + std::to_string(error.pos.line) + ":" +
           std::to_string(error.pos.column) + ": " + error.message;
}

}  // namespace krql
