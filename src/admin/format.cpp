#include "admin/format.h"

#include <cstdio>

namespace krql {

std::string one_decimal(double value) {
    char text[64];
    std::snprintf(text, sizeof text, "%.1f", value);
    return text;
}

std::string megabytes(std::uint64_t bytes) {
    constexpr double kMegabyte = 1U << 20U;
    return one_decimal(static_cast<double>(bytes) / kMegabyte) + "MB";
}

}  // namespace krql
