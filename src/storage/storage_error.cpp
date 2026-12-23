#include "storage/storage_error.h"

#include <string_view>

namespace krql {
namespace {

std::string_view code_text(StorageErrorCode code) {
    switch (code) {
        case StorageErrorCode::S001: return "S001";
        case StorageErrorCode::S002: return "S002";
        case StorageErrorCode::S003: return "S003";
        case StorageErrorCode::S004: return "S004";
        case StorageErrorCode::S005: return "S005";
        case StorageErrorCode::S006: return "S006";
        case StorageErrorCode::S007: return "S007";
        case StorageErrorCode::S008: return "S008";
        case StorageErrorCode::S009: return "S009";
        case StorageErrorCode::S010: return "S010";
        case StorageErrorCode::S011: return "S011";
        case StorageErrorCode::S012: return "S012";
    }
    return "S???";
}

}  // namespace

StorageError::StorageError(StorageErrorCode code, const std::string& target,
                           const std::string& message)
    : std::runtime_error(std::string(code_text(code)) + " " + target + ": " + message),
      code_(code) {}

}  // namespace krql
