#pragma once

#include <cstdint>
#include <span>

namespace krql {

std::uint32_t crc32c(std::span<const std::uint8_t> data);

}  // namespace krql
