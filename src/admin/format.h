#pragma once

#include <cstdint>
#include <string>

namespace krql {

// 소수점 아래 한 자리
std::string one_decimal(double value);

// 1,048,576바이트를 1MB로 하여 "1.2MB"처럼 쓴다.
std::string megabytes(std::uint64_t bytes);

}  // namespace krql
